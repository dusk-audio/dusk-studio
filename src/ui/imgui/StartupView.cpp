#include "StartupView.h"
#include "DuskTheme.h"
#include "PanelText.h"
#include "../LocalTimeText.h"
#include "../../engine/audiofile/FileReader.h"
#include "../../foundation/Fs.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <string>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iterator>
#include <system_error>
#include <utility>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;

// StartupDialog::resized()'s geometry, in design pixels.
constexpr float kPanelW = 720.0f;
constexpr float kPanelH = 460.0f;
constexpr float kSidebarW = 100.0f;
constexpr float kFooterH = 52.0f;
constexpr float kBrandIconH = 80.0f;
constexpr float kWordmarkH = 14.0f;
constexpr float kTabH = 36.0f;
constexpr float kHeadingH = 22.0f;
constexpr float kTemplateRowH = 34.0f;
constexpr float kBannerH = 24.0f;
constexpr float kRowH = 24.0f;
constexpr float kHeaderRowH = 22.0f;
constexpr float kFooterButtonW = 90.0f;

// The blink draws the eye, then the badge settles on steady amber rather than
// strobing for as long as the dialog is open.
constexpr auto kBlinkInterval = std::chrono::milliseconds (500);
constexpr int kMaxBlinks = 10;

ImU32 rgba (unsigned int hex)
{
    return IM_COL32 ((hex >> 24) & 0xff, (hex >> 16) & 0xff, (hex >> 8) & 0xff, hex & 0xff);
}

struct StartupColours
{
    ImU32 background, sidebar, border, heading, text, muted, accent, banner, active, button, disabled;
};

StartupColours startupColours (const dw::Theme& theme)
{
    if (isLightTheme (theme))
        return { theme.panelFill, theme.buttonOff, theme.panelBorder, theme.textBright, theme.textValue,
                 theme.textDim, rgba (0x174572ff), consolePalette (true).compGold, theme.fieldFill,
                 theme.buttonOff, theme.panelFill };
    return { rgba (0x202024ff), rgba (0x181820ff), rgba (0x32323aff), rgba (0xe8e8e8ff),
             rgba (0xb0b0b8ff), rgba (0x707078ff), rgba (0x80b0ffff), rgba (0xe0a050ff),
             rgba (0x282830ff), rgba (0x2a2a30ff), rgba (0x28303aff) };
}

const ImU32 selection = rgba (0x305a82ff);
const ImU32 selectionText = rgba (0xe8e8e8ff);

ImVec2 centre (ImVec2 tl, ImVec2 br)
{
    return ImVec2 ((tl.x + br.x) * 0.5f, (tl.y + br.y) * 0.5f);
}

struct Column
{
    const char* title;
    float width;   // design pixels; the name column takes what is left
};

const Column kColumns[] = {
    { "Session Name", 0.0f },
    { "Sample Rate", 100.0f },
    { "File Resolution", 120.0f },
    { "Last Modified", 140.0f }
};

std::string formatSampleRate (double sampleRate)
{
    if (sampleRate <= 0.0)
        return {};
    // Whole kHz when round (48000 reads "48 kHz"), one decimal otherwise.
    const double khz = sampleRate / 1000.0;
    char buffer[24];
    if (std::abs (khz - std::round (khz)) < 0.05)
        std::snprintf (buffer, sizeof buffer, "%d kHz", static_cast<int> (std::round (khz)));
    else
        std::snprintf (buffer, sizeof buffer, "%.1f kHz", khz);
    return buffer;
}

std::string formatBitDepth (int bits, bool isFloat)
{
    if (bits <= 0)
        return {};
    return std::to_string (bits) + "-bit" + (isFloat ? " float" : "");
}

// The folder's own time moves whenever a file inside it is created or removed, as
// every autosave's temp-file-and-rename does, so it dates the save only as a last
// resort. A folder never saved dates its autosave, the state a recovery would open.
std::filesystem::path savedStateOf (const std::filesystem::path& sessionDir)
{
    std::error_code error;
    if (! std::filesystem::is_directory (sessionDir, error))
        return sessionDir;
    for (const char* name : { "session.json", "session.json.autosave" })
    {
        auto file = sessionDir / name;
        if (std::filesystem::is_regular_file (file, error))
            return file;
    }
    return sessionDir;
}

std::string formatLastModified (const std::filesystem::path& sessionDir)
{
    std::error_code error;
    const auto written = std::filesystem::last_write_time (savedStateOf (sessionDir), error);
    if (error)
        return {};

    // No portable file_clock to system_clock conversion before C++20, so the epoch
    // difference is measured rather than assumed.
    const auto now = std::filesystem::file_time_type::clock::now();
    const auto age = std::chrono::duration_cast<std::chrono::seconds> (now - written);
    return localMinuteText (std::chrono::system_clock::to_time_t (std::chrono::system_clock::now() - age));
}

void inferAudioFormat (const std::filesystem::path& sessionDir, std::string& sampleRate,
                       std::string& bitDepth)
{
    std::error_code error;
    const auto audioDir = sessionDir / "audio";
    if (! std::filesystem::is_directory (audioDir, error))
        return;

    std::filesystem::path candidate;
    auto iterator = std::filesystem::directory_iterator (audioDir, error);
    const auto scanSucceeded = dusk::fs::walkDirectoryEntries (
        std::move (iterator), error, [&] (const std::filesystem::directory_entry& entry)
    {
        std::error_code inspectionError;
        if (! entry.is_regular_file (inspectionError) || inspectionError)
            return true;
        auto extension = entry.path().extension().u8string();
        std::transform (extension.begin(), extension.end(), extension.begin(),
                        [] (unsigned char c) { return static_cast<char> (std::tolower (c)); });
        if (extension == ".wav")
        {
            candidate = entry.path();
            return false;
        }
        if (candidate.empty()
            && (extension == ".flac" || extension == ".aiff" || extension == ".aif"))
            candidate = entry.path();
        return true;
    });
    if (! scanSucceeded || candidate.empty())
        return;

    const auto reader = dusk::audio::FileReader::open (candidate);
    if (reader == nullptr)
        return;
    const auto& info = reader->info();
    sampleRate = formatSampleRate (info.sampleRate);
    bitDepth = formatBitDepth (info.bitsPerSample, info.isFloat);
}

class StartupViewImpl final : public StartupView
{
public:
    bool followsAppearance() const override { return true; }

    StartupViewImpl (std::vector<RecentSession> recentSessions,
                     std::vector<std::string> templates, const unsigned char* brandRgba,
                     int brandW, int brandH, std::function<void()> downloads)
        : recents (std::move (recentSessions)), templateNames (std::move (templates)),
          brandPixels (brandRgba),
          brandWidth (brandW), brandHeight (brandH), openDownloads (std::move (downloads))
    {
        // The newest session is selected on open so Enter or Open works without an
        // extra click.
        selectedRow = recents.empty() ? -1 : 0;
    }

    ImVec2 preferredSize() const override { return ImVec2 (kPanelW, kPanelH); }

    void setUpdateAvailable (const std::string& tagName) override
    {
        updateBanner = "Update available: " + tagName + "  -  click to download";
        bannerShown = std::chrono::steady_clock::now();
    }

    std::optional<std::uint64_t> liveStamp() override
    {
        return StampHash {}.add (showTemplates).add (selectedRow).add (scrollRow)
                           .add (updateBanner).add (bannerLit()).value;
    }

    void reserveAtlasImages (ImFontAtlas& atlas) override
    {
        brand.reserve (atlas, brandPixels, brandWidth, brandHeight);
    }

    void rasteriseAtlasImages (ImFontAtlas& atlas) override
    {
        brand.rasterise (atlas);
    }

    // Escape skips the dialog rather than only closing it: the bootstrap default
    // session is what the DAW opens with, which is what skipping means.
    bool escapeDismisses() const override { return false; }

    bool keepsKey (const KeyChord& chord) const override
    {
        static constexpr ImGuiKey kept[] { ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_Enter,
                                           ImGuiKey_KeypadEnter, ImGuiKey_Escape };
        return ! chord.command() && ! chord.alt
            && std::find (std::begin (kept), std::end (kept), chord.key) != std::end (kept);
    }

    bool marksMissingGlyphs() const override { return true; }
    GlyphTally nameGlyphsForScenario() const override { return drawnNameGlyphs; }

    // Reported once. The choice itself has to survive for the host to read it from
    // the dismissed callback, and the teardown it starts takes a couple of event-pump
    // ticks - long enough to re-report and run the action twice.
    bool takeDismissRequest() override
    {
        if (action == StartupAction::none || reported)
            return false;
        reported = true;
        return true;
    }

    int selectedRecent() const override { return selectedRow; }

    bool controlPointForScenario (const std::string& control, ImVec2& point, float) const override
    {
        const auto indexed = [&control] (const char* prefix, const std::vector<ImVec2>& points,
                                         ImVec2& out)
        {
            const std::string head (prefix);
            if (control.compare (0, head.size(), head) != 0)
                return false;
            const auto index = static_cast<std::size_t> (std::atoi (control.c_str() + head.size()));
            if (index >= points.size())
                return false;
            out = points[index];
            return true;
        };
        if (control == "tab-recent") point = scenarioTabs[0];
        else if (control == "tab-open") point = scenarioTabs[1];
        else if (control == "tab-new") point = scenarioTabs[2];
        else if (control == "open") point = scenarioOpen;
        else if (control == "quit") point = scenarioQuit;
        else if (! indexed ("row:", scenarioRows, point)
                 && ! indexed ("template:", scenarioTemplates, point)) return false;
        return point.x > 0.0f;
    }

    StartupAction chosenAction() const override { return action; }
    const std::string& chosenPath() const override { return path; }
    int chosenTemplate() const override { return selectedTemplate; }

    void draw (dw::Context& ctx, ImVec2 origin, ImVec2 size) override
    {
        colours = startupColours (*ctx.theme);
        const float scale = ctx.scale;
        const ImVec2 br (origin.x + size.x, origin.y + size.y);
        ctx.dl->AddRectFilled (origin, br, colours.background);
        scenarioRows.assign (recents.size(), ImVec2());
        nameGlyphs = {};
        scenarioTemplates.assign (templateNames.size(), ImVec2());

        const float sidebarRight = origin.x + scale * kSidebarW;
        ctx.dl->AddRectFilled (origin, ImVec2 (sidebarRight, br.y), colours.sidebar);
        ctx.dl->AddLine (ImVec2 (sidebarRight - scale, origin.y),
                         ImVec2 (sidebarRight - scale, br.y), colours.border, scale);

        const float footerTop = br.y - scale * kFooterH;
        ctx.dl->AddLine (ImVec2 (sidebarRight, footerTop), ImVec2 (br.x, footerTop),
                         colours.border, scale);
        ctx.dl->AddRect (origin, br, colours.border, 0.0f, 0, scale);

        drawSidebar (ctx, origin, sidebarRight);
        drawFooter (ctx, footerTop, br);
        drawMain (ctx, ImVec2 (sidebarRight, origin.y), ImVec2 (br.x, footerTop));

        handleKeys (ctx);
        drawnNameGlyphs = nameGlyphs;
    }

private:
    StartupColours colours {};

    void drawSidebar (dw::Context& ctx, ImVec2 origin, float right)
    {
        const float scale = ctx.scale;
        const float left = origin.x + scale * 8.0f;
        const float width = (right - scale * 8.0f) - left;
        float y = origin.y + scale * 12.0f;

        brand.draw (*ctx.dl, ImVec2 (left, y), ImVec2 (left + width, y + scale * kBrandIconH));
        y += scale * (kBrandIconH + 4.0f);

        dw::text (ctx, ctx.fonts->pill, scale * 10.0f, ImVec2 (left, y), width,
                  colours.text, "DUSK STUDIO");
        y += scale * (kWordmarkH + 16.0f);

        // RECENT and NEW are panels this dialog draws; OPEN is the action it
        // names and dismisses for.
        if (drawTab (ctx, 0, "##tab-recent", ImVec2 (left, y), width, "RECENT", ! showTemplates))
            showTemplates = false;
        y += scale * kTabH;
        if (drawTab (ctx, 1, "##tab-open", ImVec2 (left, y), width, "OPEN", false))
            action = StartupAction::openFile;
        y += scale * kTabH;
        if (drawTab (ctx, 2, "##tab-new", ImVec2 (left, y), width, "NEW", showTemplates))
            showTemplates = true;
    }

    bool drawTab (dw::Context& ctx, std::size_t tab, const char* id, ImVec2 at, float width,
                  const char* label, bool active)
    {
        dw::ButtonStyle style;
        style.offFill = active ? colours.active : colours.sidebar;
        style.onFill = colours.active;
        style.offText = active ? colours.accent : colours.text;
        style.onText = colours.accent;
        style.fontSize = 11.0f;
        style.rounding = 0.0f;
        const ImVec2 br (at.x + width, at.y + ctx.scale * kTabH);
        scenarioTabs[tab] = centre (at, br);
        return dw::textButton (ctx, id, at, br, label, active, style).clicked;
    }

    void drawFooter (dw::Context& ctx, float top, ImVec2 br)
    {
        const float scale = ctx.scale;
        const float buttonTop = top + scale * 10.0f;
        const float buttonBottom = br.y - scale * 10.0f;
        float right = br.x - scale * 16.0f;

        dw::ButtonStyle open;
        open.offFill = selection;
        open.onFill = selection;
        open.offText = selectionText;
        open.onText = selectionText;
        open.fontSize = 12.0f;

        const bool canOpen = selectedRow >= 0 && selectedRow < static_cast<int> (recents.size());
        if (! canOpen)
        {
            open.offFill = colours.disabled;
            open.offText = colours.muted;
        }
        const ImVec2 openTl (right - scale * kFooterButtonW, buttonTop);
        const ImVec2 openBr (right, buttonBottom);
        scenarioOpen = centre (openTl, openBr);
        if (dw::textButton (ctx, "##open", openTl, openBr, "Open", false, open).clicked
            && canOpen)
            openSelected();

        right -= scale * (kFooterButtonW + 8.0f);

        dw::ButtonStyle quit;
        quit.offFill = colours.button;
        quit.onFill = colours.button;
        quit.offText = colours.heading;
        quit.onText = colours.heading;
        quit.fontSize = 12.0f;
        const ImVec2 quitTl (right - scale * kFooterButtonW, buttonTop);
        const ImVec2 quitBr (right, buttonBottom);
        scenarioQuit = centre (quitTl, quitBr);
        if (dw::textButton (ctx, "##quit", quitTl, quitBr, "Quit", false, quit).clicked)
            action = StartupAction::quit;
    }

    void drawMain (dw::Context& ctx, ImVec2 tl, ImVec2 br)
    {
        const float scale = ctx.scale;
        const float left = tl.x + scale * 16.0f;
        const float right = br.x - scale * 16.0f;
        float y = tl.y + scale * 12.0f;

        if (! updateBanner.empty())
        {
            drawUpdateBanner (ctx, ImVec2 (left, y), right - left);
            y += scale * (kBannerH + 6.0f);
        }

        if (showTemplates)
        {
            drawTemplates (ctx, ImVec2 (left, y), ImVec2 (right, br.y));
            return;
        }

        dw::text (ctx, ctx.fonts->title, scale * 16.0f, ImVec2 (left, y), right - left,
                  colours.heading, "Recent Sessions", dw::Align::left);
        y += scale * (kHeadingH + 8.0f);

        if (recents.empty())
        {
            dw::text (ctx, ctx.fonts->band, scale * 13.0f,
                      ImVec2 (left, (y + br.y) * 0.5f), right - left, colours.muted,
                      "No recent sessions yet.");
            return;
        }

        drawTable (ctx, ImVec2 (left, y), ImVec2 (right, br.y - scale * 12.0f));
    }

    // The starting points, at the moment the first session is made. Picking one
    // dismisses; the host then names the session and stamps the choice onto it.
    void drawTemplates (dw::Context& ctx, ImVec2 tl, ImVec2 br)
    {
        const float scale = ctx.scale;
        float y = tl.y;

        dw::text (ctx, ctx.fonts->title, scale * 16.0f, ImVec2 (tl.x, y), br.x - tl.x,
                  colours.heading, "New Session", dw::Align::left);
        y += scale * (kHeadingH + 4.0f);

        dw::text (ctx, ctx.fonts->band, scale * 12.0f, ImVec2 (tl.x, y), br.x - tl.x,
                  colours.muted, "Start from:", dw::Align::left);
        y += scale * (kHeadingH + 4.0f);

        for (int i = 0; i < (int) templateNames.size(); ++i)
        {
            const ImVec2 rowTl (tl.x, y);
            const ImVec2 rowBr (br.x, y + scale * kTemplateRowH);

            dw::ButtonStyle style;
            style.offFill = colours.sidebar;
            style.onFill = colours.active;
            style.offText = colours.text;
            style.onText = colours.accent;
            style.fontSize = 13.0f;
            style.rounding = 2.0f;

            scenarioTemplates[static_cast<std::size_t> (i)] = centre (rowTl, rowBr);
            if (dw::textButton (ctx, ("##template-" + std::to_string (i)).c_str(),
                                rowTl, rowBr, templateNames[(size_t) i].c_str(),
                                false, style).clicked)
            {
                selectedTemplate = i;
                action = StartupAction::newSession;
            }
            y += scale * (kTemplateRowH + 6.0f);
        }
    }

    bool bannerLit() const
    {
        if (updateBanner.empty()) return false;
        const auto phase = (std::chrono::steady_clock::now() - bannerShown) / kBlinkInterval;
        return phase >= kMaxBlinks || phase % 2 == 0;
    }

    void drawUpdateBanner (dw::Context& ctx, ImVec2 at, float width)
    {
        const float scale = ctx.scale;
        const ImVec2 br (at.x + width, at.y + scale * kBannerH);

        if (dw::hitArea (ctx, "##update-banner", at, br)
            && ImGui::IsMouseClicked (ImGuiMouseButton_Left) && openDownloads)
            openDownloads();

        dw::text (ctx, ctx.fonts->band, scale * 12.0f,
                  ImVec2 (at.x, at.y + scale * 5.0f), width,
                  bannerLit() ? colours.banner : colours.muted, updateBanner.c_str(),
                  dw::Align::left);
    }

    void drawTable (dw::Context& ctx, ImVec2 tl, ImVec2 br)
    {
        const float scale = ctx.scale;
        auto& dl = *ctx.dl;

        float fixed = 0.0f;
        for (const auto& column : kColumns)
            fixed += column.width * scale;
        const float nameW = std::max (scale * 80.0f, (br.x - tl.x) - fixed);

        const float headerBottom = tl.y + scale * kHeaderRowH;
        dl.AddRectFilled (tl, ImVec2 (br.x, headerBottom), colours.sidebar);
        float x = tl.x;
        for (const auto& column : kColumns)
        {
            const float w = column.width > 0.0f ? column.width * scale : nameW;
            dw::text (ctx, ctx.fonts->band, scale * 12.0f,
                      ImVec2 (x + scale * 8.0f, tl.y + scale * 4.0f), w - scale * 16.0f,
                      colours.text, column.title, dw::Align::left);
            x += w;
            if (x < br.x)
                dl.AddLine (ImVec2 (x, tl.y), ImVec2 (x, headerBottom), colours.border, scale);
        }
        dl.AddRect (tl, br, colours.border, 0.0f, 0, scale);

        const float rowsTop = tl.y + scale * kHeaderRowH;
        const float rowH = scale * kRowH;
        visibleRows = std::max (0, static_cast<int> ((br.y - rowsTop) / rowH));

        // The list scrolls under the pointer rather than growing a scrollbar: at
        // twenty visible rows a wheel is the only gesture that matters here. A hover
        // test, not a hit area: an item under the rows turns active on the press and
        // the rows then never see their click.
        if (ImGui::IsMouseHoveringRect (ImVec2 (tl.x, rowsTop), br))
        {
            // A trackpad reports fractions of a notch per frame, which truncate to no
            // rows at all, so the remainder carries over to the next frame.
            wheelRows += ImGui::GetIO().MouseWheel;
            const int rows = static_cast<int> (wheelRows);
            wheelRows -= static_cast<float> (rows);
            if (rows != 0)
                scrollRow = std::clamp (scrollRow - rows, 0,
                                        std::max (0, static_cast<int> (recents.size())
                                                         - visibleRows));
        }

        dl.PushClipRect (ImVec2 (tl.x + scale, rowsTop), ImVec2 (br.x - scale, br.y), true);
        for (int i = 0; i < visibleRows; ++i)
        {
            const int index = scrollRow + i;
            if (index >= static_cast<int> (recents.size()))
                break;

            const auto& row = recents[static_cast<std::size_t> (index)];
            const ImVec2 rowTl (tl.x + scale, rowsTop + rowH * static_cast<float> (i));
            const ImVec2 rowBr (br.x - scale, rowTl.y + rowH);
            const bool selected = index == selectedRow;
            dl.AddRectFilled (rowTl, rowBr, selected ? selection : colours.background);
            scenarioRows[static_cast<std::size_t> (index)] = centre (rowTl, rowBr);

            char id[32];
            std::snprintf (id, sizeof id, "##row%d", index);
            if (dw::hitArea (ctx, id, rowTl, rowBr))
            {
                if (ImGui::IsMouseClicked (ImGuiMouseButton_Left))
                    selectedRow = index;
                if (ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left))
                {
                    selectedRow = index;
                    openSelected();
                }
            }

            const auto name = panelText (row.name, nameFace (*ctx.fonts), scale * 13.0f, nameW - scale * 16.0f);
            const char* const cells[] = { name.c_str(), row.sampleRate.c_str(),
                                          row.bitDepth.c_str(), row.lastModified.c_str() };
            float cellX = rowTl.x;
            for (std::size_t c = 0; c < 4; ++c)
            {
                const float w = kColumns[c].width > 0.0f ? kColumns[c].width * scale : nameW;
                const char* const text = cells[c][0] != 0 ? cells[c] : "\xe2\x80\x94";
                ImFont* const font = c == 0 ? nameFace (*ctx.fonts) : ctx.fonts->band;
                dw::text (ctx, font, scale * 13.0f,
                          ImVec2 (cellX + scale * 8.0f, rowTl.y + scale * 5.0f),
                          w - scale * 16.0f, selected ? selectionText : colours.text,
                          text, dw::Align::left);
                if (c == 0)
                    nameGlyphs.add (font, text);
                cellX += w;
            }
        }
        dl.PopClipRect();
    }

    void handleKeys (const dw::Context& ctx)
    {
        if (! dw::shortcutsAvailable (ctx))
            return;

        if (ImGui::IsKeyPressed (ImGuiKey_Escape, false))
        {
            action = StartupAction::skip;
            return;
        }
        if (ImGui::IsKeyPressed (ImGuiKey_Enter, false)
            || ImGui::IsKeyPressed (ImGuiKey_KeypadEnter, false))
        {
            openSelected();
            return;
        }
        if (recents.empty())
            return;
        const int last = static_cast<int> (recents.size()) - 1;
        if (ImGui::IsKeyPressed (ImGuiKey_DownArrow, true))
            selectedRow = std::clamp (selectedRow + 1, 0, last);
        else if (ImGui::IsKeyPressed (ImGuiKey_UpArrow, true))
            selectedRow = std::clamp (selectedRow - 1, 0, last);
        else
            return;
        scrollToSelection();
    }

    // The arrows and the wheel share one offset, so a keyboard move has to pull the
    // window onto the row it selected - otherwise the selection walks off screen and
    // Enter opens a session the user cannot see.
    void scrollToSelection()
    {
        if (visibleRows < 1 || selectedRow < 0)
            return;
        wheelRows = 0.0f;
        scrollRow = std::clamp (scrollRow, std::max (0, selectedRow - visibleRows + 1),
                                selectedRow);
        scrollRow = std::clamp (scrollRow, 0,
                                std::max (0, static_cast<int> (recents.size()) - visibleRows));
    }

    void openSelected()
    {
        if (selectedRow < 0 || selectedRow >= static_cast<int> (recents.size()))
            return;
        path = recents[static_cast<std::size_t> (selectedRow)].path;
        action = StartupAction::openRecent;
    }

    std::vector<RecentSession> recents;
    std::vector<std::string> templateNames;
    bool showTemplates = false;
    int selectedTemplate = 0;
    const unsigned char* brandPixels = nullptr;
    int brandWidth = 0;
    int brandHeight = 0;
    std::function<void()> openDownloads;
    AtlasImage brand;
    std::string updateBanner;
    std::string path;
    StartupAction action = StartupAction::none;
    bool reported = false;
    int selectedRow = -1;
    int scrollRow = 0;
    float wheelRows = 0.0f;
    int visibleRows = 0;
    std::chrono::steady_clock::time_point bannerShown {};
    std::array<ImVec2, 3> scenarioTabs {};
    ImVec2 scenarioOpen {}, scenarioQuit {};
    std::vector<ImVec2> scenarioRows, scenarioTemplates;
    GlyphTally nameGlyphs, drawnNameGlyphs;
};
} // namespace

std::vector<RecentSession> scanRecentSessions (const std::vector<std::filesystem::path>& paths)
{
    std::vector<RecentSession> rows;
    rows.reserve (paths.size());
    for (const auto& path : paths)
    {
        RecentSession row;
        // u8string, not string: the recents file stores UTF-8 and RecentSessions reads
        // it back through u8path, but native_string() on Windows is the ANSI code page.
        // The row is drawn as UTF-8 and handed back as a UTF-8 file path, so anything
        // outside ASCII would come back mangled and fail to load.
        row.path = path.u8string();
        row.name = path.filename().u8string();
        row.lastModified = formatLastModified (path);
        inferAudioFormat (path, row.sampleRate, row.bitDepth);
        rows.push_back (std::move (row));
    }
    return rows;
}

std::unique_ptr<StartupView> makeStartupView (std::vector<RecentSession> recents,
                                              std::vector<std::string> templateNames,
                                              const unsigned char* brandRgba,
                                              int brandWidth, int brandHeight,
                                              std::function<void()> openDownloads)
{
    return std::unique_ptr<StartupView> (
        new StartupViewImpl (std::move (recents), std::move (templateNames), brandRgba,
                             brandWidth, brandHeight, std::move (openDownloads)));
}
} // namespace duskstudio::imgui
