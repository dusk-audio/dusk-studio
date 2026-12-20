#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/device/DeviceManager.h"
#include "ui/imgui/DuskTheme.h"
#include "ui/imgui/HardwareInsertView.h"
#include <DearImGui/imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The hardware insert view, with no window and no GL: frames are submitted, pointer
// events go through Dear ImGui's own input queue, and what is asserted is what the
// view reports and what it leaves in the insert's settings.

namespace dw = DuskWidgets;
namespace hw = duskstudio::hwinsert;
using duskstudio::HardwareInsertParams;
using duskstudio::HardwareInsertRouting;
using duskstudio::imgui::DuskPanelView;
using Catch::Matchers::WithinAbs;

namespace
{
class Headless
{
public:
    Headless()
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.DisplaySize = ImVec2 (600.0f, 600.0f);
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
    }

    ~Headless()
    {
        view.reset();
        ImGui::DestroyContext (context);
    }

    void show (std::unique_ptr<DuskPanelView> shown)
    {
        view = std::move (shown);
        frame();
    }

    void frame()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos (ImVec2 (0.0f, 0.0f));
        ImGui::SetNextWindowSize (ImGui::GetIO().DisplaySize);
        ImGui::Begin ("##panel", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                                              | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = &duskstudio::imgui::consolePalette (light).widgets;
        ctx.fonts = &fonts;
        ctx.drag = &drag;
        ctx.scale = 1.0f;
        view->draw (ctx, ImVec2 (0.0f, 0.0f), view->preferredSize());
        ImGui::End();
        ImGui::Render();
    }

    void move (ImVec2 point)
    {
        ImGui::GetIO().AddMousePosEvent (point.x, point.y);
        frame();
    }

    void button (bool down)
    {
        ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, down);
        frame();
    }

    void key (ImGuiKey pressed)
    {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent (pressed, true);
        frame();
        io.AddKeyEvent (pressed, false);
        frame();
    }

    void shiftTab()
    {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent (ImGuiMod_Shift, true);
        io.AddKeyEvent (ImGuiKey_Tab, true);
        frame();
        io.AddKeyEvent (ImGuiKey_Tab, false);
        io.AddKeyEvent (ImGuiMod_Shift, false);
        frame();
    }

    // The control Dear ImGui's keyboard focus is on, by the view's own item names.
    std::string focused() const
    {
        auto* window = ImGui::FindWindowByName ("##panel");
        for (const char* name : { "##hw-output-volume", "##hw-output", "##hw-input", "##hw-input-volume", "##hw-ping",
                                  "##hw-latency", "##hw-dry-wet", "Stereo", "Mid/Side", "Mono", "##hw-cancel",
                                  "##hw-done" })
            if (window != nullptr && window->GetID (name) == GImGui->NavId)
                return name;
        return {};
    }

    bool ringShown() const { return GImGui->NavCursorVisible; }

    void type (const char* text)
    {
        ImGui::GetIO().AddInputCharactersUTF8 (text);
        frame();
    }

    void clickAt (ImVec2 point)
    {
        move (point);
        button (true);
        button (false);
    }

    ImVec2 point (const std::string& control, float position = 0.5f) const
    {
        ImVec2 at;
        REQUIRE (view->controlPointForScenario (control, at, position));
        return at;
    }

    void click (const std::string& control) { clickAt (point (control)); }

    std::unique_ptr<DuskPanelView> view;
    bool light = false;

private:
    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
};

hw::DeviceChannels twoByTwo()
{
    hw::DeviceChannels device;
    device.present = true;
    device.outputs = { "Out 1", "Out 2" };
    device.inputs = { "In 1", "In 2" };
    device.sampleRate = 44100.0;
    return device;
}

struct Rig
{
    explicit Rig (bool modal = true, bool mono = false)
        : controller (std::make_shared<hw::Controller> (params, [] { return twoByTwo(); }, mono))
    {
        auto routing = std::make_unique<HardwareInsertRouting>();
        routing->outputChL = 0;
        routing->outputChR = 1;
        routing->latencySamples = 64;
        params.routing.publish (std::move (routing));
        duskstudio::imgui::HardwareInsertViewHost host;
        host.pressed = [this] (std::optional<hw::Control> control,
                               std::optional<std::chrono::steady_clock::time_point> downAt)
        {
            presses.push_back (control);
            timed.push_back (downAt.has_value());
        };
        host.listOpen = [this] { return open; };
        headless.show (duskstudio::imgui::makeHardwareInsertView (controller, modal, std::move (host)));
        headless.frame();
    }

    HardwareInsertParams params;
    std::shared_ptr<hw::Controller> controller;
    std::vector<std::optional<hw::Control>> presses;
    std::vector<bool> timed;
    std::optional<hw::Control> open;
    Headless headless;
};
} // namespace

TEST_CASE ("Hardware insert view is the size its layout takes, with Cancel and Done only as a dialog")
{
    Rig modal;
    const auto size = modal.headless.view->preferredSize();
    CHECK_THAT (size.x, WithinAbs (480.0, 1.0e-6));
    CHECK_THAT (size.y, WithinAbs (432.0, 1.0e-6));
    ImVec2 min, max;
    CHECK (modal.headless.view->controlRectForScenario ("done", min, max));

    Rig inlined (false, true);
    CHECK_THAT (inlined.headless.view->preferredSize().y, WithinAbs (384.0, 1.0e-6));
    CHECK_FALSE (inlined.headless.view->controlRectForScenario ("cancel", min, max));
    CHECK (inlined.headless.view->controlRectForScenario ("mono", min, max));
    CHECK_FALSE (inlined.headless.view->escapeDismisses());
}

TEST_CASE ("Hardware insert view reports a click on a channel box when the button comes up")
{
    Rig rig;
    rig.headless.move (rig.headless.point ("output"));
    rig.headless.button (true);
    CHECK (rig.presses.empty());
    rig.headless.button (false);
    REQUIRE (rig.presses.size() == 1);
    CHECK (rig.presses.front() == hw::Control::output);
    CHECK (rig.timed.front());

    rig.headless.click ("title");
    REQUIRE (rig.presses.size() == 2);
    CHECK_FALSE (rig.presses.back().has_value());
}

TEST_CASE ("Hardware insert view switches the format from its radio buttons")
{
    Rig rig;
    rig.headless.click ("mid-side");
    CHECK (rig.params.routing.current().format == hw::kMidSide);
    CHECK (rig.params.routing.current().outputChL == 0);
}

TEST_CASE ("Hardware insert view sets a level where the slider is pressed, and a double-click resets it")
{
    Rig rig;
    rig.headless.click ("output-volume");
    const float pressed = rig.params.outputGainDb.load();
    CHECK (pressed > -12.0f);
    CHECK (pressed < 0.0f);

    rig.headless.click ("output-volume");
    CHECK_THAT (rig.params.outputGainDb.load(), WithinAbs (0.0, 1.0e-6));

    rig.headless.clickAt (rig.headless.point ("dry-wet", 0.0f));
    CHECK (rig.params.dryWet.load() < 0.05f);
}

TEST_CASE ("Hardware insert view takes a typed level on Tab, and opens a box's list from the keyboard")
{
    Rig rig;
    rig.headless.key (ImGuiKey_Tab);
    CHECK (rig.headless.view->capturesKeyboard());
    rig.headless.key (ImGuiKey_Backspace);
    rig.headless.type ("-7.5");
    rig.headless.key (ImGuiKey_Enter);
    CHECK_THAT (rig.params.outputGainDb.load(), WithinAbs (-7.5, 1.0e-6));

    rig.headless.key (ImGuiKey_Tab);
    CHECK (rig.presses.empty());
    rig.headless.key (ImGuiKey_Space);
    REQUIRE (rig.presses.size() == 1);
    CHECK (rig.presses.back() == hw::Control::output);
    CHECK_FALSE (rig.timed.back());

    rig.headless.key (ImGuiKey_Tab);
    rig.headless.key (ImGuiKey_Enter);
    REQUIRE (rig.presses.size() == 2);
    CHECK (rig.presses.back() == hw::Control::input);
    CHECK_FALSE (rig.timed.back());
}

TEST_CASE ("Hardware insert view pings, and shows the answer between frames")
{
    Rig rig;
    rig.headless.click ("ping");
    CHECK (rig.params.pingPending.load());
    CHECK (rig.controller->pinging());

    const auto before = rig.headless.view->liveStamp();
    rig.params.pingResult.store (441);
    rig.params.pingPending.store (false);
    const auto after = rig.headless.view->liveStamp();
    CHECK (before != after);
    CHECK (rig.params.routing.current().latencySamples == 441);
    CHECK (rig.controller->status().text == "Detected: 441 sam (10.00 ms)");
}

TEST_CASE ("Hardware insert view's Cancel puts the settings back and Done keeps them")
{
    Rig cancel;
    cancel.headless.click ("mid-side");
    cancel.headless.click ("cancel");
    CHECK (cancel.params.routing.current().format == hw::kStereo);
    CHECK (cancel.headless.view->takeDismissRequest());
    CHECK_FALSE (cancel.headless.view->takeDismissRequest());

    Rig done;
    done.headless.click ("mid-side");
    done.headless.click ("done");
    CHECK (done.params.routing.current().format == hw::kMidSide);
    CHECK (done.headless.view->takeDismissRequest());
}

TEST_CASE ("Hardware insert view's Tab order runs through every control, the buttons included")
{
    static const std::vector<std::string> order { "##hw-output-volume", "##hw-output", "##hw-input",
                                                  "##hw-input-volume", "##hw-ping", "##hw-latency", "##hw-dry-wet",
                                                  "Stereo", "Mid/Side", "##hw-cancel", "##hw-done" };
    SECTION ("Tab goes forward and wraps")
    {
        Rig rig;
        std::vector<std::string> seen;
        for (std::size_t i = 0; i <= order.size(); ++i)
        {
            rig.headless.key (ImGuiKey_Tab);
            seen.push_back (rig.headless.focused());
        }
        auto expected = order;
        expected.push_back (order.front());
        CHECK (seen == expected);
    }
    SECTION ("Shift+Tab goes back from the end")
    {
        Rig rig;
        std::vector<std::string> seen;
        for (std::size_t i = 0; i < order.size(); ++i)
        {
            rig.headless.shiftTab();
            seen.push_back (rig.headless.focused());
        }
        CHECK (seen == std::vector<std::string> (order.rbegin(), order.rend()));
    }
    SECTION ("the inline panel has no Cancel or Done, but Ping is a stop")
    {
        Rig rig (false);
        for (int i = 0; i < 5; ++i)
            rig.headless.key (ImGuiKey_Tab);
        CHECK (rig.headless.focused() == "##hw-ping");
        rig.headless.key (ImGuiKey_Space);
        CHECK (rig.params.pingPending.load());
        for (int i = 0; i < 5; ++i)
            rig.headless.shiftTab();
        CHECK (rig.headless.focused() == "Mid/Side");
    }
}

TEST_CASE ("Hardware insert view presses a focused button from the keyboard, with the ring only after a key")
{
    SECTION ("Return on Cancel puts the settings back")
    {
        Rig rig;
        rig.headless.click ("mid-side");
        CHECK_FALSE (rig.headless.ringShown());
        rig.headless.key (ImGuiKey_Tab);
        CHECK (rig.headless.focused() == "Mid/Side");
        CHECK (rig.headless.ringShown());
        rig.headless.key (ImGuiKey_Tab);
        CHECK (rig.headless.focused() == "##hw-cancel");
        CHECK_FALSE (rig.headless.view->takeDismissRequest());
        rig.headless.key (ImGuiKey_Enter);
        CHECK (rig.params.routing.current().format == hw::kStereo);
        CHECK (rig.headless.view->takeDismissRequest());
    }
    SECTION ("Space on Done keeps them")
    {
        Rig rig;
        rig.headless.click ("mid-side");
        CHECK_FALSE (rig.headless.view->claimsShortcut (duskstudio::imgui::ShellShortcut::playStop));
        for (int i = 0; i < 3; ++i)
            rig.headless.key (ImGuiKey_Tab);
        CHECK (rig.headless.focused() == "##hw-done");
        CHECK (rig.headless.view->claimsShortcut (duskstudio::imgui::ShellShortcut::playStop));
        rig.headless.key (ImGuiKey_Space);
        CHECK (rig.params.routing.current().format == hw::kMidSide);
        CHECK (rig.headless.view->takeDismissRequest());
    }
    SECTION ("Ping answers Return")
    {
        Rig rig;
        rig.headless.click ("latency");
        rig.headless.shiftTab();
        CHECK (rig.headless.focused() == "##hw-ping");
        rig.headless.key (ImGuiKey_Enter);
        CHECK (rig.params.pingPending.load());
    }
}

TEST_CASE ("Hardware insert view's Escape is Cancel in the dialog and does nothing inline")
{
    SECTION ("the dialog puts the settings back and closes")
    {
        Rig rig;
        rig.headless.clickAt (rig.headless.point ("output-volume", 0.95f));
        rig.headless.click ("mid-side");
        REQUIRE (rig.params.outputGainDb.load() > 5.0f);
        CHECK_FALSE (rig.headless.view->escapeDismisses());
        rig.headless.key (ImGuiKey_Escape);
        CHECK_THAT (rig.params.outputGainDb.load(), WithinAbs (0.0, 1.0e-6));
        CHECK (rig.params.routing.current().format == hw::kStereo);
        CHECK (rig.headless.view->takeDismissRequest());
    }
    SECTION ("Escape in a typed level only drops the typing")
    {
        Rig rig;
        rig.headless.key (ImGuiKey_Tab);
        REQUIRE (rig.headless.view->capturesKeyboard());
        rig.headless.key (ImGuiKey_Escape);
        CHECK_FALSE (rig.headless.view->takeDismissRequest());
        rig.headless.key (ImGuiKey_Escape);
        CHECK (rig.headless.view->takeDismissRequest());
    }
    SECTION ("the inline panel keeps the change and stays")
    {
        Rig rig (false);
        rig.headless.clickAt (rig.headless.point ("output-volume", 0.95f));
        rig.headless.key (ImGuiKey_Escape);
        CHECK (rig.params.outputGainDb.load() > 5.0f);
        CHECK_FALSE (rig.headless.view->takeDismissRequest());
    }
}

TEST_CASE ("Hardware insert panel reads to assistive technology as levels, boxes and a format")
{
    HardwareInsertParams params;
    const hw::Controller controller (params, [] { return twoByTwo(); }, false);
    const auto nodes = duskstudio::imgui::hardwareInsertNodes (controller, true);
    const auto find = [&nodes] (const std::string& id)
    {
        return std::find_if (nodes.begin(), nodes.end(), [&id] (const auto& node) { return node.id == id; });
    };
    REQUIRE (find ("hw.output-volume") != nodes.end());
    CHECK (find ("hw.output-volume")->role == duskstudio::a11y::Role::slider);
    CHECK (find ("hw.output-volume")->valueText == "0.0 dB");
    REQUIRE (find ("hw.output") != nodes.end());
    CHECK (find ("hw.output")->valueText == "(none)");
    REQUIRE (find ("hw.stereo") != nodes.end());
    CHECK (find ("hw.stereo")->checked == true);
    CHECK (find ("hw.mono") == nodes.end());
    CHECK (find ("hw.done") != nodes.end());
    CHECK (find ("hw.status") == nodes.end());
}

TEST_CASE ("A hardware insert panel that goes stops its controller following the devices")
{
    duskstudio::device::DeviceManager devices;
    HardwareInsertParams params;
    int reads = 0;
    auto controller = std::make_shared<hw::Controller> (params, [&reads] { ++reads; return twoByTwo(); }, false);
    controller->follow (devices);
    auto panel = duskstudio::imgui::HardwareInsertPanel::create (controller, true, {});
    const auto view = panel->makeView();
    controller.reset();
    REQUIRE (devices.changeListenerCount() == 1);
    devices.notifyChange();
    CHECK (reads == 2);

    // The view keeps the controller, as the window holding it does until its deletion.
    panel.reset();
    CHECK (devices.changeListenerCount() == 0);
    devices.notifyChange();
    CHECK (reads == 2);
}

TEST_CASE ("Hardware insert modal follows Appearance while the inline aux-lane panel stays dark")
{
    struct RestoreTint
    {
        unsigned int tint = duskstudio::imgui::lightTintRgb();
        ~RestoreTint() { duskstudio::imgui::setLightTintRgb (tint); }
    } restore;
    duskstudio::imgui::setLightTintRgb (duskstudio::imgui::kDefaultLightTint);

    Rig modalRig (true);
    CHECK (modalRig.headless.view->followsAppearance());
    Rig inlineRig (false);
    CHECK_FALSE (inlineRig.headless.view->followsAppearance());

    modalRig.headless.light = true;
    modalRig.headless.frame();
    const auto& lightWidgets = duskstudio::imgui::consolePalette (true).widgets;
    const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
    bool sawPanelFill = false;
    int maxGlyphLuma = 0;
    const auto* data = ImGui::GetDrawData();
    for (int list = 0; list < data->CmdListsCount; ++list)
        for (const auto& v : data->CmdLists[list]->VtxBuffer)
        {
            if (v.col == lightWidgets.panelFill)
                sawPanelFill = true;
            if (v.uv.x < white.x || white.x < v.uv.x || v.uv.y < white.y || white.y < v.uv.y)
            {
                const int r = static_cast<int> ((v.col >> IM_COL32_R_SHIFT) & 0xff);
                const int g = static_cast<int> ((v.col >> IM_COL32_G_SHIFT) & 0xff);
                const int b = static_cast<int> ((v.col >> IM_COL32_B_SHIFT) & 0xff);
                maxGlyphLuma = std::max (maxGlyphLuma, (r * 299 + g * 587 + b * 114) / 1000);
            }
        }
    CHECK (sawPanelFill);
    CHECK (maxGlyphLuma < 128);
}
