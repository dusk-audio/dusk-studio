#pragma once

#include "../RenderInProgress.h"
#include "../imgui/RenderProgressView.h"
#include "../../foundation/MessageThread.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace duskstudio
{
class AudioEngine;
class BounceEngine;
class Session;
struct RenderDestination;

namespace mastering
{
class MasterExport final : public RenderInProgress, private dusk::Timer
{
public:
    MasterExport();
    ~MasterExport() override;

    using Window = imgui::DuskPanelWindow;
    bool open (Session&, AudioEngine&, const RenderDestination&, int preset,
               std::uintptr_t parent, Window::Callbacks, std::function<void()> close,
               std::function<void (const std::string&)> copy);
    bool isRenderRunning() const override;
    bool hasUnfinishedRender() const override;
    const char* renderName() const override { return "master export"; }
    void cancelRender() override;
    bool clickForScenario (const std::string& label);
    // That button's middle in the dialog's own pixels, once the dialog takes the pointer.
    std::optional<std::array<float, 2>> controlForScenario (const std::string& label) const;
    void setShown (bool shown);

private:
    void timerCallback() override;
    void publishAccessibility();
    void windowLost();

    std::unique_ptr<BounceEngine> worker;
    std::unique_ptr<HostedRender> listed;
    std::unique_ptr<Window> panel;
    std::function<Window::Geometry()> measureGeometry;
    imgui::RenderProgressView* view = nullptr;
    imgui::RenderProgressState state;
    std::string path;
    std::function<void()> dismiss;
    bool lost = false;
    std::shared_ptr<char> alive = std::make_shared<char>();
};
} // namespace mastering
} // namespace duskstudio
