#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "ui/imgui/DuskTheme.h"
#include "ui/imgui/IoConfigView.h"

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The input settings view, with no window and no GL: frames are submitted, pointer and
// key events go through Dear ImGui's own input queue, and what is asserted is what the
// view reports.

namespace dw = DuskWidgets;
namespace io = duskstudio::ioconfig;
using duskstudio::imgui::DuskPanelView;
using duskstudio::imgui::IoConfigState;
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
        auto& imguiIo = ImGui::GetIO();
        imguiIo.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        imguiIo.DisplaySize = ImVec2 (600.0f, 600.0f);
        imguiIo.DeltaTime = 1.0f / 60.0f;
        imguiIo.IniFilename = nullptr;
        imguiIo.LogFilename = nullptr;
        imguiIo.Fonts->Flags |= ImFontAtlasFlags_NoBakedLines;
        imguiIo.Fonts->AddFontDefault();
        imguiIo.Fonts->Build();
        imguiIo.Fonts->SetTexID (static_cast<ImTextureID> (1));
        ImFont* const font = imguiIo.Fonts->Fonts.front();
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

    void key (ImGuiKey pressed, bool shift = false)
    {
        auto& imguiIo = ImGui::GetIO();
        if (shift) imguiIo.AddKeyEvent (ImGuiMod_Shift, true);
        imguiIo.AddKeyEvent (pressed, true);
        frame();
        imguiIo.AddKeyEvent (pressed, false);
        if (shift) imguiIo.AddKeyEvent (ImGuiMod_Shift, false);
        frame();
    }

    void clickAt (ImVec2 point)
    {
        auto& imguiIo = ImGui::GetIO();
        imguiIo.AddMousePosEvent (point.x, point.y);
        frame();
        imguiIo.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
        frame();
        imguiIo.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
        frame();
    }

    bool click (const std::string& control)
    {
        ImVec2 point;
        if (! view->controlPointForScenario (control, point))
            return false;
        clickAt (point);
        return true;
    }

    std::unique_ptr<DuskPanelView> view;
    bool light = false;

private:
    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
};

struct IoHarness
{
    explicit IoHarness (int mode)
    {
        state->mode = mode;
        for (const auto field : io::kAllFields)
            state->values[static_cast<std::size_t> (field)] = io::controlName (field) + " value";
        duskstudio::imgui::IoConfigContent content;
        content.state = [shared = state] { return *shared; };
        content.pressed = [this] (std::optional<io::Field> field, std::optional<std::chrono::steady_clock::time_point> downAt)
        {
            presses.push_back (field);
            clicks.push_back (downAt.has_value());
        };
        headless.show (duskstudio::imgui::makeIoConfigView (std::move (content)));
    }

    std::shared_ptr<IoConfigState> state = std::make_shared<IoConfigState>();
    std::vector<std::optional<io::Field>> presses;
    std::vector<bool> clicks;
    Headless headless;
};
} // namespace

TEST_CASE ("Input settings view is the size its mode's rows take")
{
    IoHarness harness (io::kMono);
    const auto mono = io::layout (io::kMono);
    REQUIRE_THAT (harness.headless.view->preferredSize().x, WithinAbs (mono.width, 1.0e-6));
    REQUIRE_THAT (harness.headless.view->preferredSize().y, WithinAbs (mono.height, 1.0e-6));
    harness.state->mode = io::kMidi;
    REQUIRE_THAT (harness.headless.view->preferredSize().y, WithinAbs (io::layout (io::kMidi).height, 1.0e-6));
}

TEST_CASE ("Input settings view reports the row a press lands on, and a press beside the rows")
{
    IoHarness harness (io::kStereo);
    REQUIRE (harness.headless.click ("input_r"));
    REQUIRE (harness.headless.click ("mode"));
    REQUIRE_FALSE (harness.headless.click ("midi_port"));
    REQUIRE (harness.headless.click ("at:0.5,0.1"));
    REQUIRE (harness.presses == std::vector<std::optional<io::Field>> { io::Field::inputR, io::Field::mode, std::nullopt });
}

TEST_CASE ("Input settings view reports a click when the button comes up on the box it went down on")
{
    IoHarness harness (io::kStereo);
    ImVec2 mode, inputR;
    REQUIRE (harness.headless.view->controlPointForScenario ("mode", mode));
    REQUIRE (harness.headless.view->controlPointForScenario ("input_r", inputR));
    auto& imguiIo = ImGui::GetIO();
    imguiIo.AddMousePosEvent (mode.x, mode.y);
    harness.headless.frame();
    imguiIo.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
    harness.headless.frame();
    REQUIRE (harness.presses.empty());
    imguiIo.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
    harness.headless.frame();
    REQUIRE (harness.presses == std::vector<std::optional<io::Field>> { io::Field::mode });
    REQUIRE (harness.clicks == std::vector<bool> { true });

    SECTION ("and nothing for a press dragged off to another box")
    {
        imguiIo.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
        harness.headless.frame();
        imguiIo.AddMousePosEvent (inputR.x, inputR.y);
        harness.headless.frame();
        imguiIo.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
        harness.headless.frame();
        REQUIRE (harness.presses.size() == 1);
    }

    SECTION ("and a key with no time")
    {
        harness.headless.key (ImGuiKey_Enter);
        REQUIRE (harness.clicks == std::vector<bool> { true, false });
    }
}

TEST_CASE ("Input settings view opens the list of the row Tab moved to")
{
    IoHarness harness (io::kMidi);
    harness.headless.key (ImGuiKey_Enter);
    harness.headless.key (ImGuiKey_Tab);
    harness.headless.key (ImGuiKey_Tab);
    harness.headless.key (ImGuiKey_DownArrow);
    harness.headless.key (ImGuiKey_Tab, true);
    harness.headless.key (ImGuiKey_UpArrow);
    harness.headless.key (ImGuiKey_Tab, true);
    harness.headless.key (ImGuiKey_Tab, true);
    harness.headless.key (ImGuiKey_KeypadEnter);
    REQUIRE (harness.presses == std::vector<std::optional<io::Field>> {
        io::Field::mode, io::Field::midiChannel, io::Field::midiInput, io::Field::midiOutput });

    SECTION ("and keeps those keys, leaving Escape and command chords to the window")
    {
        const auto& view = *harness.headless.view;
        for (const auto kept : { ImGuiKey_Tab, ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_UpArrow, ImGuiKey_DownArrow })
            REQUIRE (view.keepsKey ({ kept }));
        REQUIRE_FALSE (view.keepsKey ({ ImGuiKey_Escape }));
        REQUIRE_FALSE (view.keepsKey ({ ImGuiKey_Space }));
        REQUIRE_FALSE (view.keepsKey ({ ImGuiKey_Tab, true }));
        REQUIRE (view.escapeDismisses());
    }
}

TEST_CASE ("Input settings view draws no focus ring until the keyboard moves it")
{
    IoHarness harness (io::kStereo);
    ImVec2 min, max, rowMin, rowMax;
    REQUIRE_FALSE (harness.headless.view->controlRectForScenario ("focus", min, max));
    REQUIRE (harness.headless.click ("input_r"));
    REQUIRE_FALSE (harness.headless.view->controlRectForScenario ("focus", min, max));
    harness.headless.key (ImGuiKey_Tab);
    REQUIRE (harness.headless.view->controlRectForScenario ("focus", min, max));
    REQUIRE (harness.headless.view->controlRectForScenario ("mode", rowMin, rowMax));
    REQUIRE_THAT (min.y, WithinAbs (rowMin.y, 1.0e-3));

    SECTION ("while Return at open still opens Mode's list")
    {
        IoHarness fresh (io::kMono);
        fresh.headless.key (ImGuiKey_Enter);
        REQUIRE (fresh.presses == std::vector<std::optional<io::Field>> { io::Field::mode });
        REQUIRE (fresh.headless.view->controlRectForScenario ("focus", min, max));
    }
}

TEST_CASE ("Input settings view draws the MIDI activity lamp in MIDI mode only")
{
    IoHarness harness (io::kStereo);
    ImVec2 min, max;
    REQUIRE_FALSE (harness.headless.view->controlRectForScenario ("activity", min, max));
    harness.state->mode = io::kMidi;
    harness.headless.frame();
    REQUIRE (harness.headless.view->controlRectForScenario ("activity", min, max));
    REQUIRE (max.x > min.x);

    SECTION ("and redraws when the lamp or a value changes")
    {
        const auto before = harness.headless.view->liveStamp();
        harness.state->activityLit = true;
        const auto lit = harness.headless.view->liveStamp();
        REQUIRE (before != lit);
        harness.state->values[static_cast<std::size_t> (io::Field::midiChannel)] = "Ch 9";
        REQUIRE (harness.headless.view->liveStamp() != lit);
    }
}

TEST_CASE ("Input settings name each row for assistive technology")
{
    IoConfigState state;
    state.mode = io::kStereo;
    state.values[static_cast<std::size_t> (io::Field::inputR)] = "None";
    const auto nodes = duskstudio::imgui::ioConfigNodes (state);
    REQUIRE (nodes.size() == 3);
    REQUIRE (nodes[2].id == "io.input_r");
    REQUIRE (nodes[2].label == "Input R");
    REQUIRE (nodes[2].valueText == "None");
    REQUIRE (duskstudio::a11y::offers (nodes[2].actions, duskstudio::a11y::Action::showMenu));
    REQUIRE (duskstudio::imgui::ioConfigFieldForNode ("io.input_r") == io::Field::inputR);
    REQUIRE_FALSE (duskstudio::imgui::ioConfigFieldForNode ("io.activity").has_value());
}

TEST_CASE ("Input settings view follows Appearance with light surfaces and dark ink")
{
    struct RestoreTint
    {
        unsigned int tint = duskstudio::imgui::lightTintRgb();
        ~RestoreTint() { duskstudio::imgui::setLightTintRgb (tint); }
    } restore;
    duskstudio::imgui::setLightTintRgb (duskstudio::imgui::kDefaultLightTint);

    IoHarness harness (io::kMidi);
    harness.state->title = "Track 1 Input";
    REQUIRE (harness.headless.view->followsAppearance());

    const auto hasColour = [] (ImU32 expected)
    {
        const auto* data = ImGui::GetDrawData();
        for (int list = 0; list < data->CmdListsCount; ++list)
            for (const auto& v : data->CmdLists[list]->VtxBuffer)
                if (v.col == expected)
                    return true;
        return false;
    };
    const auto glyphLumaRange = [] () -> std::pair<int, int>
    {
        const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
        const auto* data = ImGui::GetDrawData();
        int lowest = 255, highest = 0;
        for (int list = 0; list < data->CmdListsCount; ++list)
            for (const auto& v : data->CmdLists[list]->VtxBuffer)
            {
                if (! (v.uv.x < white.x || white.x < v.uv.x || v.uv.y < white.y || white.y < v.uv.y)) continue;
                const int r = static_cast<int> ((v.col >> IM_COL32_R_SHIFT) & 0xff);
                const int g = static_cast<int> ((v.col >> IM_COL32_G_SHIFT) & 0xff);
                const int b = static_cast<int> ((v.col >> IM_COL32_B_SHIFT) & 0xff);
                const int luma = (r * 299 + g * 587 + b * 114) / 1000;
                lowest = std::min (lowest, luma);
                highest = std::max (highest, luma);
            }
        return { lowest, highest };
    };

    harness.headless.light = false;
    harness.headless.frame();
    const auto& lightWidgets = duskstudio::imgui::consolePalette (true).widgets;
    CHECK_FALSE (hasColour (lightWidgets.panelFill));
    CHECK (glyphLumaRange().second > 128);

    harness.headless.light = true;
    harness.headless.frame();
    CHECK (hasColour (lightWidgets.panelFill));
    CHECK (hasColour (lightWidgets.fieldFill));
    const auto [minLuma, maxLuma] = glyphLumaRange();
    CHECK (minLuma <= maxLuma);
    CHECK (maxLuma < 128);
}
