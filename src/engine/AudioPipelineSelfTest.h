#pragma once

#include <array>
#include <string>
#include <vector>
#include "AudioEngine.h"
#include "device/DeviceManager.h"
#include "../session/Session.h"

namespace duskstudio
{
// Headless self-test for the audio pipeline. The synthetic tests detach the
// AudioEngine from deviceManager and call audioDeviceIOCallback
// directly with known input buffers, then measure the output. This catches
// internal bugs (mute, fader, master DSP, channel routing) without requiring
// audio hardware. The backend tests cycle through available device types and
// report what each one negotiates - useful for verifying ALSA/JACK both open
// cleanly with our settings.
//
// IMPORTANT: this class mutates session state during the test (track 0 IN,
// fader values, mute, master tape, etc.). It saves/restores around each run
// so the user's configuration is preserved.
class AudioPipelineSelfTest
{
public:
    AudioPipelineSelfTest (AudioEngine& engine,
                            device::DeviceManager& dm,
                            Session& session) noexcept;

    // Runs the full suite, returns a multi-line formatted report suitable for
    // pasting into bug reports. Safe to call from the message thread; takes
    // a few hundred milliseconds to a few seconds depending on backend count.
    std::string runAll();

    // Headless engine-CPU benchmark: configures the engine for a given load
    // (number of active tracks, EQ on/off, comp on/off, tape on/HQ), drives
    // numBlocks callbacks at the requested SR/BS, and reports per-callback
    // wall-clock timings vs. the buffer budget. Independent from any audio
    // device - measures the engine's pure DSP cost, exactly the figure you
    // compare against Reaper / Bitwig / Ardour at the same load.
    std::string runPerfSuite();

    // The rows of the last runPerfSuite as JSON, for the perf ratchet
    // (scripts/regress/perf-ratchet.sh). Times are in microseconds.
    std::string perfRowsJson() const;

private:
    struct Measurements
    {
        float peakL = 0.0f, peakR = 0.0f;
        float rmsL  = 0.0f, rmsR  = 0.0f;
        float thdL  = 0.0f;  // simple periodicity-based distortion estimate
    };

    struct SavedState
    {
        std::array<float, Session::kNumTracks> faderDb {};
        std::array<float, Session::kNumTracks> pan {};
        std::array<bool,  Session::kNumTracks> mute {};
        std::array<bool,  Session::kNumTracks> solo {};
        std::array<bool,  Session::kNumTracks> recordArmed {};
        std::array<bool,  Session::kNumTracks> inputMonitor {};
        // testParallelMatchesSerial forces tracks to Mono mode + follow-index
        // input; capture both so a live-session run restores the user's routing.
        std::array<int,   Session::kNumTracks> mode {};
        std::array<int,   Session::kNumTracks> inputSource {};
        std::array<bool,  Session::kNumTracks> compEnabled {};
        // The comp tests set each strip's mode and compressor values.
        std::array<int,   Session::kNumTracks> compMode {};
        std::array<CompParams::Values, Session::kNumTracks> comp {};
        std::array<bool,  Session::kNumTracks> phaseInvert {};
        std::array<bool,  Session::kNumTracks> hpfEnabled {};
        std::array<float, Session::kNumTracks> lfGainDb {};
        std::array<float, Session::kNumTracks> lmGainDb {};
        std::array<float, Session::kNumTracks> hmGainDb {};
        std::array<float, Session::kNumTracks> hfGainDb {};
        // prepareCleanState clears track 0's busAssign and testCompPerTrack
        // clears every track's; capture all so the live session's routing is
        // fully restored after a run.
        std::array<std::array<bool, ChannelStripParams::kNumBuses>,
                   Session::kNumTracks> trackBusAssign {};
        // testBusSoloMutesDirect solos bus 0; capture every bus's solo so a
        // user's pre-existing bus solo survives a self-test run.
        std::array<bool, Session::kNumBuses> busSolo {};
        float masterFaderDb     = 0.0f;
        bool  masterTapeEnabled = false;
        bool  masterTapeHQ      = false;
        bool  masterCompEnabled = false;
        // testMasterTapeAddsGain sweeps the tape's drive and auto-comp; capture
        // them so the run doesn't leave the session on the sweep's end state.
        float masterTapeInputGainDb  = 0.0f;
        float masterTapeOutputGainDb = 0.0f;
        bool  masterTapeAutoComp     = true;
        // runPerfBenchmark overwrites the global oversampling factor; capture
        // it so a perf run doesn't leak its last (4x) setting into the session.
        int   oversamplingFactor = 1;
        // prepareCleanState keys every compressor from its own input, which
        // the sidechain perf rows then change.
        std::array<int, Session::kNumTracks> keySource {};
        std::array<int, Session::kNumBuses>  busKeySource {};
    };

    SavedState saveState() const;
    void restoreState (const SavedState&);

    // Set up session for "track 0 only, unity, pan center, comp & EQ neutral,
    // master unity, tape off". All other tracks fully muted so they can't
    // contribute. Returns the index of the track under test.
    int prepareCleanState();

    // Drive numWarmup blocks (let smoothers settle) then numMeasure blocks
    // and return aggregate measurements over the measurement blocks.
    Measurements runSynthetic (double sampleRate,
                                int blockSize,
                                int numInChannels,
                                int numOutChannels,
                                float inputAmplitude,
                                float toneHz,
                                int numWarmupBlocks,
                                int numMeasureBlocks);

    // Test cases - each formats a "[PASS]/[FAIL] name: details" string.
    std::string testPassThroughUnity();
    std::string testMuteSilences();
    std::string testMasterFaderMinusSix();
    std::string testMasterCompNoNoiseFloor(); // comp ON + silent in stays silent (donor analog-noise off)
    std::string testBusSoloMutesDirect();      // SIP bus solo: unassigned/direct track muted when a bus is soloed
    std::string testChannelRoutingTwoOut();
    std::string testChannelRoutingFourOut();
    std::string testMasterTapeAddsGain();   // sanity: tape ON should not silently drop signal
    std::string testCompEachMode();         // -18 dBFS sine through Opto/FET/VCA/Digital; THD + alias floor
    std::string testCompHeavyGR();          // extreme settings: characterize harmonics at heavy GR
    std::string testCompPerTrack();         // all 16 tracks under Opto produce identical output
    std::string testParallelMatchesSerial(); // worker-pool mix == serial mix within float-reassoc tol
    std::string testPoolDispatchRule();      // pool wakes a lane per busy strip, none for 0 or 1; same mix as dispatching every lane
    std::string testHardwareInsertLeavesOffLanes(); // a strip still running its hardware insert stays on the audio thread
    std::string testMidiPlayAlongMonitor();   // armed+IN MIDI track sounds live notes in Stopped AND Playing
    std::string testAudioPlayAlongSends();    // IN audio track feeds its aux send in Stopped AND Playing
    std::string testLoopRecordTakeStacking(); // one callback crosses loop seam into a second audio+MIDI take
    std::string testCloneTrackNativeInsert(); // clone + undo carry a native CLAP insert's identity and state
    std::string testBackendsOpenCleanly();
    std::string probeUMC1820AlsaFormat();   // explicitly open UMC1820 ALSA & report format

    // Per-config benchmark cell. Drives `numBlocks` callbacks and returns one
    // formatted line "[OK]/[OVER]  config  -> median X us / p95 Y us / max Z us
    // (budget B us, overruns N/total)". budget = blockSize * 1e6 / sampleRate.
    std::string runPerfBenchmark (const std::string& label,
                                    double sampleRate, int blockSize,
                                    int numActiveTracks,
                                    bool eqEnabled, bool compEnabled,
                                    bool tapeOn, int oversamplingFactor,
                                    int numWarmupBlocks, int numMeasureBlocks,
                                    int workerCount = -1,
                                    bool everyBlockToPool = false,
                                    int firstActiveTrack = 0,
                                    bool instrumentTracks = false,
                                    bool keyedPairs = false);

    struct PerfRow
    {
        std::string section, label;
        double sampleRate = 0.0;
        int blockSize = 0;
        double medianUs = 0.0, p95Us = 0.0, p99Us = 0.0, maxUs = 0.0, minUs = 0.0, budgetUs = 0.0;
        int overruns = 0, blocks = 0, pooled = 0;
    };
    std::vector<PerfRow> perfRows;
    std::string perfSection;

    AudioEngine& engine;
    device::DeviceManager& deviceManager;
    Session& session;
};
} // namespace duskstudio
