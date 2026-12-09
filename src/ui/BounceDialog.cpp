#include "BounceDialog.h"
#include "AppConfig.h"
#include "../engine/AudioEngine.h"
#include "../session/Session.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "NativeEditorEmbedScale.h"
 #include "a11y/AccessibilityBridge.h"
 #include "imgui/DuskPanelWindow.h"
 #include "imgui/RenderProgressView.h"
#endif

#include <cstdio>

namespace duskstudio
{
namespace
{
const juce::Colour kButtonBackground { 0xff202024 };

// The label is one line and the path is routinely longer than it. Tail
// truncation hides the file name, which is the part the user came for, so keep
// both ends and drop the middle. The whole path stays reachable through the
// tooltip and the Copy path button.
std::string elideMiddle (const std::string& path, std::size_t budget = 64)
{
    if (path.size() <= budget) return path;
    const std::size_t tail = budget * 2 / 3;
    const std::size_t head = budget - tail - 3;
    return path.substr (0, head) + "..." + path.substr (path.size() - tail);
}
} // namespace

BounceDialog::BounceDialog (AudioEngine& e,
                              Session& s,
                              const std::filesystem::path& f,
                              BounceEngine::Mode mode,
                              BounceEngine::Format format,
                              int mp3BitrateKbps,
                              double sampleRate,
                              int bitDepth,
                              bool realtime,
                              std::function<void()> beforeRender)
    : engine (e), session (s), outputFile (f.u8string()),
      renderMode (mode), renderFormat (format), mp3Bitrate (mp3BitrateKbps),
      renderSampleRate (sampleRate), wavBitDepth (bitDepth),
      renderRealtime (realtime),
      progressBar (progressValue)
{
    titleLabel.setJustificationType (juce::Justification::centredLeft);
    titleLabel.setFont (juce::Font (juce::FontOptions (14.0f, juce::Font::bold)));
    titleLabel.setColour (juce::Label::textColourId, juce::Colour (0xffe8e8e8));
    titleLabel.setText (renderMode == BounceEngine::Mode::MasteringChain
                          ? juce::String ("Exporting master...")
                          : juce::String (renderMode == BounceEngine::Mode::Stems
                                            ? "Bouncing stems"
                                            : "Bouncing master mix")
                              + (renderRealtime ? " (realtime)..." : "..."),
                         juce::dontSendNotification);
    addAndMakeVisible (titleLabel);

    statusLabel.setJustificationType (juce::Justification::centredLeft);
    statusLabel.setColour (juce::Label::textColourId, juce::Colours::lightgrey);
    {
        const auto full = outputFile.getFullPathName().toStdString();
        statusLabel.setText (elideMiddle (full), juce::dontSendNotification);
        statusLabel.setTooltip (full);
    }
    addAndMakeVisible (statusLabel);

    // Offline renders drive the engine detached from the audio device, so an
    // external hardware-insert loop can't run: those inserts print dry (or
    // silent at full wet). Mastering renders skip the strips, and a realtime
    // bounce runs the loop for real, so only the offline strip-driven modes
    // warn. A live solo gets its own note: stems print as heard, so a
    // forgotten solo writes a mostly-silent set that still reports success.
    // Components are visible by default, so hide first - resized() reserves
    // the warning row off isVisible().
    hwWarnLabel.setVisible (false);
    juce::String warn;
    if (! renderRealtime
        && renderMode != BounceEngine::Mode::MasteringChain
        && BounceEngine::anyHardwareInsertActive (session))
        warn = "Hardware inserts are bypassed in an offline render and will print dry.";
    else if (renderMode == BounceEngine::Mode::Stems && session.anyTrackSoloed())
        warn = "Solo is active - unsoloed tracks will print silent stems.";
    if (warn.isNotEmpty())
    {
        hwWarnLabel.setJustificationType (juce::Justification::centredLeft);
        hwWarnLabel.setColour (juce::Label::textColourId, juce::Colour (0xffe0b050));
        hwWarnLabel.setText (warn, juce::dontSendNotification);
        addAndMakeVisible (hwWarnLabel);
    }

    progressBar.setColour (juce::ProgressBar::backgroundColourId, juce::Colour (0xff101012));
    progressBar.setColour (juce::ProgressBar::foregroundColourId, juce::Colour (0xff5fa8ff));
    addAndMakeVisible (progressBar);

    auto styleButton = [] (juce::TextButton& b)
    {
        b.setColour (juce::TextButton::buttonColourId, kButtonBackground);
        b.setColour (juce::TextButton::textColourOffId, juce::Colour (0xffd0d0d0));
    };
    styleButton (cancelButton);
    styleButton (closeButton);
    cancelButton.onClick = [this] { closeDialog(); };
    closeButton.onClick  = [this] { closeDialog(); };
    styleButton (copyPathButton);
    copyPathButton.setTooltip ("Copy the full path to the clipboard.");
    copyPathButton.onClick = [this] { copyPath(); };
    // addChildComponent, not addAndMakeVisible: the latter would show it during
    // the render, before there is a written file whose path is worth copying.
    addChildComponent (copyPathButton);
    addAndMakeVisible (cancelButton);
    // addChildComponent, not addAndMakeVisible: the latter sets visible true and
    // showed Close over Cancel for the whole render.
    addChildComponent (closeButton);

    bounceEngine = std::make_unique<BounceEngine> (engine, session, appconfig::getOfflineRenderQuality());
    bounceEngine->onAccepted = std::move (beforeRender);

    // BounceEngine fires its callbacks on the worker thread. We don't touch
    // UI state from there - instead each frame the timer reads the engine's
    // atomics and updates the bar / status. This dodges all the lifetime
    // complexity of marshalling callbacks back to a Component that might be
    // closing.
    if (! bounceEngine->start (outputFile, renderSampleRate, 1024, 5.0,
                                renderMode, renderFormat, mp3Bitrate, wavBitDepth,
                                renderRealtime))
    {
        finished = true;
        succeeded = false;
        const auto reason = bounceEngine->getLastError();
        statusLabel.setText (reason.empty() ? std::string ("Could not start bounce (already in progress?)")
                                            : reason,
                             juce::dontSendNotification);
        cancelButton.setVisible (false);
        closeButton.setVisible (true);
        return;
    }

    startTimerHz (20);
}

BounceDialog::~BounceDialog()
{
    stopTimer();
    retireNativeView();
    if (bounceEngine != nullptr && bounceEngine->isRendering())
    {
        // Defensive: shouldn't happen during normal use because the Close
        // button stays hidden while a render is in flight, so the user can't
        // dismiss us mid-bounce - closeDialog() just requests cancel() and
        // returns, keeping the message loop free for the worker's teardown
        // (which re-attaches the audio device). But if the dialog is torn down
        // some other way (app shutdown) we still stop the worker cleanly before
        // its destructor runs.
        bounceEngine->cancel();
    }
    bounceEngine.reset();
}

void BounceDialog::paint (juce::Graphics& g)
{
    g.fillAll (kButtonBackground);
}

void BounceDialog::copyPath()
{
    const juce::String full = renderMode == BounceEngine::Mode::Stems
                        ? outputFile.getParentDirectory().getFullPathName()
                        : outputFile.getFullPathName();
    juce::SystemClipboard::copyTextToClipboard (full);
}

// The modal takes the dialog out of the window when it closes and destroys it a tick
// later; the native child goes with the first.
void BounceDialog::parentHierarchyChanged()
{
    if (getParentComponent() == nullptr)
        retireNativeView();
}

void BounceDialog::retireNativeView()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    *alive = false;
    nativeView = nullptr;
    if (window != nullptr)
        imgui::DuskPanelWindow::retire (std::move (window));
   #endif
}

void BounceDialog::present()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (renderMode != BounceEngine::Mode::MasteringChain || window != nullptr || ! *alive)
        return;
    juce::Component* top = getTopLevelComponent();
    const auto parent = top != nullptr ? embedscale::nativeParentHandle (*top) : 0;
    if (parent == 0)
        return;

    const auto geometry = [this]
    {
        juce::Component* shell = getTopLevelComponent();
        if (shell == nullptr || ! isShowing())
            return imgui::DuskPanelWindow::Geometry {};
        const auto child = embedscale::childGeometryFor (*shell, shell->getLocalArea (this, getLocalBounds()));
        return imgui::DuskPanelWindow::Geometry { child.x, child.y, child.width, child.height, child.scale };
    };

    window = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-render", "render", "Export master");
    window->setShellKeys (imgui::PanelShellKeys::dialog);
    window->setTakesKeyboardOnOpen (false);
    const auto alivePanel = alive;
    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.closed = [this, alivePanel]
    {
        dusk::callAsync ([this, alivePanel]
        {
            if (! *alivePanel || window == nullptr)
                return;
            nativeView = nullptr;
            setInterceptsMouseClicks (true, true);
            repaint();
        });
    };
    callbacks.shortcut = [] (imgui::ShellShortcut shortcut) { dispatchShellShortcut (shortcut); };
    callbacks.geometry = geometry;
    window->setCallbacks (std::move (callbacks));

    // A retired window can draw again after the dialog has gone, so it reads a copy.
    nativeState = std::make_shared<imgui::RenderProgressState>();
    refreshNativeState();
    imgui::RenderProgressServices services;
    services.state = [shown = nativeState] { return *shown; };
    const auto later = [alivePanel, this] (void (BounceDialog::*action)())
    {
        dusk::callAsync ([alivePanel, this, action] { if (*alivePanel) (this->*action)(); });
    };
    services.cancel = [later] { later (&BounceDialog::closeDialog); };
    services.close = [later] { later (&BounceDialog::closeDialog); };
    services.copyPath = [this, alivePanel] { if (*alivePanel) copyPath(); };
    services.tooltip = [this, alivePanel] (const std::string& text, float x, float y)
    {
        if (*alivePanel) showShellTooltip (text, x, y);
    };
    auto view = std::make_unique<imgui::RenderProgressView> (std::move (services));
    nativeView = view.get();
    window->setView (std::move (view));

    auto& bridge = window->accessibility();
    bridge.setTitle ("Export master");
    bridge.setActionHandler ([this, alivePanel] (const std::string& id, std::uint64_t, a11y::Action action, double,
                                                 const std::string&)
    {
        if (! *alivePanel || nativeView == nullptr) return a11y::ActionResult::blocked;
        return nativeView->accessibleAction (id, action);
    });

    // Tagged as a native surface, so a modal opened over the dialog takes its child down
    // with the editors and puts it back when it goes.
    proxy.onVisibilityChanged = [this]
    {
        if (window != nullptr)
            window->setShown (proxy.isVisible());
    };
    proxy.setBounds (getLocalBounds());
    addAndMakeVisible (proxy);

    const auto at = geometry();
    if (! window->open (parent, at))
    {
        nativeView = nullptr;
        window.reset();
        return;
    }
    bridge.setScaleFactor (at.scaleFactor);
    // Over a native child the press is the child's: X11 hands the dialog a copy of it.
    setInterceptsMouseClicks (false, false);
    publishAccessibility();
   #endif
}

std::optional<bool> BounceDialog::clickNativeButtonForScenario (const std::string& label)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (window != nullptr && nativeView != nullptr && window->isShown())
        return window->takesPointerForScenario() && window->clickControlForScenario (label);
   #else
    (void) label;
   #endif
    return std::nullopt;
}

void BounceDialog::refreshNativeState()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (nativeState == nullptr)
        return;
    auto& state = *nativeState;
    state.title = titleLabel.getText().toStdString();
    state.status = statusLabel.getText().toStdString();
    state.statusTip = statusLabel.getTooltip().toStdString();
    state.warning = hwWarnLabel.isVisible() ? hwWarnLabel.getText().toStdString() : std::string();
    state.progress = static_cast<float> (progressValue);
    state.finished = finished;
    state.cancelling = isRenderRunning() && ! cancelButton.isEnabled();
    state.canCopyPath = copyPathButton.isVisible();
   #endif
}

void BounceDialog::publishAccessibility()
{
    refreshNativeState();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (window == nullptr || nativeView == nullptr || ! window->isOpen())
        return;
    auto nodes = nativeView->accessibleNodes();
    std::string key;
    for (const auto& node : nodes)
    {
        char numbers[160];
        std::snprintf (numbers, sizeof (numbers), "|%.4f|%.1f,%.1f,%.1f,%.1f|%d|", node.value, node.bounds.x,
                       node.bounds.y, node.bounds.width, node.bounds.height, node.enabled ? 1 : 0);
        key += node.id + "|" + node.label + "|" + node.valueText + numbers;
    }
    if (key == publishedTree)
        return;
    publishedTree = std::move (key);
    window->accessibility().setTree (std::move (nodes), 1);
   #endif
}

void BounceDialog::resized()
{
    auto area = getLocalBounds().reduced (16);
    titleLabel.setBounds (area.removeFromTop (24));
    area.removeFromTop (4);
    statusLabel.setBounds (area.removeFromTop (20));
    if (hwWarnLabel.isVisible())
    {
        area.removeFromTop (2);
        hwWarnLabel.setBounds (area.removeFromTop (18));
    }
    area.removeFromTop (12);
    progressBar.setBounds (area.removeFromTop (24));
    area.removeFromTop (16);
   #if DUSKSTUDIO_HAS_NATIVE_UI
    proxy.setBounds (getLocalBounds());
   #endif

    auto buttons = area.removeFromBottom (30);
    cancelButton.setBounds (buttons.removeFromRight (90));
    closeButton.setBounds  (cancelButton.getBounds());
    buttons.removeFromRight (8);
    copyPathButton.setBounds (buttons.removeFromRight (100));
}

void BounceDialog::timerCallback()
{
    if (bounceEngine == nullptr) return;

    progressValue = (double) bounceEngine->getProgress();
    progressBar.repaint();

    if (renderMode == BounceEngine::Mode::Stems && bounceEngine->isRendering()
        && ! stemsStatusShown)
    {
        const int total = bounceEngine->getTotalStemsToRender();
        if (total > 0)
        {
            stemsStatusShown = true;
            statusLabel.setText ("Rendering " + juce::String (total) + " stem"
                                  + juce::String (total == 1 ? "" : "s")
                                  + " -> " + outputFile.getParentDirectory().getFullPathName(),
                                  juce::dontSendNotification);
        }
    }

    finalizeIfStopped();
    publishAccessibility();
}

// Drive the dialog into its finished state once the worker stops. The `finished`
// flag latches this so it runs exactly once - whether the 20 Hz timer notices
// the stop first, or a Cancel click lands in the gap between the worker stopping
// and the next tick (the button is still visible then). Calling it from both
// paths guarantees `succeeded` is computed before closeDialog() decides whether
// to fire onSuccessfulFinish, so a just-completed render isn't lost.
void BounceDialog::finalizeIfStopped()
{
    if (bounceEngine == nullptr || finished || bounceEngine->isRendering())
        return;

    finished = true;
    const auto err = bounceEngine->getLastError();
    succeeded = err.empty();

    if (succeeded)
    {
        titleLabel.setText ("Bounce complete", juce::dontSendNotification);
        if (renderMode == BounceEngine::Mode::Stems)
        {
            const int total = bounceEngine->getTotalStemsToRender();
            const auto dir = outputFile.getParentDirectory().getFullPathName().toStdString();
            statusLabel.setText ("Wrote " + juce::String (total) + " stem"
                                  + juce::String (total == 1 ? "" : "s")
                                  + " to " + elideMiddle (dir),
                                  juce::dontSendNotification);
            statusLabel.setTooltip (dir);
            copyPathButton.setVisible (true);
        }
        else
        {
            const auto full = outputFile.getFullPathName().toStdString();
            statusLabel.setText ("Wrote " + elideMiddle (full),
                                  juce::dontSendNotification);
            statusLabel.setTooltip (full);
            copyPathButton.setVisible (true);
        }
        progressValue = 1.0;
        progressBar.repaint();
    }
    else if (err == BounceEngine::kCancelledError)
    {
        titleLabel.setText ("Bounce cancelled", juce::dontSendNotification);
        statusLabel.setText ("No file was written.", juce::dontSendNotification);
    }
    else
    {
        titleLabel.setText ("Bounce failed", juce::dontSendNotification);
        statusLabel.setText (err, juce::dontSendNotification);
    }

    cancelButton.setVisible (false);
    closeButton.setVisible (true);
    stopTimer();
    publishAccessibility();
}

void BounceDialog::cancelRender()
{
    if (! isRenderRunning()) return;
    statusLabel.setText ("Cancelling...", juce::dontSendNotification);
    cancelButton.setEnabled (false);
    bounceEngine->cancel();
    publishAccessibility();
}

const char* BounceDialog::renderName() const
{
    if (renderMode == BounceEngine::Mode::MasteringChain) return "master export";
    if (renderMode == BounceEngine::Mode::Stems)          return "stem bounce";
    return "bounce";
}

void BounceDialog::closeDialog()
{
    // Still rendering (Cancel pressed before the bounce finished): request a
    // cancel and return. The 20 Hz timer flips the dialog to its finished
    // state once the worker actually stops, then the Close button appears.
    // We must NOT block the message thread waiting here - the worker's
    // teardown re-attaches the audio device and needs the loop to keep
    // turning, so a blocking wait deadlocks it (and freezes the UI).
    if (isRenderRunning())
    {
        cancelRender();
        return;
    }

    // The worker may have stopped between timer ticks with the Cancel button
    // still up; finalize now so `succeeded` reflects the real outcome before we
    // decide whether to fire onSuccessfulFinish.
    finalizeIfStopped();

    if (succeeded && onSuccessfulFinish)
        onSuccessfulFinish (outputFile);

    // Embedded modal: the host closes us. Fall back to exitModalState for the
    // rare DialogWindow host.
    if (onRequestClose)
        onRequestClose();
    else if (auto* parent = findParentComponentOfClass<juce::DialogWindow>())
        parent->exitModalState (succeeded ? 1 : 0);
}
} // namespace duskstudio
