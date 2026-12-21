#include "DuskMultisampleEditor.h"

#include "AriaGuiComponent.h"
#include "SoundfontFile.h"
#include "../imgui/PanelControls.h"
#include "../imgui/PanelTextItems.h"
#include "../../engine/multisample/DuskMultisampleProcessor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <map>
#include <utility>
#include <vector>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;
constexpr float kInset = 12.0f;
constexpr float kWidth = 520.0f;
constexpr float kHeader = 70.0f;
constexpr float kProgramRow = 30.0f;
constexpr float kRowHeight = 25.0f;

class SoundfontEditor final : public DuskPanelView
{
public:
    bool followsAppearance() const override { return true; }
    explicit SoundfontEditor (SoundfontEditorActions callbacks)
        : actions (std::move (callbacks)), status (actions.status)
    {
        auto* proc = actions.processor();
        if (proc == nullptr) return;
        path = std::filesystem::u8path (proc->getLoadedPathSnapshot());
        if (auto bank = AriaBank::tryLoadFromSfz (path);
            bank && bank->selectedIndex >= 0 && static_cast<std::size_t> (bank->selectedIndex) < bank->programs.size())
        {
            const auto& program = bank->programs[static_cast<std::size_t> (bank->selectedIndex)];
            if (auto doc = AriaGuiDoc::parse (program.guiFile))
                skin = std::make_unique<AriaSkin> (std::move (*doc));
            for (const auto& item : bank->programs)
            {
                programFiles.push_back (item.sfzFile);
                programs.add (item.name);
            }
            programs.finish (bank->selectedIndex);
        }

        if (! skin && proc->hasLoadedRuntime())
        {
            const auto image = proc->getControlImagePath();
            if (! image.empty())
            {
                const auto labels = proc->getControlCcLabels();
                if (! labels.empty())
                    skin = AriaSkin::autoSkin (image, labels);
            }
        }

        if (skin) return;
        const auto presets = proc->getSf2Presets();
        for (const auto& preset : presets)
        {
            presetIds.push_back (preset.sourceIndex);
            const auto label = dusk::text::format ("%03d [%d] ", preset.program + 1, preset.bank);
            presetLabels.push_back (label + (preset.name.empty() ? "(unnamed)" : preset.name));
        }
        if (presets.size() > 1)
        {
            const auto selected = std::find (presetIds.begin(), presetIds.end(), proc->getSf2PresetIndex());
            if (selected != presetIds.end())
                presetLabel = presetLabels[static_cast<std::size_t> (selected - presetIds.begin())];
        }
    }

    ImVec2 preferredSize() const override
    {
        if (skin)
        {
            const auto body = skin->preferredSize();
            return { std::max (kWidth, body.x + 2.0f * kInset),
                     kHeader + (hasPrograms() ? kProgramRow : 0.0f) + body.y + kInset };
        }
        return { kWidth, (presetIds.size() > 1 ? 314.0f : 242.0f) + (hasPrograms() ? kProgramRow : 0.0f) };
    }

    float dimAlpha() const override { return 0.40f; }
    bool drawsBoldCaptions() const override { return true; }
    bool marksMissingGlyphs() const override { return true; }
    bool capturesKeyboard() const override
    {
        return presetOpen || programOpen || entry.editing != 0 || (skin && skin->menuOpen());
    }
    bool escapeDismisses() const override { return ! capturesKeyboard(); }
    void closeLists() override { dismissLists = true; }
    std::optional<std::uint64_t> liveStamp() override
    {
        const auto* proc = actions.processor();
        if (proc == nullptr) return 0;
        const auto& values = proc->getOverrides();
        static constexpr auto order = std::memory_order_relaxed;
        StampHash stamp;
        stamp.add (status->target).add (status->error).add (actions.loadPending()).add (dismissLists)
            .add (values.masterVolDb.load (order)).add (values.masterTuneCents.load (order))
            .add (values.polyphony.load (order));
        return stamp.value;
    }

    void reserveAtlasImages (ImFontAtlas& atlas) override
    {
        if (skin) skin->reserveAtlasImages (atlas);
    }
    void rasteriseAtlasImages (ImFontAtlas& atlas) override
    {
        if (skin) skin->rasteriseAtlasImages (atlas);
    }

    bool controlPointForScenario (const std::string& control, ImVec2& point, float position) const override
    {
        ImVec2 min, max;
        if (! controlRectForScenario (control, min, max)) return false;
        point = { min.x + (max.x - min.x) * position, (min.y + max.y) * 0.5f };
        return true;
    }

    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override
    {
        const auto rect = rectangles.find (control);
        if (rect != rectangles.end())
        {
            min = { rect->second.x, rect->second.y };
            max = { rect->second.z, rect->second.w };
            return true;
        }
        return skin && skin->controlRectForScenario (control, min, max);
    }

    void draw (dw::Context& ctx, ImVec2 origin, ImVec2 size) override
    {
        rectangles.clear();
        auto* proc = actions.processor();
        if (proc == nullptr) return;
        ScopedFormStyle style (ctx);
        if (std::exchange (dismissLists, false)) formCloseLists();

        const auto at = [&ctx, origin] (float x, float y)
        {
            return ImVec2 { origin.x + ctx.s (x), origin.y + ctx.s (y) };
        };
        const auto width = size.x / ctx.scale;
        const auto button = [&] (const char* id, const char* label, float left, float right, bool enabled)
        {
            const auto tl = at (left, 10);
            const auto br = at (right, 10 + kRowHeight);
            if (enabled) rectangles.emplace (id, ImVec4 { tl.x, tl.y, br.x, br.y });
            ImGui::BeginDisabled (! enabled);
            const bool pressed = formButton (ctx, id, tl, br, label);
            ImGui::EndDisabled();
            return pressed;
        };

        const bool pending = actions.loadPending();
        if (! pending) status->target.clear();
        const bool editorLoad = ! status->target.empty();
        formHeading (ctx, at (kInset, 10), ctx.s (132), ctx.s (kRowHeight), "Soundfont");
        if (button ("library", "SFZ Manager...", 145, 252, ! pending)) actions.openLibrary();
        if (button ("browse", "Browse...", 257, 333, ! pending))
        {
            actions.browse ([weak = std::weak_ptr<SoundfontLoadStatus> (status), replace = actions.replace]
                            (const std::filesystem::path& file)
            {
                const auto state = weak.lock();
                if (! state || file.empty() || ! state->target.empty()) return;
                const auto resolved = resolveSoundfontFile (file);
                if (resolved.empty())
                {
                    state->error = "bank manifest had no programs";
                    return;
                }
                startLoad (state, replace, resolved, -1);
            });
        }
        if (button ("reload", "Reload", 338, 414, ! pending && ! path.empty()))
            startLoad (status, actions.replace, path, proc->getSf2PresetIndex());
        if (button ("clear", "Clear", 419, 495, ! editorLoad && ! path.empty())) actions.clear();

        const auto error = status->error.empty() ? proc->getLastLoadError() : status->error;
        auto caption = path.empty() ? std::string ("(no file)") : path.filename().u8string();
        if (! error.empty())
            caption = (proc->hasLoadedRuntime() ? caption + " " : "") + "(" + error + ")";
        if (editorLoad)
            caption = "(loading " + status->target + " ...)";
        else if (pending)
            caption += " (loading ...)";
        formLabel (ctx, at (kInset, 40), ctx.s (width - 2.0f * kInset), ctx.s (22),
                   caption.c_str(), dw::Align::left);

        float top = kHeader;
        if (hasPrograms())
        {
            formLabel (ctx, at (kInset, top), ctx.s (62), ctx.s (kRowHeight), "Program", dw::Align::left);
            const auto tl = at (77, top);
            const auto br = at (337, top + kRowHeight);
            if (! pending) rectangles.emplace ("program", ImVec4 { tl.x, tl.y, br.x, br.y });
            const int current = programs.selected;
            std::vector<ImVec4> items;
            if (formCombo (ctx, "##program", tl, br, programs.items.data(), programs.count(),
                           programs.selected, ! pending, &items))
            {
                const int chosen = std::exchange (programs.selected, current);
                startLoad (status, actions.replace, programFiles[static_cast<std::size_t> (chosen)], -1);
            }
            programOpen = ! items.empty();
            for (std::size_t index = 0; index < items.size(); ++index)
                rectangles.emplace ("program:" + std::to_string (index), items[index]);
            top += kProgramRow;
        }

        if (skin)
        {
            const auto body = skin->preferredSize();
            const float fit = std::min ({ 1.0f, (width - 2.0f * kInset) / body.x,
                                          (size.y / ctx.scale - top - kInset) / body.y });
            if (fit <= 0.0f) return;
            ImGui::BeginDisabled (pending);
            skin->draw (ctx, at ((width - body.x * fit) * 0.5f, top),
                { [proc] (int cc) { return proc->getHDCC (cc); },
                  [proc] (int cc, float value) { proc->setHDCC (cc, value); } }, fit);
            ImGui::EndDisabled();
            return;
        }

        if (presetIds.size() > 1)
        {
            formLabel (ctx, at (kInset, top), ctx.s (62), ctx.s (kRowHeight), "Preset", dw::Align::left);
            drawPresets (ctx, at (77, top), at (width - kInset, top + kRowHeight), pending);
            top += kProgramRow + 47.0f;
        }
        drawOverrides (ctx, at (kInset, top), width - 2.0f * kInset, *proc, pending);
    }

private:
    bool hasPrograms() const { return programs.count() > 1; }

    static void startLoad (const std::shared_ptr<SoundfontLoadStatus>& state,
                           const decltype (SoundfontEditorActions::replace)& replace,
                           const std::filesystem::path& file, int preset, std::string label = {})
    {
        state->error.clear();
        state->target = label.empty() ? file.filename().u8string() : std::move (label);
        replace (file, preset, [weak = std::weak_ptr<SoundfontLoadStatus> (state)] (bool ok, std::string error)
        {
            if (const auto live = weak.lock())
            {
                live->target.clear();
                if (! ok) live->error = std::move (error);
            }
        });
    }

    void drawPresets (dw::Context& ctx, ImVec2 tl, ImVec2 br, bool busy)
    {
        rectangles.emplace ("preset", ImVec4 { tl.x, tl.y, br.x, br.y });
        const auto wasOpen = presetOpen;
        ImGui::BeginDisabled (busy);
        ImGui::SetCursorScreenPos (tl);
        ImGui::SetNextItemWidth (br.x - tl.x);
        ImGui::SetNextWindowSizeConstraints ({ br.x - tl.x, 0 }, { br.x - tl.x, ctx.s (182) });
        presetOpen = beginTextCombo ("##presets");
        if (presetOpen)
        {
            if (! wasOpen)
            {
                filter.fill (0);
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth (-1.0f);
            ImGui::InputTextWithHint ("##preset-filter", "Filter presets", filter.data(), filter.size());
            const auto needle = dusk::text::toLowerCase (filter.data());
            std::vector<std::size_t> matches;
            for (std::size_t i = 0; i < presetLabels.size(); ++i)
                if (dusk::text::toLowerCase (presetLabels[i]).find (needle) != std::string::npos)
                    matches.push_back (i);

            static constexpr int columns = 2;
            if (ImGui::BeginTable ("##preset-grid", columns,
                                  ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_ScrollY, { 0, ctx.s (126) }))
            {
                const auto rows = (matches.size() + columns - 1) / columns;
                for (std::size_t row = 0; row < rows; ++row)
                {
                    ImGui::TableNextRow();
                    for (int column = 0; column < columns; ++column)
                    {
                        const auto cell = rows * static_cast<std::size_t> (column) + row;
                        if (cell >= matches.size()) break;
                        ImGui::TableSetColumnIndex (column);
                        const auto index = matches[cell];
                        ImGui::PushID (static_cast<int> (index));
                        if (textSelectable ("##preset", presetLabels[index], presetLabels[index] == presetLabel))
                        {
                            ImGui::CloseCurrentPopup();
                            startLoad (status, actions.replace, path, presetIds[index], presetLabels[index]);
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();
            }
            ImGui::EndCombo();
        }
        comboPreviewText (presetLabel);
        ImGui::EndDisabled();
    }

    void drawOverrides (dw::Context& ctx, ImVec2 origin, float width, DuskMultisampleProcessor& proc, bool busy)
    {
        auto& values = proc.getOverrides();
        const float column = width / 3.0f;
        ImGui::BeginDisabled (busy);
        ctx.entry = busy ? nullptr : &entry;
        dw::ValueCodec codec;
        codec.parse = [] (const char* input, float& value, void*)
        {
            char* end = nullptr;
            value = std::strtof (input, &end);
            return end != input && std::isfinite (value);
        };
        const auto knob = [&] (int index, const char* id, const char* name, float current,
                               dw::Range range, float initial, const char* format)
        {
            const auto left = origin.x + ctx.s (column * static_cast<float> (index));
            const ImVec2 centre { left + ctx.s (column * 0.5f), origin.y + ctx.s (52) };
            formLabel (ctx, { left, origin.y }, ctx.s (column), ctx.s (18), name, dw::Align::centre);
            ImGui::PushID (id);
            auto value = dw::knob (ctx, "##knob", centre, ctx.s (29), current, range, initial, {});
            const auto precise = dusk::text::format (format, static_cast<double> (value.value));
            const auto typed = dw::valueEntry (ctx, "##value", { left + ctx.s (24), origin.y + ctx.s (86) },
                { left + ctx.s (column - 24), origin.y + ctx.s (104) }, value.value, precise.c_str(), codec);
            if (typed.committed)
            {
                value.value = range.snap (typed.value);
                value.changed = true;
            }
            ImGui::PopID();
            const auto radius = ctx.s (29);
            rectangles.emplace (id, ImVec4 { centre.x - radius, centre.y - radius,
                                              centre.x + radius, centre.y + radius });
            return value;
        };
        static constexpr auto order = std::memory_order_relaxed;
        const auto volume = knob (0, "volume", "Volume", values.masterVolDb.load (order),
                                  dw::Range { -60.0f, 12.0f }.withInterval (0.01f), 0.0f, "%.2f dB");
        if (volume.changed) values.masterVolDb.store (volume.value, order);
        const auto tune = knob (1, "tune", "Tune", values.masterTuneCents.load (order),
                                dw::Range { -100.0f, 100.0f }.withInterval (0.01f), 0.0f, "%.2f c");
        if (tune.changed) values.masterTuneCents.store (tune.value, order);
        dw::Range voices { 1.0f, 256.0f };
        voices.interval = 1.0f;
        const auto polyphony = knob (2, "polyphony", "Polyphony",
                                     static_cast<float> (values.polyphony.load (order)), voices, 64.0f, "%.0f");
        if (polyphony.changed) proc.setPolyphony (static_cast<int> (std::lround (polyphony.value)));
        ImGui::EndDisabled();
        const auto regions = "Regions: " + std::to_string (proc.getNumRegions());
        formLabel (ctx, { origin.x, origin.y + ctx.s (120) }, ctx.s (width), ctx.s (18),
                   regions.c_str(), dw::Align::left);
    }

    SoundfontEditorActions actions;
    std::shared_ptr<SoundfontLoadStatus> status;
    std::unique_ptr<AriaSkin> skin;
    std::filesystem::path path;
    ComboModel programs;
    std::vector<std::filesystem::path> programFiles;
    std::vector<int> presetIds;
    std::vector<std::string> presetLabels;
    std::string presetLabel;
    std::array<char, 128> filter {};
    dw::EntryState entry;
    bool presetOpen = false;
    bool programOpen = false;
    bool dismissLists = false;
    std::map<std::string, ImVec4> rectangles;
};
} // namespace

std::unique_ptr<DuskPanelView> makeSoundfontEditor (SoundfontEditorActions actions)
{
    return std::make_unique<SoundfontEditor> (std::move (actions));
}
} // namespace duskstudio::imgui
