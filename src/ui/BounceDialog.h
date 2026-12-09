#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../foundation/MessageThread.h"
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include "../engine/BounceEngine.h"
#include "EmbeddedModal.h"
#include "MiniTimelineStrip.h"
#include "RenderInProgress.h"

namespace duskstudio
{
class AudioEngine;
class Session;
namespace imgui
{
class DuskPanelWindow;
class RenderProgressView;
struct RenderProgressState;
} // namespace imgui

// Modal panel that runs a master-mix bounce to a user-chosen WAV file.
// Owns its own BounceEngine; the engine's worker-thread callbacks are
// marshalled to the message thread via SafePointer + dusk::callAsync
// so the panel can update its progress bar / status label safely.
//
// Lifetime: launched from MainComponent's "Bounce..." button. Closing the
// dialog while a render is in flight requests a cancel and returns immediately;
// the 20 Hz timer flips the dialog to its finished state once the worker
// actually stops (the close never blocks the message thread - the worker's
// teardown re-attaches the audio device and needs the loop to keep turning).
// The host wires onRequestClose to dismiss the embedded modal.
class BounceDialog final : public NativeChildHost,
                            public RenderInProgress,
                            private dusk::Timer
{
public:
    // renderSampleRate 0 = the engine's current rate; wavBitDepth 16 dithers
    // (see BounceEngine::start). The mastering export presets drive both.
    // realtime plays the session live and captures it (hardware inserts
    // print); MasterMix / Stems only. beforeRender runs inside the constructor
    // once the render is accepted and before it opens any file, and not at all
    // when it cannot start.
    BounceDialog (AudioEngine& engine,
                   Session& session,
                   const std::filesystem::path& outputFile,
                   BounceEngine::Mode mode = BounceEngine::Mode::MasterMix,
                   BounceEngine::Format format = BounceEngine::Format::Wav,
                   int mp3BitrateKbps = 320,
                   double renderSampleRate = 0.0,
                   int wavBitDepth = 24,
                   bool realtime = false,
                   std::function<void()> beforeRender = {});
    ~BounceDialog() override;
    bool isRenderRunning() const override { return bounceEngine != nullptr && bounceEngine->isRendering(); }
    bool hasUnfinishedRender() const override { return bounceEngine != nullptr && ! finished; }
    void cancelRender() override;
    const char* renderName() const override;

    void resized() override;
    void paint (juce::Graphics&) override;
    void parentHierarchyChanged() override;

    // Once the modal has put the dialog in place, an Export master dialog is drawn by a
    // native child over it where the window can carry one. The dialog stays the modal's
    // body, and draws and takes the input itself while that child is hidden or could
    // not open.
    void present();

    // The native child's answer to a click on its button, or nothing while the dialog
    // takes its own input.
    std::optional<bool> clickNativeButtonForScenario (const std::string& label);

    // Fired once when the dialog is dismissed AFTER a successful render.
    // Not fired on cancel or failure. Caller can use it to chain post-bounce
    // workflow (e.g. Mixdown -> switch to Mastering with the new file loaded).
    // Defer any heavy work (stage switches, etc.) via callAsync - this fires
    // from inside the close-button callback.
    std::function<void(juce::File)> onSuccessfulFinish;

    // Fired to dismiss the dialog. The host (which owns the EmbeddedModal)
    // wires this to its modal.close(). Without it the embedded dialog has no
    // way to close itself (exitModalState only works for a real DialogWindow).
    std::function<void()> onRequestClose;

private:
    void timerCallback() override;
    void finalizeIfStopped();
    void closeDialog();
    void copyPath();
    // The native view's copy of what the dialog shows, refreshed whenever it changes.
    void refreshNativeState();
    void publishAccessibility();
    void retireNativeView();

    AudioEngine& engine;
    Session& session;
    juce::File outputFile;
    BounceEngine::Mode renderMode;
    BounceEngine::Format renderFormat;
    int mp3Bitrate;
    double renderSampleRate;
    int wavBitDepth;
    bool renderRealtime;

    std::unique_ptr<BounceEngine> bounceEngine;

    juce::Label       titleLabel;
    juce::Label       statusLabel;
    juce::Label       hwWarnLabel;
    juce::ProgressBar progressBar;
    juce::TextButton  cancelButton { "Cancel" };
    // Declared together so the copy action costs the header no new framework
    // name; the coupling ratchet counts occurrences, not members.
    juce::TextButton  closeButton    { "Close" },
                      copyPathButton { "Copy path" };

    double progressValue = 0.0;  // bound to ProgressBar
    bool   finished      = false;
    bool   succeeded     = false;
    bool   stemsStatusShown = false;

   #if DUSKSTUDIO_HAS_NATIVE_UI
    NativePanelProxy proxy;
    std::unique_ptr<imgui::DuskPanelWindow> window;
    imgui::RenderProgressView* nativeView = nullptr;
    std::shared_ptr<imgui::RenderProgressState> nativeState;
    std::string publishedTree;
   #endif
    std::shared_ptr<bool> alive = std::make_shared<bool> (true);
};
} // namespace duskstudio
