#include <catch2/catch_test_macros.hpp>

#include "ui/imgui/DuskTheme.h"
#include "ModalAppearance.h"
#include "ui/imgui/FreezeView.h"
#include <DearImGui/imgui_internal.h>

#include <cfloat>
#include <memory>
#include <string>
#include <utility>

// The freeze panel's view, with no window and no GL: frames are submitted, pointer and
// key events go through Dear ImGui's own input queue, and what is asserted is what the
// view reports and what its presses do to the controller.

namespace dw = DuskWidgets;
namespace fz = duskstudio::freeze;
using duskstudio::imgui::DuskPanelView;
using duskstudio::imgui::ShellShortcut;

namespace
{
struct Worker
{
    bool running = false;
    bool cancelled = false;
    std::string error;
    float progress = 0.0f;
    int cancels = 0, commits = 0;
};

class FakeRender final : public fz::Render
{
public:
    explicit FakeRender (std::shared_ptr<Worker> w) : worker (std::move (w)) {}

    std::string prepare() override { return {}; }
    std::string start() override
    {
        worker->running = true;
        return {};
    }
    bool running() const override { return worker->running; }
    float progress() const override { return worker->progress; }
    std::string error() const override { return worker->error; }
    bool cancelled() const override { return worker->cancelled; }
    void cancel() override { ++worker->cancels; }
    void commit() override { ++worker->commits; }

private:
    std::shared_ptr<Worker> worker;
};

class Headless
{
public:
    Headless()
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.DisplaySize = ImVec2 (600.0f, 400.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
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

    void frame (bool light = false)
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

    void key (ImGuiKey pressed)
    {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent (pressed, true);
        frame();
        io.AddKeyEvent (pressed, false);
        frame();
    }

    void click (const std::string& control)
    {
        ImVec2 at;
        REQUIRE (view->controlPointForScenario (control, at, 0.5f));
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent (at.x, at.y);
        frame();
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
        frame();
    }

    bool reports (const std::string& control) const
    {
        ImVec2 min, max;
        return view->controlRectForScenario (control, min, max);
    }

    std::unique_ptr<DuskPanelView> view;

private:
    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
};

// The strip's part: a press goes to the controller, and closes the panel when it says so.
struct Rig
{
    Rig()
    {
        controller->begin();
        headless.view = duskstudio::imgui::makeFreezeView (controller, [this]
        {
            ++presses;
            if (controller != nullptr && controller->press())
                ++closes;
        });
        headless.frame();
    }

    void stop (std::string error = {}, bool cancelled = false)
    {
        worker->running = false;
        worker->error = std::move (error);
        worker->cancelled = cancelled;
        controller->poll();
        headless.frame();
    }

    std::shared_ptr<Worker> worker = std::make_shared<Worker>();
    std::shared_ptr<fz::Controller> controller =
        std::make_shared<fz::Controller> (std::make_unique<FakeRender> (worker), "Keys", true);
    int presses = 0, closes = 0;
    Headless headless;
};
} // namespace

TEST_CASE ("Freeze view is the size of its layout and keeps Escape for its button", "[freeze]")
{
    Rig rig;
    duskstudio::test::checkModalAppearance (rig.headless);
    const auto size = rig.headless.view->preferredSize();
    CHECK (static_cast<int> (size.x) == fz::layout().width);
    CHECK (static_cast<int> (size.y) == fz::layout().height);
    CHECK_FALSE (rig.headless.view->escapeDismisses());
    CHECK (rig.headless.view->liveStamp().has_value());
    for (const char* part : { "title", "status", "bar", "cancel" })
        CHECK (rig.headless.reports (part));
    CHECK_FALSE (rig.headless.reports ("close"));
    CHECK_FALSE (rig.headless.reports ("focus"));
}

TEST_CASE ("Freeze view's stamp follows the render", "[freeze]")
{
    Rig rig;
    const auto before = rig.headless.view->liveStamp();
    rig.worker->progress = 0.5f;
    rig.controller->poll();
    CHECK (rig.headless.view->liveStamp() != before);
    const auto running = rig.headless.view->liveStamp();
    rig.stop();
    CHECK (rig.headless.view->liveStamp() != running);
}

TEST_CASE ("Clicking Cancel cancels the render and leaves the panel until Close", "[freeze]")
{
    Rig rig;
    rig.headless.click ("cancel");
    CHECK (rig.presses == 1);
    CHECK (rig.worker->cancels == 1);
    CHECK (rig.closes == 0);
    CHECK (rig.controller->phase() == fz::Phase::cancelling);

    // The button is off while the cancel is on its way.
    rig.headless.click ("cancel");
    CHECK (rig.presses == 1);

    rig.stop ("Cancelled", true);
    CHECK_FALSE (rig.headless.reports ("cancel"));
    rig.headless.click ("close");
    CHECK (rig.presses == 2);
    CHECK (rig.closes == 1);
    CHECK (rig.worker->commits == 0);
}

TEST_CASE ("The freeze commits before Close is offered", "[freeze]")
{
    Rig rig;
    rig.stop();
    CHECK (rig.worker->commits == 1);
    rig.headless.click ("close");
    CHECK (rig.closes == 1);
    CHECK (rig.worker->commits == 1);
}

TEST_CASE ("A freeze that failed shows the whole reason, where the bar was", "[freeze]")
{
    const std::string reason = "The plug-in on track 24 could not find every file it uses. Put the files back and open "
                               "the session again, or render again to go without them.";
    Rig rig;
    rig.stop (reason);
    REQUIRE (rig.controller->phase() == fz::Phase::failed);
    CHECK (rig.headless.view->nameGlyphsForScenario().text == "Freeze failed\n" + reason);
    ImVec2 min, max;
    REQUIRE (rig.headless.view->controlRectForScenario ("status", min, max));
    auto* const font = ImGui::GetIO().Fonts->Fonts.front();
    CHECK (font->CalcTextSizeA (12.0f, FLT_MAX, max.x - min.x, reason.c_str()).y < max.y - min.y);
    CHECK_FALSE (rig.headless.reports ("bar"));
    CHECK (rig.headless.reports ("close"));
    for (const auto& node : duskstudio::imgui::freezeNodes (*rig.controller))
        CHECK (node.id != "freeze.progress");
}

TEST_CASE ("Tab reaches the freeze button, and Return, Enter or Space presses it there", "[freeze]")
{
    SECTION ("Return cancels")
    {
        Rig rig;
        CHECK_FALSE (rig.headless.view->claimsShortcut (ShellShortcut::playStop));
        rig.headless.key (ImGuiKey_Tab);
        CHECK (rig.headless.reports ("focus"));
        CHECK (rig.headless.view->claimsShortcut (ShellShortcut::playStop));
        rig.headless.key (ImGuiKey_Enter);
        CHECK (rig.presses == 1);
        CHECK (rig.worker->cancels == 1);
    }
    SECTION ("keypad Enter closes")
    {
        Rig rig;
        rig.stop();
        rig.headless.key (ImGuiKey_Tab);
        rig.headless.key (ImGuiKey_KeypadEnter);
        CHECK (rig.closes == 1);
    }
    SECTION ("Space closes and is not the transport's while the ring shows")
    {
        Rig rig;
        rig.stop();
        rig.headless.key (ImGuiKey_Tab);
        CHECK (rig.headless.view->claimsShortcut (ShellShortcut::playStop));
        rig.headless.key (ImGuiKey_Space);
        CHECK (rig.closes == 1);
    }
    SECTION ("Space with no ring presses nothing")
    {
        Rig rig;
        rig.headless.key (ImGuiKey_Space);
        CHECK (rig.presses == 0);
        CHECK (rig.worker->cancels == 0);
    }
}

TEST_CASE ("Escape presses the freeze button", "[freeze]")
{
    Rig rig;
    rig.headless.key (ImGuiKey_Escape);
    CHECK (rig.presses == 1);
    CHECK (rig.worker->cancels == 1);
    rig.stop ("Cancelled", true);
    rig.headless.key (ImGuiKey_Escape);
    CHECK (rig.closes == 1);
}

TEST_CASE ("Freeze view draws nothing to press once the controller has gone", "[freeze]")
{
    Rig rig;
    rig.controller.reset();
    rig.headless.frame();
    CHECK_FALSE (rig.headless.reports ("cancel"));
    CHECK_FALSE (rig.headless.reports ("title"));
    rig.headless.key (ImGuiKey_Escape);
    CHECK (rig.presses == 0);
}

TEST_CASE ("Freeze panel's accessibility tree reads the panel", "[freeze]")
{
    Rig rig;
    rig.worker->progress = 0.5f;
    rig.controller->poll();
    auto nodes = duskstudio::imgui::freezeNodes (*rig.controller);
    REQUIRE (nodes.size() == 4);
    CHECK (nodes[0].valueText == "Freezing Keys...");
    CHECK (nodes[1].valueText == "Rendering instrument + insert + EQ + comp to audio...");
    CHECK (nodes[2].role == duskstudio::a11y::Role::meter);
    CHECK (nodes[2].valueText == "50%");
    CHECK (nodes[3].label == "Cancel");
    CHECK (nodes[3].enabled);

    rig.controller->cancelRender();
    nodes = duskstudio::imgui::freezeNodes (*rig.controller);
    CHECK_FALSE (nodes[3].enabled);
    rig.stop ("Cancelled", true);
    nodes = duskstudio::imgui::freezeNodes (*rig.controller);
    CHECK (nodes[0].valueText == "Freeze cancelled");
    CHECK (nodes[3].label == "Close");
}
