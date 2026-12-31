#include "MainComponent.h"
#include "ModalColours.h"
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>  // std::getenv (DUSKSTUDIO_USE_OOP_PLUGINS)
#include <cstring>
#include "AppConfig.h"
#if __has_include("BinaryData.h")
 #include "BinaryData.h"
 #define DUSKSTUDIO_HAS_BINARY_ICON 1
#else
 #define DUSKSTUDIO_HAS_BINARY_ICON 0
#endif
#include "DuskFileBrowser.h"
#include "SaveTargetChecks.h"
#include "SessionOpenAlerts.h"
#include "LocalTimeText.h"
#include "AuxView.h"
#include "BounceDialog.h"
#include "RenderInProgress.h"
#include "PluginScanModal.h"
#include "PluginPickerHelpers.h"
#include "../engine/PluginSearchPaths.h"
#include "ShortcutsPanel.h"
#include "SupportersPanel.h"
#include "MidiBindingsPanel.h"
#include "SelfTestPanel.h"
#include "UpdateChecker.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "AuxLaneComponent.h"
 #include "imgui/AudioEditorView.h"
 #include "imgui/PianoRollView.h"
 #include "imgui/AudioSettingsView.h"
 #include "imgui/StartupView.h"
 #include "imgui/VirtualKeyboardView.h"
 #include "NativeNotepadWindow.h"
 #include "imgui/DuskPanelWindow.h"
 #include "imgui/PanelCover.h"
#endif
#include "NativeEditorEmbedScale.h"
#include "DuskContextMenu.h"
#include "DuskComboBox.h"
#include "../session/MidiBindings.h"
#include "ConsoleView.h"
#include "EditModeToolbar.h"   // EditModeToolbar::labelFor for the snap-resolution label
#include "CursorOverlay.h"
#include "DimOverlay.h"
#include "DuskAlerts.h"
#include "EmbeddedModal.h"
#include "PlatformWindowing.h"
#include "TunerOverlay.h"
#include "../session/SessionTemplates.h"
#include "MasteringView.h"
#include "SystemStatusBar.h"
#include "TapeStrip.h"
#include "TrackMoveUndo.h"
#include "MiniTimelineStrip.h"
#include "MissingSoundfontFiles.h"
#include "TransportBar.h"
#include "../session/ChannelEqMarking.h"
#include "../session/MarkerEditActions.h"
#include "../session/ParamEditAction.h"
#include "../session/RegionEditActions.h"
#include "../session/RecentSessions.h"
#include "../session/SavedLv2States.h"
#include "../session/SessionBackups.h"
#include "../session/SessionSerializer.h"
#include "../foundation/AtomicFile.h"
#include "../session/UnreferencedAudio.h"
#include "../engine/FileImporter.h"
#include "../engine/PlaybackEngine.h"
#include "../engine/PluginStateDiagnostics.h"
#include "../engine/ShutdownPhases.h"
#include "ImportTargetPicker.h"
#include "DpImportDialog.h"
#include "../engine/DpImporter.h"
#include "../engine/DpAligner.h"
#include "../engine/audiofile/FileReader.h"
#include "../engine/audiofile/FileWriter.h"
#include "../engine/midi/MidiFileReader.h"
#include "../engine/sfz/SfzLibraryService.h"
#include "../foundation/AppConfigDir.h"
#include "../foundation/AppMusicDir.h"
#include "../foundation/PlanarBuffer.h"
#include "../foundation/Text.h"
#include <algorithm>
#include <filesystem>
#include <optional>
#include <utility>

namespace duskstudio
{
namespace
{
template <typename T>
inline T jlimit (T lo, T hi, T value) noexcept { return std::clamp (value, lo, std::max (lo, hi)); }
// UTF-8-safe bridges across the RecentSessions (std::filesystem) boundary -
// native narrow conversions lose non-ASCII paths on Windows.
juce::File toFile (const std::filesystem::path& p)
{
    return juce::File (juce::String::fromUTF8 (p.u8string().c_str()));
}

std::filesystem::path toPath (const juce::File& f)
{
    return std::filesystem::u8path (f.getFullPathName().toStdString());
}

// A backup that is not kept never fails the save it belongs to.
void reportSessionBackups (const sessionbackups::Result& result)
{
    for (const auto& failure : result.failures)
        std::fprintf (stderr, "[Dusk Studio/MainComponent] a session backup step failed (\"%s\": %s).\n",
                      failure.path.u8string().c_str(), failure.error.message().c_str());
}

// The session folder a session file opens from: a backup's is the folder its
// backups folder is in, any other file's the folder it is in.
std::filesystem::path sessionFolderFor (const std::filesystem::path& sessionJson)
{
    if (auto folder = sessionbackups::sessionFolderOf (sessionJson)) return *folder;
    return sessionJson.parent_path();
}

bool isBackupOf (const std::filesystem::path& file, const std::filesystem::path& sessionDir)
{
    const auto folder = sessionbackups::sessionFolderOf (file);
    return folder && savecheck::isSameLocation (*folder, sessionDir);
}

juce::Array<juce::File> toFileArray (const std::vector<std::filesystem::path>& paths)
{
    juce::Array<juce::File> out;
    for (auto& p : paths) out.add (toFile (p));
    return out;
}

// Posted, so that a session load can finish drawing before the alert covers it.
void postAlert (std::string title, std::string body)
{
    dusk::callAsync ([title = std::move (title), body = std::move (body)] { alerts::info (title, body); });
}

// One alert for the slots a restore or reactivation left offline and one for the
// plug-ins that run without files they use.
void postPluginRestoreAlerts (const std::vector<AudioEngine::PluginLoadFailure>& failures)
{
    std::string offline, incomplete;
    for (const auto& failure : failures)
        (failure.loaded ? incomplete : offline)
            += "    " + pluginstate::restoreFailureLine (failure.location, failure.pluginName,
                                                         failure.format, failure.reason) + "\n";

    if (! offline.empty())
        postAlert ("Plug-in unavailable",
                   "These plug-ins could not be loaded, restored, or reactivated and are "
                   "offline. Saved references and state were preserved where available:\n\n"
                   + offline
                   + "\nResolve the reported error. For a saved-state failure, correct the "
                     "plug-in installation or compatibility issue and reload the session. "
                     "For a device or render-rate failure, restore a supported audio setting "
                     "or remove and reload the plug-in.");
    if (! incomplete.empty())
        postAlert ("Missing plug-in files",
                   "These plug-ins loaded with their saved settings, but without every "
                   "file they use:\n\n"
                   + incomplete
                   + "\nPut a file shown with its folder back there and open the session "
                     "again. Load any other file again in the plug-in.");
}

// Note count and rendered length for the import picker's file card. False when
// the file does not parse, which each caller reports its own way.
bool peekMidiSummary (const juce::File& file, ImportTargetPicker::FileSummary& summary)
{
    midi::MidiFileReader reader;
    if (! reader.readFile (toPath (file)))
        return false;

    int noteCount = 0;
    std::int64_t maxTick = 0;
    for (const auto& track : reader.tracks())
        for (const auto& ev : track)
        {
            if (ev.isNoteOn()) ++noteCount;
            maxTick = std::max (maxTick, ev.tick);
        }

    const int ppq = reader.timeFormat();
    summary.numMidiNotes = noteCount;
    if (ppq <= 0)
        summary.lengthTicks = 0;   // SMPTE division: maxTick is frame-based, not beats
    else if (ppq == kMidiTicksPerQuarter)
        summary.lengthTicks = maxTick;
    else
        summary.lengthTicks = (std::int64_t) std::llround (
            (double) maxTick * (double) kMidiTicksPerQuarter / (double) ppq);
    return true;
}

#if DUSKSTUDIO_HAS_NATIVE_UI
// Where the embedded notepad child sits inside the top-level window, in
// logical coordinates. The native child's geometry and the dim overlay's
// click-outside test are the same rectangle in two coordinate spaces.
juce::Rectangle<int> notepadChildBounds (const juce::Component& topLevel)
{
    // A window narrower than the margin would otherwise centre a negative
    // extent, which offsets the origin instead of shrinking the child.
    return topLevel.getLocalBounds().withSizeKeepingCentre (
        std::clamp (topLevel.getWidth() - 32, 0, (int) NativeNotepadWindow::kPreferredWidth),
        std::clamp (topLevel.getHeight() - 32, 0, (int) NativeNotepadWindow::kPreferredHeight));
}

NativeNotepadWindow::EmbeddedGeometry notepadGeometryFor (const juce::Component& topLevel)
{
    const auto geometry = embedscale::childGeometryFor (topLevel, notepadChildBounds (topLevel));
    return { geometry.x, geometry.y, geometry.width, geometry.height, geometry.scale };
}
#endif

// Shared helpers for the file-import flow (both menu-driven and
// drag-and-drop). Lives at file scope so the TapeStrip drop callback
// wired up in the MainComponent ctor can reference them.

// Background worker for the DP-song bulk import: mixdown alignment plus every
// fragment decode/convert runs here so a large song doesn't wedge the message
// thread for minutes. NO session access - the outcomes are applied on the
// message thread in MainComponent::finishDpImport once `done` flips. Cancel
// deletes the WAVs already produced (nothing references them until apply).
class DpImportJob final : public juce::Thread
{
public:
    struct TrackOutcome
    {
        int index = -1;
        bool imported = false;
        juce::String skipReason;                       // set when !imported
        duskstudio::fileimport::AudioImportResult res; // valid when imported
    };

    // stereoCombineFn = makeStereoTempWav, injected because that helper is
    // defined at namespace scope below this anonymous namespace.
    DpImportJob (dp::SongScan s, double sessionSr, juce::File audioDirIn,
                 std::array<bool, Session::kNumTracks> frozenTracks,
                 bool wantTimeline,
                 std::function<juce::File (const juce::File&, const juce::File&)> stereoCombineFn)
        : juce::Thread ("Dusk Studio DP import"),
          scan (std::move (s)), sr (sessionSr), audioDir (std::move (audioDirIn)),
          frozen (frozenTracks), importTimeline (wantTimeline),
          stereoCombine (std::move (stereoCombineFn)) {}

    // Never force-kill: importAudio streams a fragment in bounded chunks, so
    // the wait is seconds at worst, and a killed thread would leak a
    // half-written WAV with the writer still open.
    ~DpImportJob() override
    {
        signalThreadShouldExit();
        waitForThreadToExit (-1);
    }

    void run() override
    {
        const int n = std::min ((int) scan.tracks.size(), Session::kNumTracks);
        placeAt.assign ((size_t) n, 0);

        // Timeline placement: song.sys clip offsets first, mixdown onset
        // alignment for anything song.sys didn't place.
        if (importTimeline)
        {
            const double songSr = scan.sampleRate > 0.0 ? scan.sampleRate : sr;
            for (int i = 0; i < n; ++i)
            {
                const auto ss = scan.tracks[(size_t) i].timelineStart;
                if (ss > 0)
                {
                    placeAt[(size_t) i] = (std::int64_t) std::llround ((double) ss * sr / songSr);
                    ++placedCount;
                }
            }
            if (scan.hasMixdown && ! threadShouldExit())
            {
                std::vector<juce::File> sources;
                sources.reserve ((size_t) n);
                for (int i = 0; i < n; ++i)
                    sources.push_back (scan.tracks[(size_t) i].fragment.mono1);
                const auto al = dp::alignToMixdown (scan.mixdownFile, sources);
                for (int i = 0; i < n && i < (int) al.size(); ++i)
                    if (placeAt[(size_t) i] == 0 && al[(size_t) i].placed
                        && ! al[(size_t) i].fullLength && al[(size_t) i].positionSeconds > 0.0)
                    {
                        placeAt[(size_t) i] = (std::int64_t) std::llround (
                            al[(size_t) i].positionSeconds * sr);
                        ++placedCount;
                    }
            }
        }

        for (int i = 0; i < n && ! threadShouldExit(); ++i)
        {
            const auto& it   = scan.tracks[(size_t) i];
            const auto& frag = it.fragment;
            TrackOutcome out;
            out.index = i;

            if (frozen[(size_t) i])
            {
                out.skipReason = it.name + ": target track is frozen (unfreeze to import)";
                outcomes.push_back (std::move (out));
                continue;
            }

            juce::File src, tmp;
            const int channels = frag.stereo ? 2 : 1;
            if (frag.stereo)
            {
                tmp = stereoCombine (frag.mono1, frag.mono2);
                if (tmp == juce::File())
                {
                    out.skipReason = it.name + ": could not combine stereo halves";
                    outcomes.push_back (std::move (out));
                    continue;
                }
                src = tmp;
            }
            else
            {
                src = frag.mono1;
            }

            duskstudio::fileimport::AudioImportRequest req;
            req.source            = src;
            req.audioDir          = audioDir;
            req.trackIndex        = i;
            req.sessionSampleRate = sr;
            req.targetChannels    = channels;
            req.timelineStart     = placeAt[(size_t) i];

            out.res = duskstudio::fileimport::importAudio (req);
            if (tmp != juce::File()) tmp.deleteFile();
            if (out.res.ok) out.imported = true;
            else            out.skipReason = it.name + ": " + out.res.errorMessage;
            outcomes.push_back (std::move (out));

            progress.store ((float) (i + 1) / (float) std::max (1, n),
                             std::memory_order_relaxed);
        }

        if (threadShouldExit())
        {
            for (auto& o : outcomes)
                if (o.imported) o.res.region.file.deleteFile();
            outcomes.clear();
            cancelled.store (true, std::memory_order_release);
        }
        done.store (true, std::memory_order_release);
    }

    dp::SongScan scan;
    double       sr;
    juce::File   audioDir;
    std::array<bool, Session::kNumTracks> frozen;
    bool importTimeline;
    std::function<juce::File (const juce::File&, const juce::File&)> stereoCombine;

    // Written by run(), read on the message thread strictly after `done`.
    std::vector<std::int64_t> placeAt;
    int placedCount = 0;
    std::vector<TrackOutcome> outcomes;

    std::atomic<float> progress  { 0.0f };
    std::atomic<bool>  done      { false };
    std::atomic<bool>  cancelled { false };
};

// Progress body for the DP-import modal: bar + cancel, 20 Hz poll of the
// job's atomics. Fires onFinished exactly once on the message thread when
// the worker flips `done`.
class DpImportProgressPanel final : public juce::Component, private dusk::Timer
{
public:
    explicit DpImportProgressPanel (DpImportJob& j) : job (j), bar (value)
    {
        title.setText ("Importing DP-24/32 session...", juce::dontSendNotification);
        title.setFont (juce::Font (juce::FontOptions (14.0f, juce::Font::bold)));
        title.setColour (juce::Label::textColourId, juce::Colour (modalcolours::argb (modalcolours::text, 0xffe8e8e8)));
        addAndMakeVisible (title);
        bar.setColour (juce::ProgressBar::backgroundColourId, juce::Colour (modalcolours::argb (modalcolours::field, 0xff101012)));
        bar.setColour (juce::ProgressBar::foregroundColourId, juce::Colour (0xff5fa8ff));
        addAndMakeVisible (bar);
        cancelButton.setColour (juce::TextButton::buttonColourId, juce::Colour (modalcolours::argb (modalcolours::button, 0xff202024)));
        cancelButton.setColour (juce::TextButton::textColourOffId, juce::Colour (modalcolours::argb (modalcolours::text, 0xffd0d0d0)));
        cancelButton.onClick = [this]
        {
            job.signalThreadShouldExit();
            cancelButton.setEnabled (false);
        };
        addAndMakeVisible (cancelButton);
        startTimerHz (20);
    }

    // The base timer dtor runs after these members are gone; a 20 Hz tick landing
    // in that window would read the freed job reference.
    ~DpImportProgressPanel() override { stopTimer(); }

    std::function<void()> onFinished;

    void paint (juce::Graphics& g) override { g.fillAll (juce::Colour (modalcolours::argb (modalcolours::panel, 0xff202024))); }
    void resized() override
    {
        auto area = getLocalBounds().reduced (16);
        title.setBounds (area.removeFromTop (24));
        area.removeFromTop (10);
        bar.setBounds (area.removeFromTop (22));
        area.removeFromTop (12);
        cancelButton.setBounds (area.removeFromTop (28).removeFromRight (110));
    }

private:
    void timerCallback() override
    {
        value = (double) job.progress.load (std::memory_order_relaxed);
        if (job.done.load (std::memory_order_acquire) && ! notified)
        {
            notified = true;
            stopTimer();
            if (onFinished) onFinished();
        }
    }

    DpImportJob& job;
    double value = 0.0;
    juce::Label title;
    juce::ProgressBar bar;
    juce::TextButton cancelButton { "Cancel" };
    bool notified = false;
};

// Route every import-error alert through the in-window Dusk alert
// modal. The free function pulls the active top-level so existing
// call sites don't need to thread a Component reference through.
void showImportError (const juce::String& title, const juce::String& message)
{
    if (auto* tlw = juce::TopLevelWindow::getActiveTopLevelWindow())
    {
        if (auto* dw = dynamic_cast<juce::DocumentWindow*> (tlw))
            if (auto* content = dw->getContentComponent())
            {
                showDuskAlert (*content, title, message);
                return;
            }
    }
    // No top-level to host the in-window alert (headless / shutdown paths
    // only). A native AlertWindow here would be the one separate-window
    // dialog left in the app - and on a headless path it can't be seen
    // anyway. Log instead; the assert makes a reachable-in-normal-use
    // regression loud in debug builds.
    std::fprintf (stderr, "[Dusk Studio] %s: %s\n",
                  title.toRawUTF8(), message.toRawUTF8());
    jassertfalse;
}
} // namespace

// Tracks the top-level window so AuxView's editor hosts (separate X11
// toplevels on Linux/Wayland) can follow the main window across the
// screen. Override targets ComponentMovementWatcher protected virtuals.
namespace
{
// Dusk Studio-styled "save changes before quitting?" panel hosted by
// MainComponent::quitModal via EmbeddedModal. Three actions: Save (writes
// session.json or pops the Save As chooser, then quits on success),
// Don't Save (quits immediately, autosave keeps the changes for next
// launch's recovery prompt), Cancel (just dismisses).
class QuitConfirmDialog final : public juce::Component
{
public:
    QuitConfirmDialog (juce::String title = "Save changes before quitting?",
                       juce::String body  =
                           "Your session has unsaved changes since the last manual save. "
                           "If you don't save, those changes are discarded.")
    {
        setTitle (title);
        setDescription (body);
        titleLabel.setText (title, juce::dontSendNotification);
        titleLabel.setFont (juce::Font (juce::FontOptions (18.0f, juce::Font::bold)));
        titleLabel.setColour (juce::Label::textColourId, juce::Colour (modalcolours::argb (modalcolours::text, 0xffe8e8e8)));
        addAndMakeVisible (titleLabel);

        bodyLabel.setText (body, juce::dontSendNotification);
        bodyLabel.setFont (juce::Font (juce::FontOptions (13.0f)));
        bodyLabel.setColour (juce::Label::textColourId, juce::Colour (modalcolours::argb (modalcolours::text, 0xffc0c0c8)));
        bodyLabel.setJustificationType (juce::Justification::topLeft);
        bodyLabel.setMinimumHorizontalScale (1.0f);
        addAndMakeVisible (bodyLabel);

        styleAccent (saveButton);
        styleNeutral (dontSaveButton);
        styleNeutral (cancelButton);

        saveButton    .onClick = [this] { if (onSave)     onSave(); };
        dontSaveButton.onClick = [this] { if (onDontSave) onDontSave(); };
        cancelButton  .onClick = [this] { if (onCancel)   onCancel(); };

        addAndMakeVisible (saveButton);
        addAndMakeVisible (dontSaveButton);
        addAndMakeVisible (cancelButton);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (modalcolours::argb (modalcolours::panel, 0xff1a1a20)));
        g.setColour (juce::Colour (modalcolours::argb (modalcolours::border, 0xff2a2a32)));
        g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), 6.0f, 1.0f);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (24);
        titleLabel.setBounds (area.removeFromTop (28));
        area.removeFromTop (10);
        bodyLabel.setBounds (area.removeFromTop (60));

        // Right-aligned button row, primary action on the right (Save).
        auto buttonRow = area.removeFromBottom (36);
        const int btnW = 110;
        saveButton    .setBounds (buttonRow.removeFromRight (btnW));
        buttonRow.removeFromRight (8);
        dontSaveButton.setBounds (buttonRow.removeFromRight (btnW));
        buttonRow.removeFromRight (8);
        cancelButton  .setBounds (buttonRow.removeFromRight (90));
    }

    std::function<void()> onSave;
    std::function<void()> onDontSave;
    std::function<void()> onCancel;

private:
    static void styleAccent (juce::TextButton& b)
    {
        b.setColour (juce::TextButton::buttonColourId, juce::Colour (modalcolours::argb (modalcolours::accent, 0xff4a7c9e)));
        b.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    }
    static void styleNeutral (juce::TextButton& b)
    {
        b.setColour (juce::TextButton::buttonColourId, juce::Colour (modalcolours::argb (modalcolours::button, 0xff2a2a30)));
        b.setColour (juce::TextButton::textColourOffId, juce::Colour (modalcolours::argb (modalcolours::text, 0xffe0e0e0)));
    }

    juce::Label      titleLabel;
    juce::Label      bodyLabel;
    juce::TextButton saveButton    { "Save" };
    juce::TextButton dontSaveButton { "Don't Save" };
    juce::TextButton cancelButton  { "Cancel" };
};

// Autosave recovery prompt. Replaces juce::AlertWindow::showAsync which
// rendered the native question-mark dialog and didn't match the rest
// of the app's modal styling. Same three actions: Recover (load the
// newer autosave), Load (load the saved session, autosave is discarded
// by the next manual save), Cancel (bail out of the load entirely).
class AutosaveRecoveryDialog final : public juce::Component
{
public:
    AutosaveRecoveryDialog (const juce::File& sessionDir,
                              const juce::Time& autosaveTime,
                              const juce::Time& savedTime)
    {
        setTitle ("Recover from autosave?");
        titleLabel.setText (getTitle(), juce::dontSendNotification);
        titleLabel.setFont (juce::Font (juce::FontOptions (18.0f, juce::Font::bold)));
        titleLabel.setColour (juce::Label::textColourId, juce::Colour (modalcolours::argb (modalcolours::text, 0xffe8e8e8)));
        addAndMakeVisible (titleLabel);

        bodyLabel.setText (
            "An autosave file is newer than the saved session at\n"
            + sessionDir.getFullPathName()
            + "\n\nAutosave:  " + localMinuteText (static_cast<std::time_t> (autosaveTime.toMilliseconds() / 1000)).c_str()
            + "\nSaved:        " + localMinuteText (static_cast<std::time_t> (savedTime.toMilliseconds() / 1000)).c_str()
            + "\n\nDusk Studio probably exited unexpectedly. "
              "Recover the newer autosave, or load the saved session and "
              "discard it?",
            juce::dontSendNotification);
        bodyLabel.setFont (juce::Font (juce::FontOptions (13.0f)));
        bodyLabel.setColour (juce::Label::textColourId, juce::Colour (modalcolours::argb (modalcolours::text, 0xffc0c0c8)));
        bodyLabel.setJustificationType (juce::Justification::topLeft);
        bodyLabel.setMinimumHorizontalScale (1.0f);
        addAndMakeVisible (bodyLabel);

        recoverButton .setColour (juce::TextButton::buttonColourId,  juce::Colour (modalcolours::argb (modalcolours::accent, 0xff4a7c9e)));
        recoverButton .setColour (juce::TextButton::textColourOffId, juce::Colours::white);
        loadButton    .setColour (juce::TextButton::buttonColourId,  juce::Colour (modalcolours::argb (modalcolours::button, 0xff2a2a30)));
        loadButton    .setColour (juce::TextButton::textColourOffId, juce::Colour (modalcolours::argb (modalcolours::text, 0xffe0e0e0)));
        cancelButton  .setColour (juce::TextButton::buttonColourId,  juce::Colour (modalcolours::argb (modalcolours::button, 0xff2a2a30)));
        cancelButton  .setColour (juce::TextButton::textColourOffId, juce::Colour (modalcolours::argb (modalcolours::text, 0xffe0e0e0)));

        recoverButton.onClick = [this] { const auto action = onRecover; if (action) action(); };
        loadButton   .onClick = [this] { const auto action = onLoad;    if (action) action(); };
        cancelButton .onClick = [this] { const auto action = onCancel;  if (action) action(); };

        addAndMakeVisible (recoverButton);
        addAndMakeVisible (loadButton);
        addAndMakeVisible (cancelButton);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (modalcolours::argb (modalcolours::panel, 0xff1a1a20)));
        g.setColour (juce::Colour (modalcolours::argb (modalcolours::border, 0xff2a2a32)));
        g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), 6.0f, 1.0f);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (24);
        titleLabel.setBounds (area.removeFromTop (28));
        area.removeFromTop (10);
        bodyLabel.setBounds (area.removeFromTop (140));

        auto buttonRow = area.removeFromBottom (36);
        recoverButton.setBounds (buttonRow.removeFromRight (160));
        buttonRow.removeFromRight (8);
        loadButton   .setBounds (buttonRow.removeFromRight (170));
        buttonRow.removeFromRight (8);
        cancelButton .setBounds (buttonRow.removeFromRight (90));
    }

    std::function<void()> onRecover;
    std::function<void()> onLoad;
    std::function<void()> onCancel;

private:
    juce::Label      titleLabel;
    juce::Label      bodyLabel;
    juce::TextButton recoverButton { "Recover autosave" };
    juce::TextButton loadButton    { "Load saved session" };
    juce::TextButton cancelButton  { "Cancel" };
};
} // namespace

MasteringShell MainComponent::makeMasteringShell()
{
    MasteringShell shell;
    shell.size = [this] { return std::array<int, 2> { masteringBounds[2], masteringBounds[3] }; };
    shell.geometry = [this] (const mastering::Rect& r) -> MasteringShell::Placement
    {
        juce::Component* top = getTopLevelComponent();
        if (top == nullptr) return {};
        const juce::Rectangle<int> area { masteringBounds[0] + r.x, masteringBounds[1] + r.y, r.w, r.h };
        const auto g = embedscale::childGeometryFor (*top, top->getLocalArea (this, area));
        return { { g.x, g.y, g.width, g.height, g.scale }, g.nativeParent };
    };
    shell.shown = [this] { return masteringBounds[2] > 0 && masteringBounds[3] > 0 && shownInLayout (*this); };
    shell.uncovered = [] { return ! PluginEditorHider::hasActiveSurface(); };
    shell.windowFocused = [this]
    {
        juce::ComponentPeer* peer = getPeer();
        return peer != nullptr && peer->isFocused();
    };
    shell.forwardKey = [this] (const std::string& description)
    {
        forwardKeyToShell (description, [this] { return ! tearingDown && masteringPageShowing(); });
    };
    shell.shortcut = [] (imgui::ShellShortcut shortcut) { dispatchShellShortcut (shortcut); };
    shell.showMenu = [this] (dusk::MenuModel menu, float x, float y)
    {
        if (! masteringPageShowing()) return;
        showContextMenu (std::move (menu), *this, masteringBounds[0] + static_cast<int> (std::lround (x)),
                         masteringBounds[1] + static_cast<int> (std::lround (y)));
    };
    // Closing a list puts back the surfaces it hid, which must not happen inside the
    // frame of the window that was pressed.
    shell.pressed = []
    {
        dusk::callAsync ([]
        {
            DuskComboBox::dismissOpenListForOutsidePress();
            dismissContextMenu();
        });
    };
    // Native teardown can leave OS focus empty while the framework still reports the
    // covering popup as focused.
    shell.panelClosed = []
    {
        const auto& modals = EmbeddedModal::activeModalStack();
        if (modals.empty()) return;
        if (juce::Component* body = modals.back()->getBody())
        {
            if (juce::ComponentPeer* peer = body->getPeer(); peer != nullptr && ! peer->isFocused())
                peer->grabFocus();
            if (! body->hasKeyboardFocus (true))
                body->grabKeyboardFocus();
        }
    };
    shell.sessionDirectory = [this] { return toPath (session.getSessionDirectory()); };
    shell.source = [this] { return toPath (session.mastering().sourceFile); };
    shell.setSource = [this] (const std::filesystem::path& file) { session.mastering().sourceFile = toFile (file); };
    return shell;
}

std::array<int, 4> MainComponent::masteringPageArea() const
{
    return masteringBounds;
}

bool MainComponent::masteringPageShowing() const
{
    return masteringBounds[2] > 0 && masteringBounds[3] > 0 && isShowing();
}

MainComponent::MainComponent()
{
    // Accessibility floor - screen readers announce the root view as
    // "Dusk Studio mixer" instead of "Component". Tab navigation across
    // strips is enabled per-strip via setWantsKeyboardFocus on each
    // ChannelStripComponent in resized().
    setTitle ("Dusk Studio mixer");
    setDescription ("24-channel portastudio-style mixer");

    // JUCE's TooltipWindow never disables click interception, and ours is
    // parented in-window and anchored into the menu row - every visible tip
    // was an always-on-top click shield over the stage tabs / bank buttons /
    // transport ("I have to click twice"). Tips are display-only; let every
    // click pass through to what's underneath.
    tooltipWindow.setInterceptsMouseClicks (false, false);

    juce::LookAndFeel::setDefaultLookAndFeel (&lookAndFeel);

   #if DUSKSTUDIO_HAS_OOP_PLUGINS
    // Plugins run IN-PROCESS by default. On Linux/XWayland the out-of-process
    // editor path (cross-process XEmbed) is structurally unreliable - the
    // compositor fights X11 reparenting - and in-process hosting gives instant,
    // correct plugin editors with the lowest CPU/latency. The trade-off is
    // crash isolation: a misbehaving plugin can take down the app instead of
    // just a child. Opt back into the OOP sandbox with
    // DUSKSTUDIO_USE_OOP_PLUGINS=1. Read once at startup - flipping mid-session
    // would require reloading every plugin to pick up the new mode.
    {
        const char* env = std::getenv ("DUSKSTUDIO_USE_OOP_PLUGINS");
        const bool enableOop = (env != nullptr && env[0] == '1' && env[1] == '\0');
        engine.getPluginManager().setOopEnabled (enableOop);
    }
   #endif

    // Optional plugin scan on launch. Per-machine setting (AppConfig);
    // default off. Synchronous - blocks the message thread for a few
    // Push the user's persisted Stop-behavior preference into the session
    // atom so AudioEngine::pressStop reads the right policy on the first Stop
    // after launch. The audio settings panel's combo updates this same atom
    // when the user changes the dropdown.
    session.stopBehavior.store ((int) appconfig::getStopBehavior(),
                                  std::memory_order_relaxed);
    engine.setMidiSoftTakeover (appconfig::getMidiSoftTakeover());
    engine.setRecordingLatencyOffsetSamples (appconfig::getRecordingLatencyOffsetSamples());

    // Plugin scan-on-startup is deferred (see resized() ->
    // maybeStartStartupPluginScan): it runs on a background thread behind a
    // progress modal once the window is on screen, so a full plugin folder
    // doesn't make the app look frozen on launch.

    startUnsavedSessionIn (defaultSessionsFolder());

    // Top-of-window menu bar drives File / View / Settings actions. Replaces the
    // old row of TextButtons (Audio settings... / Save / Save As... / etc).
    menuBar.setModel (this);
    addAndMakeVisible (menuBar);

    for (juce::TextButton* button : { &recordingStageBtn, &mixingStageBtn, &masteringStageBtn, &auxStageBtn })
    {
        button->setClickingTogglesState (true);
        button->setRadioGroupId (1001);
    }
    // TransportBar must be added BEFORE the stage tabs + bank buttons so
    // those overlay controls naturally render on top in JUCE's child
    // z-order. Constructing + addAndMakeVisible'ing it here means we
    // don't have to call toFront() per-resize for every overlay child.
    transportBar = std::make_unique<TransportBar> (engine);
    transportBar->onTunerToggle = [this] { toggleTuner(); };
    transportBar->onVirtualKeyboardToggle = [this] { toggleVirtualKeyboard(); };
    transportBar->onNotepadToggle = [this] { toggleNotepad(); };
    transportBar->onTapeStripToggle = [this] (bool expanded)
    {
        // Collapse each track strip's EQ + COMP into popup buttons while the
        // TIMELINE view is up - without this the fader and bus assigns get
        // pushed off the bottom of the strip and become unusable.
        setTimelineVisible (expanded);
    };
    addAndMakeVisible (transportBar.get());

    // isCommandDown() is Cmd on macOS, Ctrl elsewhere - keep the hint in sync.
   #if JUCE_MAC
    const juce::String modKey = "Cmd";
   #else
    const juce::String modKey = "Ctrl";
   #endif
    recordingStageBtn.setTooltip ("Recording stage - press " + modKey + "+1");
    mixingStageBtn   .setTooltip ("Mixing stage - press " + modKey + "+2");
    masteringStageBtn.setTooltip ("Mastering stage - press " + modKey + "+3");
    auxStageBtn      .setTooltip ("Aux send / return stage - press " + modKey + "+4");
    recordingStageBtn.setConnectedEdges (juce::Button::ConnectedOnRight);
    mixingStageBtn   .setConnectedEdges (juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight);
    masteringStageBtn.setConnectedEdges (juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight);
    auxStageBtn      .setConnectedEdges (juce::Button::ConnectedOnLeft);
    recordingStageBtn.onClick = [this] { switchToStage (AudioEngine::Stage::Recording); };
    mixingStageBtn   .onClick = [this] { switchToStage (AudioEngine::Stage::Mixing); };
    auxStageBtn      .onClick = [this] { switchToStage (AudioEngine::Stage::Aux); };
    masteringStageBtn.onClick = [this] { switchToStage (AudioEngine::Stage::Mastering); };
    addAndMakeVisible (recordingStageBtn);
    addAndMakeVisible (mixingStageBtn);
    addAndMakeVisible (auxStageBtn);
    addAndMakeVisible (masteringStageBtn);
    recordingStageBtn.setToggleState (true, juce::dontSendNotification);  // Recording is the workflow default

    // SNAP / zoom-out / zoom-in / fit cluster. Pulled out of TapeStrip
    // to free the ruler band; placed in the header row between the
    // rightmost bank button and the tuner button (transport bar).
    for (juce::TextButton* button : { &hdrZoomOutBtn, &hdrZoomInBtn, &hdrZoomFitBtn, &hdrSnapBtn, &hdrSnapResBtn, &hdrChaseBtn })
        button->setMouseClickGrabsKeyboardFocus (false);
    transportBar->onAppearanceChange = [this]
    {
        const bool light = transportBar->usesLightColours();
        const auto styleHdrPill = [light] (juce::TextButton& b, std::uint32_t on = 0xff3f5870)
        {
            b.setColour (juce::TextButton::buttonColourId, juce::Colour (light ? 0xffe9edef : 0xff262630));
            b.setColour (juce::TextButton::buttonOnColourId, juce::Colour (on));
            b.setColour (juce::TextButton::textColourOffId, juce::Colour (light ? 0xff20282d : 0xffd0d0d4));
            b.setColour (juce::TextButton::textColourOnId, juce::Colours::white);
        };
        styleHdrPill (hdrZoomOutBtn);
        styleHdrPill (hdrZoomInBtn);
        styleHdrPill (hdrZoomFitBtn);
        styleHdrPill (hdrSnapBtn);
        styleHdrPill (hdrSnapResBtn);
        styleHdrPill (hdrChaseBtn, 0xff406030);
        for (const std::unique_ptr<juce::TextButton>& btn : bankButtons)
        {
            btn->setColour (juce::TextButton::buttonColourId, juce::Colour (light ? 0xffe9edef : 0xff202024));
            btn->setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffd0a060));
            btn->setColour (juce::TextButton::textColourOffId, light ? juce::Colour (0xff20282d) : juce::Colours::lightgrey);
            btn->setColour (juce::TextButton::textColourOnId, juce::Colour (0xff121214));
        }

        // Stage selector - segmented look. The active stage gets a brighter
        // fill so the user always knows where they are, at saturations that
        // give each one the same weight.
        const auto styleStageButton = [] (juce::TextButton& b, std::uint32_t on)
        {
            b.setColour (juce::TextButton::buttonColourId,
                         juce::Colour (modalcolours::argb (modalcolours::button, 0xff202024)));
            b.setColour (juce::TextButton::buttonOnColourId, juce::Colour (on));
            b.setColour (juce::TextButton::textColourOffId,
                         juce::Colour (modalcolours::argb (modalcolours::muted, 0xff909094)));
            b.setColour (juce::TextButton::textColourOnId, juce::Colours::white);
        };
        styleStageButton (recordingStageBtn, 0xffd03030);   // red, like REC
        styleStageButton (mixingStageBtn,    0xff5a8ad0);   // mix-desk blue
        styleStageButton (auxStageBtn,       0xff6e5ad0);   // aux indigo-violet
        styleStageButton (masteringStageBtn, 0xff8a5ad0);   // mastering purple
        // Dim, so the session-name readout doesn't compete with the menu bar
        // and system meters for visual priority.
        statusLabel.setColour (juce::Label::textColourId,
                               juce::Colour (modalcolours::argb (modalcolours::muted, 0xff909094)));
        if (tapeStrip != nullptr) tapeStrip->refreshColours();
        repaint();
    };
    transportBar->onAppearanceChange();
    hdrZoomOutBtn.setTooltip ("Zoom out (-)");
    hdrZoomInBtn .setTooltip ("Zoom in (=)");
    hdrZoomFitBtn.setTooltip ("Zoom to fit (0)");
    hdrZoomOutBtn.onClick = [this]
    {
        if (tapeStrip != nullptr) tapeStrip->zoomByFactor (1.0f / 1.25f);
    };
    hdrZoomInBtn.onClick = [this]
    {
        if (tapeStrip != nullptr) tapeStrip->zoomByFactor (1.25f);
    };
    hdrZoomFitBtn.onClick = [this]
    {
        if (tapeStrip != nullptr) tapeStrip->zoomFit();
    };
    addAndMakeVisible (hdrZoomOutBtn);
    addAndMakeVisible (hdrZoomInBtn);
    addAndMakeVisible (hdrZoomFitBtn);

    // Grid snap toggle + resolution. Gates every tape-strip region / marker /
    // loop / tempo drag (SnapHelpers no-op when session.snapToGrid is false).
    hdrSnapBtn.setClickingTogglesState (true);
    hdrSnapBtn.setTooltip ("Snap region edits, markers, loop / punch and tempo points to the grid");
    hdrSnapBtn.onClick = [this]
    {
        session.snapToGrid = hdrSnapBtn.getToggleState();
        refreshSnapUi();
        if (tapeStrip != nullptr) tapeStrip->repaint();
    };
    hdrSnapResBtn.setTooltip ("Grid resolution used when Snap is on");
    hdrSnapResBtn.onClick = [this] { showSnapResolutionMenu(); };
    addAndMakeVisible (hdrSnapBtn);
    addAndMakeVisible (hdrSnapResBtn);

    // Chase toggle - green when on, matching the audio / MIDI editors.
    hdrChaseBtn.setClickingTogglesState (true);
    hdrChaseBtn.setToggleState (appconfig::getFollowPlayheadDefault(), juce::dontSendNotification);
    hdrChaseBtn.setTooltip ("Scroll the timeline to follow the playhead during playback");
    hdrChaseBtn.onClick = [this]
    {
        if (tapeStrip != nullptr) tapeStrip->setChaseEnabled (hdrChaseBtn.getToggleState());
    };
    addAndMakeVisible (hdrChaseBtn);
    refreshSnapUi();

    // Bank-button row is rebuilt by syncBankButtons() each layout pass
    // (visible only when the window can't fit all 24 strips at min
    // width). Sits on a row directly below the stage selector so the
    // channel strips inside ConsoleView get the full body height.

    // Save / Save As / Open / Mixdown / Bounce / Audio settings now live in
    // the menu bar - see getMenuForIndex() and menuItemSelected() below.

    statusLabel.setJustificationType (juce::Justification::centredLeft);
    // Full path attached as tooltip via setStatusForPath.
    statusLabel.setFont (juce::Font (juce::FontOptions (11.5f)));
    setStatusForPath ("Session", session.getSessionDirectory());
    addAndMakeVisible (statusLabel);

    systemStatusBar = std::make_unique<SystemStatusBar> (engine);
    addAndMakeVisible (systemStatusBar.get());

    // Read the user's persisted "tape strip expanded by default"
    // preference from AppConfig (per-machine setting in the General
    // settings panel). Default off so the strips get full vertical
    // room unless the user explicitly opted in.
    tapeStripExpanded = appconfig::getTapeStripExpandedDefault();
    tapeStrip = std::make_unique<TapeStrip> (session, engine);
    tapeStrip->setVisible (tapeStripExpanded);
    tapeStrip->setChaseEnabled (appconfig::getFollowPlayheadDefault());
    tapeStrip->onMidiRegionDoubleClicked  = [this] (int t, int r) { openPianoRoll   (t, r); };
    tapeStrip->onAudioRegionDoubleClicked = [this] (int t, int r) { openAudioEditor (t, r); };
    tapeStrip->onTrackTakesClicked        = [this] (int t, int doubleClickMs)
    {
        openAudioEditorOnTakes (t);
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (audioEditorShowing())
            audioEditorDimArmedAt = std::chrono::steady_clock::now() + std::chrono::milliseconds (doubleClickMs);
       #else
        (void) doubleClickMs;
       #endif
    };
    // consoleView is rebuilt on session load, so look it up per click.
    tapeStrip->onTrackLabelClicked = [this] (int t) { if (consoleView != nullptr) consoleView->focusStrip (t); };
    tapeStrip->onTrackMoveDropped = [this] (const TrackMovePlan& plan, int dragged) { dropTrackMove (plan, dragged); };
    engine.onBeforeTracksMove = [this] (const TrackMovePlan& plan) { closeForTrackMove (plan); };
    engine.onTracksMoved = [this] (const TrackMovePlan& plan) { followTrackMove (plan); };
    engine.onBeforeRecordCommit = [this] (std::uint32_t capturedTracks)
    {
        const juce::Component::SafePointer<MainComponent> safeThis (this);
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (audioEditorView != nullptr && audioEditorTrackIdx >= 0 && audioEditorTrackIdx < Session::kNumTracks
            && (capturedTracks & (std::uint32_t { 1 } << audioEditorTrackIdx)) != 0)
            audioEditorView->yieldDragToRecordCommit();
        const int rollTrack = pianoRoll != nullptr ? pianoRollTrackIdx : -1;
        const bool rollCaptured = rollTrack >= 0 && rollTrack < Session::kNumTracks
                               && (capturedTracks & (std::uint32_t { 1 } << rollTrack)) != 0;
        if (rollCaptured)
        {
            pianoRoll->yieldDragToRecordCommit();
            pianoRollWindow->wake();
        }
        const auto rollGeneration = pianoRollGeneration;
        const auto rollEdits = rollCaptured ? session.track (rollTrack).midiRegions.edits() : 0u;
        const bool mergeCapture = engine.getRecordManager().isMidiMergeCapture();
        dusk::callAsync ([safeThis, rollCaptured, rollGeneration, rollTrack, rollEdits, mergeCapture]
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;
            self->refreshImportPickers();
            if (! mergeCapture && rollCaptured && self->pianoRollShowing() && self->pianoRollGeneration == rollGeneration
                && self->pianoRollTrackIdx == rollTrack
                && self->session.track (rollTrack).midiRegions.edits() != rollEdits)
            {
                self->pianoRoll->showCommittedRegion();
                self->pianoRollWindow->wake();
            }
        });
       #else
        dusk::callAsync ([safeThis]
        { if (auto* self = safeThis.getComponent()) self->refreshImportPickers(); });
       #endif
    };
    engine.recoveryFolderForMidi = [this] { return prepareMidiRecoveryFolder(); };
    engine.journalFolderForMidi = [this] { return prepareMidiJournalFolder(); };
    engine.setMidiRecoveryFailureSink ([safe = SafePointer<MainComponent> (this)]
                                       (int trackNumber, const std::filesystem::path& path, std::error_code error)
    {
        if (auto* self = safe.getComponent()) self->showMidiRecoveryFailure (trackNumber, path, error);
    });
    engine.onMidiPassCommitted = [this] (int trackIndex, int regionIndex)
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (pianoRollShowing() && pianoRollTrackIdx == trackIndex)
        {
            pianoRoll->showCommittedRegion (regionIndex);
            pianoRollWindow->wake();
        }
       #endif
        refreshImportPickers();
    };
    tapeStrip->onFilesDropped = [this] (juce::Array<juce::File> files,
                                          std::int64_t timelineStart,
                                          int trackHint)
    {
        if (! engine.getTransport().isStopped())
        {
            showImportError ("Import",
                              "Stop playback before importing files.");
            return;
        }
        if (files.size() > 1)
            openMultiImportPicker (std::move (files), timelineStart);
        else
            enqueueImports (std::move (files), timelineStart, trackHint);
    };
    addChildComponent (tapeStrip.get());

    // Song-map ribbon shown only when the tape strip is collapsed (resized()
    // owns its bounds + visibility from tapeStripExpanded / fullscreen state).
    miniTimeline = std::make_unique<MiniTimelineStrip> (session, engine);
    addChildComponent (miniTimeline.get());
    // Double-clicking a marker on the mini strip renames it (same flow as the
    // tape strip's marker rename, so undo + the modal are shared).
    miniTimeline->onMarkerEdit = [this] (int idx)
    {
        if (tapeStrip != nullptr) tapeStrip->promptRenameMarker (idx, "Rename marker");
    };

    // Sync the transport-bar TAPE toggle with the collapsed default.
    if (transportBar != nullptr)
        transportBar->setTapeStripExpanded (tapeStripExpanded);

    // Intentionally NO auto-load on startup. Standard DAW behavior is to
    // start with a fresh session and require the user to explicitly Load. The
    // previous best-effort auto-load of ~/Music/Dusk Studio/Untitled/session.json
    // was confusing - settings (master fader, mutes, etc.) silently persisted
    // across launches. The startup dialog (launchStartupDialog) offers
    // New / Open Recent / Browse instead.

    consoleView = std::make_unique<ConsoleView> (session, engine);
    addAndMakeVisible (consoleView.get());
    // Propagate the persisted timeline-expanded state: tapeStrip visibility +
    // the transport toggle were set above, but the console strips' compact
    // mode wasn't - without this they start full-height even when the timeline
    // is expanded on launch.
    consoleView->setStripsCompactMode (tapeStripExpanded);
    consoleView->setOnStripFocusRequested ([this] (int t)
    {
        if (tapeStrip != nullptr) tapeStrip->setSelectedTrack (t);
    });

    // Initial stage is Recording (engine default + recordingStageBtn
    // toggled on) - sync strip controls so the first paint shows
    // input / IN / ARM / PRINT instead of aux sends. switchToStage()
    // handles subsequent changes.
    consoleView->setStripsMixingMode (engine.getStage() == AudioEngine::Stage::Mixing);

    // Auto-size to screen: prefer the reference size (1440x1280) but shrink to
    // fit smaller displays. The ConsoleView itself reflows responsively.
    const int kPreferredW = 1440;
    const int kPreferredH = 1280;
    const int kTopBarH    = 32 + 8 + 16;  // settings button + status row + outer padding

    int w = kPreferredW;
    int h = kPreferredH;
    if (auto* primary = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
    {
        const auto userArea = primary->userArea;
        w = std::min (kPreferredW, userArea.getWidth()  - 24);
        h = std::min (kPreferredH, userArea.getHeight() - 24);
    }

    int minContentW = consolelayout::responsiveMinimumMainComponentWidth();
    int minContentH = 480 + kTopBarH;
   #if defined(__APPLE__)
    // The same on-screen floor as the window's resize limits, so a first launch
    // at a large UI scale still fits the display.
    const double zoom = std::max (1.0, embedscale::globalScale());
    minContentW = (int) std::ceil (minContentW / zoom);
    minContentH = (int) std::ceil (minContentH / zoom);
   #endif
    w = std::max (w, minContentW);
    h = std::max (h, minContentH);

    // Gate the startup plugin scan BEFORE setSize(): setSize drives a
    // synchronous resized() -> maybeStartStartupPluginScan(), and if the
    // dialog-pending flag isn't set yet that call latches startupScanTriggered
    // and shows the scan modal over the still-blank canvas, defeating the
    // startup-dialog gate. We're pending iff the picker will actually appear:
    // no DUSKSTUDIO_LOAD_SESSION and no DUSKSTUDIO_SKIP_STARTUP_DIALOG, and
    // neither of the two harnesses whose work the picker would sit on top of.
    const char* const loadSessionPath = std::getenv ("DUSKSTUDIO_LOAD_SESSION");
    const bool willLoadSession = (loadSessionPath != nullptr && *loadSessionPath);
    startupDialogPending = (! willLoadSession
                            && std::getenv ("DUSKSTUDIO_SKIP_STARTUP_DIALOG") == nullptr
                            && std::getenv ("DUSKSTUDIO_CAPTURE_DIR") == nullptr
                            && std::getenv ("DUSKSTUDIO_RUN_SCENARIOS") == nullptr);

    setSize (w, h);

    // Dev affordance for screenshot / xdotool flows: set DUSKSTUDIO_START_STAGE=mastering
    // to land in Mastering at startup. No-op in normal use.
    if (auto envStage = std::getenv ("DUSKSTUDIO_START_STAGE"))
    {
        const juce::String s (envStage);
        if (s.equalsIgnoreCase ("mastering"))
            switchToStage (AudioEngine::Stage::Mastering);
        else if (s.equalsIgnoreCase ("recording"))
            switchToStage (AudioEngine::Stage::Recording);
    }

    // Receive keyboard input - needed for Ctrl+Z / Ctrl+Y. Children
    // (text editors, sliders) still grab focus when interacted with;
    // this just ensures clicks on empty canvas land here.
    setWantsKeyboardFocus (true);

    // Register as the global focus-restore target for EmbeddedModal.
    // Every embedded popup / alert / combo / context menu calls back
    // here on close so transport-key hotkeys (spacebar, R) keep
    // working without the user needing to click the canvas first.
    EmbeddedModal::focusRestoreTarget() = this;

    // Route the MIDI-Learn right-click menu through our in-window renderer
    // instead of a native juce::PopupMenu (which flashes / mis-dismisses on
    // X11 + Wayland). Set once; lives for the app's lifetime.
    midilearn::setLearnMenuShowHook ([] (const juce::PopupMenu& menu, juce::Component& target)
    {
        duskstudio::showContextMenu (menu, target);
    });

    // Surface a "can't record" reason (no armed track / no device) as an
    // in-window alert instead of only logging it to stderr. Covers every
    // record trigger - on-screen Record, the R key, and the MCU Record
    // button - since they all funnel through engine.record().
    engine.setRecordBlockedSink ([this] (juce::String msg)
    {
        showDuskAlert (*this, "Cannot record", msg);
    });

    // Hot-unplug (H5): surface the runtime device-lost message in-window
    // instead of only logging it. Distinct title from the startup alert below.
    engine.setDeviceLostAlertSink ([this] (std::string msg)
    {
        showDuskAlert (*this, "Audio device disconnected", msg);
    });

    // A rate the device was moved to from outside. The message already says
    // what that does to the session's recordings, so the mismatch nag in
    // timerCallback stays quiet until the rates agree again.
    engine.setDeviceRateChangedSink ([this] (std::string msg)
    {
        warnedSampleRateMismatch = true;
        showDuskAlert (*this, "Sample rate changed", msg);
    });

    // Surface deferred session restores and later device/render-rate
    // reactivation failures through the same detailed in-window path used by
    // immediate restores.
    engine.setPluginRestoreAlertSink (postPluginRestoreAlerts);

    // The notepad and an embedded modal must never share the window (see
    // beforeModalShown). The notepad saves whenever it closes, so the alerts
    // that can fire over it - sample-rate mismatch, device lost - take it back
    // rather than open where nobody can see or click them.
    EmbeddedModal::beforeModalShown() = [this]
    {
        yieldNotepadWindow();
       #if DUSKSTUDIO_HAS_NATIVE_UI
        closeNativePanelsForModal();
       #endif
    };

    // Startup: if the saved audio device was in use (held by PipeWire / JACK /
    // another DAW), the engine ctor already tried to fall back to a working one.
    // Tell the user what happened - switched to another device, or left with
    // none - with a route into Audio Settings. Deferred so it paints over the
    // main window, not a blank canvas. consume clears it (one-shot).
    if (auto deviceMsg = engine.consumeStartupDeviceMessage(); deviceMsg.isNotEmpty())
    {
        juce::Component::SafePointer<MainComponent> safeThis (this);
        dusk::callAsync ([safeThis, deviceMsg]
        {
            if (auto* self = safeThis.getComponent())
                showDuskConfirm (*self, "Audio device unavailable", deviceMsg,
                                 "Open Audio Settings", [self] { self->openAudioSettings (SettingsStart::audio); },
                                 "Continue", [] {});
        });
    }

    // Defer the startup dialog to the next message-loop tick so the main
    // window paints first - otherwise the dialog can pop up over a blank
    // canvas. SafePointer guards the case where the user closes the app
    // before the message loop catches up to the queued lambda.
    // DUSKSTUDIO_SKIP_STARTUP_DIALOG=1 bypasses the picker for screenshot /
    // xdotool flows.
    // DUSKSTUDIO_LOAD_SESSION=/path/to/session.json bypasses the startup
    // dialog and loads the named session immediately. Useful for
    // benchmarking the load path (the [Dusk Studio/Load] timing line ends
    // up in the parent terminal) and for scripted reproductions of
    // user-reported regressions.
    juce::Component::SafePointer<MainComponent> safeThis (this);

    // DUSKSTUDIO_QUIT_AFTER_MS=<ms>[,<ms>...] asks for a quit through the real
    // shutdown sequence after each delay, so a scripted run exits the way the
    // titlebar X does and prints the same phase markers. A second value lands on
    // the shutdown latch, which is the re-entry path.
    const auto armScriptedQuit = [safeThis]
    {
        const char* const spec = std::getenv ("DUSKSTUDIO_QUIT_AFTER_MS");
        if (spec == nullptr) return;

        for (const char* field = spec;;)
        {
            char* end = nullptr;
            errno = 0;
            const long ms = std::strtol (field, &end, 10);
            if (end != field && (*end == ',' || *end == '\0')
                && errno != ERANGE && ms >= 0 && ms <= INT_MAX)
                dusk::Timer::callAfterDelay ((int) ms, [safeThis]
                {
                    if (safeThis != nullptr) safeThis->requestQuit();
                });
            const char* const comma = std::strchr (field, ',');
            if (comma == nullptr) break;
            field = comma + 1;
        }
    };

    // startupDialogPending was already set before setSize() above (so the
    // scan-kicking resized() saw the gate); the routing here just decides what
    // the first tick does. Capture and scenario runs suppress the picker too -
    // its modal would overlay their work (mirrors the same guards in the scan
    // path).
    //
    // The last branch is not a no-op: only the picker's dismissal hands
    // keyboard focus to the canvas, so a route that shows no picker leaves the
    // window with nothing focused, and every shortcut in the manual is dead
    // until the user happens to click the canvas.
    {
        const std::string pathStr (willLoadSession ? loadSessionPath : "");
        const bool wantsPicker = ! willLoadSession
                              && std::getenv ("DUSKSTUDIO_SKIP_STARTUP_DIALOG") == nullptr
                              && std::getenv ("DUSKSTUDIO_CAPTURE_DIR") == nullptr
                              && std::getenv ("DUSKSTUDIO_RUN_SCENARIOS") == nullptr;

        dusk::callAsync ([safeThis, pathStr, loadsSession = willLoadSession, wantsPicker,
                          armScriptedQuit]
        {
            auto* const self = safeThis.getComponent();
            if (self == nullptr) return;

            if (loadsSession)
            {
                self->loadSessionFromJson (juce::File (pathStr),
                                           [armScriptedQuit] (bool) { armScriptedQuit(); });
            }
            else if (wantsPicker)
            {
                self->launchStartupDialog();
            }
            else
            {
                self->focusMainCanvas();
            }
        });
    }

    // DUSKSTUDIO_CAPTURE_DIR=/path drives the screenshot-capture harness:
    // synthesise a demo session, snapshot each documented view / strip /
    // modal into that directory, then quit. Suppress the startup plugin
    // scan so its modal doesn't overlay the shots; delay so the window is
    // shown + laid out before the first snapshot.
    if (const char* capDir = std::getenv ("DUSKSTUDIO_CAPTURE_DIR");
        capDir != nullptr && *capDir)
    {
        // The startup scan is suppressed in maybeStartStartupPluginScan() via
        // the same env var (resized() can fire mid-ctor, so a member flag set
        // here would be too late).
        juce::String dirStr (capDir);
        dusk::Timer::callAfterDelay (1500, [safeThis, dirStr]
        {
            if (safeThis != nullptr)
                safeThis->captureScreenshots (juce::File (dirStr));
        });
    }

    // The GUI half of the scenario suite. Same shape as the capture hook above:
    // the app leaves a gui selection alone so the window can come up, and the
    // run starts once it has. The picker and the startup scan are suppressed for
    // any DUSKSTUDIO_RUN_SCENARIOS.
    if (const char* scenarioSpec = std::getenv ("DUSKSTUDIO_RUN_SCENARIOS");
        scenarioSpec != nullptr && std::strncmp (scenarioSpec, "gui", 3) == 0)
    {
        std::string spec (scenarioSpec);
        dusk::Timer::callAfterDelay (1500, [safeThis, spec]
        {
            if (safeThis != nullptr) safeThis->runGuiScenarios (spec);
        });
    }

    // With no session to load there is nothing for the quit to be relative to,
    // so it counts from here instead.
    if (! willLoadSession)
        armScriptedQuit();

    // Cross-OS cursor overlay. Mounted last so it sits above every
    // other MainComponent child + paints the Grab / Cut / Draw glyph
    // at the mouse position. The editors push their local mouse
    // position to it via callbacks (component-to-component conversion
    // via the JUCE tree - Wayland's screen coords are broken for
    // Desktop::getMousePosition / Component::getScreenPosition, so
    // we cannot rely on screen-space polling).
    cursorOverlay = std::make_unique<CursorOverlay>();
    addAndMakeVisible (cursorOverlay.get());
    // Size it now - setSize() above already ran resized() before this overlay
    // existed, so without this it sits at 0x0 (invisible glyph) until the
    // first window resize.
    cursorOverlay->setBounds (getLocalBounds());

    // Feed the TapeStrip's Grab/Cut pointer into the overlay - same sink the
    // audio/MIDI editors use. Without this the strip hides the native cursor
    // but nothing paints the glyph, so the pointer vanishes over the lanes.
    if (tapeStrip != nullptr)
    {
        tapeStrip->onMouseMovedForCursor =
            [this] (juce::Component& src, juce::Point<int> localInSrc, EditMode m,
                    juce::Range<int> cutLine)
            {
                if (cursorOverlay != nullptr)
                    cursorOverlay->setMousePosition (src, localInSrc, m, cutLine);
            };
        tapeStrip->onMouseExitedForCursor =
            [this] { if (cursorOverlay != nullptr) cursorOverlay->clearMousePosition(); };
    }

    // Autosave heartbeat. Writes session.json.autosave next to the canonical
    // session.json on the configured cadence. The write is atomic (temp + rename),
    // so even a kill during the timer fire never leaves a half-written autosave.
    startTimer (appconfig::getAutosaveIntervalSeconds() * 1000);

    // Seed the dirty-compare baseline for the bootstrap "Untitled" session so
    // edits to a brand-new, never-saved session are caught at quit instead of
    // only after the first autosave (the quit check skips when this is
    // empty). saveSessionTo / finishLoadingSessionFrom reseed it on Save As /
    // load; an async startup-dialog load just overwrites this blank baseline.
    if (lastSavedSessionJson.isEmpty())
        setLastSavedSessionJson (SessionSerializer::serialize (session));
}

MainComponent::~MainComponent()
{
    tearingDown = true;
    pluginpicker::closeForShutdown();
    stopTimer();   // halt autosave before tearing down engine / session
    guiRun.reset();
    // The engine can commit a final take after this component's members die.
    engine.recoveryFolderForMidi = [folder = prepareMidiRecoveryFolder()] { return folder; };
    engine.journalFolderForMidi = {};
    engine.setMidiRecoveryFailureSink ({});
    releaseMidiJournalFolder();
    engine.setPluginRestoreAlertSink ({});
    engine.setDeviceRateChangedSink ({});
    engine.onBeforeTracksMove = nullptr;
    engine.onTracksMoved = nullptr;
    engine.onBeforeRecordCommit = nullptr;
    engine.onMidiPassCommitted = nullptr;

    // Drop the modal hook before anything else: its closure holds a raw this,
    // and the teardown below can still raise an alert.
    EmbeddedModal::beforeModalShown() = nullptr;

    // The notepad owns its own DGL application and embedded native child. Drop it
    // while the main peer and message loop are still alive, and suppress its
    // normal close callback because the component is already being destroyed.
    dismissNotepad (false);

    // Close every plugin editor window (real top-level juce::DocumentWindows
    // with their own native X11 peers) BEFORE the rest of the UI cascade
    // tears down. Without this, ChannelStripComponent destructors run
    // their dropPluginEditor() inside Mutter's own teardown of our main
    // window, which on Linux/Wayland race-crashes the compositor. Belt-
    // and-suspenders for any quit path that doesn't go through
    // requestQuit's onSave / onDontSave handlers above (e.g. SIGTERM,
    // window-manager-initiated kill).
    if (consoleView != nullptr)
        consoleView->dropAllPluginEditors (NativeEditorTeardown::LeakForExit);

    // Aux native editors (CLAP, LV2, VST3) need the same early teardown while the
    // main peer + message loop are still alive. beginSafeShutdown() does this, but
    // a quit path that skips it (SIGTERM / WM kill) must still tear them down here
    // rather than leave them for the late ~AuxView cascade.
    if (auxView != nullptr)
        auxView->dropAllNativeEditors (NativeEditorTeardown::LeakForExit);

    // Sidecar flush for abnormal quit paths that bypass requestQuit's combined
    // session/notepad dirty prompt. Normal Save and Don't Save paths have
    // already cleared notepadDirty before reaching destruction.
    (void) saveNotepadNow();

    // Force-delete any modal body we launched, synchronously. close()
    // would defer body destruction to the next message-loop tick - but
    // the dispatch loop has already exited on this path, so the deferred
    // lambda would run AFTER our AudioEngine + AudioDeviceManager are
    // gone. SelfTestPanel's destructor removes listeners from the engine and the
    // device manager; PluginScanModal's stops a worker that calls into the
    // engine-owned PluginManager; BounceDialog's cancels + joins a BounceEngine
    // rendering through the engine; DpImportProgressPanel holds a
    // DpImportJob& and a 20 Hz timer, so a leaked body outlives the job
    // it polls. All of those must run while the engine is still alive.
    // No body callback can be on the stack here (the dtor runs from app
    // shutdown), so in-place destruction is safe.
    midiBindingsModal    .closeAndDeleteBodyNow();
    selfTestModal        .closeAndDeleteBodyNow();
    mixdownModal         .closeAndDeleteBodyNow();
    masteringView.reset();
    bounceModal          .closeAndDeleteBodyNow();
    scanModal            .closeAndDeleteBodyNow();
    quitModal            .closeAndDeleteBodyNow();
    recoveryModal        .closeAndDeleteBodyNow();
    openFailureModal     .closeAndDeleteBodyNow();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The settings view listens to the engine and the device manager, so its window
    // goes down here rather than waiting for a deferred teardown that would run after
    // both are gone.
    audioSettingsHandOff = nullptr;
    audioSettingsWindow.reset();
    audioSettingsDim.reset();
    virtualKeyboardView = nullptr;
    virtualKeyboardWindow.reset();
    virtualKeyboardDim.reset();
    // The editor's view reads the session and the engine every frame and owns
    // waveform workers, so it goes before either.
    audioEditorView = nullptr;
    audioEditorWindow.reset();
    audioEditorDim.reset();
    pianoRoll = nullptr;
    pianoRollWindow.reset();
    pianoRollDim.reset();
   #endif
    importTargetModal    .closeAndDeleteBodyNow();
    shortcutsModal       .closeAndDeleteBodyNow();
    supportersModal      .closeAndDeleteBodyNow();
    dpImportProgressModal.closeAndDeleteBodyNow();
    filebrowser::closeForShutdown();

    // Intentionally NO auto-save here. Standard DAW behavior is to require
    // an explicit Save before exit. The previous auto-save on destruct
    // paired with auto-load on construct caused settings (master fader
    // position, mutes, etc.) to silently persist across launches. Use the
    // Save button when you want to keep state.

    juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
}

void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (modalcolours::argb (modalcolours::panel, 0xff0d0d0f)));
}

bool MainComponent::keyPressed (const juce::KeyPress& key)
{
    auto& um = engine.getUndoManager();
    const auto mods    = key.getModifiers();
    const int keyCode  = key.getKeyCode();
    int        code    = keyCode;
    // On this Linux/X11 (JUCE-wayland) build getKeyCode() returns the actual
    // XLookupString glyph, so unmodified letters arrive lowercase ('m', not
    // 'M') and every uppercase comparison below would silently miss. Normalise
    // ASCII letters to uppercase - a no-op on macOS/Windows where getKeyCode()
    // is already uppercase. Brackets / digits / symbols are untouched.
    if (code >= 'a' && code <= 'z') code -= ('a' - 'A');
    const bool cmd     = mods.isCommandDown();   // Ctrl on Linux/Windows, Cmd on macOS
    const bool shift   = mods.isShiftDown();
    const bool escape  = code == juce::KeyPress::escapeKey;
    const bool left    = code == juce::KeyPress::leftKey;
    const bool right   = code == juce::KeyPress::rightKey;

    if (escape && tapeStrip != nullptr && tapeStrip->cancelTrackMoveDrag())
        return true;

   #if DUSKSTUDIO_HAS_NATIVE_UI
    const auto description = key.getTextDescription().toStdString();
    const auto character = static_cast<std::uint32_t> (key.getTextCharacter());
    auto* const nativeDialog = EmbeddedModal::topNativeDialog();
    if (nativeDialog != nullptr && nativeDialog->offerKey (description, character, keyCode))
        return true;
    // A backdrop click can leave the window holding the keyboard over a decision.
    if (alerts::offerKey (description, character))
        return true;
   #endif

    // Should an open modal's body lose the keyboard to this canvas, Escape
    // still closes it, taken bare as the modal's own handler takes it.
    if (escape && ! mods.isAnyModifierKeyDown() && EmbeddedModal::escapeTopModal())
        return true;

   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The virtual keyboard's layout plays wherever its keys arrive: here whenever
    // its child does not have the keyboard, and on macOS for every command chord,
    // which reaches the window before the child.
    if (virtualKeyboardWindow != nullptr
        && virtualKeyboardWindow->takeKeptKey (description, character))
        return true;
   #endif

    // With a modal open a key gets here passed up by its body, sent on by its
    // forwarder, or straight from the window once a click on the dim or a native
    // child has taken the keyboard from the body. A native panel's keys come here
    // the same way whenever its child does not hold the keyboard, which on Windows
    // is always. Only the transport keys and the session shortcuts act behind a
    // dialog, and nothing does while a prompt deciding the session's fate is up.
   #if DUSKSTUDIO_HAS_NATIVE_UI
    const auto panelKeys = imgui::DuskPanelWindow::openShellKeys();
   #else
    const auto panelKeys = imgui::PanelShellKeys::all;
   #endif
    const bool modalUp = ! EmbeddedModal::activeModalStack().empty();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // A press beside the startup dialog leaves it up and the window with the keyboard.
    if (! modalUp && startupWindow != nullptr
        && startupWindow->takeKeptKey (description, character))
        return true;
    if (! modalUp && auxView != nullptr && engine.getStage() == AudioEngine::Stage::Aux)
        if (auto* lane = auxView->getLaneComponent (auxView->getActiveLane());
            lane != nullptr && lane->offerPanelKey (description, character, keyCode))
            return true;
    if (! modalUp && audioSettingsWindow != nullptr
        && audioSettingsWindow->offerShellKey (description, character))
        return true;
    if (! modalUp && masteringView != nullptr && masteringPageShowing()
        && masteringView->offerPanelKey (description, character))
        return true;
    if (! modalUp && consoleView != nullptr
        && consoleView->offerKey (description, character))
        return true;
   #endif
    // The tuner and the virtual keyboard cover the window as a dialog does and keep
    // the same keys, each closing on the key that opened it, U or K, or Escape.
    const bool noMods  = ! cmd && ! shift && ! mods.isAltDown();
    if (tuner != nullptr && ! modalUp && noMods && (escape || code == 'U'))
    {
        closeTuner();
        return true;
    }
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (virtualKeyboardWindow != nullptr && virtualKeyboardWindow->isOpen() && ! modalUp && noMods
        && (escape || code == 'K'))
    {
        closeVirtualKeyboard();
        return true;
    }
    if (pianoRollShowing() && pianoRoll != nullptr && ! pianoRollForwardingKey
        && ! modalUp && (panelKeys == imgui::PanelShellKeys::all
            || (virtualKeyboardWindow != nullptr && virtualKeyboardWindow->isOpen())))
    {
        if (pianoRollWindow->offerShellKey (description, character))
            return true;
        const auto now = std::chrono::steady_clock::now();
        const bool repeat = description == editorKeyHeld && now - editorKeyHeldAt < std::chrono::seconds (1);
        editorKeyHeld = description;
        editorKeyHeldAt = now;
        const bool handled = pianoRoll->handleShellKey (description, repeat);
        pianoRollWindow->wake();
        if (handled) return true;
    }
   #endif
    if (modalUp || panelKeys != imgui::PanelShellKeys::all || tuner != nullptr)
    {
        if (code == juce::KeyPress::tabKey && ! cmd && ! mods.isAltDown())
            return ! modalUp || EmbeddedModal::moveFocusWithinTopModal (! shift);
        const bool sessionKey = isModalSessionShortcut (code, cmd, shift, mods.isAltDown());
        const bool panelEscape = escape && ! modalUp && panelKeys == imgui::PanelShellKeys::dialog;
        if (! panelEscape
            && (EmbeddedModal::shortcutsWithheld() || panelKeys == imgui::PanelShellKeys::none
                || ! (isModalForwardableShortcut (key) || sessionKey)))
            return false;
        // A save from a file browser would open another over it, and the flow
        // waiting on the first would never hear back.
        if (sessionKey && code == 'S' && filebrowser::browserOnTop())
            return true;
    }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The audio editor's keys land here whenever its child does not have the
    // keyboard, which on Windows is always. While one of its fields or menus is
    // open every key is the editor's, typed into it; otherwise the editor answers
    // first, Save, Save As and Quit among its answers. Of what it declines the shell
    // takes only the transport keys the child would pass on, Escape, which closes
    // the editor, and '?', whose list replaces it; the timeline behind the dim gets
    // nothing.
    if (audioEditorShowing() && audioEditorView != nullptr)
    {
        if (audioEditorWindow->offerShellKey (description, character))
            return true;
        // A lost release costs at most a second of presses read as repeats.
        const auto now = std::chrono::steady_clock::now();
        const bool repeat = description == editorKeyHeld && now - editorKeyHeldAt < std::chrono::seconds (1);
        editorKeyHeld = description;
        editorKeyHeldAt = now;
        const bool handled = audioEditorView->handleShellKey (description, repeat);
        audioEditorWindow->wake();
        if (handled)
            return true;
        const auto chord = imgui::parseKeyDescription (description);
        const auto shortcut = chord ? imgui::shellShortcutFor (*chord) : std::nullopt;
        const bool passedOn = shortcut && ! audioEditorView->claimsShortcut (*shortcut);
        if (! passedOn && ! escape && key.getTextCharacter() != '?')
            return true;
    }

    // The audio settings panel is a native child window with its own Escape
    // handling, which only runs when that window has the keyboard. On Windows
    // it never takes focus, so every key reaches this handler instead and the
    // panel cannot be dismissed from the keyboard at all. Answering here works
    // wherever the key lands, and lands on the same close path as clicking
    // outside the panel.
    // The built-in unit editors, the compressor editors and the master tape's
    // editor are more such children, so the same branch closes whichever one is
    // showing.
    if (escape)
    {
        if (audioSettingsWindow != nullptr && audioSettingsWindow->isOpen())
        {
            closeAudioSettings();
            return true;
        }
        if (audioEditorShowing())
        {
            closeAudioEditor();
            return true;
        }
        if (consoleView != nullptr && consoleView->closeTopEditor())
            return true;
    }
   #endif

    // Edit-mode shortcuts (Ardour-style). 'G' picks Grab Mode so the
    // user can flip back to move/select after a Range or Cut detour. No
    // modifiers so it never collides with the Cmd+letter clipboard ops.
    if (code == 'G' && noMods)
    {
        session.editMode = EditMode::Grab;
        if (tapeStrip   != nullptr) { tapeStrip->refreshModeCursor(); tapeStrip->repaint(); }
        return true;
    }

    // Bank switching: plain 1 through 8 select the visible channel page. Maps to
    // ConsoleView::setBank which also publishes the active bank to the audio
    // thread so bank-relative MIDI bindings retarget. Out-of-range digits (more
    // banks than the window currently shows) fall through unhandled.
    if (noMods && consoleView != nullptr)
    {
        const int bankIndex = screenPageForDigitKey (code, consoleView->numBanks());
        if (bankIndex >= 0)
        {
            consoleView->setBank (bankIndex);
            return true;
        }
    }

    // Stage switching: Cmd/Ctrl + 1/2/3/4 select Recording / Mixing /
    // Mastering / Aux. Plain digits are bank switching (above).
    if (cmd && ! shift)
    {
        switch (code)
        {
            case '1': switchToStage (AudioEngine::Stage::Recording); return true;
            case '2': switchToStage (AudioEngine::Stage::Mixing);    return true;
            case '3': switchToStage (AudioEngine::Stage::Mastering); return true;
            case '4': switchToStage (AudioEngine::Stage::Aux);       return true;
            default:  break;
        }
    }

    // Shift+Left / Shift+Right mirror the transport Rewind / Forward taps:
    // previous / next marker, with the buttons' stopped-and-empty fallbacks
    // (start of session / last record point). Cmd+arrows are region nudge,
    // plain arrows are strip focus - this claims the remaining pair.
    if (shift && ! cmd && ! mods.isAltDown() && (left || right))
    {
        if (engine.getTransport().isStopped() && session.getMarkers().empty())
        {
            if (left) engine.jumpToZero();
            else      engine.jumpToLastRecordPoint();
        }
        else if (left) engine.jumpToPrevMarker();
        else           engine.jumpToNextMarker();
        return true;
    }

    // Plain Left/Right move the channel-strip focus ring across the 24
    // strips (Recording / Mixing stages), auto-flipping the visible bank at a
    // boundary. The focused strip becomes the A / S / X target. Cmd+arrows are
    // region nudge (handled above), so the unmodified form is free here.
    if (noMods && consoleView != nullptr
        && (key == juce::KeyPress::leftKey || key == juce::KeyPress::rightKey)
        && (engine.getStage() == AudioEngine::Stage::Recording
            || engine.getStage() == AudioEngine::Stage::Mixing))
    {
        consoleView->moveFocus (key == juce::KeyPress::leftKey ? -1 : 1);
        return true;
    }

    // '?' (Shift+/) opens the keyboard-shortcut reference.
    if (key.getTextCharacter() == '?')
    {
        openShortcuts();
        return true;
    }

    // TIMELINE toggle: T (or Cmd/Ctrl + \) shows / hides the tape strip.
    // Mirrors the TransportBar's TIMELINE button so the user can flip the
    // arrangement view without mousing. Plain T is the mnemonic ("Timeline");
    // \\ is the Reaper / Pro Tools-style alias. (Alt+T is MIDI take cycling below.)
    // X11 gives Ctrl+\ a control character for its text, so the key code is
    // what carries the backslash there; other platforms fill in the text.
    if ((code == 'T' && noMods)
        || (cmd && ! shift && (code == '\\' || key.getTextCharacter() == '\\')))
    {
        setTimelineVisible (! tapeStripExpanded);
        return true;
    }

    // MIDI take cycling. Alt+T = forward (next take), Alt+Shift+T = backward,
    // on the selected MIDI region, or the one the piano roll shows while it is
    // open; no-op when there is none or it has no take history. Plain T is the
    // timeline toggle, hence the Alt modifier.
    if (code == 'T' && mods.isAltDown() && ! cmd)
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (pianoRollShowing())
        {
            pianoRoll->followRegionEdits();
            pianoRollWindow->wake();
        }
       #endif
        const bool rollOpen = pianoRoll != nullptr;
        const bool cycled = tapeStrip != nullptr
            && (rollOpen ? tapeStrip->cycleMidiTake (pianoRollTrackIdx, pianoRollRegionIdx, ! shift)
                         : tapeStrip->cycleSelectedMidiTake (! shift));
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (cycled && rollOpen)
        {
            pianoRoll->showSwappedTake();
            pianoRollWindow->wake();
        }
       #endif
        if (cycled)
            return true;
    }

    // TapeStrip zoom: '=' / '+' zoom in, '-' zoom out, '0' fit.
    // Skipped when a modal editor (audio / piano roll) has focus -
    // those have their own zoom keypress paths and grab focus first.
    if (tapeStrip != nullptr && ! audioEditorOpen() && pianoRoll == nullptr)
    {
        const auto ch = key.getTextCharacter();
        if (noMods && (ch == '=' || ch == '+'))
        {
            tapeStrip->zoomByFactor (1.15f);
            return true;
        }
        if (noMods && ch == '-')
        {
            tapeStrip->zoomByFactor (1.0f / 1.15f);
            return true;
        }
        if (noMods && ch == '0')
        {
            tapeStrip->zoomFit();
            return true;
        }
    }

    // Edit: Ctrl/Cmd+Z, Ctrl/Cmd+Shift+Z, Ctrl/Cmd+Y
    if (code == 'Z' && cmd && ! shift) { undoOrRedo (false); return true; }
    if ((code == 'Z' && cmd && shift) || (code == 'Y' && cmd))
    {
        undoOrRedo (true);
        return true;
    }

    // Region clipboard: Ctrl/Cmd+C, Ctrl/Cmd+X, Ctrl/Cmd+V; Delete
    // Each routes through TapeStrip, which owns the selection state. They
    // no-op when nothing's selected (or for paste, when the clipboard's
    // empty), letting the keypress fall through to default handling.
    if (tapeStrip != nullptr)
    {
        if (code == 'C' && cmd && ! shift)
        {
            if (tapeStrip->copySelectedRegion()) return true;
        }
        if (code == 'X' && cmd && ! shift)
        {
            if (tapeStrip->cutSelectedRegion()) return true;
        }
        if (code == 'V' && cmd && ! shift)
        {
            if (tapeStrip->pasteAtPlayhead()) return true;
        }
        if ((key == juce::KeyPress::deleteKey
             || key == juce::KeyPress::backspaceKey)
            && noMods)
        {
            if (tapeStrip->deleteSelectedRegion()) return true;
        }
        // Cmd/Ctrl+E splits the selected region at the playhead - razor
        // without a tool mode. Pro Tools / Ableton convention, uniform with
        // the audio + MIDI editors. No-op when nothing is selected or the
        // playhead is outside the region. (Plain T is the timeline toggle.)
        if (code == 'E' && cmd && ! shift)
        {
            if (tapeStrip->splitSelectedAtPlayhead()) return true;
        }
        // Cmd/Ctrl+D duplicates the selected region. The piano roll's
        // own Cmd+D handler runs first when the modal is open (its
        // keyPressed has priority via JUCE focus), so this only fires
        // for tape-strip selection. Falls through harmlessly when
        // nothing is selected.
        if (code == 'D' && cmd && ! shift)
        {
            if (tapeStrip->duplicateSelectedRegion()) return true;
        }
        // Cmd/Ctrl + Left/Right nudges the selected region by 1 beat;
        // Shift adds for 1 bar. Computed from the live tempo so the
        // nudge matches the user's musical grid. Cmd was already used
        // for clipboard / save / open so it composes cleanly with
        // arrow keys (no existing binding).
        if ((left || right) && cmd)
        {
            const double sr   = engine.getTimelineSampleRate();
            const float  bpm  = session.tempoBpm.load (std::memory_order_relaxed);
            if (bpm > 0.0f)
            {
                const int beatsPerBar = std::max (1,
                    session.beatsPerBar.load (std::memory_order_relaxed));
                const double beatSamples = sr * 60.0 / (double) bpm;
                const double stepSamples = shift ? beatSamples * (double) beatsPerBar
                                                  : beatSamples;
                const std::int64_t delta = (std::int64_t) std::round (stepSamples);
                const std::int64_t signedDelta = left ? -delta : delta;
                if (tapeStrip->nudgeSelectedRegion (signedDelta)) return true;
            }
        }
    }

    // File: Ctrl/Cmd+S (save), Ctrl/Cmd+Shift+S (save as), Ctrl/Cmd+O (open)
    // Buttons are gone (replaced by the menu bar) - dispatch to menu IDs
    // directly so the keyboard path keeps working.
    if (code == 'S' && cmd && ! shift) { menuItemSelected (1003, 0); return true; }   // Save
    if (code == 'S' && cmd &&   shift) { menuItemSelected (1004, 0); return true; }   // Save as
    if (code == 'O' && cmd)            { menuItemSelected (1002, 0); return true; }   // Open
    if (code == 'N' && cmd && ! shift) { menuItemSelected (1001, 0); return true; }   // New session
    if (code == 'I' && cmd && ! shift) { menuItemSelected (1006, 0); return true; }   // Import
    if (code == 'Q' && cmd)            { menuItemSelected (1099, 0); return true; }   // Quit

    // Bounce: Ctrl/Cmd+B (Logic-style; intuitive "B for Bounce")
    if (code == 'B' && cmd) { menuItemSelected (1011, 0); return true; }              // Bounce

    // Window: F11 and View > Full Screen share the same path.
    if (key == juce::KeyPress::F11Key)
        return toggleFullScreen();

    // A render plays the transport or the mastering player into its file, so the
    // keys that stop, move or loop them do nothing until it is over.
    if (engine.isRenderClaimed() && isModalForwardableShortcut (key)) return true;

    // Transport: Space toggles play/stop, R toggles record
    // Pro Tools / Reaper / Logic / Bitwig all use Space as the universal
    // play-stop toggle. R for record matches Pro Tools / Cubase. Both
    // require no modifiers so a focused button or text editor still owns
    // the key.
    if (key == juce::KeyPress::spaceKey && noMods)
    {
        // In the Mastering stage the audible source is the standalone mixdown
        // player, not the multitrack transport - so space drives that instead.
        if (engine.getStage() == AudioEngine::Stage::Mastering)
        {
            auto& mp = engine.getMasteringPlayer();
            if      (mp.isPlaying()) mp.stop();
            else if (mp.isLoaded())  mp.play();
            return true;
        }
        auto& transport = engine.getTransport();
        if (transport.isStopped()) engine.play();
        else                       { engine.pressStop(); if (transportBar != nullptr) transportBar->notifyRecordStopped(); }
        return true;
    }
    if (code == 'R' && noMods)
    {
        auto& transport = engine.getTransport();
        if (transport.isRecording()) { engine.pressStop(); if (transportBar != nullptr) transportBar->notifyRecordStopped(); }
        else
        {
            engine.record();
            if (transportBar != nullptr) transportBar->surfaceRecordSetupFailures();
        }
        return true;
    }

    // Virtual MIDI Keyboard: K toggles the embedded VKB modal so the
    // user's typing keyboard becomes a MIDI input source. The modal pushes
    // events into the synthetic "Virtual Keyboard (Dusk Studio)" device - to
    // hear notes, a track must select that device on its MIDI input
    // dropdown and have an instrument plugin loaded.
    if (code == 'K' && noMods)
    {
        toggleVirtualKeyboard();
        return true;
    }

    // Navigation: Home -> playhead to 0 (universal). End is intentionally
    // skipped because "end of timeline" isn't a fixed sample on a portastudio
    // - the timeline grows with the longest region.
    if (key == juce::KeyPress::homeKey)
    {
        engine.getTransport().locate (0);
        return true;
    }

    // '.' (period) -> stop transport and rewind to 0 whatever Playhead on
    // Stop says. Pro Tools / Cubase convention.
    if (key.getTextCharacter() == '.' && noMods)
    {
        auto& tr = engine.getTransport();
        if (! tr.isStopped())
        {
            engine.stop();
            if (transportBar != nullptr) transportBar->notifyRecordStopped();
        }
        tr.setPlayhead (0);
        return true;
    }

    // Markers: 'M' (no modifiers) drops a marker at the current playhead.
    // Common DAW shortcut. Skips when typing - the noMods guard means this
    // only fires when no text editor has focus.
    if (code == 'M' && noMods)
    {
        if (tapeStrip != nullptr && tapeStrip->isMarkerDragActive()) return true;
        const auto playhead = engine.getTransport().getPlayhead();
        um.beginNewTransaction ("Add marker");
        auto* add = new AddMarkerAction (session, playhead);
        // The UndoManager owns the action - and DELETES it if perform()
        // fails - so only dereference `add` after a successful perform.
        const bool added = um.perform (add);
        if (tapeStrip != nullptr)
        {
            tapeStrip->repaint();
            // Name-on-create: the input opens with the auto-generated name
            // pre-selected, so typing renames the fresh marker in one shot.
            // Escape keeps the default.
            if (added)
                tapeStrip->promptRenameMarker (add->insertedIndex(), "Name marker");
        }
        return true;
    }

    // Loop / punch: bracket keys set the current playhead as in/out;
    // L and P toggle the corresponding mode on/off. Shift+bracket switches
    // to punch boundaries; the unshifted form sets loop boundaries. Either
    // arms its mode once in sits before out.
    auto& transport = engine.getTransport();
    // On Linux/X11 getKeyCode() returns the SHIFTED glyph (XLookupString
    // applies modifiers), so Shift+[ arrives as '{' and Shift+] as '}'.
    // Accept both forms or the punch (Shift+bracket) shortcuts never fire.
    if ((code == '[' || code == '{') && ! cmd && ! mods.isAltDown())
    {
        const auto playhead = transport.getPlayhead();
        if (shift)
        {
            const auto end = transport.getPunchOut();
            transport.placePunchRange (playhead,
                                         end > playhead ? end : playhead);
        }
        else
        {
            const auto end = transport.getLoopEnd();
            transport.placeLoopRange (playhead,
                                        end > playhead ? end : playhead);
        }
        if (tapeStrip != nullptr) tapeStrip->repaint();
        return true;
    }
    if ((code == ']' || code == '}') && ! cmd && ! mods.isAltDown())
    {
        const auto playhead = transport.getPlayhead();
        if (shift)
        {
            const auto start = transport.getPunchIn();
            transport.placePunchRange (start < playhead ? start : playhead,
                                         playhead);
        }
        else
        {
            const auto start = transport.getLoopStart();
            transport.placeLoopRange (start < playhead ? start : playhead,
                                        playhead);
        }
        if (tapeStrip != nullptr) tapeStrip->repaint();
        return true;
    }
    if (code == 'L' && noMods)
    {
        transport.setLoopEnabled (! transport.isLoopEnabled());
        if (tapeStrip != nullptr) tapeStrip->repaint();
        return true;
    }
    if (code == 'P' && noMods)
    {
        transport.setPunchEnabled (! transport.isPunchEnabled());
        if (tapeStrip != nullptr) tapeStrip->repaint();
        return true;
    }

    // Metronome click toggle: 'C' (no modifiers). Matches the C/I
    // (count-in) abbreviation already used on the transport bar's button.
    // The TransportBar's clickToggle button polls the same atom on its
    // 30 Hz timer and re-syncs its visual state.
    if (code == 'C' && noMods)
    {
        auto& enabled = session.metronomeEnabled;
        enabled.store (! enabled.load (std::memory_order_relaxed),
                        std::memory_order_relaxed);
        return true;
    }

    // Count-in toggle: Shift+C (pairs with plain C's metronome). The
    // transport bar's C/I button re-syncs from the atom on its timer.
    if (code == 'C' && shift && ! cmd && ! mods.isAltDown())
    {
        auto& ci = session.countInEnabled;
        ci.store (! ci.load (std::memory_order_relaxed), std::memory_order_relaxed);
        return true;
    }

    // Remaining transport-bar controls, one key each so every transport
    // control is reachable without the mouse: B = tap tempo ("BPM"),
    // Shift+M = time-signature menu (plain M drops a marker), U = tuner,
    // F = time/bars display format.
    if (transportBar != nullptr)
    {
        if (code == 'B' && noMods)                            { transportBar->tapTempo();         return true; }
        if (code == 'M' && shift && ! cmd && ! mods.isAltDown()) { transportBar->openTimeSigMenu();  return true; }
        if (code == 'F' && noMods)                            { transportBar->toggleTimeFormat(); return true; }
    }
    if (code == 'U' && noMods)
    {
        toggleTuner();
        return true;
    }

    // Track arm / solo / mute on the selected tracks: the names picked in the
    // tape strip, or the selected region's track. With nothing selected the
    // shortcuts no-op rather than guessing. A key turns its state off on every
    // selected track when any of them has it on, and on otherwise, so a track
    // that cannot be armed (frozen, or with no input) never leaves the others
    // stuck armed. The ChannelStrip's existing 30 Hz timer picks up the atom
    // changes and refreshes its toggles.
    if (tapeStrip != nullptr)
    {
        const auto tracks = tapeStrip->getSelectedTracks();
        const auto anyOn = [this, &tracks] (auto isOn)
        {
            return std::any_of (tracks.begin(), tracks.end(), [this, &isOn] (int t) { return isOn (session.track (t)); });
        };
        if (! tracks.empty())
        {
            if (code == 'A' && noMods)
            {
                // Route through setTrackArmed so armedTrackCount stays
                // in sync. Bypassing it (atom.store directly) left the
                // counter stale and silently broke the Rec button's
                // anyTrackArmed() fast-path.
                const bool arm = ! anyOn ([] (const Track& t) { return t.recordArmed.load (std::memory_order_relaxed); });
                for (const int t : tracks) session.setTrackArmed (t, arm);
                return true;
            }
            if (code == 'S' && noMods)
            {
                // Route through setTrackSoloed so soloTrackCount stays
                // in sync (same reason as ARM above).
                const bool solo = ! anyOn ([] (const Track& t) { return t.strip.solo.load (std::memory_order_relaxed); });
                for (const int t : tracks) session.setTrackSoloed (t, solo);
                return true;
            }
            // 'X' = mute toggle. M is already taken by drop-marker; X is
            // mnemonic for "kill / cross out" and matches Reaper's mute
            // keybinding.
            if (code == 'X' && noMods)
            {
                const bool mute = ! anyOn ([] (const Track& t) { return t.strip.mute.load (std::memory_order_relaxed); });
                for (const int t : tracks) session.track (t).strip.mute.store (mute, std::memory_order_relaxed);
                return true;
            }
        }
    }

    return false;
}

bool MainComponent::toggleFullScreen()
{
    // MainComponent owns the menu and shortcuts, while the parent
    // ResizableWindow owns the native OS state. Keeping the transition here
    // gives View and F11 identical peer-recreation behaviour.
    if (auto* window = findParentComponentOfClass<juce::ResizableWindow>())
    {
        window->setFullScreen (! window->isFullScreen());
        return true;
    }
    return false;
}

void MainComponent::setStatusForPath (const juce::String& prefix,
                                          const juce::File& path,
                                          bool isAutosave)
{
    // Prefer the session-dir name (which the user picked) over the
    // session.json filename (always literal "session.json"). Falls
    // back to the file's own name when path == a non-session file
    // (e.g. error states pointing at a missing dir).
    auto display = path.getParentDirectory().getFileName();
    if (display.isEmpty()) display = path.getFileName();
    juce::String text = prefix + ": " + display;
    if (isAutosave) text += "  (autosave)";
    statusLabel.setText (text, juce::dontSendNotification);
    statusLabel.setTooltip (path.getFullPathName());
}

void MainComponent::setStatusText (const char* text)
{
    // JUCE reads a char pointer as ASCII and a std::string as UTF-8.
    statusLabel.setText (std::string (text), juce::dontSendNotification);
    statusLabel.setTooltip ({});
}

void MainComponent::syncBankButtons (int desiredCount)
{
    // Grow / shrink the bank-button vector to match. Shrinking destroys
    // the trailing buttons (removes them from the parent automatically
    // via ~Component). Each fresh button is wired with the Dusk bank
    // style + click handler that hops the console to that bank index.
    while ((int) bankButtons.size() > desiredCount)
        bankButtons.pop_back();

    if ((int) bankButtons.size() == desiredCount) return;
    while ((int) bankButtons.size() < desiredCount)
    {
        const int idx = (int) bankButtons.size();
        auto btn = std::make_unique<juce::TextButton>();
        btn->setClickingTogglesState (true);
        btn->setRadioGroupId (1002);
        btn->onClick = [this, idx]
        {
            if (consoleView != nullptr) consoleView->setBank (idx);
        };
        // Every possible screen page is reachable through the plain digits 1-8.
        btn->setTooltip (dusk::text::format ("Channel page %d (press %d)",
                                             idx + 1, idx + 1));
        addAndMakeVisible (btn.get());
        bankButtons.push_back (std::move (btn));
    }
    if (transportBar != nullptr && transportBar->onAppearanceChange)
        transportBar->onAppearanceChange();
}

void MainComponent::maybeStartStartupPluginScan()
{
    // Screenshot-capture and scenario runs never scan - the progress modal would
    // overlay the full-window snapshots and the scenario steps alike. Guard on
    // the env vars directly because resized() (which calls us) can fire mid-ctor,
    // before either hook gets a chance to latch any member flag.
    if (std::getenv ("DUSKSTUDIO_CAPTURE_DIR") != nullptr
        || std::getenv ("DUSKSTUDIO_RUN_SCENARIOS") != nullptr) return;

    if (startupScanTriggered) return;
    // Defer while the startup dialog is up - dismissStartupDialog() re-invokes
    // us once the user has picked a session. Don't latch startupScanTriggered
    // yet, or that later call would no-op. (resized() may call us repeatedly
    // meanwhile; each just returns here until the dialog closes.)
    if (startupDialogPending) return;
    // Defer past an open crash-recovery, unsaved-changes or session-won't-open
    // prompt so the scan's progress modal doesn't stack over the user's
    // decision. Each prompt's exit paths re-invoke us once that choice is made.
    if (recoveryModal.isOpen() || quitModal.isOpen() || openFailurePending()) return;
    startupScanTriggered = true;   // fire exactly once, whatever the toggle says

    const bool enabled = appconfig::getScanPluginsOnStartup();
    std::fprintf (stderr, "[Dusk Studio] startup plugin scan: toggle=%s\n",
                  enabled ? "ON - deferring progress modal" : "off - skipped");
    std::fflush (stderr);
    if (! enabled)
        return;

    // Defer one tick: don't build/show a modal from inside resized() (it would
    // re-enter layout). By the next message-loop tick the window is shown and
    // sized, so the EmbeddedModal centres over real bounds.
    juce::Component::SafePointer<MainComponent> safe (this);
    dusk::callAsync ([safe]
    {
        auto* self = safe.getComponent();
        if (self == nullptr) return;

        std::fprintf (stderr, "[Dusk Studio] startup plugin scan: showing progress modal\n");
        std::fflush (stderr);

        auto& mgr = self->engine.getPluginManager();
        auto body = std::make_unique<PluginScanModal> (mgr, [safe] (int added, bool cancelled)
        {
            auto* s = safe.getComponent();
            if (s == nullptr) return;
            s->scanModal.close();
            auto& m = s->engine.getPluginManager();
            const int total = m.getEffectDescriptions().size()
                            + m.getInstrumentDescriptions().size();
            std::fprintf (stderr,
                          "[Dusk Studio] Scan-on-startup: %s, added %d new plugins (%d total).\n",
                          cancelled ? "cancelled" : "finished", added, total);
            if (const int skipped = m.getLastScanSandboxSkips(); skipped > 0)
                std::fprintf (stderr,
                              "[Dusk Studio] Scan-on-startup: sandbox unavailable - %d plugin(s) left unscanned.\n",
                              skipped);
            std::fflush (stderr);
        });

        // No click-outside dismiss; the modal closes itself when the scan
        // completes. Esc cancels rather than dismissing: tearing the modal down
        // mid-scan would join the worker on the message thread.
        auto* scan = body.get();
        self->scanModal.show (*self, std::move (body),
                              /*onDismiss*/ [scan] { scan->requestCancel(); },
                              /*dismissOnClickOutside*/ false,
                              /*dismissOnEscape*/ true);
        self->scanModal.themeBackdrop();
    });
}

void MainComponent::resized()
{
    // Kick the deferred scan-on-startup once the window has real bounds.
    maybeStartStartupPluginScan();

    if (cursorOverlay != nullptr)
        cursorOverlay->setBounds (getLocalBounds());

    auto area = getLocalBounds().reduced (8);

    // Top menu row. Grown to host the centered stage selector (RECORDING /
    // MIXING / MASTERING / AUX). File / View / Settings menus on the left, system meters
    // on the right; the stage selector and the session status text are placed
    // below, once the stage-tab width is known.
    constexpr int kMenuRowH = 32;
    const auto menuRow = area.removeFromTop (kMenuRowH);
    const int kMenuBarW = menuBar.getRequiredWidth();
    menuBar.setBounds (menuRow.withWidth (kMenuBarW));
    if (systemStatusBar != nullptr)
        systemStatusBar->setBounds (menuRow.withTrimmedLeft (menuRow.getWidth() - 320));
    area.removeFromTop (4);

    const auto curStage = engine.getStage();
    const bool inMastering = (curStage == AudioEngine::Stage::Mastering);
    const bool inAux       = (curStage == AudioEngine::Stage::Aux);
    const bool inFullscreenView = inMastering || inAux;

    // Combined transport / stage / bank row
    // Everything that used to live on three separate rows (stage selector,
    // bank buttons, transport bar) collapses into ONE row. The transport
    // bar paints the row's chrome + transport buttons + clock + right-edge
    // toggles; we overlay the stage selector centred on top of its hint
    // area, and bank buttons just to the left of the stage block. The
    // hint label is hidden so it doesn't render under the overlays.
    constexpr int kRowH = 44;
    juce::Rectangle<int> rowBounds;
    if (! inFullscreenView && transportBar != nullptr)
    {
        // A device notice gets a row of its own beneath the controls: the bank
        // buttons below are laid out across the middle of the control row and
        // drawn after the bar, so a notice sharing that row is covered by them.
        // The row grows while one stands and shrinks back when it clears.
        const int noticeH = transportBar->noticeRowHeight();
        transportBar->setBounds (area.removeFromTop (kRowH + noticeH));
        transportBar->setHintVisible (false);
        rowBounds = transportBar->getBounds().withHeight (kRowH);
    }
    else
    {
        rowBounds = inMastering ? area.withHeight (kRowH) : area.removeFromTop (kRowH);
    }

    constexpr int kStageBtnH = 28;

    // Banking decision: ConsoleView reports how many channel strips fit
    // alongside the always-anchored bus + master column at min width.
    // When all 24 fit we render NO bank buttons (numBanks == 1). When
    // they don't fit, we render one button per bank with the actual
    // 1-based range as the label ("1-13", "14-16", etc.) - bank size
    // tracks the window width, not a fixed stride of 8.
    //
    // CRITICAL: use the WIDTH the console is ABOUT to receive (area's
    // current width), not consoleView->getWidth() - the latter reflects
    // the PREVIOUS resize pass, so a fast snap-to-half-screen would
    // render labels one frame stale (showed "1-6" with only 3 strips
    // visible).
    const int consoleTargetWidth = area.getWidth();
    if (consoleView != nullptr && ! inFullscreenView)
        consoleView->synchroniseBankStateForWidth (consoleTargetWidth);
    const int numBanks = (consoleView != nullptr && ! inFullscreenView)
                            ? ConsoleView::numBanksForWidth (consoleTargetWidth) : 1;
    const bool needsBanking = numBanks > 1;
    const bool transportCompact = rowBounds.getWidth() < TransportBar::kCompactTransportWidth;

    // Stage tabs shrink in compact mode so they don't crowd against the
    // (now centered) transport cluster at the OS minimum window width.
    const int stageW = transportCompact ? 92 : 110;
    const int stageBlockW = stageW * 4;
    const int preferredBankBtnW = transportCompact ? 70 : 100;
    constexpr int preferredBankBtnGap = 6;
    constexpr int kBankBtnH  = 26;

    // Stage selector lives in the TOP menu row, centered between the File /
    // View / Settings menus and the system meters. The session status text fills the
    // gap to its left. (stageW / stageBlockW were computed above with the
    // transport metrics so the tabs follow the same compact breakpoint.)
    // stageCentreX is reused below to centre the bank / toolbar group directly
    // under the stage selector.
    int stageCentreX = rowBounds.getCentreX();
    {
        const int menuStageY   = menuRow.getY() + (menuRow.getHeight() - kStageBtnH) / 2;
        const int menuLeftPad  = menuRow.getX() + kMenuBarW + 12;      // past File / View / Settings
        const int menuRightPad = menuRow.getRight()
                                   - (systemStatusBar != nullptr ? 300 + 12 : 0);
        int stageX = menuRow.getX() + (menuRow.getWidth() - stageBlockW) / 2;
        stageX = jlimit (menuLeftPad,
                                 std::max (menuLeftPad, menuRightPad - stageBlockW),
                                 stageX);
        stageCentreX = stageX + stageBlockW / 2;
        recordingStageBtn.setBounds (stageX,              menuStageY, stageW, kStageBtnH);
        mixingStageBtn   .setBounds (stageX + stageW,     menuStageY, stageW, kStageBtnH);
        masteringStageBtn.setBounds (stageX + 2 * stageW, menuStageY, stageW, kStageBtnH);
        auxStageBtn      .setBounds (stageX + 3 * stageW, menuStageY, stageW, kStageBtnH);

        // Help text in the gap between the menu bar and the tabs.
        const int statusW = std::max (0, stageX - 12 - menuLeftPad);
        statusLabel.setBounds (menuLeftPad, menuRow.getY(), statusW, menuRow.getHeight());

        // Parameter tooltips live in this same band; keep them off the tabs.
        lookAndFeel.setTooltipPlacement (
            juce::Rectangle<int> (menuLeftPad, menuRow.getY(),
                                    std::max (0, menuRightPad - menuLeftPad),
                                    menuRow.getHeight()),
            juce::Rectangle<int> (stageX, menuRow.getY(), stageBlockW, menuRow.getHeight()));
    }

    // Transport-row overlays: the bank buttons and, when the tape strip is
    // open, the timeline toolbar to their right - centred together as one group
    // directly under the stage selector above. The stage selector vacated this
    // row (it lives in the menu row now).
    constexpr int kHdrZoomBtnW = 30;
    constexpr int kHdrFitW     = 36;
    constexpr int kHdrSnapW    = 48;
    constexpr int kHdrSnapResW = 78;
    constexpr int kHdrChaseW   = 56;
    constexpr int kHdrBtnGap   = 4;
    constexpr int kHdrBtnH     = 24;
    const int kHdrClusterW = kHdrSnapW + kHdrSnapResW + kHdrZoomBtnW * 2
                           + kHdrFitW + kHdrChaseW + kHdrBtnGap * 5;
    constexpr int kBankToolbarGap = 16;

    syncBankButtons (needsBanking ? numBanks : 0);
    const int bankY = rowBounds.getY() + (rowBounds.getHeight() - kBankBtnH) / 2;
    const int leftClusterRight = rowBounds.getX()
                         + (transportBar != nullptr ? transportBar->getLeftClusterRightX() : 0);
    const int utilityLeft = rowBounds.getX()
                         + (transportBar != nullptr ? transportBar->getUtilityClusterLeftX()
                                                      : rowBounds.getWidth());
    const int bankBandLeft  = leftClusterRight + 12;
    const int bankBandRight = utilityLeft - 12;
    const int bankBandW = std::max (0, bankBandRight - bankBandLeft);

    // Up to eight three-strip pages can exist at the minimum window width.
    // Fit their buttons inside the actual band between MIDI Merge and the
    // notepad: reduce the gap first, then the button width. Labels below
    // follow the resulting width.
    const auto pageButtons = needsBanking
                           ? consolelayout::fitPageButtons (bankBandW, numBanks,
                                                            preferredBankBtnW,
                                                            preferredBankBtnGap)
                           : consolelayout::PageButtonMetrics {};
    const int bankBtnGap = pageButtons.gap;
    const int bankBtnW = pageButtons.width;
    const int bankClusterW = pageButtons.clusterWidth;

    // The toolbar joins the group only with the tape strip open AND when the
    // combined group still fits between MIDI Merge and the BPM / tuner cluster.
    const bool wantToolbar = ! inFullscreenView && tapeStrip != nullptr && tapeStripExpanded;
    int  groupW = bankClusterW;
    bool toolbarVisible = false;
    if (wantToolbar)
    {
        const int combinedW = bankClusterW + (needsBanking ? kBankToolbarGap : 0) + kHdrClusterW;
        const int gX = std::max (leftClusterRight + 12, stageCentreX - combinedW / 2);
        if (gX + combinedW <= utilityLeft - 12)
        {
            toolbarVisible = true;
            groupW = combinedW;
        }
    }

    // Centre the group under the stage selector, clamped past MIDI Merge.
    const int groupX = std::clamp (stageCentreX - groupW / 2,
                                   bankBandLeft,
                                   std::max (bankBandLeft, bankBandRight - groupW));

    if (needsBanking && consoleView != nullptr)
    {
        int bankX = groupX;
        const int activeBank = consoleView->getBank();
        for (int i = 0; i < (int) bankButtons.size(); ++i)
        {
            auto* btn = bankButtons[(size_t) i].get();
            const auto range = ConsoleView::rangeForBankAtWidth (i, consoleTargetWidth);
            std::string label;
            if (bankBtnW >= 90 && ! transportCompact)
                label = dusk::text::format ("BANK %d  (%d-%d)", i + 1, range.first, range.second);
            else if (bankBtnW >= 44)
                label = dusk::text::format ("%d-%d", range.first, range.second);
            else
                label = dusk::text::format ("%d", i + 1);
            btn->setButtonText (label);
            btn->setTooltip (dusk::text::format (
                "Channel page %d: channels %d-%d (press %d)",
                i + 1, range.first, range.second, i + 1));
            btn->setBounds (bankX, bankY, bankBtnW, kBankBtnH);
            btn->setToggleState (i == activeBank, juce::dontSendNotification);
            bankX += bankBtnW + bankBtnGap;
        }
    }

    hdrZoomOutBtn.setVisible (toolbarVisible);
    hdrZoomInBtn .setVisible (toolbarVisible);
    hdrZoomFitBtn.setVisible (toolbarVisible);
    hdrSnapBtn   .setVisible (toolbarVisible);
    hdrSnapResBtn.setVisible (toolbarVisible);
    hdrChaseBtn  .setVisible (toolbarVisible);
    if (toolbarVisible)
    {
        int x = groupX + bankClusterW + (needsBanking ? kBankToolbarGap : 0);
        const int cy = rowBounds.getY() + (rowBounds.getHeight() - kHdrBtnH) / 2;
        hdrSnapBtn   .setBounds (x, cy, kHdrSnapW,    kHdrBtnH); x += kHdrSnapW    + kHdrBtnGap;
        hdrSnapResBtn.setBounds (x, cy, kHdrSnapResW, kHdrBtnH); x += kHdrSnapResW + kHdrBtnGap;
        hdrZoomOutBtn.setBounds (x, cy, kHdrZoomBtnW, kHdrBtnH); x += kHdrZoomBtnW + kHdrBtnGap;
        hdrZoomInBtn .setBounds (x, cy, kHdrZoomBtnW, kHdrBtnH); x += kHdrZoomBtnW + kHdrBtnGap;
        hdrZoomFitBtn.setBounds (x, cy, kHdrFitW,     kHdrBtnH); x += kHdrFitW     + kHdrBtnGap;
        hdrChaseBtn  .setBounds (x, cy, kHdrChaseW,   kHdrBtnH);
    }

    area.removeFromTop (4);

    if (miniTimeline != nullptr && inFullscreenView)
        miniTimeline->setVisible (false);

    if (! inFullscreenView)
    {
        const bool showTapeStrip = tapeStrip != nullptr && tapeStripExpanded;
        if (showTapeStrip)
        {
            // Mirror the timeline's rows to the console's ACTIVE BANK
            // range for this window width, so the timeline tracks the
            // visible mixer strips (switch to bank 7-12 -> timeline shows
            // 7-12) and an empty session fills that same track count
            // instead of one row + over-tall faders. Set BEFORE
            // naturalHeight().
            if (consoleView != nullptr)
            {
                const int bank = consoleView->getBank();
                const auto [first1, last1] =
                    ConsoleView::rangeForBankAtWidth (bank, area.getWidth());
                tapeStrip->setConsoleVisibleRange (first1 - 1, last1 - first1 + 1);
            }
            // Cap the strip at ~half the available height so vertical
            // zoom (taller rows) can't swallow the console - past the cap
            // the rows scroll inside the strip. Console keeps a usable
            // minimum.
            const int wanted = tapeStrip->naturalHeight();
            const int cap    = std::max (120, area.getHeight() / 2);
            tapeStrip->setBounds (area.removeFromTop (std::min (wanted, cap)));

            area.removeFromTop (4);
            if (miniTimeline != nullptr) miniTimeline->setVisible (false);
        }
        else if (miniTimeline != nullptr)
        {
            // Collapsed timeline: show the thin song-map ribbon in the band
            // the tape strip would have occupied.
            miniTimeline->setBounds (area.removeFromTop (20));
            area.removeFromTop (4);
        }

        if (consoleView != nullptr) consoleView->setBounds (area);
        if (miniTimeline != nullptr && ! showTapeStrip) miniTimeline->setVisible (true);
    }
    else if (inMastering)
    {
        masteringBounds = { area.getX(), area.getY(), area.getWidth(), area.getHeight() };
        if (masteringView) masteringView->shellChanged();
    }
    else if (inAux)
    {
        if (auxView != nullptr) auxView->setBounds (area);
    }

    // Re-centre the startup modal + its dim backdrop when the main window
    // resizes while the dialog is up. DimOverlay::parentSizeChanged handles
    // its own resize, but we still drive the centred dialog bounds.
    if (startupDim != nullptr)
        startupDim->setBounds (getLocalBounds());

   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (notepadWindow != nullptr && notepadWindow->isOpen())
    {
        if (auto* const topLevel = getTopLevelComponent())
        {
            notepadWindow->setEmbeddedGeometry (notepadGeometryFor (*topLevel));
            if (notepadDim != nullptr)
                notepadDim->setNativeChildArea (
                    getLocalArea (topLevel, notepadChildBounds (*topLevel)).expanded (1));
        }
    }
   #endif
}

void MainComponent::refreshSnapUi()
{
    hdrSnapBtn.setToggleState (session.snapToGrid, juce::dontSendNotification);
    hdrSnapResBtn.setButtonText (EditModeToolbar::labelFor (session.snapResolution));
    hdrSnapResBtn.setEnabled (session.snapToGrid);   // resolution irrelevant when snap is off
}

void MainComponent::showSnapResolutionMenu()
{
    // The musically useful subset for region-level snapping (timecode / CD-frame
    // resolutions are time-mode niche; the modal editors expose the full set).
    static const SnapResolution kOpts[] = {
        SnapResolution::Bar, SnapResolution::Half, SnapResolution::Quarter,
        SnapResolution::Eighth, SnapResolution::Sixteenth, SnapResolution::ThirtySecond,
        SnapResolution::QuarterTriplet, SnapResolution::EighthTriplet,
        SnapResolution::QuarterDotted, SnapResolution::EighthDotted,
    };
    juce::PopupMenu m;
    for (int i = 0; i < (int) (sizeof (kOpts) / sizeof (kOpts[0])); ++i)
    {
        if (i == 6 || i == 8) m.addSeparator();   // straight | triplet | dotted
        m.addItem (i + 1, EditModeToolbar::labelFor (kOpts[i]), true,
                    session.snapResolution == kOpts[i]);
    }
    juce::Component::SafePointer<MainComponent> safe (this);
    // Route through the app's in-window popup path, not JUCE's showMenuAsync -
    // raw JUCE popups flicker / mis-dismiss under X11 / Wayland, which is why
    // every other menu in this file goes through showContextMenu.
    duskstudio::showContextMenu (m, hdrSnapResBtn,
        [safe] (int chosen)
        {
            if (safe == nullptr || chosen <= 0) return;
            safe->session.snapResolution = kOpts[(size_t) (chosen - 1)];
            safe->refreshSnapUi();
            if (safe->tapeStrip != nullptr) safe->tapeStrip->repaint();
        });
}

void MainComponent::setTimelineVisible (bool show)
{
    tapeStripExpanded = show;
    const auto stage = engine.getStage();
    const bool inFullscreenView = stage == AudioEngine::Stage::Mastering
                               || stage == AudioEngine::Stage::Aux;
    if (tapeStrip    != nullptr) tapeStrip->setVisible (show && ! inFullscreenView);
    if (consoleView  != nullptr) consoleView->setStripsCompactMode (show);
    if (transportBar != nullptr) transportBar->setTapeToggleVisualState (show);
    resized();
}

#if DUSKSTUDIO_HAS_NATIVE_UI
namespace
{
// JUCE refreshes its display model when the global scale changes, and the Cocoa and
// Windows peers resize their component tree from it. The X11 peer's screen-size
// callback deliberately does not, so there the new logical bounds have to be carried
// back into the peer by hand.
//
// That round trip is confined to X11 because it is only correct where the peer is
// inert. logicalToPhysical and physicalToLogical both fold in the global scale factor,
// so converting out and back across a scale change divides the window's logical size by
// the ratio between the two scales, and neither takes a display argument, so on a
// multi-display desktop it converts against the primary display rather than the one
// holding the window. Where the peer already resizes itself, that shrinks the window
// toward nothing and can throw it onto another screen.
void applyGlobalUiScale (juce::Component& source, float scale)
{
    auto& desktop = juce::Desktop::getInstance();
    if (std::abs (desktop.getGlobalScaleFactor() - scale) < 0.0001f)
        return;

   #if ! JUCE_LINUX
    (void) source;
    desktop.setGlobalScaleFactor (scale);
   #else
    auto* topLevel = source.getTopLevelComponent();
    auto* peer = topLevel != nullptr ? topLevel->getPeer() : nullptr;
    if (peer == nullptr)
    {
        desktop.setGlobalScaleFactor (scale);
        return;
    }

    juce::Component::SafePointer<juce::Component> safeTopLevel (topLevel);
    const auto physicalBounds = desktop.getDisplays().logicalToPhysical (peer->getBounds());
    const bool wasFullScreen = peer->isFullScreen();

    desktop.setGlobalScaleFactor (scale);

    if (auto* component = safeTopLevel.getComponent())
    {
        if (auto* refreshedPeer = component->getPeer())
        {
            const auto logicalBounds = desktop.getDisplays().physicalToLogical (physicalBounds);
            const auto componentBoundsBefore = component->getBounds();
            refreshedPeer->setBounds (logicalBounds, wasFullScreen);

            // The physical-to-logical round trip can produce unchanged JUCE bounds even
            // though the global scale changed. Force JUCE's base relayout callback in
            // that case; LinuxComponentPeer's override otherwise only refreshes frame
            // extents and leaves every child at the old scale.
            if (component->getBounds() == componentBoundsBefore)
                refreshedPeer->juce::ComponentPeer::handleScreenSizeChange();
        }
    }
   #endif
}
} // namespace
#endif

void MainComponent::restoreUiScaleForScenario (float scale)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    applyGlobalUiScale (*this, scale);
   #else
    (void) scale;
   #endif
}

void MainComponent::openAudioSettings (SettingsStart start)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) start;
    setStatusText ("Audio settings unavailable: built without the native UI");
   #else
    if (audioSettingsWindow != nullptr && audioSettingsWindow->isOpen())
        return;

    auto* const topLevel = getTopLevelComponent();
    const auto parentHandle = topLevel != nullptr
                            ? embedscale::nativeParentHandle (*topLevel) : 0;
    if (parentHandle == 0)
    {
        setStatusText ("Audio settings unavailable: main window is not ready");
        return;
    }

    if (auto hook = EmbeddedModal::beforeModalShown())
        hook();

    audioSettingsReferenceScale = embedscale::globalScale();

    audioSettingsWindow = std::make_unique<imgui::DuskPanelWindow> (
        "dusk-studio-audio-settings", "audio-settings", "Audio settings");
    audioSettingsWindow->setShellKeys (imgui::PanelShellKeys::dialog);

    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.dismissed = [this] { closeAudioSettings(); };
    callbacks.closed = [this]
    {
        audioSettingsDim.reset();
        audioSettingsHider.restore();
        reclaimFocusFromNotepad();
        // Whatever the panel changed, the autosave cadence is the one setting that
        // lives on this side, so the timer restarts at the value it now holds.
        startTimer (appconfig::getAutosaveIntervalSeconds() * 1000);
        if (auto handOff = std::exchange (audioSettingsHandOff, {}))
            handOff();
    };
    callbacks.shortcut = [] (imgui::ShellShortcut shortcut)
    {
        return dispatchShellShortcut (shortcut);
    };
    callbacks.geometry = [this]
    {
        auto* const top = getTopLevelComponent();
        if (top == nullptr || audioSettingsWindow == nullptr)
            return imgui::DuskPanelWindow::Geometry {};
        const auto plate = audioSettingsWindow->plateSize();
        const auto pinned = embedscale::pinnedChildGeometry (*top, plate.width, plate.height,
                                                             audioSettingsReferenceScale);
        if (audioSettingsDim != nullptr)
        {
            audioSettingsDim->setBounds (top->getLocalBounds());
            audioSettingsDim->setNativeChildArea (pinned.logical.expanded (1));
        }
        return imgui::DuskPanelWindow::Geometry { pinned.geometry.x, pinned.geometry.y,
                                                  pinned.geometry.width,
                                                  pinned.geometry.height,
                                                  pinned.geometry.scale };
    };
    audioSettingsWindow->setCallbacks (std::move (callbacks));

    juce::Component::SafePointer<MainComponent> safeThis (this);
    imgui::AudioSettingsHost host;
    host.initialTab = start == SettingsStart::audio ? 1 : audioSettingsTab;
    host.tabChanged = [safeThis] (int tab)
    {
        if (auto* self = safeThis.getComponent()) self->audioSettingsTab = tab;
    };
    host.chooseSfzFolder = [safeThis] (bool moveExisting)
    {
        auto* self = safeThis.getComponent();
        if (self == nullptr) return;
        self->handOffAudioSettings ([safeThis, moveExisting]
        {
            auto* owner = safeThis.getComponent();
            if (owner == nullptr) return;
            filebrowser::Options options;
            options.title = "Choose SFZ library folder";
            options.selectDirectories = true;
            options.initialFileOrDirectory = toFile (owner->engine.getSfzLibrary().snapshot().locations.active.root);
            filebrowser::open (*owner, std::move (options), [safeThis, moveExisting] (auto folder)
            {
                auto* back = safeThis.getComponent();
                if (back == nullptr) return;
                std::string error;
                if (folder.isDirectory()
                    && ! back->engine.changeSfzLibraryLocation (
                        std::filesystem::u8path (folder.getFullPathName().toStdString()), moveExisting, error))
                {
                    showDuskAlert (*back, "SFZ library location", error, [safeThis]
                    {
                        if (auto* settings = safeThis.getComponent()) settings->openAudioSettings();
                    });
                    return;
                }
                back->openAudioSettings();
            });
        });
    };
    host.choosePluginFolder = [safeThis]
    {
        auto* self = safeThis.getComponent();
        if (self == nullptr) return;
        self->handOffAudioSettings ([safeThis]
        {
            auto* owner = safeThis.getComponent();
            if (owner == nullptr) return;
            filebrowser::Options options;
            options.title = "Add plug-in folder";
            options.selectDirectories = true;
            const auto roots = pluginpaths::stored();
            if (! roots.empty()) options.initialFileOrDirectory = toFile (roots.back());
            filebrowser::open (*owner, std::move (options), [safeThis] (auto folder)
            {
                auto* back = safeThis.getComponent();
                if (back == nullptr) return;
                if (folder.isDirectory())
                {
                    auto updatedFolders = pluginpaths::stored();
                    updatedFolders.push_back (toPath (folder));
                    std::string error;
                    if (! pluginpaths::save (updatedFolders, error))
                    {
                        showDuskAlert (*back, "Plug-in folders", error, [safeThis]
                        { if (auto* settings = safeThis.getComponent()) settings->openAudioSettings(); });
                        return;
                    }
                }
                back->openAudioSettings();
            });
        });
    };
    host.scanPlugins = [safeThis]
    {
        auto* self = safeThis.getComponent();
        if (self == nullptr) return;
        self->handOffAudioSettings ([safeThis]
        {
            if (auto* owner = safeThis.getComponent())
                pluginpicker::runScanModal (owner->engine.getPluginManager(), owner, [safeThis]
                { if (auto* settings = safeThis.getComponent()) settings->openAudioSettings(); });
        });
    };
    host.alert = [safeThis] (std::string title, std::string message)
    {
        auto* const self = safeThis.getComponent();
        if (self == nullptr)
            return;
        self->handOffAudioSettings ([safeThis, title = std::move (title),
                                     message = std::move (message)]
        {
            auto* const owner = safeThis.getComponent();
            if (owner == nullptr)
                return;
            showDuskAlert (*owner, title, message,
                           [safeThis]
                           {
                               if (auto* back = safeThis.getComponent())
                                   back->openAudioSettings();
                           });
        });
    };
    host.previewUiScale = [safeThis] (float scale)
    {
        if (auto* self = safeThis.getComponent())
            applyGlobalUiScale (*self, scale);
    };
    host.openMidiBindings = [safeThis]
    {
        auto* const self = safeThis.getComponent();
        if (self == nullptr)
            return;
        self->handOffAudioSettings ([safeThis]
        {
            auto* const owner = safeThis.getComponent();
            if (owner == nullptr)
                return;
            owner->midiBindingsModal.show (
                *owner,
                std::make_unique<MidiBindingsPanel> (
                    owner->session, owner->engine,
                    [safeThis]
                    {
                        auto* const back = safeThis.getComponent();
                        if (back == nullptr)
                            return;
                        // close() does not run the modal's own dismiss callback, so the
                        // way back to the settings panel has to be taken here too - or
                        // the panel's Done button leaves the user in the bare window
                        // while Esc returns them to where they came from.
                        back->midiBindingsModal.close();
                        back->openAudioSettings();
                    }),
                [safeThis]
                {
                    auto* const back = safeThis.getComponent();
                    if (back == nullptr)
                        return;
                    back->midiBindingsModal.close();
                    back->openAudioSettings();
                });
        });
    };
    host.openSelfTest = [safeThis]
    {
        auto* const self = safeThis.getComponent();
        if (self == nullptr)
            return;
        self->handOffAudioSettings ([safeThis]
        {
            auto* const owner = safeThis.getComponent();
            if (owner == nullptr)
                return;
            auto panel = std::make_unique<SelfTestPanel> (owner->engine,
                                                          owner->engine.getDeviceManager(),
                                                          owner->session);
            panel->setSize (760, 560);
            panel->onCloseRequested = [safeThis]
            {
                auto* const back = safeThis.getComponent();
                if (back == nullptr)
                    return;
                back->selfTestModal.close();
                back->openAudioSettings();
            };
            owner->selfTestModal.show (*owner, std::move (panel),
                                       [safeThis]
                                       {
                                           auto* const back = safeThis.getComponent();
                                           if (back == nullptr)
                                               return;
                                           back->selfTestModal.close();
                                           back->openAudioSettings();
                                       });
            owner->selfTestModal.themeBackdrop();
        });
    };

    audioSettingsWindow->setView (imgui::makeAudioSettingsView (engine.getDeviceManager(),
                                                                engine, session,
                                                                std::move (host)));

    const auto plate = audioSettingsWindow->plateSize();
    const auto pinned = embedscale::pinnedChildGeometry (*topLevel, plate.width, plate.height,
                                                         audioSettingsReferenceScale);

    audioSettingsDim = std::make_unique<DimOverlay> (audioSettingsWindow->dimAlpha());
    audioSettingsDim->setBounds (topLevel->getLocalBounds());
    audioSettingsDim->setNativeChildArea (pinned.logical.expanded (1));
    audioSettingsDim->onClick = [this] { closeAudioSettings(); };
    topLevel->addAndMakeVisible (audioSettingsDim.get());
    audioSettingsHider.hideUnder (*topLevel, { audioSettingsDim.get() });

    if (! audioSettingsWindow->open (parentHandle,
                                     { pinned.geometry.x, pinned.geometry.y,
                                       pinned.geometry.width, pinned.geometry.height,
                                       pinned.geometry.scale }))
    {
        audioSettingsDim.reset();
        audioSettingsHider.restore();
        const auto& why = audioSettingsWindow->lastOpenFailure();
        setStatusText (why.empty()
                           ? "Audio settings unavailable: this display cannot carry it"
                           : why.c_str());
    }
   #endif
}

void MainComponent::closeAudioSettings()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (audioSettingsWindow != nullptr && audioSettingsWindow->isOpen())
        audioSettingsWindow->close();
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
void MainComponent::handOffAudioSettings (std::function<void()> showModal)
{
    if (audioSettingsWindow == nullptr || ! audioSettingsWindow->isOpen())
    {
        if (showModal)
            showModal();
        return;
    }
    audioSettingsHandOff = std::move (showModal);
    closeAudioSettings();
}
#endif

bool MainComponent::openAudioSettingsForCapture (const std::string& capturePath)
{
    openAudioSettings (SettingsStart::audio);
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (audioSettingsWindow == nullptr || ! audioSettingsWindow->isOpen())
        return false;
    audioSettingsWindow->captureNextFrameTo (capturePath);
    return true;
   #else
    (void) capturePath;
    return false;
   #endif
}

void MainComponent::openShortcuts()
{
    if (shortcutsModal.isOpen()) return;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    NativeDialogBody::Spec spec;
    spec.className = "dusk-studio-shortcuts";
    spec.logTag = "shortcuts";
    spec.title = "Keyboard Shortcuts";
    spec.dismissed = [this] { shortcutsModal.close(); };
    auto body = std::make_unique<NativeDialogBody> (std::move (spec), std::make_unique<ShortcutsPanel>());
    auto* shown = body.get();
    shortcutsModal.show (*this, std::move (body));
    if (! shown->present())
    {
        const auto reason = shown->openFailure();
        shortcutsModal.close();
        alerts::info ("Keyboard Shortcuts", reason);
    }
   #endif
}

void MainComponent::switchToStage (AudioEngine::Stage s)
{
    if (engine.getStage() == s) return;
    if (engine.isRenderClaimed() || (masteringView && masteringView->exporting()))
    {
        syncStageUi (engine.getStage());
        return;
    }

    // A stage swap under the notepad re-adds a fullscreen view above the dim
    // and leaves the native child hovering over a screen the user can't reach.
    yieldNotepadWindow();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // These editors leave the stage keys working and would outlive the page they
    // edit: their dim stays over the next page and keeps the mastering modules hidden.
    closeConsoleEditors();
    closePianoRoll();
   #endif

    engine.setStage (s);
    // Mirror into session so save/load round-trips the user's last
    // visited stage - new sessions still default to Recording via the
    // Session::uiStage default + AudioEngine::stage default.
    session.uiStage.store ((int) s, std::memory_order_relaxed);

    syncStageUi (s);
    resized();
   #if defined (__linux__)
    if (std::getenv ("DUSKSTUDIO_STAGE_PROBE") != nullptr)
    {
        std::fprintf (stderr, "[Dusk Studio/stage] selected=%d\n", static_cast<int> (engine.getStage()));
        std::fflush (stderr);
    }
   #endif
}

AuxView* MainComponent::ensureAuxView()
{
    if (auxView == nullptr)
    {
        // addChildComponent (not addAndMakeVisible): stays hidden until a switch - or a
        // pre-warm - needs it. The AuxLaneComponent ctors run rebuildSlots here, which
        // is what builds the native-CLAP editors (gui->create). Bounds come from the
        // next resized() (it lays out auxView whenever Aux is the active stage), and the
        // X11 embed stays deferred to first-show via ClapPluginEditorComponent.
        auxView = std::make_unique<AuxView> (session, engine);
        addChildComponent (auxView.get());
    }
    return auxView.get();
}

void MainComponent::syncStageUi (AudioEngine::Stage s)
{
    // Mixing/Recording share the console + tape strip; Mastering swaps to
    // MasteringView; Aux swaps to AuxView. Both heavy views are constructed
    // lazily so users who never visit them pay no startup cost.
    const bool wantMastering = (s == AudioEngine::Stage::Mastering);
    const bool wantAux       = (s == AudioEngine::Stage::Aux);
    const bool wantMixing    = (s == AudioEngine::Stage::Mixing);
    const bool wantFullscreenView = wantMastering || wantAux;

    if (! wantMastering && masteringView)
    {
        masteringBounds = {};
        masteringView->shellChanged();
    }

    if (consoleView   != nullptr) consoleView  ->setVisible (! wantFullscreenView);
    if (transportBar  != nullptr) transportBar ->setVisible (! wantFullscreenView);
    if (tapeStrip     != nullptr) tapeStrip    ->setVisible (! wantFullscreenView && tapeStripExpanded);

    // Channel strips swap their tracking-only block (input/IN/ARM/PRINT) for
    // a row of 4 AUX send knobs while in Mixing.
    if (consoleView != nullptr) consoleView->setStripsMixingMode (wantMixing);

    if (wantMastering && ! masteringView)
        masteringView = std::make_unique<MasteringView> (session, engine, makeMasteringShell());

    if (wantAux)
    {
        ensureAuxView()->setVisible (true);
    }
    else if (auxView != nullptr)
    {
        auxView->setVisible (false);
    }

    // Sync the segmented buttons (radio group means only one is on, but
    // explicitly setting the right one keeps a programmatic switch - like
    // doMixdown's auto-handoff - visually consistent).
    recordingStageBtn.setToggleState (s == AudioEngine::Stage::Recording, juce::dontSendNotification);
    mixingStageBtn   .setToggleState (s == AudioEngine::Stage::Mixing,    juce::dontSendNotification);
    auxStageBtn      .setToggleState (s == AudioEngine::Stage::Aux,       juce::dontSendNotification);
    masteringStageBtn.setToggleState (s == AudioEngine::Stage::Mastering, juce::dontSendNotification);
}

bool MainComponent::BounceAnswers::mayReplace (const RenderDestination& destination) const
{
    return ! destination.replaces
        || std::any_of (replacing.begin(), replacing.end(), [&destination] (const RenderDestination& agreed)
                        { return agreed.file == destination.file && agreed.replaces == destination.replaces; });
}

bool MainComponent::askBeforeBounce (const BounceAnswers& answers, std::function<void (const BounceAnswers&)> again)
{
    if (askAboutMissingSoundfontFiles (engine, session, std::nullopt, loadedSession, answers.withoutSoundfont,
                                       [answers, again] (std::vector<int> agreed)
                                       {
                                           auto next = answers;
                                           next.withoutSoundfont = std::move (agreed);
                                           again (next);
                                       }))
        return true;
    if (answers.realtime || ! BounceEngine::anyHardwareInsertActive (engine)) return false;

    const auto answer = [answers, again, asked = std::weak_ptr<char> (loadedSession)] (bool realtime)
    {
        if (asked.expired()) return;
        auto next = answers;
        next.realtime = realtime;
        again (next);
    };
    alerts::confirm ("Hardware inserts in session",
                     "An offline bounce cannot run external gear, so hardware "
                     "inserts print dry. A realtime bounce plays the session "
                     "once through the interface and prints them.",
                     "Realtime", [answer] { answer (true); },
                     "Offline",  [answer] { answer (false); });
    return true;
}

// Mixdown, Bounce and Bounce stems replace their files when they finish. A
// Mastering player still holding one would go on playing the old mix, or on
// Windows keep the replacement from happening. Called only once the render has
// been accepted: a render that never starts leaves the mix, and where it stood,
// alone.
void MainComponent::releaseMasteringMixFor (const std::filesystem::path& target)
{
    auto& player = engine.getMasteringPlayer();
    if (! savecheck::isSameLocation (player.getLoadedFile(), target)) return;
    player.unloadFile();
    masteringMixReleased = true;
    if (masteringView != nullptr) masteringView->followSource();
}

// Loads the session's mix again after a render over it: the new file when it
// finished, the one it left in place when it was cancelled or failed. A render over
// a hard link to the mix leaves the two different files, and the mix as it was.
void MainComponent::reloadMasteringMixAfterRender (const std::filesystem::path& target)
{
    const auto source = toPath (session.mastering().sourceFile);
    const bool released = std::exchange (masteringMixReleased, false);
    if ((! released && ! savecheck::isSameLocation (target, source))
        || engine.getMasteringPlayer().getLoadedFile() == source)
        return;
    MasteringView::loadSessionSource (engine, source);
    if (masteringView != nullptr) masteringView->followSource();
}

void MainComponent::doMixdown (const BounceAnswers& answers)
{
    if (refusedWhileRendering ("Mixdown not started")
        || askBeforeBounce (answers, [this] (const BounceAnswers& next) { doMixdown (next); }))
        return;

    // One-shot bounce of the master mix to <sessionDir>/mixdown.wav, then
    // auto-switch to Mastering with that file loaded. No file dialog -
    // overwrites mixdown.wav each time. The "Bounce..." button retains
    // the explicit dialog flow for ad-hoc renders.
    // Save As works while a question is up and moves the session.
    const auto targetPath = toPath (session.getSessionDirectory().getChildFile ("mixdown.wav"));
    auto panel = std::make_unique<BounceDialog> (engine, session,
                                                   targetPath,
                                                   BounceEngine::Mode::MasterMix,
                                                   BounceEngine::Format::Wav, 320, 0.0, 24,
                                                   answers.realtime.value_or (false),
                                                   [this, targetPath] { releaseMasteringMixFor (targetPath); });
    panel->setSize (520, 200);

    // Close the modal, then hand off to Mastering once the bounce finishes
    // successfully. The handoff is deferred so the heavy stage swap does not
    // run re-entrantly from inside the dialog's close-button callback.
    juce::Component::SafePointer<MainComponent> safeThis (this);
    panel->onRequestClose = [safeThis, targetPath]
    {
        if (safeThis == nullptr) return;
        safeThis->mixdownModal.close();
        safeThis->reloadMasteringMixAfterRender (targetPath);
    };
    panel->onSuccessfulFinish = [safeThis] (juce::File rendered)
    {
        dusk::callAsync ([safeThis, rendered]
        {
            if (safeThis == nullptr) return;
            safeThis->switchToStage (AudioEngine::Stage::Mastering);
            if (safeThis->masteringView != nullptr
                && safeThis->engine.getMasteringPlayer().getLoadedFile() != toPath (rendered))
                safeThis->masteringView->loadFile (toPath (rendered));
        });
    };

    // A render in progress must not be dismissed by a stray click / Escape -
    // only the dialog's own Cancel / Close buttons drive teardown.
    mixdownModal.show (*this, std::move (panel), {}, false, false);
}

#if DUSKSTUDIO_HAS_NATIVE_UI
namespace
{
// The manual's startup figure, so it reads the same on any machine. The format
// columns stay empty because these directories do not exist, which is exactly what
// the figure showed before.
std::vector<imgui::RecentSession> demoStartupRecents()
{
    std::vector<imgui::RecentSession> rows;
    for (const char* const name : { "Album Demo", "Live Take 3", "Vocal Comp" })
    {
        imgui::RecentSession row;
        row.path = std::string ("~/Music/Dusk Studio/") + name;
        row.name = name;
        rows.push_back (std::move (row));
    }
    return rows;
}
} // namespace
#endif

void MainComponent::launchStartupDialog()
{
    // Startup markers. A scripted launch cannot see the picker, so it reads which
    // way this went off stderr; the recents count is what the panel will list.
    std::fprintf (stderr, "[Dusk Studio/startup] picker requested recents=%d\n",
                  (int) RecentSessions::load().size());
    std::fflush (stderr);

   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    // Nothing to show and nothing to choose, so the bootstrap default session is
    // what the DAW opens with - the same outcome as skipping the dialog. Kick the
    // scan the way every other exit from this dialog does: the gate was raised
    // before the first resized(), so clearing it here leaves nobody to start one.
    // Skipping by environment variable never raises the gate at all, which is why
    // only this path needs the call.
    std::fprintf (stderr, "[Dusk Studio/startup] picker unavailable on this display\n");
    std::fflush (stderr);
    startupDialogPending = false;
    focusMainCanvas();
    maybeStartStartupPluginScan();
   #else
    if (openStartupPanel (imgui::scanRecentSessions (RecentSessions::load())))
    {
        std::fprintf (stderr, "[Dusk Studio/startup] picker shown\n");
        std::fflush (stderr);
        return;
    }

    // A display that cannot carry the panel must not leave the app looking wedged
    // behind a dim overlay, so the launch continues as if the dialog was skipped.
    std::fprintf (stderr, "[Dusk Studio/startup] picker unavailable on this display\n");
    std::fflush (stderr);
    startupDialogPending = false;
    focusMainCanvas();
    setStatusText ("Startup dialog unavailable on this display; opened the default session");
    maybeStartStartupPluginScan();
   #endif
}

// The canvas is what MainComponent::keyPressed hangs off, so without this the
// window has nothing focused and JUCE delivers key events to the peer's
// component instead, which is this one's parent and never routes back down.
void MainComponent::focusMainCanvas()
{
    // The startup routing runs on the first message-loop tick, before the
    // window is on screen, and a component that is not showing cannot take
    // focus. Latch the request; parentHierarchyChanged takes it once it can.
    canvasFocusPending = true;
    takePendingCanvasFocus();
}

void MainComponent::takePendingCanvasFocus()
{
    if (! canvasFocusPending || ! isShowing())
        return;
    canvasFocusPending = false;
    focusCanvasOrTopModal();
}

void MainComponent::focusCanvasOrTopModal()
{
    const auto& modals = EmbeddedModal::activeModalStack();
    if (auto* body = modals.empty() ? nullptr : modals.back()->getBody())
        body->grabKeyboardFocus();
    else if (isShowing())
        grabKeyboardFocus();
}

// Showing the window walks this down every descendant, and it is the first
// moment the canvas is allowed to hold focus.
void MainComponent::parentHierarchyChanged()
{
    takePendingCanvasFocus();
    if (masteringView) masteringView->shellChanged();
}

void MainComponent::visibilityChanged()
{
    if (masteringView) masteringView->shellChanged();
}

bool MainComponent::keyStateChanged ([[maybe_unused]] bool isKeyDown)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! isKeyDown)
        editorKeyHeld.clear();
   #endif
    return false;
}

// A window that gets the keyboard back from a native child restores it to
// whatever held it before the child took it, which is this canvas even when a
// modal has opened since.
void MainComponent::focusGained (FocusChangeType cause)
{
    if (cause == focusChangedDirectly)
        focusCanvasOrTopModal();
}

bool MainComponent::openStartupForCapture (const std::string& capturePath)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! openStartupPanel (demoStartupRecents()))
        return false;
    startupWindow->captureNextFrameTo (capturePath);
    return true;
   #else
    (void) capturePath;
    return false;
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
bool MainComponent::openStartupPanel (std::vector<imgui::RecentSession> recents)
{
    auto* const topLevel = getTopLevelComponent();
    const auto parentHandle = topLevel != nullptr
                            ? embedscale::nativeParentHandle (*topLevel) : 0;
    if (parentHandle == 0)
        return false;

    startupWindow = std::make_unique<imgui::DuskPanelWindow> (
        "dusk-studio-startup", "startup", "Startup dialog");
    startupWindow->setShellKeys (imgui::PanelShellKeys::none);

    imgui::DuskPanelWindow::Callbacks callbacks;
    // Only the dialog's own actions dismiss it. A stray click on the DAW behind
    // must not: losing the picker mid-choice cost a user their work once already.
    // The choice runs from dismissStartupDialog's follow-up, once the framework
    // child is down - a file chooser opened while it is still mapped lands behind
    // it, invisible and holding focus.
    callbacks.dismissed = [this] { runStartupChoice(); };
    callbacks.closed = [this]
    {
        startupView = nullptr;
        startupDim.reset();
    };
    callbacks.geometry = [this]
    {
        auto* const top = getTopLevelComponent();
        if (top == nullptr || startupWindow == nullptr)
            return imgui::DuskPanelWindow::Geometry {};
        const auto plate = startupWindow->plateSize();
        const auto bounds = embedscale::centredChildBounds (*top, plate.width, plate.height);
        if (startupDim != nullptr)
        {
            startupDim->setBounds (top->getLocalBounds());
            startupDim->setNativeChildArea (bounds.expanded (1));
        }
        const auto g = embedscale::childGeometryFor (*top, bounds);
        return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scale };
    };
    startupWindow->setCallbacks (std::move (callbacks));

    loadStartupBrandImage();
    // The downloads page is Dusk-owned so the destination can change without an app
    // update, and the artifacts behind it are supporter-gated, so no direct URL
    // exists. It is the one banner action that leaves the dialog up.
    std::vector<std::string> templateNames;
    for (int i = 0; i < (int) SessionTemplate::kCount; ++i)
        templateNames.emplace_back (nameForTemplate ((SessionTemplate) i));

    auto view = imgui::makeStartupView (
        std::move (recents), std::move (templateNames),
        startupBrandRgba.empty() ? nullptr : startupBrandRgba.data(),
        startupBrandWidth, startupBrandHeight,
        [] { juce::URL ("https://builds.duskaudio.com/latest").launchInDefaultBrowser(); });
    startupView = view.get();
    startupWindow->setView (std::unique_ptr<imgui::DuskPanelView> (view.release()));

    const auto plate = startupWindow->plateSize();
    const auto logical = embedscale::centredChildBounds (*topLevel, plate.width, plate.height);

    startupDim = std::make_unique<DimOverlay>();
    startupDim->setBounds (topLevel->getLocalBounds());
    startupDim->setNativeChildArea (logical.expanded (1));
    startupDim->onClick = [] {};
    topLevel->addAndMakeVisible (startupDim.get());
    // Up before the dialog's own window, which then lies over it, and without a
    // dismissal: a press on a panel behind the dialog must not close it either.
    startupCover = std::make_unique<imgui::PanelCover> (
        [this] { return startupDim != nullptr ? std::optional<float> (startupDim->alpha()) : std::nullopt; },
        std::function<void()> {});

    const auto geometry = embedscale::childGeometryFor (*topLevel, logical);
    if (! startupWindow->open (parentHandle,
                               { geometry.x, geometry.y, geometry.width, geometry.height,
                                 geometry.scale }))
    {
        startupView = nullptr;
        startupDim.reset();
        startupWindow.reset();
        return false;
    }

    // Background tag probe, then a flashing badge in the dialog when a newer
    // release exists. The response can arrive after the dialog is dismissed. A
    // scenario run skips it: the banner arriving mid-case moves every row.
    if (std::getenv ("DUSKSTUDIO_RUN_SCENARIOS") != nullptr)
        return true;
    juce::Component::SafePointer<MainComponent> safeThis (this);
    updatecheck::checkForNewerTagAsync (JUCE_APPLICATION_VERSION_STRING,
        [safeThis] (const juce::String& tag)
        {
            auto* const self = safeThis.getComponent();
            if (self == nullptr || self->startupView == nullptr)
                return;
            self->startupView->setUpdateAvailable (tag.toStdString());
        });
    return true;
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_UI
void MainComponent::returnToStartupDialog (int pick)
{
    SafePointer<MainComponent> safe (this);
    dusk::callAsync ([safe, pick]
    {
        auto* const self = safe.getComponent();
        if (self == nullptr || self->startupPickInFlight != pick || self->shutdownInProgress)
            return;
        // A dialog that took the place of the pick's own, such as the Save As of a
        // quit asked for from the pick's browser, would sit hidden under this one,
        // and so would the quit waiting on it.
        if (! EmbeddedModal::activeModalStack().empty() || self->engineDetached)
        {
            dusk::Timer::callAfterDelay (50, [safe, pick]
            {
                if (auto* const again = safe.getComponent())
                    again->returnToStartupDialog (pick);
            });
            return;
        }
        self->startupPickInFlight = 0;
        if (self->startupWindow == nullptr)
            self->launchStartupDialog();
    });
}
#endif

void MainComponent::runStartupChoice()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    const auto action = startupView != nullptr ? startupView->chosenAction()
                                               : imgui::StartupAction::skip;
    const auto path = startupView != nullptr ? startupView->chosenPath() : std::string();
    const int tmpl = startupView != nullptr ? startupView->chosenTemplate() : 0;

    if (auto hook = std::exchange (startupChoiceForScenario, {}); hook && hook())
    {
        dismissStartupDialog();
        return;
    }

    if (action == imgui::StartupAction::quit)
    {
        startupQuitRequested = true;
        dismissStartupDialog();
        if (auto* app = juce::JUCEApplicationBase::getInstance())
            app->systemRequestedQuit();
        return;
    }

    juce::Component::SafePointer<MainComponent> safeThis (this);
    const int pick = ++startupPickSerial;
    startupPickInFlight = pick;
    // Every path a pick takes calls this exactly once. A pick that is backed out
    // of or fails returns to the dialog a tick later, once the closing modal's
    // focus hand-back has run, so the dialog keeps the keyboard.
    const auto resolve = [safeThis, pick] (bool opened)
    {
        auto* const self = safeThis.getComponent();
        if (self == nullptr || self->startupPickInFlight != pick)
            return;
        if (opened)
        {
            self->startupPickInFlight = 0;
            self->startupDialogPending = false;
            self->maybeStartStartupPluginScan();
            return;
        }
        self->returnToStartupDialog (pick);
    };
    dismissStartupDialog ([safeThis, action, path, tmpl, resolve]
    {
        auto* const self = safeThis.getComponent();
        if (self == nullptr)
            return;
        switch (action)
        {
            case imgui::StartupAction::openRecent:
            {
                // Through toFile: the row carries a UTF-8 path out of RecentSessions,
                // and the narrow conversion a bare construction would use drops
                // non-ASCII on Windows.
                const auto sessionJson =
                    toFile (std::filesystem::u8path (path)).getChildFile ("session.json");
                self->guardSessionSwitchThen (
                    "Save changes before opening another session?",
                    "Your current session has unsaved changes. If you don't save, "
                    "those changes are discarded when the other session opens.",
                    [self, sessionJson, resolve] { self->loadSessionFromJson (sessionJson, resolve); },
                    [resolve] { resolve (false); });
                break;
            }
            case imgui::StartupAction::newSession:
                self->newSessionPrompt ((SessionTemplate) tmpl, resolve);
                break;
            case imgui::StartupAction::openFile:   self->openFromFilePrompt (resolve); break;
            case imgui::StartupAction::skip:
            case imgui::StartupAction::quit:
            case imgui::StartupAction::none:
                resolve (true);   // the bootstrap default dir stays
                break;
        }
    });
   #endif
}

void MainComponent::loadStartupBrandImage()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_BINARY_ICON
    if (! startupBrandRgba.empty())
        return;

    // The framework side has no image reader, so the icon is decoded here and the
    // panel takes the pixels straight into its font atlas.
    const auto image = juce::ImageCache::getFromMemory (BinaryData::dsicon_png,
                                                        BinaryData::dsicon_pngSize);
    if (! image.isValid())
        return;

    startupBrandWidth = image.getWidth();
    startupBrandHeight = image.getHeight();
    startupBrandRgba.resize (static_cast<std::size_t> (startupBrandWidth)
                             * static_cast<std::size_t> (startupBrandHeight) * 4u);

    // Per-pixel rather than through a bitmap lock: this runs once, on an icon.
    auto* out = startupBrandRgba.data();
    for (int y = 0; y < startupBrandHeight; ++y)
        for (int x = 0; x < startupBrandWidth; ++x)
        {
            const auto colour = image.getPixelAt (x, y);
            *out++ = colour.getRed();
            *out++ = colour.getGreen();
            *out++ = colour.getBlue();
            *out++ = colour.getAlpha();
        }
   #endif
}

void MainComponent::dismissStartupDialog (std::function<void()> onDone)
{
    // Defer the actual delete by one message-loop tick - closeDialog is
    // typically called from inside one of the dialog's own button click
    // handlers, and tearing down the dialog from inside its own callback
    // chain is fragile. callAsync runs on the message thread after the
    // click handler returns, when nothing's still on the dialog's stack.
    juce::Component::SafePointer<MainComponent> safeThis (this);
    dusk::callAsync ([safeThis, onDone = std::move (onDone)]
    {
        if (safeThis == nullptr) return;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        safeThis->startupView = nullptr;
        safeThis->startupWindow.reset();
       #endif
        safeThis->startupDim.reset();
        // The dialog held keyboard focus; with it gone, pull focus back to the
        // main canvas so transport / edit shortcuts work without a stray click
        // first (StartupDialog isn't an EmbeddedModal, so there's no
        // focusRestoreTarget hand-back to lean on).
        if (! safeThis->startupQuitRequested)
            safeThis->focusCanvasOrTopModal();
        if (safeThis->startupPickInFlight == 0)
            safeThis->startupDialogPending = false;
        // Run the caller's follow-up FIRST: onDone may open UI (a session-
        // recovery prompt, an open-with load) that must not be overlaid by the
        // scan-progress modal kicked off below.
        if (onDone) onDone();

        // Now safe to run the startup plugin scan we held off in
        // maybeStartStartupPluginScan(). Skip it when the dismissal came from
        // Quit: the app is shutting down, no point scanning.
        if (! safeThis->startupQuitRequested)
            safeThis->maybeStartStartupPluginScan();
    });
}

void MainComponent::guardUnsavedThen (const juce::String& title,
                                       const juce::String& message,
                                       std::function<void()> proceed,
                                       std::function<void()> onCancelled)
{
    // Clean session - nothing to lose, run straight through.
    if (! currentSessionDirty())
    {
        proceed();
        return;
    }

    // Unsaved work - Save / Don't Save / Cancel, deferring each action via
    // callAsync so the button-click stack unwinds before the modal closes
    // (closing an EmbeddedModal from inside its own button onClick is a UAF).
    // `proceed` runs only after a successful Save or an explicit Don't Save.
    if (quitModal.isOpen()) return;
    auto dialog = std::make_unique<QuitConfirmDialog> (title, message);
    dialog->setSize (440, 200);
    juce::Component::SafePointer<MainComponent> safe (this);
    auto go = std::make_shared<std::function<void()>> (std::move (proceed));
    // Every exit re-invokes the startup plugin scan, which holds off while this
    // prompt is up so its progress modal can't stack over the decision.
    dialog->onCancel = [safe, onCancelled]
    {
        dusk::callAsync ([safe, onCancelled]
        {
            if (auto* s = safe.getComponent())
            {
                s->quitModal.close();
                if (onCancelled) onCancelled();
                s->maybeStartStartupPluginScan();
            }
        });
    };
    dialog->onDontSave = [safe, go]
    {
        dusk::callAsync ([safe, go]
        {
            if (auto* s = safe.getComponent())
            {
                s->quitModal.close();
                // Discarding changes - delete the current session's autosave
                // (still the OLD dir here) so it doesn't later offer to
                // "recover" the work just thrown away. Mirrors requestQuit.
                s->discardAutosave();
                (*go)();
            }
            if (auto* s = safe.getComponent()) s->maybeStartStartupPluginScan();
        });
    };
    dialog->onSave = [safe, go, onCancelled]
    {
        dusk::callAsync ([safe, go, onCancelled]
        {
            auto* s = safe.getComponent();
            if (s == nullptr) return;
            s->quitModal.close();
            s->saveSessionAndThen ([safe, go, onCancelled] (bool ok)
            {
                if (safe.getComponent() == nullptr) return;
                if (ok)
                    (*go)();
                else if (onCancelled)
                    onCancelled();
                if (auto* self = safe.getComponent())
                    self->maybeStartStartupPluginScan();
            });
        });
    };
    // Shortcuts stay off under this prompt: Space would restart the transport
    // the switch path just parked, putting a take back in flight behind a
    // dirty check that has already run.
    quitModal.show (*this, std::move (dialog), /*onDismiss*/ {},
                      /*dismissOnClickOutside*/ false, /*dismissOnEscape*/ false,
                      /*dimAlpha*/ 0.55f, /*hidePluginEditors*/ true,
                      /*useOverlay*/ true, /*forwardShortcuts*/ false);
    quitModal.themeBackdrop();
}

namespace
{
// Every render still running from a dialog, whichever view opened it.
std::vector<RenderInProgress*> runningRenders()
{
    std::vector<RenderInProgress*> running;
    for (auto* modal : EmbeddedModal::activeModalStack())
        if (auto* render = modal->render();
            render != nullptr && render->hasUnfinishedRender())
            running.push_back (render);
    for (auto* render : hostedRenders())
        if (render->hasUnfinishedRender())
            running.push_back (render);
    return running;
}
} // namespace

void MainComponent::stopTransportForSessionSwitch()
{
    // In the Mastering stage the mixdown player is the audible source and the
    // multitrack transport is not, so a switch has to silence both. Nothing
    // else will: the loaded session often lands on the same stage, and the
    // stage setter returns early on that.
    auto& mastering = engine.getMasteringPlayer();
    if (mastering.isPlaying()) mastering.stop();

    auto& transport = engine.getTransport();
    // A device stop marks the transport stopped before capture is committed.
    if (! transport.isRecording() && ! transport.isPlaying()
        && ! engine.getRecordManager().isActive()) return;

    engine.stop();
    if (transportBar != nullptr)
    {
        transportBar->notifyRecordStopped();
        // Consumed: the errors belong to the outgoing session, and leaving them
        // latched pops the same alert again over the incoming one.
        engine.getRecordManager().clearLastRecordErrors();
    }
}

void MainComponent::guardSessionSwitchThen (const char* title,
                                              const char* message,
                                              std::function<void()> proceed,
                                              std::function<void()> onCancelled,
                                              OpenOffer* offer)
{
    // A bounce owns the transport and fails outright if anything stops it, and
    // its modal is the only thing standing between the user and these entries.
    // Mixdown drives the same dialog through mixdownModal, and a master export
    // runs from the Mastering page's own modal, which leaves the menus live.
    const auto renders = runningRenders();
    if (bounceModal.isOpen() || mixdownModal.isOpen() || ! renders.empty())
    {
        const char* render = "render";
        if (mixdownModal.isOpen())
            render = "mixdown";
        else if (auto* bounce = bounceModal.render())
            render = bounce->renderName();
        else if (! renders.empty())
            render = renders.front()->renderName();
        setStatusText (("Session not switched: finish or cancel the " + std::string (render) + " first").c_str());
        if (onCancelled) onCancelled();
        return;
    }
    // guardUnsavedThen would drop the request on a busy modal, and the recovery
    // prompt would be replaced mid-decision - either way silently, and after
    // the stop below had already taken the transport down for nothing.
    if (quitModal.isOpen() || recoveryModal.isOpen() || openFailurePending())
    {
        setStatusText ("Session not switched: close the open prompt first");
        if (onCancelled) onCancelled();
        return;
    }

    // Ahead of the guard, not after it: the dirty check serializes the session,
    // and a take still running is not in it yet. Stopping here commits the take
    // first, so the prompt offers to save the work rather than passing a
    // recording session off as clean and discarding it at the load.
    stopTransportForSessionSwitch();
    if (offer && unchangedSinceOffer (*offer))
    {
        proceed();
        return;
    }
    // Both Save and Don't Save can delete the recovery file just chosen.
    if (offer && sameFolderRecovery.lock().get() == offer)
    {
        protectedAutosaveSession = loadedSession;
        setStatusText ("Session not switched: autosave paused. Use Save As to keep both versions.");
        if (onCancelled) onCancelled();
        return;
    }
    guardUnsavedThen (title, message, std::move (proceed), std::move (onCancelled));
}

void MainComponent::newSessionPrompt (SessionTemplate tmpl,
                                      std::function<void (bool opened)> onResolved)
{
    // Starting a new session blanks the current one - guard unsaved work first.
    guardSessionSwitchThen (
        "Save changes before starting a new session?",
        "Your current session has unsaved changes. If you don't save, "
        "those changes are discarded when the new session opens.",
        [this, tmpl, onResolved] { promptNewSessionLocation (tmpl, onResolved); },
        [onResolved] { if (onResolved) onResolved (false); });
}

void MainComponent::promptNewSessionLocation (SessionTemplate tmpl,
                                              std::function<void (bool opened)> onResolved)
{
    // Single-dialog "Save As" UX: filename text field + folder browser in
    // one step. The typed name becomes the session folder; the navigated
    // directory becomes its parent.
    auto startDir = toFile (defaultSessionsFolder());
    if (! startDir.exists()) startDir.createDirectory();

    filebrowser::open (*this, {
        /*title*/                  "Name your new session",
        /*initialFileOrDirectory*/ startDir.getChildFile ("MySong"),
        /*filePatternsAllowed*/    {},
        /*mode*/                   filebrowser::Mode::Save,
        /*selectDirectories*/      false,
        /*saveAnswerIsFolder*/     true,
    },
    [this, tmpl, onResolved, offer = captureOpenOffer()] (juce::File chosen)
    {
        // The chosen path becomes the new session folder. Start from a clean
        // default state - NOT the current session saved under a new name.
        const bool created = createNewSessionAt (chosen, tmpl, *offer);
        if (onResolved) onResolved (created);
    });
}

bool MainComponent::createNewSessionAt (const juce::File& dir, SessionTemplate tmpl, OpenOffer& offer)
{
    if (dir == juce::File()) return false;
    if (! acceptSessionBrowser (offer)) return false;
    dir.createDirectory();

    // "New Session" must be a clean slate. Write a fresh, default session.json
    // into the folder and open it through the normal load path: load() clears
    // every model collection (regions, takes, markers, automation, tempo map,
    // MIDI bindings), consumePluginStateAfterLoad unloads plugins absent from
    // the new session, and finishLoadingSessionFrom resets transport + undo,
    // re-resolves MIDI, and rebuilds the console / aux / mastering UI - so
    // nothing from the previous session carries over.
    const auto target = dir.getChildFile ("session.json");
    // Refuse a folder holding a session's files - "New" must never blank someone
    // else's work, and the new session's backups would prune theirs. The user
    // picks a fresh name (or opens the existing one).
    if (savecheck::holdsSessionFiles (toPath (dir)))
    {
        setStatusForPath ("A session already exists at", target);
        return false;
    }

    auto fresh = std::make_unique<Session>();
    // Stamped before the write, so the session lands on disk as the user asked
    // for it and the normal load path rebuilds the UI from that.
    applyTemplate (*fresh, tmpl);
    const auto json = SessionSerializer::serialize (*fresh);
    if (! SessionSerializer::writeAtomic (target, json))
    {
        setStatusForPath ("Could not create session at", target);
        return false;
    }
    // The first save then finds the session.json it replaces already backed up.
    reportSessionBackups (sessionbackups::keepSaved (toPath (dir), std::chrono::system_clock::now(),
                                                     json.toStdString()));
    fresh.reset();   // release the scratch Session before the live load runs

    if (! finishLoadingSessionFrom (target, dir))
        return false;
    setStatusForPath ("New session", target);
    return true;
}

// A render owns the transport and the audio callback until it stops, and a
// master export reads the Mastering player. A save holds the audio thread out
// and cycles every plug-in to read its state, and Save As moves the player onto
// the copied mix: the first cuts into the render, the second silences the rest.
// A DP import writes into the audio folder the session had when it started, so
// Save As would leave the regions it brings in pointing at the old folder. And
// nothing points at the files either one is writing until it is done, so Clean
// out would take them for strays.
bool MainComponent::refusedWhileBusy (const char* refusal)
{
    if (dpImportJob == nullptr) return refusedWhileRendering (refusal);
    setStatusText ((std::string (refusal) + ": finish or cancel the DP import first").c_str());
    return true;
}

bool MainComponent::refusedWhileRendering (const char* refusal)
{
    if (runningRenders().empty()) return false;
    setStatusText ((std::string (refusal) + ": finish or cancel the render first").c_str());
    return true;
}

// A prompt closed without an answer, by anything but its buttons, still owes
// the caller a reply: a quit's Save has detached the audio, and an open's caller
// waits on it to bring the Startup dialog back or to arm a scripted quit.
struct MainComponent::PromptReply
{
    std::function<void (bool)> onComplete;
    ~PromptReply()
    {
        if (onComplete) dusk::callAsync ([done = std::move (onComplete)] { done (false); });
    }
    void answer (bool result)
    {
        if (auto done = std::exchange (onComplete, {})) done (result);
    }
};

void MainComponent::saveSessionTo (const std::filesystem::path& sessionDir, std::function<void (bool)> onComplete)
{
    auto attempt = std::make_shared<AudioEngine::PreparedPluginState>();
    std::string captureError;
    const bool saved = writeSessionTo (toFile (sessionDir), nullptr, *attempt, captureError);
    if (saved || captureError.empty())
    {
        if (onComplete) onComplete (saved);
        return;
    }
    auto reply = std::make_shared<PromptReply>();
    reply->onComplete = std::move (onComplete);
    askToSaveAnyway (sessionDir, std::move (attempt), captureError, std::move (reply));
}

void MainComponent::askToSaveAnyway (const std::filesystem::path& sessionDir,
                                     std::shared_ptr<AudioEngine::PreparedPluginState> failed,
                                     const std::string& captureError, std::shared_ptr<PromptReply> reply)
{
    std::string slots;
    for (std::size_t start = 0; start < captureError.size();)
    {
        const auto end = std::min (captureError.find ('\n', start), captureError.size());
        slots += "\n    " + captureError.substr (start, end - start);
        start = end + 1;
    }
    SafePointer<MainComponent> safe (this);
    const std::weak_ptr<char> raisedFor = loadedSession;
    showDuskConfirm (*this, "Save failed",
                     "Dusk Studio could not capture plug-in state:\n" + slots + "\n\n"
                     "Save anyway saves the session with the last saved state of each plug-in "
                     "listed, so any changes made in it since are lost. Cancel saves nothing, "
                     "and the session's files and saved plug-in state stay as they are.",
                     "Save anyway", [safe, sessionDir, failed, reply, raisedFor]
                     {
                         dusk::callAsync ([safe, sessionDir, failed, reply, raisedFor]
                         {
                             auto* self = safe.getComponent();
                             // The session this prompt was raised for has been
                             // replaced; saving now would write another one.
                             if (self == nullptr || raisedFor.expired())
                             {
                                 reply->answer (false);
                                 return;
                             }
                             auto attempt = std::make_shared<AudioEngine::PreparedPluginState>();
                             std::string error;
                             if (self->writeSessionTo (toFile (sessionDir), failed.get(), *attempt, error))
                                 reply->answer (true);
                             else if (! error.empty())
                                 self->askToSaveAnyway (sessionDir, std::move (attempt), error, reply);
                             else
                                 reply->answer (false);
                         });
                     },
                     "Cancel", [reply] { reply->answer (false); },
                     /*destructive*/ true);
}

bool MainComponent::writeSessionTo (const juce::File& requestedDir,
                                    const AudioEngine::PreparedPluginState* keepFrom,
                                    AudioEngine::PreparedPluginState& preparedPluginState,
                                    std::string& captureError)
{
    captureError.clear();
    if (requestedDir == juce::File() || refusedWhileBusy ("Session not saved")) return false;

    const bool firstSave = ! sessionOnDisk;
    const auto oldDir = session.getSessionDirectory();
    // Another spelling of the session's own folder (a link, a bind mount) is a
    // plain Save: consolidating a folder onto itself deletes each source file
    // before it copies it.
    const auto oldPath = toPath (oldDir);
    const auto requestedPath = toPath (requestedDir);
    const bool sameLocation = savecheck::isSameLocation (requestedPath, oldPath);
    const auto& dir = sameLocation ? oldDir : requestedDir;
    const auto& directoryPath = sameLocation ? oldPath : requestedPath;
    const auto oldSidecar = sidecarFolder();
    const bool ownsOldDir = oldSidecar == oldPath;
    if (sameLocation ? ! ownsOldDir
                     : savecheck::holdsAnotherSession (directoryPath, oldPath))
    {
        setStatusForPath ("A session already exists at", dir.getChildFile ("session.json"));
        showDuskAlert (*this, savecheck::kOtherSessionTitle,
                       savecheck::otherSessionMessage (directoryPath.u8string()));
        return false;
    }

    // A take still recording is not a region until its stop commits it, so the
    // save would be written without it, and a Save As would copy the session's
    // audio without it and leave its file in the old folder when it ended. A
    // control surface or MIDI binding can start one under a save prompt, and R
    // still works in the Save As browser.
    if (engine.getTransport().isRecording() || engine.getRecordManager().isActive())
    {
        engine.stop();
        if (transportBar != nullptr) transportBar->notifyRecordStopped();
    }

    if (! engine.preparePluginStateForSave (preparedPluginState, captureError, keepFrom,
                                            sameLocation ? oldPath : std::filesystem::path {}))
    {
        saveIncomplete = true;
        setStatusForPath ("Save failed", dir);
        return false;
    }
    // Save As to a different folder must take the audio along: copy every
    // session-owned file into the new dir and repoint the model BEFORE the
    // directory swap, so serialize below emits relative paths. Plain Ctrl+S
    // (same dir) is a no-op here. Opaque state capture has succeeded; the copy
    // runs outside its process gate, so a long copy adds no dropout.
    const bool isSaveAs = ! oldPath.empty() && ! sameLocation;
    const bool consolidationPerformed = isSaveAs || (firstSave && ! ownedMidiRecoveryDir.empty());
    SessionSerializer::ConsolidationResult consolidated;
    const auto reportConsolidationFailure = [this, &dir, &oldPath, &consolidated]
    {
        setStatusForPath ("Save failed", dir);
        showDuskAlert (*this, "Save failed",
                       "Dusk Studio could not copy the session's files "
                       "into the new folder:\n\n    "
                       + consolidated.errorMessage + "\n\n"
                       "Common causes: disk full or missing write "
                       "permission. The session is unchanged; it still "
                       "lives at:\n\n    " + oldPath.u8string());
    };
    if (consolidationPerformed)
    {
        // The take files still queued for the old folder have to be in its
        // midi/ before that is copied. The take stopped above was the only one
        // that could still be writing there. A checkpoint that cannot be
        // written does not hold the save back, though a loop pass older than
        // its region keeps, whose take file failed too, then lives only in
        // the journal until a retry writes it.
        engine.flushMidiRecoveryFiles (oldSidecar, ownedMidiRecoveryDir);
        const auto statePublication = isSaveAs ? SessionSerializer::PluginStatePublication::Deferred
                                               : SessionSerializer::PluginStatePublication::Immediate;
        consolidated = SessionSerializer::consolidateInto (
            session, dir, ownsOldDir, oldSidecar, ownedMidiRecoveryDir, statePublication);
        if (! consolidated.ok)
        {
            reportConsolidationFailure();
            return false;
        }
        if (! consolidated.missingSources.empty())
            setStatusForPath (juce::String (consolidated.missingSources.size())
                                + " missing audio file(s) were not copied to", dir);
    }
    bool lv2DirectoryChanged = false;
    const auto undoSaveAs = [this, consolidationPerformed, ownsOldDir,
                             &consolidated, &oldDir, &oldPath, &lv2DirectoryChanged]
    {
        if (! consolidationPerformed) return;
        SessionSerializer::revertConsolidation (session, consolidated);
        session.setSessionDirectory (oldDir);
        if (lv2DirectoryChanged)
            engine.setLv2StateSessionDirectory (ownsOldDir ? oldPath : std::filesystem::path {});
    };

    // setSessionDirectory creates the dir + audio subdir if missing - safe
    // to call even when the user picked an existing session folder.
    session.setSessionDirectory (dir);

    // On Save As, the LV2 file generation is built in scratch before any names
    // go into the shared destination. Opaque state needs no second RPC. A native
    // plug-in that cannot be read fails the save as a sandboxed one does above.
    const auto lv2StagingRoot = consolidated.pluginStateStagingRoot();
    const bool captured = engine.publishPluginStateForSave (true, &preparedPluginState, &captureError,
                                                            lv2StagingRoot);
    lv2DirectoryChanged = ! lv2StagingRoot.empty();
    if (! captured)
    {
        undoSaveAs();
        saveIncomplete = true;
        setStatusForPath ("Save failed", dir);
        return false;
    }

    // Sidecar before the JSON: the notepad and session.json are one user-visible
    // save, so a sidecar failure has to abort it and leave the session in its old
    // directory, rather than leave a "Saved" session whose notes never landed.
    // Not before the plug-ins are read, which can still end in a Cancel that saves
    // nothing.
    const auto notepadTarget = dir.getChildFile ("notepad.md");
    if (! SessionSerializer::saveNotepad (dir, notepadText, isSaveAs ? &consolidated.notepadFile : nullptr))
    {
        undoSaveAs();
        notepadDirty = true;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (notepadWindow != nullptr)
            notepadWindow->markSaveFailed();
       #endif
        setStatusForPath ("Notepad save failed", notepadTarget);
        showDuskAlert (*this, "Notepad save failed",
                       "Dusk Studio could not write:\n\n    "
                       + notepadTarget.getFullPathName() + "\n\n"
                       "The session was not saved. Your notes are still open in memory. "
                       "Check disk space and folder permissions, then save again.");
        return false;
    }

    if (! SessionSerializer::publishPluginState (consolidated))
    {
        undoSaveAs();
        reportConsolidationFailure();
        return false;
    }
    engine.publishTransportStateForSave();

    const auto target = dir.getChildFile ("session.json");
    // The quit prompt's Save runs with the callback detached, which zeroes the
    // running rate, so a stopped device stamps the rate it last ran at.
    if (session.sessionSampleRate <= 0.0)
    {
        const double runningRate = engine.getCurrentSampleRate();
        session.sessionSampleRate = runningRate > 0.0 ? runningRate
                                                      : engine.getLastDeviceSampleRate();
    }
    const juce::String json = SessionSerializer::serialize (session);
    // One time for both, so the file this save replaces sorts just ahead of
    // the save's own copy.
    const auto savedAt = std::chrono::system_clock::now();
    const auto replaced = sessionbackups::keepCurrent (directoryPath, savedAt);
    reportSessionBackups (replaced);
    // Any other save replaces the state it goes on from. The first one of a recovered
    // autosave or backup replaces a file that nothing else may hold.
    const bool wouldLoseFile = ! savedBaselineOnDisk && replaced.unkept;
    const bool saveOk = ! wouldLoseFile
        && SessionSerializer::writeAtomic (target, json, isSaveAs ? &consolidated.sessionFile : nullptr);

    if (saveOk)
    {
        if (lv2DirectoryChanged)
            engine.setLv2StateSessionDirectory (directoryPath);
        reportSessionBackups (sessionbackups::keepSaved (directoryPath, savedAt, json.toStdString()));
        notepadDirty = false;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (notepadWindow != nullptr)
            notepadWindow->markSaved();
       #endif

        if (isSaveAs)
        {
            // Undo actions snapshot whole AudioRegions including their files -
            // undoing past the consolidation would resurrect old-dir paths.
            // Same policy as Clean Out Unreferenced Files.
            engine.getUndoManager().clearUndoHistory();
            // Reopen playback readers on the copied files while stopped;
            // rolling transport keeps streaming the (still present) originals
            // until the next stop/play rebuild.
            if (engine.getTransport().isStopped())
                engine.getPlaybackEngine().preparePlayback();
            // A session-local mix was copied too. Move the player onto the
            // copy the session now names, playing on from where it was, so the
            // old folder's file is no longer held open. Nothing was copied for
            // an external mix, and the player already holds it. Not through
            // loadSessionSource: that also clears the loudness history, and the
            // copy is the same audio.
            auto& mastering = engine.getMasteringPlayer();
            if (mastering.getLoadedFile() != toPath (session.mastering().sourceFile))
            {
                const auto position = mastering.getPlayhead();
                const bool wasPlaying = mastering.isPlaying();
                if (mastering.loadFile (toPath (session.mastering().sourceFile)))
                {
                    mastering.setPlayhead (position);
                    if (wasPlaying) mastering.play();
                }
                if (masteringView != nullptr) masteringView->followSource();
            }
            // An interrupted recovery can still own the old folder's autosave.
            if (protectedAutosaveSession.expired())
                deleteAutosaveFor (toFile (oldSidecar));
        }
        if (firstSave && consolidationPerformed)
        {
            SessionSerializer::removeCopiedMidiSources (consolidated, oldSidecar);
            if (! ownedMidiRecoveryDir.empty())
                SessionSerializer::removeCopiedMidiSources (consolidated, ownedMidiRecoveryDir);
        }
        // Takes now journal into the session's folder. What is left in the
        // private one stays there, and a later Save As does not copy it again.
        releaseMidiJournalFolder();
        sessionOnDisk = true;
        engine.queueMidiTrackFiles();
        RecentSessions::add (directoryPath);
        // A successful manual save makes the autosave stale - drop it so the
        // recovery prompt doesn't fire on the next clean load.
        protectedAutosaveSession.reset();
        deleteAutosaveFor (dir);
       #if DUSKSTUDIO_HAS_NATIVE_LV2
        savedlv2states::dropUnnamed (directoryPath);
       #endif
        // Remember the JSON so the next autosave tick can recognise an
        // idle (no further edits) state and skip the write.
        setLastSavedSessionJson    (json);
        setLastWrittenAutosaveJson ({}, {});
        setStatusForPath ("Saved", target);
        return true;
    }
    undoSaveAs();
    // MIDI recovery does not wait on session.json's health. A failed Save As
    // has just taken its new folder back, as the alert promises, so nothing
    // goes there.
    if (! isSaveAs) engine.queueMidiTrackFiles();
    setStatusForPath ("Save failed", target);
    if (wouldLoseFile)
    {
        alerts::info (openalert::kNotSavedYetTitle,
                      openalert::notSavedYetMessage ((directoryPath / "backups").u8string()));
        return false;
    }
    // Status-label-only feedback is too easy to miss on a critical
    // operation. Pop a modal so the user knows the session WASN'T
    // saved and can act before losing more work.
    showDuskAlert (*this, "Save failed",
                      "Dusk Studio could not write the session file:\n\n    "
                      + target.getFullPathName() + "\n\n"
                      "Common causes: disk full, missing write "
                      "permission, or the parent folder was moved "
                      "since the session was opened. The session "
                      "is unchanged in memory; try Save As to a "
                      "different location.");
    return false;
}

juce::File MainComponent::getAutosaveFileFor (const juce::File& sessionDir) const
{
    return sessionDir.getChildFile ("session.json.autosave");
}

// Hosted plugins (per-channel inserts, aux-lane slots) re-emit slightly
// different APVTS state on each getStateInformation call - internal counters /
// smoother phases that aren't user-meaningful. The autosave dirty-check must
// ignore that drift, otherwise it fires on every autosave of a freshly-saved session
// and resurfaces the recovery dialog on the next launch. Strip the base64
// state values to "" before any content compare.
static juce::String stripVolatileStateForDirtyCompare (juce::String s)
{
    const juce::String m ("\"plugin_state\":");
    int pos = 0;
    while ((pos = s.indexOf (pos, m)) != -1)
    {
        const int afterColon = pos + m.length();
        const int q1 = s.indexOfChar (afterColon, '"');
        if (q1 < 0) break;
        const int q2 = s.indexOfChar (q1 + 1, '"');
        if (q2 < 0) break;
        s = s.replaceSection (q1, q2 - q1 + 1, "\"\"");
        pos = q1 + 2;
    }
    return s;
}

static std::uint32_t dirtyComparisonHash (const juce::String& stripped)
{
    return static_cast<std::uint32_t> (
        juce::DefaultHashFunctions::generateHash (stripped, 0x7fffffff));
}

bool MainComponent::autosaveIsNewerThan (const juce::File& sessionJson, const std::filesystem::path& sessionDir) const
{
    const auto autosave = getAutosaveFileFor (toFile (sessionDir));
    if (! autosave.existsAsFile()) return false;
    if (! sessionJson.existsAsFile()) return true;   // autosave is the only state we have
    // Content-based comparison only. mtime is unreliable on common
    // filesystems (ext4 typically has 1 s mtime resolution; FAT-class
    // filesystems are 2 s), so a manual save followed by an autosave
    // within the same second can look like "autosave not newer" via
    // mtime even when the in-memory state genuinely diverged. Manual
    // save deletes the autosave (see saveSession), so the autosave
    // file existing AND its content differing from session.json is
    // the authoritative signal that a recovery point is available.
    // Volatile hosted-plugin state drift is stripped so an idle session
    // doesn't see spurious diffs.
    const auto autosaveStripped    = stripVolatileStateForDirtyCompare (autosave.loadFileAsString());
    const auto sessionJsonStripped = stripVolatileStateForDirtyCompare (sessionJson.loadFileAsString());
    return autosaveStripped != sessionJsonStripped;
}

void MainComponent::deleteAutosaveFor (const juce::File& sessionDir) const
{
    const auto autosave = getAutosaveFileFor (sessionDir);
    if (autosave.existsAsFile()) autosave.deleteFile();
}

void MainComponent::discardAutosave() const
{
    if (! protectedAutosaveSession.expired()) return;
    if (savedBaselineOnDisk) deleteAutosaveFor (toFile (sidecarFolder()));
}

static std::filesystem::path privateUnsavedFolder()
{
    const auto config = dusk::fs::appConfigDir();
    return config.empty() ? config : config / "unsaved-session";
}

std::filesystem::path MainComponent::defaultSessionsFolder()
{
    const auto music = dusk::fs::appMusicDir();
    return music.empty() ? music : music / "Dusk Studio";
}

// A session saved as Untitled must never receive this session's takes,
// autosave or notes, so the launch session starts in a folder holding none.
void MainComponent::startUnsavedSessionIn (const std::filesystem::path& parent)
{
    const auto dir = savecheck::launchSessionFolder (parent, privateUnsavedFolder(), []
        { return dusk::fs::createUniqueTempDirectory ("dusk-studio-unsaved-"); });
    session.setSessionDirectory (toFile (dir));
    releaseMidiJournalFolder();
}

std::filesystem::path MainComponent::sidecarFolder() const
{
    return savecheck::sidecarFolder (toPath (session.getSessionDirectory()), sessionOnDisk,
                                     privateUnsavedFolder());
}

std::filesystem::path MainComponent::prepareMidiRecoveryFolder() const
{
    const auto folder = sidecarFolder();
    if (! folder.empty() && folder != toPath (session.getSessionDirectory()))
    {
        std::error_code ignored;
        std::filesystem::create_directories (dusk::fs::nativeIOPath (folder), ignored);
    }
    return folder;
}

std::filesystem::path MainComponent::prepareMidiJournalFolder()
{
    if (sessionOnDisk) return toPath (session.getSessionDirectory());
    if (! ownedMidiRecoveryDir.empty()) return ownedMidiRecoveryDir;
    const auto privateFolder = privateUnsavedFolder();
    if (privateFolder.empty()) return {};
    const auto parent = privateFolder / "recordings";
    std::error_code error;
    // Record waits on this. Each entry is synced even when its folder was
    // there already, as an earlier Record may have failed to; with nothing
    // changed that costs a fraction of a millisecond.
    for (const auto& level : { privateFolder, parent })
    {
        std::filesystem::create_directory (dusk::fs::nativeIOPath (level), error);
        if (! error) dusk::fs::syncFolder (level.parent_path(), error);
        if (error) return {};
    }
    const auto stamp = std::to_string (std::chrono::steady_clock::now().time_since_epoch().count());
    for (int attempt = 0; attempt < 128; ++attempt)
    {
        const auto candidate = parent / (stamp + "-" + std::to_string (attempt));
        if (std::filesystem::create_directory (dusk::fs::nativeIOPath (candidate), error))
        {
            // A folder whose name may not last is not used: the next Record
            // makes another.
            if (! dusk::fs::syncFolder (parent, error))
            {
                std::error_code ignored;
                std::filesystem::remove (dusk::fs::nativeIOPath (candidate), ignored);
                return {};
            }
            ownedMidiRecoveryDir = candidate;
            return candidate;
        }
        if (error && error != std::errc::file_exists) break;
    }
    return {};
}

void MainComponent::releaseMidiJournalFolder()
{
    if (ownedMidiRecoveryDir.empty()) return;
    engine.releaseMidiJournalFolder (ownedMidiRecoveryDir);
    ownedMidiRecoveryDir.clear();
}

void MainComponent::showMidiRecoveryFailure (int trackNumber, const std::filesystem::path& path, std::error_code error)
{
    // On Windows a system message comes localized, in a code page the label
    // does not read. The portable condition's text does not.
    const auto condition = error.default_error_condition();
    const auto reason = condition.category() == std::generic_category() ? condition.message()
                                                                        : "error " + std::to_string (error.value());
    const auto text = "MIDI recovery file not written for track " + std::to_string (trackNumber) + ": " + reason;
    setStatusText (text.c_str());
    statusLabel.setTooltip (path.u8string());
}

void MainComponent::discardWrittenAutosave()
{
    // A clean launch can still have a recovery point from an earlier run.
    if (! protectedAutosaveSession.expired() || lastWrittenAutosaveJson.isEmpty()) return;
    const auto target = getAutosaveFileFor (toFile (sidecarFolder()));
    if (toPath (target) != lastWrittenAutosavePath)
    {
        setLastWrittenAutosaveJson ({}, {});
        return;
    }
    if (target.existsAsFile()
        && dusk::fs::loadFileAsString (toPath (target)) == lastWrittenAutosaveJson.toStdString()
        && ! target.deleteFile()) return;
    setLastWrittenAutosaveJson ({}, {});
    // That autosave queued track files of a state since undone; the writer
    // skips any that already hold the saved one.
    engine.queueMidiTrackFiles();
}

void MainComponent::writeAutosave()
{
    if (! sameFolderRecovery.expired() || ! protectedAutosaveSession.expired() || ! runningRenders().empty()) return;
    const auto dir = toFile (sidecarFolder());
    if (dir == juce::File()) return;

    // Ensure the directory exists before serialising. setSessionDirectory's
    // ctor path normally handles this, but a session that was constructed
    // via the default ~/Music/Dusk Studio/Untitled fallback may never have been
    // touched on disk yet.
    dir.createDirectory();

    // Control snapshots are safe during playback; opaque plug-in state waits for Save.
    engine.publishPluginStateForSave (/*capturePluginState*/ false);
    engine.publishTransportStateForSave();
    normalizePluginBaselines();

    const juce::String json = SessionSerializer::serialize (session);
    // A hash match is only a filter: names such as Aa and BB collide.
    const auto stripped = stripVolatileStateForDirtyCompare (json);
    const auto strippedHash = dirtyComparisonHash (stripped);
    const auto target = getAutosaveFileFor (dir);
    if (toPath (target) != lastWrittenAutosavePath)
        setLastWrittenAutosaveJson ({}, {});
    if (savedBaselineOnDisk && strippedHash == lastSavedSessionStrippedHash
        && stripped == stripVolatileStateForDirtyCompare (lastSavedSessionJson))
    {
        if (! saveIncomplete) discardWrittenAutosave();
        return;
    }
    if (strippedHash == lastWrittenAutosaveStrippedHash
        && stripped == stripVolatileStateForDirtyCompare (lastWrittenAutosaveComparisonJson)) return;

    // The MIDI track files go whether or not the autosave itself lands.
    engine.queueMidiTrackFiles();
    if (! SessionSerializer::writeAtomic (target, json))
    {
        DBG ("MainComponent: autosave write failed at " << target.getFullPathName());
        return;
    }
    setLastWrittenAutosaveJson (json, toPath (target));
}

void MainComponent::setLastSavedSessionJson (const juce::String& json)
{
    saveIncomplete = false;
    savedBaselineOnDisk = true;
    lastSavedSessionJson = json;
    savedPluginNormalizationBaseline = engine.capturePluginNormalizationBaseline();
    auto pluginStates = engine.pluginStateBaseline();
    pluginStates.keepUncapturedFrom (savedPluginStateBaseline);
    savedPluginStateBaseline = pluginStates;
    const auto stripped  = stripVolatileStateForDirtyCompare (json);
    lastSavedSessionStrippedHash = dirtyComparisonHash (stripped);
}

void MainComponent::setLastWrittenAutosaveJson (const juce::String& json,
                                               const std::filesystem::path& path)
{
    lastWrittenAutosaveJson = json;
    lastWrittenAutosaveComparisonJson = json.toStdString();
    autosavePluginNormalizationBaseline = engine.capturePluginNormalizationBaseline();
    lastWrittenAutosavePath = path;
    const auto stripped     = stripVolatileStateForDirtyCompare (json);
    lastWrittenAutosaveStrippedHash = dirtyComparisonHash (stripped);
}

void MainComponent::normalizePluginBaselines()
{
    engine.normalizePluginStateBaseline (savedPluginStateBaseline);
    auto saved = lastSavedSessionJson.toStdString();
    if (engine.normalizePluginBaseline (savedPluginNormalizationBaseline, saved))
    {
        lastSavedSessionJson = saved;
        lastSavedSessionStrippedHash = dirtyComparisonHash (
            stripVolatileStateForDirtyCompare (lastSavedSessionJson));
    }
    if (engine.normalizePluginBaseline (autosavePluginNormalizationBaseline, lastWrittenAutosaveComparisonJson))
        lastWrittenAutosaveStrippedHash = dirtyComparisonHash (
            stripVolatileStateForDirtyCompare (lastWrittenAutosaveComparisonJson));
}

void MainComponent::timerCallback()
{
    // The audio thread is independent of the message thread, so a slow JSON
    // serialise here doesn't glitch playback. Still, we want autosave cheap -
    // SessionSerializer::save on a 16-track session should land well under
    // 30 ms.
    writeAutosave();

    // A device rate changed in Settings after the session was opened silently
    // detunes every recorded WAV (playback is 1:1, no SRC). Nag once per
    // mismatch; the latch re-arms when the rates agree again.
    const double deviceSr = engine.getCurrentSampleRate();
    if (session.sessionSampleRate > 0.0 && deviceSr > 0.0)
    {
        const bool mismatch = std::abs (session.sessionSampleRate - deviceSr) > 0.5;
        if (! mismatch)
        {
            warnedSampleRateMismatch = false;
        }
        else if (! warnedSampleRateMismatch)
        {
            warnedSampleRateMismatch = true;
            showDuskAlert (*this, "Sample-rate mismatch",
                "The audio device now runs at " + juce::String ((int) deviceSr)
                + " Hz but this session's audio was made at "
                + juce::String ((int) session.sessionSampleRate) + " Hz.\n\n"
                "Recorded tracks will play at the wrong speed and pitch, and "
                "new recordings will not match the old ones. Switch the device "
                "back to " + juce::String ((int) session.sessionSampleRate)
                + " Hz in Settings unless this is deliberate.");
        }
    }
}

void MainComponent::publishSessionForComparison()
{
    // Publish live plugin + transport/tape state into the Session model first -
    // the serializer reads only from Session, so without this a just-touched
    // plugin/tape param stays at its last-published value and the compare would
    // falsely read clean. Audio is live here, so no plug-in state capture.
    engine.serviceNativeParamQueues();
    engine.publishPluginStateForSave (/*capturePluginState*/ false);
    engine.publishTransportStateForSave();
}

bool MainComponent::currentSessionDirty()
{
    publishSessionForComparison();
    normalizePluginBaselines();

    if (saveIncomplete || engine.pluginStateChangedSince (savedPluginStateBaseline)) return true;

    // Compare with volatile state stripped (playhead / view / timestamps)
    // so transient fields don't flip the raw JSON on an otherwise-clean session.
    const auto strippedCurrent = stripVolatileStateForDirtyCompare (SessionSerializer::serialize (session));
    const auto strippedSaved   = stripVolatileStateForDirtyCompare (lastSavedSessionJson);
    if (lastSavedSessionJson.isEmpty())
    {
        const auto sidecar = sidecarFolder();
        return autosaveIsNewerThan (toFile (sidecar / "session.json"), sidecar);
    }

    if (strippedCurrent != strippedSaved) return true;

    // Undo can restore the saved state before the next heartbeat removes its
    // previous recovery point. Only discard a sidecar this instance wrote.
    discardWrittenAutosave();
    return false;
}

void MainComponent::resumeQuitAfterRender()
{
    // Polled rather than waited on: the worker hands the engine back through
    // this thread, so blocking it here would never finish.
    SafePointer<MainComponent> safe (this);
    dusk::Timer::callAfterDelay (50, [safe]
    {
        auto* self = safe.getComponent();
        if (self == nullptr) return;
        if (! runningRenders().empty())
        {
            self->resumeQuitAfterRender();
            return;
        }
        shutdown::emitPhase ("phase 0b: render stopped, quit continues");
        self->quitWaitsForRender = false;
        self->requestQuit();
    });
}

bool MainComponent::quitWouldLoseChanges()
{
    // Take the window back before the dirty check, and WITHOUT saving: the
    // titlebar X reaches here past both the dim and the native child, and the
    // sidecar write has to wait for the user's answer or Don't Save and Cancel
    // would each commit the notepad behind their backs. notepadDirty survives
    // into the check below, and the modal hook then finds nothing left to close.
    yieldNotepadWindow (/*saveChanges*/ false);

    // A take still recording is not in the session until the stop commits it,
    // so a check run first reads a saved session as clean and the shutdown then
    // commits the take after the last chance to save it. After the notepad
    // yield, because a take stopped with errors raises an alert, and that
    // alert's modal hook would save the notepad. Not while a render runs: its
    // worker owns the transport until requestQuit has cancelled it.
    if (runningRenders().empty())
        stopTransportForSessionSwitch();

    // Industry-standard dirty-only prompt. Compare the live serialized
    // session JSON against the snapshot we took at the last successful
    // save (or session load) - any single-knob / fader / region edit
    // diverges the JSON immediately, so this catches changes that the
    // autosave-timestamp check below would miss (autosave fires every
    // 30 s; closing within that window with a moved fader used to skip
    // the prompt and silently lose the change). autosaveIsNewerThan
    // stays as a belt-and-braces fallback for sessions where we somehow
    // didn't seed lastSavedSessionJson.
    return currentSessionDirty() || notepadDirty;
}

void MainComponent::requestQuit()
{
    // A render's worker owns the transport and the audio callback until it
    // stops, and every path from here stops or detaches them. Cancel it the way
    // its own Cancel does and take the quit up again once it has stopped; a
    // quit asked for meanwhile is the same quit.
    if (quitWaitsForRender) return;
    if (const auto renders = runningRenders(); ! renders.empty())
    {
        shutdown::emitPhase ("phase 0: cancel the running render before quitting");
        for (auto* render : renders)
            render->cancelRender();
        quitWaitsForRender = true;
        resumeQuitAfterRender();
        return;
    }

    const bool dirty = quitWouldLoseChanges();

    if (! dirty)
    {
        // Injected input still holds the scenario host and context on its stack.
        SafePointer<MainComponent> safe (this);
        dusk::callAsync ([safe]
        {
            if (safe != nullptr) safe->beginSafeShutdown();
        });
        return;
    }

    if (quitModal.isOpen()) return;  // user double-clicked the X

    auto dialog = std::make_unique<QuitConfirmDialog>();
    dialog->setSize (440, 200);

    // Each handler defers its body via callAsync so the button-click
    // call stack fully unwinds before we destruct the dialog. Closing
    // an EmbeddedModal that owns the dialog from inside the dialog's
    // own button callback was a use-after-free against the std::function
    // backing the button's onClick, and the resulting message-thread
    // corruption was the trigger for the GNOME compositor crash on
    // Save / Don't Save. EmbeddedModal::close defends against this on
    // its end too (it move-captures the body into a callAsync), but
    // deferring at the call site is the canonical idiom.
    //
    // Save / Don't Save also detach the audio callback up front: the app
    // is about to shut down, so audio stays off through the save (which
    // may wait on the Save As browser) and the teardown that follows.
    juce::Component::SafePointer<MainComponent> safeThis (this);

    dialog->onCancel = [safeThis]
    {
        dusk::callAsync ([safeThis]
        {
            if (auto* self = safeThis.getComponent())
                self->quitModal.close();
        });
    };
    dialog->onDontSave = [safeThis]
    {
        // "Don't save" means discard - delete the autosave too, so the next
        // launch doesn't offer to recover the work the user just discarded.
        // Recovery is then reserved for an actual crash (unclean exit, where
        // this clean-shutdown path never runs and the autosave survives).
        dusk::callAsync ([safeThis]
        {
            if (auto* self = safeThis.getComponent())
            {
                self->discardAutosave();
                // The user explicitly chose Don't Save for every dirty part of
                // the session, including the notepad sidecar. Prevent the
                // staged shutdown's normal sidecar flush from overriding that
                // choice.
                self->notepadDirty = false;
                self->quitModal.close();
                self->beginSafeShutdown();
            }
        });
    };
    dialog->onSave = [safeThis]
    {
        const bool fromScenario = safeThis != nullptr && safeThis->guiScenarioPointerInput;
        // saveSessionAndThen handles both the sync (existing dir) and
        // async (Save As file chooser) paths. Close the modal first so
        // the chooser, if it opens, isn't fighting our overlay for
        // input. On save success, quit; on failure (chooser cancel,
        // disk error) the user is left in the app as it was before Quit.
        dusk::callAsync ([safeThis, fromScenario]
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;
            self->quitModal.close();

            // Injected Save clicks keep their driver for Save As cancellation.
            if (! fromScenario)
                self->guiRun.reset();

            // Quiesce engine BEFORE saveSessionAndThen, as shutdown
            // would. stopTimer prevents the autosave timer from re-
            // entering a save mid-shutdown.
            self->stopTimer();
            self->engine.detachAudioCallback();
            self->engineDetached = true;

            const int serial = ++self->quitSaveSerial;
            self->saveSessionAndThen ([safeThis, serial] (bool ok)
            {
                auto* s = safeThis.getComponent();
                if (s == nullptr) return;
                if (ok)
                {
                    dusk::callAsync ([safeThis]
                    {
                        if (safeThis != nullptr) safeThis->beginSafeShutdown();
                    });
                    return;
                }
                if (s->quitSaveSerial != serial)
                    return;
                // The quit is abandoned, so hand back what quiescing for it
                // took. saveSessionTo leaves the callback as it found it.
                s->engine.reattachAudioCallback();
                s->engineDetached = false;
                s->startTimer (appconfig::getAutosaveIntervalSeconds() * 1000);
            });
        });
    };

    // Focus-locked: save-before-quit MUST go through Save / Don't Save /
    // Cancel. Esc and click-outside would let the user dismiss with no
    // decision, leaving the dirty state ambiguous and the X-button quit
    // request silently swallowed. Shortcuts stay off too: a take started under
    // the prompt would begin after the check and end in the shutdown.
    quitModal.show (*this, std::move (dialog), /*onDismiss*/ {},
                       /*dismissOnClickOutside*/ false,
                       /*dismissOnEscape*/        false,
                       /*dimAlpha*/ 0.55f, /*hidePluginEditors*/ true,
                       /*useOverlay*/ true, /*forwardShortcuts*/ false);
    quitModal.themeBackdrop();
}

void MainComponent::leakAllPluginInstancesForShutdown()
{
    // Scenario cleanups can still use the window, session and plugin instances.
    guiRun.reset();
    engine.leakAllPluginInstancesForShutdown();
}

void MainComponent::beginSafeShutdown()
{
    // Quiesce the engine + tear down native window peers in an order
    // the host windowing system can keep up with. Several earlier
    // shutdown variants were observed to crash Mutter on Linux/
    // Wayland; this one walks a deliberately conservative sequence
    // and prints a stderr marker before each phase so a future crash
    // gives us a precise line number ("which phase did we die in?").
    //
    // Idempotent on the autosave timer + audio callback removal so
    // the quit-save path can detach those up front (to make the
    // intervening save fast) and still call beginSafeShutdown() to
    // finish the teardown. That stays a single entry into the sequence:
    // the phases below span message-loop ticks, and a second entry would
    // re-run them over a tree the first one has already dismantled.
    if (shutdownInProgress)
    {
        shutdown::emitPhase ("re-entry ignored: shutdown already in progress");
        return;
    }
    shutdownInProgress = true;
    pluginpicker::closeForShutdown();

    if (guiRun != nullptr)
    {
        guiRun.reset();
        engineDetached = ! engine.isAudioCallbackRegistered();
    }

    shutdown::emitPhase ("phase 1: stop autosave timer");
    stopTimer();

    shutdown::emitPhase ("phase 1b: close native session notepad");
    dismissNotepad (true);

    shutdown::emitPhase ("phase 2: stop transport (commits in-flight recording)");
    auto& transport = engine.getTransport();
    if (transport.isRecording() || transport.isPlaying())
        engine.stop();

    // Before any plug-in is torn down: plug-in destructors have aborted at
    // shutdown before, and the engine's destructor is the only other drain.
    shutdown::emitPhase ("phase 2b: write MIDI recovery files");
    engine.flushMidiRecoveryFiles();

    if (! engineDetached)
    {
        shutdown::emitPhase ("phase 3: detach audio callback");
        engine.detachAudioCallback();
        engineDetached = true;
    }
    else
    {
        shutdown::emitPhase ("phase 3: audio callback already detached (skipping)");
    }

    shutdown::emitPhase ("phase 3b: release plugin resources (setActive(false) on each)");
    // Quiesce every plugin BEFORE editor windows + engine destructors
    // start running. Diva's terminate() (called inside its destructor)
    // tries to talk back to the host's VST3 context; that's only safe
    // when the plugin already considers itself inactive. Without this,
    // ~VST3PluginInstance has been observed to abort with
    // __cxa_pure_virtual on session shutdown.
    engine.releaseAllPluginResources();

    shutdown::emitPhase ("phase 4: drop plugin editor windows");
    if (consoleView != nullptr)
        consoleView->dropAllPluginEditors (NativeEditorTeardown::LeakForExit);
    // JUCE AUX plugin editors tear down fine with the normal ~MainWindow -> ~AuxView
    // cascade. NATIVE editors (CLAP, LV2, VST3) do NOT: each opens its own X11
    // Display + a host window parented into the main peer, and its close (plugin-UI
    // destroy + XCloseDisplay) hangs if it runs in the late cascade after the main
    // peer is gone - CLAP/LV2 additionally leak their plugin UIs there. Tear them
    // down here - main peer + message loop alive, audio callback detached (phase 3).
    if (auxView != nullptr)
        auxView->dropAllNativeEditors (NativeEditorTeardown::LeakForExit);

    shutdown::emitPhase ("phase 5: flush window operations");
    duskstudio::platform::flushWindowOperations();

    // Walk every juce::TopLevelWindow so any future window class
    // (mastering popout, file dialog left open) inherits the
    // protection without per-site plumbing.
    shutdown::emitPhase ("phase 5b: clear keyboard focus from every top-level window");
    for (int i = juce::TopLevelWindow::getNumTopLevelWindows(); --i >= 0;)
        if (auto* w = juce::TopLevelWindow::getTopLevelWindow (i))
            duskstudio::platform::prepareForTopLevelDestruction (*w);

    // Yield to mutter's compositor loop so it ticks a focus-out /
    // focus-in cycle and updates its internal focus_window tracker
    // before phase 6's unmap arrives. Without this gap, mutter sees
    // the unmap before processing the EWMH activate above and trips
    // meta_window_unmanage.
    juce::Component::SafePointer<MainComponent> safeThis (this);
    dusk::callAsync ([safeThis]
    {
        auto* self = safeThis.getComponent();
        if (self == nullptr) return;

        shutdown::emitPhase ("phase 6: hide main window");
        if (auto* tlw = self->getTopLevelComponent())
            tlw->setVisible (false);
        duskstudio::platform::flushWindowOperations();

        duskstudio::platform::clearXInputFocus();

        shutdown::emitPhase ("phase 7: defer systemRequestedQuit to next message-loop tick");
        dusk::callAsync ([]
        {
            shutdown::emitPhase ("phase 7b: posting systemRequestedQuit");
            if (auto* app = juce::JUCEApplicationBase::getInstance())
                app->systemRequestedQuit();
        });
    });

    shutdown::emitPhase ("phase 8: beginSafeShutdown returning to message loop (yield to mutter)");
}

bool MainComponent::saveGoesInPlace() const
{
    return sessionOnDisk && session.getSessionDirectory().getChildFile ("session.json").existsAsFile();
}

void MainComponent::saveSessionAndThen (std::function<void(bool)> onComplete)
{
    if (refusedWhileBusy ("Session not saved"))
    {
        if (onComplete) onComplete (false);
        return;
    }
    const auto dir = session.getSessionDirectory();
    if (saveGoesInPlace())
    {
        saveSessionTo (toPath (dir), std::move (onComplete));
        return;
    }

    // No prior save - open a Save As dialog where the user types the session
    // name and picks a parent directory in one step. The chooser is in
    // saveMode | canSelectFiles so the OS shows a filename text field; we
    // then treat the resulting "file" path as the session folder we'll
    // create (saveSessionTo already creates the directory if missing).
    auto startDir = session.getSessionDirectory().getParentDirectory();
    if (! startDir.isDirectory())
        startDir = toFile (defaultSessionsFolder());
    if (! startDir.exists()) startDir.createDirectory();

    juce::String defaultName = session.getSessionDirectory().getFileName();
    if (defaultName.isEmpty() || ! sessionOnDisk || defaultName == "Untitled") defaultName = "MySong";

    filebrowser::open (*this, {
        /*title*/                  "Save session as...",
        /*initialFileOrDirectory*/ startDir.getChildFile (defaultName),
        /*filePatternsAllowed*/    {},
        /*mode*/                   filebrowser::Mode::Save,
        /*selectDirectories*/      false,
        /*saveAnswerIsFolder*/     true,
    },
    [this, onComplete = std::move (onComplete)] (juce::File chosen)
    {
        if (chosen == juce::File())
        {
            if (onComplete) onComplete (false);
            return;
        }
        saveSessionTo (toPath (chosen), onComplete);
    });
}

void MainComponent::saveAsPrompt()
{
    // Single-dialog Save As: filename text field + folder browser in one
    // step. The typed name becomes the session folder; the navigated
    // directory becomes its parent. Replaces the old two-step modal-then-
    // chooser flow which only let the user browse, never type.
    if (refusedWhileBusy ("Session not saved")) return;
    auto startDir = session.getSessionDirectory().getParentDirectory();
    if (! startDir.isDirectory())
        startDir = toFile (defaultSessionsFolder());
    if (! startDir.exists()) startDir.createDirectory();

    juce::String defaultName = session.getSessionDirectory().getFileName();
    if (defaultName.isEmpty() || ! sessionOnDisk || defaultName == "Untitled") defaultName = "MySong";

    filebrowser::open (*this, {
        /*title*/                  "Save session as...",
        /*initialFileOrDirectory*/ startDir.getChildFile (defaultName),
        /*filePatternsAllowed*/    {},
        /*mode*/                   filebrowser::Mode::Save,
        /*selectDirectories*/      false,
        /*saveAnswerIsFolder*/     true,
    },
    [this] (juce::File chosen)
    {
        if (chosen == juce::File()) return;
        saveSessionTo (toPath (chosen));
    });
}

void MainComponent::openSessionPath (const juce::File& path)
{
    // Accept either the session.json itself or the session directory holding it.
    const bool isFolder = path.isDirectory();
    const auto sessionJson = isFolder ? path.getChildFile ("session.json") : path;

    // A folder whose session.json has gone still opens, into the alert that
    // offers its autosave and backups. One with no session's files in it is
    // not a session, and is ignored.
    if (isFolder ? savecheck::holdsSessionFiles (toPath (path)) : path.hasFileExtension ("json"))
    {
        // A handed-over session ends a startup pick still in flight. Its browser
        // may be replaced by the switch's own Save As, which would never answer,
        // and the startup dialog must not come back over the session either way.
        startupPickInFlight = 0;
        // Clear the startup New / Open-recent flow first so a CLI / file-manager
        // open doesn't stack a session-load (recovery) modal over the startup
        // dialog. dismissStartupDialog tears down asynchronously, so defer the
        // load into its completion callback - otherwise the recovery prompt
        // would open on top of the still-present startup dialog.
        juce::Component::SafePointer<MainComponent> safeThis (this);
        // A Save in the prompt below runs retention, which could otherwise
        // remove the very backup handed over before it is read.
        auto pin = std::make_shared<sessionbackups::Pin> (toPath (sessionJson));
        dismissStartupDialog ([safeThis, sessionJson, pin]
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;

            // Unannounced - a double-click in a file manager, on a window that
            // may hold hours of unsaved work - so it takes the same route the
            // in-app open paths take.
            self->guardSessionSwitchThen (
                "Save changes before opening another session?",
                "Another session was opened from outside Dusk Studio, and your "
                "current session has unsaved changes. If you don't save, those "
                "changes are discarded when the other session opens.",
                [safeThis, sessionJson, pin]
            {
                if (auto* s = safeThis.getComponent())
                    s->loadSessionFromJson (sessionJson, [pin] (bool) {});
            });
        });
    }
}

bool MainComponent::answerRecoveryPrompt (int choice)
{
    auto* prompt = dynamic_cast<AutosaveRecoveryDialog*> (recoveryModal.getBody());
    if (prompt == nullptr) return false;
    const auto press = choice == 0 ? prompt->onRecover
                : choice == 1 ? prompt->onLoad
                              : prompt->onCancel;
    if (press) press();
    return true;
}

bool MainComponent::loadSessionFromJson (const juce::File& sessionJson,
                                         std::function<void (bool loaded)> onComplete)
{
    const auto folder = sessionFolderFor (toPath (sessionJson));
    const auto dir = toFile (folder);
    if (! sessionJson.existsAsFile())
    {
        setStatusForPath ("No session at", sessionJson);
        showOpenFailure (toPath (sessionJson), folder, { SessionLoadFailure::FileUnavailable, 0, 0 },
                         std::move (onComplete), {});
        return false;
    }

    // Recovery prompt path. The dialog is async so we hand it a continuation
    // that runs the actual load once the user has picked. The synchronous
    // bool return reflects only "we accepted the load attempt"; the load
    // itself completes after the dialog dismisses. A session a newer version saved
    // gets no such offer: its autosave would roll it back.
    if (autosaveIsNewerThan (sessionJson, folder)
        && ! SessionSerializer::isFromNewerVersion (toPath (sessionJson))
        && ! SessionSerializer::isFromNewerVersion (folder / "session.json"))
    {
        const auto autosave = getAutosaveFileFor (dir);
        juce::Component::SafePointer<MainComponent> safe (this);

        auto body = std::make_unique<AutosaveRecoveryDialog> (
            dir,
            autosave  .getLastModificationTime(),
            sessionJson.getLastModificationTime());
        body->setSize (560, 280);

        // The startup scan waits past the prompt, and past any alert a load
        // that fails raises.
        const auto afterwards = [safe, onComplete] (bool loaded)
        {
            if (auto* self = safe.getComponent())
                self->maybeStartStartupPluginScan();
            if (onComplete) onComplete (loaded);
        };
        const auto accept = openAfterOffer (folder, afterwards, {}, true);
        auto* raw = body.get();
        raw->onRecover = [safe, file = toPath (autosave), accept]
        {
            if (auto* self = safe.getComponent())
            {
                self->recoveryModal.close();
                accept (file);
            }
        };
        raw->onLoad = [safe, file = toPath (sessionJson), accept]
        {
            if (auto* self = safe.getComponent())
            {
                self->recoveryModal.close();
                accept (file);
            }
        };
        raw->onCancel = [safe, onComplete]
        {
            if (auto* self = safe.getComponent())
            {
                self->recoveryModal.close();
                self->maybeStartStartupPluginScan();
                if (onComplete) onComplete (false);
            }
        };

        recoveryModal.show (*this, std::move (body),
                              [safe, onComplete]
                              {
                                  if (auto* self = safe.getComponent())
                                  {
                                      self->recoveryModal.close();
                                      self->maybeStartStartupPluginScan();
                                      if (onComplete) onComplete (false);
                                  }
                              },
                              /*dismissOnClickOutside*/ true, /*dismissOnEscape*/ true,
                              /*dimAlpha*/ 0.55f, /*hidePluginEditors*/ true,
                              /*useOverlay*/ true, /*forwardShortcuts*/ false);
        recoveryModal.themeBackdrop();
        return true;
    }

    return finishOpening (toPath (sessionJson), folder, std::move (onComplete), {});
}

std::shared_ptr<MainComponent::OpenOffer> MainComponent::captureOpenOffer()
{
    publishSessionForComparison();
    auto offer = std::make_shared<OpenOffer>();
    offer->outgoing = loadedSession;
    offer->plugins = engine.livePluginStateBaseline();
    offer->normalization = engine.capturePluginNormalizationBaseline();
    offer->json = SessionSerializer::serializeUtf8 (session);
    return offer;
}

bool MainComponent::unchangedSinceOffer (OpenOffer& offer)
{
    // Don't Save covers only the edits present when we asked. A control
    // surface can still record or edit while the browser or alert is open.
    publishSessionForComparison();
    engine.normalizePluginStateBaseline (offer.plugins);
    engine.normalizePluginBaseline (offer.normalization, offer.json);
    return ! engine.pluginStateChangedSince (offer.plugins)
        && offer.json == SessionSerializer::serializeUtf8 (session);
}

bool MainComponent::acceptSessionBrowser (OpenOffer& offer)
{
    if (offer.outgoing.expired() || refusedWhileRendering ("Session not switched")) return false;
    stopTransportForSessionSwitch();
    if (unchangedSinceOffer (offer) || ! currentSessionDirty()) return true;
    setStatusText ("Session not switched: the current session changed. Save or try again.");
    return false;
}

std::function<void (const std::filesystem::path&)> MainComponent::openAfterOffer (
    const std::filesystem::path& dir, std::function<void (bool)> answer, FailedOpens failed, bool hasAutosave)
{
    auto offer = captureOpenOffer();
    if (hasAutosave && savecheck::isSameLocation (dir, sidecarFolder())) sameFolderRecovery = offer;
    return [this, offer, dir, answer, failed] (const std::filesystem::path& file)
    {
        if (offer->outgoing.expired()) return answer (false);
        // Saving the outgoing session can run retention on the chosen backup.
        auto pin = std::make_shared<sessionbackups::Pin> (file);
        guardSessionSwitchThen (
            "Save changes before opening another session?",
            "Your current session has unsaved changes. If you don't save, "
            "those changes are discarded when the other session opens.",
            [this, outgoing = offer->outgoing, file, dir, answer, failed, pin]
            {
                if (outgoing.expired()) return answer (false);
                finishOpening (file, dir, answer, failed);
            },
            [answer] { answer (false); }, offer.get());
    };
}

bool MainComponent::finishOpening (const std::filesystem::path& sessionJson, const std::filesystem::path& sessionDir,
                                   std::function<void (bool loaded)> onComplete, FailedOpens failedBefore)
{
    // A backup or an autosave, once open, is saved over the folder's session.json. Beside
    // one from a newer version neither opens: that file is tried instead, and the alert
    // says what it needs.
    const auto current = sessionDir / "session.json";
    const auto& file = SessionSerializer::isFromNewerVersion (current) ? current : sessionJson;
    SessionLoadError failure;
    const bool loaded = finishLoadingSessionFrom (toFile (file), toFile (sessionDir), &failure);
    if (loaded || failure.failure == SessionLoadFailure::None)
    {
        if (onComplete) onComplete (loaded);
        return loaded;
    }
    showOpenFailure (file, sessionDir, failure, std::move (onComplete), std::move (failedBefore));
    return false;
}

void MainComponent::showOpenFailure (const std::filesystem::path& failed, const std::filesystem::path& dir,
                                     const SessionLoadError& error, std::function<void (bool loaded)> onComplete,
                                     FailedOpens failedBefore)
{
    namespace stdfs = std::filesystem;
    SafePointer<MainComponent> safe (this);
    auto reply = std::make_shared<PromptReply>();
    // The startup scan waits past the alert.
    reply->onComplete = [safe, done = std::move (onComplete)] (bool loaded)
    {
        if (auto* self = safe.getComponent())
            self->maybeStartStartupPluginScan();
        if (done) done (loaded);
    };
    const auto answer = [reply] (bool loaded) { reply->answer (loaded); };
    const DuskModalPlacement placement { &openFailureModal, /*forwardShortcuts*/ false };

    // Rolling back to a backup or the autosave would lose what the newer
    // version saved, and the next save would replace it.
    if (error.failure == SessionLoadFailure::NewerVersion)
    {
        showDuskAlert (*this, openalert::kNewerVersionTitle,
                       openalert::newerVersionMessage (failed.u8string(), error.fileVersion, error.supportedVersion),
                       [answer] { answer (false); }, placement);
        return;
    }

    std::error_code ec;
    const auto failedType = stdfs::symlink_status (dusk::fs::nativeIOPath (failed), ec).type();
    openalert::WontOpen report;
    report.file = failed.u8string();
    report.problem = error.failure == SessionLoadFailure::InvalidJson     ? openalert::Problem::Damaged
                   : error.failure == SessionLoadFailure::MigrationFailed ? openalert::Problem::NotMigrated
                   : failedType == stdfs::file_type::not_found            ? openalert::Problem::Missing
                                                                          : openalert::Problem::Unreadable;

    // Nothing that has failed since the user asked for this session is
    // offered again, and no backup newer than one that failed.
    auto failedNow = std::move (failedBefore);
    const auto autosave = dir / "session.json.autosave";
    if (savecheck::isSameLocation (autosave, failed)) failedNow.autosave = true;
    if (isBackupOf (failed, dir)
        && (failedNow.oldestBackup.empty()
            || failed.filename().u8string() < failedNow.oldestBackup.filename().u8string()))
        failedNow.oldestBackup = failed;

    const bool hasAutosave = stdfs::is_regular_file (dusk::fs::nativeIOPath (autosave), ec);
    const bool offersAutosave = hasAutosave && ! failedNow.autosave;
    report.autosave = offersAutosave;
    if (const auto written = dusk::fs::lastModificationTimeSecs (autosave); offersAutosave && written > 0)
        report.autosaveTime = localMinuteText ((std::time_t) written);

    // One that holds the same bytes as the file that failed would fail the same way.
    auto backup = sessionbackups::newest (dir, failedNow.oldestBackup);
    while (backup && sessionbackups::sameBytes (failed, *backup))
        backup = sessionbackups::newest (dir, *backup);
    if (backup)
    {
        report.backup = true;
        if (const auto savedAt = sessionbackups::savedAtOf (*backup))
            report.backupTime = localMinuteText (std::chrono::system_clock::to_time_t (*savedAt));
        report.backupIsOlder = ! failedNow.oldestBackup.empty();
        // Any load but the autosave's own removes it.
        report.discardsAutosave = hasAutosave;
    }
    report.savesAtOnce = sessionbackups::canKeepCurrent (dir);
    // A file that cannot be read cannot be copied, so nothing keeps it.
    report.keepsFile = failedType == stdfs::file_type::regular && report.problem != openalert::Problem::Unreadable
                    && (isBackupOf (failed, dir)
                        || (report.savesAtOnce && savecheck::isSameLocation (failed, dir / "session.json")));
    if (stdfs::is_directory (dusk::fs::nativeIOPath (dir / "midi"), ec))
        report.midiFolder = (dir / "midi").u8string();

    const auto message = openalert::wontOpenMessage (report);
    if (! offersAutosave && ! backup)
    {
        showDuskAlert (*this, openalert::kWontOpenTitle, message, [answer] { answer (false); }, placement);
        return;
    }

    // The load waits a tick, so it does not replace the alert's body while that
    // body's own button runs. Counted as an open prompt until it runs, so
    // nothing opens in that tick for the load to land on without asking.
    const auto accept = openAfterOffer (dir, answer, failedNow, hasAutosave);
    const auto open = [safe, accept, answer] (const stdfs::path& file)
    {
        return [safe, accept, answer, file]
        {
            if (auto* self = safe.getComponent()) ++self->offerLoadsPending;
            dusk::callAsync ([safe, accept, answer, file]
            {
                if (auto* self = safe.getComponent())
                {
                    --self->offerLoadsPending;
                    accept (file);
                }
                else
                    answer (false);
            });
        };
    };
    // Left to right as Recover from autosave? has them: Cancel, then the saved
    // state, then the autosave's newer one.
    std::vector<DuskDecisionAction> actions { { "Cancel", [answer] { answer (false); } } };
    if (backup) actions.push_back ({ openalert::backupButton (report), open (*backup) });
    if (offersAutosave) actions.push_back ({ openalert::kOpenAutosave, open (autosave) });
    showDuskDecision (*this, openalert::kWontOpenTitle, message, std::move (actions), placement);
}

bool MainComponent::finishLoadingSessionFrom (const juce::File& sourceJson,
                                                 const juce::File& dir,
                                                 SessionLoadError* failure)
{
    if (failure != nullptr) *failure = {};
    // Flush the outgoing session's notepad while getSessionDirectory() still
    // points at it. A write failure leaves the outgoing document dirty and
    // aborts the switch instead of replacing its in-memory text.
    if (! saveNotepadNow())
    {
        showDuskAlert (*this, "Notepad save failed",
                       "Dusk Studio could not write the current session's notepad, so it "
                       "did not switch sessions - loading now would discard your notes.\n\n"
                       "They are still open in memory. If this session has never been "
                       "saved, save it first; otherwise check disk space and folder "
                       "permissions, then try again.");
        return false;
    }

    // Every session switch lands here, and none may move the directory with a
    // take still running - RecordManager resolves its writers against it.
    stopTransportForSessionSwitch();
    // A key held on the piano roll's keyboard ends with the session it was
    // played in: its note-off is queued now, not sent into the next session.
    engine.releaseAuditions();
    if (consoleView != nullptr) consoleView->closeForSessionReplace();

    const auto t0 = juce::Time::getMillisecondCounterHiRes();

    // load() resolves the session's relative audio and mastering paths against
    // getSessionDirectory(), so the directory moves first. It also returns
    // false before touching the model, and a session describing one folder
    // while pointing at another writes itself, and its notepad, over the folder
    // it failed to read.
    const auto previousDir = session.getSessionDirectory();
    session.setSessionDirectory (dir);

    SessionLoadError loadError;
    const auto vst3 = engine.getPluginManager().standardHostRunsVst3()
        ? SessionSerializer::Vst3LoadPolicy::Preserve
        : SessionSerializer::Vst3LoadPolicy::MigrateLegacy;
    if (! SessionSerializer::load (session, sourceJson, &loadError, vst3))
    {
        if (failure != nullptr) *failure = loadError;
        session.setSessionDirectory (previousDir);
        if (loadError.failure == SessionLoadFailure::NewerVersion)
        {
            const auto message = "Session format " + std::to_string (loadError.fileVersion)
                + " is newer than supported format " + std::to_string (loadError.supportedVersion)
                + ". Upgrade Dusk Studio to open";
            setStatusForPath (message.c_str(), sourceJson);
        }
        else setStatusForPath ("Load failed", sourceJson);
        return false;
    }
    const auto tAfterParse = juce::Time::getMillisecondCounterHiRes();
    loadedSession = std::make_shared<char>();
    // The dismissed dialog still holds its offer until the next message tick.
    sameFolderRecovery.reset();
    releaseMidiJournalFolder();

    // The notepad is session-bound: drop any open editor from the previous
    // session and adopt the new session's sidecar.
    dismissNotepad (false);
    notepadText  = SessionSerializer::loadNotepad (dir);
    notepadDirty = false;

    const bool loadedFromAutosave =
        sourceJson.getFileName().endsWithIgnoreCase (".autosave");
    const bool loadedFromBackup = isBackupOf (toPath (sourceJson), toPath (dir));

    // When the user chose "load saved session" the autosave's job is done -
    // they made a deliberate choice to discard it, so clean up for the next
    // load. When RECOVERING from the autosave, keep it: until the recovered
    // state is persisted to session.json (at the tail of this function) the
    // autosave file is the only durable copy. saveSessionTo deletes it on
    // success.
    if (! loadedFromAutosave)
        deleteAutosaveFor (dir);

    // Sample-rate policy: region WAVs play 1:1 (no SRC in the playback path),
    // so the device must run at the session's canonical rate for correct
    // speed and pitch. Legacy sessions (no stored rate) adopt the device's.
    // On a mismatch, try to switch the device; when that fails, warn loudly -
    // the session still opens, but audio runs fast/slow until the rates
    // match.
    warnedSampleRateMismatch = false;
    {
        const double deviceSr = engine.getCurrentSampleRate();
        if (session.sessionSampleRate <= 0.0)
        {
            session.sessionSampleRate = deviceSr;
        }
        else if (deviceSr > 0.0
                 && std::abs (session.sessionSampleRate - deviceSr) > 0.5)
        {
            const auto err = engine.getDeviceManager().setSessionSampleRate (session.sessionSampleRate);
            const double after = engine.getDeviceManager().getSetup().sampleRate;
            if (! err.empty() || std::abs (after - session.sessionSampleRate) > 0.5)
            {
                warnedSampleRateMismatch = true;
                const auto rate = std::to_string ((int) session.sessionSampleRate);
                postAlert ("Sample-rate mismatch",
                           "This session's audio was made at " + rate + " Hz, but the "
                           "audio device is running at " + std::to_string ((int) after) + " Hz "
                           "and could not be switched"
                           + (err.empty() ? std::string (".") : ":\n\n    " + err) +
                           "\n\nEvery recorded track will play at the wrong speed and pitch "
                           "until the device runs at the session's rate. Pick a device or "
                           "rate of " + rate + " Hz in Settings, or expect to re-record.");
            }
            else
            {
                setStatusForPath ("Audio device switched to "
                                    + juce::String ((int) session.sessionSampleRate)
                                    + " Hz to match", sourceJson);
            }
        }
    }

    // Note: lastSavedSessionJson is seeded later in this function, after
    // consumePluginStateAfterLoad has filled in plugin/transport state.
    // Seeding it here would miss those fields and the first autosave tick
    // would still fire (snapshot mismatch). The seed lives at the tail.

    // After deserialisation, the track descriptor/state fields are populated;
    // ask the engine to
    // re-instantiate each track's plugin from those.
    // Drop the prior session's undo stack BEFORE consuming plugin
    // state. Without this, hitting Cmd+Z right after a session load
    // would replay edits from the OLD session against the NEW one's
    // region indices - either a no-op or a use-after-free on the
    // referenced AudioRegion. Belt-and-suspenders: also resets redo.
    engine.getUndoManager().clearUndoHistory();

    // Native plugin editors (CLAP/LV2/VST3) reference the instances the
    // reload below evicts. Tear every editor down NOW, while the instances
    // are still alive (same order the strip loaders use). The console is
    // rebuilt after the load anyway; aux lanes lazily re-embed on next show.
    // AbandonInstance, not the exit path: the app runs on, so leaking each
    // editor's private display connection would cost an X client slot per load.
    if (consoleView != nullptr)
        consoleView->dropAllPluginEditors (NativeEditorTeardown::AbandonInstance);
    if (auxView != nullptr)
        auxView->dropAllNativeEditors (NativeEditorTeardown::AbandonInstance);

    engine.consumePluginStateAfterLoad();
    // Surface any plugin restore failures so the user doesn't think a
    // saved-with-Diva mix is intact when Diva failed to instantiate.
    postPluginRestoreAlerts (engine.getLastPluginLoadFailures());

    // Same surface for unresolved audio files - without it a moved or
    // hand-edited session loads "successfully" and plays silence with no
    // hint why.
    if (! session.missingAudioFilesAfterLoad.empty() || session.masteringSourceMissingAfterLoad)
    {
        std::string body;
        if (! session.missingAudioFilesAfterLoad.empty())
        {
            body = "These audio files referenced by the session could not be found:\n\n";
            for (const auto& p : session.missingAudioFilesAfterLoad)
                body += "    " + p.toStdString() + "\n";
            body += "\nTheir regions will play silent. If the session folder was "
                    "moved, copy the files back into its audio/ subfolder and "
                    "reload the session.";
        }
        // A missing mix is not a region: it usually sits in the session
        // folder itself, and what it costs is the Mastering stage.
        if (session.masteringSourceMissingAfterLoad)
        {
            if (! body.empty()) body += "\n\n";
            body += "The mastering mix this session had loaded could not be found:\n\n    "
                    + toPath (session.mastering().sourceFile).u8string()
                    + "\n\nThe MASTERING stage opens without a mix. Put the file back "
                      "and reload the session, or load another mix.";
        }
        postAlert ("Missing audio files", std::move (body));
    }
    const auto tAfterPlugins = juce::Time::getMillisecondCounterHiRes();
    engine.consumeTransportStateAfterLoad();
    // Bypass instruments on tracks the session restored as frozen (frozenRegion
    // was rebuilt during deserialize; this is the engine-side half).
    engine.reapplyFreezeState();
    // The compressor stages hold the latency the loaded session's compressors
    // call for from its first block, without fading into it.
    engine.snapCompStages();

    // Resolve saved identifiers against the existing banks without reopening
    // every MIDI device during session load.
    engine.reresolveTrackMidiFromSession();
    engine.openConfiguredMidiOutputs();
    const auto tAfterMidiOuts = juce::Time::getMillisecondCounterHiRes();

    // Reconstruct the console so all controls reflect the freshly
    // loaded values (atomic state is in `session`, but UI widgets
    // captured initial values in their constructors).
    consoleView.reset();
    consoleView = std::make_unique<ConsoleView> (session, engine);
    addAndMakeVisible (consoleView.get());
    consoleView->setOnStripFocusRequested ([this] (int t)
    {
        if (tapeStrip != nullptr) tapeStrip->setSelectedTrack (t);
    });
    if (consoleView != nullptr && transportBar != nullptr)
        consoleView->setStripsCompactMode (tapeStripExpanded);

    // Restore the saved UI stage. switchToStage() early-returns when the
    // engine is already on the requested stage, but the freshly-rebuilt
    // consoleView (above) still needs the per-stage sync (strip mixing
    // mode, mastering/aux view construction, toggle button state). Call
    // syncStageUi unconditionally so the on-screen stage always matches
    // session.uiStage after load.
    {
        const int loaded = jlimit (0, 3, session.uiStage.load (std::memory_order_relaxed));
        const auto wantStage = (AudioEngine::Stage) loaded;
        if (engine.getStage() != wantStage)
            engine.setStage (wantStage);
        syncStageUi (wantStage);
    }
    // A session saves its mastering source, so the mix it had loaded comes
    // back with it and a session without one leaves the page empty. The
    // outgoing mix is closed either way. A saved mix that has gone missing
    // leaves the player empty, the page reports it as failing to load, and
    // the load above already listed it with the missing audio files.
    MasteringView::loadSessionSource (engine, toPath (session.mastering().sourceFile));
    if (masteringView != nullptr)
    {
        masteringView->sessionReplaced();
        masteringView->followSource();
    }
    refreshSnapUi();   // snap on/off + resolution are serialized - reflect the loaded values
    resized();
    // resized()'s indirect refresh of the tape strip (setConsoleVisibleRange /
    // setBounds) no-ops when the reopened session has the same track layout +
    // window size, so the freshly-loaded regions would never get drawn. Force an
    // explicit rebuild + refit + repaint. Safe in a fullscreen stage too: the
    // strip is hidden now but laid out (and repainted) on the next stage switch.
    if (tapeStrip != nullptr)
        tapeStrip->refreshAfterSessionLoad();
    // The rebuilt console went in above any alert already up, such as the
    // startup notice of a missing audio device.
    EmbeddedModal::raiseOpenModals();
    const auto tAfterConsole = juce::Time::getMillisecondCounterHiRes();

    RecentSessions::add (toPath (dir));
    setStatusForPath ("Loaded", sourceJson, /*isAutosave*/ loadedFromAutosave);

    // Seed the saved-state snapshot from the live in-memory session now
    // that plugin + transport state have been consumed. The next autosave
    // tick compares against this snapshot and skips the write while the
    // session remains untouched.
    setLastSavedSessionJson    (SessionSerializer::serialize (session));
    setLastWrittenAutosaveJson ({}, {});
    sessionOnDisk = true;

    // A session whose MIDI has no recovery files yet gets them at open, not
    // at its first edit. The device was switched to the session's rate above
    // where it could be, so the files are built at the rate playback reads
    // the session's positions at.
    engine.queueMidiTrackFiles();

    // Recovery must end with the recovered state on disk. Without this,
    // the snapshot seeded above makes the session look clean: the quit
    // dirty-check passes, the autosave tick skips, and the recovered
    // work exists nowhere durable - quit + relaunch would land on the
    // stale session.json. saveSessionTo persists it and (only on
    // success) deletes the autosave; on failure the autosave survives
    // and the save-failed alert fires. A backup opened is recovered the
    // same way. Either save keeps the session.json it replaces in backups/,
    // or leaves it where it is.
    if (loadedFromAutosave || loadedFromBackup)
    {
        // Until a save lands, the recovered work is on disk only as the
        // autosave or the backup. Only a successful save clears this, so no
        // late answer from the save's prompt can land on a session opened
        // after it.
        saveIncomplete = true;
        savedBaselineOnDisk = false;
        saveSessionTo (toPath (dir));
    }

    std::fprintf (stderr,
                  "[Dusk Studio/Load] %s: parse=%dms plugins=%dms midiOuts=%dms console=%dms total=%dms\n",
                  sourceJson.getFileName().toRawUTF8(),
                  (int) (tAfterParse    - t0),
                  (int) (tAfterPlugins  - tAfterParse),
                  (int) (tAfterMidiOuts - tAfterPlugins),
                  (int) (tAfterConsole  - tAfterMidiOuts),
                  (int) (tAfterConsole  - t0));

    // Loading churns the component tree (console + stage rebuild) and, on
    // XWayland, can leave the main window without input focus - the toolbar then
    // renders in its inactive/dimmed state and the first click only re-focuses.
    // Reassert front + keyboard focus once the rebuild settles.
    juce::Component::SafePointer<MainComponent> safeThis (this);
    dusk::callAsync ([safeThis]
    {
        auto* self = safeThis.getComponent();
        if (self == nullptr) return;
        bool modalOpen = juce::ModalComponentManager::getInstance()->getNumModalComponents() != 0;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        modalOpen = modalOpen || imgui::DuskPanelWindow::hasOpenModal()
                   || (self->notepadWindow != nullptr && self->notepadWindow->isOpen());
       #endif
        // Parent activation also takes native focus, so a dialog in its own
        // window must keep it. An in-window alert raised by the load lives in
        // this peer, and focusCanvasOrTopModal hands the keyboard to it.
        if (! modalOpen)
        {
            if (auto* peer = self->getPeer())
                duskstudio::platform::bringWindowToFront (*peer);
            self->focusCanvasOrTopModal();
        }

        // Pre-warm the AUX view if this session has any aux insert loaded. Building it
        // here (hidden) moves the AuxView construction + the native-CLAP gui->create off
        // the first Mixing->Aux switch, so that switch isn't stalled building plugin
        // editors. Deferred to this post-load callAsync so the main window paints first;
        // the native slots are already loaded (consumePluginStateAfterLoad ran above).
        bool anyAuxInsert = false;
        for (int a = 0; a < Session::kNumAuxLanes && ! anyAuxInsert; ++a)
        {
            const auto& lane = self->session.auxLane (a);
            for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
                if (lane.nativeClapPath[(size_t) s].isNotEmpty()
                    || ! lane.nativeLv2Path[(size_t) s].empty()
                    || lane.nativeVst3Path[(size_t) s].isNotEmpty()
                    || lane.nativeAuIdentifier[(size_t) s].isNotEmpty()
                    || lane.pluginDescriptor[(size_t) s].has_value()
                    || lane.pluginLegacyDescriptionXml[(size_t) s].isNotEmpty())
                { anyAuxInsert = true; break; }
        }
        if (anyAuxInsert)
            self->ensureAuxView();   // bounds + X11 embed stay deferred to the first switch
    });
    return true;
}

void MainComponent::openFromFilePrompt (std::function<void (bool opened)> onResolved)
{
    // Opening another session discards the current one - guard unsaved work
    // before the browser appears (mirrors New Session / Open Recent).
    guardSessionSwitchThen (
        "Save changes before opening another session?",
        "Your current session has unsaved changes. If you don't save, "
        "those changes are discarded when the other session opens.",
        [this, onResolved]
    {
        auto startDir = session.getSessionDirectory();
        if (! startDir.isDirectory())
            startDir = toFile (dusk::fs::appMusicDir());

        filebrowser::open (*this, {
            /*title*/                  "Open session.json",
            /*initialFileOrDirectory*/ startDir.getChildFile ("session.json"),
            /*filePatternsAllowed*/    "*.json",
            /*mode*/                   filebrowser::Mode::Open,
            /*selectDirectories*/      false,
        },
        [this, onResolved, offer = captureOpenOffer()] (juce::File chosen)
        {
            if (chosen != juce::File() && acceptSessionBrowser (*offer))
                loadSessionFromJson (chosen, onResolved);
            else if (onResolved)
                onResolved (false);
        });
    }, [onResolved] { if (onResolved) onResolved (false); });
}

void MainComponent::openBounceDialog()
{
    if (refusedWhileRendering ("Bounce not started")) return;

    auto defaultDir = session.getSessionDirectory();
    if (! defaultDir.isDirectory())
        defaultDir = toFile (dusk::fs::appMusicDir());
    const auto defaultFile = defaultDir.getChildFile ("bounce.wav");

   #if DUSKSTUDIO_HAS_LAME
    const juce::String patterns = "*.wav;*.mp3";   // name it .mp3 to bounce MP3
   #else
    const juce::String patterns = "*.wav";
   #endif

    filebrowser::open (*this, {
        /*title*/                  "Bounce master mix",
        /*initialFileOrDirectory*/ defaultFile,
        /*filePatternsAllowed*/    patterns,
        /*mode*/                   filebrowser::Mode::Save,
        /*selectDirectories*/      false,
    },
    [this, asked = std::weak_ptr<char> (loadedSession)] (juce::File out)
    {
        if (asked.expired()) return;
        if (out == juce::File()) return;  // user cancelled
        auto outFile = out;
       #if DUSKSTUDIO_HAS_LAME
        const bool mp3 = outFile.hasFileExtension ("mp3");
       #else
        const bool mp3 = false;   // no encoder in this build - a typed .mp3 falls back to WAV
       #endif
        if (! mp3 && ! outFile.hasFileExtension ("wav"))
            outFile = outFile.withFileExtension ("wav");
        bounceMix (toPath (outFile), mp3 ? BounceEngine::Format::Mp3 : BounceEngine::Format::Wav);
    });
}

void MainComponent::bounceMix (const std::filesystem::path& named, BounceEngine::Format format,
                               const BounceAnswers& answers)
{
    const auto again = [this, named, format] (const BounceAnswers& next) { bounceMix (named, format, next); };
    if (refusedWhileRendering ("Bounce not started") || askBeforeBounce (answers, again)) return;

    // A realtime capture is always WAV (BounceEngine forces the format), so a
    // typed .mp3 name must follow - otherwise the file is WAV data under an
    // .mp3 extension.
    const bool realtime = answers.realtime.value_or (false);
    auto target = named;
    if (realtime && format != BounceEngine::Format::Wav) target.replace_extension ("wav");
    const RenderDestination destination (target);
    if (! answers.mayReplace (destination))
    {
        auto next = answers;
        next.replacing = { destination };
        alerts::confirm (savecheck::kReplaceFileTitle,
                         savecheck::replaceFileMessage (
                             target.filename().u8string(),
                             target != named ? "Realtime bounces are always written as WAV." : ""),
                         savecheck::kReplaceFileButton,
                         [again, next, asked = std::weak_ptr<char> (loadedSession)]
                         {
                             if (! asked.expired()) again (next);
                         },
                         "Cancel", {}, /*destructive*/ true);
        return;
    }

    auto panel = std::make_unique<BounceDialog> (engine, session, destination,
                                                   BounceEngine::Mode::MasterMix,
                                                   realtime ? BounceEngine::Format::Wav : format,
                                                   320, 0.0, 24, realtime,
                                                   [this, target] { releaseMasteringMixFor (target); });
    panel->setSize (520, 200);
    juce::Component::SafePointer<MainComponent> safeThis (this);
    panel->onRequestClose = [safeThis, target]
    {
        if (safeThis == nullptr) return;
        safeThis->bounceModal.close();
        safeThis->reloadMasteringMixAfterRender (target);
    };
    bounceModal.show (*this, std::move (panel), {}, false, false);
}

void MainComponent::openBounceStemsDialog()
{
    if (refusedWhileRendering ("Stem bounce not started")) return;

    // Pick a base WAV; per-stem filenames derive from it via
    // BounceEngine::stemOutputFile (<base>_<NN>_<sanitized-track>.wav).
    // Default into a stems/ subfolder - a full set is 20+ files and would
    // bury session.json and mixdown.wav in the session root. The browser can
    // still navigate anywhere.
    auto defaultDir = session.getSessionDirectory();
    if (! defaultDir.isDirectory())
        defaultDir = toFile (dusk::fs::appMusicDir());
    else
        defaultDir = defaultDir.getChildFile ("stems");
    defaultDir.createDirectory();
    const auto defaultFile = defaultDir.getChildFile ("stems.wav");

    // Stems are WAV-only - MP3 encoder delay/padding would misalign them for
    // re-import, so don't offer .mp3 here (the master / mastering bounces do).
    filebrowser::open (*this, {
        /*title*/                  "Bounce stems (one WAV per track)",
        /*initialFileOrDirectory*/ defaultFile,
        /*filePatternsAllowed*/    "*.wav",
        /*mode*/                   filebrowser::Mode::Save,
        /*selectDirectories*/      false,
    },
    [this, asked = std::weak_ptr<char> (loadedSession)] (juce::File out)
    {
        if (asked.expired()) return;
        if (out == juce::File()) return;
        auto outFile = out;
        if (! outFile.hasFileExtension ("wav"))
            outFile = outFile.withFileExtension ("wav");

        bounceStems (toPath (outFile));
    });
}

// The base WAV is never written for stems: the files are the ones BounceEngine
// derives from it. A control surface can arm or rename a track while a question
// is up and so change which files those are. The render gets the set that was
// checked last.
void MainComponent::bounceStems (const std::filesystem::path& base, const BounceAnswers& answers)
{
    if (refusedWhileRendering ("Stem bounce not started")) return;
    const auto stems = BounceEngine::collectStemTargets (session, base);
    std::vector<RenderDestination> existing;
    std::string names;
    for (const auto& stem : stems)
    {
        if (! stem.replaces) continue;
        existing.push_back (stem);
        names += stem.file.filename().u8string() + "\n";
    }

    if (! std::all_of (existing.begin(), existing.end(),
                       [&answers] (const RenderDestination& stem) { return answers.mayReplace (stem); }))
    {
        auto next = answers;
        next.replacing = std::move (existing);
        alerts::confirm ("Overwrite stems?",
                         "These stem files already exist and will be overwritten:\n\n" + names + "\nContinue?",
                         "Overwrite",
                         [this, asked = std::weak_ptr<char> (loadedSession), base, next]
                         {
                             if (! asked.expired()) bounceStems (base, next);
                         },
                         "Cancel", {}, /*destructive*/ true);
        return;
    }
    if (askBeforeBounce (answers, [this, base] (const BounceAnswers& next) { bounceStems (base, next); })) return;

    auto panel = std::make_unique<BounceDialog> (engine, session, base,
                                                   BounceEngine::Mode::Stems,
                                                   BounceEngine::Format::Wav,
                                                   320, 0.0, 24, answers.realtime.value_or (false),
                                                   [this, stems]
                                                   {
                                                       for (const auto& stem : stems)
                                                           releaseMasteringMixFor (stem.file);
                                                   },
                                                   stems);
    panel->setSize (520, 200);
    juce::Component::SafePointer<MainComponent> safe (this);
    panel->onRequestClose = [safe, stems]
    {
        if (safe == nullptr) return;
        safe->bounceModal.close();
        for (const auto& stem : stems)
            safe->reloadMasteringMixAfterRender (stem.file);
    };
    bounceModal.show (*this, std::move (panel), {}, false, false);
}

// One undo step per imported file, so undoing a step from before it that puts
// a whole region list back, as a recording or a take-lane edit does, cannot
// drop the import unseen. A track still under its number takes the file's name,
// and a track the picker switched to the file's kind goes back with the same undo.
static void commitImport (Session& session, AudioEngine& engine, int trackIndex,
                          std::optional<Track::Mode> switchTo,
                          dusk::UndoableAction* addRegion, const juce::File& source)
{
    // The import was made at the timeline's rate; a session with no rate yet
    // would otherwise take one from whatever device opens next.
    if (session.sessionSampleRate <= 0.0)
        session.sessionSampleRate = engine.getTimelineSampleRate();
    auto& um = engine.getUndoManager();
    um.beginNewTransaction ("Import file");
    if (switchTo)
    {
        const int before = session.track (trackIndex).mode.load (std::memory_order_relaxed);
        const int after = (int) *switchTo;
        um.perform (new ParamEditAction (
            [&session, trackIndex, after]  { session.track (trackIndex).mode.store (after, std::memory_order_relaxed); },
            [&session, trackIndex, before] { session.track (trackIndex).mode.store (before, std::memory_order_relaxed); }));
    }
    um.perform (addRegion);
    if (! session.track (trackIndex).hasDefaultName (trackIndex)) return;
    const auto before = session.track (trackIndex).name;
    const auto after = source.getFileNameWithoutExtension().toStdString();
    um.perform (new ParamEditAction ([&session, trackIndex, after]  { session.track (trackIndex).name = after; },
                                     [&session, trackIndex, before] { session.track (trackIndex).name = before; }));
}

void MainComponent::runAudioImportFlow (const juce::File& source,
                                            std::int64_t timelineStart,
                                            int trackHint)
{
    auto reader = dusk::audio::FileReader::open (toPath (source));
    if (reader == nullptr)
    {
        showImportError ("Import audio",
                          "Unsupported or unreadable audio file: " + source.getFileName());
        return;
    }

    ImportTargetPicker::FileSummary summary;
    summary.file          = source;
    summary.sampleRate    = reader->info().sampleRate;
    summary.numChannels   = std::min (2, reader->info().numChannels);
    summary.lengthSamples = reader->info().numFrames;
    summary.isMidi        = false;
    reader.reset();   // close before the picker calls FileImporter

    auto picker = std::make_unique<ImportTargetPicker> (
        session,
        std::move (summary),
        timelineStart,
        engine.getTimelineSampleRate(),
        session.tempoBpm.load (std::memory_order_relaxed),
        session.beatsPerBar.load (std::memory_order_relaxed),
        session.timeDisplayMode.load (std::memory_order_relaxed),
        trackHint,
        [safeThis = juce::Component::SafePointer<MainComponent> (this),
         source, timelineStart] (int trackIndex, std::optional<Track::Mode> switchTo)
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;
            self->importTargetModal.close();

            // Re-check transport state - the user could have hit Play
            // between opening the picker and confirming a target. The
            // success path mutates Track::regions in place, which is
            // only safe with playback halted. Abort the WHOLE chain on
            // mid-batch play so the user sees one error rather than
            // silently dropping every remaining queued file.
            if (! self->engine.getTransport().isStopped())
            {
                showImportError ("Import audio",
                                         "Stop playback before importing files.");
                self->cancelImportChain();
                return;
            }

            auto& track = self->session.track (trackIndex);
            // A frozen track's playback is its baked WAV; adding a region would
            // desync it. Same guard as the editor entry points.
            if (track.frozen.load (std::memory_order_relaxed))
            {
                showImportError ("Import audio",
                                 "This track is frozen. Unfreeze it before importing onto it.");
                self->cancelImportChain();
                return;
            }
            const auto mode = switchTo.value_or ((Track::Mode) track.mode.load (std::memory_order_relaxed));

            duskstudio::fileimport::AudioImportRequest req;
            req.source            = source;
            req.audioDir          = self->session.getAudioDirectory();
            req.trackIndex        = trackIndex;
            req.sessionSampleRate = self->engine.getTimelineSampleRate();
            req.targetChannels    = (mode == Track::Mode::Stereo) ? 2 : 1;
            req.timelineStart     = timelineStart;

            auto res = duskstudio::fileimport::importAudio (req);
            if (! res.ok)
            {
                showImportError ("Import audio failed", res.errorMessage);
                return;
            }

            // Transport is stopped (re-checked above), so PlaybackEngine
            // isn't iterating Track::regions on the audio thread.
            commitImport (self->session, self->engine, trackIndex, switchTo,
                          new PasteRegionAction (self->session, self->engine, trackIndex, res.region), source);
            if (self->tapeStrip != nullptr) self->tapeStrip->repaint();
            self->pendingImportLastCommitted = trackIndex;
            self->kickNextImport();
        },
        [safeThis = juce::Component::SafePointer<MainComponent> (this)]
        {
            if (auto* self = safeThis.getComponent())
                self->cancelImportChain();
        });

    importTargetModal.show (*this, std::move (picker));
}

void MainComponent::runMidiImportFlow (const juce::File& source,
                                          std::int64_t timelineStart,
                                          int trackHint)
{
    ImportTargetPicker::FileSummary summary;
    summary.file        = source;
    summary.isMidi      = true;
    summary.numChannels = -1;

    if (! peekMidiSummary (source, summary))
    {
        showImportError ("Import MIDI", "Could not read MIDI file.");
        return;
    }

    auto picker = std::make_unique<ImportTargetPicker> (
        session,
        std::move (summary),
        timelineStart,
        engine.getTimelineSampleRate(),
        session.tempoBpm.load (std::memory_order_relaxed),
        session.beatsPerBar.load (std::memory_order_relaxed),
        session.timeDisplayMode.load (std::memory_order_relaxed),
        trackHint,
        [safeThis = juce::Component::SafePointer<MainComponent> (this),
         source, timelineStart] (int trackIndex, std::optional<Track::Mode> switchTo)
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;
            self->importTargetModal.close();

            // Mirror the audio-import recheck: the user could have hit
            // Play between opening the picker and confirming a target.
            // MidiRegions is AtomicSnapshot-mutated (RT-safe by design)
            // so this isn't a strict data-race guard, but importing a
            // region mid-playback produces confusing UX (notes appear
            // partway through the take). Bail consistently with the
            // audio path - cancel the whole chain so a multi-file batch
            // doesn't silently drop everything after the first play-edge.
            if (! self->engine.getTransport().isStopped())
            {
                showImportError ("Import MIDI",
                                         "Stop playback before importing files.");
                self->cancelImportChain();
                return;
            }

            auto& track = self->session.track (trackIndex);
            // A frozen track's playback is its baked WAV; adding a region would
            // desync it. Same guard as the audio-import path.
            if (track.frozen.load (std::memory_order_relaxed))
            {
                showImportError ("Import MIDI",
                                 "This track is frozen. Unfreeze it before importing onto it.");
                self->cancelImportChain();
                return;
            }

            duskstudio::fileimport::MidiImportRequest req;
            req.source            = source;
            req.sessionSampleRate = self->engine.getTimelineSampleRate();
            req.sessionBpm        = self->session.tempoBpm.load (std::memory_order_relaxed);
            req.timelineStart     = timelineStart;

            auto res = duskstudio::fileimport::importMidi (req);
            if (! res.ok)
            {
                showImportError ("Import MIDI failed", res.errorMessage);
                return;
            }

            commitImport (self->session, self->engine, trackIndex, switchTo,
                          new CreateMidiRegionAction (self->session, trackIndex, std::move (res.region)), source);
            if (self->tapeStrip != nullptr) self->tapeStrip->repaint();
            self->pendingImportLastCommitted = trackIndex;
            self->kickNextImport();
        },
        [safeThis = juce::Component::SafePointer<MainComponent> (this)]
        {
            if (auto* self = safeThis.getComponent())
                self->cancelImportChain();
        });

    importTargetModal.show (*this, std::move (picker));
}

void MainComponent::importPrompt()
{
    if (! engine.getTransport().isStopped())
    {
        showImportError ("Import", "Stop playback before importing files.");
        return;
    }

    // One picker for both kinds. enqueueImports / openMultiImportPicker route
    // each chosen file by extension (audio -> reader peek, MIDI -> file
    // peek) and the target picker flips a track's mode to match the dropped
    // file, so a mixed audio+MIDI selection is handled in a single batch.
    const auto startDir = toFile (dusk::fs::appMusicDir());
    filebrowser::openMulti (*this, {
        /*title*/                  "Import audio or MIDI file(s)",
        /*initialFileOrDirectory*/ startDir,
        /*filePatternsAllowed*/    "*.wav;*.aiff;*.aif;*.flac;*.mid;*.midi",
        /*mode*/                   filebrowser::Mode::Open,
        /*selectDirectories*/      false,
    },
    [safeThis = juce::Component::SafePointer<MainComponent> (this)]
    (juce::Array<juce::File> chosen)
    {
        auto* self = safeThis.getComponent();
        if (self == nullptr || chosen.isEmpty()) return;
        const auto t = self->engine.getTransport().getPlayhead();
        if (chosen.size() > 1)
            self->openMultiImportPicker (chosen, t);
        else
            self->enqueueImports (chosen, t, -1);
    });
}

namespace
{
// Interleave two equal-rate mono fragments (_1 / _2) into one temporary 2-ch
// WAV so the stereo pair travels through FileImporter::importAudio as a single
// source. Returns an empty File on failure; caller deletes the temp afterwards.
juce::File makeStereoTempWav (const juce::File& left, const juce::File& right)
{
    auto rl = dusk::audio::FileReader::open (toPath (left));
    auto rr = dusk::audio::FileReader::open (toPath (right));
    if (rl == nullptr || rr == nullptr) return {};

    const std::int64_t len = std::min (rl->info().numFrames, rr->info().numFrames);
    const double sampleRate = rl->info().sampleRate;
    if (len <= 0 || sampleRate <= 0.0 || sampleRate != rr->info().sampleRate) return {};

    const auto tmp = juce::File::createTempFile (".wav");
    dusk::audio::WriteSpec spec;
    spec.sampleRate = sampleRate;
    spec.numChannels = 2;
    spec.bitsPerSample = 24;
    spec.format = dusk::audio::WriteSpec::Format::Wav;
    auto writer = dusk::audio::FileWriter::create (toPath (tmp), spec);
    if (writer == nullptr) { tmp.deleteFile(); return {}; }

    // Each fragment is a mono reader (channel 0). Interleave the two halves into
    // a 2-ch stream in fixed-size chunks so a long take doesn't allocate the
    // whole file up front.
    constexpr int kChunk = 1 << 16;   // 64k samples per pass
    dusk::audio::PlanarBuffer lbuf, rbuf, out;
    if (! lbuf.setSize (1, kChunk) || ! rbuf.setSize (1, kChunk)
        || ! out.setSize (2, kChunk))
    {
        writer.reset(); tmp.deleteFile(); return {};
    }
    for (std::int64_t pos = 0; pos < len; pos += kChunk)
    {
        const int n = (int) std::min ((std::int64_t) kChunk, len - pos);
        if (rl->read (lbuf.data(), 1, pos, n) != n
            || rr->read (rbuf.data(), 1, pos, n) != n)
        {
            writer.reset(); tmp.deleteFile(); return {};
        }
        dusk::audio::vecCopy (out.channel (0), lbuf.channel (0), n);
        dusk::audio::vecCopy (out.channel (1), rbuf.channel (0), n);
        if (! writer->write (out.data(), 2, n))
        {
            writer.reset(); tmp.deleteFile(); return {};
        }
    }
    if (! writer->flush())
    {
        writer.reset(); tmp.deleteFile(); return {};
    }
    writer.reset();
    return tmp;
}
} // namespace

void MainComponent::importDpSongPrompt()
{
    if (! engine.getTransport().isStopped())
    {
        showImportError ("Import DP-24/32 Session", "Stop playback before importing.");
        return;
    }

    // Selecting a folder-of-files is unintuitive in directory-pick mode (the
    // browser only lists subfolders, so a song folder looks empty when you open
    // it). Instead let the user pick ANY file inside the song folder and import
    // its parent - they navigate in, see the ZZ/.sys files, pick one.
    const auto startDir = toFile (dusk::fs::appMusicDir());
    filebrowser::open (*this, {
        /*title*/                  "Open any file inside the DP song folder",
        /*initialFileOrDirectory*/ startDir,
        /*filePatternsAllowed*/    "*.wav;*.sys",
        /*mode*/                   filebrowser::Mode::Open,
        /*selectDirectories*/      false,
    },
    [safeThis = juce::Component::SafePointer<MainComponent> (this)]
    (juce::File chosen)
    {
        auto* self = safeThis.getComponent();
        if (self == nullptr || chosen == juce::File()) return;
        const auto folder = chosen.isDirectory() ? chosen : chosen.getParentDirectory();

        const auto scan = dp::scanSongFolder (folder);
        if (! scan.ok)
        {
            showImportError ("Import DP-24/32 Session",
                             scan.warnings.empty()
                                 ? juce::String ("No DP song folder found at that location.")
                                 : juce::String (scan.warnings));
            return;
        }

        auto dialog = std::make_unique<DpImportDialog> (
            scan, Session::kNumTracks,
            [safeThis, scan] (bool importMixer, bool importTimeline)
            {
                if (auto* s = safeThis.getComponent())
                {
                    s->importTargetModal.close();
                    s->runDpImport (scan, importMixer, importTimeline);
                }
            },
            [safeThis]
            {
                if (auto* s = safeThis.getComponent())
                    s->importTargetModal.close();
            });

        self->importTargetModal.show (*self, std::move (dialog), {},
                                      /*dismissOnClickOutside*/ false);
    });
}

void MainComponent::runDpImport (const dp::SongScan& scan,
                                 bool importMixer, bool importTimeline)
{
    if (! engine.getTransport().isStopped())
    {
        showImportError ("Import DP-24/32 Session", "Stop playback before importing.");
        return;
    }
    if (dpImportJob != nullptr) return;   // one import at a time

    const double sr = engine.getTimelineSampleRate();

    std::array<bool, Session::kNumTracks> frozen {};
    for (int i = 0; i < Session::kNumTracks; ++i)
        frozen[(size_t) i] = session.track (i).frozen.load (std::memory_order_relaxed);

    dpImportWantMixer = importMixer;
    auto job = std::make_unique<DpImportJob> (scan, sr, session.getAudioDirectory(),
                                               frozen, importTimeline,
                                               &makeStereoTempWav);

    auto panel = std::make_unique<DpImportProgressPanel> (*job);
    panel->setSize (460, 130);
    juce::Component::SafePointer<MainComponent> safeThis (this);
    panel->onFinished = [safeThis]
    {
        if (auto* self = safeThis.getComponent())
            self->finishDpImport();
    };

    dpImportJob = std::move (job);
    dpImportProgressModal.show (*this, std::move (panel), {}, false, false);
    dpImportProgressModal.themeBackdrop();
    static_cast<DpImportJob*> (dpImportJob.get())->startThread();
}

void MainComponent::finishDpImport()
{
    auto* job = static_cast<DpImportJob*> (dpImportJob.get());
    if (job == nullptr) return;

    dpImportProgressModal.close();

    if (job->cancelled.load (std::memory_order_acquire))
    {
        dpImportJob.reset();
        setStatusForPath ("DP import cancelled", session.getSessionDirectory());
        return;
    }

    const auto& scan = job->scan;
    const bool importMixer = dpImportWantMixer;
    const double sr = job->sr;

    int imported = 0;
    juce::StringArray skipped;

    for (auto& out : job->outcomes)
    {
        if (! out.imported)
        {
            skipped.add (out.skipReason);
            continue;
        }
        const auto& it   = scan.tracks[(size_t) out.index];
        const auto& frag = it.fragment;
        auto& track      = session.track (out.index);

        // Transport was stopped at kickoff and the modal blocked edits, so
        // PlaybackEngine isn't iterating regions - mutating in place is safe
        // (mirrors runAudioImportFlow).
        track.regions.push_back (std::move (out.res.region));
        session.noteRegionsEdited();
        track.name = it.name;
        track.mode.store ((int) (frag.stereo ? Track::Mode::Stereo : Track::Mode::Mono),
                          std::memory_order_relaxed);
        if (importMixer && it.mixer.valid)
        {
            auto& s = track.strip;
            s.faderDb.store (it.mixer.faderDb, std::memory_order_relaxed);
            s.pan    .store (it.mixer.pan,     std::memory_order_relaxed);
            s.mute   .store (it.mixer.mute,    std::memory_order_relaxed);

            // Map the DP 3-band EQ onto Dusk's 4-band: Low->LF, High->HF, and
            // Mid->LM or HM by frequency (the unused band stays flat). The DP
            // gives each band in Hz; the console EQ needs the corresponding dial marking.
            using EqFreq = ChannelStripParams::EqFreq;
            using EqMode = ChannelStripParams::EqMode;
            const auto& m = it.mixer;
            const auto mode = s.eqMode();
            const auto knobFrequency = [mode] (EqFreq band, float hz, float lo, float hi)
            {
                return mode == EqMode::Digital ? (std::isfinite (hz) ? std::clamp (hz, lo, hi) : lo)
                                               : channelEqMarkingForHz (band, hz, mode == EqMode::GType);
            };
            s.eqEnabled.store (m.eqOn, std::memory_order_relaxed);
            s.lfGainDb.store (jlimit (-15.0f, 15.0f, m.lowGainDb), std::memory_order_relaxed);
            s.setEqFreq (EqFreq::Lf, knobFrequency (EqFreq::Lf, m.lowFreqHz,
                                                   ChannelStripParams::kLfFreqMin, ChannelStripParams::kLfFreqMax));
            // DP has one mid band -> Dusk has two (LM/HM). Drive the band that
            // matches the frequency and reset the other to flat defaults, so an
            // import into a non-empty session doesn't leave stale EQ behind.
            if (m.midFreqHz < 1500.0f)
            {
                s.lmGainDb.store (jlimit (-15.0f, 15.0f, m.midGainDb), std::memory_order_relaxed);
                s.setEqFreq (EqFreq::Lm, knobFrequency (EqFreq::Lm, m.midFreqHz,
                                                       ChannelStripParams::kLmFreqMin, ChannelStripParams::kLmFreqMax));
                s.lmQ     .store (jlimit (0.4f, 4.0f, m.midQ), std::memory_order_relaxed);
                s.hmGainDb.store (0.0f, std::memory_order_relaxed);
                s.setEqFreq (EqFreq::Hm, ChannelStripParams::kHmFreqDefault);
                s.hmQ     .store (0.7f, std::memory_order_relaxed);
            }
            else
            {
                s.hmGainDb.store (jlimit (-15.0f, 15.0f, m.midGainDb), std::memory_order_relaxed);
                s.setEqFreq (EqFreq::Hm, knobFrequency (EqFreq::Hm, m.midFreqHz,
                                                       ChannelStripParams::kHmFreqMin, ChannelStripParams::kHmFreqMax));
                s.hmQ     .store (jlimit (0.4f, 4.0f, m.midQ), std::memory_order_relaxed);
                s.lmGainDb.store (0.0f, std::memory_order_relaxed);
                s.setEqFreq (EqFreq::Lm, ChannelStripParams::kLmFreqDefault);
                s.lmQ     .store (0.7f, std::memory_order_relaxed);
            }
            s.hfGainDb.store (jlimit (-15.0f, 15.0f, m.highGainDb), std::memory_order_relaxed);
            s.setEqFreq (EqFreq::Hf, knobFrequency (EqFreq::Hf, m.highFreqHz,
                                                   ChannelStripParams::kHfFreqMin, ChannelStripParams::kHfFreqMax));
        }
        ++imported;
    }

    // Song markers (intro/verse/chorus/punch/end) -> session markers.
    int markersAdded = 0;
    {
        const double songSr = scan.sampleRate > 0.0 ? scan.sampleRate : sr;
        for (const auto& mk : scan.markers)
        {
            const auto at = (std::int64_t) std::llround ((double) mk.positionSamples * sr / songSr);
            session.addMarker (at, "DP Mark " + juce::String (mk.index));
            ++markersAdded;
        }
    }

    // Song tempo (song.sys 0x6d8, BPM).
    if (scan.tempoBpm > 0)
        session.tempoBpm.store ((float) scan.tempoBpm, std::memory_order_relaxed);

    // Song time signature (song.sys 0x6d9).
    if (scan.timeSigNum > 0 && scan.timeSigDen > 0)
    {
        // Clamp to the same [1, 32] range SessionSerializer enforces so the
        // in-memory model can't hold a value the serializer would reject.
        session.beatsPerBar.store (jlimit (1, 32, scan.timeSigNum), std::memory_order_relaxed);
        session.beatUnit   .store (jlimit (1, 32, scan.timeSigDen), std::memory_order_relaxed);
        // The ruler / grid read these on repaint, but the transport bar's
        // time-sig button caches its text and the 20 Hz refresh doesn't touch
        // it - re-sync it so it doesn't contradict the import.
        if (transportBar != nullptr) transportBar->refreshTimeSigButton();
    }

    if (imported > 0 && session.sessionSampleRate <= 0.0)
        session.sessionSampleRate = sr;

    // The import rewrites tracks, the mixer and the tempo with no undo step of
    // its own, and an older step that puts a track's whole region list back
    // would take the imported regions with it.
    engine.getUndoManager().clearUndoHistory();
    if (tapeStrip != nullptr) tapeStrip->repaint();

    juce::String msg;
    msg << "Imported " << imported << (imported == 1 ? " track." : " tracks.");
    if (scan.discardedTakes > 0)
        msg << "\nSkipped " << scan.discardedTakes << " discarded take(s).";
    if (job->importTimeline && job->placedCount > 0)
        msg << "\nPlaced " << job->placedCount << " region(s) on the timeline; the rest at song start.";
    if (markersAdded > 0)
        msg << "\nImported " << markersAdded << " song marker(s).";
    if (scan.tempoBpm > 0)
        msg << "\nSet tempo to " << scan.tempoBpm << " BPM.";
    if (scan.timeSigNum > 0 && scan.timeSigDen > 0)
        msg << "\nSet time signature to " << scan.timeSigNum << "/" << scan.timeSigDen << ".";
    if (! skipped.isEmpty())
        msg << "\n\nSkipped " << skipped.size() << ":\n" << skipped.joinIntoString ("\n");
    dpImportJob.reset();
    showDuskAlert (*this, "Import DP-24/32 Session", msg);
}

void MainComponent::enqueueImports (juce::Array<juce::File> files,
                                       std::int64_t timelineStart,
                                       int trackHint)
{
    pendingImportQueue.clear();
    pendingImportLastCommitted = -2;
    pendingImportInitialHint   = trackHint;
    pendingImportTimelineStart = timelineStart;
    for (const auto& f : files)
    {
        PendingImport p;
        p.file       = f;
        p.trackIndex = -1;   // needs picker
        const auto ext = f.getFileExtension().toLowerCase();
        p.isMidi     = (ext == ".mid" || ext == ".midi");
        pendingImportQueue.push_back (std::move (p));
    }
    kickNextImport();
}

void MainComponent::enqueueImportsWithTargets (
    std::vector<MultiImportTargetPicker::Assignment> assignments,
    std::int64_t timelineStart)
{
    pendingImportQueue.clear();
    pendingImportLastCommitted = -2;
    pendingImportInitialHint   = -1;
    pendingImportTimelineStart = timelineStart;
    for (const auto& a : assignments)
    {
        PendingImport p;
        p.file       = a.file;
        p.trackIndex = a.trackIndex;   // pre-assigned, picker skipped
        p.isMidi     = a.mode == Track::Mode::Midi;
        p.mode       = a.mode;
        pendingImportQueue.push_back (std::move (p));
    }
    kickNextImport();
}

void MainComponent::kickNextImport()
{
    if (pendingImportQueue.empty()) return;
    auto entry = pendingImportQueue.front();
    pendingImportQueue.erase (pendingImportQueue.begin());

    // Pre-assigned (multi-picker path): skip the per-file modal and
    // dispatch straight to the importer.
    if (entry.trackIndex >= 0)
    {
        MultiImportTargetPicker::Assignment a;
        a.file       = entry.file;
        a.trackIndex = entry.trackIndex;
        a.mode       = entry.mode;
        commitImportNoModal (a, pendingImportTimelineStart);
        return;
    }

    // Sequential hint: after the first commit, push subsequent files to
    // adjacent tracks so a drop on track 2 fills 2/3/4 unless the user
    // overrides each pick in the modal.
    const int hint = pendingImportLastCommitted >= 0
                       ? std::min (pendingImportLastCommitted + 1,
                                       Session::kNumTracks - 1)
                       : pendingImportInitialHint;

    if (entry.isMidi)
        runMidiImportFlow (entry.file, pendingImportTimelineStart, hint);
    else
        runAudioImportFlow (entry.file, pendingImportTimelineStart, hint);
}

void MainComponent::cancelImportChain()
{
    pendingImportQueue.clear();
    pendingImportLastCommitted = -2;
    importTargetModal.close();
}

void MainComponent::commitImportNoModal (
    const MultiImportTargetPicker::Assignment& a, std::int64_t timelineStart)
{
    // Mirror the per-file picker's onCommit body but without re-opening
    // a modal. Mid-batch transport state changes abort the whole queue,
    // same as the single-file path.
    const bool isMidi = a.mode == Track::Mode::Midi;
    if (! engine.getTransport().isStopped())
    {
        showImportError (isMidi ? "Import MIDI" : "Import audio",
                          "Stop playback before importing files.");
        cancelImportChain();
        return;
    }

    auto& track = session.track (a.trackIndex);
    // A frozen track's playback is its baked WAV; reject the commit (skip this
    // file, continue the batch) rather than desync it.
    if (track.frozen.load (std::memory_order_relaxed))
    {
        showImportError (isMidi ? "Import MIDI" : "Import audio",
                          "This track is frozen. Unfreeze it before importing onto it.");
        kickNextImport();
        return;
    }

    // The picker's row said the mode will flip; the flip joins the file's undo step.
    std::optional<Track::Mode> switchTo;
    if (track.mode.load (std::memory_order_relaxed) != (int) a.mode)
        switchTo = a.mode;

    if (isMidi)
    {
        duskstudio::fileimport::MidiImportRequest req;
        req.source            = a.file;
        req.sessionSampleRate = engine.getTimelineSampleRate();
        req.sessionBpm        = session.tempoBpm.load (std::memory_order_relaxed);
        req.timelineStart     = timelineStart;

        auto res = duskstudio::fileimport::importMidi (req);
        if (! res.ok)
        {
            showImportError ("Import MIDI failed", res.errorMessage);
            kickNextImport();
            return;
        }
        commitImport (session, engine, a.trackIndex, switchTo,
                      new CreateMidiRegionAction (session, a.trackIndex, std::move (res.region)), a.file);
    }
    else
    {
        duskstudio::fileimport::AudioImportRequest req;
        req.source            = a.file;
        req.audioDir          = session.getAudioDirectory();
        req.trackIndex        = a.trackIndex;
        req.sessionSampleRate = engine.getTimelineSampleRate();
        req.targetChannels    = (a.mode == Track::Mode::Stereo) ? 2 : 1;
        req.timelineStart     = timelineStart;

        auto res = duskstudio::fileimport::importAudio (req);
        if (! res.ok)
        {
            showImportError ("Import audio failed", res.errorMessage);
            kickNextImport();
            return;
        }
        commitImport (session, engine, a.trackIndex, switchTo,
                      new PasteRegionAction (session, engine, a.trackIndex, res.region), a.file);
    }

    if (tapeStrip != nullptr) tapeStrip->repaint();
    pendingImportLastCommitted = a.trackIndex;
    kickNextImport();
}

void MainComponent::openMultiImportPicker (juce::Array<juce::File> files,
                                              std::int64_t timelineStart)
{
    // Peek each file to build a FileSummary the picker can render. Audio
    // peek opens an audio reader; MIDI peek parses the file and counts
    // notes. Both happen synchronously on the message thread - the user
    // clicked Import and is waiting for the modal to appear.
    std::vector<ImportTargetPicker::FileSummary> summaries;
    summaries.reserve ((size_t) files.size());
    for (const auto& f : files)
    {
        ImportTargetPicker::FileSummary s;
        s.file = f;
        const auto ext = f.getFileExtension().toLowerCase();
        s.isMidi = (ext == ".mid" || ext == ".midi");

        if (s.isMidi)
        {
            if (! peekMidiSummary (f, s))
                continue;
            s.numChannels = -1;
        }
        else
        {
            auto reader = dusk::audio::FileReader::open (toPath (f));
            if (reader == nullptr)
                continue;
            s.sampleRate    = reader->info().sampleRate;
            s.numChannels   = std::min (2, reader->info().numChannels);
            s.lengthSamples = reader->info().numFrames;
        }
        summaries.push_back (std::move (s));
    }

    // Every file failed to open (no reader, malformed MIDI). Surface the
    // error and bail rather than opening a multi-import modal with zero
    // rows and a permanently-disabled Import button.
    if (summaries.empty())
    {
        showImportError ("Import",
                          "None of the selected files could be opened. "
                          "Check that they are valid audio or MIDI files.");
        return;
    }

    auto picker = std::make_unique<MultiImportTargetPicker> (
        session, std::move (summaries), timelineStart,
        [safeThis = juce::Component::SafePointer<MainComponent> (this),
         timelineStart]
        (std::vector<MultiImportTargetPicker::Assignment> assignments)
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;
            self->importTargetModal.close();
            self->enqueueImportsWithTargets (std::move (assignments), timelineStart);
        },
        [safeThis = juce::Component::SafePointer<MainComponent> (this)]
        {
            if (auto* self = safeThis.getComponent())
                self->cancelImportChain();
        });

    // Modal stays open on click-outside - the user must explicitly
    // Cancel or Import. Esc still routes to the body's key handling
    // (no onDismiss installed -> Esc is currently a no-op too).
    importTargetModal.show (*this, std::move (picker), {}, /*dismissOnClickOutside*/ false);
    importTargetModal.themeBackdrop();
}

// MenuBarModel
//
// Two top-level menus drive every header action that used to be a separate
// TextButton. Item IDs are namespaced per-menu so menuItemSelected can
// dispatch with a single switch, no need to also branch on the top-level
// menu index.
namespace
{
enum MenuItemId
{
    kMenuFileNew      = 1001,
    kMenuFileOpen     = 1002,
    kMenuFileSave     = 1003,
    kMenuFileSaveAs   = 1004,
    kMenuFileImport   = 1006,
    kMenuFileImportDp = 1007,
    kMenuFileMixdown  = 1010,
    kMenuFileBounce   = 1011,
    kMenuFileCleanOut = 1012,
    kMenuFileOptimizeAutomation = 1013,
    kMenuFileBounceStems        = 1014,
    kMenuFileQuit     = 1099,
    // Reserved range for the "Open Recent" submenu (one entry per
    // RecentSessions::kMaxEntries slot, indexed off this base). Plus a
    // clear-all sentinel just above the per-entry range.
    kMenuFileRecentBase  = 1100,
    kMenuFileRecentClear = 1180,
    // Reserved range for template entries (one per SessionTemplate enum
    // value, indexed off this base). Stays well above the file-action IDs
    // so future additions don't collide.
    kMenuFileTemplateBase = 1200,
    kMenuViewFullScreen = 3001,
    kMenuViewTimeline   = 3002,
    kMenuSettingsAudio = 2001,
    kMenuSettingsAbout = 2002,
    kMenuSettingsShortcuts = 2003,
    kMenuSettingsSupporters = 2004,
    kMenuSettingsQuickstart = 2005,
};

// The quickstart document as the packagers place it: at the install root, one
// level above the executable on Linux and Windows, and three above it inside a
// macOS bundle, which is also where the repo's own copy sits relative to a
// build run out of the tree. packaging/contents.txt names it .md on all three
// platforms; .txt is accepted so a packager renaming it does not silently turn
// the menu entry off.
std::filesystem::path locateQuickstartDocument()
{
    const auto exeDir = duskstudio::platform::executableDirectory();
    if (exeDir.empty()) return {};

    const std::filesystem::path roots[] = {
        exeDir.parent_path(),
        exeDir,
        exeDir.parent_path() / "Resources",
        exeDir.parent_path().parent_path().parent_path(),
    };

    std::error_code ec;
    for (const auto& root : roots)
        for (const char* name : { "QUICKSTART.md", "QUICKSTART.txt" })
            if (std::filesystem::is_regular_file (root / name, ec))
                return root / name;

    return {};
}
}

std::filesystem::path MainComponent::quickstartDocumentForScenario()
{
    return locateQuickstartDocument();
}

juce::StringArray MainComponent::getMenuBarNames()
{
    return { "File", "View", "Settings" };
}

juce::PopupMenu MainComponent::getMenuForIndex (int topLevelMenuIndex,
                                                  const juce::String& /*name*/)
{
    juce::PopupMenu menu;
    if (topLevelMenuIndex == 0)   // File
    {
        // Right-aligned accelerator hints (⌘ on macOS, Ctrl+ elsewhere via
        // getTextDescriptionWithIcons). The shortcuts are handled in
        // keyPressed; this just makes them discoverable in the menu.
        auto addAccel = [&menu] (int id, const juce::String& text,
                                  int keyCode, int modFlags)
        {
            juce::PopupMenu::Item item;
            item.itemID = id;
            item.text   = text;
            item.shortcutKeyDescription = juce::KeyPress (
                keyCode, juce::ModifierKeys (modFlags), 0).getTextDescriptionWithIcons();
            menu.addItem (item);
        };

        addAccel (kMenuFileNew, "New session...", 'N',
                  juce::ModifierKeys::commandModifier);

        // Iterates the SessionTemplate enum so a new template appears here
        // automatically.
        juce::PopupMenu templates;
        for (int i = 0; i < (int) SessionTemplate::kCount; ++i)
            templates.addItem (kMenuFileTemplateBase + i,
                                nameForTemplate ((SessionTemplate) i));
        menu.addSubMenu ("New from template", templates);

        addAccel (kMenuFileOpen, "Open...", 'O',
                  juce::ModifierKeys::commandModifier);

        // "Recent Sessions" submenu: cached on the way out so the click
        // handler can resolve by index. Capped at RecentSessions::kMaxEntries
        // (the on-disk file is also capped, so this match isn't load-bearing).
        menuRecentSessions = toFileArray (RecentSessions::load());
        juce::Logger::writeToLog ("[Dusk Studio/MainComponent] Recent Sessions submenu: "
                                     + juce::String (menuRecentSessions.size())
                                     + " entries from RecentSessions::load()");
        juce::PopupMenu recents;
        if (menuRecentSessions.isEmpty())
        {
            recents.addItem (-1, "(none)", false, false);
        }
        else
        {
            for (int i = 0; i < menuRecentSessions.size()
                              && i < RecentSessions::kMaxEntries; ++i)
            {
                const auto& dir    = menuRecentSessions.getReference (i);
                const auto  json   = dir.getChildFile ("session.json");
                const auto  parent = dir.getParentDirectory().getFullPathName();
                // Always enabled - load() already pruned dirs that have
                // disappeared, and a missing session.json inside a
                // surviving dir is rare enough that we'd rather let the
                // user click + see the error than greyout an entry that
                // looks broken without explanation. The click handler
                // shows the alert if loadSessionFromJson fails.
                recents.addItem (kMenuFileRecentBase + i,
                                  dir.getFileName()
                                    + juce::String (juce::CharPointer_UTF8 ("  \xe2\x80\x94  "))
                                    + parent);
                juce::ignoreUnused (json);
            }
            recents.addSeparator();
            recents.addItem (kMenuFileRecentClear, "Clear recent sessions");
        }
        menu.addSubMenu ("Recent Sessions", recents);

        addAccel (kMenuFileSave, "Save", 'S',
                  juce::ModifierKeys::commandModifier);
        addAccel (kMenuFileSaveAs, "Save as...", 'S',
                  juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier);
        menu.addSeparator();
        addAccel (kMenuFileImport, "Import Audio or MIDI...", 'I',
                  juce::ModifierKeys::commandModifier);
        menu.addItem (kMenuFileImportDp, "Import DP-24/32 Session (experimental)...");
        menu.addSeparator();
        menu.addItem (kMenuFileMixdown, "Mixdown");
        addAccel (kMenuFileBounce, "Bounce...", 'B',
                  juce::ModifierKeys::commandModifier);
        menu.addItem (kMenuFileBounceStems, "Bounce stems...");
        menu.addSeparator();
        menu.addItem (kMenuFileCleanOut, "Clean out unreferenced files...");
        menu.addItem (kMenuFileOptimizeAutomation, "Optimize automation...");
        menu.addSeparator();
        addAccel (kMenuFileQuit, "Quit", 'Q',
                  juce::ModifierKeys::commandModifier);
    }
    else if (topLevelMenuIndex == 1)   // View
    {
        const auto* peer = getPeer();
        const bool isFullScreen = peer != nullptr && peer->isFullScreen();
        menu.addItem (kMenuViewFullScreen, "Full Screen", true, isFullScreen);
        menu.addSeparator();
        const auto stage = engine.getStage();
        const bool timelineAvailable = stage != AudioEngine::Stage::Mastering
                                    && stage != AudioEngine::Stage::Aux;
        menu.addItem (kMenuViewTimeline, "Show Timeline",
                      timelineAvailable, tapeStripExpanded);
    }
    else if (topLevelMenuIndex == 2)   // Settings
    {
        menu.addItem (kMenuSettingsAudio, "Settings...");
        menu.addItem (kMenuSettingsShortcuts, "Keyboard Shortcuts  (?)");
        // Disabled rather than hidden when the document is not installed, and
        // it says why in the label: a menu item has nowhere to put a tooltip,
        // and an alert for a missing help file is worse than the gap.
        const bool quickstartInstalled = ! locateQuickstartDocument().empty();
        menu.addItem (kMenuSettingsQuickstart,
                      quickstartInstalled ? "Quickstart" : "Quickstart  (not installed)",
                      quickstartInstalled);
        menu.addSeparator();
       #if DUSKSTUDIO_HAS_PATREON_CREDITS
        menu.addItem (kMenuSettingsSupporters, "Supporters");
       #endif
        menu.addItem (kMenuSettingsAbout, "About Dusk Studio");
    }
    return menu;
}

void MainComponent::menuItemSelected (int menuItemID, int /*topLevelMenuIndex*/)
{
    switch (menuItemID)
    {
        case kMenuFileNew:    newSessionPrompt();       break;
        case kMenuFileOpen:   openFromFilePrompt();     break;
        case kMenuFileSave:
        {
            if (saveGoesInPlace())
                saveSessionTo (toPath (session.getSessionDirectory()));
            else
                saveAsPrompt();
            break;
        }
        case kMenuFileSaveAs: saveAsPrompt();           break;
        case kMenuFileImport: importPrompt(); break;
        case kMenuFileImportDp: importDpSongPrompt(); break;
        case kMenuFileMixdown: doMixdown();             break;
        case kMenuFileBounce:  openBounceDialog();      break;
        case kMenuFileBounceStems: openBounceStemsDialog(); break;
        case kMenuFileCleanOut: cleanOutUnreferencedFiles(); break;
        case kMenuFileOptimizeAutomation:
        {
            // Safety contract from Session.h: handleWritePassComplete is
            // NOT lock-free against audio-thread lane reads, so we only
            // call it when no strip is in Read/Touch and the transport
            // is stopped (no audio routing through evaluateLane). The
            // dialog enforces this explicitly so a user who hasn't read
            // the spec can't trigger a race.
            const bool playing = engine.getTransport().isPlaying();
            bool anyActive = false;
            auto isActive = [] (int amode) noexcept
            {
                return amode == (int) AutomationMode::Read
                    || amode == (int) AutomationMode::Write
                    || amode == (int) AutomationMode::Touch;
            };
            for (int t = 0; t < Session::kNumTracks && ! anyActive; ++t)
                if (isActive (session.track (t).automationMode.load (std::memory_order_relaxed)))
                    anyActive = true;
            for (int a = 0; a < Session::kNumAuxLanes && ! anyActive; ++a)
                if (isActive (session.auxLane (a).params.automationMode.load (std::memory_order_relaxed)))
                    anyActive = true;
            if (! anyActive
                && isActive (session.master().automationMode.load (std::memory_order_relaxed)))
                anyActive = true;

            if (playing || anyActive)
            {
                showDuskAlert (*this, "Optimize automation",
                                  playing
                                    ? juce::String ("Stop playback before optimising automation. "
                                                      "The optimiser rewrites every lane's point "
                                                      "data; running it while the audio thread "
                                                      "may be reading the lanes is unsafe.")
                                    : juce::String ("Set every strip's automation mode to Off "
                                                      "before optimising. The optimiser rewrites "
                                                      "lane data; doing it while a strip is in "
                                                      "Read, Touch or Write can race the audio thread."));
                break;
            }

            // Count points before / after so the user sees what the
            // optimiser actually did.
            auto countPoints = [this]() noexcept
            {
                std::size_t total = 0;
                for (int t = 0; t < Session::kNumTracks; ++t)
                    for (int p = 0; p < kNumAutomationParams; ++p)
                        total += session.track (t).automationLanes[(size_t) p].pointsConst().size();
                for (int a = 0; a < Session::kNumAuxLanes; ++a)
                    for (int p = 0; p < kNumAutomationParams; ++p)
                        total += session.auxLane (a).params.automationLanes[(size_t) p].pointsConst().size();
                for (int p = 0; p < kNumAutomationParams; ++p)
                    total += session.master().automationLanes[(size_t) p].pointsConst().size();
                return total;
            };
            const auto before = countPoints();
            handleWritePassComplete (session);
            const auto after = countPoints();

            showDuskAlert (*this, "Optimize automation",
                              juce::String ("Thinned ")
                                + juce::String ((std::int64_t) before)
                                + " automation points down to "
                                + juce::String ((std::int64_t) after) + ".");
            break;
        }
        case kMenuFileQuit:
            if (auto* app = juce::JUCEApplicationBase::getInstance())
                app->systemRequestedQuit();
            break;
        case kMenuViewFullScreen: toggleFullScreen(); break;
        case kMenuViewTimeline: setTimelineVisible (! tapeStripExpanded); break;
        case kMenuSettingsAudio: openAudioSettings();   break;
        case kMenuSettingsShortcuts: openShortcuts();   break;
       #if DUSKSTUDIO_HAS_PATREON_CREDITS
        case kMenuSettingsSupporters:
        {
            if (! supportersModal.isOpen())
            {
                auto panel = std::make_unique<SupportersPanel>();
                panel->onCloseRequested = [this] { supportersModal.close(); };
                supportersModal.show (*this, std::move (panel));
            }
            break;
        }
       #endif
        case kMenuSettingsQuickstart:
        {
            const auto quickstart = locateQuickstartDocument();
            if (quickstart.empty()) break;

            if (! duskstudio::platform::openPathInDefaultApp (quickstart))
            {
                // Nothing was launched, so say where the file is rather than
                // leaving a menu click that silently did nothing.
                const auto message = "Dusk Studio could not hand this file to a "
                                     "default application: " + quickstart.u8string()
                                   + ". Open it from there by hand.";
                showDuskAlert (*this, "Could not open the quickstart", message);
            }
            break;
        }
        case kMenuSettingsAbout:
        {
            // Pull the version string from the JUCE_APPLICATION_VERSION_STRING
            // compile define (wired through CMakeLists from PROJECT_VERSION).
            // Always matches what's in Info.plist so a bug report's reported
            // version can be cross-checked.
            const auto body =
                juce::String ("Dusk Studio ") + JUCE_APPLICATION_VERSION_STRING + "\n\n"
                "Portastudio-style DAW.\n"
                "Built " __DATE__ " " __TIME__;
            showDuskAlert (*this, "About Dusk Studio", body);
            break;
        }
        case kMenuFileRecentClear:
            RecentSessions::clear();
            menuRecentSessions.clear();
            break;
        default:
            // "Open Recent" picks live in [kMenuFileRecentBase, +kMaxEntries).
            // Resolve via the snapshot taken when the menu was built.
            if (menuItemID >= kMenuFileRecentBase
                && menuItemID < kMenuFileRecentBase + RecentSessions::kMaxEntries)
            {
                const int idx = menuItemID - kMenuFileRecentBase;
                if (idx >= 0 && idx < menuRecentSessions.size())
                {
                    const auto dir = menuRecentSessions.getReference (idx);
                    guardSessionSwitchThen (
                        "Save changes before opening another session?",
                        "Your current session has unsaved changes. If you don't save, "
                        "those changes are discarded when the other session opens.",
                        [this, dir] { loadSessionFromJson (dir.getChildFile ("session.json")); });
                }
                break;
            }
            // Template menu items live in [kMenuFileTemplateBase, +kCount).
            if (menuItemID >= kMenuFileTemplateBase
                && menuItemID < kMenuFileTemplateBase + (int) SessionTemplate::kCount)
            {
                newSessionPrompt ((SessionTemplate) (menuItemID - kMenuFileTemplateBase));
            }
            break;
    }
}

namespace
{
constexpr const char* kCleanOutWhileRecording =
    "Stop recording before cleaning out. The take being recorded has no region "
    "pointing at its file until you stop, so Clean out would count it as "
    "unreferenced and delete it.";
constexpr const char* kCleanOutFolderNotOwned =
    "Save this session before cleaning out. Another session has since been saved "
    "in the folder this one records into, and Clean out would count that "
    "session's recordings as unreferenced and delete them.";

// A cut or copied region waits on the clipboard for its Paste, still needing its audio.
UnreferencedAudio findCleanOutCandidates (const Session& session, AudioEngine& engine)
{
    const auto& clipboard = engine.getRegionClipboard();
    return findUnreferencedAudio (session, clipboard.hasContent ? &clipboard.region : nullptr);
}

std::string totalling (std::int64_t bytes)
{
    const auto tenths = (bytes * 10 + 512 * 1024) / (1024 * 1024);
    return " totalling " + std::to_string (tenths / 10) + "." + std::to_string (tenths % 10) + " MB";
}
} // namespace

bool MainComponent::refuseCleanOut()
{
    if (refusedWhileBusy ("Nothing cleaned out")) return true;
    if (engine.getRecordManager().isActive())
    {
        showDuskAlert (*this, "Clean out", kCleanOutWhileRecording);
        return true;
    }
    if (toFile (sidecarFolder()) != session.getSessionDirectory())
    {
        showDuskAlert (*this, "Clean out", kCleanOutFolderNotOwned);
        return true;
    }
    return false;
}

void MainComponent::cleanOutUnreferencedFiles()
{
    if (refuseCleanOut()) return;

    const auto unreferenced = findCleanOutCandidates (session, engine);
    if (unreferenced.scanFailed)
    {
        showDuskAlert (*this, "Clean out",
                          "Could not read this session's audio directory, so "
                          "there is no telling what is unreferenced. Check the "
                          "folder's permissions and that its drive is still "
                          "connected, then try again.");
        return;
    }
    if (! unreferenced.linkedFolder.empty())
    {
        const auto name = unreferenced.linkedFolder.lexically_relative (toPath (session.getSessionDirectory())).generic_u8string();
        alerts::info ("Clean out",
                      "The " + name + " folder of this session is a link to another folder. "
                      "Other sessions may use the files in it, so nothing was deleted.");
        return;
    }
    if (unreferenced.referenceUnreadable)
    {
        showDuskAlert (*this, "Clean out",
                          "Could not check one of the audio files this session "
                          "uses, so there is no telling what is unreferenced. "
                          "Check that the drive holding it is still connected "
                          "and that its folder can be opened, then try again.");
        return;
    }
    if (const auto& unreadable = unreferenced.unreadableSavedCopy; ! unreadable.empty())
    {
        const auto name = unreadable.lexically_relative (toPath (session.getSessionDirectory())).generic_u8string();
        showDuskAlert (*this, "Clean out",
                          "Could not read " + name + " in this session's folder, so there is no "
                          "telling which audio it still plays. Check its permissions. If it is "
                          "damaged, move it out of the folder, then try again.");
        return;
    }
    if (! session.getAudioDirectory().isDirectory())
    {
        showDuskAlert (*this, "Clean out",
                          "This session has no audio directory yet, "
                          "so there's nothing to clean.");
        return;
    }

    const auto stay = totalling (unreferenced.savedCopiesBytes)
                    + " stay: this session has let go of them, but its last save, its autosave "
                      "or a backup in backups/ still plays them.";
    if (unreferenced.files.empty())
    {
        const std::string none ("No unreferenced files found. ");
        showDuskAlert (*this, "Clean out",
                          unreferenced.savedCopiesFiles == 0
                              ? none + "The audio directory is already clean."
                              : none + std::to_string (unreferenced.savedCopiesFiles) + " file(s)" + stay
                                  + " To free them, save the session, delete the backups you no "
                                    "longer want, then clean out again.");
        return;
    }

    auto msg = "Found " + std::to_string (unreferenced.files.size()) + " unreferenced .wav file(s)"
             + totalling (unreferenced.totalBytes)
             + ".\n\nNo region, take or frozen track points at them any more. "
               "Deleting cannot be undone, and the session's undo "
               "history will be cleared (undone edits may still "
               "reference these files).";
    if (unreferenced.savedCopiesFiles > 0)
        msg += "\n\n" + std::to_string (unreferenced.savedCopiesFiles) + " more file(s)" + stay;

    juce::Component::SafePointer<MainComponent> safeThis (this);
    showDuskConfirm (*this, "Clean out unreferenced files", msg,
                       /*primary*/   "Delete",
                       /*onPrimary*/ [safeThis, listed = unreferenced.files]
                       {
                           auto* self = safeThis.getComponent();
                           if (self == nullptr) return;
                           // The prompt does not stop a control surface or a
                           // MIDI binding from recording, so both checks run
                           // again: nothing goes that a take now holds or a
                           // region now points at.
                           if (self->refuseCleanOut()) return;
                           const auto current = findCleanOutCandidates (self->session, self->engine).files;
                           int deleted = 0;
                           std::error_code kept;
                           for (const auto& path : listed)
                               if (std::find (current.begin(), current.end(), path) != current.end()
                                   && std::filesystem::remove (dusk::fs::nativeIOPath (path), kept))
                                   ++deleted;
                           // The undo stack holds full before-states of
                           // deleted regions; Ctrl+Z after this would
                           // restore a region whose WAV is gone. Nothing
                           // deleted = nothing dangling, keep the history.
                           if (deleted > 0)
                               self->engine.getUndoManager().clearUndoHistory();
                           self->setStatusText (("Deleted " + std::to_string (deleted)
                                                     + " unreferenced file(s).").c_str());
                       },
                       /*secondary*/   "Cancel",
                       /*onSecondary*/ {},
                       /*destructive*/ true);
}

#if DUSKSTUDIO_HAS_NATIVE_UI
void MainComponent::closeNativePanelsForModal (bool keepPianoRoll)
{
    closeVirtualKeyboard();
    closeAudioSettings();
    closeAudioEditor();
    if (! keepPianoRoll) closePianoRoll();
    closeConsoleEditors();
}

void MainComponent::closeConsoleEditors()
{
    if (consoleView != nullptr) consoleView->closeEditorsForModal();
}
#endif

void MainComponent::openPianoRoll (int trackIdx, int regionIdx)
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks || regionIdx < 0
        || regionIdx >= static_cast<int> (session.track (trackIdx).midiRegions.current().size())) return;
    if (session.track (trackIdx).frozen.load (std::memory_order_relaxed))
    {
        showDuskAlert (*this, "Track is frozen", "Unfreeze this track to edit its MIDI.");
        return;
    }
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    setStatusText ("Piano roll unavailable: built without the native UI");
   #else
    snapshotEditModeForModal();
    destroyAudioEditor();
    if (pianoRollShowing() && pianoRollTrackIdx == trackIdx && pianoRollRegionIdx == regionIdx)
    {
        closePianoRoll();
        return;
    }
    destroyPianoRoll();
    auto* const topLevel = getTopLevelComponent();
    const auto parentHandle = topLevel != nullptr ? embedscale::nativeParentHandle (*topLevel) : 0;
    if (parentHandle == 0)
    {
        setStatusText ("Piano roll unavailable: main window is not ready");
        scheduleEditModeRestore();
        return;
    }
    if (auto hook = EmbeddedModal::beforeModalShown()) hook();
    pianoRollWindow = std::make_unique<imgui::DuskPanelWindow> (
        "dusk-studio-piano-roll", "piano-roll", "Piano roll");
    pianoRollWindow->setShellKeys (imgui::PanelShellKeys::all);
    const juce::Component::SafePointer<MainComponent> safeThis (this);
    const auto generation = ++pianoRollGeneration;
    imgui::PianoRollHost host;
    host.navigateToRegion = [safeThis, generation] (int t, int r)
    {
        dusk::callAsync ([safeThis, generation, t, r]
        {
            if (auto* self = safeThis.getComponent())
            {
                if (! self->pianoRollShowing() || self->pianoRollGeneration != generation) return;
                self->destroyPianoRoll();
                self->openPianoRoll (t, r);
            }
        });
    };
    host.regionChanged = [this] (int r) { pianoRollRegionIdx = r; };
    host.regionsGone = [this] { closePianoRoll(); };
    host.undo = [this] (bool redo) { undoOrRedo (redo); };
    host.covered = [this]
    { return pianoRollClosing || (virtualKeyboardWindow != nullptr && virtualKeyboardWindow->isOpen()); };
    host.keyboardOwnsKey = [this] (const imgui::KeyChord& key)
    {
        return pianoRollClosing || (virtualKeyboardView != nullptr && virtualKeyboardWindow->isOpen()
            && virtualKeyboardView->keepsKey (key));
    };
    host.keyboardClaimsShortcut = [this] (imgui::ShellShortcut key)
    {
        return pianoRollClosing || (virtualKeyboardView != nullptr && virtualKeyboardWindow->isOpen()
            && virtualKeyboardView->claimsShortcut (key));
    };
    host.dismissCover = [safeThis]
    {
        dusk::callAsync ([safeThis]
        { if (auto* self = safeThis.getComponent()) self->closeVirtualKeyboard(); });
    };
    host.unhandledKey = [safeThis, generation] (const imgui::KeyChord& chord)
    {
       #if ! defined (__APPLE__)
        if (chord.super) return false;
       #endif
        const auto keyName = imgui::shellKeyName (chord.key);
        if (keyName.empty()) return false;
        std::string description;
        if (chord.ctrl) description += "ctrl + ";
        if (chord.super) description += "command + ";
        if (chord.alt) description += "alt + ";
        if (chord.shift) description += "shift + ";
        description += keyName;
        // A native frame must unwind before a shell action can replace its window.
        dusk::callAsync ([safeThis, generation, description, question = chord.key == ImGuiKey_Slash && chord.shift]
        {
            if (auto* self = safeThis.getComponent())
            {
                if (! self->pianoRollShowing() || self->pianoRollGeneration != generation) return;
                const auto key = juce::KeyPress::createFromDescription (description);
                const auto forwarded = juce::KeyPress (key.getKeyCode(), key.getModifiers(),
                    question ? '?' : key.getTextCharacter());
                const juce::ScopedValueSetter<bool> forwarding (self->pianoRollForwardingKey, true);
                self->keyPressed (forwarded);
            }
        });
        return true;
    };
    auto view = imgui::makePianoRollView (session, engine, trackIdx, regionIdx, std::move (host));
    pianoRoll = view.get();
    pianoRollWindow->setView (std::move (view));
    pianoRollTrackIdx = trackIdx;
    pianoRollRegionIdx = regionIdx;
    pianoRollClosing = false;
    pianoRollDim = std::make_unique<DimOverlay> (pianoRollWindow->dimAlpha());
    pianoRollDim->onClick = [this] { closePianoRoll(); };
    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.dismissed = [this] { closePianoRoll(); };
    callbacks.closed = [this] { finishPianoRollClose(); reclaimFocusFromNotepad(); };
    callbacks.shortcut = [safeThis] (imgui::ShellShortcut shortcut)
    {
        dispatchShellShortcut (shortcut);
        dusk::callAsync ([safeThis]
        { if (auto* self = safeThis.getComponent()) self->editorKeyHeld.clear(); });
    };
    callbacks.geometry = [this]
    {
        auto* const top = getTopLevelComponent();
        if (top == nullptr || pianoRollWindow == nullptr) return imgui::DuskPanelWindow::Geometry {};
        const auto bounds = top->getLocalBounds();
        const auto logical = bounds.reduced (std::max (24, std::min (bounds.getWidth(), bounds.getHeight()) / 16));
        if (pianoRoll != nullptr)
        {
            const auto plate = pianoRollWindow->plateSize();
            const auto body = pianoRoll->preferredSize();
            pianoRoll->setAvailableSize (
                static_cast<float> (logical.getWidth()) - (static_cast<float> (plate.width) - body.x),
                static_cast<float> (logical.getHeight()) - (static_cast<float> (plate.height) - body.y));
        }
        if (pianoRollDim != nullptr)
        {
            pianoRollDim->setBounds (bounds);
            pianoRollDim->setNativeChildArea (logical.expanded (1));
        }
        const auto g = embedscale::childGeometryFor (*top, logical);
        return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scale };
    };
    const auto geometry = callbacks.geometry();
    pianoRollWindow->setCallbacks (std::move (callbacks));
    topLevel->addAndMakeVisible (pianoRollDim.get());
    pianoRollHider.hideUnder (*topLevel, { pianoRollDim.get() });
    if (! pianoRollWindow->open (parentHandle, geometry))
    {
        const auto why = pianoRollWindow->lastOpenFailure();
        pianoRoll = nullptr;
        pianoRollWindow.reset();
        finishPianoRollClose();
        setStatusText (why.empty() ? "Piano roll unavailable: this display cannot carry it" : why.c_str());
    }
   #endif
}

void MainComponent::closePianoRoll()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! pianoRollShowing()) return;
    pianoRoll->yieldDragToRecordCommit();
    pianoRollClosing = true;
    pianoRollWindow->close();
   #endif
}

void MainComponent::destroyPianoRoll()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (pianoRollWindow == nullptr) return;
    const bool wasOpen = pianoRollWindow->isOpen();
    pianoRoll = nullptr;
    pianoRollWindow.reset();
    if (wasOpen) finishPianoRollClose();
   #endif
}

bool MainComponent::pianoRollShowing() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return pianoRollWindow != nullptr && pianoRollWindow->isOpen() && ! pianoRollClosing;
   #else
    return false;
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
void MainComponent::finishPianoRollClose()
{
    pianoRoll = nullptr;
    pianoRollClosing = false;
    pianoRollDim.reset();
    pianoRollHider.restore();
    pianoRollTrackIdx = -1;
    pianoRollRegionIdx = -1;
    editorKeyHeld.clear();
    if (tapeStrip != nullptr) { tapeStrip->refreshModeCursor(); tapeStrip->repaint(); }
    scheduleEditModeRestore();
}
#endif

void MainComponent::openAudioEditor (int trackIdx, int regionIdx)
{
    // Frozen tracks are edit-locked: the audio is baked into the rendered WAV,
    // so trimming/fading a region would silently desync it. Block the editor
    // until the user unfreezes (mirrors openPianoRoll for MIDI).
    if (trackIdx >= 0 && trackIdx < Session::kNumTracks
        && session.track (trackIdx).frozen.load (std::memory_order_relaxed))
    {
        showDuskAlert (*this, "Track is frozen",
                        "Unfreeze this track to edit its audio.");
        return;
    }

   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    setStatusText ("Audio editor unavailable: built without the native UI");
   #else
    // Remember the tapestrip's edit tool before any modal can change it.
    snapshotEditModeForModal();

    destroyPianoRoll();

    // A second double-click on the region being edited reads as "done"; any other
    // region replaces the editor.
    if (audioEditorShowing() && audioEditorTrackIdx == trackIdx
        && audioEditorRegionIdx == regionIdx)
    {
        closeAudioEditor();
        return;
    }
    destroyAudioEditor();

    auto* const topLevel = getTopLevelComponent();
    const auto parentHandle = topLevel != nullptr
                            ? embedscale::nativeParentHandle (*topLevel) : 0;
    if (parentHandle == 0)
    {
        setStatusText ("Audio editor unavailable: main window is not ready");
        scheduleEditModeRestore();
        return;
    }

    if (auto hook = EmbeddedModal::beforeModalShown())
        hook();

    audioEditorWindow = std::make_unique<imgui::DuskPanelWindow> (
        "dusk-studio-audio-editor", "audio-editor", "Audio editor");

    juce::Component::SafePointer<MainComponent> safeThis (this);
    imgui::AudioEditorHost host;
    host.navigateToRegion = [safeThis] (int t, int newIdx)
    {
        // The request comes from inside the editor's frame, which the teardown
        // below must not run under.
        dusk::callAsync ([safeThis, t, newIdx]
        {
            if (auto* self = safeThis.getComponent())
            {
                self->destroyAudioEditor();
                self->openAudioEditor (t, newIdx);
            }
        });
    };
    // The editor runs its undo inside its own frame; a refusal's alert closes the
    // editor through the modal hook, which defers the teardown.
    host.undo = [safeThis] (bool redo)
    {
        if (auto* self = safeThis.getComponent())
            self->undoOrRedo (redo);
    };
    host.shellCommand = [safeThis] (imgui::AudioEditorHost::ShellCommand command)
    {
        using Command = imgui::AudioEditorHost::ShellCommand;
        const int item = command == Command::quit ? kMenuFileQuit
                       : command == Command::saveAs ? kMenuFileSaveAs : kMenuFileSave;
        dusk::callAsync ([safeThis, item]
        {
            if (auto* self = safeThis.getComponent())
                self->menuItemSelected (item, 0);
        });
    };
    auto view = imgui::makeAudioEditorView (session, engine, trackIdx, regionIdx, std::move (host));
    audioEditorView = view.get();
    audioEditorWindow->setView (std::move (view));
    audioEditorTrackIdx  = trackIdx;
    audioEditorRegionIdx = regionIdx;
    audioEditorClosing = false;

    audioEditorDim = std::make_unique<DimOverlay> (audioEditorWindow->dimAlpha());
    audioEditorDim->onClick = [this]
    {
        if (std::chrono::steady_clock::now() >= audioEditorDimArmedAt) closeAudioEditor();
    };

    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.dismissed = [this] { closeAudioEditor(); };
    callbacks.closed = [this]
    {
        finishAudioEditorClose();
        reclaimFocusFromNotepad();
    };
    // The child keeps the release of a key it passes on, so the hold the shell
    // records for it is cleared once the posted press has run.
    callbacks.shortcut = [safeThis] (imgui::ShellShortcut shortcut)
    {
        dispatchShellShortcut (shortcut);
        dusk::callAsync ([safeThis]
        {
            if (auto* self = safeThis.getComponent())
                self->editorKeyHeld.clear();
        });
    };
    // The editor fills the window less an inset that shrinks on small windows, so
    // the dim still frames it.
    callbacks.geometry = [this]
    {
        auto* const top = getTopLevelComponent();
        if (top == nullptr || audioEditorWindow == nullptr)
            return imgui::DuskPanelWindow::Geometry {};
        const auto bounds = top->getLocalBounds();
        const auto logical = bounds.reduced (
            std::max (24, std::min (bounds.getWidth(), bounds.getHeight()) / 16));
        if (audioEditorView != nullptr)
        {
            const auto plate = audioEditorWindow->plateSize();
            const auto body = audioEditorView->preferredSize();
            audioEditorView->setAvailableSize (
                static_cast<float> (logical.getWidth()) - (static_cast<float> (plate.width) - body.x),
                static_cast<float> (logical.getHeight()) - (static_cast<float> (plate.height) - body.y));
        }
        if (audioEditorDim != nullptr)
        {
            audioEditorDim->setBounds (bounds);
            audioEditorDim->setNativeChildArea (logical.expanded (1));
        }
        const auto g = embedscale::childGeometryFor (*top, logical);
        return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scale };
    };
    const auto geometry = callbacks.geometry();
    audioEditorWindow->setCallbacks (std::move (callbacks));

    topLevel->addAndMakeVisible (audioEditorDim.get());
    audioEditorHider.hideUnder (*topLevel, { audioEditorDim.get() });

    if (! audioEditorWindow->open (parentHandle, geometry))
    {
        const auto why = audioEditorWindow->lastOpenFailure();
        audioEditorView = nullptr;
        audioEditorWindow.reset();
        finishAudioEditorClose();
        setStatusText (why.empty()
                           ? "Audio editor unavailable: this display cannot carry it"
                           : why.c_str());
    }
   #endif
}

void MainComponent::openAudioEditorOnTakes (int trackIdx)
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks)
        return;
    const auto& track = session.track (trackIdx);
    if (track.takes.empty() && track.regions.empty())
        return;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (audioEditorShowing() && audioEditorTrackIdx == trackIdx && audioEditorView != nullptr)
    {
        audioEditorView->revealTakes (0);
        return;
    }
   #endif
    int first = -1;
    for (int i = 0; i < (int) track.regions.size(); ++i)
        if (first < 0 || track.regions[(size_t) i].timelineStart < track.regions[(size_t) first].timelineStart)
            first = i;
    openAudioEditor (trackIdx, first);
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (audioEditorShowing() && audioEditorView != nullptr && ! track.takes.empty())
        audioEditorView->revealTakes (0);
   #endif
}

void MainComponent::closeAudioEditor()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! audioEditorShowing())
        return;
    audioEditorClosing = true;
    audioEditorWindow->close();
   #endif
}

void MainComponent::destroyAudioEditor()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (audioEditorWindow == nullptr)
        return;
    const bool wasOpen = audioEditorWindow->isOpen();
    audioEditorView = nullptr;
    audioEditorWindow.reset();
    if (wasOpen)
        finishAudioEditorClose();
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
void MainComponent::finishAudioEditorClose()
{
    // An audition started in the editor lasts only while it is up.
    if (audioEditorTrackIdx >= 0 && session.takeAudition.trackIdx == audioEditorTrackIdx)
        engine.clearTakeAudition();
    audioEditorView = nullptr;
    audioEditorClosing = false;
    audioEditorDim.reset();
    audioEditorHider.restore();
    audioEditorTrackIdx  = -1;
    audioEditorRegionIdx = -1;
    // The editor's toolbar may have changed session.editMode while open.
    if (tapeStrip != nullptr) { tapeStrip->refreshModeCursor(); tapeStrip->repaint(); }
    scheduleEditModeRestore();
}
#endif

bool MainComponent::audioEditorShowing() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return audioEditorOpen() && ! audioEditorClosing;
   #else
    return false;
   #endif
}

bool MainComponent::captureAudioEditorTo (const std::string& capturePath)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! audioEditorShowing())
        return false;
    audioEditorWindow->captureNextFrameTo (capturePath);
    return true;
   #else
    (void) capturePath;
    return false;
   #endif
}

bool MainComponent::audioEditorOpen() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return audioEditorWindow != nullptr && audioEditorWindow->isOpen();
   #else
    return false;
   #endif
}

void MainComponent::snapshotEditModeForModal()
{
    // Snapshot only on the first modal open. A swap (audio<->piano) or a
    // region-navigate re-enters here with a modal still tracked, so the guard
    // preserves the original tapestrip tool instead of capturing the modal's.
    if (! modalEditModeSaved)
    {
        savedEditMode      = session.editMode;
        modalEditModeSaved = true;
    }
}

void MainComponent::scheduleEditModeRestore()
{
    if (! modalEditModeSaved) return;
    // Defer: a swap / navigate closes then re-opens within the same call
    // stack, so by the time this fires a modal is open again and the restore
    // is correctly skipped. A genuine close leaves both editors null.
    juce::Component::SafePointer<MainComponent> safe (this);
    dusk::callAsync ([safe]
    {
        if (auto* s = safe.getComponent()) s->restoreEditModeIfModalClosed();
    });
}

void MainComponent::restoreEditModeIfModalClosed()
{
    if (! modalEditModeSaved) return;
    if (audioEditorShowing() || pianoRoll != nullptr) return;   // reopened (swap / navigate)
    modalEditModeSaved = false;
    if (session.editMode == savedEditMode) return;
    session.editMode = savedEditMode;
    if (tapeStrip != nullptr) { tapeStrip->refreshModeCursor(); tapeStrip->repaint(); }
}

namespace
{
// Tiny Timer subclass used by the tuner overlay to poll the engine's
// pitch atoms at 30 Hz on the message thread. Public-internal because
// the unique_ptr in MainComponent.h holds it as dusk::Timer*.
class TunerPoller final : public dusk::Timer
{
public:
    TunerPoller (Session& s, TunerOverlay& o) : session (s), overlay (o)
    {
        startTimerHz (30);
    }
    void timerCallback() override
    {
        const float hz = session.tuneLatestHz   .load (std::memory_order_relaxed);
        const float lv = session.tuneLatestLevel.load (std::memory_order_relaxed);
        overlay.setDetected (hz, lv);
    }
private:
    Session& session;
    TunerOverlay& overlay;
};
} // namespace

void MainComponent::toggleTuner()
{
    if (tuner != nullptr) { closeTuner(); return; }

    // Pick the track to tune. Prefers the user's most-recent selection
    // (the same selectedTrack the keyboard shortcuts use); falls back
    // to track 0 when nothing's selected so the button always does
    // something rather than silently failing.
    int trackIdx = 0;
    if (tapeStrip != nullptr)
    {
        const int sel = tapeStrip->getSelectedTrack();
        if (sel >= 0 && sel < Session::kNumTracks) trackIdx = sel;
    }
    session.tuneTrackIndex.store (trackIdx, std::memory_order_relaxed);
    session.tuneLatestHz   .store (0.0f,    std::memory_order_relaxed);
    session.tuneLatestLevel.store (0.0f,    std::memory_order_relaxed);

    if (auto hook = EmbeddedModal::beforeModalShown())
        hook();

    tuner = std::make_unique<TunerOverlay>();
    tuner->onDismiss = [this] { closeTuner(); };
    tunerDim = std::make_unique<DimOverlay>();
    tunerDim->setBounds (getLocalBounds());
    tunerDim->onClick = [this] { closeTuner(); };
    addAndMakeVisible (tunerDim.get());

    tuner->setBounds (getLocalBounds());
    addAndMakeVisible (tuner.get());
    auto* const topLevel = getTopLevelComponent();
    tunerHider.hideUnder (topLevel != nullptr ? *topLevel : *this, { tunerDim.get(), tuner.get() });

    tunerPoller = std::make_unique<TunerPoller> (session, *tuner);
}

void MainComponent::closeTuner()
{
    tunerPoller.reset();
    tunerHider.restore();
    if (tuner    != nullptr) removeChildComponent (tuner.get());
    if (tunerDim != nullptr) removeChildComponent (tunerDim.get());
    // Deferred destruction - closeTuner is reached from tunerDim's own
    // mouseDown and the overlay's onDismiss, so resetting in place would
    // destroy the component whose mouse handler is still on the stack
    // (the EmbeddedModal::close() teardown pattern).
    if (tuner != nullptr || tunerDim != nullptr)
    {
        std::shared_ptr<juce::Component> trashTuner (tuner.release());
        std::shared_ptr<juce::Component> trashDim   (tunerDim.release());
        dusk::callAsync ([trashTuner, trashDim]() mutable {});
    }
    session.tuneTrackIndex.store (-1, std::memory_order_relaxed);
}

std::string MainComponent::openRenderDialog() const
{
    if (mixdownModal.isOpen()) return "mixdown";
    for (auto* modal : EmbeddedModal::activeModalStack())
        if (auto* render = modal->render())
            return render->renderName();
    if (! hostedRenders().empty())
        return hostedRenders().front()->renderName();
    return {};
}

void MainComponent::dropTrackMove (const TrackMovePlan& plan, int draggedTrack)
{
    // The engine cannot see a render's dialog, which holds tracks by slot.
    if (const auto dialog = openRenderDialog(); ! dialog.empty())
    {
        explainTrackMoveRefused (*this, "Close the " + dialog + " dialog, then move the tracks again.");
        return;
    }
    if (const auto refusal = trackMoveRefusalFor (session, engine, plan);
        refusal.kind != TrackMoveRefusal::Kind::None)
    {
        explainTrackMoveRefused (*this, trackMoveRefusalMessage (refusal));
        return;
    }
    if (! commitTrackMove (engine, plan)) return;
    if (consoleView != nullptr && draggedTrack >= 0 && draggedTrack < Session::kNumTracks)
        consoleView->focusStrip (plan.oldToNew[(size_t) draggedTrack], /*select*/ false);
}

void MainComponent::closeForTrackMove (const TrackMovePlan& plan)
{
    const auto moves = [&plan] (int t) { return t >= 0 && t < Session::kNumTracks && plan.oldToNew[(size_t) t] != t; };
    if (tapeStrip != nullptr) tapeStrip->prepareForTrackMove();
    // The piano roll may be the one whose undo is moving the tracks. The audio
    // editor stays up and follows its track instead.
    if (pianoRoll != nullptr && moves (pianoRollTrackIdx)) closePianoRoll();
    if (tuner != nullptr && moves (session.tuneTrackIndex.load (std::memory_order_relaxed))) closeTuner();
    if (consoleView != nullptr) consoleView->closeTrackEditors (plan);
}

void MainComponent::followTrackMove (const TrackMovePlan& plan)
{
    if (consoleView != nullptr && consoleView->followTrackMove (plan)) focusMainCanvas();
    if (tapeStrip != nullptr) tapeStrip->followTrackMove (plan);
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (audioEditorTrackIdx >= 0 && audioEditorTrackIdx < Session::kNumTracks)
    {
        audioEditorTrackIdx = plan.oldToNew[(size_t) audioEditorTrackIdx];
        if (audioEditorView != nullptr)
            audioEditorView->followTrack (audioEditorTrackIdx);
    }
   #endif
}

void MainComponent::undoOrRedo (bool redo)
{
    // History can reshape the region, marker or tempo list under a live preview.
    if (tapeStrip != nullptr && tapeStrip->hasLiveEditDrag()) return;
    auto& um = engine.getUndoManager();
    if ((redo ? um.getRedoDescription() : um.getUndoDescription()) == kMoveTracksTransaction)
    {
        // A menu or a dialog can hold a track by its row, as the track name
        // menu and the import target picker do, and would then act on whichever
        // track the move put there.
        const std::string step = redo ? "redo" : "undo";
        if (const auto dialog = openRenderDialog(); ! dialog.empty())
        {
            explainTrackMoveRefused (*this, "Close the " + dialog + " dialog, then " + step + " the move again.");
            return;
        }
        if (EmbeddedModal::trackMoveMustWait())
        {
            explainTrackMoveRefused (*this, "Close the open menu or dialog, then " + step + " the move again.");
            return;
        }
    }
    // It could take back a region the render is still reading.
    if (refusedWhileRendering (redo ? "Nothing redone" : "Nothing undone")) return;
    undoOrExplain (engine, *this, redo);
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (pianoRollShowing())
    {
        pianoRoll->followRegionEdits();
        pianoRollWindow->wake();
    }
   #endif
    refreshImportPickers();
}

void MainComponent::refreshImportPickers()
{
    if (auto* picker = dynamic_cast<ImportTargetPicker*> (importTargetModal.getBody()))
        picker->refresh();
    else if (auto* multi = dynamic_cast<MultiImportTargetPicker*> (importTargetModal.getBody()))
        multi->refresh();
}

void MainComponent::closeVirtualKeyboard()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (virtualKeyboardWindow == nullptr || ! virtualKeyboardWindow->isOpen())
        return;

    virtualKeyboardWindow->close();
   #endif
}

bool MainComponent::openVirtualKeyboardForCapture (const std::string& capturePath)
{
    toggleVirtualKeyboard();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (virtualKeyboardWindow == nullptr || ! virtualKeyboardWindow->isOpen())
        return false;
    virtualKeyboardWindow->captureNextFrameTo (capturePath);
    return true;
   #else
    (void) capturePath;
    return false;
   #endif
}

void MainComponent::toggleVirtualKeyboard()
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    setStatusText ("Virtual keyboard unavailable: built without the native UI");
   #else
    if (virtualKeyboardWindow != nullptr && virtualKeyboardWindow->isOpen())
    {
        closeVirtualKeyboard();
        return;
    }

    auto* const topLevel = getTopLevelComponent();
    const auto parentHandle = topLevel != nullptr
                            ? embedscale::nativeParentHandle (*topLevel) : 0;
    if (parentHandle == 0)
    {
        setStatusText ("Virtual keyboard unavailable: main window is not ready");
        return;
    }

    yieldNotepadWindow();
    closeNativePanelsForModal (true);

    if (virtualKeyboardWindow == nullptr)
    {
        virtualKeyboardWindow = std::make_unique<imgui::DuskPanelWindow> (
            "dusk-studio-virtual-keyboard", "virtual-keyboard", "Virtual keyboard");
        virtualKeyboardWindow->setShellKeys (imgui::PanelShellKeys::dialog);

        imgui::DuskPanelWindow::Callbacks callbacks;
        callbacks.dismissed = [this] { closeVirtualKeyboard(); };
        callbacks.closed = [this]
        {
            virtualKeyboardView = nullptr;
            if (pianoRollShowing())
            {
                pianoRoll->stepRecordKeyboardClosed();
                pianoRollWindow->wake();
            }
            virtualKeyboardDim.reset();
            virtualKeyboardHider.restore();
            reclaimFocusFromNotepad();
        };
        callbacks.shortcut = [] (imgui::ShellShortcut shortcut)
        {
            return dispatchShellShortcut (shortcut);
        };
        callbacks.geometry = [this]
        {
            auto* const top = getTopLevelComponent();
            if (top == nullptr || virtualKeyboardWindow == nullptr)
                return imgui::DuskPanelWindow::Geometry {};
            const auto plate = virtualKeyboardWindow->plateSize();
            const auto bounds = embedscale::centredChildBounds (*top, plate.width,
                                                                plate.height);
            if (virtualKeyboardDim != nullptr)
            {
                virtualKeyboardDim->setBounds (top->getLocalBounds());
                virtualKeyboardDim->setNativeChildArea (bounds.expanded (1));
            }
            const auto g = embedscale::childGeometryFor (*top, bounds);
            return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scale };
        };
        virtualKeyboardWindow->setCallbacks (std::move (callbacks));
    }

    // Step-record wiring: while the piano roll is open, each typed note also lands as
    // a MidiNote at the playhead. The roll's stepRecordNoteOn / Off handle the
    // chord-aware playhead advance.
    juce::Component::SafePointer<MainComponent> safeThis (this);
    auto keyboardView = imgui::makeVirtualKeyboardView (
        engine,
        [safeThis] (int note, int velocity, int channel)
        {
            if (auto* self = safeThis.getComponent())
                if (self->pianoRollShowing())
                {
                    self->pianoRoll->stepRecordNoteOn (note, velocity, channel);
                    self->pianoRollWindow->wake();
                }
        },
        [safeThis] (int note, int channel)
        {
            if (auto* self = safeThis.getComponent())
                if (self->pianoRollShowing())
                {
                    self->pianoRoll->stepRecordNoteOff (note, channel);
                    self->pianoRollWindow->wake();
                }
        });
    virtualKeyboardView = keyboardView.get();
    virtualKeyboardWindow->setView (std::move (keyboardView));

    const auto plate = virtualKeyboardWindow->plateSize();
    const auto logical = embedscale::centredChildBounds (*topLevel, plate.width,
                                                         plate.height);

    virtualKeyboardDim = std::make_unique<DimOverlay> (virtualKeyboardWindow->dimAlpha());
    virtualKeyboardDim->setBounds (topLevel->getLocalBounds());
    virtualKeyboardDim->setNativeChildArea (logical.expanded (1));
    virtualKeyboardDim->onClick = [this] { closeVirtualKeyboard(); };
    topLevel->addAndMakeVisible (virtualKeyboardDim.get());
    virtualKeyboardHider.hideUnder (*topLevel, { virtualKeyboardDim.get() });

    const auto geometry = embedscale::childGeometryFor (*topLevel, logical);
    if (! virtualKeyboardWindow->open (parentHandle,
                                       { geometry.x, geometry.y, geometry.width,
                                         geometry.height, geometry.scale }))
    {
        virtualKeyboardView = nullptr;
        virtualKeyboardDim.reset();
        virtualKeyboardHider.restore();
        const auto& why = virtualKeyboardWindow->lastOpenFailure();
        setStatusText (why.empty()
                           ? "Virtual keyboard unavailable: this display cannot carry it"
                           : why.c_str());
    }
   #endif
}

void MainComponent::toggleNotepad()
{
#if ! DUSKSTUDIO_HAS_NATIVE_UI
    setStatusText ("Notepad unavailable: built without the native notepad UI");
#else
    if (notepadWindow != nullptr && notepadWindow->isOpen())
    {
        // The close callback restores the DAW and flushes the sidecar once the
        // embedded DAF child has actually disappeared.
        notepadWindow->close();
        return;
    }

    if (! appconfig::getNotepadEnabled())
    {
        setStatusText ("Notepad is switched off in app-config.properties (notepad_enabled)");
        return;
    }

    if (notepadWindow == nullptr)
        notepadWindow = std::make_unique<NativeNotepadWindow>();

    auto* const topLevel = getTopLevelComponent();
    auto* const peer = topLevel != nullptr ? topLevel->getPeer() : nullptr;
    if (peer == nullptr || peer->getNativeHandle() == nullptr)
    {
        setStatusText ("Notepad unavailable: main window is not ready");
        return;
    }

    juce::Component::SafePointer<MainComponent> safeThis (this);
    notepadWindow->setCallbacks (
        [safeThis] (const std::string& text, bool dirty)
        {
            if (auto* self = safeThis.getComponent())
            {
                self->notepadText = juce::String::fromUTF8 (text.c_str());
                self->notepadDirty = dirty;
            }
        },
        [safeThis]
        {
            if (auto* self = safeThis.getComponent())
            {
                self->notepadDim.reset();
                self->notepadEditorHider.restore();
                self->reclaimFocusFromNotepad();
                self->saveNotepadNow();
            }
        },
        [safeThis] (const std::string& target)
        {
            if (auto* self = safeThis.getComponent())
            {
                const auto value = juce::String::fromUTF8 (target.c_str());
                if (value.startsWithIgnoreCase ("https://")
                    || value.startsWithIgnoreCase ("http://")
                    || value.startsWithIgnoreCase ("mailto:"))
                    juce::URL (value).launchInDefaultBrowser();
                else
                    self->setStatusText ("Link not opened: only http, https, and mailto links are supported");
            }
        });

    // A JUCE sibling beneath the embedded native child blocks the DAW and
    // receives clicks outside the notepad. Keep dismissal at this native host
    // boundary: the DAF/ImGui editor owns document editing only, while close()
    // preserves the deferred native teardown -> onClosed -> saveNotepadNow()
    // sequence above.
    notepadDim = std::make_unique<DimOverlay> (0.80f);
    notepadDim->setBounds (getLocalBounds());
    // One pixel of slack absorbs the rounding between the logical overlay and
    // the physical child.
    notepadDim->setNativeChildArea (
        getLocalArea (topLevel, notepadChildBounds (*topLevel)).expanded (1));
    notepadDim->onClick = [safeThis]
    {
        if (auto* self = safeThis.getComponent())
            if (self->notepadWindow != nullptr && self->notepadWindow->isOpen())
                self->notepadWindow->close();
    };
    addAndMakeVisible (notepadDim.get());
    // The dim only covers JUCE's z-order. A native plugin editor keeps painting
    // over both it and the notepad's own child, so it hides for the notepad's
    // lifetime exactly as it does under an embedded modal.
    notepadEditorHider.hideUnder (*this, { notepadDim.get() });

    const bool opened = notepadWindow->open (
        reinterpret_cast<std::uintptr_t> (peer->getNativeHandle()),
        notepadGeometryFor (*topLevel),
        notepadText.toStdString(),
        session.getSessionDirectory() != juce::File(),
        notepadDirty);

    if (! opened)
    {
        notepadDim.reset();
        notepadEditorHider.restore();
        const auto& why = notepadWindow->lastOpenFailure();
        setStatusText (why.empty()
                           ? "Unable to embed session notepad with the current display backend"
                           : why.c_str());
    }
#endif
}

void MainComponent::dismissNotepad (bool saveChanges)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    const bool wasOpen = notepadDim != nullptr;
    if (notepadWindow != nullptr)
    {
        // close() commits an open chord slot, which reports the new text through
        // onTextChanged; clearing the callbacks first would drop that final edit.
        notepadWindow->close();
        notepadWindow->setCallbacks ({}, {}, {});
        notepadWindow.reset();
    }
    notepadDim.reset();
    notepadEditorHider.restore();
    // wasOpen: only a dismissal that actually tore down a live notepad needs
    // the focus handed back; the deferred closed callback that normally does
    // it never runs on this route.
    if (wasOpen)
        reclaimFocusFromNotepad();
   #endif

    if (saveChanges)
        (void) saveNotepadNow();
}

void MainComponent::reclaimFocusFromNotepad()
{
    // Quit paths that bypass requestQuit (SIGTERM, logout) reach this from the
    // destructor cascade, where a WM round-trip would poke a half-destroyed
    // top-level window.
    if (tearingDown)
        return;
    // The native child held keyboard focus at the window-system level; pull it back so
    // transport / edit shortcuts work without a stray click first (same reason
    // as dismissStartupDialog).
    if (auto* window = getTopLevelComponent())
    {
       #if defined(__APPLE__)
        // The window is already in front. Ordering it there again makes AppKit
        // re-place it, which at a UI scale other than 1 rounds the frame through
        // whole zoomed units and leaves it a point off.
        if (auto* peer = window->getPeer())
            peer->grabFocus();
       #else
        window->toFront (true);
        // Raising an already active window moves no keyboard on Windows, where the
        // child's teardown can leave it on no window at all, and a canvas JUCE still
        // counts as focused would never ask for it back.
        if (auto* peer = window->getPeer(); peer != nullptr && ! peer->isFocused())
            peer->grabFocus();
       #endif
    }
    focusCanvasOrTopModal();
}

void MainComponent::yieldNotepadWindow (bool saveChanges)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The dim exists for exactly as long as the notepad does, including the
    // deferred native teardown between close() and its closed callback.
    if (notepadDim != nullptr)
        dismissNotepad (saveChanges);
   #else
    (void) saveChanges;
   #endif
}

bool MainComponent::saveNotepadNow()
{
    if (! notepadDirty) return true;
    const auto dir = toFile (sidecarFolder());
    if (dir == juce::File())
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (notepadWindow != nullptr)
            notepadWindow->markSaveFailed();
       #endif
        setStatusText ("Notepad unsaved: save the session first");
        return false;
    }
    if (SessionSerializer::saveNotepad (dir, notepadText))
    {
        notepadDirty = false;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (notepadWindow != nullptr)
            notepadWindow->markSaved();
       #endif
        return true;
    }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (notepadWindow != nullptr)
        notepadWindow->markSaveFailed();
   #endif
    setStatusForPath ("Notepad save failed", dir.getChildFile ("notepad.md"));
    return false;
}
} // namespace duskstudio
