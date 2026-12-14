#pragma once

#include "../engine/OfflineRenderQuality.h"
#include "../engine/StopBehavior.h"

#include <string>
#include <vector>

namespace duskstudio::appconfig
{
// Per-machine preferences. Stored as a key=value text file at
//   <appConfigDir>/app-config.properties
// - separate store from window-state.txt (geometry) and recent.txt
// (recent sessions list) so each file has a single concern.
//
// All accessors are message-thread only; values aren't atomic, so don't
// poll from the audio thread.

// User-controlled UI scale multiplier on top of JUCE's per-display DPI.
// Default 1.0 (no extra zoom). Clamped to [0.5, 2.0] on write - the
// outer rails of "still readable" on either end.
constexpr float kUiScaleMin     = 0.5f;
constexpr float kUiScaleMax     = 2.0f;
constexpr float kUiScaleDefault = 1.0f;

float getUiScaleOverride();
void  setUiScaleOverride (float scale);

enum class Appearance { dark, light };
Appearance getAppearance();
void setAppearance (Appearance appearance);
unsigned int getLightTintRgb (unsigned int fallback);
void setLightTintRgb (unsigned int rgb);

// High keeps 4x effect oversampling for offline renders. MatchPlayback uses
// the session's playback factor instead. Persisted per-machine.
OfflineRenderQuality getOfflineRenderQuality();
void setOfflineRenderQuality (OfflineRenderQuality quality);

// Scan installed plugin formats on every app launch (synchronous). When
// false (default) the cached plugin descriptor list is used as-is and the user
// runs scans manually from the plugin picker's "Scan plugins" button.
// Persisted per-machine so the choice survives session changes.
bool getScanPluginsOnStartup();
void setScanPluginsOnStartup (bool scan);

// Open the session notepad when the user asks for it. Dusk Studio refuses the
// notepad on its own when the display cannot back it, and permanently after a
// graphics driver has ended the application while presenting its first frame.
// This is the explicit switch on top of that: set it false to keep the notepad
// closed whatever the display reports. Default true.
bool getNotepadEnabled();
void setNotepadEnabled (bool enabled);

// Expand the tape TIMELINE strip by default on app launch. When false
// (default) the strip starts collapsed so the channel strips get full
// vertical room; user toggles via TapeStrip's TIMELINE button. Persisted
// per-machine.
bool getTapeStripExpandedDefault();
void setTapeStripExpandedDefault (bool expanded);

// Follow the playhead by default on app launch: when true, the timeline
// (and the audio / MIDI editors) start with Chase engaged so the view
// scrolls to keep the playhead in sight during playback. Default false.
// Persisted per-machine.
bool getFollowPlayheadDefault();
void setFollowPlayheadDefault (bool follow);

// Tape-head behaviour on Stop. ReturnToRollStart (the default when nothing
// is stored) puts the playhead back where play or record started, so Stop ->
// Play hears the take just made. PauseInPlace leaves the playhead where the
// user stopped. ReturnToZero rewinds to the timeline origin on every Stop.
// ReturnToLastClicked jumps to the last position the user clicked on the
// tape strip ruler, so Stop -> Play re-cycles a region the user just
// auditioned without having to re-click. A choice the user saved keeps its
// meaning. Persisted per-machine.
using duskstudio::StopBehavior;
StopBehavior getStopBehavior();
void         setStopBehavior (StopBehavior b);

// Multicore DSP: fan the 24 channel strips' per-block DSP across a pool of
// real-time worker threads (the audio-thread callback runs one lane itself).
// Off = serial (one core, the proven path). Auto = cores-2 workers on machines
// with >=4 cores, else Off - leaves a core for the UI + OS on top of the audio
// thread. Manual = a user-pinned worker count (clamped to the same cap).
// Persisted per-machine: a session authored on a many-core box must not impose
// its worker count on a 4-core target, so this never travels in session.json.
// resolveWorkerCount() maps the stored mode to a concrete count for this host;
// the env var DUSKSTUDIO_AUDIO_WORKERS overrides it (CI / power users).
enum class MulticoreDspMode : int
{
    Off    = 0,
    Auto   = 1,
    Manual = 2,
};
MulticoreDspMode getMulticoreDspMode();
void             setMulticoreDspMode (MulticoreDspMode m);

// Worker count for Manual mode (ignored in Off/Auto). Clamped to
// [1, maxMulticoreWorkers()] on write.
int  getMulticoreManualWorkers();
void setMulticoreManualWorkers (int n);

// Largest worker count this host allows: cores-2, clamped to
// [0, AudioEngine::getMaxWorkerCount()] (the engine's kMaxDspLanes-1). 0 on
// <3-core hosts; never exceeds the engine's worker-lane cap on big machines.
int maxMulticoreWorkers();

// Concrete worker count for this host given the stored mode. 0 = serial.
int resolveWorkerCount();

// Autosave cadence in seconds. Default 120; clamped to [10, 600] on write.
// Applied at launch and when the Settings panel closes.
constexpr int kAutosaveIntervalDefaultSec = 120;
int  getAutosaveIntervalSeconds();
void setAutosaveIntervalSeconds (int seconds);

// MIDI soft takeover (pickup): a continuous absolute binding stays dormant
// until the controller crosses the parameter's current position, instead of
// snapping the parameter on first touch. Default false (absolute controllers
// track 1:1 like a classic console surface). Per-machine - it describes the
// hardware on this desk, not the session.
bool getMidiSoftTakeover();
void setMidiSoftTakeover (bool on);

// Manual recording latency offset in samples. The engine subtracts this
// from a take's committed timeline start so a round-trip-delayed input
// (converter latency, external gear, unreported plugin latency) lands
// back in time with what the user played. Default 0; clamped to
// [-192000, 192000] on write (~4 s either way at 48 kHz). Per-machine -
// it describes this desk's I/O latency, not the session.
constexpr int kRecordingLatencyOffsetMin     = -192000;
constexpr int kRecordingLatencyOffsetMax     = 192000;
constexpr int kRecordingLatencyOffsetDefault = 0;
int  getRecordingLatencyOffsetSamples();
void setRecordingLatencyOffsetSamples (int samples);

// Virtual-keyboard centre note (MIDI 0..120). Default 36 (C2) - sits
// near the lower half of the bass register so the visible 2-octave
// window (centre-12..centre+12) covers C1..C3 by default, matching
// typical bassline / synth-bass authoring on a 49-key controller.
// Persisted per-machine so the user's chosen octave survives session
// changes (each time they open the VKB it lands back on the note they
// last shifted it to).
constexpr int kVkbCentreDefault = 36;
int  getVkbCentreNote();
void setVkbCentreNote (int midiNote);

// Extra directories the soundfont library scans, on top of the per-OS defaults
// in SfzLibrary.cpp. The store holds one key per line, so each root is
// percent-encoded and the list joined with ':'. That keeps a path containing a
// separator, or a newline, from splitting into roots that do not exist.
std::vector<std::string> getSfzLibraryRoots();
void setSfzLibraryRoots (const std::vector<std::string>& roots);
} // namespace duskstudio::appconfig
