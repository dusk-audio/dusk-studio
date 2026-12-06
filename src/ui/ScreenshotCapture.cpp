// Screenshot-capture harness for the manual. Activated by
// DUSKSTUDIO_CAPTURE_DIR (see MainComponent ctor). Synthesises a small demo
// session, drives each documented stage / strip / modal, writes one PNG per
// figure into the output directory, then quits the app.
//
// This is a developer/docs tool, not part of the shipping signal path. It runs
// once, on the message thread, with the transport stopped - so directly writing
// Session region vectors (normally only touched at load) is safe here because
// the audio thread never reads them without a play/prepare cycle.

#include "MainComponent.h"

#include "ConsoleView.h"
#include "NativeRasterShell.h"
#include "TransportBar.h"
#include "TapeStrip.h"
#include "AuxLaneComponent.h"
#include "AuxView.h"
#include "MasteringView.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "PlatformWindowing.h"
 #include "console/ConsoleSurface.h"
 #include "imgui/DuskPanelWindow.h"
#endif
#include "MidiBindingsPanel.h"
#include "PluginPickerHelpers.h"
#include "../engine/builtin/BuiltinScanRows.h"
#include "multisample/SfzLibraryPanel.h"
#include "BounceDialog.h"
#include "../engine/BounceEngine.h"
#include "../engine/audiofile/FileWriter.h"
#include "../foundation/PlanarBuffer.h"

#include "../session/Session.h"
#include "../session/TakeComp.h"
#include "../engine/AudioEngine.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <system_error>
#include <vector>

namespace duskstudio
{
namespace shell
{
using Graphics = juce::Graphics;

class RasterImage
{
    using Image = juce::Image;

public:
    RasterImage (const unsigned char* data, int width, int height, bool hasAlpha)
        : frame (hasAlpha ? Image::ARGB : Image::RGB, width, height, false)
    {
        const std::size_t channels = hasAlpha ? 4u : 3u;
        const Image::BitmapData pixels (frame, Image::BitmapData::writeOnly);
        for (int y = 0; y < height; ++y)
        {
            const auto* row = data + static_cast<std::size_t> (y) * static_cast<std::size_t> (width) * channels;
            for (int x = 0; x < width; ++x, row += channels)
                pixels.setPixelColour (x, y, juce::Colour (row[0], row[1], row[2], hasAlpha ? row[3] : (unsigned char) 255));
        }
    }

    Image frame;
};

std::shared_ptr<const RasterImage> makeRgbRaster (const unsigned char* rgb, int width, int height)
{
    return std::make_shared<RasterImage> (rgb, width, height, false);
}

std::shared_ptr<const RasterImage> makeRgbaRaster (const unsigned char* rgba, int width, int height)
{
    return std::make_shared<RasterImage> (rgba, width, height, true);
}

void paintRaster (void* target, const RasterImage& raster, float x, float y, float width, float height)
{
    static_cast<Graphics*> (target)->drawImage (raster.frame, { x, y, width, height },
                                               juce::RectanglePlacement::centred);
}
} // namespace shell

namespace
{
void writePng (const juce::Image& img, const juce::File& f)
{
    if (! img.isValid()) return;

    // Flatten onto an opaque dark backing before writing. Components captured
    // in isolation - the settings panel, dialogs, rounded-corner strips - don't
    // paint a fully opaque background: at runtime they sit over the dimmed dark
    // window, so their snapshot has transparent pixels. Written straight to PNG
    // those become WHITE wherever the manual / viewers composite on white, which
    // reads as an inverted/negative image. Compositing onto the app's window
    // colour makes those areas dark, matching the live UI. Opaque snapshots
    // (strips that fill their whole bounds) are unchanged.
    juce::Image flat (juce::Image::RGB, img.getWidth(), img.getHeight(), true);
    {
        juce::Graphics g (flat);
        g.fillAll (juce::Colour (0xff121214));
        g.drawImageAt (img, 0, 0);
    }

    f.deleteFile();
    if (auto os = std::unique_ptr<juce::FileOutputStream> (f.createOutputStream()))
    {
        juce::PNGImageFormat png;
        png.writeImageToStream (flat, *os);
        std::fprintf (stderr, "[Dusk Studio/capture] wrote %s\n",
                      f.getFileName().toRawUTF8());
    }
}

// Give async work (audio-thumbnail loads on their own thread, layout) time to
// settle before the snapshot. We're already inside a message-thread callback,
// so we can't re-enter the dispatch loop; sleeping lets background threads
// finish and createComponentSnapshot then paints the current state.
void settle (int ms)
{
    juce::Thread::sleep (ms);
}

void snapshotComponent (juce::Component* c, const juce::File& outDir,
                        const juce::String& name, int settleMs = 200)
{
    if (c == nullptr || c->getWidth() <= 0 || c->getHeight() <= 0) return;
    settle (settleMs);
    auto img = c->createComponentSnapshot (c->getLocalBounds(), true);
    writePng (img, outDir.getChildFile (name));
}

bool wantsX11ConsoleCapture()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && defined (__linux__)
    return console::nativeConsoleRequested() && ! platform::hasUsableWaylandDisplay();
   #else
    return false;
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
std::optional<console::ConsoleSurfaceHost::CaptureTarget> consoleCaptureTarget (const ConsoleView* view)
{
    const auto* surface = view != nullptr ? view->consoleSurfaceForScenario() : nullptr;
    return surface != nullptr ? surface->x11CaptureTarget() : std::nullopt;
}
#endif

void stageArmMeter (Session& session)
{
    auto& track = session.track (0);
    track.meterInputDb.store (-7.0f, std::memory_order_relaxed);
    track.meterOutLDb.store (-100.0f, std::memory_order_relaxed);
    track.meterOutRDb.store (-100.0f, std::memory_order_relaxed);
    track.inputMonitor.store (false, std::memory_order_relaxed);
}

void stageRecordingMeters (Session& session)
{
    for (int t = 0; t < 8; ++t)
    {
        auto& track = session.track (t);
        track.meterInputDb.store (-7.0f - static_cast<float> (t % 4) * 2.0f, std::memory_order_relaxed);
        track.meterInputRDb.store (-8.0f - static_cast<float> (t % 4) * 2.0f, std::memory_order_relaxed);
        track.inputMonitor.store (true, std::memory_order_relaxed);
    }
}

void stageOfflineInsert (AudioEngine& engine, bool offline)
{
    engine.getStrip (2).getPluginSlot().setOfflineForCapture (offline ? "Vintage Reverb" : "");
}

// Generate a short stereo WAV so audio regions have a real file for the
// thumbnail to load. Two detuned sines with an amplitude envelope read as a
// plausible recorded take; a nonzero `swellHz` pulses the level so takes of the
// same passage look different side by side.
juce::File writeDemoWav (const juce::File& dir, const char* name, double sampleRate,
                         double seconds, double hz, double swellHz)
{
    dir.createDirectory();
    auto file = dir.getChildFile (name);

    const int numCh     = 2;
    const int numFrames = (int) (sampleRate * seconds);
    dusk::audio::PlanarBuffer buf;
    if (! buf.setSize (numCh, numFrames)) return {};
    const double pi = std::acos (-1.0);
    for (int n = 0; n < numFrames; ++n)
    {
        const double t     = (double) n / sampleRate;
        const double swell = swellHz > 0.0 ? 0.55 + 0.45 * std::sin (2.0 * pi * swellHz * t) : 1.0;
        const double env   = swell * std::sin (pi * (double) n / numFrames);
        buf.channel (0)[n] = (float) (env * 0.6 * std::sin (2.0 * pi * hz * t));
        buf.channel (1)[n] = (float) (env * 0.6 * std::sin (2.0 * pi * (hz + 2.0) * t));
    }

    file.deleteFile();
    dusk::audio::WriteSpec spec;
    spec.sampleRate = sampleRate;
    spec.numChannels = numCh;
    spec.bitsPerSample = 24;
    spec.format = dusk::audio::WriteSpec::Format::Wav;
    auto writer = dusk::audio::FileWriter::create (
        std::filesystem::u8path (file.getFullPathName().toStdString()), spec);
    if (writer == nullptr
        || ! writer->write (buf.data(), numCh, numFrames))
        return {};
    return file;
}
} // namespace

void MainComponent::captureScreenshots (const juce::File& outDir)
{
    static bool ran = false;
    if (ran) return;
    ran = true;

    outDir.createDirectory();
    std::fprintf (stderr, "[Dusk Studio/capture] -> %s\n", outDir.getFullPathName().toRawUTF8());

    const double sr = engine.getCurrentSampleRate() > 0 ? engine.getCurrentSampleRate() : 48000.0;

    // Synthesise demo content
    const char* names[8] = { "Kick", "Snare", "Bass", "Gtr L", "Gtr R", "Keys", "Vox", "Room" };
    for (int t = 0; t < 8; ++t)
    {
        auto& tr = session.track (t);
        tr.name = names[t];
        tr.recordArmed.store (true, std::memory_order_relaxed);
    }

    // Audio regions on tracks 0 and 1 (bank 0, visible on the tape strip).
    const auto wav = writeDemoWav (outDir.getChildFile ("_demo"), "demo-take.wav", sr, 1.8, 196.0, 0.0);
    if (wav == juce::File())
    {
        std::fprintf (stderr, "[Dusk Studio/capture] demo WAV write failed - aborting capture\n");
        juce::JUCEApplication::getInstance()->quit();
        return;
    }
    const std::int64_t lenSamples = (std::int64_t) (sr * 1.8);
    auto makeRegion = [&] (std::int64_t start) {
        AudioRegion r;
        r.file            = wav;
        r.timelineStart   = start;
        r.lengthInSamples = lenSamples;
        r.numChannels     = 2;
        r.fadeInSamples   = (std::int64_t) (sr * 0.05);
        r.fadeOutSamples  = (std::int64_t) (sr * 0.15);
        r.fadeInShape     = FadeShape::EqualPower;
        r.fadeOutShape    = FadeShape::Exp;
        return r;
    };
    session.track (0).regions = { makeRegion (0), makeRegion ((std::int64_t) (sr * 2.4)) };
    session.track (1).regions = { makeRegion ((std::int64_t) (sr * 0.6)) };

    // MIDI region with a short riff on track 8 (for the piano roll).
    session.track (8).name = "Synth";
    session.track (8).mode.store ((int) Track::Mode::Midi, std::memory_order_relaxed);
    {
        MidiRegion m;
        m.timelineStart = 0;
        m.lengthInTicks = 4 * 480;
        m.lengthInSamples = (std::int64_t) (sr * 2.0);
        const int pitches[8] = { 60, 64, 67, 72, 71, 67, 64, 60 };
        for (int i = 0; i < 8; ++i)
        {
            MidiNote n;
            n.noteNumber    = pitches[i];
            n.velocity      = 88 + (i % 3) * 12;
            n.startTick     = i * 240;
            n.lengthInTicks = 220;
            m.notes.push_back (n);
        }
        session.track (8).midiRegions.mutate ([&] (std::vector<MidiRegion>& v)
        {
            v.clear();
            v.push_back (m);
        });
    }

    session.addMarker ((std::int64_t) (sr * 1.2), "Verse");
    session.addMarker ((std::int64_t) (sr * 3.0), "Chorus");
    session.track (0).strip.busAssign[0].store (true, std::memory_order_relaxed);

    if (consoleView != nullptr)
        consoleView->setBank (0);

    // RECORDING stage
    switchToStage (AudioEngine::Stage::Recording);

    // Tape-strip figure: expand the timeline. Keep strips FULL (non-compact)
    // so EQ / COMP sections aren't collapsed to buttons.
    tapeStripExpanded = true;
    if (tapeStrip != nullptr) tapeStrip->setVisible (true);
    if (consoleView != nullptr) consoleView->setStripsCompactMode (false);
    resized();
    settle (400);
    snapshotComponent (tapeStrip.get(), outDir, "np-09-tape-strip.png");

    // Console figures: collapse the timeline so the full-height strips (with
    // inline EQ + COMP visible) own the window.
    tapeStripExpanded = false;
    if (tapeStrip != nullptr) tapeStrip->setVisible (false);
    if (consoleView != nullptr) consoleView->setStripsCompactMode (false);
    resized();
    settle (400);

    const bool captureConsole = wantsX11ConsoleCapture();
    if (! captureConsole)
    {
        snapshotComponent (this, outDir, "np-01-main-window.png");
        snapshotComponent (this, outDir, "rec-01-arm-multiple.png");
    }
    snapshotComponent (transportBar.get(), outDir, "np-02-transport-bar.png");
    {
        // The no-input notice: staged by publishing a zero capture width, the
        // same value a device that opened with no inputs publishes.
        const auto savedCapture = session.deviceCaptureChannels.load (
            std::memory_order_relaxed);
        session.deviceCaptureChannels.store (0, std::memory_order_relaxed);
        transportBar->refreshDeviceNotice();
        // Snapshot the bar's area off this component, not the bar itself: the
        // bank buttons that share the row are siblings of the bar, and a
        // component snapshot cannot contain them. A figure taken from the bar
        // alone shows a layout nobody sees.
        settle (250);
        writePng (createComponentSnapshot (transportBar->getBounds(), true),
                  outDir.getChildFile ("rec-02-no-input-notice.png"));
        session.deviceCaptureChannels.store (savedCapture, std::memory_order_relaxed);
        // The notice row changes the window's layout, so put it back before the
        // next figure rather than leaving every later snapshot shifted down.
        transportBar->refreshDeviceNotice();
    }
    if (! captureConsole)
    {
        if (consoleView != nullptr)
        {
            auto* strip = consoleView->getStripComponent (0);
            snapshotComponent (strip, outDir, "np-04-channel-strip-recording.png");
            stageArmMeter (session);
            strip->refreshMetersForCapture();
            snapshotComponent (strip, outDir, "qg-03-arm-track.png");
        }

        stageRecordingMeters (session);
        resized();
        snapshotComponent (this, outDir, "qg-04-record-rolling.png", 120);
        snapshotComponent (this, outDir, "qg-05-overdub.png", 60);
    }

    // MIXING stage
    switchToStage (AudioEngine::Stage::Mixing);
    if (consoleView != nullptr) consoleView->setStripsMixingMode (true);
    resized();
    settle (300);
    if (! captureConsole)
        snapshotComponent (this, outDir, "qg-06-mixing-stage.png");
    if (! captureConsole && consoleView != nullptr)
    {
        snapshotComponent (consoleView->getStripComponent (0), outDir, "np-03-channel-strip-mixing.png");
        snapshotComponent (consoleView->getBusComponent (0),   outDir, "np-05-bus-strip.png");
        snapshotComponent (consoleView->getMasterStripComponent(), outDir, "np-06-master-strip.png");

        // Compact-mode strips: EQ / COMP / AUX / TAPE use split buttons.
        // Capture channel, bus, and master compacted,
        // then restore full mode so later shots aren't collapsed.
        consoleView->setStripsCompactMode (true);
        resized();
        settle (300);
        snapshotComponent (consoleView->getStripComponent (0),     outDir, "cs-01-channel-compact.png");
        snapshotComponent (consoleView->getBusComponent (0),       outDir, "cs-02-bus-compact.png");
        snapshotComponent (consoleView->getMasterStripComponent(), outDir, "cs-03-master-compact.png");
        consoleView->setStripsCompactMode (false);
        resized();
        settle (200);

        // Automation-mode label in WRITE.
        session.track (0).automationMode.store ((int) AutomationMode::Write, std::memory_order_relaxed);
        resized();
        snapshotComponent (consoleView->getStripComponent (0), outDir, "mm-01-automation-modes.png", 120);
        session.track (0).automationMode.store ((int) AutomationMode::Off, std::memory_order_relaxed);

        // Offline-plugin slot: force track 2's insert into the offline display
        // state, snapshot the strip, then clear it so later full-window shots
        // stay clean.
        stageOfflineInsert (engine, true);
        if (auto* s2 = consoleView->getStripComponent (2))
        {
            s2->refreshInsertButtonForCapture();
            settle (60);
            snapshotComponent (s2, outDir, "ts-02-plugin-offline.png");
        }
        stageOfflineInsert (engine, false);
        if (auto* s2 = consoleView->getStripComponent (2))
            s2->refreshInsertButtonForCapture();
    }

    // np-07 is the AUX stage and np-08 / mm-02 the mastering stage, whose columns and
    // module panels are framework children: those figures are taken in
    // captureNativePanels below, from the running message loop, because a child cannot
    // draw while settle() holds the loop.

    // Back to a normal stage before modal shots.
    switchToStage (AudioEngine::Stage::Mixing);
    resized();
    settle (200);

    // Modal panels (standalone, snapshot directly)
    auto modalShot = [&] (juce::Component& m, int w, int h, const juce::String& name, int settleMs)
    {
        addAndMakeVisible (m);
        m.setBounds ((std::max (w, getWidth())  - w) / 2,
                     (std::max (h, getHeight()) - h) / 2, w, h);
        snapshotComponent (&m, outDir, name, settleMs);
        removeChildComponent (&m);
    };

    auto alias = [&] (const juce::String& from, const juce::String& to)
    {
        outDir.getChildFile (from).copyFileTo (outDir.getChildFile (to));
    };
    {
        MidiBindingsPanel p (session, engine, [] {});
        modalShot (p, MidiBindingsPanel::kPanelW, MidiBindingsPanel::kPanelH, "sync-01-mcu-bindings.png", 300);
    }
    // qg-01-startup and qg-02-audio-settings are native panels now, captured with
    // the other framework children in captureNativePanels below.
    {
        // Soundfont library. Scans a fixture tree rather than the machine's
        // own roots so the figure is the same everywhere it is regenerated.
        auto fixture = outDir.getChildFile ("_demo").getChildFile ("library");
        auto acoustic = fixture.getChildFile ("Acoustic");
        auto banks = fixture.getChildFile ("Banks");
        acoustic.createDirectory();
        banks.createDirectory();
        for (const auto* name : { "Grand Piano", "Upright Bass", "Rhodes Mk I",
                                  "Studio Kit", "Nylon Guitar" })
            acoustic.getChildFile (std::string (name) + ".sfz").replaceWithText ("<region>");
        for (const auto* name : { "GM Bank", "Orchestral" })
            banks.getChildFile (std::string (name) + ".sf2").replaceWithText ("RIFF");

        SfzLibraryPanel::Callbacks cb;   // all null - display only
        SfzLibraryPanel lib (cb, { std::filesystem::path (
            fixture.getFullPathName().toStdString()) });
        // settle() sleeps rather than pumping, so the panel's own timer never
        // runs here; drive the hand-off directly until the scan lands.
        for (int i = 0; i < 40 && ! lib.applyFinishedScan(); ++i)
            settle (25);
        modalShot (lib, 620, 460, "ms-02-sfz-library.png", 200);
    }
    {
        // Bounce dialog (progress UI). Its ctor kicks an offline render to the
        // temp file; snapshot the progress panel immediately, then it cancels
        // on destruction. Done last so the offline-render device detach can't
        // disturb earlier snapshots.
        // Deliberately deep: the dialog's one-line status is where a long path
        // used to lose its file name off the right-hand edge.
        auto target = outDir.getChildFile ("_demo")
                            .getChildFile ("Recordings")
                            .getChildFile ("2026 Sessions")
                            .getChildFile ("Album Takes")
                            .getChildFile ("bounce.wav");
        BounceDialog bd (engine, session, std::filesystem::u8path (target.getFullPathName().toStdString()),
                         BounceEngine::Mode::MasterMix);
        modalShot (bd, 520, 200, "qg-07-bounce-dialog.png", 200);
    }
    alias ("qg-07-bounce-dialog.png", "bnc-01-bounce-dialog.png");

    // The native panels come last and from the running message loop: their frames
    // are drawn by a message-thread timer, so a phase that blocks the loop the way
    // settle() does would capture nothing. captureNativePanels quits when it is done.
    captureNativePanels (outDir.getFullPathName().toStdString());
}

namespace
{
constexpr int kTakeLanesTrack = 6;

// A panel writes the frame it was asked for on the thirtieth it draws after the
// request. A software renderer under load draws the large editors at well under
// 20 frames a second, so a fixed step delay closes them first. The step after a
// request waits for the file instead, up to this long.
constexpr auto kFrameTimeout = std::chrono::seconds (20);
constexpr int kFramePollMs = 50;

struct AwaitedFrame
{
    std::string figure;
    std::string path;
    std::chrono::steady_clock::time_point deadline;
    bool required = false;
};

using AwaitedFrames = std::vector<AwaitedFrame>;

bool frameWritten (const std::string& path)
{
    std::error_code error;
    return std::filesystem::exists (path, error);
}

void awaitFrame (AwaitedFrames& awaited, std::string figure, std::string path, bool required = false)
{
    awaited.push_back ({ std::move (figure), std::move (path),
                         std::chrono::steady_clock::now() + kFrameTimeout, required });
}

// `ask` asks `panel` for its next steady frame and reports whether it was showing to
// take the request. The file goes first, so one left by an earlier run cannot stand in
// for the frame.
bool requestFrame (AwaitedFrames& awaited, const std::string& outDir, const std::string& figure,
                   const char* panel, const std::function<bool (const std::string&)>& ask, bool required = false)
{
    const auto path = outDir + "/" + figure + ".ppm";
    if (std::remove (path.c_str()) != 0 && required && errno != ENOENT)
    {
        std::fprintf (stderr, "[Dusk Studio/capture] %s: could not clear a previous frame at %s\n",
                      figure.c_str(), path.c_str());
        return false;
    }
    if (ask (path))
    {
        awaitFrame (awaited, figure, path, required);
        return true;
    }
    std::fprintf (stderr, required ? "[Dusk Studio/capture] %s: could not capture %s\n"
                                   : "[Dusk Studio/capture] %s: %s is not showing, so no frame was asked for\n",
                  figure.c_str(), panel);
    return false;
}

#if DUSKSTUDIO_HAS_NATIVE_UI
bool captureConsoleStrip (const console::ConsoleSurfaceHost::CaptureTarget& target,
                          const char* control, const std::string& path)
{
    const auto rect = target.window.controlRectForScenario (control);
    if (! rect || rect->x < 0.0f || rect->y < 0.0f
        || rect->z > target.drawnSize.x || rect->w > target.drawnSize.y)
        return false;

    const int left = static_cast<int> (std::floor (rect->x));
    const int top = static_cast<int> (std::floor (rect->y));
    const int width = static_cast<int> (std::ceil (rect->z)) - left;
    const int height = static_cast<int> (std::ceil (rect->w)) - top;
    if (width <= 0 || height <= 0) return false;
    target.window.captureNextFrameRegionTo (path, left, top, width, height);
    return true;
}
#endif

// The frame a framework child read back into a PPM, which is removed once read.
struct PpmFrame
{
    int width = 0, height = 0;
    std::vector<unsigned char> rgb;
};

std::optional<PpmFrame> readPpm (const std::filesystem::path& ppm)
{
    std::ifstream stream (ppm, std::ios::binary);
    std::string magic;
    PpmFrame frame;
    int maximum = 0;
    if (! (stream >> magic >> frame.width >> frame.height >> maximum) || magic != "P6" || maximum != 255
        || frame.width < 1 || frame.height < 1)
        return std::nullopt;
    stream.get();

    frame.rgb.resize (static_cast<std::size_t> (frame.width) * static_cast<std::size_t> (frame.height) * 3u);
    if (! stream.read (reinterpret_cast<char*> (frame.rgb.data()), static_cast<std::streamsize> (frame.rgb.size())))
        return std::nullopt;
    stream.close();
    std::error_code ignored;
    std::filesystem::remove (ppm, ignored);
    return frame;
}

// Painted through `graphics` at the rectangle the child covers. Under the harness the
// window is unscaled, so the two are the same pixels; a scaled run is letterboxed
// rather than skewed.
void pastePpm (shell::Graphics& graphics, const PpmFrame& frame, const mastering::Rect& at)
{
    const auto raster = shell::makeRgbRaster (frame.rgb.data(), frame.width, frame.height);
    shell::paintRaster (&graphics, *raster, static_cast<float> (at.x), static_cast<float> (at.y),
                        static_cast<float> (at.w), static_cast<float> (at.h));
}

// The mastering chain's figure: the four modules and the page between them, cut from
// the frames rather than the page's snapshot, as a PPM the capture script converts.
// The first capture is the page; each later one is drawn over it.
bool writeModuleRow (const std::vector<MasteringView::NativePanelCapture>& captures,
                     const std::vector<PpmFrame>& frames, const std::filesystem::path& ppm)
{
    if (captures.size() < 2 || frames.size() != captures.size()) return false;
    int left = captures[1].bounds.x, top = captures[1].bounds.y;
    int right = captures[1].bounds.right(), bottom = captures[1].bounds.bottom();
    for (std::size_t i = 2; i < captures.size(); ++i)
    {
        const auto& b = captures[i].bounds;
        left = std::min (left, b.x);
        top = std::min (top, b.y);
        right = std::max (right, b.right());
        bottom = std::max (bottom, b.bottom());
    }
    const int width = right - left, height = bottom - top;
    if (width < 1 || height < 1) return false;

    std::vector<unsigned char> rgb (static_cast<std::size_t> (width) * static_cast<std::size_t> (height) * 3u);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const int px = left + x, py = top + y;
            for (std::size_t i = captures.size(); i-- > 0;)
            {
                const auto& b = captures[i].bounds;
                if (b.isEmpty() || px < b.x || px >= b.right() || py < b.y || py >= b.bottom()) continue;
                const auto& frame = frames[i];
                const auto sx = static_cast<std::size_t> ((px - b.x) * frame.width / b.w);
                const auto sy = static_cast<std::size_t> ((py - b.y) * frame.height / b.h);
                const auto from = (sy * static_cast<std::size_t> (frame.width) + sx) * 3u;
                const auto to = (static_cast<std::size_t> (y) * static_cast<std::size_t> (width)
                                 + static_cast<std::size_t> (x)) * 3u;
                std::copy_n (frame.rgb.begin() + static_cast<std::ptrdiff_t> (from), 3,
                             rgb.begin() + static_cast<std::ptrdiff_t> (to));
                break;
            }
        }

    std::ofstream stream (ppm, std::ios::binary | std::ios::trunc);
    stream << "P6\n" << width << ' ' << height << "\n255\n";
    stream.write (reinterpret_cast<const char*> (rgb.data()), static_cast<std::streamsize> (rgb.size()));
    stream.close();
    if (! stream)
    {
        std::error_code ignored;
        std::filesystem::remove (ppm, ignored);
        return false;
    }
    std::fprintf (stderr, "[Dusk Studio/capture] wrote %s\n", ppm.filename().u8string().c_str());
    return true;
}
} // namespace

void MainComponent::captureNativePanels (std::string outDir)
{
    // Written as a list rather than nested callbacks because every step needs the
    // message loop to actually run between them: a framework child draws from a
    // message-thread timer, so the blocking settle() the snapshot phase uses would
    // leave it with nothing on screen.
    struct Step
    {
        int delayMs;   // how long the loop runs before this step
        std::function<void (MainComponent&)> run;
        // Polled once the delay is up, until true or kFrameTimeout passes: a readback
        // of a window that has to have drawn first.
        std::function<bool (MainComponent&)> ready {};
        const char* requiredFigure = nullptr;
    };

    struct ConsoleCaptureProgress
    {
        std::uintptr_t stagedWindow = 0;
        std::uint64_t stagedFrame = 0;
        bool suspendedProcessing = false;
        bool failed = false;
    };

    auto masteringCaptures =
        std::make_shared<std::vector<MasteringView::NativePanelCapture>>();
    auto awaited = std::make_shared<AwaitedFrames>();
    auto consoleCapture = std::make_shared<ConsoleCaptureProgress>();
    const juce::File dir { juce::String (outDir) };

    auto steps = std::make_shared<std::vector<Step>>();

   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (wantsX11ConsoleCapture())
    {
        const auto stageConsole = [&] (std::function<void (MainComponent&)> stage)
        {
            steps->push_back ({ 0, [applyStage = std::move (stage), consoleCapture] (MainComponent& self)
            {
                applyStage (self);
                consoleCapture->stagedWindow = 0;
                consoleCapture->stagedFrame = 0;
                if (self.consoleView != nullptr)
                    if (auto* host = self.consoleView->consoleSurfaceForScenario())
                        host->observeDrawnStateForScenario();
                if (const auto target = consoleCaptureTarget (self.consoleView.get()))
                {
                    consoleCapture->stagedWindow = target->window.nativeWindowHandleForScenario();
                    consoleCapture->stagedFrame = target->window.completedFramesForScenario();
                    target->window.wake();
                }
            } });
        };
        using ExpectedConsole = std::function<bool (const console::ConsoleSurfaceHost&)>;
        const auto consoleShot = [&] (const char* figure, const char* control = nullptr,
                                     ExpectedConsole expected = {})
        {
            steps->push_back ({ 0, [outDir, awaited, consoleCapture, figure, control] (MainComponent& self)
            {
                const auto target = consoleCaptureTarget (self.consoleView.get());
                if (! target)
                {
                    std::fprintf (stderr, "[Dusk Studio/capture] %s: the X11 console went away\n", figure);
                    consoleCapture->failed = true;
                    return;
                }
                consoleCapture->failed = ! requestFrame (*awaited, outDir, figure, "the console capture area",
                                                        [&] (const std::string& path)
                {
                    if (control != nullptr)
                        return captureConsoleStrip (*target, control, path);
                    const bool written = platform::captureNativeWindowToPpm (target->parent, path);
                    if (written)
                        std::fprintf (stderr, "[Dusk Studio/capture] wrote %s.ppm\n", figure);
                    return written;
                }, true);
            }, [consoleCapture, control, matchesDrawn = std::move (expected)] (MainComponent& self)
            {
                const auto* host = self.consoleView != nullptr ? self.consoleView->consoleSurfaceForScenario() : nullptr;
                const auto target = host != nullptr ? host->x11CaptureTarget() : std::nullopt;
                if (! target) return false;
                const auto handle = target->window.nativeWindowHandleForScenario();
                const auto frame = target->window.completedFramesForScenario();
                const bool consoleReady = handle != 0 && frame != 0
                    && (handle != consoleCapture->stagedWindow || frame != consoleCapture->stagedFrame)
                    && (! matchesDrawn || matchesDrawn (*host));
                if (! consoleReady || control != nullptr) return consoleReady;

                // A preceding modal can leave the song map closing while the console draws again.
                const auto closing = imgui::DuskPanelWindow::closingForScenario();
                if (std::find (closing.begin(), closing.end(), "mini-timeline") != closing.end()) return false;
                const auto* timeline = imgui::DuskPanelWindow::openForScenario ("mini-timeline");
                return timeline != nullptr && timeline->isShown() && timeline->completedFramesForScenario() != 0;
            }, figure });
        };
        const auto recordingMeter = [] (bool monitor)
        {
            return [monitor] (const console::ConsoleSurfaceHost& host)
            {
                const auto* strip = host.channelDrawnStateForScenario (0);
                return strip != nullptr && strip->armLit && strip->monitorLit == monitor && strip->meterDb > -20.0f;
            };
        };

        stageConsole ([consoleCapture] (MainComponent& self)
        {
            self.switchToStage (AudioEngine::Stage::Recording);
            // The device would overwrite the staged levels before the UI could sample them.
            consoleCapture->suspendedProcessing = ! self.engine.isProcessingSuspended();
            if (consoleCapture->suspendedProcessing) self.engine.suspendProcessing();
        });
        consoleShot ("np-01-main-window");
        consoleShot ("rec-01-arm-multiple");
        consoleShot ("np-04-channel-strip-recording", "strip:0");

        stageConsole ([] (MainComponent& self) { stageArmMeter (self.session); });
        consoleShot ("qg-03-arm-track", "strip:0", recordingMeter (false));
        stageConsole ([] (MainComponent& self) { stageRecordingMeters (self.session); });
        consoleShot ("qg-04-record-rolling", nullptr, recordingMeter (true));
        consoleShot ("qg-05-overdub", nullptr, recordingMeter (true));

        stageConsole ([consoleCapture] (MainComponent& self)
        {
            if (consoleCapture->suspendedProcessing)
            {
                self.engine.resumeProcessing();
                consoleCapture->suspendedProcessing = false;
            }
            self.switchToStage (AudioEngine::Stage::Mixing);
        });
        consoleShot ("qg-06-mixing-stage");
        consoleShot ("np-03-channel-strip-mixing", "strip:0");
        consoleShot ("np-05-bus-strip", "bus:0");
        consoleShot ("np-06-master-strip", "master");

        stageConsole ([] (MainComponent& self)
        {
            self.consoleView->setStripsCompactMode (true);
            self.resized();
        });
        consoleShot ("cs-01-channel-compact", "strip:0");
        consoleShot ("cs-02-bus-compact", "bus:0");
        consoleShot ("cs-03-master-compact", "master");

        stageConsole ([] (MainComponent& self)
        {
            self.consoleView->setStripsCompactMode (false);
            self.resized();
            self.session.track (0).automationMode.store ((int) AutomationMode::Write, std::memory_order_relaxed);
        });
        consoleShot ("mm-01-automation-modes", "strip:0");
        stageConsole ([] (MainComponent& self)
        {
            self.session.track (0).automationMode.store ((int) AutomationMode::Off, std::memory_order_relaxed);
            stageOfflineInsert (self.engine, true);
        });
        consoleShot ("ts-02-plugin-offline", "strip:2", [] (const console::ConsoleSurfaceHost& host)
        {
            const auto* strip = host.channelDrawnStateForScenario (2);
            return strip != nullptr && strip->insertText.find ("(offline)") != std::string::npos;
        });
        steps->push_back ({ 0, [] (MainComponent& self) { stageOfflineInsert (self.engine, false); } });
    }
   #endif

    // The AUX stage's return strip and Sources panel are framework children, pasted
    // into the snapshot of the stage as the mastering page's are below.
    auto auxCaptures = std::make_shared<std::vector<AuxLaneComponent::ColumnCapture>>();
    const auto shownLane = [] (MainComponent& self)
    {
        return self.auxView != nullptr ? self.auxView->getLaneComponent (self.auxView->getActiveLane()) : nullptr;
    };
    steps->push_back ({ 0, [] (MainComponent& self)
    {
        self.switchToStage (AudioEngine::Stage::Aux);
        self.resized();
        if (self.auxView != nullptr)
            for (int lane = 0; lane < Session::kNumAuxLanes; ++lane)
                if (auto* component = self.auxView->getLaneComponent (lane))
                    component->refreshMetersForCapture();
    } });
    steps->push_back ({ 900, [auxCaptures, awaited, outDir, shownLane] (MainComponent& self)
    {
        if (auto* lane = shownLane (self))
            *auxCaptures = lane->captureColumnsForCapture (std::filesystem::u8path (outDir));
        for (const auto& capture : *auxCaptures)
        {
            std::error_code ignored;
            std::filesystem::remove (capture.file, ignored);
            awaitFrame (*awaited, "np-07-aux-view", capture.file.u8string());
        }
    }, [shownLane] (MainComponent& self)
    {
        auto* lane = shownLane (self);
        return lane == nullptr || lane->columnsOpenForCapture();
    } });
    steps->push_back ({ 1500, [auxCaptures, dir, shownLane] (MainComponent& self)
    {
        auto* lane = shownLane (self);
        if (lane == nullptr || self.auxView->getLocalBounds().isEmpty())
            return;
        auto image = self.auxView->createComponentSnapshot (self.auxView->getLocalBounds(), true);
        bool complete = auxCaptures->size() == 2;
        {
            shell::Graphics graphics (image);
            for (const auto& capture : *auxCaptures)
            {
                const auto& b = capture.bounds;
                const auto frame = readPpm (capture.file);
                if (frame)
                    pastePpm (graphics, *frame, mastering::Rect { lane->getX() + b[0], lane->getY() + b[1], b[2], b[3] });
                complete = frame.has_value() && complete;
            }
        }
        if (complete)
            writePng (image, dir.getChildFile ("np-07-aux-view.png"));
        else
            std::fprintf (stderr, "[Dusk Studio/capture] np-07-aux-view: an aux column's frame is missing, "
                                  "so the figure was not written\n");
    } });

    // The mastering page and its modules are framework children, so its figure is each
    // child's own frame pasted into the snapshot of the place the page takes.
    steps->push_back ({ 0, [outDir] (MainComponent& self)
    {
        self.switchToStage (AudioEngine::Stage::Mastering);
        self.resized();
        if (self.masteringView != nullptr)
            self.masteringView->loadFile (std::filesystem::u8path (outDir) / "_demo" / "demo-take.wav");
    } });
    steps->push_back ({ 900, [masteringCaptures, awaited, outDir] (MainComponent& self)
    {
        if (self.masteringView != nullptr)
            *masteringCaptures = self.masteringView->captureNativePanels (std::filesystem::u8path (outDir));
        if (masteringCaptures->empty())
            std::fprintf (stderr, "[Dusk Studio/capture] np-08-mastering-view: the mastering page "
                                  "is not showing, so no frame was asked for\n");
        // The frames are written from a later pass of the message loop, so a file there
        // now is left from an earlier run.
        for (const auto& capture : *masteringCaptures)
        {
            std::error_code ignored;
            std::filesystem::remove (capture.file, ignored);
            awaitFrame (*awaited, "np-08-mastering-view", capture.file.u8string());
        }
    }, [] (MainComponent& self)
    {
        return self.masteringView == nullptr || self.masteringView->nativePanelsOpenForCapture();
    } });
    steps->push_back ({ 1500, [masteringCaptures, dir, outDir] (MainComponent& self)
    {
        const auto area = self.masteringPageArea();
        if (self.masteringView != nullptr && area[2] > 0 && area[3] > 0)
        {
            auto image = self.createComponentSnapshot ({ area[0], area[1], area[2], area[3] }, true);
            // A figure with a panel missing would pass for a complete one.
            bool complete = ! masteringCaptures->empty();
            std::vector<PpmFrame> frames;
            for (const auto& capture : *masteringCaptures)
            {
                auto frame = readPpm (capture.file);
                complete = complete && frame.has_value();
                frames.push_back (frame.value_or (PpmFrame {}));
            }
            if (complete)
            {
                {
                    shell::Graphics graphics (image);
                    for (std::size_t i = 0; i < frames.size(); ++i)
                        pastePpm (graphics, frames[i], (*masteringCaptures)[i].bounds);
                }
                writePng (image, dir.getChildFile ("np-08-mastering-view.png"));
                if (! writeModuleRow (*masteringCaptures, frames,
                                      std::filesystem::u8path (outDir) / "mm-02-mastering-chain.ppm"))
                    std::fprintf (stderr, "[Dusk Studio/capture] mm-02-mastering-chain: the mastering modules' "
                                          "frames did not make a figure\n");
            }
            else
            {
                std::fprintf (stderr, "[Dusk Studio/capture] np-08-mastering-view, mm-02-mastering-chain: "
                                      "a mastering panel's frame is missing, so neither figure was written\n");
            }
        }
        self.switchToStage (AudioEngine::Stage::Mixing);
        self.resized();
    } });

    steps->push_back ({ 600, [] (MainComponent& self)
    {
        auto* const strip0 = self.consoleView != nullptr ? self.consoleView->getStripComponent (0) : nullptr;
        if (strip0 == nullptr) return;
        auto& strip = self.session.track (0).strip;
        strip.eqEnabled.store (true, std::memory_order_relaxed);
        strip.lfGainDb.store (3.0f, std::memory_order_relaxed);
        strip.lmGainDb.store (-4.0f, std::memory_order_relaxed);
        strip.hmGainDb.store (2.5f, std::memory_order_relaxed);
        strip.hfGainDb.store (4.0f, std::memory_order_relaxed);
        strip0->openEqEditorForCapture();
    } });
    steps->push_back ({ 1200, [outDir] (MainComponent& self)
    {
        if (self.consoleView != nullptr)
            if (auto* strip0 = self.consoleView->getStripComponent (0))
                strip0->captureEqEditor (outDir + "/fx-01-eq.ppm");
    }, [] (MainComponent& self)
    {
        auto* const strip0 = self.consoleView != nullptr ? self.consoleView->getStripComponent (0) : nullptr;
        return strip0 == nullptr || ! strip0->isEqEditorOpen() || strip0->eqEditorDrawnForScenario();
    } });
    steps->push_back ({ 300, [] (MainComponent& self)
    {
        if (self.consoleView != nullptr)
            if (auto* strip0 = self.consoleView->getStripComponent (0))
                strip0->closeEqEditor();
    } });

    // The compressor editor is Multi-Comp 2's own, a window the panel capture cannot
    // reach, so it is read back once painted, as the tape editor below is.
    steps->push_back ({ 600, [] (MainComponent& self)
    {
        auto* const strip0 = self.consoleView != nullptr
                           ? self.consoleView->getStripComponent (0) : nullptr;
        if (strip0 == nullptr)
            return;
        auto& strip = self.session.track (0).strip;
        strip.compEnabled.store (true, std::memory_order_relaxed);
        strip.compMode.store (2, std::memory_order_relaxed);   // VCA
        strip0->openCompEditorForCapture();
    } });
    steps->push_back ({ 1200, [outDir] (MainComponent& self)
    {
        if (self.consoleView != nullptr)
            if (auto* strip0 = self.consoleView->getStripComponent (0))
                strip0->captureCompEditor (outDir + "/fx-02-comp.ppm");
    }, [] (MainComponent& self)
    {
        auto* const strip0 = self.consoleView != nullptr ? self.consoleView->getStripComponent (0) : nullptr;
        return strip0 == nullptr || ! strip0->isCompEditorOpen() || strip0->compEditorDrawnForCapture();
    } });
    // One editor at a time: each is a modal surface, and two open at once would put one
    // child over the other.
    steps->push_back ({ 300, [] (MainComponent& self)
    {
        if (self.consoleView != nullptr)
            if (auto* strip0 = self.consoleView->getStripComponent (0))
                strip0->closeCompEditorForCapture();
    } });
    // The master tape's editor is Tape Machine 2's own, a window the panel capture
    // cannot reach, so it is read back once painted.
    auto tapeWasEnabled = std::make_shared<bool> (false);
    steps->push_back ({ 400, [tapeWasEnabled] (MainComponent& self)
    {
        auto& m = self.session.master();
        *tapeWasEnabled = m.tapeEnabled.load (std::memory_order_relaxed);
        m.tapeEnabled.store (true, std::memory_order_relaxed);
        if (self.consoleView != nullptr)
            if (auto* master = self.consoleView->getMasterStripComponent())
                master->openTapeEditor();
    } });
    steps->push_back ({ 1200, [outDir] (MainComponent& self)
    {
        if (self.consoleView != nullptr)
            if (auto* master = self.consoleView->getMasterStripComponent())
                master->captureTapeEditor (outDir + "/fx-03-tape.ppm");
    }, [] (MainComponent& self)
    {
        auto* const master = self.consoleView != nullptr ? self.consoleView->getMasterStripComponent() : nullptr;
        return master == nullptr || ! master->isTapeEditorOpen() || master->tapeEditorDrawnForScenario();
    } });
    steps->push_back ({ 300, [tapeWasEnabled] (MainComponent& self)
    {
        if (self.consoleView != nullptr)
            if (auto* master = self.consoleView->getMasterStripComponent())
                master->closeTapeEditor();
        self.session.master().tapeEnabled.store (*tapeWasEnabled, std::memory_order_relaxed);
    } });
    // One figure per built-in unit, each loaded onto track 1's insert and shot
    // through the same panel window the user opens.
    {
        static const char* const kUnits[][2] =
        {
            { "dusk.builtin.utility", "bi-01-utility" },
            { "dusk.builtin.reverb",  "bi-02-reverb"  },
            { "dusk.builtin.delay",   "bi-03-tape-echo" },
            { "dusk.builtin.tape",    "bi-04-tape"    },
            { "dusk.builtin.synth",   "bi-05-sunset"  },
        };
        for (const auto& unit : kUnits)
        {
            const std::string id = unit[0];
            const std::string name = unit[1];
            steps->push_back ({ 400, [outDir, id] (MainComponent& self)
            {
                std::string err;
                self.engine.suspendProcessing();
                const bool loaded = self.engine.getChannelStrip (0).loadBuiltin (id, err);
                self.engine.resumeProcessing();
                if (! loaded)
                    std::fprintf (stderr, "[capture] built-in %s: %s\n",
                                  id.c_str(), err.c_str());
            } });
            steps->push_back ({ 400, [outDir, name, awaited] (MainComponent& self)
            {
                const auto path = outDir + "/" + name + ".ppm";
                std::remove (path.c_str());
                if (auto* strip0 = self.consoleView != nullptr
                                 ? self.consoleView->getStripComponent (0) : nullptr)
                    if (strip0->openBuiltinEditorForCapture (path))
                        awaitFrame (*awaited, name, path);
            } });
            // A unit with its own plug-in editor draws through a window the
            // panel capture cannot reach, so that one is read back once painted.
            steps->push_back ({ 1200, [outDir, name] (MainComponent& self)
            {
                if (auto* strip0 = self.consoleView != nullptr
                                 ? self.consoleView->getStripComponent (0) : nullptr)
                    strip0->captureBuiltinPluginEditor (outDir + "/" + name + ".ppm");
            }, [] (MainComponent& self)
            {
                auto* const strip0 = self.consoleView != nullptr ? self.consoleView->getStripComponent (0) : nullptr;
                return strip0 == nullptr || strip0->builtinPluginEditorReadyForCapture();
            } });
            steps->push_back ({ 300, [] (MainComponent& self)
            {
                if (auto* strip0 = self.consoleView != nullptr
                                 ? self.consoleView->getStripComponent (0) : nullptr)
                    strip0->closeBuiltinEditorPopup();
            } });
        }
        steps->push_back ({ 400, [] (MainComponent& self)
        {
            self.engine.suspendProcessing();
            self.engine.getChannelStrip (0).unloadBuiltin();
            self.engine.resumeProcessing();
        } });
    }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    steps->push_back ({ 400, [] (MainComponent& self) { self.openPianoRoll (8, 0); } });
    steps->push_back ({ 1000, [outDir, awaited] (MainComponent& self)
    {
        requestFrame (*awaited, outDir, "np-11-piano-roll", "the piano roll",
                      [&self] (const std::string& path)
                      {
                          if (! self.pianoRollShowing())
                              return false;
                          self.pianoRollWindow->captureNextFrameTo (path);
                          return true;
                      });
    } });
    steps->push_back ({ 1500, [dir] (MainComponent& self)
    {
        self.closePianoRoll();
        // The copy leaves the target alone when the source is missing, so an older
        // target would stand in for a capture that failed.
        const auto figure = dir.getChildFile ("ed-05-piano-roll-full.ppm");
        figure.deleteFile();
        dir.getChildFile ("np-11-piano-roll.ppm").copyFileTo (figure);
    } });
   #endif

    // The audio editor on the first region, whose fades the figure shows. The
    // capture is asked for once the waveform peaks have had time to load.
    steps->push_back ({ 400, [] (MainComponent& self) { self.openAudioEditor (0, 0); } });
    steps->push_back ({ 1000, [outDir, awaited] (MainComponent& self)
    {
        requestFrame (*awaited, outDir, "np-10-region-editor", "the audio editor",
                      [&self] (const std::string& path) { return self.captureAudioEditorTo (path); });
    } });
    steps->push_back ({ 1500, [dir] (MainComponent& self)
    {
        self.closeAudioEditor();
        const auto figure = dir.getChildFile ("ed-04-region-editor-modal.ppm");
        figure.deleteFile();
        dir.getChildFile ("np-10-region-editor.ppm").copyFileTo (figure);
    } });
    // Take lanes: three passes over the same four seconds of the Vox track, comped
    // from all three. Staged only here, so the earlier figures show the demo
    // session without them.
    steps->push_back ({ 400, [dir] (MainComponent& self)
    {
        auto& track = self.session.track (kTakeLanesTrack);
        const double sr = self.engine.getCurrentSampleRate() > 0 ? self.engine.getCurrentSampleRate() : 48000.0;
        const auto length = (std::int64_t) (sr * 4.0);
        const struct { const char* file; double hz, swellHz; } passes[] = {
            { "vox-take-1.wav", 220.0, 1.5 },
            { "vox-take-2.wav", 247.0, 3.0 },
            { "vox-take-3.wav", 262.0, 5.0 },
        };
        track.takes.clear();
        track.regions.clear();
        for (const auto& pass : passes)
        {
            AudioTake take;
            take.id = self.session.allocateTakeId();
            take.name = "Take " + std::to_string (track.takes.size() + 1);
            take.file = writeDemoWav (dir.getChildFile ("_demo"), pass.file, sr, 4.0, pass.hz, pass.swellHz);
            take.lengthInSamples = length;
            take.numChannels = 2;
            if (! take.file.existsAsFile())
            {
                std::fprintf (stderr, "[Dusk Studio/capture] %s write failed - skipping the take lanes\n", pass.file);
                track.takes.clear();
                return;
            }
            track.takes.push_back (take);
        }
        promoteTakeRange (self.session, track, track.takes[2], 0, length);
        promoteTakeRange (self.session, track, track.takes[0], 0, (std::int64_t) (sr * 1.4));
        promoteTakeRange (self.session, track, track.takes[1], (std::int64_t) (sr * 2.6), length);
        self.openAudioEditorOnTakes (kTakeLanesTrack);
    } });
    steps->push_back ({ 1000, [outDir, awaited] (MainComponent& self)
    {
        requestFrame (*awaited, outDir, "ed-06-take-lanes", "the audio editor",
                      [&self] (const std::string& path) { return self.captureAudioEditorTo (path); });
    } });
    steps->push_back ({ 1500, [] (MainComponent& self) { self.closeAudioEditor(); } });
    steps->push_back ({ 400, [] (MainComponent& self)
    {
        auto& track = self.session.track (kTakeLanesTrack);
        track.regions.clear();
        track.takes.clear();
    } });

    steps->push_back ({ 400, [outDir, awaited] (MainComponent& self)
    {
        requestFrame (*awaited, outDir, "vkb-01-virtual-keyboard", "the virtual keyboard",
                      [&self] (const std::string& path) { return self.openVirtualKeyboardForCapture (path); });
    } });
    steps->push_back ({ 1500, [] (MainComponent& self) { self.closeVirtualKeyboard(); } });
    // The input settings in each mode, drawn by a native child of strip 1, which is
    // put back to mono afterwards.
    static constexpr const char* kIoFigures[] { "io-01-input-config-mono", "io-02-input-config-stereo",
                                                "io-03-input-config-midi" };
    for (int mode = 0; mode < 3; ++mode)
    {
        const std::string figure = kIoFigures[mode];
        steps->push_back ({ 400, [outDir, awaited, mode, figure] (MainComponent& self)
        {
            auto* const strip0 = self.consoleView != nullptr ? self.consoleView->getStripComponent (0) : nullptr;
            if (strip0 == nullptr || ! strip0->openIoConfigPopupForCapture (mode))
                return;
            requestFrame (*awaited, outDir, figure, "the input settings",
                          [strip0] (const std::string& path) { return strip0->captureIoConfigPopup (path); });
        } });
        steps->push_back ({ 1000, [mode] (MainComponent& self)
        {
            if (auto* strip0 = self.consoleView != nullptr ? self.consoleView->getStripComponent (0) : nullptr)
            {
                strip0->closeIoConfigPopupForCapture();
                if (mode == 2)
                    strip0->chooseTrackModeForScenario (0);
            }
        } });
    }
    // The hardware insert panel, over strip 1 without putting its slot in hardware mode.
    steps->push_back ({ 400, [outDir, awaited] (MainComponent& self)
    {
        auto* const strip0 = self.consoleView != nullptr ? self.consoleView->getStripComponent (0) : nullptr;
        if (strip0 == nullptr || ! strip0->openHardwareInsertForCapture())
            return;
        requestFrame (*awaited, outDir, "pl-04-hw-insert", "the hardware insert panel",
                      [strip0] (const std::string& path) { return strip0->captureHardwareInsert (path); });
    } });
    steps->push_back ({ 1000, [] (MainComponent& self)
    {
        if (auto* strip0 = self.consoleView != nullptr ? self.consoleView->getStripComponent (0) : nullptr)
            strip0->closeHardwareInsertForCapture();
    } });
    // The plug-in picker on a made-up effect list, capture mode scanning nothing.
    steps->push_back ({ 400, [outDir, awaited] (MainComponent&)
    {
        const auto row = [] (const char* name, const char* maker, const char* category)
        {
            PluginDescriptor d;
            d.name = name; d.manufacturer = maker; d.category = category;
            d.formatName = "VST3"; d.version = "1.0";
            return d;
        };
        std::vector<PluginDescriptor> rows {
            row ("Ambience",           "Smartelectronix", "Reverb"),
            row ("TAL-Chorus-LX",      "TAL",             "Modulation"),
            row ("Dragonfly Hall",     "Michael Willis",  "Reverb"),
            row ("Calf Vintage Delay", "Calf",            "Delay"),
            row ("ZamComp",            "Zam Audio",       "Dynamics"),
            row ("x42 Convolver",      "Robin Gareus",    "Reverb")
        };
        auto builtinRows = builtin::descriptorRows (/*instruments*/ false);
        rows.insert (rows.end(), std::make_move_iterator (builtinRows.begin()), std::make_move_iterator (builtinRows.end()));
        if (! pluginpicker::openStandInPicker (std::move (rows)))
            return;
        requestFrame (*awaited, outDir, "pl-01-plugin-picker", "the plugin picker",
                      [] (const std::string& path) { return pluginpicker::capturePickerFrame (path); });
    } });
    steps->push_back ({ 1000, [] (MainComponent&) { pluginpicker::closePicker(); } });
    steps->push_back ({ 400, [outDir, awaited] (MainComponent& self)
    {
        requestFrame (*awaited, outDir, "qg-02-audio-settings", "the audio settings panel",
                      [&self] (const std::string& path) { return self.openAudioSettingsForCapture (path); });
    } });
    steps->push_back ({ 1500, [] (MainComponent& self) { self.closeAudioSettings(); } });
    // Quitting with the startup panel still up is the point: dismissing it would run the
    // launch follow-ups the harness has already been past for a whole session.
    steps->push_back ({ 400, [outDir, awaited] (MainComponent& self)
    {
        requestFrame (*awaited, outDir, "qg-01-startup", "the startup panel",
                      [&self] (const std::string& path) { return self.openStartupForCapture (path); });
    } });
    steps->push_back ({ 1500, [] (MainComponent&) {} });

    juce::Component::SafePointer<MainComponent> safeThis (this);
    auto runFrom = std::make_shared<std::function<void (std::size_t)>>();
    // The runner holds itself weakly and the pending timer holds it strongly, so it
    // lives exactly as long as it has a step left. Capturing it strongly inside itself
    // would be a cycle that never frees.
    std::weak_ptr<std::function<void (std::size_t)>> weakRunner = runFrom;
    auto readyDeadline = std::make_shared<std::chrono::steady_clock::time_point>();
    *runFrom = [safeThis, steps, awaited, consoleCapture, readyDeadline, weakRunner] (std::size_t index)
    {
        auto* const self = safeThis.getComponent();
        const auto finish = [&]
        {
            if (self != nullptr && consoleCapture->suspendedProcessing)
                self->engine.resumeProcessing();
           #if DUSKSTUDIO_HAS_NATIVE_UI
            if (self != nullptr && consoleCapture->failed)
                if (const auto target = consoleCaptureTarget (self->consoleView.get()))
                    target->window.captureNextFrameTo ({});
           #endif
            if (! consoleCapture->failed)
                std::fprintf (stderr, "[Dusk Studio/capture] done\n");
            juce::JUCEApplication::getInstance()->quit();
        };
        if (self == nullptr || index >= steps->size())
        {
            finish();
            return;
        }
        if (! awaited->empty())
        {
            const auto now = std::chrono::steady_clock::now();
            const bool waiting = std::any_of (awaited->begin(), awaited->end(), [now] (const AwaitedFrame& frame)
            {
                return now < frame.deadline && ! frameWritten (frame.path);
            });
            if (waiting)
            {
                if (auto runner = weakRunner.lock())
                    dusk::Timer::callAfterDelay (kFramePollMs, [runner, index] { (*runner) (index); });
                return;
            }
            for (const auto& frame : *awaited)
                if (! frameWritten (frame.path))
                {
                    std::fprintf (stderr, "[Dusk Studio/capture] %s: no frame within %d seconds\n",
                                  frame.figure.c_str(), static_cast<int> (kFrameTimeout.count()));
                    if (frame.required) consoleCapture->failed = true;
                }
            awaited->clear();
            if (consoleCapture->failed)
            {
                finish();
                return;
            }
        }
        const auto& step = (*steps)[index];
        if (step.ready && ! step.ready (*self))
        {
            const auto now = std::chrono::steady_clock::now();
            if (*readyDeadline == std::chrono::steady_clock::time_point {})
                *readyDeadline = now + kFrameTimeout;
            if (now < *readyDeadline)
            {
                if (auto runner = weakRunner.lock())
                    dusk::Timer::callAfterDelay (kFramePollMs, [runner, index] { (*runner) (index); });
                return;
            }
            if (step.requiredFigure != nullptr)
            {
                std::fprintf (stderr, "[Dusk Studio/capture] %s: the expected X11 console frame did not draw within %d seconds\n",
                              step.requiredFigure, static_cast<int> (kFrameTimeout.count()));
                consoleCapture->failed = true;
                finish();
                return;
            }
        }
        *readyDeadline = {};
        step.run (*self);
        if (consoleCapture->failed)
        {
            finish();
            return;
        }
        const auto next = index + 1;
        const int delay = next < steps->size() ? (*steps)[next].delayMs : 0;
        if (auto runner = weakRunner.lock())
            dusk::Timer::callAfterDelay (delay, [runner, next] { (*runner) (next); });
    };
    (*runFrom) (0);
}
} // namespace duskstudio
