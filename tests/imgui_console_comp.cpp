#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/CompModeMap.h"
#include "engine/Transport.h"
#include "foundation/MenuModel.h"
#include "session/MidiBindings.h"
#include "session/Session.h"
#include "ui/console/BusStripView.h"
#include "ui/console/ChannelStripView.h"
#include "ui/console/CompFacePalette.h"
#include "ui/console/CompSection.h"
#include "ui/console/ConsoleController.h"
#include "ui/console/ConsoleMenus.h"
#include "ui/console/ConsoleModel.h"
#include "ui/console/ConsoleParameters.h"
#include "ui/console/ConsoleSemantics.h"
#include "ui/console/EqSection.h"
#include "ui/console/MasterStripView.h"
#include "ui/console/SendsSection.h"
#include "ui/console/StripLayout.h"
#include "ui/console/TapeModule.h"
#include "ui/imgui/DuskTheme.h"
#include "ui/imgui/PanelText.h"
#include "TestConsoleTape.h"

#include <DuskWidgets.hpp>
#include <src/Resources.hpp>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

// The compressor faces drawn headlessly on a channel strip, a bus and the master:
// what is asserted is what they write to the session through the console
// controller, which menus and editors they ask for, and where they say their
// controls are.

namespace dw = DuskWidgets;
using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;

namespace
{
constexpr int kTrack = 2;
constexpr int kBus = 1;

class CompRig
{
public:
    explicit CompRig (bool compact = false)
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.DisplaySize = ImVec2 (4000.0f, 2400.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        ImFont* const font = io.Fonts->Fonts.front();
        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;
        fonts.captionBold = fonts.labelBold = fonts.pillBold = fonts.titleBold = fonts.valueBold = font;

        model.userCompact = compact;
        controller.emplace (*session, model, transport, [] { return 48000.0; });
        services.toggleEditor = [this] (EditorRef editor)
        {
            editors.push_back (editor);
            editorUp = ! editorUp;
        };
        services.editorOpen = [this] (EditorRef) { return editorUp; };
        services.compText.text = [] (CompStage, CompParamId, float value)
        {
            char text[32];
            std::snprintf (text, sizeof (text), "v%.2f", static_cast<double> (value));
            return std::string (text);
        };
        services.compText.parse = [] (CompStage, CompParamId, const std::string& text, float& value)
        {
            char* end = nullptr;
            value = std::strtof (text.c_str(), &end);
            return end != text.c_str();
        };

        channel.setSection (StripSlot::comp, std::make_unique<CompSection>());
        bus.setCompSection (std::make_unique<BusCompSection>());
        master.setSection (MasterSlot::comp, std::make_unique<MasterCompSection>());

        ConsoleFramesInput input;
        input.width = 1600;
        input.height = 900;
        const auto frames = layoutConsoleFrames (input);
        channelArea = frames.channel[(size_t) kTrack];
        busArea = frames.bus[(size_t) kBus];
        masterArea = frames.master;
    }

    ~CompRig() { ImGui::DestroyContext (context); }

    void frame (const dw::Theme* theme = nullptr)
    {
        model.sample (*session, Clock::now(), 1.0f / 60.0f);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos (ImVec2 (0.0f, 0.0f));
        ImGui::SetNextWindowSize (ImGui::GetIO().DisplaySize);
        ImGui::Begin ("##console", nullptr,
                      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                          | ImGuiWindowFlags_NoScrollbar);
        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = theme != nullptr ? theme : &imgui::consolePalette().widgets;
        ctx.fonts = &fonts;
        ctx.drag = &drag;
        ctx.entry = &entry;

        bounds.clear();
        ConsoleFrame console { ctx, *session, model, *controller, services,
                               [this] (dusk::MenuModel menu, float, float) { menus.push_back (std::move (menu)); },
                               bounds, ImVec2 (0.0f, 0.0f), 1.0f, interactive, nullptr };
        channel.draw (console, channelArea);
        bus.draw (console, busArea);
        master.draw (console, masterArea);
        ImGui::End();
        ImGui::Render();
    }

    Rect boundsOf (const std::string& id) const
    {
        const auto it = bounds.find (id);
        INFO (id);
        REQUIRE (it != bounds.end());
        return it->second;
    }

    void pressAt (ImVec2 at, ImGuiMouseButton button = ImGuiMouseButton_Left)
    {
        ImGui::GetIO().AddMousePosEvent (at.x, at.y);
        frame();
        frame();
        ImGui::GetIO().AddMouseButtonEvent (button, true);
        frame();
        ImGui::GetIO().AddMouseButtonEvent (button, false);
        frame();
        frame();
    }

    ImVec2 centreOf (const std::string& id) const
    {
        const auto r = boundsOf (id);
        return { static_cast<float> (r.x) + static_cast<float> (r.w) * 0.5f,
                 static_cast<float> (r.y) + static_cast<float> (r.h) * 0.5f };
    }

    void click (const std::string& id, ImGuiMouseButton button = ImGuiMouseButton_Left)
    {
        pressAt (centreOf (id), button);
    }

    // The dial of a knob cell: below its caption, above its readout.
    ImVec2 dialOf (const std::string& id) const
    {
        const auto r = boundsOf (id);
        return { static_cast<float> (r.x) + static_cast<float> (r.w) * 0.5f,
                 static_cast<float> (r.bottom()) - 10.0f - static_cast<float> (kCompDialHeight) * 0.5f };
    }

    void doubleClickAt (ImVec2 at)
    {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent (at.x, at.y);
        frame();
        for (int i = 0; i < 2; ++i)
        {
            io.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
            frame();
            if (i == 1) frame();
            io.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
            frame();
        }
        frame();
    }

    void dragUp (ImVec2 from, float pixels)
    {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent (from.x, from.y);
        frame();
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
        frame();
        for (int step = 1; step <= 8; ++step)
        {
            io.AddMousePosEvent (from.x, from.y - pixels * static_cast<float> (step) / 8.0f);
            frame();
        }
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
        frame();
        frame();
    }

    void type (const std::string& id, const char* text)
    {
        const auto r = boundsOf (id);
        pressAt ({ static_cast<float> (r.x) + static_cast<float> (r.w) * 0.5f, static_cast<float> (r.bottom()) - 4.0f });
        frame();
        ImGui::GetIO().AddInputCharactersUTF8 (text);
        frame();
        ImGui::GetIO().AddKeyEvent (ImGuiKey_Enter, true);
        frame();
        ImGui::GetIO().AddKeyEvent (ImGuiKey_Enter, false);
        frame();
        frame();
    }

    // The rest of a learn menu's first item: the target it arms.
    int learnTargetOf (const dusk::MenuModel& menu)
    {
        const auto* learn = menu.findText ("MIDI Learn (this track)...");
        REQUIRE (learn != nullptr);
        REQUIRE (learn->action);
        learn->action();
        return session->midiLearnPending.load();
    }

    ChannelStripParams& strip() { return session->track (kTrack).strip; }

    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
    dw::EntryState entry;
    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    std::optional<ConsoleController> controller;
    StripServices services;
    ChannelStripView channel { kTrack };
    BusStripView bus { kBus };
    MasterStripView master;
    ControlBounds bounds;
    Rect channelArea, busArea, masterArea;
    bool interactive = true;

    std::vector<dusk::MenuModel> menus;
    std::vector<EditorRef> editors;
    bool editorUp = false;
};

const std::string kTrackPrefix = "track." + std::to_string (kTrack) + ".";
const std::string kBusPrefix = "bus." + std::to_string (kBus) + ".";

std::set<std::string> compIds (const ControlBounds& bounds, const std::string& prefix)
{
    std::set<std::string> out;
    for (const auto& [id, r] : bounds)
        if (id.rfind (prefix + "comp", 0) == 0 || id == prefix + "gr") out.insert (id);
    return out;
}

std::set<std::string> semanticIds (const ConsoleSemantics& semantics, const std::string& prefix)
{
    std::set<std::string> out;
    for (const auto& node : semantics.nodes())
        if (node.id.rfind (prefix + "comp", 0) == 0 || node.id == prefix + "gr") out.insert (node.id);
    return out;
}
} // namespace

TEST_CASE ("Native COMP faces: every control drawn is a console semantics node, and the other way round",
           "[console][imgui][comp]")
{
    for (const int mode : { comp::kOptoMode, comp::kFetMode, comp::kVcaMode })
    {
        CompRig rig;
        rig.strip().compMode.store (mode);
        rig.frame();
        rig.frame();
        ConsoleSemantics semantics { *rig.session, rig.model, *rig.controller };
        INFO ("mode " << mode);
        CHECK (compIds (rig.bounds, kTrackPrefix) == semanticIds (semantics, kTrackPrefix));
        if (mode == comp::kOptoMode)
        {
            CHECK (compIds (rig.bounds, kBusPrefix) == semanticIds (semantics, kBusPrefix));
            CHECK (compIds (rig.bounds, "master.") == semanticIds (semantics, "master."));
        }
        for (const auto& id : compIds (rig.bounds, kTrackPrefix))
        {
            INFO (id);
            const auto r = rig.boundsOf (id);
            CHECK_FALSE (r.isEmpty());
            CHECK (r.x >= rig.channelArea.x);
            CHECK (r.right() <= rig.channelArea.right());
        }
    }

    CompRig rig;
    rig.strip().compMode.store (comp::kFetMode);
    REQUIRE (rig.session->setTrackKeySource (kTrack, 0));
    REQUIRE (rig.session->setBusKeySource (kBus, 0));
    rig.frame();
    rig.frame();
    ConsoleSemantics semantics { *rig.session, rig.model, *rig.controller };
    CHECK (compIds (rig.bounds, kTrackPrefix) == semanticIds (semantics, kTrackPrefix));
    CHECK (compIds (rig.bounds, kBusPrefix) == semanticIds (semantics, kBusPrefix));
    for (const auto& prefix : { kTrackPrefix, kBusPrefix })
    {
        const auto badge = rig.boundsOf (prefix + "comp.key");
        const auto editor = rig.boundsOf (prefix + "comp.editor");
        CHECK (editor.right() <= badge.x);
        CHECK (badge.y >= editor.y);
        CHECK (badge.bottom() <= editor.bottom());
    }
    const auto key = semantics.find (kTrackPrefix + "comp.key");
    REQUIRE (key.has_value());
    CHECK (key->valueText == "Track 1");
    CHECK (offers (key->actions, Action::showMenu));
}

TEST_CASE ("Native COMP faces: the sidechain badge is always there and its click picks the source",
           "[console][imgui][comp]")
{
    CompRig rig;
    rig.frame();
    rig.frame();
    ConsoleSemantics semantics { *rig.session, rig.model, *rig.controller };
    const auto key = semantics.find (kTrackPrefix + "comp.key");
    REQUIRE (key.has_value());
    CHECK (key->valueText == "None");
    CHECK_FALSE (rig.boundsOf (kBusPrefix + "comp.key").isEmpty());

    rig.click (kTrackPrefix + "comp.key");
    REQUIRE (rig.menus.size() == 1);
    const auto menu = rig.menus.front();
    CHECK (menu.dropdown.visibleRows == 8);
    CHECK (menu.dropdown.anchorHeight == rig.boundsOf (kTrackPrefix + "comp.key").h);
    CHECK (menu.find (menus::kCompKeyNone)->ticked);
    CHECK (menu.findText ("SC Listen") != nullptr);
    CHECK (menu.findText ("Key source") == nullptr);
    const int source = (kTrack + 1) % SessionLayout::kNumTracks;
    CHECK (menu.trigger (menus::kCompKeyTrack + source));
    CHECK (rig.strip().compKeySource.load() == source);

    rig.click (kBusPrefix + "comp.key");
    REQUIRE (rig.menus.size() == 2);
    CHECK (rig.menus.back().dropdown.visibleRows == 8);
    CHECK (rig.menus.back().dropdown.anchorHeight == rig.boundsOf (kBusPrefix + "comp.key").h);
}

TEST_CASE ("Compressor editor: the SIDECHAIN button names the source track and lights while one is set",
           "[console][comp]")
{
    Session session;
    const auto none = menus::sidechainButtonFace (session, ChannelStripParams::kNoKeySource);
    CHECK (none.caption == "SIDECHAIN");
    CHECK_FALSE (none.lit);
    const auto unnamed = menus::sidechainButtonFace (session, 5);
    CHECK (unnamed.caption == "SC Track 6");
    CHECK (unnamed.lit);
    session.track (5).name = "Drumloop";
    CHECK (menus::sidechainButtonFace (session, 5).caption == "SC 6: Drumloop");
    const auto past = menus::sidechainButtonFace (session, SessionLayout::kNumTracks);
    CHECK (past.caption == "SIDECHAIN");
    CHECK_FALSE (past.lit);

    // A channel and a bus read the source their compressor holds.
    session.track (2).strip.compKeySource.store (5);
    session.bus (1).strip.compKeySource.store (0);
    CHECK (menus::sidechainButtonFace (session, Strip::channel, 2).caption == "SC 6: Drumloop");
    CHECK (menus::sidechainButtonFace (session, Strip::channel, 3).caption == "SIDECHAIN");
    CHECK (menus::sidechainButtonFace (session, Strip::bus, 1).caption == "SC Track 1");
    CHECK (menus::sidechainButtonFace (session, Strip::bus, 1).lit);
    CHECK_FALSE (menus::sidechainButtonFace (session, Strip::bus, 0).lit);
}

TEST_CASE ("Native COMP faces: ratio keys and gain reduction marks use the bold face", "[console][imgui][comp]")
{
    CompRig rig;
    auto& io = ImGui::GetIO();
    io.Fonts->Clear();
    rig.fonts = imgui::buildPanelFonts (*io.Fonts, daf_resources::dejavusans_ttf,
                                        static_cast<int> (daf_resources::dejavusans_ttf_size), 1.0f, false,
                                        daf_resources::dejavusans_bold_ttf,
                                        static_cast<int> (daf_resources::dejavusans_bold_ttf_size));
    REQUIRE (io.Fonts->Build());
    io.Fonts->SetTexID (static_cast<ImTextureID> (1));
    rig.strip().compMode.store (comp::kFetMode);
    rig.frame();

    const auto drewIn = [] (ImFont* font, ImWchar code, const Rect& bounds)
    {
        const auto* glyph = font->FindGlyphNoFallback (code);
        REQUIRE (glyph != nullptr);
        const auto u0 = WithinAbs (glyph->U0, 1.0e-6);
        const auto v0 = WithinAbs (glyph->V0, 1.0e-6);
        const auto* data = ImGui::GetDrawData();
        for (int list = 0; list < data->CmdListsCount; ++list)
            for (const auto& vertex : data->CmdLists[list]->VtxBuffer)
                if (u0.match (vertex.uv.x) && v0.match (vertex.uv.y)
                    && vertex.pos.x >= static_cast<float> (bounds.x)
                    && vertex.pos.x < static_cast<float> (bounds.right())
                    && vertex.pos.y >= static_cast<float> (bounds.y)
                    && vertex.pos.y < static_cast<float> (bounds.bottom()))
                    return true;
        return false;
    };

    for (const auto& prefix : { kTrackPrefix, kBusPrefix, std::string ("master.") })
    {
        INFO (prefix);
        const auto ratio = rig.boundsOf (prefix + (prefix == kTrackPrefix ? "comp.fetRatio" : "comp.ratio"));
        CHECK (drewIn (rig.fonts.pillBold, '4', ratio));
        CHECK_FALSE (drewIn (rig.fonts.pill, '4', ratio));
        const auto marks = rig.boundsOf (prefix + "gr").withHeight (9);
        CHECK (drewIn (rig.fonts.pillBold, '2', marks));
        CHECK (drewIn (rig.fonts.pillBold, '8', marks));
        CHECK_FALSE (drewIn (rig.fonts.pill, '2', marks));
    }
}

namespace
{
void usePanelFonts (CompRig& rig)
{
    auto& io = ImGui::GetIO();
    io.Fonts->Clear();
    rig.fonts = imgui::buildPanelFonts (*io.Fonts, daf_resources::dejavusans_ttf,
                                        static_cast<int> (daf_resources::dejavusans_ttf_size), 1.0f, false,
                                        daf_resources::dejavusans_bold_ttf,
                                        static_cast<int> (daf_resources::dejavusans_bold_ttf_size));
    REQUIRE (io.Fonts->Build());
    io.Fonts->SetTexID (static_cast<ImTextureID> (1));
}

// Where a label drawn in `font` at `size` starts and ends inside `area`, from the
// quads of its first and last letters: the left is the pen position the label was
// set from, the right is the last letter's ink.
struct DrawnLabel
{
    float left = FLT_MAX, right = -FLT_MAX;
    bool found() const noexcept { return left < right; }
};

DrawnLabel drawnLabel (ImFont* font, float size, const char* label, const Rect& area)
{
    const std::string text (label);
    const auto* first = font->FindGlyphNoFallback (static_cast<ImWchar> (text.front()));
    const auto* last = font->FindGlyphNoFallback (static_cast<ImWchar> (text.back()));
    REQUIRE (first != nullptr);
    REQUIRE (last != nullptr);
    const float scale = size / font->FontSize;
    const auto box = area.expanded (0, 2);
    DrawnLabel out;
    const auto* data = ImGui::GetDrawData();
    for (int list = 0; list < data->CmdListsCount; ++list)
        for (const auto& v : data->CmdLists[list]->VtxBuffer)
        {
            if (v.pos.x < static_cast<float> (box.x) || v.pos.x > static_cast<float> (box.right())
                || v.pos.y < static_cast<float> (box.y) || v.pos.y > static_cast<float> (box.bottom()))
                continue;
            const auto at = [&v] (float u, float w)
            { return std::abs (v.uv.x - u) < 1.0e-6f && std::abs (v.uv.y - w) < 1.0e-6f; };
            if (at (first->U0, first->V0)) out.left = std::min (out.left, v.pos.x - first->X0 * scale);
            if (at (last->U1, last->V1)) out.right = std::max (out.right, v.pos.x);
        }
    return out;
}

// The label sits centred on the strip, or where its header has no room for that it
// stays inside the header, right of the light at `labelX`. It keeps at least 70% of
// its width.
void checkLabel (const CompRig& rig, const Rect& strip, int labelX, const std::string& header, const char* label,
                 bool roomToCentre)
{
    INFO (header << " " << label);
    ImFont* font = rig.fonts.pillBold;
    const auto area = rig.boundsOf (header);
    const auto drawn = drawnLabel (font, 10.5f, label, area);
    REQUIRE (drawn.found());
    const float centre = static_cast<float> (strip.x) + static_cast<float> (strip.w) * 0.5f;
    const float mid = (drawn.left + drawn.right) * 0.5f;
    CHECK (drawn.left >= static_cast<float> (labelX) - 1.0f);
    CHECK (drawn.right <= static_cast<float> (area.right()) + 1.0f);
    if (roomToCentre)
        CHECK (std::abs (mid - centre) <= 2.0f);
    else
        CHECK ((std::abs (mid - centre) <= 2.0f || std::abs (drawn.left - static_cast<float> (labelX)) <= 1.0f
                || mid < centre));
    const float natural = font->CalcTextSizeA (10.5f, FLT_MAX, 0.0f, label).x;
    CHECK (drawn.right - drawn.left >= 0.7f * natural - 1.0f);
}

void checkModeGroup (const CompRig& rig, const char* mode, bool tight)
{
    INFO ("mode group " << mode);
    ImFont* font = rig.fonts.pillBold;
    const auto light = rig.boundsOf (kTrackPrefix + "comp.enabled");
    const auto editor = rig.boundsOf (kTrackPrefix + "comp.editor");
    const auto dropdown = rig.boundsOf (kTrackPrefix + "comp.mode");
    const auto badge = rig.boundsOf (kTrackPrefix + "comp.key");
    REQUIRE_FALSE (dropdown.isEmpty());
    const auto label = drawnLabel (font, 10.5f, "COMP", Rect { editor.x, editor.y, editor.w + 1, editor.h });
    REQUIRE (label.found());
    // The light takes clicks to just past its rim, and the label starts 3 px on.
    CHECK (label.left >= static_cast<float> (light.right()) + 2.0f);
    CHECK (label.left <= static_cast<float> (light.right()) + 5.0f);
    CHECK (label.right <= static_cast<float> (dropdown.x) + 1.0f);
    CHECK (editor.right() <= dropdown.x);
    CHECK (dropdown.right() <= badge.x + 1);
    CHECK (dropdown.right() >= badge.x - 4);
    CHECK (dropdown.w >= 10);
    const float natural = font->CalcTextSizeA (10.5f, FLT_MAX, 0.0f, "COMP").x;
    CHECK (label.right - label.left >= 0.6f * natural - 1.0f);
    // A header without the room keeps the dropdown's arrow and gives up the name.
    const bool named = drawnLabel (font, 8.5f, mode, dropdown).found();
    CHECK (named == ! tight);
}
} // namespace

TEST_CASE ("Native console strips: header labels sit centred on the strip, the channel COMP label beside its light "
           "and its dropdown against the SC badge",
           "[console][imgui][comp]")
{
    for (const bool compact : { true, false })
        for (const int width : { 0, 116, 110, 89 })
            for (const int mode : { comp::kOptoMode, comp::kFetMode, comp::kVcaMode })
            {
                if ((width == 110 && compact) || (width != 0 && width != 110 && ! compact)) continue;
                CompRig rig (compact);
                usePanelFonts (rig);
                testing::FakeTape tape;
                ConsoleHooks hooks;
                hooks.tape = tape.binding;
                rig.controller->setHooks (std::move (hooks));
                rig.channel.setSection (StripSlot::eq, std::make_unique<EqSection>());
                rig.channel.setSection (StripSlot::sends, std::make_unique<SendsSection>());
                rig.master.setSection (MasterSlot::tape, std::make_unique<TapeModule>());
                if (width != 0) rig.channelArea.w = width;
                rig.strip().compMode.store (mode);
                REQUIRE (rig.session->setTrackKeySource (kTrack, 0));
                REQUIRE (rig.session->setBusKeySource (kBus, 0));
                rig.frame();
                rig.frame();
                INFO ((compact ? "compact" : "full") << " width " << rig.channelArea.w << " mode " << mode);

                const auto channel = rig.channel.layoutFor (*rig.session, rig.model, rig.channelArea);
                const int channelX = rig.channelArea.x + channel.headerLabelX;
                const char* title = compFaceTitle (rig.model.channel (kTrack).compFace);
                // A regular strip's full headers have room to centre their labels.
                const bool roomy = ! compact && width == 0;
                checkLabel (rig, rig.channelArea, channelX, kTrackPrefix + "eq.editor", "EQ", roomy);
                checkModeGroup (rig, title, width == 89 || width == 110);
                if (compact) checkLabel (rig, rig.channelArea, channelX, kTrackPrefix + "aux.editor", "AUX", false);
                if (mode != comp::kOptoMode) continue;

                const auto bus = rig.bus.layoutFor (rig.model, rig.busArea);
                const int busX = rig.busArea.x + bus.headerLabelX;
                checkLabel (rig, rig.busArea, busX, kBusPrefix + "eq.editor", "EQ", ! compact);
                checkLabel (rig, rig.busArea, busX, kBusPrefix + "comp.editor", "COMP", ! compact);
                CHECK (drawnLabel (rig.fonts.pillBold, 10.5f, "COMP", rig.boundsOf (kBusPrefix + "comp.editor")).right
                       <= static_cast<float> (rig.boundsOf (kBusPrefix + "comp.key").x));

                const int tapeX = rig.boundsOf ("master.tape.enabled").right() + 3;
                checkLabel (rig, rig.masterArea, tapeX, "master.eq.editor", "EQ", ! compact);
                checkLabel (rig, rig.masterArea, tapeX, "master.comp.editor", "COMP", ! compact);
                checkLabel (rig, rig.masterArea, tapeX, "master.tape.editor", "TAPE", false);

                for (const char* editor : { "master.eq.editor", "master.comp.editor", "master.tape.editor" })
                    rig.pressAt ({ static_cast<float> (tapeX) + 1.0f, rig.centreOf (editor).y });
                CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::masterEq, 0 },
                                                               { EditorKind::masterComp, 0 },
                                                               { EditorKind::masterTape, 0 } });
            }
}

TEST_CASE ("Native COMP faces: a knob engages the channel compressor, the threshold's reset does not",
           "[console][imgui][comp]")
{
    CompRig rig;
    rig.strip().compMode.store (comp::kFetMode);
    rig.frame();
    REQUIRE_FALSE (rig.strip().compEnabled.load());

    SECTION ("a turn engages")
    {
        const float before = rig.strip().comp.get (CompParamId::FetAttack);
        rig.dragUp (rig.dialOf (kTrackPrefix + "comp.fetAttack"), 40.0f);
        CHECK (rig.strip().comp.get (CompParamId::FetAttack) > before);
        CHECK (rig.strip().compEnabled.load());
    }
    SECTION ("a double-click on the input knob returns it to the plug-in's default and leaves the compressor out")
    {
        rig.strip().comp.set (CompParamId::FetInput, compParamSpec (CompParamId::FetInput).hostMax);
        rig.doubleClickAt (rig.dialOf (kTrackPrefix + "comp.fetInput"));
        CHECK_THAT (rig.strip().comp.get (CompParamId::FetInput),
                    WithinAbs (compParamSpec (CompParamId::FetInput).hostDefault, 1.0e-4));
        CHECK_FALSE (rig.strip().compEnabled.load());
    }
    SECTION ("typed text goes through the plug-in's reading of it")
    {
        rig.type (kTrackPrefix + "comp.fetOutput", "3");
        CHECK_THAT (rig.strip().comp.get (CompParamId::FetOutput), WithinAbs (3.0, 1.0e-4));
        CHECK (rig.strip().compEnabled.load());
    }
    SECTION ("a ratio key picks its ratio")
    {
        const auto r = rig.boundsOf (kTrackPrefix + "comp.fetRatio");
        const float cell = (static_cast<float> (r.w) - 4.0f) / 5.0f;
        rig.pressAt ({ static_cast<float> (r.x) + 2.0f + cell * 3.5f, static_cast<float> (r.y) + static_cast<float> (r.h) * 0.5f });
        CHECK_THAT (rig.strip().comp.get (CompParamId::FetRatio), WithinAbs (3.0, 1.0e-6));
        CHECK (rig.strip().compEnabled.load());
    }
    SECTION ("the input knob learns the threshold, the output knob the makeup")
    {
        rig.pressAt (rig.dialOf (kTrackPrefix + "comp.fetInput"), ImGuiMouseButton_Right);
        rig.pressAt (rig.dialOf (kTrackPrefix + "comp.fetOutput"), ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 2);
        CHECK (rig.learnTargetOf (rig.menus[0]) == packLearnTarget (MidiBindingTarget::TrackCompThresh, kTrack));
        CHECK (rig.learnTargetOf (rig.menus[1]) == packLearnTarget (MidiBindingTarget::TrackCompMakeup, kTrack));
    }
}

TEST_CASE ("Native COMP faces: the Opto LIMIT switch", "[console][imgui][comp]")
{
    CompRig rig;
    rig.frame();
    rig.click (kTrackPrefix + "comp.limit");
    CHECK (rig.strip().comp.get (CompParamId::OptoLimit) > 0.5f);
    CHECK (rig.strip().compEnabled.load());

    rig.strip().compEnabled.store (false);
    rig.click (kTrackPrefix + "comp.limit");
    CHECK (rig.strip().comp.get (CompParamId::OptoLimit) < 0.5f);
    CHECK_FALSE (rig.strip().compEnabled.load());
}

TEST_CASE ("Native COMP faces: the header engages, opens the editor, picks the mode and shows the COMP menu",
           "[console][imgui][comp]")
{
    for (const bool compact : { false, true })
    {
        CompRig rig (compact);
        rig.frame();
        INFO ("compact " << compact);
        rig.click (kTrackPrefix + "comp.enabled");
        CHECK (rig.strip().compEnabled.load());
        rig.click (kTrackPrefix + "comp.enabled");
        CHECK_FALSE (rig.strip().compEnabled.load());

        rig.click (kTrackPrefix + "comp.editor");
        CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::channelComp, kTrack } });

        rig.click (kTrackPrefix + "comp.mode");
        CHECK (rig.editors.size() == 1);
        CHECK (rig.menus.empty());
        CHECK_FALSE (rig.boundsOf (kTrackPrefix + "comp.mode.OPTO").isEmpty());
        CHECK_FALSE (rig.boundsOf (kTrackPrefix + "comp.mode.VCA").isEmpty());
        rig.click (kTrackPrefix + "comp.mode.FET");
        CHECK (comp::compModeOf (rig.strip()) == comp::kFetMode);
        CHECK (rig.strip().compModePicked.load());

        // A right-click anywhere on the header is the COMP menu, which leaves the
        // modes to the dropdown.
        for (const char* part : { "comp.mode", "comp.editor" })
        {
            rig.menus.clear();
            rig.click (kTrackPrefix + part, ImGuiMouseButton_Right);
            REQUIRE (rig.menus.size() == 1);
            for (const int mode : { menus::kCompOpto, menus::kCompFet, menus::kCompVca })
                CHECK (rig.menus.front().find (mode) == nullptr);
            CHECK (rig.menus.front().find (menus::kCompEditor) != nullptr);
        }
        const auto& menu = rig.menus.front();

        rig.strip().comp.set (CompParamId::FetRatio, 4.0f);
        rig.strip().compEnabled.store (true);
        const auto* reset = menu.find (menus::kCompReset);
        REQUIRE (reset != nullptr);
        reset->action();
        CHECK_THAT (rig.strip().comp.get (CompParamId::FetRatio),
                    WithinAbs (compParamSpec (CompParamId::FetRatio).hostDefault, 1.0e-6));
        CHECK (rig.strip().compEnabled.load());
    }
}

TEST_CASE ("Native COMP faces: the Bus face on a bus and on the master", "[console][imgui][comp]")
{
    CompRig rig;
    rig.frame();
    auto& busStrip = rig.session->bus (kBus).strip;
    auto& masterParams = rig.session->master();

    SECTION ("the threshold engages the compressor, the other knobs do not")
    {
        rig.dragUp (rig.dialOf (kBusPrefix + "comp.attack"), 30.0f);
        CHECK_FALSE (busStrip.compEnabled.load());
        rig.dragUp (rig.dialOf (kBusPrefix + "comp.threshold"), 30.0f);
        CHECK (busStrip.compEnabled.load());

        rig.dragUp (rig.dialOf ("master.comp.makeup"), 30.0f);
        CHECK_FALSE (masterParams.compEnabled.load());
        rig.dragUp (rig.dialOf ("master.comp.threshold"), 30.0f);
        CHECK (masterParams.compEnabled.load());
    }
    SECTION ("a ratio key on the master picks its ratio")
    {
        const auto r = rig.boundsOf ("master.comp.ratio");
        const float cell = (static_cast<float> (r.w) - 4.0f) / 3.0f;
        rig.pressAt ({ static_cast<float> (r.x) + 2.0f + cell * 2.5f, static_cast<float> (r.y) + static_cast<float> (r.h) * 0.5f });
        CHECK_THAT (masterParams.comp.get (CompParamId::BusRatio), WithinAbs (2.0, 1.0e-6));
    }
    SECTION ("the headers open their editors and a menu without the modes")
    {
        rig.click (kBusPrefix + "comp.editor");
        rig.click ("master.comp.editor");
        CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::busComp, kBus }, { EditorKind::masterComp, 0 } });
        rig.click ("master.comp.editor", ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        CHECK (rig.menus.front().find (menus::kCompOpto) == nullptr);
        CHECK (rig.menus.front().find (menus::kCompReset) != nullptr);
    }
    SECTION ("a covered console takes no input")
    {
        rig.interactive = false;
        rig.click (kBusPrefix + "comp.enabled");
        CHECK_FALSE (busStrip.compEnabled.load());
    }
}

TEST_CASE ("Native COMP faces: the gain reduction lamps under the controls light from the right with the reduction",
           "[console][imgui][comp]")
{
    // Where the fully lit lamps of one colour sit inside the ladder, from the draw list.
    struct Span
    {
        float left = FLT_MAX, right = -FLT_MAX;
        bool lit() const noexcept { return left < right; }
    };
    const auto litIn = [] (const Rect& ladder, ImU32 colour)
    {
        Span span;
        const auto* data = ImGui::GetDrawData();
        for (int list = 0; list < data->CmdListsCount; ++list)
            for (const auto& v : data->CmdLists[list]->VtxBuffer)
                if (v.col == colour && v.pos.x >= static_cast<float> (ladder.x)
                    && v.pos.x <= static_cast<float> (ladder.right()) && v.pos.y >= static_cast<float> (ladder.y)
                    && v.pos.y <= static_cast<float> (ladder.bottom()))
                {
                    span.left = std::min (span.left, v.pos.x);
                    span.right = std::max (span.right, v.pos.x);
                }
        return span;
    };
    const auto& theme = imgui::consolePalette().widgets;
    const ImU32 green = theme.meterLow, yellow = theme.meterMid, red = theme.meterHigh;

    CompRig rig;
    auto tinted = theme;
    tinted.ledRing = IM_COL32 (41, 79, 141, 255);
    rig.frame();
    rig.frame (&tinted);
    const auto beforeMove = compBarBounds (rig.boundsOf (kTrackPrefix + "comp"));
    const auto ring = litIn (beforeMove, tinted.ledRing);
    REQUIRE (ring.lit());
    rig.channelArea.x += 17;
    rig.frame (&tinted);
    const auto moved = litIn (compBarBounds (rig.boundsOf (kTrackPrefix + "comp")), tinted.ledRing);
    REQUIRE (moved.lit());
    CHECK_THAT (moved.left, WithinAbs (ring.left + 17.0f, 0.01));
    rig.channelArea.w += 40;
    rig.frame (&tinted);
    const auto wider = litIn (compBarBounds (rig.boundsOf (kTrackPrefix + "comp")), tinted.ledRing);
    CHECK (wider.right > moved.right + 30.0f);
    rig.channelArea.w -= 40;
    rig.channelArea.x -= 17;

    auto& track = rig.session->track (kTrack);
    track.strip.compEnabled.store (true);
    track.meterInputDb.store (-6.0f);
    for (const int mode : { comp::kOptoMode, comp::kFetMode, comp::kVcaMode })
    {
        INFO ("mode " << mode);
        track.strip.compMode.store (mode);
        track.meterGrDb.store (0.0f);
        rig.frame();
        const auto ladder = compBarBounds (rig.boundsOf (kTrackPrefix + "comp"));
        CHECK_FALSE (litIn (ladder, tinted.ledRing).lit());
        for (const auto& [id, r] : rig.bounds)
            if (id.rfind (kTrackPrefix + "comp.", 0) == 0)
            {
                INFO (id);
                CHECK (r.bottom() <= ladder.y);
            }
        for (const ImU32 colour : { green, yellow, red })
            CHECK_FALSE (litIn (ladder, colour).lit());

        track.meterGrDb.store (-3.0f);
        rig.frame();
        const auto three = litIn (ladder, green);
        REQUIRE (three.lit());
        CHECK (three.right > static_cast<float> (ladder.right()) - 12.0f);
        CHECK_FALSE (litIn (ladder, yellow).lit());

        track.meterGrDb.store (-6.0f);
        rig.frame();
        const auto six = litIn (ladder, green);
        CHECK_THAT (six.right, WithinAbs (three.right, 0.01));
        CHECK (six.left < three.left);
        CHECK_FALSE (litIn (ladder, yellow).lit());
        CHECK_FALSE (litIn (ladder, red).lit());

        track.meterGrDb.store (-10.0f);
        rig.frame();
        const auto ten = litIn (ladder, yellow);
        REQUIRE (ten.lit());
        CHECK (ten.right < six.left);
        CHECK_FALSE (litIn (ladder, red).lit());

        track.meterGrDb.store (-20.0f);
        rig.frame();
        const auto twenty = litIn (ladder, red);
        REQUIRE (twenty.lit());
        CHECK (twenty.right < ten.left);
        CHECK (twenty.left < static_cast<float> (ladder.x) + 26.0f);

        track.strip.compEnabled.store (false);
        rig.frame();
        for (const ImU32 colour : { green, yellow, red })
            CHECK_FALSE (litIn (ladder, colour).lit());
        track.strip.compEnabled.store (true);
    }

    auto& busStrip = rig.session->bus (kBus).strip;
    auto& masterParams = rig.session->master();
    busStrip.compEnabled.store (true);
    busStrip.meterPostBusLDb.store (-6.0f);
    busStrip.meterGrDb.store (-6.0f);
    masterParams.compEnabled.store (true);
    masterParams.meterPostMasterLDb.store (-6.0f);
    masterParams.meterGrDb.store (-6.0f);
    rig.frame();
    CHECK (litIn (compBarBounds (rig.boundsOf (kBusPrefix + "comp")), green).lit());
    CHECK (litIn (compBarBounds (rig.boundsOf ("master.comp")), green).lit());

    rig.model.userCompact = true;
    rig.frame();
    for (const auto& prefix : { kTrackPrefix, kBusPrefix, std::string ("master.") })
    {
        const auto face = rig.boundsOf (prefix + "comp");
        const auto ladder = rig.boundsOf (prefix + "gr");
        CHECK (ladder.y >= rig.boundsOf (prefix + "comp.editor").bottom());
        CHECK (ladder.bottom() <= face.bottom());
        CHECK (ladder.w == face.w - 2 * kCompBarInsetX);
        CHECK (litIn (ladder, green).lit());
    }
}

TEST_CASE ("Native COMP faces: every face draws the module rim and no fill of its own, whatever the compressor",
           "[console][imgui][comp]")
{
    // The reach of one colour's vertices across a face, from the draw list.
    const auto reach = [] (const Rect& face, ImU32 colour)
    {
        float left = FLT_MAX, right = -FLT_MAX, top = FLT_MAX, bottom = -FLT_MAX;
        const auto* data = ImGui::GetDrawData();
        for (int list = 0; list < data->CmdListsCount; ++list)
            for (const auto& v : data->CmdLists[list]->VtxBuffer)
                if (v.col == colour && v.pos.x >= static_cast<float> (face.x) - 1.0f
                    && v.pos.x <= static_cast<float> (face.right()) + 1.0f && v.pos.y >= static_cast<float> (face.y) - 1.0f
                    && v.pos.y <= static_cast<float> (face.bottom()) + 1.0f)
                {
                    left = std::min (left, v.pos.x);
                    right = std::max (right, v.pos.x);
                    top = std::min (top, v.pos.y);
                    bottom = std::max (bottom, v.pos.y);
                }
        if (left > right) return Rect {};
        return Rect { static_cast<int> (std::lround (left)), static_cast<int> (std::lround (top)),
                      static_cast<int> (std::lround (right - left)), static_cast<int> (std::lround (bottom - top)) };
    };
    // Per-mode plate colours. No face may draw any of them.
    static constexpr ImU32 kModePlates[] { IM_COL32 (0xc1, 0xc3, 0xbc, 0xff), IM_COL32 (0x30, 0x31, 0x2c, 0xff),
                                          IM_COL32 (0x36, 0x37, 0x35, 0xff), IM_COL32 (0x64, 0x6b, 0x61, 0xff),
                                          IM_COL32 (0x25, 0x28, 0x2a, 0xff) };
    const auto framed = [&] (CompRig& rig, const std::string& id)
    {
        const auto face = rig.boundsOf (id);
        const auto rim = reach (face, imgui::consolePalette().moduleRim);
        INFO (id << ": face " << face.w << "x" << face.h << ", rim " << rim.w << "x" << rim.h);
        CHECK (rim.w >= face.w - 3);
        CHECK (rim.h >= face.h - 3);
        for (const ImU32 plate : kModePlates)
            CHECK (reach (face, plate).isEmpty());
    };

    for (const bool compact : { false, true })
    {
        CompRig rig (compact);
        for (const int mode : { comp::kOptoMode, comp::kFetMode, comp::kVcaMode })
        {
            INFO ((compact ? "compact" : "full") << " mode " << mode);
            rig.session->track (kTrack).strip.compMode.store (mode);
            rig.frame();
            framed (rig, kTrackPrefix + "comp");
        }
        framed (rig, kBusPrefix + "comp");
        framed (rig, "master.comp");
    }
}

TEST_CASE ("Console parameters: a comp reset leaves the compressor engaged or not as it was", "[console][comp]")
{
    Session session;
    auto& strip = session.track (0).strip;
    strip.comp.set (CompParamId::OptoGain, 7.0f);
    strip.comp.set (CompParamId::OptoPeakReduction, 70.0f);
    REQUIRE (applyParameter (session, { Parameter::Kind::compReset, 0, (int) CompParamId::OptoGain }, 1.0f));
    CHECK_THAT (strip.comp.get (CompParamId::OptoGain), WithinAbs (compParamSpec (CompParamId::OptoGain).hostDefault, 1.0e-6));
    CHECK_THAT (strip.comp.get (CompParamId::OptoPeakReduction), WithinAbs (70.0, 1.0e-6));
    CHECK_FALSE (strip.compEnabled.load());
    REQUIRE (applyParameter (session, { Parameter::Kind::compReset, 0, -1 }, 1.0f));
    CHECK_THAT (strip.comp.get (CompParamId::OptoPeakReduction),
                WithinAbs (compParamSpec (CompParamId::OptoPeakReduction).hostDefault, 1.0e-6));
    CHECK_FALSE (applyParameter (session, { Parameter::Kind::compReset, 0, -2 }, 1.0f));

    session.master().compEnabled.store (true);
    session.master().comp.set (CompParamId::BusThreshold, -10.0f);
    REQUIRE (applyParameter (session, { Parameter::Kind::masterCompReset, 0, (int) CompParamId::BusThreshold }, 1.0f));
    CHECK (session.master().compEnabled.load());
    CHECK_THAT (session.master().comp.get (CompParamId::BusThreshold),
                WithinAbs (compParamSpec (CompParamId::BusThreshold).hostDefault, 1.0e-6));

    REQUIRE (applyParameter (session, { Parameter::Kind::compMode, 0, 0 }, 2.0f));
    CHECK (comp::compModeOf (strip) == comp::kVcaMode);
    CHECK_FALSE (applyParameter (session, { Parameter::Kind::compMode, 0, 0 }, 3.0f));
}
