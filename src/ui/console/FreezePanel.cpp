#include "FreezePanel.h"

#include "../AppConfig.h"
#include "../FreezeModel.h"
#include "../imgui/DuskPanelWindow.h"
#include "../imgui/FreezeView.h"
#include "../../engine/AudioEngine.h"
#include "../../engine/BounceEngine.h"
#include "../../foundation/MessageThread.h"
#include "../../session/Session.h"

#include <filesystem>
#include <utility>

namespace duskstudio::console
{
namespace
{
constexpr float kDimAlpha = 0.82f;

// The freeze render on the engine, through a BounceEngine of its own. Destroying it
// joins the render's worker.
class EngineFreeze final : public freeze::Render
{
public:
    EngineFreeze (AudioEngine& e, Session& s, int track) : engine (e), session (s), trackIndex (track) {}

    std::string prepare() override
    {
        if (engine.freezePrepare (trackIndex, outFile, lenSamples))
            return {};
        const auto& why = engine.getLastFreezeError();
        return ! why.empty() ? why : "The track cannot be frozen.";
    }

    std::string start() override
    {
        bounce = std::make_unique<BounceEngine> (engine, session, appconfig::getOfflineRenderQuality());
        if (bounce->startFreeze (trackIndex, outFile, lenSamples, engine.getCurrentSampleRate()))
            return {};
        const auto why = bounce->getLastError();
        return ! why.empty() ? why : "A render is already in progress.";
    }

    bool running() const override { return bounce != nullptr && bounce->isRendering(); }
    float progress() const override { return bounce != nullptr ? bounce->getProgress() : 0.0f; }
    std::string error() const override
    {
        return bounce != nullptr ? bounce->getLastError() : "The freeze render did not start.";
    }
    bool cancelled() const override { return error() == BounceEngine::kCancelledError; }
    void cancel() override
    {
        if (bounce != nullptr)
            bounce->cancel();
    }
    void commit() override { engine.commitFreeze (trackIndex, outFile, lenSamples); }

private:
    AudioEngine& engine;
    Session& session;
    int trackIndex;
    std::filesystem::path outFile;
    std::int64_t lenSamples = 0;
    std::unique_ptr<BounceEngine> bounce;
};
} // namespace

FreezePanel::FreezePanel (Session& s, AudioEngine& e, EditorShell sh, FreezeHooks h)
    : session (s), engine (e), shell (std::move (sh)), hooks (std::move (h)), dialog (shell)
{
}

FreezePanel::~FreezePanel()
{
    close();
}

bool FreezePanel::pressPrint (int track)
{
    if (track < 0 || track >= Session::kNumTracks) return false;
    const auto& source = session.track (track);
    const bool frozen = source.frozen.load (std::memory_order_relaxed);
    const bool midi = source.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi;
    if (! frozen && ! midi && source.regions.empty())
        return false;
    // Freezing and unfreezing rebuild playback, and the render detaches the audio
    // callback: mid-take that ends the recording, mid-playback it glitches.
    if (! engine.getTransport().isStopped())
    {
        if (shell.alert)
            shell.alert ("Transport is rolling", "Stop playback or recording before freezing or unfreezing a track.");
        return false;
    }
    if (refusedWhileStopping())
        return false;
    if (frozen)
    {
        engine.unfreezeTrack (track);
        return false;
    }
    return true;
}

bool FreezePanel::open (int track)
{
    if (track < 0 || track >= Session::kNumTracks || isOpen (track)) return false;
    close();
    if (refusedWhileStopping())
        return false;

    const std::string name = session.track (track).name;
    run = std::make_shared<freeze::Controller> (
        std::make_unique<EngineFreeze> (engine, session, track),
        name.empty() ? "Track " + std::to_string (track + 1) : name,
        session.track (track).mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi);
    run->begin();
    run->pollOnTimer();
    listed = std::make_unique<HostedRender> (*run);

    const auto guard = std::weak_ptr<char> (alive);
    const auto pressed = [this, guard, track]
    {
        dusk::callAsync ([this, guard, track]
        {
            if (! guard.expired()) pressButton (track);
        });
    };
    PanelDialog::Spec spec;
    spec.editor = { EditorKind::channelFreeze, track };
    spec.className = "dusk-studio-freeze";
    spec.logTag = "freeze";
    spec.title = "Freeze";
    // Only when the child has closed under the panel, which leaves no button to press.
    spec.dismissed = [this, track]
    {
        if (! dialog.isOpen() && hooks.finished) hooks.finished (track);
    };
    dialog.build (std::move (spec), imgui::makeFreezeView (run, pressed));
    if (auto* bridge = dialog.accessibility())
        imgui::attachFreezeAccessibility (*bridge, run, pressed);

    shownTrack = track;
    if (dialog.open (kDimAlpha))
        return true;
    const auto why = dialog.failure();
    close();
    if (shell.alert)
        shell.alert ("Freeze", why.empty() ? "The freeze panel cannot open: the main window is not ready." : why);
    return false;
}

void FreezePanel::pressButton (int track)
{
    if (shownTrack == track && run != nullptr && run->press() && hooks.finished)
        hooks.finished (track);
}

void FreezePanel::close()
{
    shownTrack.reset();
    dialog.close();
    retired.keep (std::move (run), std::move (listed));
    retired.pollOnTimer();
}

// The worker of a render a closed panel cancelled still owns the engine and the
// track's freeze file until it has handed them back.
bool FreezePanel::refusedWhileStopping()
{
    if (! retired.stopping())
        return false;
    if (shell.alert)
        shell.alert ("Freeze", "The cancelled freeze is still stopping. Try again in a moment.");
    return true;
}

bool FreezePanel::isOpen (int track) const
{
    return shownTrack == track && dialog.isOpen();
}

void FreezePanel::setShown (bool shown)
{
    dialog.setShown (shown);
}

bool FreezePanel::offerKey (const std::string& description, std::uint32_t character)
{
    return dialog.offerKey (description, character);
}

std::vector<int> FreezePanel::pointForScenario (const std::string& control) const
{
    auto* window = dialog.window();
    if (window == nullptr || ! window->isShown() || run == nullptr) return {};
    std::optional<freeze::Rect> target;
    if (control == "focus")
    {
        if (window->controlRectForScenario ("focus").has_value())
            target = freeze::layout().button;
    }
    else
    {
        target = freeze::controlNamed (*run, control);
    }
    if (! target.has_value()) return {};
    return dialog.windowPointForScenario (target->x + target->width / 2, target->y + target->height / 2);
}
} // namespace duskstudio::console
