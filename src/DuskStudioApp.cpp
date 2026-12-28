#include "DuskStudioApp.h"
#include "ui/AppConfig.h"
#if DUSKSTUDIO_HAS_NATIVE_CLAP
  #include "ui/ClapPluginEditorComponent.h"   // Linux-only native CLAP editor test
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
  #include "engine/lv2/NativeLv2Slot.h"       // Linux-only native LV2 editor test
  #include "ui/Lv2PluginEditorComponent.h"
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
  #include "engine/vst3/Vst3Bundle.h"         // Linux-only native VST3 editor test
  #include "engine/vst3/Vst3Instance.h"
  #include "ui/Vst3PluginEditorComponent.h"
#endif
#include "ui/ConsoleView.h"
#include "ui/MainComponent.h"
#include "ui/NativeEditorEmbedScale.h"
#include "ui/WindowState.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "ui/imgui/DuskTheme.h"
#endif
#include "engine/AudioEngine.h"
#include "engine/AudioPipelineSelfTest.h"
#include "engine/BounceEngine.h"
#include "engine/PluginManager.h"
#include "engine/PluginSlot.h"
#include "engine/PlaybackReadCapture.h"
#include "engine/RtPriority.h"
#include "engine/scenario/SuiteRunner.h"
#if DUSKSTUDIO_HAS_MULTISAMPLE
  #include "engine/multisample/NativeMultisampleSlot.h"
#endif
#include "engine/audiofile/FileReader.h"
#include "engine/audiofile/FileWriter.h"
#include "foundation/MessageThread.h"
#include "foundation/Fs.h"
#include "foundation/Json.h"
#include "session/SessionSerializer.h"
#include "util/CrashHandler.h"
#include "util/LaunchRequest.h"
#if DUSKSTUDIO_HAS_OOP_PLUGINS
 #include "engine/ipc/IpcSelfTest.h"
#endif
#if defined(__linux__)
 #include "engine/alsa/AlsaPerformanceTest.h"
 #include "engine/device/DeviceManager.h"
 #include "engine/device/IODeviceCallback.h"
 #include "foundation/Text.h"
#else
 #include <juce_audio_devices/juce_audio_devices.h>
#endif
#include "session/Session.h"
#include "foundation/Decibels.h"
#include "foundation/PlanarBuffer.h"
#include "foundation/VectorOps.h"
#include "foundation/ScopedNoDenormals.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <thread>

#include "ui/PlatformWindowing.h"

// Embedded brand icon - wired in CMakeLists.txt via juce_add_binary_data.
// Linux relies on this for runtime _NET_WM_ICON since JUCE 8 has no
// getApplicationIcon hook; macOS / Windows get it from the bundled
// .icns / PE .ico but setIcon is harmless there.
#if __has_include("BinaryData.h")
 #include "BinaryData.h"
 #define DUSKSTUDIO_HAS_BINARY_ICON 1
#else
 #define DUSKSTUDIO_HAS_BINARY_ICON 0
#endif

namespace duskstudio
{
using dusk::audio::findSignedMinMax;

class DuskStudioApp::MainWindow final : public juce::DocumentWindow, private dusk::Timer
{
public:
    MainWindow (juce::String name, std::string activationToken)
        : DocumentWindow (std::move (name),
                          juce::Desktop::getInstance().getDefaultLookAndFeel()
                              .findColour (juce::ResizableWindow::backgroundColourId),
                          DocumentWindow::allButtons,
                          /*addToDesktop*/ false),
          pendingActivationToken (std::move (activationToken))
    {
        // Set styles before creating the peer; changing them later recreates it.
        setUsingNativeTitleBar (true);
        setContentOwned (new MainComponent(), true);
        // Native title bar already provides edge resize handles on every OS
        // we ship to. Passing `true` for useBottomRightCornerResizer adds
        // JUCE's overlay resizer, which on macOS sits ON TOP of the OS
        // window's lower-right corner and intercepts the live-resize
        // events the system sends during the fullscreen animation,
        // leaving the content stuck at its pre-fullscreen size.
        setResizable (true, false);
        // Min height keeps the console usable; the tape strip is collapsible
        // so we don't need to budget for it in the floor.
        refreshResizeLimits();
       #if defined(__APPLE__)
        // AppKit keeps the title bar clear of the menu bar by itself. The
        // framework's own on-screen margins compare the frame in zoomed units
        // with the display's area in unzoomed ones, so at any UI scale but 1
        // they push the window down each time macOS places it.
        getConstrainer()->setMinimumOnscreenAmounts (0, 0, 0, 0);
       #endif

        // Restore the prior window position and size, but deliberately do not
        // restore fullscreen. Fullscreen is a temporary viewing mode exposed
        // through View > Full Screen (and F11); a normal launch should always
        // return to the prior non-fullscreen bounds. On Linux JUCE maps this
        // state to native maximisation, which is also intentionally session-
        // only here so launch still defaults to the user's windowed size.
        // JUCE prefixes a saved
        // fullscreen state with "fs ", so removing only that token preserves
        // the last non-fullscreen bounds encoded in the same state string.
        bool restored = false;
        auto savedState = WindowState::load();
        if (savedState.startsWithIgnoreCase ("fs "))
            savedState = savedState.substring (3).trimStart();
        if (savedState.isNotEmpty() && restoreWindowStateFromString (savedState))
        {
            if (WindowState::rectIsUsable (getBounds()))
                restored = true;
        }

        if (! restored)
        {
            // Some tiling/Wayland WMs auto-maximize new windows. Explicitly
            // opt out of full-screen so we open at the size MainComponent
            // requested.
            setFullScreen (false);
            centreWithSize (getWidth(), getHeight());
        }

       #if defined(__linux__)
        if (duskstudio::platform::hasUsableWaylandDisplay())
            // The compositor owns the shadow; JUCE's four shadow peers would
            // otherwise become independent Wayland top-level windows.
            setDropShadowEnabled (false);
        else
            duskstudio::platform::preferX11ForNextNativeWindow();
       #endif
        addToDesktop (getDesktopWindowStyleFlags());
        refreshResizeLimits();

        // Brand icon on the live peer. macOS / Windows already pick this
        // up from the bundled .icns / PE .ico, but JUCE 8 does NOT auto-
        // set _NET_WM_ICON on Linux so the WM / taskbar / Alt-Tab show a
        // default placeholder unless we call setIcon explicitly.
       #if DUSKSTUDIO_HAS_BINARY_ICON
        const auto brandIcon = juce::ImageCache::getFromMemory (
            BinaryData::dsicon_png, BinaryData::dsicon_pngSize);
        if (brandIcon.isValid())
            setIcon (brandIcon);
       #endif

        // Hide explicitly so the deferred setVisible(true) below gets
        // a clean transition - JUCE's Component default is visible=true,
        // and addToDesktop just made the peer visible.
        setVisible (false);

        juce::Component::SafePointer<MainWindow> safeThis (this);
        dusk::callAsync ([safeThis]
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;
            self->setVisible (true);
            self->refreshResizeLimits();
            self->tryActivation();
            dusk::Timer::callAfterDelay (250, [safeThis]
            {
                if (auto* window = safeThis.getComponent())
                    window->refreshResizeLimits();
            });
        });
    }

    void activateFromLaunch (std::string token)
    {
        pendingActivationToken = std::move (token);
        toFront (true);
        tryActivation();
    }

    void refreshResizeLimits()
    {
        int frameWidth = 0;
        int frameHeight = 0;
        if (auto* peer = getPeer())
        {
            if (const auto frame = peer->getFrameSizeIfPresent())
            {
                frameWidth = frame->getLeftAndRight();
                frameHeight = frame->getTopAndBottom();
            }
        }

        int contentInsetWidth = 0;
        int contentInsetHeight = 0;
        if (auto* content = getContentComponent())
        {
            contentInsetWidth = std::max (0, getWidth() - content->getWidth());
            contentInsetHeight = std::max (0, getHeight() - content->getHeight());
        }

       #if defined(__APPLE__)
        // On macOS the floor holds its size on screen when the UI is zoomed in.
        // Kept in zoomed units it would outgrow the display, and macOS applies
        // it each time it places the window, which then stays that big after
        // the zoom comes back down.
        configuredZoom = embedscale::globalScale();
        const double zoom = std::max (1.0, configuredZoom);
       #else
        const double zoom = 1.0;
       #endif
        const int minimumWidth = (int) std::ceil (consolelayout::responsiveMinimumMainComponentWidth() / zoom)
                               + contentInsetWidth + frameWidth;
        const int minimumHeight = (int) std::ceil (750.0 / zoom) + contentInsetHeight + frameHeight;
        if (minimumWidth == configuredMinimumWidth
            && minimumHeight == configuredMinimumHeight)
            return;

        configuredMinimumWidth = minimumWidth;
        configuredMinimumHeight = minimumHeight;
        setResizeLimits (minimumWidth, minimumHeight, 32768, 32768);
    }

   #if defined(__APPLE__)
    void resized() override
    {
        DocumentWindow::resized();
        if (std::abs (embedscale::globalScale() - configuredZoom) > 1.0e-6)
            refreshResizeLimits();
    }
   #endif

    void closeButtonPressed() override
    {
        // Delegate to MainComponent's requestQuit, which checks dirty
        // state (autosave-newer-than-saved) and shows the Dusk Studio-styled
        // Save / Don't Save / Cancel modal only when there are actual
        // unsaved changes. No dirty changes -> quit immediately.
        if (auto* main = dynamic_cast<MainComponent*> (getContentComponent()))
        {
            main->requestQuit();
            return;
        }
        // No MainComponent (shouldn't happen in normal use) - fall back
        // to immediate quit so the X still works.
        JUCEApplication::getInstance()->systemRequestedQuit();
    }

    // The window takes the keyboard for itself whenever its peer regains focus,
    // which on X11 includes a click inside an embedded plug-in editor, and at
    // launch. Keys that land here never reach the shortcuts on the content, so
    // the focus goes straight on to it.
    void focusGained (FocusChangeType) override
    {
        if (auto* content = getContentComponent())
            content->grabKeyboardFocus();
    }

    // With nothing focused, which is where macOS leaves JUCE once an embedded
    // editor's view has been first responder, a key arrives at the window
    // rather than at any component inside it. A key the focused content passed
    // up has already been offered to it. An open modal sits beside the content,
    // so a key its body passed up comes here too; the content keeps from it
    // whatever a modal holds back.
    bool keyPressed (const juce::KeyPress& key) override
    {
        auto* content = getContentComponent();
        return content != nullptr && ! content->hasKeyboardFocus (true)
            && content->keyPressed (key);
    }

    // Windows leaves nothing focused too, once a native child takes the keyboard. The
    // release has to follow the press, or the content reads the next press of that key
    // as an auto-repeat.
    bool keyStateChanged (bool isKeyDown) override
    {
        auto* content = getContentComponent();
        return content != nullptr && ! content->hasKeyboardFocus (true)
            && content->keyStateChanged (isKeyDown);
    }

private:
    void timerCallback() override { tryActivation(); }

    void tryActivation()
    {
        if (auto* peer = getPeer())
            if (duskstudio::platform::bringWindowToFront (*peer, pendingActivationToken))
            {
                pendingActivationToken.clear();
                stopTimer();
                return;
            }
        startTimerHz (60);
    }

    std::string pendingActivationToken;
    int configuredMinimumWidth = 0;
    int configuredMinimumHeight = 0;
   #if defined(__APPLE__)
    double configuredZoom = 1.0;
   #endif
};

DuskStudioApp::DuskStudioApp() = default;
DuskStudioApp::~DuskStudioApp() = default;

// Standalone foreign-editor probes require X11 even in a native session.
static bool displayUsableOrExplain (bool foreignEditor = false)
{
   #if defined (__linux__)
    if (! foreignEditor && duskstudio::platform::hasUsableWaylandDisplay())
    {
        std::fprintf (stderr, "Dusk Studio: using the native Wayland display.\n");
        return true;
    }
   #else
    (void) foreignEditor;
   #endif
    const char* waylandDisplay = std::getenv ("WAYLAND_DISPLAY");
    const bool onWayland = waylandDisplay != nullptr && waylandDisplay[0] != '\0';
   #if defined (__linux__)
    const bool displayAvailable = duskstudio::platform::hasUsableX11Display();
   #else
    const bool displayAvailable = duskstudio::platform::hasUsableDisplay();
   #endif
    if (displayAvailable)
    {
        // One self-describing line so support reports name their session type.
        if (onWayland)
            std::fprintf (stderr, "Dusk Studio: Wayland session detected - using the X11 display.\n");
        return true;
    }
    const char* xDisplay = std::getenv ("DISPLAY");
    const bool haveDisplayVar = xDisplay != nullptr && xDisplay[0] != '\0';
    if (onWayland && ! haveDisplayVar)
        std::fprintf (stderr,
            "Dusk Studio needs an X11 display and could not open one.\n"
            "This is a Wayland session with no DISPLAY set - most likely XWayland\n"
            "is not running. Enable it, then relaunch:\n"
            "  sway:   add `xwayland enable` to your config and restart sway\n"
            "  niri:   run `xwayland-satellite` and export the DISPLAY it prints\n"
            "  labwc:  start labwc with XWayland enabled (the default build)\n"
            "  river / mango / other wlroots: ensure XWayland is installed and enabled\n");
    else if (onWayland)
        std::fprintf (stderr,
            "Dusk Studio needs an X11 display and could not open one.\n"
            "DISPLAY is set (%s) but connecting to it failed - XWayland may have\n"
            "stopped, or access was refused. Restart your session (or XWayland)\n"
            "and relaunch.\n",
            xDisplay);
    else if (haveDisplayVar)
        std::fprintf (stderr,
            "Dusk Studio needs an X11 display and could not open one.\n"
            "DISPLAY is set (%s) but connecting to it failed - the server may be\n"
            "unreachable or access refused (check XAUTHORITY / xhost). Point\n"
            "DISPLAY at a running X server, or launch from a graphical session.\n",
            xDisplay);
    else
        std::fprintf (stderr,
            "Dusk Studio needs an X11 display and could not open one.\n"
            "No display was found (DISPLAY is unset). Launch from a graphical\n"
            "session, or set DISPLAY to a reachable X server.\n");
    std::fflush (stderr);
    return false;
}

#if JUCE_LINUX
static void primeRealtimeAudio()
{
    // Pin the process in physical RAM so the audio thread never blocks on a
    // page fault during a callback. Ardour, Bitwig, and every other
    // low-latency Linux DAW does this. Requires `memlock` rlimit - typically
    // `unlimited` for the audio group via /etc/security/limits.d.
    if (! rt::lockProcessMemory())
    {
        DBG ("mlockall failed (errno=" << errno
             << ") - audio thread may suffer page-fault stalls under memory pressure");
    }
}
#endif

// Headless self-test entry: triggered by setting DUSKSTUDIO_RUN_SELFTEST=1 in
// the environment before launching. Runs AudioPipelineSelfTest::runAll() at
// startup, writes the formatted report to stdout, and quits. The MainWindow
// (and the entire UI) is never created in this mode. Useful for automated
// loops without a display server.
static bool envFlagSet (const char* name)
{
    const char* v = std::getenv (name);
    if (v == nullptr) return false;
    const juce::String s (v);
    return s.getIntValue() != 0
        || s.equalsIgnoreCase ("true")
        || s.equalsIgnoreCase ("yes");
}

// Headless tone-test probe: opens a chosen device at a chosen rate/buffer and
// renders a 440 Hz sine without attaching an AudioEngine. Useful for isolating
// the backend + driver path from engine DSP when diagnosing low-buffer noise.
//
// Env vars (all optional, sensible defaults):
//   DUSKSTUDIO_TONE_BACKEND     "ALSA" | "PipeWire"       (default "ALSA")
//   DUSKSTUDIO_TONE_DEVICE      output device name        (default "" = backend default)
//   DUSKSTUDIO_TONE_RATE        sample rate in Hz         (default 48000)
//   DUSKSTUDIO_TONE_BUFFER      buffer size in samples    (default 128)
//   DUSKSTUDIO_TONE_DURATION_MS playback duration (ms)    (default 2000)
#if defined(__linux__)
class HeadlessSineCallback final : public device::IODeviceCallback
{
public:
    void audioDeviceIOCallback (const float* const*, int,
                                float* const* outputChannelData, int numOutputChannels,
                                int numSamples, const device::CallbackContext&) override
    {
        for (int sample = 0; sample < numSamples; ++sample)
        {
            const float value = 0.5f * (float) std::sin (phase);
            phase += phaseStep;
            if (phase >= twoPi) phase -= twoPi;

            for (int channel = 0; channel < numOutputChannels; ++channel)
                if (outputChannelData[channel] != nullptr)
                    outputChannelData[channel][sample] = value;
        }
        renderedFrames.fetch_add ((std::uint64_t) numSamples, std::memory_order_relaxed);
    }

    void audioDeviceAboutToStart (device::IODevice* dev) override
    {
        phase = 0.0;
        phaseStep = dev->getCurrentSampleRate() > 0.0
                  ? twoPi * 440.0 / dev->getCurrentSampleRate() : 0.0;
        renderedFrames.store (0, std::memory_order_relaxed);
    }

    void audioDeviceStopped() override {}

    std::uint64_t framesRendered() const noexcept
    {
        return renderedFrames.load (std::memory_order_relaxed);
    }

private:
    static constexpr double twoPi = 6.28318530717958647692;
    double phase = 0.0;
    double phaseStep = 0.0;
    std::atomic<std::uint64_t> renderedFrames { 0 };
};

static void runHeadlessToneTest()
{
    auto env = [] (const char* name) -> std::string {
        if (const char* v = std::getenv (name)) return v;
        return {};
    };
    const std::string backendEnv = env ("DUSKSTUDIO_TONE_BACKEND");
    const std::string rateEnv    = env ("DUSKSTUDIO_TONE_RATE");
    const std::string bufferEnv  = env ("DUSKSTUDIO_TONE_BUFFER");
    const std::string durationEnv = env ("DUSKSTUDIO_TONE_DURATION_MS");
    const std::string backendName = backendEnv.empty() ? "ALSA" : backendEnv;
    const std::string deviceName  = env ("DUSKSTUDIO_TONE_DEVICE");
    const double targetRate = rateEnv.empty() ? 48000.0 : dusk::text::getDoubleValue (rateEnv);
    const int targetBuf = bufferEnv.empty() ? 128 : dusk::text::getIntValue (bufferEnv);
    const int durationMs = durationEnv.empty() ? 2000 : dusk::text::getIntValue (durationEnv);

    device::DeviceManager dm;

    std::fprintf (stdout, "=== Dusk Studio Headless Tone Test ===\n");
    std::fprintf (stdout, "Requested: backend=%s device=\"%s\" rate=%.0f buf=%d duration=%dms\n",
                  backendName.c_str(), deviceName.c_str(), targetRate, targetBuf, durationMs);

    if (const auto err = dm.initialise (0, 2, {}, false); ! err.empty())
        std::fprintf (stdout, "init: %s\n", err.c_str());

    dm.setCurrentDeviceType (backendName, /*treatAsChosen*/ true);
    auto* type = dm.getCurrentDeviceType();
    if (type == nullptr || type->getTypeName() != backendName)
    {
        std::fprintf (stdout, "Open failed: backend \"%s\" is unavailable\n", backendName.c_str());
        std::fprintf (stdout, "=== End of Tone Test ===\n");
        std::fflush (stdout);
        return;
    }

    type->scanForDevices();
    const auto outputNames = type->getDeviceNames (false);
    device::DeviceSetup setup;
    setup.outputDeviceName = deviceName;
    if (setup.outputDeviceName.empty())
    {
        int defaultIndex = type->getDefaultDeviceIndex (false);
        if (defaultIndex < 0 && ! outputNames.empty()) defaultIndex = 0;
        if (defaultIndex >= 0 && defaultIndex < (int) outputNames.size())
            setup.outputDeviceName = outputNames[(std::size_t) defaultIndex];
    }
    setup.sampleRate = targetRate;
    setup.bufferSize = targetBuf;

    if (const auto err = dm.setSetup (setup, /*treatAsChosen*/ true); ! err.empty())
        std::fprintf (stdout, "setSetup: %s\n", err.c_str());

    if (auto* dev = dm.getCurrentDevice())
    {
        std::fprintf (stdout,
                      "Opened: \"%s\" type=%s rate=%.0f buf=%d activeOut=%d activeIn=%d bitDepth=%d\n",
                      dev->getName().c_str(), type->getTypeName().c_str(),
                      dev->getCurrentSampleRate(), dev->getCurrentBufferSizeSamples(),
                      dev->getActiveOutputChannels().count(), dev->getActiveInputChannels().count(),
                      dev->getCurrentBitDepth());
        const int xrunBefore = dev->getXRunCount();
        HeadlessSineCallback tone;
        dm.addCallback (&tone);
        std::this_thread::sleep_for (std::chrono::milliseconds (durationMs));
        dm.removeCallback (&tone);
        const int xrunAfter = dev->getXRunCount();

        std::fprintf (stdout, "Sine render: %llu frames\n",
                      (unsigned long long) tone.framesRendered());
        std::fprintf (stdout, "Backend xrun count: before=%d after=%d delta=%d\n",
                      xrunBefore, xrunAfter, xrunAfter - xrunBefore);
    }
    else
        std::fprintf (stdout, "Open failed: getCurrentDevice() returned nullptr\n");

    std::fprintf (stdout, "=== End of Tone Test ===\n");
    std::fflush (stdout);
}
#else
static void runHeadlessToneTest()
{
    auto env = [] (const char* name) -> juce::String {
        if (const char* v = std::getenv (name)) return juce::String (v);
        return {};
    };
    const juce::String backendName = env ("DUSKSTUDIO_TONE_BACKEND").isNotEmpty()
                                     ? env ("DUSKSTUDIO_TONE_BACKEND") : juce::String ("ALSA");
    const juce::String deviceName  = env ("DUSKSTUDIO_TONE_DEVICE");
    const double       targetRate  = env ("DUSKSTUDIO_TONE_RATE").isNotEmpty()
                                     ? env ("DUSKSTUDIO_TONE_RATE").getDoubleValue() : 48000.0;
    const int          targetBuf   = env ("DUSKSTUDIO_TONE_BUFFER").isNotEmpty()
                                     ? env ("DUSKSTUDIO_TONE_BUFFER").getIntValue()  : 128;
    const int          durationMs  = env ("DUSKSTUDIO_TONE_DURATION_MS").isNotEmpty()
                                     ? env ("DUSKSTUDIO_TONE_DURATION_MS").getIntValue() : 2000;

    juce::AudioDeviceManager dm;

    std::fprintf (stdout, "=== Dusk Studio Headless Tone Test ===\n");
    std::fprintf (stdout, "Requested: backend=%s device=\"%s\" rate=%.0f buf=%d duration=%dms\n",
                  backendName.toRawUTF8(), deviceName.toRawUTF8(),
                  targetRate, targetBuf, durationMs);

    if (const auto err = dm.initialiseWithDefaultDevices (0, 2); err.isNotEmpty())
        std::fprintf (stdout, "init: %s\n", err.toRawUTF8());

    dm.setCurrentAudioDeviceType (backendName, /*treatAsChosen*/ true);

    auto setup = dm.getAudioDeviceSetup();
    if (deviceName.isNotEmpty())
        setup.outputDeviceName = deviceName;
    setup.sampleRate            = targetRate;
    setup.bufferSize            = targetBuf;
    setup.useDefaultInputChannels  = true;
    setup.useDefaultOutputChannels = true;

    if (const auto err = dm.setAudioDeviceSetup (setup, /*treatAsChosen*/ true); err.isNotEmpty())
        std::fprintf (stdout, "setAudioDeviceSetup: %s\n", err.toRawUTF8());

    if (auto* dev = dm.getCurrentAudioDevice())
    {
        std::fprintf (stdout,
                      "Opened: \"%s\" type=%s rate=%.0f buf=%d activeOut=%d activeIn=%d bitDepth=%d\n",
                      dev->getName().toRawUTF8(), dm.getCurrentAudioDeviceType().toRawUTF8(),
                      dev->getCurrentSampleRate(), dev->getCurrentBufferSizeSamples(),
                      dev->getActiveOutputChannels().countNumberOfSetBits(),
                      dev->getActiveInputChannels().countNumberOfSetBits(),
                      dev->getCurrentBitDepth());
        const int xrunBefore = dev->getXRunCount();

        dm.playTestSound();
        std::this_thread::sleep_for (std::chrono::milliseconds (durationMs));

        const int xrunAfter = dev->getXRunCount();
        std::fprintf (stdout, "Backend xrun count: before=%d after=%d delta=%d\n",
                      xrunBefore, xrunAfter, xrunAfter - xrunBefore);
    }
    else
        std::fprintf (stdout, "Open failed: getCurrentAudioDevice() returned nullptr\n");

    std::fprintf (stdout, "=== End of Tone Test ===\n");
    std::fflush (stdout);
}
#endif

// Headless instrument-plugin test: load a single VST3 / LV2 / AU
// instrument, send a synthetic MIDI chord, and report whether the
// plugin produced audio. Exercises the same in-process PluginSlot path
// the GUI uses (loadFromFile + processStereoBlock) - distinct from
// DUSKSTUDIO_IPC_HOST_TEST which exercises the OOP dusk-studio-plugin-host path.
//
// Usage:
//   DUSKSTUDIO_INSTRUMENT_TEST=/home/marc/.vst3/u-he/Diva.vst3 ./Dusk Studio
static void copyDuskMidiToJuce (const dusk::MidiBuffer& source,
                                juce::MidiBuffer& destination)
{
    destination.clear();
    for (const auto meta : source)
        destination.addEvent (meta.data, meta.numBytes, meta.samplePosition);
}

static bool runHeadlessInstrumentTest (const juce::String& pluginPath)
{
    constexpr double sampleRate = 48000.0;
    constexpr int    blockSize  = 256;
    constexpr int    numBlocks  = 200;          // ~1.07 s of audio
    constexpr int    chordHoldBlocks = 150;     // release before measurement ends

    std::fprintf (stdout, "=== Dusk Studio Headless Instrument Test ===\n");
    std::fprintf (stdout, "Plugin: %s\nSR=%.0f BS=%d Blocks=%d\n\n",
                  pluginPath.toRawUTF8(), sampleRate, blockSize, numBlocks);

    PluginManager manager;
    manager.scanInstalledPlugins();   // populates the cache; cheap if already cached

    PluginSlot slot;
    slot.setManager (manager);
    slot.prepareToPlay (sampleRate, blockSize);

    // A .sfz / .sf2 argument drives the native multisample rung, not the JUCE
    // slot - soundfonts are not a hosted plugin format.
    bool isSoundfont = false;
#if DUSKSTUDIO_HAS_MULTISAMPLE
    NativeMultisampleSlot msSlot;
    isSoundfont = MultisampleBundle::isSoundfontExtension (
        std::filesystem::u8path (pluginPath.toStdString()));
    if (isSoundfont)
    {
        std::string msErr;
        if (! msSlot.load (std::filesystem::u8path (pluginPath.toStdString()),
                            sampleRate, blockSize, msErr))
        {
            std::fprintf (stderr, "FAIL: soundfont load: %s\n", msErr.c_str());
            return false;
        }
    }
#endif

    juce::String err;
    if (! isSoundfont && ! slot.loadFromFile (juce::File (pluginPath), err))
    {
        std::fprintf (stderr, "FAIL: loadFromFile: %s\n", err.toRawUTF8());
        return false;
    }

    // C-major triad on channel 1, MIDI velocity 100. Note On at sample 0
    // of the first block, Note Off at sample 0 of block kChordHoldBlocks.
    constexpr int kChordNotes[] = { 60, 64, 67 };

    std::vector<float> L ((size_t) blockSize), R ((size_t) blockSize);
    juce::MidiBuffer hostMidi;
    hostMidi.ensureSize (dusk::kMidiRoutingBlockBytes);
    float peak = 0.0f;
    double rms  = 0.0;
    long long counted = 0;

    for (int b = 0; b < numBlocks; ++b)
    {
        std::fill (L.begin(), L.end(), 0.0f);
        std::fill (R.begin(), R.end(), 0.0f);

        dusk::MidiBuffer midi;
        if (b == 0)
            for (int n : kChordNotes)
            {
                const std::array<std::uint8_t, 3> bytes { 0x90, (std::uint8_t) n, 100 };
                midi.addEvent (bytes.data(), (int) bytes.size(), 0);
            }
        if (b == chordHoldBlocks)
            for (int n : kChordNotes)
            {
                const std::array<std::uint8_t, 3> bytes { 0x80, (std::uint8_t) n, 0 };
                midi.addEvent (bytes.data(), (int) bytes.size(), 0);
            }

#if DUSKSTUDIO_HAS_MULTISAMPLE
        if (isSoundfont)
        {
            msSlot.processStereo (L.data(), R.data(), L.data(), R.data(), blockSize, &midi);
        }
        else
#endif
        {
            copyDuskMidiToJuce (midi, hostMidi);
            slot.processStereoBlock (L.data(), R.data(), blockSize, hostMidi);
        }

        for (int s = 0; s < blockSize; ++s)
        {
            const float l = L[(size_t) s];
            const float r = R[(size_t) s];
            const float mag = std::max (std::abs (l), std::abs (r));
            if (mag > peak) peak = mag;
            rms += (double) l * (double) l + (double) r * (double) r;
            counted += 2;
        }
    }

    const double rmsVal = counted > 0 ? std::sqrt (rms / (double) counted) : 0.0;
    std::fprintf (stdout, "Result: peak=%.6f rms=%.6f bypassed=%d auto-bypassed=%d\n",
                  peak, rmsVal,
                  (int) slot.isBypassed(),
                  (int) slot.wasAutoBypassed());
    if (peak < 1.0e-6f)
        std::fprintf (stdout, "VERDICT: SILENCE - plugin produced no output.\n");
    else
        std::fprintf (stdout, "VERDICT: AUDIO PRESENT - plugin produced output.\n");
    std::fprintf (stdout, "=== End of Instrument Test ===\n");
    std::fflush (stdout);
    return peak >= 1.0e-6f;
}

// Headless pipeline test: drive the full Engine + Session pipeline with
// an instrument plugin loaded on track 0, inject a MIDI chord through
// the same `perInputMidi` path live MIDI takes, and report stage-by-
// stage where signal exists in the chain. Used to bisect "GUI has Diva
// loaded but no audio" between PluginSlot (validated by the instrument-
// test path) and engine routing (this).
//
// Optionally loads a session file via DUSKSTUDIO_PIPELINE_TEST_SESSION so we
// exercise the user's actual saved fader / mute / bus / aux state.
//
// Usage:
//   DUSKSTUDIO_PIPELINE_TEST=/home/marc/.vst3/u-he/Diva.vst3 ./Dusk Studio
//   DUSKSTUDIO_PIPELINE_TEST=/home/marc/.vst3/u-he/Diva.vst3 \
//     DUSKSTUDIO_PIPELINE_TEST_SESSION=/home/marc/Music/Dusk Studio/Untitled/session.json.autosave \
//     ./Dusk Studio
static bool runHeadlessPipelineTest (const juce::String& pluginPath)
{
    constexpr double sampleRate = 48000.0;
    constexpr int    blockSize  = 256;
    constexpr int    numInChannels  = 2;
    constexpr int    numOutChannels = 2;
    constexpr int    numBlocks       = 200;
    constexpr int    chordHoldBlocks = 150;

    std::fprintf (stdout, "=== Dusk Studio Headless Pipeline Test ===\n");
    std::fprintf (stdout, "Plugin: %s\nSR=%.0f BS=%d Blocks=%d\n\n",
                  pluginPath.toRawUTF8(), sampleRate, blockSize, numBlocks);

    auto session = std::make_unique<Session>();
    auto engine  = std::make_unique<AudioEngine> (*session);

    // The ctor may have opened a real device + added the engine as its callback.
    // This path drives the callback manually below (including the BS-cycle
    // re-prepares), so detach FIRST - before prepareForSelfTest mutates DSP
    // state - so the device thread can't process the engine mid-re-prepare
    // (matches runHeadlessSessionPerf).
    engine->detachAudioCallback();
    // Don't depend on a real device coming up - prepare directly.
    engine->prepareForSelfTest (sampleRate, blockSize);

    const char* sessionPath = std::getenv ("DUSKSTUDIO_PIPELINE_TEST_SESSION");
    const bool useSession = (sessionPath != nullptr && *sessionPath != '\0');
    bool sessionRestoreOk = true;

    if (useSession)
    {
        std::fprintf (stdout, "Loading session: %s\n", sessionPath);
        const auto vst3 = engine->getPluginManager().standardHostRunsVst3()
            ? SessionSerializer::Vst3LoadPolicy::Preserve
            : SessionSerializer::Vst3LoadPolicy::MigrateLegacy;
        if (! SessionSerializer::load (*session, juce::File (sessionPath), nullptr, vst3))
        {
            std::fprintf (stderr, "FAIL: SessionSerializer::load returned false\n");
            return false;
        }
        // A soundfont track leaves the JUCE slot empty by design, so its
        // restore has to be reported off the native slot instead.
#if DUSKSTUDIO_HAS_MULTISAMPLE
        const juce::String soundfontPath = session->track (0).nativeMultisamplePath;
        // Sessions saved before the native re-home carry the soundfont as a
        // DuskMultisample plugin description; consumePluginStateAfterLoad
        // migrates them onto nativeMultisamplePath. Probing the JUCE slot
        // with that descriptor would report a false restore failure.
        const bool legacyMultisample =
            soundfontPath.isEmpty()
            && ((session->track (0).pluginDescriptor.has_value()
                 && session->track (0).pluginDescriptor->formatName == "DuskMultisample")
                || session->track (0).pluginLegacyDescriptionXml.contains ("DuskMultisample"));
#else
        const juce::String soundfontPath;
        const bool legacyMultisample = false;
#endif
        if (soundfontPath.isNotEmpty() || session->track (0).nativeMultisampleLocator)
        {
            std::fprintf (stdout,
                          "After SessionSerializer::load: track[0] soundfont=\"%s\"  "
                          "state.len=%d\n",
                          soundfontPath.toRawUTF8(),
                          (int) session->track (0).nativeMultisampleStateBase64.length());
        }
        else
        {
            const auto& descriptor = session->track (0).pluginDescriptor;
            const auto& legacyXml = session->track (0).pluginLegacyDescriptionXml;
            const auto& stateB64 = session->track (0).pluginStateBase64;
            std::fprintf (stdout,
                          "After SessionSerializer::load: track[0] descriptor=\"%s\"  "
                          "legacyXml.len=%d  state.len=%d\n",
                          descriptor.has_value() ? descriptor->name.c_str() : "",
                          legacyXml.length(), stateB64.length());

            if (legacyMultisample)
            {
                std::fprintf (stdout,
                              "track[0] carries a legacy DuskMultisample descriptor; "
                              "restored via migration in consumePluginStateAfterLoad\n");
            }
            else
            {
                // Call restoreFromSavedState DIRECTLY here (instead of going via
                // engine->consumePluginStateAfterLoad) so we can see the error.
                // The engine wraps the same call but routes failures into DBG,
                // which is a no-op in release builds.
                juce::String restoreErr;
                const bool restored = engine->getStrip (0).getPluginSlot()
                    .restoreFromSavedState (descriptor, legacyXml,
                                            stateB64, restoreErr);
                if (! restored)
                {
                    std::fprintf (stderr, "FAIL: restoreFromSavedState: %s\n",
                                  restoreErr.toRawUTF8());
                    sessionRestoreOk = false;
                }
                else
                {
                    std::fprintf (stdout,
                                  "restoreFromSavedState: ok (loaded=%d)\n",
                                  (int) engine->getStrip (0).getPluginSlot().isLoaded());
                }
            }
        }

        // Run the rest of the engine's after-load housekeeping (other
        // tracks, aux-lane plugins, master tape state) - just call the
        // public consume method; track 0 will be re-restored as a no-op
        // since restoreFromSavedState is idempotent. The soundfont rung is
        // restored here and nowhere else.
        engine->consumePluginStateAfterLoad();
        engine->consumeTransportStateAfterLoad();

#if DUSKSTUDIO_HAS_MULTISAMPLE
        const auto loadDeadline = std::chrono::steady_clock::now() + std::chrono::seconds (30);
        while (engine->hasPendingMultisampleLoads() && std::chrono::steady_clock::now() < loadDeadline)
        {
            engine->serviceMultisampleLoads();
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        }
        // Re-read after consumption: a legacy descriptor only lands on
        // nativeMultisamplePath once the migration inside consume has run.
        if (session->track (0).nativeMultisamplePath.isNotEmpty() || session->track (0).nativeMultisampleLocator)
        {
            auto& msStrip = engine->getStrip (0);
            if (msStrip.isNativeMultisampleLoaded())
                std::fprintf (stdout, "multisample restore: ok (soundfont=\"%s\")\n",
                              msStrip.getNativeMultisampleSlot()
                                     .getLoadedSoundfontPath().c_str());
            else
            {
                std::fprintf (stderr, "FAIL: multisample restore (restoreFailed=%d)\n",
                              (int) msStrip.nativeMultisampleReloadFailed());
                sessionRestoreOk = false;
            }
        }
        else if (legacyMultisample)
        {
            // The legacy branch above deferred to the migration inside
            // consumePluginStateAfterLoad; an empty path here means it
            // produced nothing, which no other check would report.
            std::fprintf (stderr,
                          "FAIL: legacy DuskMultisample migration produced no "
                          "native soundfont path\n");
            sessionRestoreOk = false;
        }
#endif
        // Re-prepare so the just-loaded plugin sees the right SR/BS.
        engine->prepareForSelfTest (sampleRate, blockSize);
    }
    else
    {
        // Default-state path: track 0 in MIDI mode + load the plugin. Enable
        // input monitoring so the engine actually enters the live instrument
        // path.
        session->track (0).mode.store ((int) Track::Mode::Midi, std::memory_order_relaxed);
        session->track (0).inputMonitor.store (true, std::memory_order_relaxed);
#if DUSKSTUDIO_HAS_MULTISAMPLE
        if (MultisampleBundle::isSoundfontExtension (
                std::filesystem::u8path (pluginPath.toStdString())))
        {
            std::string msErr;
            if (! engine->getStrip (0).loadNativeMultisample (juce::File (pluginPath), msErr))
            {
                std::fprintf (stderr, "FAIL: soundfont load: %s\n", msErr.c_str());
                return false;
            }
        }
        else
#endif
        {
            juce::String err;
            if (! engine->getStrip (0).getPluginSlot().loadFromFile (juce::File (pluginPath), err))
            {
                std::fprintf (stderr, "FAIL: loadFromFile: %s\n", err.toRawUTF8());
                return false;
            }
        }
    }

    // A soundfont hosts on the strip's native insert and leaves the JUCE slot
    // empty by design, so "is anything loaded" has to ask both.
    const auto insertLoaded = [&engine]
    {
#if DUSKSTUDIO_HAS_MULTISAMPLE
        if (engine->getStrip (0).isNativeMultisampleLoaded()) return true;
#endif
        return engine->getStrip (0).getPluginSlot().isLoaded();
    };

    // Snapshot the relevant Track[0] + Master state so the user can see
    // exactly what we're testing against. This is what would be silencing
    // the strip if anything is misconfigured in the loaded session.
    {
        auto& t0 = session->track (0);
        std::fprintf (stdout, "\n--- Track 0 (UI: track 1) state ---\n");
        std::fprintf (stdout, "  mode=%d (0=Mono 1=Stereo 2=MIDI)\n",
                      t0.mode.load());
        std::fprintf (stdout, "  faderDb=%.2f  pan=%.2f  mute=%d  solo=%d  printEffects=%d\n",
                      t0.strip.faderDb.load(), t0.strip.pan.load(),
                      (int) t0.strip.mute.load(), (int) t0.strip.solo.load(),
                      (int) t0.printEffects.load());
        std::fprintf (stdout, "  liveFaderDb=%.2f  liveMute=%d  liveSolo=%d\n",
                      t0.strip.liveFaderDb.load(),
                      (int) t0.strip.liveMute.load(),
                      (int) t0.strip.liveSolo.load());
        std::fprintf (stdout, "  busAssign: A=%d B=%d C=%d D=%d\n",
                      (int) t0.strip.busAssign[0].load(), (int) t0.strip.busAssign[1].load(),
                      (int) t0.strip.busAssign[2].load(), (int) t0.strip.busAssign[3].load());
        std::fprintf (stdout, "  auxSendDb: 1=%.2f 2=%.2f 3=%.2f 4=%.2f\n",
                      t0.strip.auxSendDb[0].load(), t0.strip.auxSendDb[1].load(),
                      t0.strip.auxSendDb[2].load(), t0.strip.auxSendDb[3].load());
        std::fprintf (stdout, "  midiInputIndex=%d  midiInputId=\"%s\"  midiChannel=%d\n",
                      t0.midiInputIndex.load(),
                      t0.midiInputIdentifier.c_str(),
                      t0.midiChannel.load());
        std::fprintf (stdout, "  pluginLoaded=%d  pluginAutoBypassed=%d\n",
                      (int) insertLoaded(),
                      (int) engine->getStrip (0).getPluginSlot().wasAutoBypassed());

        std::fprintf (stdout, "--- Master state ---\n");
        std::fprintf (stdout, "  faderDb=%.2f  tapeEnabled=%d  eqEnabled=%d  compEnabled=%d\n",
                      session->master().faderDb.load(),
                      (int) session->master().tapeEnabled.load(),
                      (int) session->master().eqEnabled.load(),
                      (int) session->master().compEnabled.load());
        std::fprintf (stdout, "  anyTrackSoloed=%d  anyBusSoloed=%d\n",
                      (int) session->anyTrackSoloed(),
                      (int) session->anyBusSoloed());
        std::fprintf (stdout, "\n");
    }

    if (! insertLoaded())
    {
        std::fprintf (stderr, "FAIL: track 0 has no plugin loaded after setup; aborting.\n");
        return false;
    }

    // Decide which input index to inject MIDI on. Both the test driver
    // (this code) and the per-track filter (engine) must agree on the
    // same index so the staged events flow through to the strip.
    //
    // - If the session was loaded and its saved midiInputIndex points at
    //   a real device in the engine's current bank, use that. We're then
    //   testing the session's exact wiring.
    // - Otherwise pick index 0 if any MIDI input exists, and force track
    //   0's midiInputIndex to match so the test can inject end-to-end.
    int midiInputIdx = -1;
    const int numMidiInputs = (int) engine->getMidiInputDevices().size();
    if (numMidiInputs == 0)
    {
        std::fprintf (stderr, "WARN: no MIDI inputs available; injection will be a no-op.\n");
    }
    else if (useSession)
    {
        const int saved = session->track (0).midiInputIndex.load (std::memory_order_relaxed);
        if (saved >= 0 && saved < numMidiInputs)
        {
            midiInputIdx = saved;
            std::fprintf (stdout, "Using session's saved midiInputIndex=%d for injection.\n",
                          midiInputIdx);
        }
        else
        {
            midiInputIdx = 0;
            session->track (0).midiInputIndex.store (midiInputIdx, std::memory_order_relaxed);
            std::fprintf (stdout, "Session midiInputIndex=%d invalid (numInputs=%d); "
                                  "overriding to %d for injection.\n",
                          saved, numMidiInputs, midiInputIdx);
        }
    }
    else
    {
        midiInputIdx = 0;
        session->track (0).midiInputIndex.store (midiInputIdx, std::memory_order_relaxed);
        session->track (0).midiChannel.store   (0,            std::memory_order_relaxed);  // Omni
    }

    constexpr int kChordNotes[] = { 60, 64, 67 };

    // I/O buffers for the engine callback.
    std::vector<std::vector<float>> inputs ((size_t) numInChannels,
                                              std::vector<float> ((size_t) blockSize, 0.0f));
    std::vector<const float*> inputPtrs ((size_t) numInChannels, nullptr);
    for (int c = 0; c < numInChannels; ++c)
        inputPtrs[(size_t) c] = inputs[(size_t) c].data();

    std::vector<std::vector<float>> outputs ((size_t) numOutChannels,
                                               std::vector<float> ((size_t) blockSize, 0.0f));
    std::vector<float*> outputPtrs ((size_t) numOutChannels, nullptr);
    for (int c = 0; c < numOutChannels; ++c)
        outputPtrs[(size_t) c] = outputs[(size_t) c].data();

    duskstudio::device::CallbackContext ctx {};

    // Two probes:
    //   - Master output peak/RMS - what the device would hear.
    //   - Strip-level peak via Track::peakDb meter, polled every block.
    //     The strip writes meterPeakDbL/R from inside processAndAccumulate
    //     (see ChannelStrip), so it reflects post-pan / post-fader state.
    float  masterPeak = 0.0f;
    double masterRms  = 0.0;
    long long counted = 0;

    // Strip output peak: scan the strip's post-DSP buffer directly via
    // getLastProcessedMono() / getLastProcessedR(). Those pointers are
    // valid for the duration of the block we just processed.
    float stripPeak = 0.0f;

    for (int b = 0; b < numBlocks; ++b)
    {
        // Stage MIDI for this block: chord on at b==0, off at chordHoldBlocks.
        if (midiInputIdx >= 0)
        {
            dusk::MidiBuffer midi;
            if (b == 0)
                for (int n : kChordNotes)
                {
                    const std::array<std::uint8_t, 3> bytes { 0x90, (std::uint8_t) n, 100 };
                    midi.addEvent (bytes.data(), (int) bytes.size(), 0);
                }
            if (b == chordHoldBlocks)
                for (int n : kChordNotes)
                {
                    const std::array<std::uint8_t, 3> bytes { 0x80, (std::uint8_t) n, 0 };
                    midi.addEvent (bytes.data(), (int) bytes.size(), 0);
                }
            if (! midi.isEmpty())
                engine->stageTestMidiInjection (midiInputIdx, std::move (midi));
        }

        for (auto& o : outputs) std::fill (o.begin(), o.end(), 0.0f);
        engine->audioDeviceIOCallback (
            inputPtrs.data(), numInChannels,
            outputPtrs.data(), numOutChannels,
            blockSize, ctx);

        for (int s = 0; s < blockSize; ++s)
        {
            const float l = outputs[0][(size_t) s];
            const float r = outputs[1][(size_t) s];
            const float mag = std::max (std::abs (l), std::abs (r));
            if (mag > masterPeak) masterPeak = mag;
            masterRms += (double) l * (double) l + (double) r * (double) r;
            counted += 2;
        }

        // Read the strip's post-DSP buffer pointers and scan for peak.
        // lastProcessedMono is the L (or mono) channel; lastProcessedR is
        // the R channel (set on stereo / MIDI tracks, null on mono). For
        // a MIDI track Diva fills both L and R via processStereoBlock so
        // both pointers are non-null.
        if (auto* lp = engine->getStrip (0).getLastProcessedMono())
        {
            const int n = engine->getStrip (0).getLastProcessedSamples();
            if (n > 0)
            {
                const auto rng = findSignedMinMax (lp, n);
                const float p = std::max (std::abs (rng.min), std::abs (rng.max));
                if (p > stripPeak) stripPeak = p;
            }
        }
        if (auto* rp = engine->getStrip (0).getLastProcessedR())
        {
            const int n = engine->getStrip (0).getLastProcessedSamples();
            if (n > 0)
            {
                const auto rng = findSignedMinMax (rp, n);
                const float p = std::max (std::abs (rng.min), std::abs (rng.max));
                if (p > stripPeak) stripPeak = p;
            }
        }
    }

    const double masterRmsVal = counted > 0 ? std::sqrt (masterRms / (double) counted) : 0.0;
    std::fprintf (stdout,
                  "Track 1 strip:  peak (linear, post-DSP) = %.6f  (~%.1f dBFS)\n",
                  stripPeak,
                  stripPeak > 0.0f ? dusk::audio::gainToDecibels (stripPeak) : -120.0f);
    std::fprintf (stdout,
                  "Master output:  peak = %.6f  rms = %.6f  (~%.1f dBFS peak)\n",
                  masterPeak, masterRmsVal,
                  masterPeak > 0.0f ? dusk::audio::gainToDecibels (masterPeak) : -120.0f);

    if (stripPeak > 1.0e-4f && masterPeak > 1.0e-4f)
        std::fprintf (stdout, "VERDICT: PASS - audio reaches both the strip and the master.\n");
    else if (stripPeak > 1.0e-4f && masterPeak <= 1.0e-4f)
        std::fprintf (stdout, "VERDICT: FAIL - strip has audio but master is silent. "
                              "Check master fader / mute / bus routing.\n");
    else if (stripPeak <= 1.0e-4f)
        std::fprintf (stdout, "VERDICT: FAIL - strip is silent. "
                              "MIDI not reaching plugin OR strip fader/mute is silencing it.\n");

    // DUSKSTUDIO_PIPELINE_TEST_BS_CYCLE="512,1024,256": after the main run,
    // re-prepare at each listed block size and drive blocks with a held chord -
    // reproduces the buffer-size-change crash path (device reopen at a new
    // period) headlessly, plugin and all, without touching a real device.
    if (const char* cyc = std::getenv ("DUSKSTUDIO_PIPELINE_TEST_BS_CYCLE"))
    {
        juce::StringArray sizes = juce::StringArray::fromTokens (juce::String (cyc), ",", {});
        for (const auto& tok : sizes)
        {
            const int bs = std::clamp (tok.trim().getIntValue(), 32, 8192);
            std::fprintf (stdout, "BS-CYCLE: re-prepare at %d samples + 64 blocks\n", bs);
            std::fflush (stdout);

            engine->prepareForSelfTest (sampleRate, bs);

            std::vector<std::vector<float>> ins ((size_t) numInChannels,
                                                 std::vector<float> ((size_t) bs, 0.0f));
            std::vector<const float*> inP ((size_t) numInChannels);
            for (int c = 0; c < numInChannels; ++c) inP[(size_t) c] = ins[(size_t) c].data();
            std::vector<std::vector<float>> outs ((size_t) numOutChannels,
                                                  std::vector<float> ((size_t) bs, 0.0f));
            std::vector<float*> outP ((size_t) numOutChannels);
            for (int c = 0; c < numOutChannels; ++c) outP[(size_t) c] = outs[(size_t) c].data();

            for (int b = 0; b < 64; ++b)
            {
                if (b == 0 && midiInputIdx >= 0)
                {
                    dusk::MidiBuffer midi;
                    for (int n : kChordNotes)
                    {
                        const std::array<std::uint8_t, 3> bytes { 0x90, (std::uint8_t) n, 100 };
                        midi.addEvent (bytes.data(), (int) bytes.size(), 0);
                    }
                    engine->stageTestMidiInjection (midiInputIdx, std::move (midi));
                }
                for (auto& o : outs) std::fill (o.begin(), o.end(), 0.0f);
                engine->audioDeviceIOCallback (inP.data(), numInChannels,
                                                          outP.data(), numOutChannels, bs, ctx);
            }
            if (midiInputIdx >= 0)
            {
                dusk::MidiBuffer midi;
                for (int n : kChordNotes)
                {
                    const std::array<std::uint8_t, 3> bytes { 0x80, (std::uint8_t) n, 0 };
                    midi.addEvent (bytes.data(), (int) bytes.size(), 0);
                }
                engine->stageTestMidiInjection (midiInputIdx, std::move (midi));
                for (auto& o : outs) std::fill (o.begin(), o.end(), 0.0f);
                engine->audioDeviceIOCallback (inP.data(), numInChannels,
                                                          outP.data(), numOutChannels, bs, ctx);
            }
            std::fprintf (stdout, "BS-CYCLE: %d samples OK\n", bs);
            std::fflush (stdout);
        }
        std::fprintf (stdout, "BS-CYCLE: all sizes survived\n");
    }

    std::fprintf (stdout, "=== End of Pipeline Test ===\n");
    std::fflush (stdout);
    return sessionRestoreOk && stripPeak > 1.0e-4f && masterPeak > 1.0e-4f;
}

struct SessionPerfDeviceOptions
{
    bool enabled = false;
    bool verifySource = false;
    std::string backend, name;
    double sampleRate = 48000.0;
    int blockSize = 256;
    int durationMs = 10000;
};

static bool readSessionPerfDeviceOptions (SessionPerfDeviceOptions& options)
{
    options.enabled = envFlagSet ("DUSKSTUDIO_PERF_USE_DEVICE");
    options.verifySource = envFlagSet ("DUSKSTUDIO_PERF_VERIFY_SOURCE");
    if (options.verifySource && ! options.enabled)
    {
        std::fprintf (stderr, "FAIL: source verification requires DUSKSTUDIO_PERF_USE_DEVICE=1\n");
        return false;
    }
    if (! options.enabled) return true;
    const auto value = [] (const char* name) -> std::string
    {
        const auto* text = std::getenv (name);
        return text != nullptr ? text : "";
    };
    options.backend = value ("DUSKSTUDIO_PERF_DEVICE_BACKEND");
    options.name = value ("DUSKSTUDIO_PERF_DEVICE_NAME");
    if (options.backend.empty() || options.name.empty()
        || value ("DUSKSTUDIO_CONFIG_DIR").empty() || value ("DUSKSTUDIO_MUSIC_DIR").empty())
    {
        std::fprintf (stderr, "FAIL: device perf requires an explicit backend/device and private config/music directories\n");
        return false;
    }
    const auto number = [] (const char* name, double minimum, double maximum, double& result)
    {
        const auto* text = std::getenv (name);
        if (text == nullptr) return true;
        char* end = nullptr;
        const double parsed = std::strtod (text, &end);
        if (end == text || *end != '\0' || ! std::isfinite (parsed)
            || parsed < minimum || parsed > maximum || std::abs (parsed - std::floor (parsed)) > 0.0)
        {
            std::fprintf (stderr, "FAIL: %s must be a whole number in [%.0f, %.0f]\n", name, minimum, maximum);
            return false;
        }
        result = parsed;
        return true;
    };
    double buffer = options.blockSize, duration = options.durationMs;
    if (! number ("DUSKSTUDIO_PERF_DEVICE_RATE", 8000.0, 768000.0, options.sampleRate)
        || ! number ("DUSKSTUDIO_PERF_DEVICE_BUFFER", 32.0, 8192.0, buffer)
        || ! number ("DUSKSTUDIO_PERF_DEVICE_DURATION_MS", 1000.0, 120000.0, duration))
        return false;
    options.blockSize = static_cast<int> (buffer);
    options.durationMs = static_cast<int> (duration);
    const auto rate = static_cast<int> (options.sampleRate);
    if (options.verifySource && (options.durationMs > 10000
        || (rate != 44100 && rate != 48000 && rate != 96000 && rate != 192000)))
    {
        std::fprintf (stderr, "FAIL: source verification supports 44.1/48/96/192 kHz and at most 10000 ms\n");
        return false;
    }
    return true;
}

static bool validatePlaybackFixture (const Session& session, double sampleRate)
{
    static_assert (Session::kNumTracks == PlaybackReadCapture::kTracks);
    const auto regionFrames = static_cast<std::int64_t> (sampleRate) * PlaybackReadCapture::kRegionSeconds;
    for (int trackIndex = 0; trackIndex < Session::kNumTracks; ++trackIndex)
    {
        const auto& track = session.track (trackIndex);
        if (track.mode.load() != static_cast<int> (Track::Mode::Stereo) || track.frozen.load()
            || track.recordArmed.load() || track.inputMonitor.load() || track.strip.mute.load()
            || ! track.takes.empty() || ! track.midiRegions.current().empty()
            || track.regions.size() != PlaybackReadCapture::kRegionsPerTrack)
        {
            std::fprintf (stderr, "FAIL: source fixture track %d must contain fifteen dry stereo regions\n", trackIndex + 1);
            return false;
        }
        for (int regionIndex = 0; regionIndex < PlaybackReadCapture::kRegionsPerTrack; ++regionIndex)
        {
            const auto& region = track.regions[static_cast<std::size_t> (regionIndex)];
            char name[64];
            std::snprintf (name, sizeof (name), "track-%02d-region-%02d.wav", trackIndex + 1, regionIndex + 1);
            auto reader = dusk::audio::FileReader::open (region.filePath());
            if (region.timelineStart != regionIndex * regionFrames || region.lengthInSamples != regionFrames
                || region.sourceOffset != 0 || region.numChannels != 2 || region.fadeInSamples != 0
                || region.fadeOutSamples != 0 || ! std::isfinite (region.gainDb) || std::abs (region.gainDb) > 1.0e-7f
                || region.muted || region.takeId != 0 || region.reversedFrom.has_value()
                || region.filePath().filename().u8string() != name || reader == nullptr
                || reader->info().numChannels != 2 || reader->info().bitsPerSample != 16 || reader->info().isFloat
                || reader->info().numFrames != regionFrames || std::abs (reader->info().sampleRate - sampleRate) > 0.5)
            {
                std::fprintf (stderr, "FAIL: source fixture track %d region %d differs from the PCM16 oracle layout\n",
                              trackIndex + 1, regionIndex + 1);
                return false;
            }
        }
    }
    return true;
}

class SessionPerfDeviceCallback final : public device::IODeviceCallback
{
public:
    struct FinalStatistics
    {
        dusk::audio::ReaderFillPool::Stats readers;
        std::uint64_t frames = 0;
        int engineXruns = 0, backendXruns = 0;
    };
    explicit SessionPerfDeviceCallback (AudioEngine& owner, PlaybackReadCapture* capture)
        : engine (owner), readCapture (capture) {}
    void audioDeviceAboutToStart (device::IODevice* dev) override
    {
        lifecycleChanges.fetch_add (1, std::memory_order_relaxed);
        if (measurementStarted.load (std::memory_order_acquire))
            terminalError.store (true, std::memory_order_release);
        engine.audioDeviceAboutToStart (dev);
    }
    void audioDeviceStopped() override
    {
        lifecycleChanges.fetch_add (1, std::memory_order_relaxed);
        if (! measurementStarted.load (std::memory_order_acquire))
        {
            engine.audioDeviceStopped();
            return;
        }
        if (stopClaimed.exchange (true, std::memory_order_acq_rel)) return;
        final.readers = engine.getPlaybackEngine().readerStats();
        final.frames = frameCount();
        final.engineXruns = engine.getXRunCount();
        final.backendXruns = engine.getBackendXRunCount();
        finalReady.store (true, std::memory_order_release);
        engine.audioDeviceStopped();
    }
    void audioDeviceError (const std::string&) override { terminalError.store (true, std::memory_order_release); }
    void audioDeviceIOCallback (const float* const* input, int inputs, float* const* output, int outputs,
                                int samples, const device::CallbackContext& context) override
    {
        const dusk::audio::ScopedNoDenormals noDenormals;
        if (readCapture != nullptr) readCapture->beginCallback (samples);
        engine.audioDeviceIOCallback (input, inputs, output, outputs, samples, context);
        if (readCapture != nullptr) readCapture->endCallback();
        if (samples <= 0) return;
        for (int channel = 0; channel < outputs; ++channel)
            if (output[channel] != nullptr)
                for (int sample = 0; sample < samples; ++sample)
                {
                    const float value = output[channel][sample];
                    if (! std::isfinite (value)) nonFinite.store (true, std::memory_order_relaxed);
                    else peak = std::max (peak, std::abs (value));
                }
        frames.fetch_add (static_cast<std::uint64_t> (samples), std::memory_order_relaxed);
    }
    std::uint64_t frameCount() const noexcept { return frames.load (std::memory_order_relaxed); }
    unsigned lifecycleSerial() const noexcept { return lifecycleChanges.load (std::memory_order_relaxed); }
    void beginMeasurement() noexcept { measurementStarted.store (true, std::memory_order_release); }
    float outputPeak() const noexcept { return peak; } // Read only after removeCallback has drained audio.
    bool finite() const noexcept { return ! nonFinite.load (std::memory_order_relaxed); }
    bool healthy() const noexcept { return ! terminalError.load (std::memory_order_acquire); }
    bool hasFinalStatistics() const noexcept { return finalReady.load (std::memory_order_acquire); }
    FinalStatistics finalStatistics() const { return hasFinalStatistics() ? final : FinalStatistics {}; }
private:
    AudioEngine& engine;
    PlaybackReadCapture* const readCapture;
    std::atomic<std::uint64_t> frames { 0 };
    std::atomic<bool> nonFinite { false };
    std::atomic<bool> terminalError { false };
    std::atomic<unsigned> lifecycleChanges { 0 };
    std::atomic<bool> measurementStarted { false };
    std::atomic<bool> stopClaimed { false }, finalReady { false };
    FinalStatistics final;
    float peak = 0.0f;
};

static bool runDeviceSessionPerf (AudioEngine& engine, Session& session,
                                  const SessionPerfDeviceOptions& options,
                                  bool locateReaders, std::int64_t sessionEnd)
{
    if (session.sessionSampleRate > 0.0 && std::abs (session.sessionSampleRate - options.sampleRate) > 0.5)
    {
        std::fprintf (stderr, "FAIL: session rate %.0f differs from requested device rate %.0f; use a rate-matched fixture\n",
                      session.sessionSampleRate, options.sampleRate);
        return false;
    }
    auto& manager = engine.getDeviceManager();
    manager.setCurrentDeviceType (options.backend, false);
    auto* type = manager.getCurrentDeviceType();
    if (type == nullptr || type->getTypeName() != options.backend)
    {
        std::fprintf (stderr, "FAIL: requested backend unavailable: %s\n", options.backend.c_str());
        return false;
    }
    type->scanForDevices();
    const auto names = type->getDeviceNames (false);
    if (std::find (names.begin(), names.end(), options.name) == names.end())
    {
        std::fprintf (stderr, "FAIL: requested output unavailable: %s\n", options.name.c_str());
        for (const auto& name : names) std::fprintf (stderr, "Available output: %s\n", name.c_str());
        return false;
    }
    device::DeviceSetup setup;
    setup.outputDeviceName = options.name;
    setup.useDefaultInputChannels = false;
    setup.sampleRate = options.sampleRate;
    setup.bufferSize = options.blockSize;
    const auto error = manager.setSetup (setup, false);
    auto* opened = manager.getCurrentDevice();
    if (! error.empty() || opened == nullptr)
    {
        std::fprintf (stderr, "FAIL: device open: %s\n", error.empty() ? "no device" : error.c_str());
        return false;
    }
    const auto matches = [&] (device::IODevice* device)
    {
        return device != nullptr && device->isOpen() && device->isPlaying() && device->getName() == options.name
            && std::abs (device->getCurrentSampleRate() - options.sampleRate) < 0.5
            && device->getCurrentBufferSizeSamples() == options.blockSize
            && device->getActiveOutputChannels().count() >= 2;
    };
    std::fprintf (stdout, "Device perf: backend=%s device=\"%s\" negotiated rate=%.0f buffer=%d outputs=%d inputs=%d duration=%dms\n",
                  type->getTypeName().c_str(), opened->getName().c_str(), opened->getCurrentSampleRate(),
                  opened->getCurrentBufferSizeSamples(), opened->getActiveOutputChannels().count(),
                  opened->getActiveInputChannels().count(), options.durationMs);
    if (! matches (opened))
    {
        std::fprintf (stderr, "FAIL: negotiated device parameters differ from the request\n");
        return false;
    }
    PlaybackReadCapture capture;
    PlaybackReadCapture::Expectations sourceExpected;
    if (options.verifySource)
    {
        if (! validatePlaybackFixture (session, options.sampleRate)) return false;
        const auto frames = static_cast<std::size_t> (options.sampleRate * options.durationMs / 1000.0)
            + 32 * static_cast<std::size_t> (options.blockSize);
        if (! capture.prepare (frames, frames / static_cast<std::size_t> (options.blockSize) + 32,
                               (std::uint32_t { 1 } << Session::kNumTracks) - 1))
        {
            std::fprintf (stderr, "FAIL: source capture exceeds the 400 MiB diagnostic budget\n");
            return false;
        }
        sourceExpected.sampleRate = static_cast<int> (options.sampleRate);
        auto& transport = engine.getTransport();
        if (transport.isLoopEnabled())
        {
            sourceExpected.loopStart = transport.getLoopStart();
            sourceExpected.loopEnd = transport.getLoopEnd();
            sourceExpected.requireLoopWrap = true;
        }
        if (locateReaders)
        {
            const auto last = std::max<std::int64_t> (0, sessionEnd - options.blockSize);
            for (int seek = 1; seek <= 3; ++seek) sourceExpected.rollingSeeks.push_back (last / 4 * seek);
        }
        engine.setPlaybackReadObserver ([] (void* context, int track, std::int64_t start,
                                            std::int64_t loopStart, std::int64_t loopEnd,
                                            const float* left, const float* right, int samples) noexcept
        {
            static_cast<PlaybackReadCapture*> (context)->read (track, start, loopStart, loopEnd, left, right, samples);
        }, &capture);
        std::fprintf (stdout, "Source capture: storage=%zu bytes; copying %.0f bytes/s before strip DSP; baseline perf must disable capture\n",
                      capture.allocatedBytes(), options.sampleRate * Session::kNumTracks * 2 * sizeof (float));
    }
    SessionPerfDeviceCallback callback (engine, options.verifySource ? &capture : nullptr);
    struct Registration
    {
        AudioEngine& engine;
        device::DeviceManager& manager;
        SessionPerfDeviceCallback& callback;
        PlaybackReadCapture& capture;
        bool finished = false;
        void finish()
        {
            capture.setCapturing (false);
            if (auto* device = manager.getCurrentDevice()) device->stop();
            manager.removeCallback (&callback);
            engine.setPlaybackReadObserver (nullptr, nullptr);
            engine.stop();
            manager.closeDevice();
            finished = true;
        }
        ~Registration() { if (! finished) finish(); }
    } registration { engine, manager, callback, capture };
    manager.addCallback (&callback);
    const auto waitForDevice = []
    {
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
    };
    const auto warmupBegan = std::chrono::steady_clock::now();
    auto stableSince = warmupBegan;
    auto warmupSerial = callback.lifecycleSerial();
    bool settled = false;
    while (std::chrono::steady_clock::now() - warmupBegan < std::chrono::seconds (5))
    {
        waitForDevice();
        const auto now = std::chrono::steady_clock::now();
        const auto serial = callback.lifecycleSerial();
        if (! callback.healthy()) break;
        if (! matches (manager.getCurrentDevice()) || callback.frameCount() == 0 || serial != warmupSerial)
            stableSince = now;
        else if (now - stableSince >= std::chrono::milliseconds (200)) { settled = true; break; }
        warmupSerial = serial;
    }
    if (! settled)
    {
        auto* device = manager.getCurrentDevice();
        std::fprintf (stderr, "FAIL: device callbacks did not settle: frames=%llu lifecycle=%u healthy=%s rate=%.0f buffer=%d\n",
                      (unsigned long long) callback.frameCount(), callback.lifecycleSerial(), callback.healthy() ? "yes" : "no",
                      device != nullptr ? device->getCurrentSampleRate() : 0.0,
                      device != nullptr ? device->getCurrentBufferSizeSamples() : 0);
        return false;
    }
    callback.beginMeasurement();
    auto& transport = engine.getTransport();
    engine.setPerfCaptureEnabled (true);
    transport.setPlayhead (0);
    engine.play();
    auto& playback = engine.getPlaybackEngine();
    const auto before = playback.readerStats();
    const int engineBefore = engine.getXRunCount(), backendBefore = engine.getBackendXRunCount();
    const auto framesBefore = callback.frameCount();
    if (options.verifySource) capture.setCapturing (true);
    std::size_t peakBytes = before.allocatedBytes, peakReaders = before.residentReaders;
    using Clock = std::chrono::steady_clock;
    const auto began = Clock::now();
    const auto duration = std::chrono::milliseconds (options.durationMs);
    const auto progressAllowance = std::chrono::duration<double> (
        std::max (0.25, 4.0 * options.blockSize / options.sampleRate));
    auto lastProgress = began;
    auto lastFrames = framesBefore;
    double maxLocateMs = 0.0;
    int locates = 0;
    bool deviceMatches = true;
    bool progressing = true;
    while (Clock::now() - began < duration)
    {
        const auto elapsed = Clock::now() - began;
        if (locateReaders && locates < 3 && elapsed >= duration * (locates + 1) / 4)
        {
            const auto last = std::max<std::int64_t> (0, sessionEnd - options.blockSize);
            const auto seekStart = Clock::now();
            transport.locate (last / 4 * (++locates));
            maxLocateMs = std::max (maxLocateMs,
                std::chrono::duration<double, std::milli> (Clock::now() - seekStart).count());
        }
        engine.servicePlaybackForScenario();
        const auto stats = playback.readerStats();
        peakBytes = std::max (peakBytes, stats.allocatedBytes);
        peakReaders = std::max (peakReaders, stats.residentReaders);
        if (! matches (manager.getCurrentDevice()) || ! callback.healthy()) { deviceMatches = false; break; }
        const auto now = Clock::now();
        const auto currentFrames = callback.frameCount();
        if (currentFrames != lastFrames) { lastFrames = currentFrames; lastProgress = now; }
        if (now - lastProgress > progressAllowance) { progressing = false; break; }
        waitForDevice();
    }
    const double seconds = std::chrono::duration<double> (Clock::now() - began).count();
    capture.setCapturing (false);
    engine.printPerfTable();
    registration.finish();
    const auto final = callback.finalStatistics();
    const auto after = final.readers;
    peakBytes = std::max (peakBytes, after.allocatedBytes);
    peakReaders = std::max (peakReaders, after.residentReaders);
    const int engineDelta = final.engineXruns - engineBefore;
    const int backendDelta = final.backendXruns - backendBefore;
    const auto frames = final.frames >= framesBefore ? final.frames - framesBefore : std::uint64_t { 0 };
    const double expectedFrames = seconds * options.sampleRate;
    const double frameTolerance = std::max (4.0 * options.blockSize, expectedFrames * 0.05);
    const bool frameCoverage = frames > 0 && std::abs ((double) frames - expectedFrames) <= frameTolerance;
    bool sourcePassed = true;
    if (options.verifySource)
    {
        const auto result = capture.analyze (sourceExpected);
        const bool poolStable = before.workers >= 2 && before.workers <= 4 && after.workers == before.workers;
        sourcePassed = result.passed() && engineDelta == 0 && backendDelta == 0 && poolStable
            && after.fillErrors == before.fillErrors && deviceMatches && progressing && frameCoverage
            && callback.healthy() && callback.finite() && callback.hasFinalStatistics();
        const dusk::json::Json report {
            { "passed", sourcePassed }, { "sample_rate", sourceExpected.sampleRate },
            { "callbacks", result.capture.callbacks }, { "complete_callbacks", result.capture.completeCallbacks },
            { "missing_track_callbacks", result.capture.missingTrackCallbacks },
            { "duplicate_reads", result.capture.duplicateReads }, { "invalid_reads", result.capture.invalidReads },
            { "protocol_errors", result.capture.protocolErrors }, { "overflow", result.capture.overflow },
            { "checked_values", result.checkedValues }, { "mismatched_values", result.mismatchedValues },
            { "non_finite_values", result.nonFiniteValues }, { "maximum_error", result.maximumError },
            { "first_wrong_track", result.firstWrongTrack }, { "first_wrong_channel", result.firstWrongChannel },
            { "first_wrong_frame", result.firstWrongFrame }, { "timeline_errors", result.timelineErrors },
            { "committed_seeks", result.committedSeeks }, { "loop_wraps", result.loopWraps },
            { "storage_bytes", capture.allocatedBytes() }, { "reader_pool_stable", poolStable },
            { "device_stable", deviceMatches }, { "progressing", progressing }, { "frame_coverage", frameCoverage },
            { "final_stop_snapshot", callback.hasFinalStatistics() },
            { "engine_xrun_delta", engineDelta }, { "backend_xrun_delta", backendDelta }
        };
        std::fprintf (stdout, "Playback source oracle: %s\n", report.dump().c_str());
    }
    std::fprintf (stdout,
        "Device run: elapsed=%.3fs window frames=%llu expected=%.0f tolerance=%.0f coverage=%s rolling locates=%d max locate call=%.4fms\n"
        "Device stream: stable=%s progressing=%s terminal error=%s\n"
        "Device XRUNs: engine baseline=%d delta=%d; backend baseline=%d delta=%d\n"
        "Reader pool: workers=%zu peak resident=%zu peak storage bytes=%zu read misses=%llu fill errors=%llu\n"
        "Callback output: peak=%.6f finite=%s (includes setup/stop edges; measurement, not an audio-quality oracle)\n",
        seconds, (unsigned long long) frames, expectedFrames, frameTolerance, frameCoverage ? "yes" : "no",
        locates, maxLocateMs, deviceMatches ? "yes" : "no", progressing ? "yes" : "no", callback.healthy() ? "no" : "yes",
        engineBefore, engineDelta, backendBefore, backendDelta,
        after.workers, peakReaders, peakBytes, (unsigned long long) (after.readMisses - before.readMisses),
        (unsigned long long) (after.fillErrors - before.fillErrors), callback.outputPeak(), callback.finite() ? "yes" : "no");
    std::fflush (stdout);
    return deviceMatches && progressing && frameCoverage && callback.healthy() && callback.finite()
        && callback.hasFinalStatistics() && sourcePassed;
}

// Frames each track read back as digital silence, block by block. The perf
// fixtures play a tone on every track for the whole session, so there a run of
// silent frames is audio the readers could not serve. A lone zero is a tone
// crossing zero on both channels at once.
struct HeadlessReadProbe
{
    std::vector<int> silent;
    int block = 0;

    static void observe (void* context, int track, std::int64_t, std::int64_t, std::int64_t,
                         const float* left, const float* right, int samples) noexcept
    {
        auto& probe = *static_cast<HeadlessReadProbe*> (context);
        const auto zero = [&] (int i)
        {
            return std::fpclassify (left[i]) == FP_ZERO && (right == nullptr || std::fpclassify (right[i]) == FP_ZERO);
        };
        int count = 0;
        for (int i = 0; i < samples; ++i)
            count += zero (i) && ((i > 0 && zero (i - 1)) || (i + 1 < samples && zero (i + 1))) ? 1 : 0;
        probe.silent[(std::size_t) probe.block * Session::kNumTracks + (std::size_t) track] += count;
    }

    int at (int b, int track) const { return silent[(std::size_t) b * Session::kNumTracks + (std::size_t) track]; }
};

// DUSKSTUDIO_PERF_SESSION=<path>: load a real session and play it
// headlessly at 48 kHz / 256 samples, paced to realtime so the playback
// prefetch behaves as it does live, then print the per-section perf
// table. Measures the full mixer path (region playback, automation,
// buses, aux, master) with no audio device - for attributing a DSP-load
// report to a specific section of the callback.
// DUSKSTUDIO_PERF_READER_MODE=plain|locate|loop optionally overrides saved looping.
// DUSKSTUDIO_PERF_USE_DEVICE=1 instead uses an explicit DEVICE_BACKEND/NAME,
// with optional DEVICE_RATE/BUFFER/DURATION_MS (all prefixed DUSKSTUDIO_PERF_).
// Device runs require private config/music directories and a rate-matched session.
static bool runHeadlessSessionPerf (const juce::String& sessionPath)
{
    SessionPerfDeviceOptions deviceOptions;
    if (! readSessionPerfDeviceOptions (deviceOptions)) return false;
    const double sampleRate = deviceOptions.enabled ? deviceOptions.sampleRate : 48000.0;
    const int blockSize = deviceOptions.enabled ? deviceOptions.blockSize : 256;
    constexpr int    numBlocks  = 2000;   // ~10.7 s at 48k/256
    constexpr int    numInChannels  = 2;
    constexpr int    numOutChannels = 2;
    const char* readerModeEnv = std::getenv ("DUSKSTUDIO_PERF_READER_MODE");
    const bool overrideReaderMode = readerModeEnv != nullptr && *readerModeEnv != '\0';
    const char* readerMode = overrideReaderMode ? readerModeEnv : "plain";
    const bool locateReaders = std::strcmp (readerMode, "locate") == 0;
    const bool loopReaders = std::strcmp (readerMode, "loop") == 0;
    if (! locateReaders && ! loopReaders && std::strcmp (readerMode, "plain") != 0)
    {
        std::fprintf (stderr, "FAIL: DUSKSTUDIO_PERF_READER_MODE must be plain, locate or loop\n");
        return false;
    }

    std::fprintf (stdout, "=== Dusk Studio Headless Session Perf ===\n");
    if (deviceOptions.enabled)
        std::fprintf (stdout, "Session: %s\nRequested SR=%.0f BS=%d (real device)\n",
                      sessionPath.toRawUTF8(), sampleRate, blockSize);
    else
        std::fprintf (stdout, "Session: %s\nSR=%.0f BS=%d Blocks=%d (realtime-paced)\n",
                      sessionPath.toRawUTF8(), sampleRate, blockSize, numBlocks);

    auto session = std::make_unique<Session>();
    auto engine  = std::make_unique<AudioEngine> (*session);
    // Loading and preparation require a detached callback. The device path
    // reattaches through its output probe only after the session is ready.
    engine->detachAudioCallback();
    if (deviceOptions.enabled) engine->getDeviceManager().closeDevice();
    engine->prepareForSelfTest (sampleRate, blockSize);

    juce::File f (sessionPath);
    if (f.isDirectory()) f = f.getChildFile ("session.json");
    if (! f.existsAsFile())
    {
        std::fprintf (stderr, "FAIL: no session.json at %s\n", f.getFullPathName().toRawUTF8());
        return false;
    }
    session->setSessionDirectory (f.getParentDirectory());
    const auto vst3 = engine->getPluginManager().standardHostRunsVst3()
        ? SessionSerializer::Vst3LoadPolicy::Preserve
        : SessionSerializer::Vst3LoadPolicy::MigrateLegacy;
    if (! SessionSerializer::load (*session, f, nullptr, vst3))
    {
        std::fprintf (stderr, "FAIL: SessionSerializer::load returned false\n");
        return false;
    }
    engine->consumePluginStateAfterLoad();
    engine->consumeTransportStateAfterLoad();
    // Re-resolve saved MIDI routing AND republish the tempo-map snapshot
    // (reresolveTrackMidiFromSession does both) so the MIDI scheduler +
    // metronome run against the loaded map, matching the live path's cost.
    engine->reresolveTrackMidiFromSession();
    // Re-prepare so just-loaded plugins see the right SR/BS.
    engine->prepareForSelfTest (sampleRate, blockSize);

    int regions = 0, midiRegions = 0, inserts = 0, hwInserts = 0;
    std::int64_t sessionEnd = 0;
    const auto includeRange = [&sessionEnd] (std::int64_t start, std::int64_t length)
    {
        if (start < 0 || length <= 0) return;
        const auto end = start > std::numeric_limits<std::int64_t>::max() - length
                       ? std::numeric_limits<std::int64_t>::max() : start + length;
        sessionEnd = std::max (sessionEnd, end);
    };
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& track = session->track (t);
        regions     += (int) track.regions.size();
        midiRegions += (int) track.midiRegions.current().size();
        if (track.frozen.load())
            includeRange (track.frozenRegion.timelineStart, track.frozenRegion.lengthInSamples);
        else
        {
            for (const auto& region : track.regions)
                includeRange (region.timelineStart, region.lengthInSamples);
            for (const auto& region : track.midiRegions.current())
                includeRange (region.timelineStart, region.lengthInSamples);
        }
        if (engine->getStrip (t).getPluginSlot().isLoaded())          ++inserts;
        if (session->track (t).hardwareInsert.enabled.load())          ++hwInserts;
    }
    std::fprintf (stdout, "Loaded: %d audio regions, %d MIDI regions, %d plugin inserts, %d HW inserts\n",
                  regions, midiRegions, inserts, hwInserts);

    auto& transport = engine->getTransport();
    if ((locateReaders || loopReaders) && sessionEnd < blockSize)
    {
        std::fprintf (stderr, "FAIL: reader locate/loop mode requires at least one block of session content\n");
        return false;
    }
    if (overrideReaderMode)
    {
        transport.setLoopEnabled (loopReaders);
        if (loopReaders)
        {
            const auto twoSeconds = static_cast<std::int64_t> (2.0 * sampleRate);
            const auto requestedEnd = 2 * twoSeconds + (deviceOptions.verifySource ? 113 : 0);
            const auto loopEnd = std::min (sessionEnd, requestedEnd);
            const auto loopStart = loopEnd == requestedEnd
                ? twoSeconds + (deviceOptions.verifySource ? 37 : 0) : std::int64_t { 0 };
            transport.setLoopRange (loopStart, loopEnd);
        }
    }
    std::fprintf (stdout, "Reader mode: %s%s; session content end: %lld samples\n", readerMode,
                  ! overrideReaderMode && transport.isLoopEnabled() ? " (saved loop retained)" : "",
                  (long long) sessionEnd);
    if (deviceOptions.enabled)
    {
        const bool result = runDeviceSessionPerf (*engine, *session, deviceOptions, locateReaders, sessionEnd);
        std::fprintf (stdout, "=== End of Session Perf ===\n");
        return result;
    }
    engine->setPerfCaptureEnabled (true);
    transport.setPlayhead (0);
    engine->play();

    std::vector<std::vector<float>> inputs ((size_t) numInChannels,
                                              std::vector<float> ((size_t) blockSize, 0.0f));
    std::vector<const float*> inputPtrs ((size_t) numInChannels, nullptr);
    for (int c = 0; c < numInChannels; ++c)
        inputPtrs[(size_t) c] = inputs[(size_t) c].data();

    std::vector<std::vector<float>> outputs ((size_t) numOutChannels,
                                               std::vector<float> ((size_t) blockSize, 0.0f));
    std::vector<float*> outputPtrs ((size_t) numOutChannels, nullptr);
    for (int c = 0; c < numOutChannels; ++c)
        outputPtrs[(size_t) c] = outputs[(size_t) c].data();

    duskstudio::device::CallbackContext ctx {};

    const double blockMs = 1000.0 * blockSize / sampleRate;
    const auto   wall0   = juce::Time::getMillisecondCounterHiRes();
    auto& playback = engine->getPlaybackEngine();
    const auto readerStats0 = playback.readerStats();
    const auto readerWall0 = std::chrono::steady_clock::now();
    std::size_t peakReaderBytes = readerStats0.allocatedBytes;
    std::size_t peakResidentReaders = readerStats0.residentReaders;
    double pacingPauseMs = 0.0;
    int locateCount = 0;
    float masterPeak = 0.0f;
    HeadlessReadProbe probe;
    const bool probeReads = locateReaders || loopReaders;
    if (probeReads)
    {
        probe.silent.assign ((std::size_t) numBlocks * Session::kNumTracks, 0);
        engine->setPlaybackReadObserver (&HeadlessReadProbe::observe, &probe);
    }
    std::array<int, 3> locateRequested { -1, -1, -1 }, locateCommitted { -1, -1, -1 };
    std::array<std::int64_t, 3> locateTargets {};
    std::uint32_t locateSerial = transport.getLocateCount();

    for (int b = 0; b < numBlocks; ++b)
    {
        if (locateReaders && (b == numBlocks / 4 || b == numBlocks / 2 || b == 3 * numBlocks / 4))
        {
            const auto lastStart = std::max<std::int64_t> (0, sessionEnd - blockSize);
            const auto target = lastStart / 4 * (++locateCount);
            locateSerial = transport.getLocateCount();
            locateRequested[(std::size_t) locateCount - 1] = b;
            locateTargets[(std::size_t) locateCount - 1] = target;
            const auto seekStart = std::chrono::steady_clock::now();
            transport.locate (target);
            pacingPauseMs += std::chrono::duration<double, std::milli> (
                std::chrono::steady_clock::now() - seekStart).count();
        }
        for (auto& o : outputs) std::fill (o.begin(), o.end(), 0.0f);
        probe.block = b;
        engine->audioDeviceIOCallback (
            inputPtrs.data(), numInChannels,
            outputPtrs.data(), numOutChannels,
            blockSize, ctx);
        if (locateCount > 0 && locateCommitted[(std::size_t) locateCount - 1] < 0
            && transport.getLocateCount() != locateSerial)
            locateCommitted[(std::size_t) locateCount - 1] = b;

        for (int s = 0; s < blockSize; ++s)
            masterPeak = std::max ({ masterPeak,
                                     std::abs (outputs[0][(size_t) s]),
                                     std::abs (outputs[1][(size_t) s]) });
        const auto readerStats = playback.readerStats();
        peakReaderBytes = std::max (peakReaderBytes, readerStats.allocatedBytes);
        peakResidentReaders = std::max (peakResidentReaders, readerStats.residentReaders);

        // Pace to realtime so the prefetch thread fills readers the way a
        // live device run would; free-running would outrun it and the
        // resulting silence would let strips skip, undercounting cost.
        const double target = wall0 + pacingPauseMs + (double) (b + 1) * blockMs;
        while (juce::Time::getMillisecondCounterHiRes() < target)
            juce::Thread::sleep (1);
    }

    const auto readerStats = playback.readerStats();
    peakReaderBytes = std::max (peakReaderBytes, readerStats.allocatedBytes);
    peakResidentReaders = std::max (peakResidentReaders, readerStats.residentReaders);
    const double readerSeconds = std::chrono::duration<double> (
        std::chrono::steady_clock::now() - readerWall0).count();
    std::fprintf (stdout,
        "Reader pool: worker threads=%zu (configured), registered readers=%zu, sampled peak resident readers=%zu\n"
        "Reader pool: sampled peak storage bytes=%zu (windows, staging, scratch), raw read misses=%llu, fill errors=%llu\n"
        "Reader pool: worker wait returns=%llu, wait returns/sec=%.2f, locates=%d\n",
        readerStats.workers, readerStats.readers, peakResidentReaders, peakReaderBytes,
        (unsigned long long) (readerStats.readMisses - readerStats0.readMisses),
        (unsigned long long) (readerStats.fillErrors - readerStats0.fillErrors),
        (unsigned long long) (readerStats.workerWakeups - readerStats0.workerWakeups),
        readerSeconds > 0.0 ? (double) (readerStats.workerWakeups - readerStats0.workerWakeups) / readerSeconds : 0.0,
        locateCount);
    if (probeReads)
    {
        engine->setPlaybackReadObserver (nullptr, nullptr);
        const auto silentIn = [&] (int from, int until, int track)
        {
            std::int64_t frames = 0;
            for (int b = std::max (0, from); b < std::min (until, numBlocks); ++b) frames += probe.at (b, track);
            return frames;
        };
        const auto blocksAfter = (int) std::ceil (2.0 * sampleRate / blockSize);
        for (int i = 0; i < locateCount; ++i)
        {
            const auto requested = locateRequested[(std::size_t) i], committed = locateCommitted[(std::size_t) i];
            if (committed < 0)
            {
                std::fprintf (stdout, "Locate %d: target=%lld never committed\n", i + 1,
                              (long long) locateTargets[(std::size_t) i]);
                continue;
            }
            const auto until = std::min (committed + blocksAfter,
                                         i + 1 < locateCount ? locateRequested[(std::size_t) i + 1] : numBlocks);
            std::int64_t before = 0, after = 0, worst = 0;
            int lastSilent = -1;
            for (int t = 0; t < Session::kNumTracks; ++t)
            {
                before += silentIn (requested, committed, t);
                const auto frames = silentIn (committed, until, t);
                after += frames;
                worst = std::max (worst, frames);
            }
            for (int b = committed; b < until; ++b)
                for (int t = 0; t < Session::kNumTracks; ++t)
                    if (probe.at (b, t) > 0) lastSilent = b;
            std::fprintf (stdout,
                "Locate %d: target=%lld committed after %d blocks (%.1f ms); silent track-frames before commit=%lld; "
                "in the %.0f ms after commit: %lld track-frames (%.1f track-ms), worst track %.1f ms, silence ends %.1f ms after commit\n",
                i + 1, (long long) locateTargets[(std::size_t) i], committed - requested, (committed - requested) * blockMs,
                (long long) before, (until - committed) * blockMs, (long long) after, 1000.0 * (double) after / sampleRate,
                1000.0 * (double) worst / sampleRate, lastSilent < 0 ? 0.0 : (lastSilent + 1 - committed) * blockMs);
        }
        std::int64_t total = 0;
        int silentBlocks = 0, firstSilent = -1;
        for (int b = 0; b < numBlocks; ++b)
        {
            std::int64_t frames = 0;
            for (int t = 0; t < Session::kNumTracks; ++t) frames += probe.at (b, t);
            total += frames;
            if (frames > 0 && firstSilent < 0) firstSilent = b;
            silentBlocks += frames > 0 ? 1 : 0;
        }
        std::fprintf (stdout, "Read probe: silent track-frames over the run=%lld (%.1f track-ms) in %d blocks, first at block %d\n",
                      (long long) total, 1000.0 * (double) total / sampleRate, silentBlocks, firstSilent);
    }
    engine->stop();
    std::fprintf (stdout, "Master peak over run: %.4f %s\n", masterPeak,
                  masterPeak <= 1.0e-6f ? "(SILENT - check playhead/regions; costs below undercount the live case)"
                                        : "");
    engine->printPerfTable();
    std::fprintf (stdout, "=== End of Session Perf ===\n");
    std::fflush (stdout);
    return true;
}

static bool runHeadlessSelfTest()
{
    // Heap-allocated so destruction order matches the GUI path: AudioEngine
    // first, then Session, before this function returns and DuskStudioApp::quit()
    // tears down the message loop.
    auto session = std::make_unique<Session>();
    auto engine  = std::make_unique<AudioEngine> (*session);

    // Poll for engine readiness instead of a fixed sleep. AudioEngine's
    // constructor calls initialiseWithDefaultDevices(16, 2) and adds itself
    // as an AudioDeviceCallback; the audio thread then fires
    // audioDeviceAboutToStart, which sets currentSampleRate to a non-zero
    // value as a side effect of preparing strip/aux/master state. So
    // sampleRate > 0 is the load-bearing readiness signal.
    //
    // 5-second timeout so a stuck-or-failing device-open can't hang the
    // headless test indefinitely (relevant on CI / slow boxes / contended
    // PipeWire setups). If we time out, we still proceed - the synthetic
    // tests don't strictly require a real device since they call
    // prepareForSelfTest() with their own SR/BS.
    constexpr int maxWaitMs       = 5000;
    constexpr int pollIntervalMs  = 10;
    int waited = 0;
    while (engine->getCurrentSampleRate() <= 0.0 && waited < maxWaitMs)
    {
        std::this_thread::sleep_for (std::chrono::milliseconds (pollIntervalMs));
        waited += pollIntervalMs;
    }
    if (engine->getCurrentSampleRate() <= 0.0)
        std::fprintf (stderr,
                      "[Dusk Studio/selftest] WARNING: audio engine not ready after %d ms - "
                      "synthetic tests will still run, backend tests may show degraded info\n",
                      maxWaitMs);

    AudioPipelineSelfTest test (*engine, engine->getDeviceManager(), *session);
    const auto report = test.runAll();
    std::fprintf (stdout, "%s\n", report.c_str());
    std::fflush (stdout);

    return report.find ("[FAIL]") == std::string::npos;
}

// Headless bounce regression harness: DUSKSTUDIO_BOUNCE_TEST=<plugin path>.
//
// Builds a two-track session with synthesised audio, loads the given plugin
// (.clap / .vst3 / .lv2, dispatched to the matching NATIVE host slot exactly as
// ChannelStrip does live) as an insert on track 0, then drives a full
// BounceEngine MasterMix render to a temp WAV THROUGH THE REAL ASYNC WORKER -
// start() spins the worker thread and the worker marshals its engine re-prepare
// back to the message thread via BounceEngine::runOnMessageThread. This harness
// must therefore keep the message loop pumping while it waits, which it does by
// polling from a dusk::Timer (fired by the app dispatch loop) rather than
// blocking - a blocking wait would deadlock the worker's callAsync marshalling.
//
// The u-he-Satin-native-CLAP crash lived precisely in that worker/message-thread
// interaction (plugin deactivate off the main thread tripped u-he's contract
// checker abort()). This path is the automated proof the fix holds.
//
// Also renders a FREEZE of the plugin track (second [PASS] line): freeze captures
// the strip's pre-fader tap, so nonzero freeze output proves the plugin actually
// processed through the native insert.
//
// Exits nonzero on any failure. Runs offline (device detached), and closes the
// audio device up front so no real hardware is held while it renders - safe to
// run on a machine that is actively making sound elsewhere.
//
// Usage:
//   DUSKSTUDIO_BOUNCE_TEST=/home/marc/.clap/u-he/Satin.64.clap ./DuskStudio
struct DuskStudioApp::BounceTest : private dusk::Timer
{
    BounceTest (DuskStudioApp& a, juce::String p)
        : app (a), pluginPath (std::move (p)) {}

    ~BounceTest() override { stopTimer(); }

    // Synchronous setup on the message thread. A setup failure ends the run
    // through finish() like any other terminal state, so the log always closes
    // with the RESULT line a scraper looks for.
    void begin()
    {
        std::fprintf (stdout, "=== Dusk Studio Headless Bounce Test ===\n");
        std::fprintf (stdout, "Plugin: %s\nSR=%.0f BS=%d\n\n", pluginPath.toRawUTF8(), sr, bs);
        std::fflush (stdout);

        tmpDir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                     .getChildFile ("duskstudio-bounce-test");
        tmpDir.createDirectory();
        const auto directory = std::filesystem::u8path (tmpDir.getFullPathName().toStdString());
        mixFile = directory / "mix.wav";
        freezeFile = directory / "freeze.wav";
        stemsBase = directory / "stems.wav";
        std::error_code ignored;
        std::filesystem::remove (mixFile, ignored);
        std::filesystem::remove (freezeFile, ignored);

        session = std::make_unique<Session>();
        engine  = std::make_unique<AudioEngine> (*session);

        // The engine ctor opened a real device + attached itself. Detach AND close
        // the device now so no hardware is held during the (potentially slow) native
        // plugin load + offline render on a machine in active use. The offline
        // render never needs a device; the bounce re-attaches at the end, harmless
        // against a closed device.
        engine->detachAudioCallback();
        engine->getDeviceManager().closeDevice();
        engine->prepareForSelfTest (sr, bs);

        if (! synthesiseContent())
        {
            exitCode = 1;
            finish();
            return;
        }

        if (! loadPluginByExtension())
        {
            // loadPluginByExtension already printed the [FAIL] line.
            exitCode = 1;
            finish();
            return;
        }

        std::fprintf (stdout, "[INFO] loaded %s insert on track 0: %s\n\n",
                      loadedFormat.toRawUTF8(), pluginPath.toRawUTF8());
        std::fflush (stdout);

        bounce = std::make_unique<BounceEngine> (*engine, *session);
        bounce->onFinished = [this] (bool ok, std::string err)
        {
            // Worker thread. Record + let the poll timer pick it up on the message
            // thread. masterDone is the release fence.
            masterOk  = ok;
            masterErr = err;
            masterDone.store (true, std::memory_order_release);
        };

        // Real async path: start() spins the worker; tail kept short for speed.
        if (! bounce->start (mixFile, sr, bs, 1.0, BounceEngine::Mode::MasterMix,
                             BounceEngine::Format::Wav))
        {
            std::fprintf (stdout, "[FAIL] MasterMix bounce start() returned false: %s\n",
                          bounce->getLastError().c_str());
            exitCode = 1;
            finish();
            return;
        }

        phase = Phase::WaitMaster;
        phaseStartMs = juce::Time::getMillisecondCounter();
        startTimer (25);
    }

private:
    // Two detuned sines with an amplitude envelope; a plausible recorded take.
    juce::File writeDemoWav (const juce::File& file, double fL, double fR)
    {
        const int numCh = 2;
        const int numFrames = (int) (sr * kContentSeconds);
        constexpr double kPi = 3.14159265358979323846;
        dusk::audio::PlanarBuffer buf;
        if (! buf.setSize (numCh, numFrames)) return {};
        for (int n = 0; n < numFrames; ++n)
        {
            const double t   = (double) n / sr;
            const double env = std::sin (kPi * (double) n / numFrames);
            buf.channel (0)[n] = (float) (env * 0.6 * std::sin (2.0 * kPi * fL * t));
            buf.channel (1)[n] = (float) (env * 0.6 * std::sin (2.0 * kPi * fR * t));
        }
        file.deleteFile();
        dusk::audio::WriteSpec spec;
        spec.sampleRate = sr;
        spec.numChannels = numCh;
        spec.bitsPerSample = 24;
        spec.format = dusk::audio::WriteSpec::Format::Wav;
        auto writer = dusk::audio::FileWriter::create (
            std::filesystem::u8path (file.getFullPathName().toStdString()), spec);
        const bool written = writer != nullptr && writer->write (buf.data(), numCh, numFrames);
        const bool flushed = writer != nullptr && writer->flush();
        writer.reset();
        if (! written || ! flushed)
        {
            file.deleteFile();
            return {};
        }
        return file;
    }

    bool synthesiseContent()
    {
        const std::int64_t lenSamples = (std::int64_t) (sr * kContentSeconds);
        auto makeRegion = [&] (const juce::File& f)
        {
            AudioRegion r;
            r.file            = f;
            r.timelineStart   = 0;
            r.lengthInSamples = lenSamples;
            r.numChannels     = 2;
            r.fadeInSamples   = (std::int64_t) (sr * 0.02);
            r.fadeOutSamples  = (std::int64_t) (sr * 0.05);
            return r;
        };
        const auto wav0 = writeDemoWav (tmpDir.getChildFile ("take0.wav"), 196.0, 198.0);
        const auto wav1 = writeDemoWav (tmpDir.getChildFile ("take1.wav"), 261.0, 264.0);
        if (wav0 == juce::File() || wav1 == juce::File())
        {
            std::fprintf (stdout, "[FAIL] could not write the demo takes into %s\n",
                          tmpDir.getFullPathName().toRawUTF8());
            return false;
        }

        session->track (0).name = "Plugin Trk";
        session->track (0).mode.store ((int) Track::Mode::Stereo, std::memory_order_relaxed);
        session->track (0).regions = { makeRegion (wav0) };

        session->track (1).name = "Dry Trk";
        session->track (1).mode.store ((int) Track::Mode::Stereo, std::memory_order_relaxed);
        session->track (1).regions = { makeRegion (wav1) };
        return true;
    }

    // Dispatch to the native host slot by file extension - exactly the ChannelStrip
    // path the live UI uses, and the path the bounce crash lived in. Prints a
    // [FAIL] line on failure. Falls back to a clear message when the format's
    // native host isn't compiled into this build.
    bool loadPluginByExtension()
    {
        const juce::File f (pluginPath);
        if (! f.exists())
        {
            std::fprintf (stdout, "[FAIL] plugin path does not exist: %s\n", pluginPath.toRawUTF8());
            return false;
        }

        auto& strip = engine->getChannelStrip (0);
        std::string err;
        bool ok = false;

        if (f.getFileName().endsWithIgnoreCase (".clap"))
        {
           #if DUSKSTUDIO_HAS_NATIVE_CLAP
            loadedFormat = "CLAP";
            ok = strip.loadNativeClap (f, err);
           #else
            std::fprintf (stdout, "[FAIL] .clap given but DUSKSTUDIO_HAS_NATIVE_CLAP is off\n");
            return false;
           #endif
        }
        else if (f.getFileName().endsWithIgnoreCase (".vst3"))
        {
           #if DUSKSTUDIO_HAS_NATIVE_VST3
            loadedFormat = "VST3";
            ok = strip.loadNativeVst3 (f, err);
           #else
            std::fprintf (stdout, "[FAIL] .vst3 given but DUSKSTUDIO_HAS_NATIVE_VST3 is off\n");
            return false;
           #endif
        }
        else if (f.getFileName().endsWithIgnoreCase (".lv2"))
        {
           #if DUSKSTUDIO_HAS_NATIVE_LV2
            loadedFormat = "LV2";
            ok = strip.loadNativeLv2 (f, err);
           #else
            std::fprintf (stdout, "[FAIL] .lv2 given but DUSKSTUDIO_HAS_NATIVE_LV2 is off\n");
            return false;
           #endif
        }
        else
        {
            std::fprintf (stdout, "[FAIL] unrecognised plugin extension: %s\n",
                          f.getFileName().toRawUTF8());
            return false;
        }

        if (! ok)
            std::fprintf (stdout, "[FAIL] native %s load failed: %s\n",
                          loadedFormat.toRawUTF8(), err.c_str());
        return ok;
    }

    // Read a rendered WAV back and report nonzero + finite. peakOut set to the
    // linear peak. Returns false with a printed [FAIL] reason on any problem.
    bool validateWav (const std::filesystem::path& file, const char* label, float& peakOut,
                      std::int64_t* lengthOut = nullptr)
    {
        peakOut = 0.0f;
        if (lengthOut != nullptr) *lengthOut = 0;
        std::error_code error;
        if (! std::filesystem::is_regular_file (file, error))
        {
            std::fprintf (stdout, "[FAIL] %s: output file not written: %s\n",
                          label, file.u8string().c_str());
            return false;
        }
        auto reader = dusk::audio::FileReader::open (file);
        const auto readerLength = reader != nullptr ? reader->info().numFrames : 0;
        const auto readerChannels = reader != nullptr ? reader->info().numChannels : 0;
        if (reader == nullptr)
        {
            std::fprintf (stdout, "[FAIL] %s: could not open output WAV for readback\n", label);
            return false;
        }
        if (lengthOut != nullptr) *lengthOut = readerLength;
        const int n = (int) readerLength;
        if (n <= 0)
        {
            std::fprintf (stdout, "[FAIL] %s: output WAV has zero samples\n", label);
            return false;
        }
        dusk::audio::PlanarBuffer buf;
        if (! buf.setSize (std::max (1, readerChannels), n))
        {
            std::fprintf (stdout, "[FAIL] %s: could not allocate the readback buffer\n", label);
            return false;
        }
        if (reader->read (buf.data(), buf.numChannels(), 0, n) != n)
        {
            std::fprintf (stdout, "[FAIL] %s: short read from output WAV\n", label);
            return false;
        }
        bool allFinite = true;
        float peak = 0.0f;
        for (int c = 0; c < buf.numChannels(); ++c)
        {
            const float* d = buf.channel (c);
            for (int i = 0; i < n; ++i)
            {
                if (! std::isfinite (d[i])) { allFinite = false; break; }
                peak = std::max (peak, std::abs (d[i]));
            }
            if (! allFinite) break;
        }
        peakOut = peak;
        if (! allFinite)
        {
            std::fprintf (stdout, "[FAIL] %s: output WAV contains non-finite samples\n", label);
            return false;
        }
        if (peak <= 1.0e-6f)
        {
            std::fprintf (stdout, "[FAIL] %s: output WAV is silent (peak=%.3e)\n", label, peak);
            return false;
        }
        return true;
    }

    // After the render restores the engine, drive one manual callback block and
    // confirm the engine still processes to finite output - proves the device
    // callback path came back to a working state post-bounce.
    bool driveOnePostBounceBlock()
    {
        constexpr int kIn = 16, kOut = 2;
        std::vector<std::vector<float>> in ((size_t) kIn, std::vector<float> ((size_t) bs, 0.0f));
        std::vector<const float*> inP ((size_t) kIn);
        for (int c = 0; c < kIn; ++c) inP[(size_t) c] = in[(size_t) c].data();
        std::vector<std::vector<float>> out ((size_t) kOut, std::vector<float> ((size_t) bs, 0.0f));
        std::vector<float*> outP ((size_t) kOut);
        for (int c = 0; c < kOut; ++c) outP[(size_t) c] = out[(size_t) c].data();

        duskstudio::device::CallbackContext ctx {};
        engine->audioDeviceIOCallback (inP.data(), kIn, outP.data(), kOut, bs, ctx);

        for (int c = 0; c < kOut; ++c)
            for (int i = 0; i < bs; ++i)
                if (! std::isfinite (out[(size_t) c][(size_t) i]))
                    return false;
        return true;
    }

    void timerCallback() override
    {
        const auto now = juce::Time::getMillisecondCounter();
        const bool timedOut = (now - phaseStartMs) > (juce::uint32) kTimeoutMs;

        switch (phase)
        {
            case Phase::WaitMaster:
            {
                if (masterDone.load (std::memory_order_acquire))
                {
                    float peak = 0.0f;
                    const bool wav = validateWav (mixFile, "MasterMix", peak);
                    const bool cb  = driveOnePostBounceBlock();
                    if (! cb)
                        std::fprintf (stdout, "[FAIL] MasterMix: engine produced non-finite output "
                                              "on the post-bounce callback\n");
                    const bool ok = masterOk && masterErr.empty() && wav && cb;
                    if (! masterOk || ! masterErr.empty())
                        std::fprintf (stdout, "[FAIL] MasterMix: worker reported ok=%d err=\"%s\"\n",
                                      (int) masterOk, masterErr.c_str());
                    if (ok)
                        std::fprintf (stdout,
                                      "[PASS] MasterMix render OK (peak=%.4f, engine reattached + "
                                      "processes finite)\n", peak);
                    else
                        exitCode = 1;
                    std::fflush (stdout);

                    freezeAttempts = 0;
                    phase = Phase::StartFreeze;
                    phaseStartMs = now;
                }
                else if (timedOut)
                {
                    std::fprintf (stdout, "[FAIL] MasterMix render did not finish within %d ms\n",
                                  kTimeoutMs);
                    exitCode = 1;
                    finish();
                }
                break;
            }

            case Phase::StartFreeze:
            {
                // Recreate the engine so the previous instance's dtor joins the
                // master worker before we touch onFinished: the worker sets
                // masterDone from inside that std::function and is still unwinding
                // out of it, so reassigning the target here would free it under the
                // worker's feet. A fresh instance also isn't rendering, so
                // startFreeze() starts on the first tick.
                bounce = std::make_unique<BounceEngine> (*engine, *session);
                bounce->onFinished = [this] (bool ok, std::string err)
                {
                    freezeOk  = ok;
                    freezeErr = err;
                    freezeDone.store (true, std::memory_order_release);
                };
                const std::int64_t freezeLen = (std::int64_t) (sr * 1.5);
                if (bounce->startFreeze (0, freezeFile, freezeLen, sr, bs))
                {
                    phase = Phase::WaitFreeze;
                    phaseStartMs = now;
                }
                else if (++freezeAttempts > 40)
                {
                    std::fprintf (stdout, "[FAIL] Freeze: startFreeze() would not start: %s\n",
                                  bounce->getLastError().c_str());
                    exitCode = 1;
                    finish();
                }
                break;
            }

            case Phase::WaitFreeze:
            {
                if (freezeDone.load (std::memory_order_acquire))
                {
                    float peak = 0.0f;
                    const bool wav = validateWav (freezeFile, "Freeze", peak);
                    const bool ok  = freezeOk && freezeErr.empty() && wav;
                    if (! freezeOk || ! freezeErr.empty())
                        std::fprintf (stdout, "[FAIL] Freeze: worker reported ok=%d err=\"%s\"\n",
                                      (int) freezeOk, freezeErr.c_str());
                    if (ok)
                        std::fprintf (stdout,
                                      "[PASS] Freeze render OK (peak=%.4f, plugin processed through "
                                      "the native insert)\n", peak);
                    else
                        exitCode = 1;
                    std::fflush (stdout);
                    phase = Phase::StartStems;
                    phaseStartMs = now;
                }
                else if (timedOut)
                {
                    std::fprintf (stdout, "[FAIL] Freeze render did not finish within %d ms\n",
                                  kTimeoutMs);
                    exitCode = 1;
                    finish();
                }
                break;
            }

            case Phase::StartStems:
            {
                // Route track 1 into bus 1 and send it to aux 1 so the single
                // pass has to produce every stem kind: two track stems, a bus
                // stem, and an aux stem. Master leg already ran, so mutating
                // the routing here can't disturb its output.
                session->track (1).strip.busAssign[0].store (true);
                session->track (1).strip.auxSendDb[0].store (0.0f);

                std::error_code ignored;
                for (const auto& tgt : BounceEngine::collectStemTargets (*session, stemsBase))
                    std::filesystem::remove (tgt.file, ignored);

                bounce = std::make_unique<BounceEngine> (*engine, *session);
                bounce->onFinished = [this] (bool ok, std::string err)
                {
                    stemsOk  = ok;
                    stemsErr = err;
                    stemsDone.store (true, std::memory_order_release);
                };
                if (bounce->start (stemsBase, sr, bs, 1.0, BounceEngine::Mode::Stems,
                                   BounceEngine::Format::Wav))
                {
                    phase = Phase::WaitStems;
                    phaseStartMs = now;
                }
                else if (++stemsAttempts > 40)
                {
                    std::fprintf (stdout, "[FAIL] Stems: start() would not start: %s\n",
                                  bounce->getLastError().c_str());
                    exitCode = 1;
                    finish();
                }
                break;
            }

            case Phase::WaitStems:
            {
                if (stemsDone.load (std::memory_order_acquire))
                {
                    bool ok = stemsOk && stemsErr.empty();
                    if (! ok)
                        std::fprintf (stdout, "[FAIL] Stems: worker reported ok=%d err=\"%s\"\n",
                                      (int) stemsOk, stemsErr.c_str());

                    const auto targets = BounceEngine::collectStemTargets (*session, stemsBase);
                    int trackStems = 0, busStems = 0, auxStems = 0;
                    for (const auto& tgt : targets)
                        switch (tgt.kind)
                        {
                            case BounceEngine::StemTarget::Kind::Track: ++trackStems; break;
                            case BounceEngine::StemTarget::Kind::Bus:   ++busStems;   break;
                            case BounceEngine::StemTarget::Kind::Aux:   ++auxStems;   break;
                            case BounceEngine::StemTarget::Kind::Mix:   break;
                        }
                    if (trackStems != 2 || busStems != 1 || auxStems != 1)
                    {
                        std::fprintf (stdout, "[FAIL] Stems: expected 2 track + 1 bus + 1 aux "
                                              "targets, got %d/%d/%d\n",
                                      trackStems, busStems, auxStems);
                        ok = false;
                    }

                    std::int64_t commonLen = -1;
                    for (const auto& tgt : targets)
                    {
                        float peak = 0.0f;
                        std::int64_t len = 0;
                        const auto filename = tgt.file.filename().u8string();
                        const auto label = "Stems: " + filename;
                        if (! validateWav (tgt.file, label.c_str(), peak, &len))
                        {
                            ok = false;
                            continue;
                        }
                        if (commonLen < 0) commonLen = len;
                        else if (len != commonLen)
                        {
                            std::fprintf (stdout, "[FAIL] Stems: %s length %lld != %lld - "
                                                  "set is not sample-aligned\n",
                                          filename.c_str(),
                                          (long long) len,
                                          (long long) commonLen);
                            ok = false;
                        }
                    }

                    if (ok)
                        std::fprintf (stdout,
                                      "[PASS] Stems single-pass render OK (%d files, equal length, "
                                      "all nonzero + finite)\n", (int) targets.size());
                    else
                        exitCode = 1;
                    std::fflush (stdout);
                    finish();
                }
                else if (timedOut)
                {
                    std::fprintf (stdout, "[FAIL] Stems render did not finish within %d ms\n",
                                  kTimeoutMs);
                    exitCode = 1;
                    finish();
                }
                break;
            }

            case Phase::Done:
                break;
        }
    }

    void finish()
    {
        stopTimer();
        phase = Phase::Done;
        std::fprintf (stdout, "\n%s\n", exitCode == 0 ? "RESULT: ALL PASS" : "RESULT: FAIL");
        std::fprintf (stdout, "=== End of Bounce Test ===\n");
        std::fflush (stdout);

        // Tear the bounce down before the engine/session (worker joined in its dtor).
        bounce.reset();
        app.setApplicationReturnValue (exitCode);
        app.quit();
    }

    static constexpr double kContentSeconds = 2.0;
    static constexpr int    kTimeoutMs = 60000;

    enum class Phase { WaitMaster, StartFreeze, WaitFreeze, StartStems, WaitStems, Done };

    DuskStudioApp& app;
    juce::String   pluginPath;
    juce::String   loadedFormat;

    std::unique_ptr<Session>      session;
    std::unique_ptr<AudioEngine>  engine;
    std::unique_ptr<BounceEngine> bounce;

    juce::File tmpDir;
    std::filesystem::path mixFile, freezeFile, stemsBase;
    double sr = 48000.0;
    int    bs = 1024;

    Phase        phase = Phase::WaitMaster;
    juce::uint32 phaseStartMs = 0;
    int          freezeAttempts = 0;
    int          stemsAttempts = 0;
    int          exitCode = 0;

    std::atomic<bool> masterDone { false };
    std::atomic<bool> freezeDone { false };
    std::atomic<bool> stemsDone  { false };
    bool masterOk = false, freezeOk = false, stemsOk = false;
    std::string  masterErr, freezeErr, stemsErr;
};

// Resolve a session path passed on the command line / by the file manager.
// Prefer a token that clearly names a session (session.json, a directory holding
// one, or any .json file); otherwise fall back to the first existing token so a
// bare path still works. Relative paths resolve against the working directory;
// quoted paths (spaces) survive.
static juce::File sessionPathFromCommandLine (const juce::String& commandLine)
{
    juce::File firstExisting;
    for (const auto& tok : juce::StringArray::fromTokens (commandLine, true))
    {
        const auto t = tok.unquoted();
        if (t.isEmpty() || t.startsWithChar ('-')) continue;
        const juce::File f = juce::File::isAbsolutePath (t)
                               ? juce::File (t)
                               : juce::File::getCurrentWorkingDirectory().getChildFile (t);
        if (! f.exists()) continue;
        if (f.getFileName() == "session.json"
            || (f.isDirectory() && f.getChildFile ("session.json").existsAsFile())
            || f.hasFileExtension ("json"))
            return f;
        if (firstExisting == juce::File())
            firstExisting = f;
    }
    return firstExisting;
}

#if DUSKSTUDIO_HAS_NATIVE_LV2
struct DuskStudioApp::Lv2EditorTest
{
    duskstudio::lv2::NativeLv2Slot slot;
    std::unique_ptr<juce::DocumentWindow> window;   // declared last -> destroyed first
};
#endif

#if DUSKSTUDIO_HAS_NATIVE_VST3
struct DuskStudioApp::Vst3EditorTest
{
    duskstudio::vst3::Vst3Bundle bundle;            // backs the instance's vtables
    duskstudio::vst3::Vst3Instance instance;
    std::unique_ptr<juce::DocumentWindow> window;   // declared last -> destroyed first
};
#endif

void DuskStudioApp::initialise (const juce::String& commandLine)
{
    auto activationToken = takeLaunchActivationToken();
    // --version: print app + JUCE versions + platform string and exit
    // cleanly. Used by Patreon support flows (paste the output of
    // `Dusk Studio --version` into the support DM) and by the Linux CI smoke
    // launch (verifies the binary actually links + starts headless).
    // Check BEFORE any audio init so the path works on machines with
    // no audio device. Tokenize commandLine - substring match would
    // false-trip on session paths containing "--version" (e.g.
    // ~/Sessions/test--version-bug/session.json).
    const auto cliTokens = juce::StringArray::fromTokens (commandLine, true);
    if (cliTokens.contains ("--version") || cliTokens.contains ("-v"))
    {
        std::fprintf (stdout, "Dusk Studio %s\nJUCE %s\nPlatform: %s\n",
                      JUCE_APPLICATION_VERSION_STRING,
                      juce::SystemStats::getJUCEVersion().toRawUTF8(),
                      juce::SystemStats::getOperatingSystemName().toRawUTF8());
        std::fflush (stdout);
        quit();
        return;
    }

   #if JUCE_LINUX
    primeRealtimeAudio();
   #endif

    // The scenario suite steps through its selection on the message loop (a
    // scenario may defer and finish from a timer), so it cannot run and wait
    // here. start() kicks the chain off and we RETURN; the runner sets the
    // return value + quits when the last scenario reports.
    //
    // Checked before the self-test: the shared private-Xvfb helper always sets
    // DUSKSTUDIO_RUN_SELFTEST, so a caller naming scenarios through it has to
    // win over the blanket run.
    const char* const scenarioSpec = std::getenv ("DUSKSTUDIO_RUN_SCENARIOS");
    // A gui selection needs the main window, so the launch continues and
    // MainComponent's own hook starts that runner once the window is up. All it
    // lacks from here is the way out of the process.
    const bool guiScenarioRun = scenarioSpec != nullptr && *scenarioSpec
                             && std::strncmp (scenarioSpec, "gui", 3) == 0;

    if (scenarioSpec != nullptr && *scenarioSpec)
    {
        if (guiScenarioRun)
        {
            scenario::guiSuiteExit() = [this] (int exitCode)
            { setApplicationReturnValue (exitCode); quit(); };
        }
        else
        {
            scenarioRunner = std::make_unique<scenario::SuiteRunner> (
                std::string (scenarioSpec),
                [this] (int exitCode) { setApplicationReturnValue (exitCode); quit(); });
            scenarioRunner->start();
            return;
        }
    }

    if (! guiScenarioRun && envFlagSet ("DUSKSTUDIO_RUN_SELFTEST"))
    {
        setApplicationReturnValue (runHeadlessSelfTest() ? 0 : 1);
        quit();
        return;
    }

    if (const char* path = std::getenv ("DUSKSTUDIO_INSTRUMENT_TEST"); path != nullptr && *path)
    {
        setApplicationReturnValue (runHeadlessInstrumentTest (juce::String (path)) ? 0 : 1);
        quit();
        return;
    }

    if (const char* path = std::getenv ("DUSKSTUDIO_PIPELINE_TEST"); path != nullptr && *path)
    {
        setApplicationReturnValue (runHeadlessPipelineTest (juce::String (path)) ? 0 : 1);
        quit();
        return;
    }

    // DUSKSTUDIO_BOUNCE_TEST renders through the REAL async worker, whose engine
    // re-prepare marshals back to this (message) thread - so it can't run + wait
    // synchronously here. begin() sets everything up and starts a poll timer, then
    // we RETURN and let the app dispatch loop pump the worker's marshalling. The
    // harness sets the return value + quits itself when both renders finish.
    if (const char* path = std::getenv ("DUSKSTUDIO_BOUNCE_TEST"); path != nullptr && *path)
    {
        bounceTest = std::make_unique<BounceTest> (*this, juce::String (path));
        bounceTest->begin();
        return;
    }

    if (const char* path = std::getenv ("DUSKSTUDIO_PERF_SESSION"); path != nullptr && *path)
    {
        setApplicationReturnValue (runHeadlessSessionPerf (juce::String (path)) ? 0 : 1);
        quit();
        return;
    }

    // DUSKSTUDIO_CLAP_EDITOR_TEST=/path/to.clap - standalone live-verification of
    // the native CLAP editor embed (no engine, no main window). Opens the plugin's
    // embedded-X11 editor through our own host in a plain window. Close it to quit.
    // Linux-only (the native CLAP host + X11 embed).
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (const char* path = std::getenv ("DUSKSTUDIO_CLAP_EDITOR_TEST"); path != nullptr && *path)
    {
        if (! displayUsableOrExplain (true)) { setApplicationReturnValue (1); quit(); return; }
        duskstudio::platform::preferX11ForNextNativeWindow();   // editor host needs an X11 peer
        auto comp = std::make_unique<duskstudio::ClapPluginEditorComponent>();
        juce::String err;
        if (! comp->load (juce::File (juce::String (path)), err))
        {
            std::fprintf (stderr, "[clap editor test] load failed: %s\n", err.toRawUTF8());
            setApplicationReturnValue (1);
            quit();
            return;
        }
        const int w = std::max (200, comp->getWidth());
        const int h = std::max (200, comp->getHeight());
        // Plain juce::DocumentWindow's title-bar close button is a no-op; this dev
        // harness is "close the window to quit", so route it through systemRequestedQuit.
        struct TestWindow final : juce::DocumentWindow
        {
            using juce::DocumentWindow::DocumentWindow;
            void closeButtonPressed() override
            { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
        };
        clapEditorTestWindow = std::make_unique<TestWindow> (
            "Dusk - CLAP editor test", juce::Colours::black, juce::DocumentWindow::allButtons);
        clapEditorTestWindow->setUsingNativeTitleBar (true);
        clapEditorTestWindow->setContentOwned (comp.release(), true);
        clapEditorTestWindow->centreWithSize (w, h);
        clapEditorTestWindow->setVisible (true);   // creates the peer -> consumes the X11 latch
        duskstudio::platform::clearPreferX11ForNativeWindow();
        return;   // standalone - skip the normal engine + main-window startup
    }
#endif // DUSKSTUDIO_HAS_NATIVE_CLAP

    // DUSKSTUDIO_LV2_EDITOR_TEST=/path/to.lv2 - same standalone live-verification
    // for the native LV2 (suil) editor embed. Close the window to quit.
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (const char* path = std::getenv ("DUSKSTUDIO_LV2_EDITOR_TEST"); path != nullptr && *path)
    {
        if (! displayUsableOrExplain (true)) { setApplicationReturnValue (1); quit(); return; }
        duskstudio::platform::preferX11ForNextNativeWindow();   // editor host needs an X11 peer
        lv2EditorTest = std::make_unique<Lv2EditorTest>();
        std::string err;
        if (! lv2EditorTest->slot.load (std::filesystem::u8path (path), 48000.0, 1024, err))
        {
            std::fprintf (stderr, "[lv2 editor test] load failed: %s\n", err.c_str());
            setApplicationReturnValue (1);
            quit();
            return;
        }
        auto comp = std::make_unique<duskstudio::Lv2PluginEditorComponent>();
        juce::String jerr;
        auto* inst = lv2EditorTest->slot.getInstance();
        if (inst == nullptr || ! comp->attach (*inst, jerr))
        {
            std::fprintf (stderr, "[lv2 editor test] attach failed: %s\n", jerr.toRawUTF8());
            setApplicationReturnValue (1);
            quit();
            return;
        }
        const int w = std::max (200, comp->getWidth());
        const int h = std::max (200, comp->getHeight());
        struct TestWindow final : juce::DocumentWindow
        {
            using juce::DocumentWindow::DocumentWindow;
            void closeButtonPressed() override
            { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
        };
        lv2EditorTest->window = std::make_unique<TestWindow> (
            "Dusk - LV2 editor test", juce::Colours::black, juce::DocumentWindow::allButtons);
        lv2EditorTest->window->setUsingNativeTitleBar (true);
        lv2EditorTest->window->setContentOwned (comp.release(), true);
        lv2EditorTest->window->centreWithSize (w, h);
        lv2EditorTest->window->setVisible (true);   // creates the peer -> consumes the X11 latch
        duskstudio::platform::clearPreferX11ForNativeWindow();
        return;
    }
#endif // DUSKSTUDIO_HAS_NATIVE_LV2

    // DUSKSTUDIO_VST3_EDITOR_TEST=/path/to.vst3 - same standalone live-verification
    // for the native VST3 (IPlugView) editor embed. Close the window to quit.
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (const char* path = std::getenv ("DUSKSTUDIO_VST3_EDITOR_TEST"); path != nullptr && *path)
    {
        if (! displayUsableOrExplain (true)) { setApplicationReturnValue (1); quit(); return; }
        duskstudio::platform::preferX11ForNextNativeWindow();   // editor host needs an X11 peer
        vst3EditorTest = std::make_unique<Vst3EditorTest>();
        std::string err;
        if (! vst3EditorTest->bundle.load (path, err))
        {
            std::fprintf (stderr, "[vst3 editor test] load failed: %s\n", err.c_str());
            setApplicationReturnValue (1);
            quit();
            return;
        }
        std::string classId;
        for (const auto& d : vst3EditorTest->bundle.plugins())
            if (! d.isInstrument) { classId = d.id; break; }
        if (classId.empty()
            || ! vst3EditorTest->instance.create (vst3EditorTest->bundle, classId, err)
            || ! vst3EditorTest->instance.activate (48000.0, 1024, err))
        {
            std::fprintf (stderr, "[vst3 editor test] create failed: %s\n",
                          classId.empty() ? "no effect class in module" : err.c_str());
            setApplicationReturnValue (1);
            quit();
            return;
        }
        auto comp = std::make_unique<duskstudio::Vst3PluginEditorComponent>();
        juce::String jerr;
        if (! comp->attach (vst3EditorTest->instance, jerr))
        {
            std::fprintf (stderr, "[vst3 editor test] attach failed: %s\n", jerr.toRawUTF8());
            setApplicationReturnValue (1);
            quit();
            return;
        }
        const int w = std::max (200, comp->getWidth());
        const int h = std::max (200, comp->getHeight());
        struct TestWindow final : juce::DocumentWindow
        {
            using juce::DocumentWindow::DocumentWindow;
            void closeButtonPressed() override
            { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
        };
        vst3EditorTest->window = std::make_unique<TestWindow> (
            "Dusk - VST3 editor test", juce::Colours::black, juce::DocumentWindow::allButtons);
        vst3EditorTest->window->setUsingNativeTitleBar (true);
        vst3EditorTest->window->setContentOwned (comp.release(), true);
        vst3EditorTest->window->centreWithSize (w, h);
        vst3EditorTest->window->setVisible (true);   // creates the peer -> consumes the X11 latch
        duskstudio::platform::clearPreferX11ForNativeWindow();
        return;
    }
#endif // DUSKSTUDIO_HAS_NATIVE_VST3

    // DUSKSTUDIO_REPLACE_TEST=A.vst3:B.vst3 - exercises the Replace plugin...
    // swap pattern under live processing. Loads A, runs audio, swaps to
    // B mid-stream via loadFromDescriptor, runs more audio. Mirrors the
    // user's GUI flow: right-click slot button -> Replace plugin -> pick
    // a different plugin. The colon-separated form lets us test ACROSS
    // distinct plugins, which is the actual crashing case (a single
    // plugin reload doesn't reproduce the same destructor-race surface).
    if (const char* path = std::getenv ("DUSKSTUDIO_REPLACE_TEST"); path != nullptr && *path)
    {
        constexpr double sampleRate = 48000.0;
        constexpr int    blockSize  = 256;

        auto session = std::make_unique<Session>();
        auto engine  = std::make_unique<AudioEngine> (*session);
        // This path drives the callback manually below, so detach the real
        // device before prepareForSelfTest mutates DSP state (matches
        // runHeadlessPipelineTest / runHeadlessSessionPerf).
        engine->detachAudioCallback();
        engine->prepareForSelfTest (sampleRate, blockSize);
        session->track (0).mode.store ((int) Track::Mode::Midi, std::memory_order_relaxed);

        const juce::String pathStr (path);
        const auto colon = pathStr.indexOfChar (':');
        const juce::String pathA = colon > 0 ? pathStr.substring (0, colon)  : pathStr;
        const juce::String pathB = colon > 0 ? pathStr.substring (colon + 1) : pathStr;

        auto& slot = engine->getStrip (0).getPluginSlot();
        juce::String err;
        std::fprintf (stdout, "[Replace] Loading A: %s\n", pathA.toRawUTF8());
        if (! slot.loadFromFile (juce::File (pathA), err))
        {
            std::fprintf (stderr, "FAIL: initial load: %s\n", err.toRawUTF8());
            setApplicationReturnValue (1);
            quit();
            return;
        }

        // Build a description for plugin B by scanning its file via the
        // PluginManager so it's resolved through the same path the GUI
        // picker uses (cached descriptors).
        PluginDescriptor descB;
        {
            auto& mgr = engine->getPluginManager();
            juce::String scanErr;
            auto probe = mgr.createPluginInstance (juce::File (pathB), sampleRate,
                                                     blockSize, scanErr);
            if (probe != nullptr) descB = mgr.descriptorForInstance (*probe);
            else
            {
                std::fprintf (stderr, "FAIL: scan B: %s\n", scanErr.toRawUTF8());
                setApplicationReturnValue (1);
                quit();
                return;
            }
            // probe goes out of scope - releases its instance immediately.
        }
        std::fprintf (stdout, "[Replace] B = \"%s\"\n", descB.name.c_str());

        // I/O buffers
        std::vector<std::vector<float>> inputs (2, std::vector<float> (blockSize, 0.0f));
        std::vector<const float*> inputPtrs { inputs[0].data(), inputs[1].data() };
        std::vector<std::vector<float>> outputs (2, std::vector<float> (blockSize, 0.0f));
        std::vector<float*> outputPtrs { outputs[0].data(), outputs[1].data() };
        duskstudio::device::CallbackContext ctx {};

        // Drive audio callbacks, then loadFromDescriptor with plugin B
        // mid-stream to swap. The previousInstance keep-alive in
        // PluginSlot defers A's destructor until the NEXT swap; an
        // immediate Diva->MininnDrum->ThirdPlugin sequence would
        // therefore destroy Diva from the message thread DURING the
        // third swap. Run extra blocks after each swap so the audio
        // thread has many chances to dereference a stale pointer.
        bool swapsOk = true;
        for (int b = 0; b < 200; ++b)
        {
            engine->audioDeviceIOCallback (
                inputPtrs.data(), 2, outputPtrs.data(), 2, blockSize, ctx);
            if (b == 50)
            {
                std::fprintf (stdout, "[Replace] swap A -> B...\n");
                if (! slot.loadFromDescriptor (descB, err))
                {
                    std::fprintf (stderr, "FAIL: swap A->B: %s\n", err.toRawUTF8());
                    swapsOk = false;
                }
            }
            if (b == 120)
            {
                std::fprintf (stdout, "[Replace] swap B -> A (forces A's prev destructor in PluginSlot)...\n");
                PluginDescriptor descA;
                // Re-resolve A via the manager so we have a clean desc.
                auto& mgr = engine->getPluginManager();
                juce::String scanErr;
                auto probe = mgr.createPluginInstance (juce::File (pathA),
                                                          sampleRate, blockSize, scanErr);
                if (probe == nullptr)
                {
                    err = scanErr;
                    std::fprintf (stderr, "FAIL: swap B->A re-resolve: %s\n",
                                  err.toRawUTF8());
                    swapsOk = false;
                }
                else
                {
                    descA = mgr.descriptorForInstance (*probe);
                    probe.reset();
                    if (! slot.loadFromDescriptor (descA, err))
                    {
                        std::fprintf (stderr, "FAIL: swap B->A: %s\n",
                                      err.toRawUTF8());
                        swapsOk = false;
                    }
                }
            }
        }
        std::fprintf (stdout, "[Replace] survived 200 blocks across two swaps.\n");
        setApplicationReturnValue (swapsOk ? 0 : 1);
        quit();
        return;
    }

   #if DUSKSTUDIO_HAS_OOP_PLUGINS
    // Both harnesses launch the sibling child. Resolve it under the name the
    // loader uses, and report a child that is not there: handing the connect a
    // path that cannot be spawned leaves the harness waiting with no output.
    const auto resolveIpcHostChild = []
    {
        const auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
        const auto host = exe.getSiblingFile (pluginHostExecutableName());
        if (! host.existsAsFile())
        {
            std::fprintf (stderr, "FAIL: no %s next to the app; build it first\n",
                          pluginHostExecutableName());
            std::fflush (stderr);
        }
        return host;
    };

    if (envFlagSet ("DUSKSTUDIO_RUN_IPC_SELFTEST"))
    {
        // Out-of-process plugin hosting Phase 1 acceptance gate.
        // Validates the shm + futex round-trip against the
        // dusk-studio-plugin-host stub binary (which lives next to Dusk Studio in
        // the build output).
        const auto host = resolveIpcHostChild();
        if (! host.existsAsFile())
        {
            setApplicationReturnValue (1);
            quit();
            return;
        }
        const auto rc = duskstudio::ipc::runIpcSelfTest (host.getFullPathName().toStdString());
        std::fflush (stdout);
        setApplicationReturnValue (rc);
        quit();
        return;
    }

    // Phase 2 acceptance gate. Pass DUSKSTUDIO_IPC_HOST_TEST=/path/to/plugin.vst3
    // (or .lv2) and Dusk Studio launches dusk-studio-plugin-host in --ipc-host mode,
    // loads the plugin, runs 1000 stereo blocks, asserts the signal was
    // modified. Use a real-world plugin like Multi-Q.vst3 to validate the
    // entire JUCE plugin loading + processBlock path through the IPC.
    if (const char* path = std::getenv ("DUSKSTUDIO_IPC_HOST_TEST"); path != nullptr && *path)
    {
        const auto host = resolveIpcHostChild();
        if (! host.existsAsFile())
        {
            setApplicationReturnValue (1);
            quit();
            return;
        }
        const auto rc = duskstudio::ipc::runIpcHostTest (
            host.getFullPathName().toStdString(), std::string (path));
        std::fflush (stdout);
        setApplicationReturnValue (rc);
        quit();
        return;
    }
   #endif

    if (envFlagSet ("DUSKSTUDIO_RUN_TONE_TEST"))
    {
        runHeadlessToneTest();
        quit();
        return;
    }

   #if defined(__linux__)
    if (envFlagSet ("DUSKSTUDIO_RUN_ALSA_PERF"))
    {
        // Tier 1 ALSA backend perf test. Drives the backend directly (no
        // AudioDeviceManager involvement, no engine), output-only, silent.
        // Configurable via env vars - device picks default of hw:0,0 if
        // none set.
        duskstudio::AlsaPerformanceTest::Options opts;
        if (const auto* v = std::getenv ("DUSKSTUDIO_ALSA_PERF_DEVICE"))      opts.deviceId      = v;
        if (const auto* v = std::getenv ("DUSKSTUDIO_ALSA_PERF_RATE"))        opts.sampleRate    = (unsigned int) dusk::text::getIntValue (v);
        if (const auto* v = std::getenv ("DUSKSTUDIO_ALSA_PERF_DURATION_MS")) opts.durationMs    = dusk::text::getIntValue (v);
        if (const auto* v = std::getenv ("DUSKSTUDIO_ALSA_PERF_LOAD_US"))     opts.fakeDspLoadUs = dusk::text::getIntValue (v);
        if (const auto* v = std::getenv ("DUSKSTUDIO_ALSA_PERF_LOOPBACK"))    opts.runLoopback   = dusk::text::getIntValue (v) != 0;

        // Tier 2: comma-separated list, e.g. "44100,48000,96000". Empty
        // (or unset) keeps the single-rate Tier 1 behaviour.
        if (const auto* v = std::getenv ("DUSKSTUDIO_ALSA_PERF_RATES"))
        {
            for (const auto& t : dusk::text::split (v, ','))
            {
                const int rate = dusk::text::getIntValue (dusk::text::trim (t));
                if (rate > 0) opts.sampleRates.push_back ((unsigned int) rate);
            }
        }

        const auto report = duskstudio::AlsaPerformanceTest::runAll (opts);
        std::fprintf (stdout, "%s\n", report.c_str());
        std::fflush (stdout);

        quit();
        return;
    }
   #endif

    if (envFlagSet ("DUSKSTUDIO_RUN_PERF_TEST"))
    {
        // Headless engine-CPU benchmark. Builds a Session+AudioEngine the
        // same way the GUI path does, then drives many callbacks directly
        // and reports per-callback wall-clock vs. buffer budget across a
        // matrix of (sample rate, buffer size, channel load) configs.
        auto session = std::make_unique<Session>();
        auto engine  = std::make_unique<AudioEngine> (*session);

        // Wait briefly for device init so engine's DSP graph is warm.
        for (int waited = 0;
             engine->getCurrentSampleRate() <= 0.0 && waited < 5000;
             waited += 10)
            juce::Thread::sleep (10);

        AudioPipelineSelfTest test (*engine, engine->getDeviceManager(), *session);
        const auto report = test.runPerfSuite();
        std::fprintf (stdout, "%s\n", report.c_str());
        std::fflush (stdout);

        if (const char* jsonPath = std::getenv ("DUSKSTUDIO_PERF_JSON"); jsonPath != nullptr && *jsonPath != 0)
        {
            std::error_code error;
            if (! dusk::fs::writeStringToFile (jsonPath, test.perfRowsJson(), &error))
            {
                std::fprintf (stderr, "[Dusk Studio/Perf] cannot write %s: %s\n",
                              jsonPath, error.message().c_str());
                setApplicationReturnValue (1);
            }
        }

        quit();
        return;
    }

    // Preflight the windowing system before touching anything that opens
    // a native window (Desktop display enumeration, the main window). Dusk
    // Studio's Linux UI is X11-only - the main window and every plugin-
    // editor peer are X11 surfaces, reached via XWayland on a Wayland
    // session - so a pure-Wayland session with XWayland disabled (sway
    // without `xwayland enable`, niri/labwc without an XWayland satellite)
    // has no display we can open. Without this guard JUCE null-derefs deep
    // inside window creation and the process core-dumps with no usable
    // message. All headless env-gate paths above have already returned, so
    // this is only reached by a real GUI launch.
    if (! displayUsableOrExplain())
    {
        setApplicationReturnValue (1);
        quit();
        return;
    }

    // One instance per Linux user + display, or per macOS/Windows user. The
    // desktop entry and session MIME handler both pass a path, so opening a
    // session from a file manager
    // launches the binary again; without this it would be a second engine
    // contending for the device and a second autosave loop writing the same
    // session directory. A launch that finds an instance already running
    // hands the session over and exits. Placed
    // after every headless env-gate above so self-test / bounce / perf runs
    // never take part in the handshake, and a GUI scenario run skips it: handed
    // to an instance already running, it would exit 0 having run nothing.
    //
    // What travels is the resolved path, not the raw tokens: the
    // running instance would resolve a relative one against its own working
    // directory rather than the launching shell's, so `cd ~/Sessions &&
    // DuskStudio mysong/session.json` would quietly open nothing.
    const auto handoffPath = sessionPathFromCommandLine (commandLine).getFullPathName();
    const auto handoff = LaunchRequest { handoffPath.toStdString(), activationToken }.encodeForHandoff();
    if (! handoff)
    {
        std::fputs ("Dusk Studio: the launch request is invalid or too large.\n", stderr);
        setApplicationReturnValue (1);
        quit();
        return;
    }
    if (! guiScenarioRun
        && ! single_instance::acquire (*handoff, [this] (std::string payload)
        {
            handleLaunchRequest (LaunchRequest::receive (payload, [] (std::string_view legacy)
            {
                return sessionPathFromCommandLine (std::string (legacy)).getFullPathName().toStdString();
            }));
        }))
    {
        quit();
        return;
    }

    // Install crash handler + application log AFTER every selftest env-gate
    // above has had its chance to quit. Self-test paths don't want
    // stray daily log files littering the user's data dir (or CI
    // runner $HOME). Normal-user launches fall through to here, so the
    // crash report path is established before the main window opens
    // and before any plugin scan / audio device init can fault.
    duskstudio::crash_handler::install (JUCE_APPLICATION_VERSION_STRING);

    // User UI-scale override. JUCE composes this with each display's own
    // OS-reported DPI scale, so 1.0 here means "let the OS decide" and
    // anything else is the user's manual zoom. Applied BEFORE creating
    // the main window so its initial layout uses the right metrics.
    // Capture output must be reproducible across developer machines and must
    // exercise the documented 100% layout breakpoints, regardless of the
    // per-machine UI zoom stored in app-config.properties.
    const bool capturingScreenshots = std::getenv ("DUSKSTUDIO_CAPTURE_DIR") != nullptr;
    juce::Desktop::getInstance().setGlobalScaleFactor (
        capturingScreenshots ? 1.0f : appconfig::getUiScaleOverride());

   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The saved Appearance, before the first native panel draws.
    imgui::setLightTintRgb (appconfig::getLightTintRgb (imgui::kDefaultLightTint));
    imgui::setLightAppearance (appconfig::getAppearance() == appconfig::Appearance::light);
   #endif

    mainWindow = std::make_unique<MainWindow> (getApplicationName(), std::move (activationToken));

    // A desktop logout, a `systemctl --user stop`, or any supervisor asks for
    // an exit with SIGTERM. Without a handler the process dies where it stands:
    // no unsaved-changes prompt, plugin editors torn down after the instances
    // they belong to, sandbox children left to the reaper.
    quitSignalHandler = std::make_unique<dusk::QuitSignalHandler> (
        [this] { systemRequestedQuit(); });

    // Open a session passed on the command line (file-manager "open with",
    // `DuskStudio path/to/session.json`, or a session directory). Deferred so
    // it runs after MainComponent's own startup (recovery prompt / scan) has
    // settled, then loads the requested session over it.
    if (const auto sessionPath = sessionPathFromCommandLine (commandLine);
        sessionPath != juce::File())
    {
        juce::Component::SafePointer<MainWindow> safeWin (mainWindow.get());
        dusk::callAsync ([safeWin, sessionPath]
        {
            if (safeWin == nullptr) return;
            if (auto* main = dynamic_cast<MainComponent*> (safeWin->getContentComponent()))
                main->openSessionPath (sessionPath);
        });
    }

    // The notepad is reached from a toolbar button, which a remote test box
    // can only hit by coordinate - and a misplaced click silently exercises a
    // neighbouring control instead. The delay clears MainComponent's own
    // startup, the session picker included.
    if (envFlagSet ("DUSKSTUDIO_OPEN_NOTEPAD"))
    {
        juce::Component::SafePointer<MainWindow> safeWin (mainWindow.get());
        dusk::Timer::callAfterDelay (4000, [safeWin]
        {
            if (safeWin == nullptr) return;
            if (auto* main = dynamic_cast<MainComponent*> (safeWin->getContentComponent()))
                main->toggleNotepad();
        });
    }
}

void DuskStudioApp::shutdown()
{
    quitSignalHandler.reset();

    // Stop the single-instance listener first: a handoff arriving mid-teardown
    // would target a window that is about to go away.
    single_instance::release();

    // Persist window geometry before tearing down the window. Reading
    // getWindowStateAsString() AFTER mainWindow.reset() would crash; doing
    // it here captures the last visible position/size and current fullscreen
    // flag. MainWindow intentionally ignores that flag on the next launch.
    if (mainWindow != nullptr)
        WindowState::save (mainWindow->getWindowStateAsString());

    // Anything registered as a change listener on `AudioEngine::deviceManager`
    // has to come off BEFORE mainWindow is destroyed. If it does not,
    // `mainWindow.reset()` destroys MainComponent -> AudioEngine -> the device
    // manager, then ScopedJuceInitialiser_GUI's destructor (which runs AFTER us,
    // in JUCEApplicationBase::main) destroys ModalComponentManager, which finally
    // destroys the dialog - its destructor calls removeChangeListener on the
    // freed device manager -> SIGSEGV.
    //
    // MainComponent's destructor is where that happens: it frees every modal
    // body in place and takes the native settings window down, so each listener
    // comes off while the device manager is still alive.
    // cancelAllModalComponents() here is unhelpful - it only marks dialogs
    // inactive and queues an async delete that never fires before main()
    // returns.

    // Bypass plugin destruction on the way out. Some Linux plugins
    // (notably u-he Diva) have buggy destructors that fail with
    // pure-virtual-method-called during their shutdown sequence,
    // aborting the process and leaving a coredump. Releasing the
    // unique_ptrs without destroying the underlying instances skips
    // the broken destructors entirely; the OS reclaims the memory
    // when the process exits a moment later. The plugins'
    // IPluginBase::terminate() hook does NOT run in this path - if a
    // plugin saves state in terminate (Diva writes its midiAssignFile
    // there), that state is the version from the previous successful
    // load. Acceptable trade-off for a clean exit code + no coredump.
    if (mainWindow != nullptr)
        if (auto* main = dynamic_cast<MainComponent*> (mainWindow->getContentComponent()))
            main->leakAllPluginInstancesForShutdown();

    mainWindow.reset();
    clapEditorTestWindow.reset();   // dev CLAP-editor test path: release its component deterministically
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2EditorTest.reset();          // dev LV2-editor test path: window first, then its slot
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3EditorTest.reset();         // dev VST3-editor test path: window first, then instance/bundle
#endif
    bounceTest.reset();             // headless bounce harness: worker joined, then engine/session
    scenarioRunner.reset();

    // Detach the logger after UI and engine teardown. Its storage is retained
    // for any logging calls still in progress.
    duskstudio::crash_handler::uninstall();
}

void DuskStudioApp::systemRequestedQuit()
{
    // Three callers: the desktop session's logout, a termination signal, and
    // phase 7 of the staged shutdown itself. The first two have to run the
    // same sequence the titlebar X does, unsaved-changes prompt included. The
    // third is that sequence asking to finish, so it must not re-enter it.
    if (mainWindow != nullptr)
        if (auto* main = dynamic_cast<MainComponent*> (mainWindow->getContentComponent()))
            if (! main->isShuttingDown())
            {
                main->requestQuit();
                return;
            }

    quit();
}

void DuskStudioApp::anotherInstanceStarted (const juce::String& commandLine)
{
    handleLaunchRequest ({ sessionPathFromCommandLine (commandLine).getFullPathName().toStdString(), {} });
}

void DuskStudioApp::handleLaunchRequest (LaunchRequest request)
{
    if (mainWindow == nullptr) return;
    mainWindow->activateFromLaunch (std::move (request.activationToken));
    if (! request.sessionPath.empty())
        if (auto* main = dynamic_cast<MainComponent*> (mainWindow->getContentComponent()))
            main->openSessionPath (juce::File (request.sessionPath));
}
} // namespace duskstudio
