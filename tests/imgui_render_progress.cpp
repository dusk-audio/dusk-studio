#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "ui/imgui/DuskTheme.h"
#include "ui/imgui/RenderProgressView.h"

#include <cfloat>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The native render dialog with no window and no GL: frames are submitted at the
// dialog's size, pointer events go through Dear ImGui's own input queue, and what is
// asserted is what the view asks of the render behind it.

namespace dw = DuskWidgets;
using Catch::Matchers::WithinAbs;
using duskstudio::imgui::RenderProgressServices;
using duskstudio::imgui::RenderProgressState;
using duskstudio::imgui::RenderProgressView;

namespace
{
class HeadlessDialog
{
public:
    HeadlessDialog()
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.DisplaySize = { static_cast<float> (RenderProgressView::kWidth), static_cast<float> (RenderProgressView::kHeight) };
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        ImFont* const font = io.Fonts->Fonts.front();
        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;

        state.title = "Exporting master...";
        state.status = "/music/session/master.wav";
        state.statusTip = state.status;

        RenderProgressServices services;
        services.state = [this] { return state; };
        services.cancel = [this] { calls.push_back ("cancel"); };
        services.close = [this] { calls.push_back ("close"); };
        services.copyPath = [this] { calls.push_back ("copy-path"); };
        view = std::make_unique<RenderProgressView> (std::move (services));
        frame();
    }

    ~HeadlessDialog()
    {
        view.reset();
        ImGui::DestroyContext (context);
    }

    void frame()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos (ImVec2 (0.0f, 0.0f));
        ImGui::SetNextWindowSize (ImGui::GetIO().DisplaySize);
        ImGui::Begin ("##dialog", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                                               | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = &duskstudio::imgui::consolePalette().widgets;
        ctx.fonts = &fonts;
        ctx.drag = &drag;
        ctx.scale = 1.0f;
        view->draw (ctx, ImVec2 (0.0f, 0.0f), ImGui::GetIO().DisplaySize);
        ImGui::End();
        ImGui::Render();
    }

    bool click (const std::string& control)
    {
        ImVec2 point;
        if (! view->controlPointForScenario (control, point, 0.5f))
            return false;
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent (point.x, point.y);
        frame();
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
        frame();
        return true;
    }

    RenderProgressState state;
    std::unique_ptr<RenderProgressView> view;
    std::vector<std::string> calls;

private:
    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
};
} // namespace

TEST_CASE ("The render dialog keeps the bounce dialog's rows, the warning's only when there is one", "[bounce][imgui]")
{
    using Button = RenderProgressView::Button;
    const auto plain = RenderProgressView::layout (520.0f, 200.0f, false);
    CHECK_THAT (plain.title.x, WithinAbs (16.0, 1e-6));
    CHECK_THAT (plain.title.w, WithinAbs (488.0, 1e-6));
    CHECK_THAT (plain.status.y, WithinAbs (44.0, 1e-6));
    CHECK_THAT (plain.bar.y, WithinAbs (76.0, 1e-6));
    CHECK_THAT (plain.warning.h, WithinAbs (0.0, 1e-6));
    const auto& cancel = plain.buttons[static_cast<int> (Button::cancel)];
    const auto& copy = plain.buttons[static_cast<int> (Button::copyPath)];
    CHECK_THAT (cancel.x, WithinAbs (414.0, 1e-6));
    CHECK_THAT (cancel.y, WithinAbs (154.0, 1e-6));
    CHECK_THAT (cancel.w, WithinAbs (90.0, 1e-6));
    CHECK_THAT (copy.x, WithinAbs (306.0, 1e-6));
    CHECK_THAT (plain.buttons[static_cast<int> (Button::close)].x, WithinAbs (cancel.x, 1e-6));

    const auto warned = RenderProgressView::layout (520.0f, 200.0f, true);
    CHECK_THAT (warned.warning.y, WithinAbs (66.0, 1e-6));
    CHECK_THAT (warned.warning.h, WithinAbs (18.0, 1e-6));
    CHECK_THAT (warned.bar.y, WithinAbs (96.0, 1e-6));
}

TEST_CASE ("The render dialog offers Cancel while the render runs, then Close and Copy path", "[bounce][imgui]")
{
    HeadlessDialog dialog;
    CHECK_FALSE (dialog.click ("Close"));
    CHECK_FALSE (dialog.click ("Copy path"));
    REQUIRE (dialog.click ("Cancel"));
    CHECK (dialog.calls == std::vector<std::string> { "cancel" });

    SECTION ("Cancel goes inert once a cancel is on its way")
    {
        dialog.state.cancelling = true;
        dialog.frame();
        REQUIRE (dialog.click ("Cancel"));
        CHECK (dialog.calls == std::vector<std::string> { "cancel" });
    }

    SECTION ("A finished render closes, and copies its path when it wrote a file")
    {
        dialog.state.finished = true;
        dialog.frame();
        CHECK_FALSE (dialog.click ("Cancel"));
        CHECK_FALSE (dialog.click ("Copy path"));
        dialog.state.canCopyPath = true;
        dialog.frame();
        REQUIRE (dialog.click ("Copy path"));
        REQUIRE (dialog.click ("Close"));
        CHECK (dialog.calls == std::vector<std::string> { "cancel", "copy-path", "close" });
    }
}

TEST_CASE ("A render that failed shows the whole reason, where the bar was", "[bounce][imgui]")
{
    using Button = RenderProgressView::Button;
    HeadlessDialog dialog;
    const std::string reason = "The plug-in on track 24 could not find every file it uses. Put the files back and open "
                               "the session again, or render again to go without them.";
    dialog.state.title = "Bounce failed";
    dialog.state.status = reason;
    dialog.state.finished = dialog.state.failed = true;
    dialog.frame();
    CHECK (dialog.view->nameGlyphsForScenario().text == "Bounce failed\n" + reason);
    for (const auto& node : dialog.view->accessibleNodes())
        CHECK (node.id != "render.progress");

    const auto laid = RenderProgressView::layout (520.0f, 200.0f, true, true);
    auto* const font = ImGui::GetIO().Fonts->Fonts.front();
    CHECK (font->CalcTextSizeA (13.0f, FLT_MAX, laid.status.w, reason.c_str()).y < laid.status.h);
    CHECK_THAT (laid.bar.h, WithinAbs (0.0, 1e-6));
    CHECK (laid.warning.y >= laid.status.y + laid.status.h);
    CHECK (laid.buttons[static_cast<int> (Button::close)].y >= laid.warning.y + laid.warning.h);

    // Only the lines the box has room for count as shown.
    dialog.state.status = "one\ntwo\nthree\nfour\nfive\nsix";
    dialog.frame();
    CHECK (dialog.view->nameGlyphsForScenario().text == "Bounce failed\none\ntwo\nthree\nfour");
}

TEST_CASE ("The render dialog's stamp moves with the bar a pixel or a percent at a time", "[bounce][imgui]")
{
    HeadlessDialog dialog;
    dialog.state.progress = 0.5f;
    const auto half = dialog.view->liveStamp();
    REQUIRE (half.has_value());
    dialog.state.progress = 0.50001f;
    CHECK (dialog.view->liveStamp() == half);
    dialog.state.progress = 0.52f;
    CHECK (dialog.view->liveStamp() != half);
    dialog.state.progress = 0.5f;
    dialog.state.title = "Bounce complete";
    CHECK (dialog.view->liveStamp() != half);
}

TEST_CASE ("The render dialog offers its rows and buttons to assistive technology", "[bounce][imgui]")
{
    using duskstudio::a11y::Action;
    using duskstudio::a11y::ActionResult;
    using duskstudio::a11y::Role;

    HeadlessDialog dialog;
    dialog.state.progress = 0.29f;
    dialog.frame();
    auto nodes = dialog.view->accessibleNodes();
    std::vector<std::string> ids;
    for (const auto& node : nodes)
        ids.push_back (node.id);
    CHECK (ids == std::vector<std::string> { "render.title", "render.status", "render.progress", "render.cancel" });
    CHECK (nodes[1].help == "/music/session/master.wav");
    CHECK (nodes[2].role == Role::meter);
    CHECK_THAT (nodes[2].value, WithinAbs (0.29, 1e-6));
    CHECK (nodes[2].valueText == "29%");
    CHECK (nodes[3].label == "Cancel");

    CHECK (dialog.view->accessibleAction ("render.close", Action::press) == ActionResult::unknownNode);
    CHECK (dialog.view->accessibleAction ("render.cancel", Action::toggle) == ActionResult::unsupported);
    CHECK (dialog.view->accessibleAction ("render.cancel", Action::press) == ActionResult::done);
    dialog.state.cancelling = true;
    dialog.frame();
    CHECK (dialog.view->accessibleAction ("render.cancel", Action::press) == ActionResult::disabled);
    CHECK (dialog.calls == std::vector<std::string> { "cancel" });

    dialog.state.finished = true;
    dialog.state.canCopyPath = true;
    dialog.state.warning = "Solo is active - unsoloed tracks will print silent stems.";
    dialog.frame();
    nodes = dialog.view->accessibleNodes();
    ids.clear();
    for (const auto& node : nodes)
        ids.push_back (node.id);
    CHECK (ids == std::vector<std::string> { "render.title", "render.status", "render.warning", "render.progress",
                                             "render.close", "render.copy-path" });
    CHECK (dialog.view->accessibleAction ("render.close", Action::press) == ActionResult::done);
    CHECK (dialog.calls == std::vector<std::string> { "cancel", "close" });
}
