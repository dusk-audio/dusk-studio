#include "MasterExport.h"
#include "../AppConfig.h"
#include "../a11y/AccessibilityBridge.h"
#include "../../engine/BounceEngine.h"

#include <utility>

namespace duskstudio::mastering
{
namespace
{
std::string shortPath (const std::string& path)
{
    if (path.size() <= 64) return path;
    const auto continuation = [] (char ch) { return (static_cast<unsigned char> (ch) & 0xc0u) == 0x80u; };
    std::size_t left = 19, right = path.size() - 42;
    while (left > 0 && continuation (path[left])) --left;
    while (right < path.size() && continuation (path[right])) ++right;
    return path.substr (0, left) + "..." + path.substr (right);
}
} // namespace

MasterExport::MasterExport() = default;

MasterExport::~MasterExport()
{
    alive.reset();
    stopTimer();
    if (panel) Window::retire (std::move (panel));
    if (isRenderRunning()) worker->cancel();
}

bool MasterExport::open (Session& session, AudioEngine& engine, const RenderDestination& destination,
                         int preset, std::uintptr_t parent, Window::Callbacks callbacks,
                         std::function<void()> close, std::function<void (const std::string&)> copy)
{
    if (parent == 0 || ! callbacks.geometry || panel) return false;
    dismiss = std::move (close);
    path = destination.file.u8string();
    state.title = "Exporting master...";
    state.status = shortPath (path);
    state.statusTip = path;

    panel = std::make_unique<Window> ("dusk-studio-render", "render", "Export master");
    panel->setShellKeys (imgui::PanelShellKeys::dialog);
    // The file browser that names the master closes the modules, and they open again after this.
    panel->setKeepOnTop (true);
    panel->setCoversPanels (0.82f);
    const auto guard = std::weak_ptr<char> (alive);
    auto& bridge = panel->accessibility();
    measureGeometry = callbacks.geometry;
    callbacks.geometry = [&bridge, measure = std::move (callbacks.geometry)]
    {
        const auto geometry = measure();
        bridge.setScaleFactor (geometry.scaleFactor);
        return geometry;
    };
    const auto bounds = callbacks.geometry();
    callbacks.closed = [this, guard] { if (! guard.expired()) windowLost(); };
    panel->setCallbacks (std::move (callbacks));

    imgui::RenderProgressServices services;
    services.state = [this, guard] { return guard.expired() ? imgui::RenderProgressState {} : state; };
    services.cancel = [this, guard] { if (! guard.expired()) cancelRender(); };
    services.close = [this, guard]
    {
        dusk::callAsync ([this, guard]
        {
            if (guard.expired() || ! state.finished) return;
            auto done = dismiss;
            done();
        });
    };
    services.copyPath = [this, guard, copy = std::move (copy)]
    {
        if (! guard.expired() && state.canCopyPath) copy (path);
    };
    auto content = std::make_unique<imgui::RenderProgressView> (std::move (services));
    view = content.get();
    panel->setView (std::move (content));
    bridge.setTitle ("Export master");
    bridge.setActionHandler ([this, guard] (const std::string& id, std::uint64_t, a11y::Action action,
                                            double, const std::string&)
    {
        if (guard.expired() || lost || ! panel->isShown()) return a11y::ActionResult::blocked;
        return view->accessibleAction (id, action);
    });
    if (! panel->open (parent, bounds)) return false;

    // Open the controls before the worker can touch the destination.
    listed = std::make_unique<HostedRender> (*this);
    worker = std::make_unique<BounceEngine> (engine, session, appconfig::getOfflineRenderQuality());
    const auto spec = BounceEngine::masterExportPreset (preset);
    if (! worker->startMasterExport (destination, spec.sampleRate, 1024, 5.0, spec.format, spec.mp3Kbps, spec.wavBitDepth))
    {
        state.finished = true;
        state.failed = true;
        state.title = "Bounce failed";
        state.status = worker->getLastError();
        if (state.status.empty()) state.status = "Could not start bounce (already in progress?)";
        state.statusTip.clear();
    }
    startTimerHz (20);
    return true;
}

bool MasterExport::isRenderRunning() const
{
    return worker && worker->isRendering();
}

bool MasterExport::hasUnfinishedRender() const
{
    return worker && ! state.finished;
}

void MasterExport::cancelRender()
{
    if (! isRenderRunning() || state.cancelling) return;
    state.cancelling = true;
    state.status = "Cancelling...";
    state.statusTip.clear();
    worker->cancel();
}

void MasterExport::windowLost()
{
    lost = true;
    view = nullptr;
    cancelRender();
    // A lost window cannot offer Close. Keep the render listed until its
    // worker has handed the audio callback back on the message thread.
    startTimerHz (20);
}

void MasterExport::timerCallback()
{
    if (! state.finished)
    {
        state.progress = worker->getProgress();
        if (! isRenderRunning())
        {
            state.finished = true;
            const auto error = worker->getLastError();
            const bool cancelled = error == BounceEngine::kCancelledError;
            if (error.empty())
            {
                state.title = "Bounce complete";
                state.status = "Wrote " + shortPath (path);
                state.statusTip = path;
                state.progress = 1.0f;
                state.canCopyPath = true;
            }
            else
            {
                state.failed = ! cancelled;
                state.title = cancelled ? "Bounce cancelled" : "Bounce failed";
                state.status = cancelled ? "No file was written." : error;
                state.statusTip.clear();
            }
        }
    }
    if (state.finished)
    {
        stopTimer();
        if (lost)
        {
            auto done = dismiss;
            done();
            return;
        }
    }
    publishAccessibility();
}

void MasterExport::publishAccessibility()
{
    if (view == nullptr || ! panel->isShown()) return;
    view->liveStamp();
    auto& bridge = panel->accessibility();
    bridge.setScaleFactor (measureGeometry().scaleFactor);
    bridge.setTree (view->accessibleNodes(), 1);
}

bool MasterExport::clickForScenario (const std::string& label)
{
    return ! lost && panel->isShown() && panel->takesPointerForScenario()
           && panel->clickControlForScenario (label);
}

std::optional<std::array<float, 2>> MasterExport::controlForScenario (const std::string& label) const
{
    if (lost || ! panel->isShown() || ! panel->takesPointerForScenario()) return std::nullopt;
    const auto point = panel->controlAtForScenario (label);
    if (! point) return std::nullopt;
    return std::array<float, 2> { point->x, point->y };
}

void MasterExport::setShown (bool shown)
{
    if (lost || panel->isShown() == shown) return;
    panel->setShown (shown);
    if (shown) publishAccessibility();
}
} // namespace duskstudio::mastering
