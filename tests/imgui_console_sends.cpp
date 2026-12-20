#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/Transport.h"
#include "foundation/MenuModel.h"
#include "session/Session.h"
#include "ui/AuxSendText.h"
#include "ui/console/ChannelStripView.h"
#include "ui/console/ConsoleController.h"
#include "ui/console/ConsoleMenus.h"
#include "ui/console/ConsoleModel.h"
#include "ui/console/SendsSection.h"
#include "ui/console/StripLayout.h"
#include "ui/imgui/AuxSendsView.h"
#include "ui/imgui/DuskTheme.h"
#include "ui/imgui/PanelText.h"

#include <DuskWidgets.hpp>
#include <src/Resources.hpp>

#include <cfloat>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The native strip's AUX sends and the AUX sends panel, drawn headlessly. Pointer
// and key events go through Dear ImGui's own input queue; what is asserted is what
// reaches the session through the console controller, which menus open, and where
// each control says it is.

namespace dw = DuskWidgets;
using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;
using P = ChannelStripParams;

namespace
{
constexpr int kTrack = 2;

struct ShownMenu
{
    dusk::MenuModel menu;
    float x = 0.0f, y = 0.0f;
};

// Dear ImGui with the default font, one window over the display, and a pointer and
// keyboard to drive it.
class ImGuiRig
{
public:
    ImGuiRig()
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.DisplaySize = ImVec2 (1600.0f, 900.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.Fonts->Flags |= ImFontAtlasFlags_NoBakedLines;
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        ImFont* const font = io.Fonts->Fonts.front();
        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;
        fonts.captionBold = fonts.labelBold = fonts.pillBold = fonts.titleBold = fonts.valueBold = font;
    }
    virtual ~ImGuiRig() { ImGui::DestroyContext (context); }

    void frame()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos (ImVec2 (0.0f, 0.0f));
        ImGui::SetNextWindowSize (ImGui::GetIO().DisplaySize);
        ImGui::Begin ("##rig", nullptr,
                      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                          | ImGuiWindowFlags_NoScrollbar);
        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = &imgui::consolePalette (light).widgets;
        ctx.fonts = &fonts;
        ctx.drag = &dragState;
        ctx.entry = &entry;
        draw (ctx);
        ImGui::End();
        ImGui::Render();
    }

    void frames (int count)
    {
        for (int i = 0; i < count; ++i) frame();
    }

    void moveTo (ImVec2 at)
    {
        ImGui::GetIO().AddMousePosEvent (at.x, at.y);
        frames (2);
    }

    void click (ImVec2 at, ImGuiMouseButton button = ImGuiMouseButton_Left)
    {
        moveTo (at);
        ImGui::GetIO().AddMouseButtonEvent (button, true);
        frame();
        ImGui::GetIO().AddMouseButtonEvent (button, false);
        frames (2);
    }

    // Far enough after the last click that Dear ImGui counts two new ones.
    void doubleClick (ImVec2 at)
    {
        moveTo (at);
        frames (30);
        for (int i = 0; i < 2; ++i)
        {
            ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, true);
            frame();
            ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, false);
            frame();
        }
        frames (2);
    }

    // Presses at `at`, moves up by `rise` pixels in steps, and with `release` lets go.
    void drag (ImVec2 at, float rise, bool release = true)
    {
        moveTo (at);
        ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, true);
        frame();
        for (int step = 1; step <= 8; ++step)
        {
            ImGui::GetIO().AddMousePosEvent (at.x, at.y - rise * static_cast<float> (step) / 8.0f);
            frame();
        }
        if (! release) return;
        ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, false);
        frames (2);
    }

    // Into a field that has just opened, with all of its text selected.
    void type (const char* text)
    {
        frames (2);
        auto& io = ImGui::GetIO();
        io.AddInputCharactersUTF8 (text);
        frame();
        tap (ImGuiKey_Enter);
    }

    void tap (ImGuiKey key)
    {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent (key, true);
        frame();
        io.AddKeyEvent (key, false);
        frames (2);
    }

    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState dragState;
    dw::EntryState entry;
    bool light = false;

protected:
    virtual void draw (dw::Context& ctx) = 0;
};

class SendsRig final : public ImGuiRig
{
public:
    SendsRig()
    {
        controller.emplace (*session, model, transport, [] { return 48000.0; });
        auto section = std::make_unique<SendsSection>();
        sends = section.get();
        view.setSection (StripSlot::sends, std::move (section));
        services.toggleEditor = [this] (EditorRef editor) { editors.push_back (editor); };
        services.renameAux = [this] (int lane, const std::string& name) { renames.emplace_back (lane, name); };
        ConsoleFramesInput input;
        input.width = 1600;
        input.height = 900;
        area = layoutConsoleFrames (input).channel[(size_t) kTrack];
    }

    // The model follows the session as the controller's tick would, the audio
    // thread's live values standing in for the setpoints.
    void sync()
    {
        if (played) return;
        auto& strip = session->track (kTrack).strip;
        for (int send = 0; send < P::kNumAuxSends; ++send)
            model.channel (kTrack).auxSendDb[(size_t) send] = strip.auxSendDb[(size_t) send].load();
    }

    Rect bound (const std::string& control) const
    {
        const auto it = bounds.find ("track." + std::to_string (kTrack) + "." + control);
        REQUIRE (it != bounds.end());
        return it->second;
    }

    bool has (const std::string& control) const
    {
        return bounds.count ("track." + std::to_string (kTrack) + "." + control) != 0;
    }

    ImVec2 centreOf (const std::string& control) const
    {
        const auto r = bound (control);
        return { static_cast<float> (r.x) + static_cast<float> (r.w) * 0.5f,
                 static_cast<float> (r.y) + static_cast<float> (r.h) * 0.5f };
    }

    float sendDb (int send) const { return session->track (kTrack).strip.auxSendDb[(size_t) send].load(); }

    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    std::optional<ConsoleController> controller;
    StripServices services;
    ChannelStripView view { kTrack };
    SendsSection* sends = nullptr;
    ControlBounds bounds;
    Rect area;
    bool interactive = true;
    bool played = false; // the model holds what automation plays, apart from the session

    std::vector<ShownMenu> menus;
    std::vector<EditorRef> editors;
    std::vector<std::pair<int, std::string>> renames;

private:
    void draw (dw::Context& ctx) override
    {
        sync();
        bounds.clear();
        ConsoleFrame console { ctx, *session, model, *controller, services,
                               [this] (dusk::MenuModel menu, float x, float y) { menus.push_back ({ std::move (menu), x, y }); },
                               bounds, ImVec2 (0.0f, 0.0f), 1.0f, interactive, {} };
        view.draw (console, area);
    }
};

std::vector<std::string> texts (const dusk::MenuModel& menu)
{
    std::vector<std::string> out;
    for (const auto& item : menu.items())
        if (item.kind != dusk::MenuItem::Kind::separator) out.push_back (item.text);
    return out;
}
} // namespace

TEST_CASE ("Native sends: the row's controls are in the registry, the knobs staggered", "[console][imgui][sends]")
{
    SendsRig rig;
    rig.frame();
    CHECK (rig.has ("aux"));
    for (int send = 1; send <= 4; ++send)
        for (const char* suffix : { "", ".name", ".value" })
        {
            const auto control = "aux.send" + std::to_string (send) + suffix;
            INFO (control);
            const auto r = rig.bound (control);
            CHECK_FALSE (r.isEmpty());
            CHECK (r.x >= rig.area.x);
            CHECK (r.right() <= rig.area.right());
        }
    CHECK (rig.bound ("aux.send2").y > rig.bound ("aux.send1").y);
    CHECK (rig.bound ("aux.send3").y == rig.bound ("aux.send1").y);
    CHECK_FALSE (rig.has ("aux.enabled"));

    SECTION ("compact mode draws the pill in its place")
    {
        rig.model.userCompact = true;
        rig.frame();
        CHECK (rig.has ("aux"));
        CHECK (rig.has ("aux.enabled"));
        CHECK (rig.has ("aux.editor"));
        CHECK_FALSE (rig.has ("aux.send1"));
    }
    SECTION ("names and PRE values fit their narrow send cells")
    {
        SendsRig narrow;
        narrow.area.w = 146;
        auto& io = ImGui::GetIO();
        io.Fonts->Clear();
        narrow.fonts = imgui::buildPanelFonts (*io.Fonts, daf_resources::dejavusans_ttf,
                                               static_cast<int> (daf_resources::dejavusans_ttf_size), 1.0f, false,
                                               daf_resources::dejavusans_bold_ttf,
                                               static_cast<int> (daf_resources::dejavusans_bold_ttf_size));
        REQUIRE (io.Fonts->Build());
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        auto& strip = narrow.session->track (kTrack).strip;
        for (std::size_t send = 0; send < P::kNumAuxSends; ++send)
        {
            strip.auxSendDb[send].store (-9.9f);
            strip.auxSendPreFader[send].store (true);
        }
        auto& name = narrow.session->auxLane (0).name;
        name.assign (sends::kAuxNameMaxChars, 'W');
        narrow.frame();

        auto* const font = narrow.fonts.labelBold;
        const auto& theme = imgui::consolePalette().widgets;
        const auto extentOf = [] (ImFont* face, ImWchar c, ImU32 colour) -> std::optional<std::pair<float, float>>
        {
            const auto* glyph = face->FindGlyphNoFallback (c);
            REQUIRE (glyph != nullptr);
            const auto u0 = WithinAbs (glyph->U0, 1.0e-6);
            const auto v0 = WithinAbs (glyph->V0, 1.0e-6);
            const auto* data = ImGui::GetDrawData();
            for (int list = 0; list < data->CmdListsCount; ++list)
            {
                const auto& vertices = data->CmdLists[list]->VtxBuffer;
                for (int i = 0; i + 3 < vertices.Size; ++i)
                    if (vertices[i].col == colour && u0.match (vertices[i].uv.x) && v0.match (vertices[i].uv.y))
                        return std::pair { vertices[i].pos.x, vertices[i + 2].pos.x };
            }
            return std::nullopt;
        };
        for (int send = 0; send < P::kNumAuxSends; ++send)
        {
            INFO (send);
            const auto cell = narrow.bound ("aux.send" + std::to_string (send + 1) + ".value");
            REQUIRE (font->CalcTextSizeA (9.0f, FLT_MAX, 0.0f, "-9.9 PRE").x > static_cast<float> (cell.w));
            const auto start = extentOf (font, '-', sends::captionColour (send, theme));
            const auto end = extentOf (font, 'E', sends::captionColour (send, theme));
            REQUIRE (start.has_value());
            REQUIRE (end.has_value());
            CHECK (start->first >= static_cast<float> (cell.x) - 0.5f);
            CHECK (end->second <= static_cast<float> (cell.right()) + 0.5f);
        }

        const auto nameCell = narrow.bound ("aux.send1.name");
        auto* const caption = narrow.fonts.captionBold;
        REQUIRE (caption->CalcTextSizeA (4.25f, FLT_MAX, 0.0f, name.c_str()).x > static_cast<float> (nameCell.w));
        const auto firstLetter = extentOf (caption, 'W', sends::captionColour (0, theme));
        const auto ellipsis = extentOf (caption, 0x2026, sends::captionColour (0, theme));
        REQUIRE (firstLetter.has_value());
        REQUIRE (ellipsis.has_value());
        CHECK (firstLetter->first >= static_cast<float> (nameCell.x) - 0.5f);
        CHECK (ellipsis->second <= static_cast<float> (nameCell.right()) + 0.5f);
    }
}

TEST_CASE ("Native sends: a drag moves a send inside one touch", "[console][imgui][sends]")
{
    SendsRig rig;
    auto& strip = rig.session->track (kTrack).strip;
    strip.auxSendDb[0].store (-12.0f);
    rig.frame();

    rig.drag (rig.centreOf ("aux.send1"), 30.0f, false);
    CHECK (strip.auxSendTouched[0].load());
    CHECK (rig.sendDb (0) > -12.0f + 1.0f);
    ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, false);
    rig.frames (2);
    CHECK_FALSE (strip.auxSendTouched[0].load());

    SECTION ("dragged to the bottom it stores OFF")
    {
        rig.drag (rig.centreOf ("aux.send1"), -400.0f);
        CHECK_THAT (rig.sendDb (0), WithinAbs (P::kAuxSendOffDb, 1.0e-6));
    }
    SECTION ("READ plays the lane, so a drag changes nothing")
    {
        const float before = rig.sendDb (0);
        rig.session->track (kTrack).automationMode.store ((int) AutomationMode::Read);
        rig.drag (rig.centreOf ("aux.send1"), 30.0f);
        CHECK_THAT (rig.sendDb (0), WithinAbs (before, 1.0e-6));
        CHECK_FALSE (strip.auxSendTouched[0].load());
    }
    SECTION ("covered, it takes no input")
    {
        const float before = rig.sendDb (0);
        rig.interactive = false;
        rig.drag (rig.centreOf ("aux.send1"), 30.0f);
        CHECK_THAT (rig.sendDb (0), WithinAbs (before, 1.0e-6));
    }
    SECTION ("compact mode putting the row away mid-drag ends the touch, once")
    {
        // Far enough after the drag above that this press is not its double-click.
        rig.frames (30);
        rig.drag (rig.centreOf ("aux.send1"), 30.0f, false);
        REQUIRE (strip.auxSendTouched[0].load());
        rig.model.userCompact = true;
        rig.frame();
        CHECK_FALSE (strip.auxSendTouched[0].load());
        const float dropped = rig.sendDb (0);

        // Back to the row with the button still down: the drag stays over.
        rig.model.userCompact = false;
        rig.frames (2);
        ImGui::GetIO().AddMousePosEvent (rig.centreOf ("aux.send1").x, rig.centreOf ("aux.send1").y - 60.0f);
        rig.frames (2);
        CHECK_FALSE (strip.auxSendTouched[0].load());
        CHECK_THAT (rig.sendDb (0), WithinAbs (dropped, 1.0e-6));
        ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, false);
        rig.frames (2);
        CHECK_FALSE (strip.auxSendTouched[0].load());
    }
}

TEST_CASE ("Native sends: the caption shows the live level and takes a typed one", "[console][imgui][sends]")
{
    SendsRig rig;
    auto& strip = rig.session->track (kTrack).strip;
    strip.auxSendDb[2].store (-20.0f);
    strip.auxSendPreFader[2].store (true);
    rig.frame();
    rig.click (rig.centreOf ("aux.send3.value"));
    CHECK (std::string (rig.entry.text) == "-20 PRE");
    CHECK (rig.view.capturesKeyboard());
    rig.frames (2);
    rig.tap (ImGuiKey_Escape);
    CHECK_FALSE (rig.view.capturesKeyboard());
    CHECK_THAT (rig.sendDb (2), WithinAbs (-20.0f, 1.0e-6));

    struct Typed
    {
        const char* text;
        float stored;
    };
    for (const auto& typed : { Typed { "+3 dB", 3.0f }, Typed { "off", P::kAuxSendOffDb }, Typed { "-59.9", -59.9f },
                               Typed { "-80", P::kAuxSendOffDb }, Typed { "10", P::kAuxSendMaxDb } })
    {
        INFO (typed.text);
        strip.auxSendDb[2].store (-20.0f);
        rig.frame();
        rig.click (rig.centreOf ("aux.send3.value"));
        rig.type (typed.text);
        CHECK_THAT (rig.sendDb (2), WithinAbs (typed.stored, 1.0e-4));
        CHECK_FALSE (strip.auxSendTouched[2].load());
        CHECK_FALSE (rig.view.capturesKeyboard());
    }

    SECTION ("text with no level in it changes nothing")
    {
        for (const char* text : { "abc", "\xe2\x88\x92" })
        {
            strip.auxSendDb[2].store (-20.0f);
            rig.frame();
            rig.click (rig.centreOf ("aux.send3.value"));
            rig.type (text);
            CHECK_THAT (rig.sendDb (2), WithinAbs (-20.0f, 1.0e-6));
        }
    }
    SECTION ("the caption follows what automation plays, not the setpoint")
    {
        rig.played = true;
        rig.model.channel (kTrack).auxSendDb[2] = -6.5f;
        rig.frame();
        rig.click (rig.centreOf ("aux.send3.value"));
        CHECK (std::string (rig.entry.text) == "-6.5 PRE");
    }
}

TEST_CASE ("Native sends: a send's right-click menu", "[console][imgui][sends]")
{
    SendsRig rig;
    auto& strip = rig.session->track (kTrack).strip;
    strip.auxSendDb[1].store (-9.0f);
    rig.frame();
    rig.click (rig.centreOf ("aux.send2"), ImGuiMouseButton_Right);
    REQUIRE (rig.menus.size() == 1);
    const auto first = rig.menus.front();
    CHECK (texts (first.menu)
           == std::vector<std::string> { "Track 3 AUX 2 send", "Switch to PRE-fader", "Reset to off", "MIDI Learn level...",
                                         "MIDI Learn pre/post..." });

    CHECK (first.menu.trigger (menus::kSendPrePost));
    CHECK (strip.auxSendPreFader[1].load());
    CHECK (first.menu.trigger (menus::kSendPrePost));
    CHECK_FALSE (strip.auxSendPreFader[1].load());
    CHECK (first.menu.trigger (menus::kSendReset));
    CHECK_THAT (rig.sendDb (1), WithinAbs (P::kAuxSendOffDb, 1.0e-6));

    CHECK (first.menu.trigger (menus::kSendLearnPrePost));
    REQUIRE (rig.menus.size() == 2);
    CHECK_THAT (rig.menus.back().x, WithinAbs (first.x, 1.0e-6));
    CHECK_THAT (rig.menus.back().y, WithinAbs (first.y, 1.0e-6));
    CHECK (rig.menus.back().menu.findText ("MIDI Learn (this track)...") != nullptr);

    SECTION ("PRE shows on the menu once the send taps before the fader")
    {
        strip.auxSendPreFader[1].store (true);
        rig.click (rig.centreOf ("aux.send2"), ImGuiMouseButton_Right);
        CHECK (rig.menus.back().menu.findText ("Switch to POST-fader") != nullptr);
    }
    SECTION ("READ leaves Reset listed but not to be picked")
    {
        strip.auxSendDb[1].store (-9.0f);
        rig.session->track (kTrack).automationMode.store ((int) AutomationMode::Read);
        rig.click (rig.centreOf ("aux.send2"), ImGuiMouseButton_Right);
        CHECK_FALSE (rig.menus.back().menu.trigger (menus::kSendReset));
        CHECK_THAT (rig.sendDb (1), WithinAbs (-9.0f, 1.0e-6));
        CHECK (rig.menus.back().menu.trigger (menus::kSendPrePost));
    }
    SECTION ("the strip body's menu does not open with it")
    {
        for (const auto& shown : rig.menus)
            CHECK (shown.menu.findText ("Fader group...") == nullptr);
    }
}

TEST_CASE ("Native sends: the compact AUX pill", "[console][imgui][sends]")
{
    SendsRig rig;
    auto& strip = rig.session->track (kTrack).strip;
    strip.auxSendDb[0].store (-6.0f);
    strip.auxSendPreFader[3].store (true);
    rig.model.userCompact = true;
    rig.frame();

    rig.click (rig.centreOf ("aux.enabled"));
    CHECK (strip.auxSendsBypassed.load());
    CHECK_THAT (rig.sendDb (0), WithinAbs (-6.0f, 1.0e-6));
    rig.click (rig.centreOf ("aux.enabled"));
    CHECK_FALSE (strip.auxSendsBypassed.load());

    rig.click (rig.centreOf ("aux.editor"));
    REQUIRE (rig.editors.size() == 1);
    CHECK (rig.editors.front() == EditorRef { EditorKind::channelSends, kTrack });

    rig.click (rig.centreOf ("aux.editor"), ImGuiMouseButton_Right);
    REQUIRE (rig.menus.size() == 1);
    const auto& menu = rig.menus.front().menu;
    CHECK (texts (menu)
           == std::vector<std::string> { "Track 3 AUX sends", "AUX 1: POST-fader", "AUX 2: POST-fader",
                                         "AUX 3: POST-fader", "AUX 4: PRE-fader", "Reset sends", "Open AUX editor..." });
    CHECK (menu.find (menus::kSendsTapFirst + 3)->ticked);
    CHECK (menu.trigger (menus::kSendsTapFirst));
    CHECK (strip.auxSendPreFader[0].load());
    CHECK (menu.trigger (menus::kSendsReset));
    for (int send = 0; send < P::kNumAuxSends; ++send)
        CHECK_THAT (rig.sendDb (send), WithinAbs (P::kAuxSendOffDb, 1.0e-6));
    CHECK (menu.trigger (menus::kSendsEditor));
    CHECK (rig.editors.size() == 2);
}

TEST_CASE ("Native sends: a double-click renames the aux for every strip", "[console][imgui][sends]")
{
    SendsRig rig;
    rig.session->auxLane (1).name = "Delay";
    rig.frame();
    rig.doubleClick (rig.centreOf ("aux.send2.name"));
    CHECK (rig.view.capturesKeyboard());
    rig.type ("  Reverb Plate Hall ");
    CHECK_FALSE (rig.view.capturesKeyboard());
    REQUIRE (rig.renames.size() == 1);
    CHECK (rig.renames.front() == std::make_pair (1, std::string ("Reverb Plate")));

    SECTION ("an empty name keeps the one it had")
    {
        rig.doubleClick (rig.centreOf ("aux.send2.name"));
        rig.type ("   ");
        CHECK (rig.renames.size() == 1);
    }
    SECTION ("another session drops the name being typed")
    {
        rig.sends->startRename (*rig.session, 0);
        CHECK (rig.view.capturesKeyboard());
        rig.view.sessionReplaced();
        CHECK_FALSE (rig.view.capturesKeyboard());
    }
    SECTION ("compact mode putting the names away drops the one being typed")
    {
        rig.doubleClick (rig.centreOf ("aux.send2.name"));
        REQUIRE (rig.view.capturesKeyboard());
        rig.model.userCompact = true;
        rig.frame();
        CHECK_FALSE (rig.view.capturesKeyboard());
        rig.model.userCompact = false;
        rig.frame();
        CHECK_FALSE (rig.view.capturesKeyboard());
        CHECK (rig.renames.size() == 1);
    }
}

TEST_CASE ("Native sends: what a send reads and accepts", "[console][sends]")
{
    float value = 0.0f;
    CHECK (sends::parseTyped ("+3 dB", value, nullptr));
    CHECK_THAT (value, WithinAbs (3.0f, 1.0e-6));
    CHECK (sends::parseTyped ("OFF", value, nullptr));
    CHECK_THAT (sends::storedDb (value), WithinAbs (P::kAuxSendOffDb, 1.0e-6));
    value = 1.0f;
    CHECK_FALSE (sends::parseTyped ("\xe2\x88\x92", value, nullptr));
    CHECK_FALSE (sends::parseTyped ("", value, nullptr));
    CHECK_THAT (value, WithinAbs (1.0f, 1.0e-6));

    CHECK_THAT (sends::knobDb (P::kAuxSendOffDb), WithinAbs (P::kAuxSendMinDb, 1.0e-6));
    CHECK_THAT (sends::storedDb (-59.9f), WithinAbs (-59.9f, 1.0e-4));
    CHECK_THAT (sends::knobRange().fromNorm (0.5f), WithinAbs (-12.0f, 1.0e-3));

    CHECK (sends::auxName ("  Hall  ") == "Hall");
    CHECK (sends::auxName ("Abcdefghijklmnop") == "Abcdefghijkl");
    CHECK (sends::auxName ("\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9")
           .size() == 24);
    CHECK (sends::outline (false) == 0);
    CHECK (sends::outline (true) != 0);
}

TEST_CASE ("Console menus: a send menu without its actions lists what it cannot do", "[console][menu][sends]")
{
    const auto menu = menus::sendMenu (0, 3, true, {});
    CHECK (texts (menu)
           == std::vector<std::string> { "Track 1 AUX 4 send", "Switch to POST-fader", "Reset to off",
                                         "MIDI Learn level...", "MIDI Learn pre/post..." });
    CHECK_FALSE (menu.trigger (menus::kSendPrePost));
    CHECK_FALSE (menu.find (menus::kSendReset)->enabled);
}

TEST_CASE ("Console menus: a send reset picked after the track went to READ changes nothing", "[console][menu][sends]")
{
    auto session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    ConsoleController controller (*session, model, transport, [] { return 48000.0; });
    auto& track = session->track (kTrack);
    for (auto& send : track.strip.auxSendDb)
        send.store (-6.0f);
    track.automationMode.store ((int) AutomationMode::Touch);
    const auto one = menus::sendMenu (*session, model, controller, kTrack, 1, {});
    const auto all = menus::sendsMenu (*session, model, controller, kTrack, {});
    REQUIRE (one.find (menus::kSendReset)->enabled);
    REQUIRE (all.find (menus::kSendsReset)->enabled);

    // An undo behind the open menu takes the track back to READ.
    track.automationMode.store ((int) AutomationMode::Read);
    CHECK (one.trigger (menus::kSendReset));
    CHECK (all.trigger (menus::kSendsReset));
    for (int send = 0; send < P::kNumAuxSends; ++send)
    {
        INFO (send);
        CHECK_THAT (track.strip.auxSendDb[(size_t) send].load(), WithinAbs (-6.0, 1.0e-6));
        CHECK_FALSE (track.strip.auxSendTouched[(size_t) send].load());
    }

    track.automationMode.store ((int) AutomationMode::Touch);
    CHECK (one.trigger (menus::kSendReset));
    CHECK_THAT (track.strip.auxSendDb[1].load(), WithinAbs (P::kAuxSendOffDb, 1.0e-6));
}

namespace
{
class PanelRig final : public ImGuiRig
{
public:
    PanelRig()
    {
        imgui::AuxSendsActions actions;
        actions.send = [this] (int send, Gesture gesture, float db) { sent.push_back ({ send, gesture, db }); };
        actions.rename = [this] (int lane, const std::string& name) { renames.emplace_back (lane, name); };
        view.emplace (*session, kTrack, std::move (actions));
    }

    ImVec2 centreOf (const std::string& control) const
    {
        ImVec2 min, max;
        REQUIRE (view->controlRectForScenario (control, min, max));
        return { (min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f };
    }

    struct Sent
    {
        int send;
        Gesture gesture;
        float db;
    };

    std::unique_ptr<Session> session = std::make_unique<Session>();
    std::optional<imgui::AuxSendsView> view;
    std::vector<Sent> sent;
    std::vector<std::pair<int, std::string>> renames;

private:
    void draw (dw::Context& ctx) override
    {
        const auto size = view->preferredSize();
        view->draw (ctx, { 20.0f, 20.0f }, size);
    }
};
} // namespace

TEST_CASE ("AUX sends panel: four sends under their names, driven through the controller's gestures",
           "[imgui][sends]")
{
    PanelRig rig;
    rig.session->track (kTrack).name = "Vocal";
    rig.session->track (kTrack).strip.liveAuxSendDb[0].store (-12.0f);
    rig.frame();
    for (const char* control : { "send1", "send2", "send3", "send4", "send1.name", "send4.value" })
    {
        INFO (control);
        ImVec2 min, max;
        CHECK (rig.view->controlRectForScenario (control, min, max));
    }
    ImVec2 min, max;
    CHECK_FALSE (rig.view->controlRectForScenario ("send5", min, max));

    rig.drag (rig.centreOf ("send1"), 30.0f);
    REQUIRE (rig.sent.size() >= 3);
    CHECK (rig.sent.front().gesture == Gesture::begin);
    CHECK_THAT (rig.sent.front().db, WithinAbs (-12.0f, 1.0e-6));
    CHECK (rig.sent[1].gesture == Gesture::value);
    CHECK (rig.sent[1].db > -12.0f);
    CHECK (rig.sent.back().gesture == Gesture::end);

    SECTION ("a typed level is one gesture")
    {
        rig.sent.clear();
        rig.click (rig.centreOf ("send2.value"));
        CHECK (rig.view->capturesKeyboard());
        CHECK_FALSE (rig.view->escapeDismisses());
        rig.type ("-6");
        REQUIRE (rig.sent.size() == 3);
        CHECK (rig.sent[1].send == 1);
        CHECK_THAT (rig.sent[1].db, WithinAbs (-6.0f, 1.0e-6));
        CHECK (rig.view->escapeDismisses());
    }
    SECTION ("READ locks the knobs")
    {
        rig.sent.clear();
        rig.session->track (kTrack).automationMode.store ((int) AutomationMode::Read);
        rig.drag (rig.centreOf ("send3"), 30.0f);
        CHECK (rig.sent.empty());
    }
    SECTION ("a double-click on a name renames the aux")
    {
        rig.doubleClick (rig.centreOf ("send3.name"));
        rig.type ("Plate");
        REQUIRE (rig.renames.size() == 1);
        CHECK (rig.renames.front() == std::make_pair (2, std::string ("Plate")));
    }
    SECTION ("follows Appearance with dark ink when Light")
    {
        struct RestoreTint
        {
            unsigned int tint = imgui::lightTintRgb();
            ~RestoreTint() { imgui::setLightTintRgb (tint); }
        } restore;
        imgui::setLightTintRgb (imgui::kDefaultLightTint);

        REQUIRE (rig.view->followsAppearance());
        rig.light = true;
        rig.frame();

        const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
        int maxGlyphLuma = 0;
        const auto* data = ImGui::GetDrawData();
        for (int list = 0; list < data->CmdListsCount; ++list)
            for (const auto& v : data->CmdLists[list]->VtxBuffer)
            {
                if (! (v.uv.x < white.x || white.x < v.uv.x || v.uv.y < white.y || white.y < v.uv.y)) continue;
                const int r = static_cast<int> ((v.col >> IM_COL32_R_SHIFT) & 0xff);
                const int g = static_cast<int> ((v.col >> IM_COL32_G_SHIFT) & 0xff);
                const int b = static_cast<int> ((v.col >> IM_COL32_B_SHIFT) & 0xff);
                maxGlyphLuma = std::max (maxGlyphLuma, (r * 299 + g * 587 + b * 114) / 1000);
            }
        CHECK (maxGlyphLuma < 128);
    }
}

namespace
{
std::vector<std::uint32_t> codePointsOf (const std::string& text)
{
    std::vector<std::uint32_t> points;
    for (std::size_t i = 0; i < text.size();)
    {
        const std::uint32_t lead = static_cast<unsigned char> (text[i]);
        const std::size_t length = lead < 0x80u ? 1 : lead < 0xe0u ? 2 : lead < 0xf0u ? 3 : 4;
        std::uint32_t point = length == 1 ? lead : lead & (0x3fu >> (length - 1));
        for (std::size_t k = 1; k < length && i + k < text.size(); ++k)
            point = (point << 6) | (static_cast<unsigned char> (text[i + k]) & 0x3fu);
        points.push_back (point);
        i += length;
    }
    return points;
}
} // namespace

// A mark the console faces do not bake draws as a question mark.
TEST_CASE ("The console faces bake every mark a send caption draws", "[console][sends]")
{
    const auto baked = [] (std::uint32_t point)
    {
        for (const ImWchar* range = dw::consoleGlyphRanges(); range[0] != 0; range += 2)
            if (point >= static_cast<std::uint32_t> (range[0]) && point <= static_cast<std::uint32_t> (range[1]))
                return true;
        return false;
    };
    for (const auto& caption : { auxSendCaption (kAuxSendKnobOffDb, false), auxSendCaption (kAuxSendKnobOffDb, true),
                                 auxSendCaption (-6.5, false), auxSendCaption (-24.0, true) })
        for (const auto point : codePointsOf (caption))
        {
            INFO (caption << " holds U+" << std::hex << point);
            CHECK (baked (point));
        }
}

// The aux return lanes do not follow Appearance, so they stay dark while the
// console is Light, and the helpers they share with the console must answer for
// the theme they draw with.
TEST_CASE ("Console helpers shared with a dark panel keep its colours while the console is Light", "[console][sends]")
{
    struct RestoreAppearance
    {
        bool was = imgui::lightAppearance();
        unsigned int tint = imgui::lightTintRgb();
        ~RestoreAppearance()
        {
            imgui::setLightTintRgb (tint);
            imgui::setLightAppearance (was);
        }
    } restore;
    const auto& dark = imgui::consolePalette (false).widgets;
    const auto& light = imgui::consolePalette (true).widgets;
    CHECK_FALSE (imgui::isLightTheme (dark));
    CHECK (imgui::isLightTheme (light));
    const auto darkFill = dark.panelFill;
    imgui::setLightTintRgb (0xddeeff);
    CHECK (light.panelFill == IM_COL32 (0xdd, 0xee, 0xff, 255));
    CHECK (light.background != light.panelFill);
    imgui::setLightTintRgb (0);
    CHECK (light.panelFill == IM_COL32 (170, 170, 170, 255));
    CHECK (light.knobTick == IM_COL32_BLACK);
    CHECK (dark.panelFill == darkFill);

    imgui::setLightAppearance (false);
    std::vector<ImU32> darkCaptions;
    for (int send = 0; send < P::kNumAuxSends; ++send)
        darkCaptions.push_back (sends::captionColour (send, dark));
    const auto darkOff = imgui::automationModeStyle (0, dark).offText;

    imgui::setLightAppearance (true);
    for (int send = 0; send < P::kNumAuxSends; ++send)
    {
        INFO (send);
        CHECK (sends::captionColour (send, dark) == darkCaptions[(size_t) send]);
        CHECK (sends::captionColour (send, light) != darkCaptions[(size_t) send]);
    }
    CHECK (imgui::automationModeStyle (0, dark).offText == darkOff);
    CHECK (imgui::automationModeStyle (0, light).offText == imgui::consolePalette (true).moduleDimInk);
}
