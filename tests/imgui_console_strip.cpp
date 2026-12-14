#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/Transport.h"
#include "foundation/MenuModel.h"
#include "session/MidiBindings.h"
#include "session/Session.h"
#include "ui/console/ChannelStripView.h"
#include "ui/console/ConsoleController.h"
#include "ui/console/ConsoleMenus.h"
#include "ui/console/ConsoleModel.h"
#include "ui/console/StripLayout.h"
#include "ui/imgui/DuskTheme.h"
#include "ui/imgui/PanelMeasure.h"
#include "ui/imgui/PanelText.h"

#include <DuskWidgets.hpp>
#include <src/Resources.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// One native channel strip drawn headlessly: no window and no GL. Pointer events go
// through Dear ImGui's own input queue, and what is asserted is what the strip
// submits to the console controller, which menus it asks for, and where it says its
// controls are.

namespace dw = DuskWidgets;
using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;

namespace
{
constexpr int kTrack = 2;
constexpr float kStartDb = -6.0f;

struct ShownMenu
{
    dusk::MenuModel menu;
    float x = 0.0f, y = 0.0f;
};

class StripRig
{
public:
    StripRig()
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.DisplaySize = ImVec2 (1600.0f, 900.0f);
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

        controller.emplace (*session, model, transport, [] { return 48000.0; });
        session->track (kTrack).strip.faderDb.store (kStartDb);
        model.channel (kTrack).faderDb = kStartDb;

        services.residue = [this] (int) { return residue; };
        services.press = [this] (int track, StripPress press)
        {
            presses.emplace_back (track, press);
            return true;
        };
        services.insertItem = [this] (int track, int item) { insertItems.emplace_back (track, item); };

        ConsoleFramesInput input;
        input.width = static_cast<int> (io.DisplaySize.x);
        input.height = static_cast<int> (io.DisplaySize.y);
        area = layoutConsoleFrames (input).channel[(size_t) kTrack];
    }

    ~StripRig() { ImGui::DestroyContext (context); }

    void frame()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos (ImVec2 (0.0f, 0.0f));
        ImGui::SetNextWindowSize (ImGui::GetIO().DisplaySize);
        ImGui::Begin ("##console", nullptr,
                      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                          | ImGuiWindowFlags_NoScrollbar);
        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = &imgui::consolePalette().widgets;
        ctx.fonts = &fonts;
        ctx.drag = &drag;
        ctx.entry = &entry;

        bounds.clear();
        ConsoleFrame console { ctx, *session, model, *controller, services,
                               [this] (dusk::MenuModel menu, float x, float y) { menus.push_back ({ std::move (menu), x, y }); },
                               bounds, ImVec2 (0.0f, 0.0f), 1.0f, interactive,
                               [this] (int track) { renames.push_back (track); } };
        // As the console does with a strip its page does not show.
        if (shown) view.draw (console, area);
        else view.letGo (*controller);
        vertices = ctx.dl->VtxBuffer.Size;
        ImGui::End();
        ImGui::Render();
    }

    ImVec2 centreOf (const std::string& control, float fromTop = 0.5f) const
    {
        const auto it = bounds.find ("track." + std::to_string (kTrack) + "." + control);
        REQUIRE (it != bounds.end());
        const auto& r = it->second;
        return { static_cast<float> (r.x) + static_cast<float> (r.w) * 0.5f,
                 static_cast<float> (r.y) + static_cast<float> (r.h) * fromTop };
    }

    void click (const std::string& control, ImGuiMouseButton button = ImGuiMouseButton_Left, float fromTop = 0.5f)
    {
        const auto at = centreOf (control, fromTop);
        ImGui::GetIO().AddMousePosEvent (at.x, at.y);
        frame();
        frame();
        ImGui::GetIO().AddMouseButtonEvent (button, true);
        frame();
        ImGui::GetIO().AddMouseButtonEvent (button, false);
        frame();
        frame();
    }

    float faderDb() const { return session->track (kTrack).strip.faderDb.load(); }

    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
    dw::EntryState entry;
    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    std::optional<ConsoleController> controller;
    StripServices services;
    StripResidue residue;
    ChannelStripView view { kTrack };
    ControlBounds bounds;
    Rect area;
    bool interactive = true;
    bool shown = true;
    int vertices = 0;

    std::vector<ShownMenu> menus;
    std::vector<std::pair<int, StripPress>> presses;
    std::vector<std::pair<int, int>> insertItems;
    std::vector<int> renames;
};

class FilledSlot final : public StripSection
{
public:
    void draw (StripContext& strip) override
    {
        ++draws;
        const auto& r = strip.layout.eqArea.isEmpty() ? strip.layout.eqCompactPill : strip.layout.eqArea;
        strip.note ("eq", r);
    }
    int draws = 0;
};

menus::StripMenuActions recordingActions (std::vector<std::string>& log)
{
    menus::StripMenuActions actions;
    actions.colour = [&log] (std::uint32_t argb) { log.push_back ("colour " + std::to_string (argb)); };
    actions.rename = [&log] { log.push_back ("rename"); };
    actions.cloneTo = [&log] (int destination) { log.push_back ("clone " + std::to_string (destination)); };
    actions.group = [&log] (int group) { log.push_back ("group " + std::to_string (group)); };
    actions.insert = [&log] (int item) { log.push_back ("insert " + std::to_string (item)); };
    return actions;
}

std::vector<std::string> texts (const std::vector<dusk::MenuItem>& items)
{
    std::vector<std::string> out;
    for (const auto& item : items)
        if (item.kind != dusk::MenuItem::Kind::separator) out.push_back (item.text);
    return out;
}
} // namespace

TEST_CASE ("Native channel strip: every control it draws is in the registry", "[console][imgui]")
{
    StripRig rig;
    rig.frame();
    REQUIRE (rig.vertices > 0);
    for (const char* control : { "name", "io", "monitor", "arm", "print", "insert", "mute", "solo", "phase", "bus1",
                                 "bus2", "bus3", "bus4", "automation", "pan", "fader", "fader.value", "meter", "peak" })
    {
        INFO (control);
        const auto it = rig.bounds.find ("track." + std::to_string (kTrack) + "." + control);
        REQUIRE (it != rig.bounds.end());
        CHECK_FALSE (it->second.isEmpty());
        CHECK (it->second.x >= rig.area.x);
        CHECK (it->second.right() <= rig.area.right());
    }
    CHECK (rig.bounds.count ("track.2.group") == 0);

    SECTION ("a grouped strip shows its chip")
    {
        rig.session->track (kTrack).strip.faderGroupId.store (3);
        rig.frame();
        CHECK (rig.bounds.count ("track.2.group") == 1);
    }
}

TEST_CASE ("Native channel strip: the fader writes through the controller, READ locks it", "[console][imgui]")
{
    StripRig rig;
    rig.frame();

    SECTION ("a press near the top raises the fader")
    {
        rig.click ("fader", ImGuiMouseButton_Left, 0.02f);
        CHECK (rig.faderDb() > kStartDb + 3.0f);
        CHECK (rig.model.focusedStrip() == kTrack);
        CHECK_THAT (rig.model.channel (kTrack).faderDb, WithinAbs (rig.faderDb(), 1.0e-6));
        // The next frame can arrive before the device publishes a new live value.
        rig.model.sample (*rig.session, Clock::now(), 1.0f / 60.0f);
        rig.frame();
        CHECK_THAT (rig.model.channel (kTrack).faderDb, WithinAbs (rig.faderDb(), 1.0e-6));
    }
    SECTION ("READ plays the lane, so a press changes nothing")
    {
        rig.session->track (kTrack).automationMode.store ((int) AutomationMode::Read);
        rig.click ("fader", ImGuiMouseButton_Left, 0.02f);
        CHECK_THAT (rig.faderDb(), WithinAbs (kStartDb, 1.0e-6));
    }
    SECTION ("while covered the strip takes no input")
    {
        rig.interactive = false;
        rig.click ("fader", ImGuiMouseButton_Left, 0.02f);
        CHECK_THAT (rig.faderDb(), WithinAbs (kStartDb, 1.0e-6));
        rig.click ("name", ImGuiMouseButton_Right);
        CHECK (rig.menus.empty());
    }
}

TEST_CASE ("Native channel strip: a strip the console stops drawing lets go of what it holds", "[console][imgui]")
{
    StripRig rig;
    rig.frame();
    auto& strip = rig.session->track (kTrack).strip;
    const auto press = [&rig] (const std::string& control)
    {
        const auto at = rig.centreOf (control);
        ImGui::GetIO().AddMousePosEvent (at.x, at.y);
        rig.frame();
        rig.frame();
        ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, true);
        rig.frame();
        return at;
    };
    const auto turnBack = [&rig] (ImVec2 at)
    {
        rig.shown = true;
        ImGui::GetIO().AddMousePosEvent (at.x, at.y - 60.0f);
        rig.frame();
        rig.frame();
    };

    SECTION ("the fader")
    {
        const auto at = press ("fader");
        REQUIRE (strip.faderTouched.load());
        rig.shown = false;
        rig.frame();
        CHECK_FALSE (strip.faderTouched.load());
        const float dropped = rig.faderDb();
        turnBack (at);
        CHECK_FALSE (strip.faderTouched.load());
        CHECK_THAT (rig.faderDb(), WithinAbs (dropped, 1.0e-6));
    }
    SECTION ("the pan")
    {
        const auto at = press ("pan");
        REQUIRE (strip.panTouched.load());
        rig.shown = false;
        rig.frame();
        CHECK_FALSE (strip.panTouched.load());
        const float dropped = strip.pan.load();
        turnBack (at);
        CHECK_FALSE (strip.panTouched.load());
        CHECK_THAT (strip.pan.load(), WithinAbs (dropped, 1.0e-6));
    }
    SECTION ("the name being typed")
    {
        rig.view.startRename (*rig.session);
        rig.frame();
        REQUIRE (rig.view.capturesKeyboard());
        rig.shown = false;
        rig.frame();
        CHECK_FALSE (rig.view.capturesKeyboard());
        rig.shown = true;
        rig.frame();
        CHECK_FALSE (rig.view.capturesKeyboard());
    }
    ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, false);
    rig.frame();
    rig.frame();
    CHECK_FALSE (strip.faderTouched.load());
    CHECK_FALSE (strip.panTouched.load());

    // The next press holds and lets go as before.
    rig.click ("fader", ImGuiMouseButton_Left, 0.02f);
    CHECK (rig.faderDb() > kStartDb + 3.0f);
    CHECK_FALSE (strip.faderTouched.load());
}

TEST_CASE ("Native channel strip: switches submit their session writes", "[console][imgui]")
{
    StripRig rig;
    rig.frame();
    auto& track = rig.session->track (kTrack);

    rig.click ("mute");
    CHECK (track.strip.mute.load());
    rig.click ("phase");
    CHECK (track.strip.phaseInvert.load());
    rig.click ("bus2");
    CHECK (track.strip.busAssign[1].load());
    CHECK_FALSE (track.strip.busAssign[0].load());
    rig.click ("monitor");
    CHECK (track.inputMonitor.load());

    SECTION ("READ leaves mute alone")
    {
        track.automationMode.store ((int) AutomationMode::Read);
        rig.click ("mute");
        CHECK (track.strip.mute.load());
    }
    SECTION ("the borrowed controls go to the shell")
    {
        rig.click ("io");
        rig.click ("arm");
        rig.click ("insert");
        REQUIRE (rig.presses.size() == 3);
        CHECK (rig.presses[0] == std::make_pair (kTrack, StripPress::io));
        CHECK (rig.presses[1] == std::make_pair (kTrack, StripPress::arm));
        CHECK (rig.presses[2] == std::make_pair (kTrack, StripPress::insert));
    }
}

TEST_CASE ("Native channel strip: right clicks ask for one menu each", "[console][imgui]")
{
    StripRig rig;
    rig.frame();

    SECTION ("the name opens the strip menu, and its group pick lands")
    {
        rig.click ("name", ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        const auto& menu = rig.menus.front().menu;
        CHECK (menu.findText ("Rename track...") != nullptr);
        REQUIRE (menu.findText ("Group 2") != nullptr);
        CHECK (menu.trigger (menus::kGroupFirst + 2));
        CHECK (rig.session->track (kTrack).strip.faderGroupId.load() == 2);
        CHECK (menu.trigger (menus::kRename));
        CHECK (rig.renames == std::vector<int> { kTrack });
    }
    SECTION ("the strip body opens the same menu")
    {
        rig.click ("peak", ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        CHECK (rig.menus.front().menu.findText ("Fader group...") != nullptr);
    }
    SECTION ("the fader opens its MIDI learn menu")
    {
        rig.click ("fader", ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        CHECK (rig.menus.front().menu.findText ("MIDI Learn (this track)...") != nullptr);
    }
    SECTION ("the automation label picks a mode")
    {
        rig.click ("automation");
        CHECK (rig.menus.empty());
        rig.click ("automation.Touch");
        CHECK (rig.session->track (kTrack).automationMode.load() == (int) AutomationMode::Touch);
    }
    SECTION ("the insert offers what its slot holds, and Learn opens at the press")
    {
        rig.residue.insertMenu.loaded = true;
        rig.residue.insertMenu.lastTouched = true;
        rig.click ("insert", ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        const auto first = rig.menus.front();
        CHECK (first.menu.findText ("Open editor") != nullptr);
        CHECK (first.menu.trigger (menus::kInsertRemove));
        CHECK (rig.insertItems == std::vector<std::pair<int, int>> { { kTrack, menus::kInsertRemove } });
        CHECK (first.menu.trigger (menus::kInsertLearnLastTouched));
        REQUIRE (rig.menus.size() == 2);
        CHECK_THAT (rig.menus.back().x, WithinAbs (first.x, 1.0e-6));
        CHECK_THAT (rig.menus.back().y, WithinAbs (first.y, 1.0e-6));
        CHECK (rig.insertItems.size() == 1);
    }
}

TEST_CASE ("Native channel strip: a slot's section draws in place of the placeholder", "[console][imgui]")
{
    StripRig rig;
    auto section = std::make_unique<FilledSlot>();
    auto* filled = section.get();
    rig.view.setSection (StripSlot::eq, std::move (section));
    CHECK (rig.view.section (StripSlot::eq) == filled);
    CHECK (rig.view.section (StripSlot::comp) == nullptr);
    rig.frame();
    CHECK (filled->draws == 1);
    CHECK (rig.bounds.count ("track.2.eq") == 1);
}

TEST_CASE ("Native channel strip: renaming holds the keyboard until it ends", "[console][imgui]")
{
    StripRig rig;
    std::vector<std::string> named;
    rig.services.rename = [&named] (int, const std::string& name) { named.push_back (name); };
    rig.session->track (kTrack).name = "Kick";
    rig.frame();
    CHECK_FALSE (rig.view.capturesKeyboard());
    rig.view.startRename (*rig.session);
    CHECK (rig.view.capturesKeyboard());
    rig.frame();
    rig.view.sessionReplaced();
    CHECK_FALSE (rig.view.capturesKeyboard());
    CHECK (named.empty());
}

TEST_CASE ("Native channel strip: a double-click on the name opens it for typing, and the release keeps it open",
           "[console][imgui]")
{
    StripRig rig;
    std::vector<std::string> named;
    rig.services.rename = [&named] (int, const std::string& name) { named.push_back (name); };
    rig.session->track (kTrack).name = "Kick";
    rig.frame();
    const auto at = rig.centreOf ("name");
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent (at.x, at.y);
    rig.frame();
    io.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
    rig.frame();
    io.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
    rig.frame();
    io.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
    rig.frame();
    rig.frame();
    rig.frame();
    io.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
    for (int i = 0; i < 4; ++i)
        rig.frame();
    REQUIRE (rig.view.capturesKeyboard());

    io.AddKeyEvent (ImGuiKey_A, true);
    io.AddKeyEvent (ImGuiMod_Ctrl, true);
    rig.frame();
    io.AddKeyEvent (ImGuiKey_A, false);
    io.AddKeyEvent (ImGuiMod_Ctrl, false);
    rig.frame();
    io.AddInputCharactersUTF8 ("Snare");
    rig.frame();
    io.AddKeyEvent (ImGuiKey_Enter, true);
    rig.frame();
    io.AddKeyEvent (ImGuiKey_Enter, false);
    rig.frame();
    CHECK_FALSE (rig.view.capturesKeyboard());
    CHECK (named == std::vector<std::string> { "Snare" });
}

TEST_CASE ("Native channel strip: the name and the fader readout are set bold, as the JUCE strip sets them",
           "[console][imgui]")
{
    StripRig rig;
    auto& io = ImGui::GetIO();
    io.Fonts->Clear();
    rig.fonts = imgui::buildPanelFonts (*io.Fonts, daf_resources::dejavusans_ttf,
                                        static_cast<int> (daf_resources::dejavusans_ttf_size), 1.0f, false,
                                        daf_resources::dejavusans_bold_ttf,
                                        static_cast<int> (daf_resources::dejavusans_bold_ttf_size));
    REQUIRE (io.Fonts->Build());
    io.Fonts->SetTexID (static_cast<ImTextureID> (1));
    REQUIRE (rig.fonts.titleBold != rig.fonts.title);
    CHECK (imgui::measuredBoldTextWidth ("BACKING VOCALS", 13.0f)
           > imgui::measuredTextWidth ("BACKING VOCALS", 13.0f));
    // A quad's first vertex identifies its glyph in the atlas.
    const auto quad = [] (ImFont* face, ImWchar c) -> std::optional<std::pair<ImVec2, ImVec2>>
    {
        const auto* glyph = face->FindGlyphNoFallback (c);
        REQUIRE (glyph != nullptr);
        const auto* data = ImGui::GetDrawData();
        const auto u0 = WithinAbs (glyph->U0, 1.0e-6);
        const auto v0 = WithinAbs (glyph->V0, 1.0e-6);
        for (int list = 0; list < data->CmdListsCount; ++list)
        {
            const auto& vertices = data->CmdLists[list]->VtxBuffer;
            for (int i = 0; i + 3 < vertices.Size; ++i)
                if (u0.match (vertices[i].uv.x) && v0.match (vertices[i].uv.y))
                    return std::pair { vertices[i].pos, vertices[i + 2].pos };
        }
        return std::nullopt;
    };

    SECTION ("a short name and its fader level draw in the bold roles")
    {
        rig.session->track (kTrack).name = "KICK";
        rig.frame();
        CHECK (quad (rig.fonts.titleBold, 'K').has_value());
        CHECK_FALSE (quad (rig.fonts.title, 'K').has_value());
        CHECK (quad (rig.fonts.titleBold, '6').has_value());
        CHECK_FALSE (quad (rig.fonts.title, '6').has_value());
    }

    SECTION ("a grouped stereo strip has room for its name, fader and meter labels")
    {
        rig.area.w = 120;
        auto& track = rig.session->track (kTrack);
        track.name = "Backing Vocals";
        track.strip.faderGroupId.store (2);
        auto& shown = rig.model.channel (kTrack);
        shown.meterStereo = true;
        shown.faderDb = -89.5f;
        rig.frame();

        const auto& name = rig.bounds.at ("track.2.name");
        const auto ellipsis = quad (rig.fonts.titleBold, 0x2026);
        REQUIRE (ellipsis.has_value());
        CHECK (ellipsis->second.x <= static_cast<float> (name.right()));

        const auto& value = rig.bounds.at ("track.2.fader.value");
        REQUIRE (value.w <= 26);
        const auto sign = quad (rig.fonts.titleBold, '-');
        const auto last = quad (rig.fonts.titleBold, '5');
        REQUIRE (sign.has_value());
        REQUIRE (last.has_value());
        // Centring the text rounds its origin to the nearest pixel.
        CHECK (sign->first.x >= static_cast<float> (value.x) - 0.5f);
        CHECK (last->second.x <= static_cast<float> (value.right()) + 0.5f);

        CHECK (quad (rig.fonts.captionBold, 'L').has_value());
        CHECK (quad (rig.fonts.captionBold, 'R').has_value());
    }

    SECTION ("a name outside the bold atlas uses the text entry face")
    {
        rig.session->track (kTrack).name = "\xd0\x96\xd1\x83\xd0\xba";
        rig.frame();
        CHECK (quad (rig.fonts.textEntry, 0x0416).has_value());
    }
}

TEST_CASE ("Native channel strip: the gate meter is green when engaged and grey when bypassed", "[console][imgui][gate]")
{
    struct RestoreAppearance
    {
        bool was = imgui::lightAppearance();
        ~RestoreAppearance() { imgui::setLightAppearance (was); }
    } restore;
    SECTION ("Light") { imgui::setLightAppearance (true); }
    SECTION ("Dark") { imgui::setLightAppearance (false); }
    static constexpr ImU32 grey = IM_COL32 (0x8a, 0x8a, 0x92, 0xff);
    CHECK (imgui::consolePalette().widgets.knobTick == (imgui::lightAppearance() ? IM_COL32_BLACK : grey));

    for (const bool compact : { false, true })
    {
        INFO ((compact ? "compact strip" : "full strip"));
        StripRig rig;
        rig.model.userCompact = compact;
        auto& gate = rig.session->track (kTrack).strip;
        gate.meterGateInputPeak.store (0.2f);
        const auto& theme = imgui::consolePalette().widgets;
        const auto meterHasInk = [&] (ImU32 ink)
        {
            rig.frame();
            const auto& fader = rig.bounds.at ("track.2.gate.threshold");
            const auto* data = ImGui::GetDrawData();
            for (int list = 0; list < data->CmdListsCount; ++list)
                for (const auto& vertex : data->CmdLists[list]->VtxBuffer)
                    if (vertex.col == ink
                        && vertex.pos.x >= static_cast<float> (fader.x)
                        && vertex.pos.x < static_cast<float> (fader.right())
                        && vertex.pos.y >= static_cast<float> (fader.y)
                        && vertex.pos.y < static_cast<float> (fader.bottom()))
                        return true;
            return false;
        };

        const auto checkBypassed = [&]
        {
            if (compact)
            {
                rig.frame();
                CHECK (rig.bounds.at ("track.2.gate.in").h == kCompactGateHeight);
                CHECK (rig.bounds.count ("track.2.gate.threshold") == 0);
                CHECK (rig.bounds.count ("track.2.gate.attack") == 0);
                CHECK (rig.bounds.count ("track.2.gate.release") == 0);
            }
            else
            {
                CHECK (meterHasInk (grey));
                CHECK_FALSE (meterHasInk (theme.lampOn));
            }
        };
        checkBypassed();
        rig.click ("gate.in");
        REQUIRE (gate.gateEnabled.load());
        CHECK (meterHasInk (theme.lampOn));
        CHECK_FALSE (meterHasInk (grey));
        rig.click ("gate.in");
        REQUIRE_FALSE (gate.gateEnabled.load());
        checkBypassed();
    }
}

TEST_CASE ("Native channel strip: a double-click returns each gate control to its default", "[console][imgui][gate]")
{
    StripRig rig;
    auto& gate = rig.session->track (kTrack).strip;
    gate.gateEnabled.store (true);
    gate.gateThresholdDb.store (-20.0f);
    gate.gateAttackMs.store (20.0f);
    gate.gateReleaseMs.store (900.0f);
    rig.frame();

    const auto doubleClick = [&rig] (const std::string& control, float fromLeft)
    {
        const auto& r = rig.bounds.at ("track." + std::to_string (kTrack) + "." + control);
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent (static_cast<float> (r.x) + static_cast<float> (r.w) * fromLeft,
                             static_cast<float> (r.y) + static_cast<float> (r.h) * 0.5f);
        rig.frame();
        for (int press = 0; press < 2; ++press)
        {
            io.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
            rig.frame();
            rig.frame();
            io.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
            rig.frame();
        }
        rig.frame();
    };

    // Off the middle of the fader, where a single click sets about -65 dB.
    doubleClick ("gate.threshold", 0.2f);
    CHECK_THAT (gate.gateThresholdDb.load(), WithinAbs (StripGate::kDefaultThresholdDb, 1e-6));
    doubleClick ("gate.attack", 0.5f);
    CHECK_THAT (gate.gateAttackMs.load(), WithinAbs (StripGate::kDefaultAttackMs, 1e-6));
    doubleClick ("gate.release", 0.5f);
    CHECK_THAT (gate.gateReleaseMs.load(), WithinAbs (StripGate::kDefaultReleaseMs, 1e-6));
}

TEST_CASE ("Native channel strip: pan is a red dial in a 26 px cell under a red PAN", "[console][imgui]")
{
    StripRig rig;
    rig.frame();
    const auto& palette = imgui::consolePalette();
    const auto& dome = rig.bounds.at ("track.2.pan");
    CHECK (dome.w == 56);
    CHECK (dome.h == 26);

    const ImVec2 centre { static_cast<float> (dome.x) + static_cast<float> (dome.w) * 0.5f,
                          static_cast<float> (dome.y) + static_cast<float> (dome.h) * 0.5f };
    const auto channel = [] (ImU32 c, int shift) { return static_cast<int> ((c >> shift) & 0xff); };
    int red = 0, cyan = 0, caption = 0;
    float reach = 0.0f;
    const auto* data = ImGui::GetDrawData();
    for (int list = 0; list < data->CmdListsCount; ++list)
        for (const auto& v : data->CmdLists[list]->VtxBuffer)
        {
            if (v.col == palette.panCaption) ++caption;
            if (v.pos.x < static_cast<float> (dome.x) || v.pos.x > static_cast<float> (dome.right())
                || v.pos.y < static_cast<float> (dome.y) || v.pos.y > static_cast<float> (dome.bottom())
                || channel (v.col, IM_COL32_A_SHIFT) != 255)
                continue;
            const int r = channel (v.col, IM_COL32_R_SHIFT), g = channel (v.col, IM_COL32_G_SHIFT),
                      b = channel (v.col, IM_COL32_B_SHIFT);
            if (r > g + 40 && r > b + 40)
            {
                ++red;
                reach = std::max (reach, std::hypot (v.pos.x - centre.x, v.pos.y - centre.y));
            }
            if (g > r + 40 && b > r + 40) ++cyan;
        }
    CHECK (red > 0);
    CHECK (cyan == 0);
    // An 11 px well round the dome, which takes 0.94 of it.
    CHECK (reach > 9.0f);
    CHECK (reach < 11.0f);
    CHECK (caption > 0);
}

TEST_CASE ("Native strip: a fader prints DAF's scale less the labels a short fader has no room for",
           "[console][imgui]")
{
    for (const float scale : { 1.0f, 1.5f, 2.0f })
    {
        INFO (scale);
        dw::FaderStyle style;
        FaderScaleTicks ticks;
        thinFaderScale (style, ticks, 120, scale);
        REQUIRE (style.ticks == ticks.data());
        REQUIRE (style.tickCount == static_cast<int> (ticks.size()));
        const auto kept = faderScaleLabels (120, scale);
        CHECK (std::count (kept.begin(), kept.end(), false) > 0);
        for (std::size_t i = 0; i < ticks.size(); ++i)
        {
            CHECK_THAT (ticks[i].value, WithinAbs (kFaderScaleDb[i], 1.0e-6));
            CHECK ((ticks[i].label != nullptr) == kept[i]);
        }
    }
}

TEST_CASE ("Console menus: the strip menu", "[console][menu]")
{
    Session session;
    session.track (4).name = "Snare";
    std::vector<std::string> log;
    const auto actions = recordingActions (log);

    SECTION ("colours, rename, clone and group, with nothing in the insert")
    {
        const auto menu = menus::stripMenu (session, 3, {}, actions);
        CHECK (texts (menu.items())
               == std::vector<std::string> { "Track colour", "Red", "Orange", "Amber", "Green", "Cyan", "Blue",
                                             "Purple", "Tan", "Rename track...", "Clone to track...",
                                             "Fader group..." });
        CHECK (menu.findText ("Replace insert...") == nullptr);
        int count = 0;
        const auto* colours = menus::trackColours (count);
        REQUIRE (count == 8);
        CHECK (menu.trigger (menus::kColourFirst + 1));
        CHECK (log.back() == "colour " + std::to_string (colours[1].argb));
    }
    SECTION ("clone lists every other track by name")
    {
        const auto menu = menus::stripMenu (session, 3, {}, actions);
        const auto* clone = menu.findText ("Clone to track...");
        REQUIRE (clone != nullptr);
        CHECK (clone->submenu.size() == (size_t) SessionLayout::kNumTracks - 1);
        CHECK (menu.findText ("5: Snare") != nullptr);
        for (const auto& item : clone->submenu)
            CHECK (item.id != menus::kCloneFirst + 3);
        CHECK (menu.trigger (menus::kCloneFirst + 4));
        CHECK (log.back() == "clone 4");
    }
    SECTION ("the current group is ticked")
    {
        session.track (3).strip.faderGroupId.store (5);
        const auto menu = menus::stripMenu (session, 3, {}, actions);
        CHECK (menu.find (menus::kGroupFirst + 5)->ticked);
        CHECK_FALSE (menu.find (menus::kGroupFirst)->ticked);
        CHECK (menu.trigger (menus::kGroupFirst));
        CHECK (log.back() == "group 0");
    }
    SECTION ("an insert's rows do not shadow the clone rows")
    {
        InsertMenuState insert;
        insert.hardware = true;
        insert.autoBypassed = true;
        const auto menu = menus::stripMenu (session, 0, insert, actions);
        CHECK (menu.trigger (menus::kStripRemoveInsert));
        CHECK (log.back() == "insert " + std::to_string (menus::kInsertRemoveHardware));
        CHECK (menu.trigger (menus::kStripReenable));
        CHECK (log.back() == "insert " + std::to_string (menus::kInsertReenable));
        for (int t = 1; t < SessionLayout::kNumTracks; ++t)
        {
            INFO (t);
            CHECK (menu.trigger (menus::kCloneFirst + t));
            CHECK (log.back() == "clone " + std::to_string (t));
        }
    }
    SECTION ("an item without its action is listed but cannot be picked")
    {
        const auto menu = menus::stripMenu (session, 3, {}, {});
        REQUIRE (menu.find (menus::kRename) != nullptr);
        CHECK_FALSE (menu.find (menus::kRename)->enabled);
        CHECK_FALSE (menu.trigger (menus::kColourFirst));
        CHECK_FALSE (menu.trigger (menus::kCloneFirst + 4));
    }
}

TEST_CASE ("Console menus: the insert slot menu follows what the slot holds", "[console][menu]")
{
    std::vector<std::string> log;
    const auto actions = recordingActions (log);
    InsertMenuState insert;

    SECTION ("empty")
    {
        CHECK (texts (menus::insertMenu (insert, actions).items()) == std::vector<std::string> { "Add insert..." });
    }
    SECTION ("loaded, crashed out of process")
    {
        insert.loaded = insert.crashed = insert.editorOpen = true;
        const auto menu = menus::insertMenu (insert, actions);
        CHECK (texts (menu.items())
               == std::vector<std::string> { "Close editor", "Replace insert...", "Remove plugin",
                                             "Re-enable plugin (crashed)", "MIDI Learn last-touched parameter" });
        CHECK_FALSE (menu.find (menus::kInsertLearnLastTouched)->enabled);
    }
    SECTION ("loaded in process has nothing to re-enable")
    {
        insert.loaded = insert.native = insert.autoBypassed = true;
        CHECK (menus::insertMenu (insert, actions).findText ("Re-enable plugin (auto-bypassed)") == nullptr);
    }
    SECTION ("a crash that unloaded the slot")
    {
        insert.crashed = true;
        CHECK (texts (menus::insertMenu (insert, actions).items())
               == std::vector<std::string> { "Replace insert...", "Remove plugin", "Re-enable plugin (crashed)" });
    }
    SECTION ("hardware, with the SFZ manager")
    {
        insert.hardware = insert.multisample = true;
        const auto menu = menus::insertMenu (insert, actions);
        CHECK (texts (menu.items())
               == std::vector<std::string> { "Edit hardware insert...", "Replace insert...", "Remove hardware insert",
                                             "SFZ Manager..." });
        CHECK (menu.trigger (menus::kInsertEditHardware));
        CHECK (log.back() == "insert " + std::to_string (menus::kInsertEditHardware));
    }
}

TEST_CASE ("Console menus: automation and learn", "[console][menu]")
{
    int picked = -1;
    const auto automation = menus::automationMenu (2, [&picked] (int mode) { picked = mode; });
    CHECK (texts (automation.items()) == std::vector<std::string> { "Off", "Read", "Write", "Touch" });
    CHECK (automation.find (3)->ticked);
    CHECK_FALSE (automation.find (1)->ticked);
    CHECK (automation.trigger (2));
    CHECK (picked == 1);
    CHECK_FALSE (menus::automationMenu (0, {}).trigger (1));

    Session session;
    const auto learn = menus::learnMenu (session, MidiBindingTarget::TrackMute, 5);
    CHECK (learn.findText ("MIDI Learn (this track)...") != nullptr);
}

TEST_CASE ("Console menus: a track is listed by number and name, or as Track and number while unnamed",
           "[console][menu]")
{
    Session session;
    CHECK (menus::trackMenuLabel (session, 5) == "Track 6");
    session.track (5).name = "Drumloop";
    CHECK (menus::trackMenuLabel (session, 5) == "6: Drumloop");
    session.track (5).name = "  ";
    CHECK (menus::trackMenuLabel (session, 5) == "Track 6");
}
