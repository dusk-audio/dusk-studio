#pragma once

#if DUSKSTUDIO_HAS_NATIVE_UI
#include "imgui/DuskPanelWindow.h"
#include "imgui/DuskTheme.h"
#include <cmath>
#include <string>
#include <algorithm>
#include <vector>

namespace duskstudio
{
// In-window keyboard-shortcut reference. Opened from the Settings menu or the
// '?' key (shown via EmbeddedModal). Static content - the bindings live in
// MainComponent::keyPressed; this just makes them discoverable.
class ShortcutsPanel final : public imgui::DuskPanelView
{
public:
    ShortcutsPanel()
    {
       #if defined (__APPLE__)
        const std::string command = "Cmd+", alt = "Opt+";
       #else
        const std::string command = "Ctrl+", alt = "Alt+";
       #endif

        sections = {
            { "STAGES", {
                { command + "1", "Recording" }, { command + "2", "Mixing" },
                { command + "3", "Mastering" }, { command + "4", "Aux" } } },
            { "CHANNEL PAGES", {
                { "1", "Page 1" }, { "2", "Page 2" }, { "3", "Page 3" }, { "4", "Page 4" },
                { "5", "Page 5" }, { "6", "Page 6" }, { "7", "Page 7" }, { "8", "Page 8" } } },
            { "TRANSPORT", {
                { "Space", "Play / Stop" }, { "R", "Record" },
                { "Home", "Playhead to start" }, { ".", "Stop + rewind to start" },
                { "Shift+Left/Right", "Prev / next marker" },
                { "B", "Tap tempo" }, { "Shift+C", "Count-in on / off" },
                { "F", "Time / bars display" } } },
            { "MARKERS & LOOP", {
                { "M", "Drop marker" }, { "[", "Set loop / punch in" },
                { "]", "Set loop / punch out" }, { "L", "Toggle loop" },
                { "P", "Toggle punch" } } },
            { "ZOOM", {
                { "-", "Zoom out" }, { "=", "Zoom in" }, { "0", "Zoom to fit" } } },
            { "SELECTED TRACK", {
                { "Left / Right", "Focus prev / next strip" },
                { "A", "Arm" }, { "S", "Solo" }, { "X", "Mute" } } },
            { "TOOLS & VIEW", {
                { "G", "Grab / move edit mode" }, { "C", "Metronome on / off" },
                { "K", "Virtual MIDI keyboard" }, { "T", "Show / hide timeline" },
                { "U", "Tuner" }, { "Shift+M", "Time signature" },
                { command + "E", "Split region at playhead / cursor" },
                { "F11", "Fullscreen" }, { alt + "T", "Cycle MIDI take (Shift = back)" },
                { "?", "This shortcut list" } } },
            { "AUDIO EDITOR", {
                { "G / R / C", "Grab / Range / Cut tool" },
                { "Up / Down", "Take above / below" },
                { "T", "Solo take" },
                { "Left / Right", "Nudge a beat (Shift = bar)" },
                { "[ / ]", "Loop in / out (Shift = punch)" },
                { "F", "Fade in over range (Shift = out)" },
                { "Delete", "Delete regions or range" }, { "0", "Zoom to fit" } } },
            { "FILE", {
                { command + "N", "New session" }, { command + "O", "Open" }, { command + "S", "Save" },
                { command + "Shift+S", "Save as" },
                { command + "I", "Import Audio or MIDI" }, { command + "B", "Bounce" }, { command + "Q", "Quit" } } },
        };
    }

    ImVec2 preferredSize() const override { return { 560.0f, 734.0f }; }
    bool wantsPlate() const override { return false; }
    bool followsAppearance() const override { return true; }
    bool drawsBoldCaptions() const override { return true; }
    std::optional<std::uint64_t> liveStamp() override { return 0; }

    struct Layout
    {
        struct Box { int x, y, w, h; };
        int rowH = kRowH;
        std::vector<Box> titles, rows;
    };

    Layout layout (int width, int height) const
    {
        const int top = 14 + kHeadingH + kHeadingGap;
        const int columnWidth = (width - 36 - 16) / 2;

        // Split sections across the two columns by row count so they fill evenly.
        int total = 0;
        for (const auto& s : sections) total += (int) s.rows.size() + 2;
        int half = total / 2, run = 0; size_t splitAt = sections.size();
        for (size_t i = 0; i < sections.size(); ++i)
        {
            run += (int) sections[i].rows.size() + 2;
            if (run >= half) { splitAt = i + 1; break; }
        }

        const auto rowsHeight = [this] (size_t from, size_t to, int rowH)
        {
            int h = 0;
            for (size_t i = from; i < to; ++i)
                h += kTitleH + (int) sections[i].rows.size() * rowH + kSectionGap;
            return h - kSectionGap;
        };
        Layout out;
        while (out.rowH > kMinRowH
               && std::max (rowsHeight (0, splitAt, out.rowH), rowsHeight (splitAt, sections.size(), out.rowH))
                      > height - top - 14)
            --out.rowH;

        const auto place = [&] (int x, size_t from, size_t to)
        {
            int y = top;
            for (size_t i = from; i < to; ++i)
            {
                out.titles.push_back ({ x, y, columnWidth, kTitleH });
                y += kTitleH;
                for (size_t r = 0; r < sections[i].rows.size(); ++r)
                {
                    out.rows.push_back ({ x, y, columnWidth, out.rowH });
                    y += out.rowH;
                }
                y += kSectionGap;
            }
        };
        place (18, 0, splitAt);
        place (18 + columnWidth + 16, splitAt, sections.size());
        return out;
    }

    void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2 size) override
    {
        const auto& theme = *ctx.theme;
        const bool light = imgui::isLightTheme (theme);
        const int width = static_cast<int> (std::lround (size.x / ctx.scale));
        const int height = static_cast<int> (std::lround (size.y / ctx.scale));
        const auto placed = layout (width, height);
        const auto at = [&] (int x, int y)
        {
            return ImVec2 (origin.x + ctx.s (static_cast<float> (x)), origin.y + ctx.s (static_cast<float> (y)));
        };
        const auto label = [&] (Layout::Box box, ImFont* font, float px, ImU32 colour,
                                const std::string& text, bool centred = false)
        {
            const auto pos = at (box.x, box.y);
            const float room = ctx.s (static_cast<float> (box.w));
            const float fontSize = std::min (ctx.s (px), room * font->FontSize /
                std::max (1.0f, font->CalcTextSizeA (font->FontSize, 10000.0f, 0.0f, text.c_str()).x));
            DuskWidgets::text (ctx, font, fontSize,
                { pos.x, pos.y + (ctx.s (static_cast<float> (box.h)) - fontSize) * 0.5f },
                room, colour, text.c_str(), centred ? DuskWidgets::Align::centre : DuskWidgets::Align::left);
        };
        const auto end = at (width, height);
        ctx.dl->AddRectFilled (origin, end, light ? theme.panelFill : IM_COL32 (20, 20, 24, 255));
        ctx.dl->AddRect (origin, end, light ? theme.panelBorder : IM_COL32 (42, 42, 50, 255));
        label ({ 18, 14, width - 36, kHeadingH }, ctx.fonts->titleBold, 17, theme.textBright, "Keyboard Shortcuts");
        const float shrink = static_cast<float> (kRowH - placed.rowH) * 0.5f;
        auto row = placed.rows.begin();
        for (size_t i = 0; i < sections.size(); ++i)
        {
            label (placed.titles[i], ctx.fonts->titleBold, 12,
                   light ? IM_COL32 (36, 55, 108, 255) : IM_COL32 (138, 154, 208, 255), sections[i].title);
            for (const auto& item : sections[i].rows)
            {
                const auto box = *row++;
                ctx.dl->AddRectFilled (at (box.x + 1, box.y + 1), at (box.x + 81, box.y + box.h - 1),
                                       light ? theme.fieldFill : IM_COL32 (32, 34, 42, 255), ctx.s (3));
                label ({ box.x + 3, box.y, 76, box.h }, ctx.fonts->titleBold, 11 - shrink,
                       light ? theme.textBright : IM_COL32 (224, 224, 224, 255), item.keys, true);
                label ({ box.x + 90, box.y, box.w - 90, box.h }, ctx.fonts->band, 12 - shrink,
                       light ? theme.textValue : IM_COL32 (176, 176, 184, 255), item.action);
            }
        }
    }

    static constexpr int kRowH = 19;
    static constexpr int kMinRowH = 14;

private:
    static constexpr int kTitleH = 20;
    static constexpr int kSectionGap = 8;
    static constexpr int kHeadingH = 26;
    static constexpr int kHeadingGap = 8;

    struct Row { std::string keys, action; };
    struct Section { std::string title; std::vector<Row> rows; };
    std::vector<Section> sections;
};
} // namespace duskstudio
#endif
