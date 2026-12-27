#pragma once

#include "DuskPanelWindow.h"
#include "../a11y/AccessibleTree.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::imgui
{
// What a render's dialog shows, read when the view draws and between frames.
struct RenderProgressState
{
    std::string title;
    std::string status;
    // The status in full, shown beside the pointer over it; empty for none.
    std::string statusTip;
    // A warning under the status; empty for none.
    std::string warning;
    float progress = 0.0f;
    bool finished = false;
    // Finished without a file for the reason in the status.
    bool failed = false;
    bool cancelling = false;
    // Finished with a file written whose path is worth copying.
    bool canCopyPath = false;
};

// What the dialog's buttons ask of the render that owns it. Called from inside the
// view's frame, or from an accessibility request: the owner posts whatever closes
// the window.
struct RenderProgressServices
{
    std::function<RenderProgressState()> state;
    std::function<void()> cancel;
    std::function<void()> close;
    std::function<void()> copyPath;
};

// A render's progress: its title, where it writes, a warning when there is one, the
// bar, and Cancel while it runs, then Close and Copy path once it stops. The same
// rows as the bounce dialog it stands in for. Why a render failed takes a sentence or
// two, and the bar's room.
class RenderProgressView final : public DuskPanelView
{
public:
    enum class Button
    {
        cancel,
        close,
        copyPath
    };
    static constexpr int kNumButtons = 3;
    static constexpr int kWidth = 520;
    static constexpr int kHeight = 200;

    struct Rect
    {
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    };
    struct Layout
    {
        Rect title, status, warning, bar;
        Rect buttons[kNumButtons];
    };
    // At the dialog's size in design pixels; the warning row only when there is one.
    static Layout layout (float width, float height, bool warning, bool failed = false);
    static const char* buttonLabel (Button button) noexcept;

    explicit RenderProgressView (RenderProgressServices services);

    ImVec2 preferredSize() const override { return { static_cast<float> (kWidth), static_cast<float> (kHeight) }; }
    bool followsAppearance() const override { return true; }
    bool wantsPlate() const override { return false; }
    bool escapeDismisses() const override { return false; }
    bool marksMissingGlyphs() const override { return true; }
    GlyphTally nameGlyphsForScenario() const override { return glyphs; }
    std::optional<std::uint64_t> liveStamp() override;
    void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2 size) override;
    void focusLost() override { armed = -1; }

    // A button by its label while it shows, or "status" for the path line.
    bool controlPointForScenario (const std::string& control, ImVec2& point, float position) const override;
    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override;

    std::vector<a11y::Node> accessibleNodes() const;
    a11y::ActionResult accessibleAction (const std::string& id, a11y::Action action);

private:
    RenderProgressState readState() const;
    bool shown (Button button) const;
    bool enabled (Button button) const;
    void press (Button button);
    std::optional<std::string> tooltipAt (float x, float y) const;
    std::optional<Rect> rectFor (const std::string& control) const;
    ImVec2 toWindow (float x, float y) const;

    RenderProgressServices services;
    RenderProgressState state;
    Layout laid;
    ImVec2 origin {}, size {};
    float scale = 1.0f;
    int hovered = -1;
    int armed = -1;
    std::string shownTooltip;
    double hoverSince = 0.0;
    std::string hoverTip;
    GlyphTally glyphs;
};
} // namespace duskstudio::imgui
