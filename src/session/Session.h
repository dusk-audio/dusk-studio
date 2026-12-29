#pragma once

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include "AtomicSnapshot.h"
#include "ChannelDigitalEqState.h"
#include "CompParams.h"
#include "MidiEvents.h"
#include "MidiPlayback.h"
#include "MidiBindings.h"
#include "SessionLayout.h"
#include "StripSettings.h"
#include "TrackMove.h"
#include "MasteringPhaseParams.h"
#include "../dsp/StripGate.h"
#include "../engine/PluginDescriptor.h"
#include "../engine/StopBehavior.h"
#include "../engine/sfz/ManagedSfzLocator.h"

namespace duskstudio
{
// Console-style automation. Performance gestures in Write/Touch, replay
// in Read - no curve drawing UI (CLAUDE.md constraint #4). Values stored
// normalized 0..1; per-param normalize/denormalize bridges to natural
// range (dB / pan / 0|1).
enum class AutomationMode : int { Off = 0, Read = 1, Write = 2, Touch = 3 };

// EQ, Comp, HPF and bus assigns are deliberately NOT automatable per
// docs/DuskStudio.md - automation is for dynamics gestures, not tone shaping.
enum class AutomationParam : int
{
    FaderDb = 0,
    Pan,
    Mute,
    Solo,
    AuxSend1,
    AuxSend2,
    AuxSend3,
    AuxSend4,
    kCount
};

constexpr int kNumAutomationParams = (int) AutomationParam::kCount;

// Continuous params interp + RDP-thin; discrete (mute/solo) skip both -
// intermediate values break the binary semantic.
constexpr bool isContinuousParam (AutomationParam p) noexcept
{
    return p != AutomationParam::Mute && p != AutomationParam::Solo;
}

struct AutomationPoint
{
    std::int64_t timeSamples   = 0;
    float       value         = 0.0f;     // 0..1
    float       recordedAtBPM = 120.0f;

    bool operator== (const AutomationPoint& o) const noexcept
    {
        // Exact compares - these are value-identity checks, not tolerance compares, and
        // std::equal_to keeps -Wfloat-equal (a CI -Werror) quiet.
        const std::equal_to<float> same;
        return timeSamples == o.timeSamples
            && same (value, o.value)
            && same (recordedAtBPM, o.recordedAtBPM);
    }
    bool operator!= (const AutomationPoint& o) const noexcept { return ! (*this == o); }
};

// Points sorted by timeSamples; binary search at lookup. Backed by an
// AtomicSnapshot so the message thread can reshape the lane (add / drag /
// delete a breakpoint, undo, thin, load) while the audio thread reads it in
// Read/Touch mode without a data race. Every change publishes.
//
// Accessor discipline:
//   pointsForRead()      - audio thread, inside its SnapshotReadScope.
//   pointsConst()        - message-thread read.
//   publishPoints/mutate - every edit / load / thin path.
struct AutomationLane
{
    AtomicSnapshot<std::vector<AutomationPoint>> snapshot;
    // Up while a WRITE or TOUCH pass is recording into this lane and until
    // its splice is published (AutomationPassRecorder). The audio thread plays
    // the control's own value instead of the lane meanwhile.
    std::atomic<bool> passOpen { false };

    const std::vector<AutomationPoint>& pointsForRead() const noexcept { return *snapshot.read(); }
    const std::vector<AutomationPoint>& pointsConst()   const noexcept { return snapshot.current(); }

    void publishPoints (std::vector<AutomationPoint> pts)
    {
        snapshot.publish (std::make_unique<std::vector<AutomationPoint>> (std::move (pts)));
    }
    template <typename Fn>
    void mutatePoints (Fn&& fn) { snapshot.mutate (std::forward<Fn> (fn)); }
};

// Linear interp between bracketing points for continuous; step (hold
// previous) for discrete. Out-of-range holds the first / last value.
// Returns 0 on empty input - callers gate on points.empty() first.
float evaluateLane (const std::vector<AutomationPoint>& points, std::int64_t t,
                    AutomationParam param) noexcept;

float denormalizeAutomationValue (AutomationParam p, float v01) noexcept;
float normalizeAutomationValue   (AutomationParam p, float denormValue) noexcept;

// RDP thin in normalized 0..1 units (range-independent). 0.002 = 0.2%
// of vertical, the production default. No-op for discrete params.
// Synchronous - 10-min Write pass (~18k points) runs in < 1 ms.
void thinAutomationLane (std::vector<AutomationPoint>& points,
                            AutomationParam param,
                            double epsilon) noexcept;

class Session;
// Walks every lane (track / aux / master) and thins. UNSAFE concurrent
// with audio-thread lane reads; caller guarantees transport stopped +
// every automationMode == Off. Today utility-grade; future swap to
// AtomicSnapshot per lane would lift this.
void handleWritePassComplete (Session& s) noexcept;

// Retime every MidiRegion for a BPM change. Publish order to the audio
// thread is (1) per-track midiRegions republished, then (2)
// tempoBpm.store(release). Audio thread acquire-loads tempoBpm, so
// observing the new BPM implies new region positions are visible. The
// reverse window (new regions while BPM still old) is tens of ns
// between the two stores; spec requires transport stopped for BPM
// changes so the transient is accepted for 1.0.
//
// tempoLock=true  : timelineStart scales by old/new ratio,
//                   lengthInSamples re-derived from lengthInTicks.
//                   Musical position + duration preserved.
// tempoLock=false : sample positions stay, lengthInTicks re-derived
//                   from lengthInSamples. Region "floats" on the
//                   new grid (musical extent changes).
//
// Audio regions + markers are NOT retimed (no time-stretching per spec).
// Message-thread only. sampleRate <= 0 skips recompute (BPM still stores).
void applyTempoChange (Session& s, float newBpm, double sampleRate) noexcept;

// External hardware insert routing. Group changes together so the
// audio thread sees a consistent snapshot.
struct HardwareInsertRouting
{
    int outputChL      = -1;   // -1 = unassigned (SEND disabled)
    int outputChR      = -1;
    int inputChL       = -1;   // -1 = unassigned (RETURN silent)
    int inputChR       = -1;
    int latencySamples =  0;
    int format         =  0;   // 0 = Stereo, 1 = Mid/Side
};

// Slot is "plugin OR hardware insert", live mode chosen by atomic
// insertMode on the strip. Plain atomic loads on scalar knobs;
// AtomicSnapshot acquire on routing.
struct HardwareInsertParams
{
    // Session snapshot only. The live strip owns the crossfade and the requested mode.
    enum class Selection { Automatic, Hardware, Plugin, Empty };
    Selection savedSelection = Selection::Automatic;
    Selection selectionForSave (bool hardware, bool empty) const noexcept
    {
        if (hardware) return Selection::Hardware;
        if (empty && savedSelection == Selection::Empty) return Selection::Empty;
        if (enabled.load (std::memory_order_relaxed)) return empty ? Selection::Empty : Selection::Plugin;
        return Selection::Automatic;
    }
    std::atomic<bool>                     enabled { false };
    AtomicSnapshot<HardwareInsertRouting> routing;

    std::atomic<float> outputGainDb { 0.0f };   // SEND trim
    std::atomic<float> inputGainDb  { 0.0f };   // RETURN trim
    std::atomic<float> dryWet       { 1.0f };   // 0 = dry only, 1 = wet only

    // Ping handshake. UI sets pingPending; audio runs chirp + capture +
    // correlation, writes pingResult, clears pingPending. mutable so the
    // audio thread can update through a const ref.
    // -1 = correlation below threshold; -2 = capture stall; >=0 = lag.
    mutable std::atomic<bool> pingPending { false };
    mutable std::atomic<int>  pingResult  { -1 };
};

// Up to format 7 the channel HPF's and LPF's frequency was a dial position of
// the 4K EQ core. The migrator stores the Hz that position played and keeps
// the position here, because only the core's dial API plays it exactly: the
// filters' shapes differ slightly between its two APIs anywhere.
//
// A dial plays only while its filter's frequency and the strip's voicing are
// the ones it was converted under: a write that moves the frequency also
// clears it (ChannelStripParams::setEqFreq), and a voicing switch suspends it,
// so a knob never shows one frequency while the filter plays another. A
// suspended dial is kept, saved included, so switching back plays it again.
// Dial, frequency and voicing share one lock-free word, so a reader never
// pairs one write's dial with another's frequency.
class LegacyEqDial
{
public:
    // Store the frequency first: the release publishes it to a reader that
    // acquires this word.
    void set (float dial, float hz, bool black) noexcept
    {
        if (! (std::isfinite (dial) && dial > 0.0f)) { clear(); return; }
        word.store (((std::uint64_t) bitsOf (dial) << 32) | ((std::uint64_t) black << 63) | bitsOf (hz),
                    std::memory_order_release);
    }
    void clear() noexcept { word.store (0, std::memory_order_release); }

    // Acquires the word before loading freq, so a reader that sees a writer's
    // dial, or its clear, also sees the frequency the writer stored first.
    // Returns the dial kept for the frequency left in hz, with the voicing it
    // plays in, or 0 once the frequency has moved off it.
    float kept (const std::atomic<float>& freq, float& hz, bool& black) const noexcept
    {
        const auto w = word.load (std::memory_order_acquire);
        hz = freq.load (std::memory_order_relaxed);
        if (w == 0 || (std::uint32_t) w != bitsOf (hz)) return 0.0f;
        black = (w >> 63) != 0;
        float dial;
        const auto bits = (std::uint32_t) ((w >> 32) & 0x7fffffffu);
        std::memcpy (&dial, &bits, sizeof dial);
        return dial;
    }

    // The dial to drive the core with in voicing black, or 0 when the filter
    // follows the Hz left in hz.
    float dialFor (const std::atomic<float>& freq, bool black, float& hz) const noexcept
    {
        bool dialBlack = false;
        const float dial = kept (freq, hz, dialBlack);
        return dialBlack == black ? dial : 0.0f;
    }

    // The whole word, for a snapshot that restores the frequency and voicing
    // with it (clone track and its undo).
    std::uint64_t raw() const noexcept { return word.load (std::memory_order_acquire); }
    void setRaw (std::uint64_t w) noexcept { word.store (w, std::memory_order_release); }

private:
    static std::uint32_t bitsOf (float v) noexcept
    {
        std::uint32_t bits;
        std::memcpy (&bits, &v, sizeof bits);
        return bits;
    }

    static_assert (std::atomic<std::uint64_t>::is_always_lock_free, "the audio thread reads this word");
    std::atomic<std::uint64_t> word { 0 };
};

struct ChannelStripParams
{
    std::atomic<float> faderDb { 0.0f };   // -inf via -100 sentinel, +12 dB max
    std::atomic<float> pan     { 0.0f };   // -1..+1
    std::atomic<bool>  mute    { false };
    std::atomic<bool>  solo    { false };
    std::atomic<bool>  phaseInvert { false };
    // Insert (plugin or hardware) bypass - drives the insert crossfade
    // gate to dry. The plugin keeps processing so tails stay warm and
    // un-bypass is click-free.
    std::atomic<bool>  insertBypassed { false };

    // 0 = ungrouped; 1..N = group members. Drag deltas apply across
    // group; anchor values captured at drag-start preserve relative
    // offsets.
    std::atomic<int>   faderGroupId { 0 };

    // Bus assigns are EXCLUSIVE with the master send - see
    // ChannelStrip::processAndAccumulate for the routing (toMaster
    // gate by 1-maxBusG). Without this exclusivity the signal would
    // arrive at master twice (direct + via bus) and double by +3 dB.
    static constexpr int kNumBuses = 4;
    std::array<std::atomic<bool>, kNumBuses> busAssign {};

    // AUX sends feed the kNumAuxLanes aux strips' plugin chains.
    // kAuxSendOffDb is a sentinel: knob fully CCW, audio thread
    // short-circuits.
    static constexpr int   kNumAuxSends = 4;
    static constexpr float kAuxSendMinDb = -60.0f;
    static constexpr float kAuxSendMaxDb =   6.0f;
    static constexpr float kAuxSendOffDb = -100.0f;
    // Whole AUX-send bypass used by the split AUX button. Individual send
    // levels remain untouched so re-engaging restores the prior mix.
    std::atomic<bool> auxSendsBypassed { false };
    std::array<std::atomic<float>, kNumAuxSends> auxSendDb {
        std::atomic<float>{ kAuxSendOffDb }, std::atomic<float>{ kAuxSendOffDb },
        std::atomic<float>{ kAuxSendOffDb }, std::atomic<float>{ kAuxSendOffDb }
    };
    std::array<std::atomic<bool>, kNumAuxSends> auxSendPreFader {};

    std::atomic<bool>  gateEnabled     { false };
    std::atomic<float> gateThresholdDb { StripGate::kDefaultThresholdDb };
    std::atomic<float> gateAttackMs    { StripGate::kDefaultAttackMs };
    std::atomic<float> gateReleaseMs   { StripGate::kDefaultReleaseMs };
    mutable std::atomic<float> meterGateInputPeak { 0.0f };

    // HPF + four shared bands + LPF. Digital plays frequency markings
    // directly in Hz. The E- and G-type modes use the
    // 4K console dial law.
    // A filter's frequency is the Hz it plays, its -3 dB point. A band's is
    // the console's frequency marking, the number 4K EQ 2's knob reads, which
    // the core plays through its measured dial law, as the plug-in does: the
    // frequency a band plays differs from its marking, and with the voicing.
    // Sessions before format 8 stored the core's dial position for the filters
    // too; migrateSession converts them to Hz and keeps the dial (hpfDial,
    // lpfDial), and a converted HPF may sit past its knob's top
    // (kHpfHeldMaxHz).
    std::atomic<bool>  hpfEnabled { false };
    std::atomic<float> hpfFreq    { 20.0f };
    std::atomic<bool>  lpfEnabled { false };
    std::atomic<float> lpfFreq    { 20000.0f };
    std::atomic<float> lfGainDb   { 0.0f };
    std::atomic<float> lfFreq     { kLfFreqDefault };
    std::atomic<bool>  eqLfBell   { false };
    std::atomic<float> lmGainDb   { 0.0f };
    std::atomic<float> lmFreq     { kLmFreqDefault };
    std::atomic<float> lmQ        { 0.7f };
    std::atomic<float> hmGainDb   { 0.0f };
    std::atomic<float> hmFreq     { kHmFreqDefault };
    std::atomic<float> hmQ        { 0.7f };
    std::atomic<float> hfGainDb   { 0.0f };
    std::atomic<float> hfFreq     { kHfFreqDefault };
    std::atomic<bool>  eqHfBell   { false };

    ChannelDigitalEqState digitalEq;

    // Keep the last analog voicing while Digital is selected so that a
    // legacy filter dial can resume in the voicing it was saved with.
    std::atomic<bool>  eqBlackMode { false };
    std::atomic<bool>  eqDigitalMode { false };
    // Auto-arms on first knob adjustment.
    std::atomic<bool>  eqEnabled   { false };
    // The strip has the settings the track is mixed with, and all it plays was
    // recorded with PRINT. That audio holds the console's colour, which the EQ
    // core adds with the EQ out too, so the core stands aside until the EQ is
    // switched in. Follows from the track (Track::sortSettings); not saved.
    std::atomic<bool>  printedTakesOnly { false };

    enum class EqMode { EType, GType, Digital };

    EqMode eqMode() const noexcept
    {
        if (eqDigitalMode.load (std::memory_order_acquire)) return EqMode::Digital;
        return eqBlackMode.load (std::memory_order_relaxed) ? EqMode::GType : EqMode::EType;
    }

    void setEqMode (EqMode mode) noexcept
    {
        if (mode != EqMode::Digital)
            eqBlackMode.store (mode == EqMode::GType, std::memory_order_relaxed);
        eqDigitalMode.store (mode == EqMode::Digital, std::memory_order_release);
    }

    // The frequencies above by index.
    enum class EqFreq : int { Hpf = 0, Lpf, Lf, Lm, Hm, Hf };
    static constexpr int kNumEqFreqs = 6;
    // The format-7 dial each filter may still play through (LegacyEqDial).
    LegacyEqDial hpfDial, lpfDial;

    std::atomic<float>& eqFreq (EqFreq f) noexcept
    {
        switch (f)
        {
            case EqFreq::Hpf: return hpfFreq;
            case EqFreq::Lpf: return lpfFreq;
            case EqFreq::Lf:  return lfFreq;
            case EqFreq::Lm:  return lmFreq;
            case EqFreq::Hm:  return hmFreq;
            case EqFreq::Hf:  break;
        }
        return hfFreq;
    }
    const std::atomic<float>& eqFreq (EqFreq f) const noexcept
    {
        return const_cast<ChannelStripParams*> (this)->eqFreq (f);
    }

    // Every write of a new band or filter frequency goes through here, and
    // drops the format-7 dial a filter played until now. Lock-free, for the
    // audio thread's MIDI and control-surface writers too.
    void setEqFreq (EqFreq f, float v) noexcept
    {
        eqFreq (f).store (v, std::memory_order_relaxed);
        if (f == EqFreq::Hpf) hpfDial.clear();
        else if (f == EqFreq::Lpf) lpfDial.clear();
    }

    // A move of a band's gain, Q or frequency engages the EQ, from its knob, a
    // MIDI binding or a control surface alike: while the EQ is off,
    // eqSnapshotFor holds every band flat, so the move would be silent. A
    // filter switches on above its OFF end and engages the EQ; turned to OFF
    // it switches off and leaves the EQ as it is. Resets, session loads and
    // undo store their values directly and engage nothing. The release pairs
    // with eqSnapshotFor's acquire, so the block that engages the EQ plays the
    // moved value. Lock-free, for the audio thread's writers too.
    void moveEqBand (std::atomic<float>& gainOrQ, float v) noexcept
    {
        gainOrQ.store (v, std::memory_order_relaxed);
        eqEnabled.store (true, std::memory_order_release);
    }

    // Returns whether the move engaged the EQ.
    bool moveEqFreq (EqFreq f, float v) noexcept
    {
        setEqFreq (f, v);
        bool engages = true;
        if (f == EqFreq::Hpf)
        {
            engages = v > kHpfOffHz + 0.5f;
            hpfEnabled.store (engages, std::memory_order_relaxed);
        }
        else if (f == EqFreq::Lpf)
        {
            engages = v < kLpfOffHz - 0.5f;
            lpfEnabled.store (engages, std::memory_order_relaxed);
        }
        if (engages) eqEnabled.store (true, std::memory_order_release);
        return engages;
    }

    // Comp: each mode (Opto / FET / VCA / Digital) keeps its own atomics and the
    // UI swaps visible controls.
    std::atomic<bool>  compEnabled    { false };
    std::atomic<int>   compMode       { 0 };       // 0=Opto, 1=FET, 2=VCA, 6=Digital
    // True once the user picks a mode - UI shows "COMP" otherwise so
    // first-time users see a clear "click here" affordance. DSP still
    // uses compMode regardless.
    std::atomic<bool>  compModePicked { false };

    // A move of a comp control engages the compressor, from the strip's knobs,
    // a MIDI binding or a control surface alike. A reset does not, as a
    // double-click on the threshold knob does not.
    void armComp() noexcept { compEnabled.store (true, std::memory_order_relaxed); }

    CompParams comp;

    // The track whose signal keys the compressor's detector (its external
    // sidechain), 0 to kNumTracks - 1, or kNoKeySource when it listens to its
    // own. The key is the source track after its insert, EQ and compressor,
    // before its fader, pan, mute and solo. Set it through
    // Session::setTrackKeySource, which refuses a loop.
    static constexpr int kNoKeySource = -1;
    std::atomic<int>  compKeySource { kNoKeySource };
    // Multi-Comp 2's SC Listen: the strip plays what the detector hears.
    std::atomic<bool> compKeyListen { false };

    // Engine writes liveFaderDb at the top of every block: Off mode
    // mirrors faderDb; Read mode carries lane value. ChannelStrip
    // reads liveFaderDb, not faderDb, so Off/Read hand-off lives in
    // the engine. UI's fader timer polls this for free motor-fader
    // animation in Read mode. mutable so const-ref writes work.
    mutable std::atomic<float> liveFaderDb { 0.0f };

    // True while the user has the fader grabbed (drag-start..end).
    // Touch mode: audio reads the lane normally; switches to manual
    // faderDb when faderTouched. On release the smoother's 20 ms
    // ramp glides back to lane value.
    std::atomic<bool> faderTouched { false };
    // The same for a control surface's touch-sensitive fader, which the
    // surface raises and lowers on its own: the fader is held while
    // either is up, so letting go of one leaves the other's hold.
    std::atomic<bool> surfaceFaderTouched { false };

    mutable std::atomic<float> livePan { 0.0f };
    std::atomic<bool> panTouched { false };

    mutable std::array<std::atomic<float>, kNumAuxSends> liveAuxSendDb {
        std::atomic<float>{ kAuxSendOffDb }, std::atomic<float>{ kAuxSendOffDb },
        std::atomic<float>{ kAuxSendOffDb }, std::atomic<float>{ kAuxSendOffDb }
    };
    std::array<std::atomic<bool>, kNumAuxSends> auxSendTouched {};

    // Discrete - no touched flag (clicks are instantaneous). Touch
    // mode = read lane, any click writes a transition. Session::
    // anyTrackSoloed scans liveSolo so automated solos trigger the
    // global SIP-mute.
    mutable std::atomic<bool> liveMute { false };
    mutable std::atomic<bool> liveSolo { false };

    static constexpr float kFaderMinDb       = -100.0f;
    static constexpr float kFaderMaxDb       =  12.0f;
    static constexpr float kFaderInfThreshDb = -90.0f;  // below this = hard mute

    // The filters' measured shape does not change along the dial, so the core
    // plays these ranges in Hz with the calibrated slope, past the ends of its
    // tables too (Brown's HPF table stops at 282 Hz, both LPF tables start
    // near 3.2 kHz). Each range's off end is the knob's OFF position.
    static constexpr float kHpfMinHz   = 20.0f;
    static constexpr float kHpfMaxHz   = 300.0f;
    static constexpr float kHpfOffHz   = 20.0f;
    static constexpr float kLpfMinHz   = 3000.0f;
    static constexpr float kLpfMaxHz   = 20000.0f;
    static constexpr float kLpfOffHz   = 20000.0f;
    // A band's markings run between the ends of the core's measured table,
    // which are 4K EQ 2's parameter ranges; the dial law plays flat past them.
    // Its default is the plug-in's, the marking straight up.
    static constexpr float kLfFreqMin  = 30.0f,   kLfFreqMax = 450.0f;
    static constexpr float kLmFreqMin  = 200.0f,  kLmFreqMax = 2500.0f;
    static constexpr float kHmFreqMin  = 600.0f,  kHmFreqMax = 7000.0f;
    static constexpr float kHfFreqMin  = 1500.0f, kHfFreqMax = 16000.0f;
    static constexpr float kLfFreqDefault = 200.0f,  kLmFreqDefault = 1000.0f;
    static constexpr float kHmFreqDefault = 3000.0f, kHfFreqDefault = 8000.0f;
    // What a stored HPF frequency may hold: the knob's range widened to take
    // every Hz a format-7 dial played, in either voicing, so a converted
    // session keeps its sound. A value past the knob sits on its end stop
    // until the knob moves. The LPF's knob range already covers its v7 reach;
    // its off end, like the HPF's, is where a filter that was on stops short.
    static constexpr float kHpfHeldMaxHz   = 320.0f;
    static constexpr float kBandGainMin = -15.0f, kBandGainMax = 15.0f;
    static constexpr float kBandQMin = 0.4f, kBandQMax = 4.0f;
};

struct TakeProvenance
{
    std::int64_t capturedAtMs = 0;
    int loopPassOrdinal = 0;
    bool partialPass = false;
    // Recorded with PRINT: the audio holds the channel's insert, gate, EQ and
    // compressor.
    bool printed = false;
    // The settings on the strip while it was recorded, printed or not.
    StripSettingsId stripSettings = 0;
};

static_assert (std::is_trivially_copyable<TakeProvenance>::value,
               "TakeProvenance must remain trivially copyable");

using TakeId = std::uint64_t;   // 0 = none

constexpr bool argbIsTransparent (std::uint32_t argb) noexcept { return (argb >> 24) == 0; }

// One complete recording pass on a track. Later recording never trims it;
// regions cut from it name it through AudioRegion::takeId.
struct AudioTake
{
    TakeId id = 0;
    std::string name;
    juce::File file;
    std::int64_t timelineStart   = 0;   // where sourceOffset sits on the timeline
    std::int64_t lengthInSamples = 0;
    std::int64_t sourceOffset    = 0;
    int numChannels = 1;
    TakeProvenance provenance;

    std::filesystem::path filePath() const { return std::filesystem::u8path (file.getFullPathName().toStdString()); }
};

// 480 PPQN matches every modern DAW + .mid convention; high enough
// that 64th-note triplets quantize exactly (480/24=20). BPM changes
// rebuild the sample mapping; tick positions on events stay stable.
constexpr int kMidiTicksPerQuarter = 480;

inline double samplesToTicksFractional (std::int64_t samples,
                                        double sampleRate,
                                        float bpm) noexcept
{
    if (sampleRate <= 0.0 || bpm <= 0.0f) return 0.0;
    return (double) samples * (double) bpm * (double) kMidiTicksPerQuarter
             / (sampleRate * 60.0);
}

inline std::int64_t samplesToTicks (std::int64_t samples,
                                   double sampleRate,
                                   float bpm) noexcept
{
    return (std::int64_t) std::llround (samplesToTicksFractional (samples, sampleRate, bpm));
}

inline std::int64_t ticksToSamples (std::int64_t ticks,
                                   double sampleRate,
                                   float bpm) noexcept
{
    if (sampleRate <= 0.0 || bpm <= 0.0f) return 0;
    return (std::int64_t) std::llround (
        (double) ticks * sampleRate * 60.0
            / ((double) bpm * (double) kMidiTicksPerQuarter));
}

// One tempo change: `bpm` takes effect at `timelineSamples` and holds until the
// next point (piecewise-constant tempo).
struct TempoPoint
{
    std::int64_t timelineSamples = 0;
    float       bpm             = 120.0f;
};

// Piecewise-constant tempo across the timeline. When it has points, sample<->tick
// conversions integrate across the segments, and the span before the first point
// takes the first point's tempo (segment 0 starts at the timeline origin no
// matter where the first point sits).
//
// An EMPTY map carries no tempo of its own - the session's constant tempoBpm is
// authoritative then, so callers check empty() and fall back to the
// duskstudio::samplesToTicks/ticksToSamples free functions with Session::tempoBpm.
// That keeps tempoBpm the single source of truth for constant tempo (the map
// only ever holds genuine tempo changes).
//
// Message-thread state for now; the audio thread still reads Session::tempoBpm.
// A lock-free published snapshot for the RT MIDI scheduler arrives in a later
// phase - until then nothing on the audio path reads this.
class TempoMap
{
public:
    static constexpr float kMinBpm = 30.0f;
    static constexpr float kMaxBpm = 300.0f;
    static float clampBpm (float b) noexcept
    {
        return std::isfinite (b) ? std::clamp (b, kMinBpm, kMaxBpm) : 120.0f;
    }

    // Replace the points. Input need not be sorted; this sorts by sample, clamps
    // each bpm to [kMinBpm, kMaxBpm], and drops points colliding on the same
    // sample (last wins). Positions are preserved.
    void setPoints (std::vector<TempoPoint> pts)
    {
        // Stable so equal-sample points keep their input order - the
        // collision loop below is "last wins", which only means "last in the
        // caller's order" if equal keys aren't reshuffled.
        std::stable_sort (pts.begin(), pts.end(),
                   [] (const TempoPoint& a, const TempoPoint& b)
                   { return a.timelineSamples < b.timelineSamples; });
        points_.clear();
        for (auto& p : pts)
        {
            p.bpm = clampBpm (p.bpm);
            p.timelineSamples = std::max ((std::int64_t) 0, p.timelineSamples);
            if (! points_.empty() && points_.back().timelineSamples == p.timelineSamples)
                points_.back() = p;                 // collision: last wins
            else
                points_.push_back (p);
        }
    }

    void clear() noexcept { points_.clear(); }
    bool empty() const noexcept { return points_.empty(); }
    const std::vector<TempoPoint>& points() const noexcept { return points_; }

    // Valid only when !empty() (returns 120 as a harmless default otherwise).
    float bpmAt (std::int64_t sample) const noexcept
    {
        if (points_.empty()) return 120.0f;
        float bpm = points_.front().bpm;
        for (const auto& p : points_)
        {
            if (p.timelineSamples <= sample) bpm = p.bpm;
            else break;
        }
        return bpm;
    }

    // Valid only when !empty(); returns 0 otherwise (use the constant path).
    double samplesToTicksFractional (std::int64_t sample, double sr) const noexcept
    {
        if (sr <= 0.0 || sample <= 0 || points_.empty()) return 0.0;

        const double k = (double) kMidiTicksPerQuarter / (sr * 60.0);
        double ticks = 0.0;
        for (size_t i = 0; i < points_.size(); ++i)
        {
            const std::int64_t segStart = (i == 0) ? (std::int64_t) 0 : points_[i].timelineSamples;
            if (sample <= segStart) break;
            const std::int64_t segEnd = (i + 1 < points_.size())
                                         ? points_[i + 1].timelineSamples
                                         : std::numeric_limits<std::int64_t>::max();
            const std::int64_t upTo = std::min (sample, segEnd);
            ticks += (double) (upTo - segStart) * (double) points_[i].bpm * k;
        }
        return ticks;
    }

    std::int64_t samplesToTicks (std::int64_t sample, double sr) const noexcept
    {
        return (std::int64_t) std::llround (samplesToTicksFractional (sample, sr));
    }

    std::int64_t ticksToSamples (std::int64_t ticks, double sr) const noexcept
    {
        if (sr <= 0.0 || ticks <= 0 || points_.empty()) return 0;

        const double invK = (sr * 60.0) / (double) kMidiTicksPerQuarter;   // ticks->samples per bpm
        double remTicks = (double) ticks;
        for (size_t i = 0; i < points_.size(); ++i)
        {
            const std::int64_t segStart = (i == 0) ? (std::int64_t) 0 : points_[i].timelineSamples;
            const bool last = (i + 1 >= points_.size());
            if (! last)
            {
                const std::int64_t segLen = points_[i + 1].timelineSamples - segStart;
                const double segTicks = (double) segLen * (double) points_[i].bpm
                                            / invK;   // ticks the segment holds
                if (remTicks <= segTicks)
                    return segStart + (std::int64_t) std::llround (remTicks * invK / (double) points_[i].bpm);
                remTicks -= segTicks;
            }
            else
            {
                return segStart + (std::int64_t) std::llround (remTicks * invK / (double) points_[i].bpm);
            }
        }
        return 0;
    }

    // Where a stretch of `quarterNotes` that ends at `sample` begins. The first
    // tempo runs on before the timeline origin. Valid only when !empty().
    std::int64_t quarterNotesBefore (std::int64_t sample, double quarterNotes, double sr) const noexcept
    {
        for (size_t i = points_.size(); i-- > 0;)
        {
            const bool first = i == 0;
            const std::int64_t segStart = points_[i].timelineSamples;
            if (! first && segStart >= sample) continue;

            const double perQuarter = sr * 60.0 / (double) points_[i].bpm;
            const double held = (double) (sample - segStart) / perQuarter;
            if (first || quarterNotes <= held)
                return sample - (std::int64_t) (perQuarter * quarterNotes);
            quarterNotes -= held;
            sample = segStart;
        }
        return sample;
    }

private:
    std::vector<TempoPoint> points_;
};

enum class TimeDisplayMode : int { Bars = 0, Time = 1 };

// Ardour-style. Stretch is deliberately absent - docs/DuskStudio.md forbids
// time-stretching.
enum class EditMode : int
{
    Grab  = 0,   // default: click = cursor, body drag = move region
    Range = 1,   // body drag = time-range selection
    Cut   = 2,   // single click on body = split at cursor
    Grid  = 3,   // ruler click adds/edits tempo-map event
    Draw  = 4    // MIDI pencil / audio gain breakpoints
};

// Two orthogonal controls: session.snapToGrid (on/off) and
// session.snapResolution (grid size). SnapHelpers no-op when off
// regardless of resolution. Triplets are ×2/3 of the base, dotted ×3/2.
// Non-musical modes (Timecode/MinSec/CDFrames) ignore tempo.
enum class SnapResolution : int
{
    Bar              =  0,
    Half             =  1,
    Quarter          =  2,
    Eighth           =  3,
    Sixteenth        =  4,
    ThirtySecond     =  5,
    SixtyFourth      =  6,
    OneTwentyEighth  =  7,
    HalfTriplet      =  8,
    QuarterTriplet   =  9,
    EighthTriplet    = 10,
    SixteenthTriplet = 11,
    ThirtySecondTrip = 12,
    HalfDotted       = 13,
    QuarterDotted    = 14,
    EighthDotted     = 15,
    SixteenthDotted  = 16,
    Timecode         = 17,
    MinSec           = 18,
    CDFrames         = 19
};

inline std::string formatBarBeatTick (int bar, int beat, int tick)
{
    auto ticks = std::to_string (tick);
    if (ticks.size() < 3)
        ticks.insert (0, 3 - ticks.size(), '0');
    return std::to_string (bar) + "." + std::to_string (beat) + "." + ticks;
}

// Every surface displaying a position routes through this so flipping
// Session::timeDisplayMode swaps the whole app atomically.
inline std::string formatSamplePosition (std::int64_t samples,
                                         double sampleRate,
                                         float bpm,
                                         int beatsPerBar,
                                         TimeDisplayMode mode) noexcept
{
    if (samples < 0) samples = 0;
    if (mode == TimeDisplayMode::Time)
    {
        if (sampleRate <= 0.0) return "00:00.000";
        const double totalSec = (double) samples / sampleRate;
        const int mins   = (int) (totalSec / 60.0);
        const int secs   = (int) totalSec % 60;
        const int millis = (int) std::round ((totalSec - std::floor (totalSec)) * 1000.0);
        char text[40];
        std::snprintf (text, sizeof (text), "%02d:%02d.%03d", mins, secs, millis >= 1000 ? 999 : millis);
        return text;
    }
    if (sampleRate <= 0.0 || bpm <= 0.0f || beatsPerBar <= 0)
        return "1.1.000";
    const double samplesPerBeat = sampleRate * 60.0 / (double) bpm;
    const double samplesPerBar  = samplesPerBeat * (double) beatsPerBar;
    const int bar  = (int) ((double) samples / samplesPerBar);
    const double remBar = (double) samples - (double) bar * samplesPerBar;
    const int beat = (int) (remBar / samplesPerBeat);
    const double remBeat = remBar - (double) beat * samplesPerBeat;
    const int tick = (int) (remBeat * (double) kMidiTicksPerQuarter / samplesPerBeat);
    return formatBarBeatTick (bar + 1, beat + 1, tick);
}

// Map-aware bar/beat/tick. With an empty map this delegates to the constant-
// tempo overload above (bit-identical output, so the common case never
// regresses); with a populated map it integrates ticks across the tempo
// segments so bar/beat stay correct after a tempo change. Time mode is tempo-
// independent and routes through the scalar path either way.
inline std::string formatSamplePosition (std::int64_t samples,
                                         double sampleRate,
                                         const TempoMap& tempoMap,
                                         float fallbackBpm,
                                         int beatsPerBar,
                                         TimeDisplayMode mode) noexcept
{
    if (tempoMap.empty() || mode == TimeDisplayMode::Time)
        return formatSamplePosition (samples, sampleRate, fallbackBpm, beatsPerBar, mode);

    if (samples < 0) samples = 0;
    if (sampleRate <= 0.0 || beatsPerBar <= 0)
        return "1.1.000";

    const std::int64_t ticks        = tempoMap.samplesToTicks (samples, sampleRate);
    const std::int64_t ticksPerBeat = kMidiTicksPerQuarter;
    const std::int64_t ticksPerBar  = ticksPerBeat * (std::int64_t) beatsPerBar;
    const int bar  = (int) (ticks / ticksPerBar);
    const int beat = (int) ((ticks % ticksPerBar) / ticksPerBeat);
    const int tick = (int) (ticks % ticksPerBeat);
    return formatBarBeatTick (bar + 1, beat + 1, tick);
}

struct MidiTakeRef
{
    std::int64_t           lengthInTicks = 0;
    std::vector<MidiNote> notes;
    std::vector<MidiCc>   ccs;
    TakeProvenance provenance;
};

struct MidiRegion
{
    std::int64_t timelineStart    = 0;
    std::int64_t lengthInSamples  = 0;   // cached at session tempo
    std::int64_t lengthInTicks    = 0;   // source of truth for musical length

    std::vector<MidiNote> notes;
    std::vector<MidiCc>   ccs;
    TakeProvenance provenance;

    // Front = next to surface on cycle.
    std::vector<MidiTakeRef> previousTakes;

    juce::Colour customColour;
    juce::String label;

    bool muted = false;
    bool locked = false;

    // tempoLock=true: musical position + length preserved across BPM
    // change (lengthInSamples re-derived from lengthInTicks).
    // tempoLock=false: sample positions preserved (region floats on
    // the new tempo grid).
    bool   tempoLock     = true;

    // Conversion anchor for tempo-locked retime.
    double recordedAtBPM = 120.0;
};

inline MidiRegionPlacement placementOf (const MidiRegion& region) noexcept
{
    return { region.timelineStart, region.lengthInSamples, region.lengthInTicks, region.muted, region.locked };
}

// A timeline for `regions`: each region's events copied out and sorted, unless
// `sameEvents` hands it the ones it already has. Message thread.
inline std::unique_ptr<MidiTimeline> buildMidiTimeline (const std::vector<MidiRegion>& regions,
                                                        const MidiTimeline* sameEvents = nullptr,
                                                        MidiCaptureStamp capture = {})
{
    auto timeline = std::make_unique<MidiTimeline>();
    timeline->capture = capture;
    timeline->playback.reserve (regions.size());
    timeline->placement.reserve (regions.size());
    for (std::size_t i = 0; i < regions.size(); ++i)
    {
        if (sameEvents != nullptr)
            timeline->playback.push_back (sameEvents->playback[i]);
        else
            timeline->playback.push_back (std::make_shared<const MidiPlaybackRegion> (
                buildMidiPlayback (regions[i].notes, regions[i].ccs)));
        timeline->placement.push_back (placementOf (regions[i]));
    }
    indexMidiTimeline (*timeline);
    return timeline;
}

// A track's MIDI regions, which only the message thread reads and writes, and
// the timeline the audio thread plays, built from them at each publish and
// published through an AtomicSnapshot.
class MidiRegionSnapshot
{
public:
    MidiRegionSnapshot()
        : regions (std::make_unique<std::vector<MidiRegion>>())
    {}

    // Audio thread, inside its SnapshotReadScope. Never null.
    const MidiTimeline* read() const noexcept { return timeline.read(); }

    const std::vector<MidiRegion>& current() const noexcept { return *regions; }

    // In-place edits. editedInPlace() afterwards makes a region's new position,
    // length or mute heard; a change to its notes or controllers is heard once
    // published. Adding or removing a region takes a publish.
    std::vector<MidiRegion>& currentMutable() noexcept { return *regions; }

    void publish (std::unique_ptr<std::vector<MidiRegion>> fresh, MidiCaptureStamp capture = {})
    {
        assert (fresh != nullptr && "MidiRegionSnapshot::publish requires a non-null value");
        if (fresh == nullptr) return;
        capture.include (timeline.current().capture);
        timeline.publish (buildMidiTimeline (*fresh, nullptr, capture));
        regions = std::move (fresh);
        editCount.fetch_add (1, std::memory_order_release);
    }

    std::uint64_t generation() const noexcept { return timeline.generation(); }

    // Publishes where the regions sit now, with the events they were published
    // with: no event is copied or sorted.
    void editedInPlace()
    {
        assert (timeline.current().size() == regions->size() && "an edit in place cannot add or remove a region");
        if (timeline.current().size() != regions->size()) return;
        timeline.publish (buildMidiTimeline (*regions, &timeline.current(), timeline.current().capture));
        editCount.fetch_add (1, std::memory_order_release);
    }

    // Counts every change the audio thread can hear, after the change. The
    // engine compares it from block to block: a changed timeline may no longer
    // end notes it started. Load it before read(), so what read() returns is
    // at least as new.
    std::uint32_t edits() const noexcept { return editCount.load (std::memory_order_acquire); }

    template <typename Fn>
    void mutate (Fn&& fn, MidiCaptureStamp capture = {})
    {
        auto fresh = std::make_unique<std::vector<MidiRegion>> (current());
        fn (*fresh);
        publish (std::move (fresh), capture);
    }

    // mutate() for an edit that moves, resizes or mutes regions and leaves
    // every region's notes and controllers as they are, as a tempo change does.
    template <typename Fn>
    void mutatePlacements (Fn&& fn)
    {
        fn (*regions);
        editedInPlace();
    }

    // A copy of `from` to land on another snapshot, made ahead of the landing:
    // the regions, and a timeline that shares from's events.
    struct Staged
    {
        std::unique_ptr<std::vector<MidiRegion>> regions;
        std::unique_ptr<MidiTimeline>            timeline;
    };

    static Staged stage (const MidiRegionSnapshot& from)
    {
        Staged staged;
        staged.regions = std::make_unique<std::vector<MidiRegion>> (from.current());
        const auto& published = from.timeline.current();
        assert (published.size() == staged.regions->size() && "stage() needs the regions as last published");
        staged.timeline = buildMidiTimeline (*staged.regions,
                                             published.size() == staged.regions->size() ? &published : nullptr,
                                             published.capture);
        return staged;
    }

    // Publishes a staged copy, copying and freeing nothing, for a caller
    // holding the audio off: the regions it replaces go back into `staged`,
    // and the timeline waits for reclaim(). A Staged lands once.
    void land (Staged& staged)
    {
        assert (staged.timeline != nullptr && staged.regions != nullptr && "a Staged lands once");
        if (staged.timeline == nullptr || staged.regions == nullptr) return;
        timeline.publishDeferred (std::move (staged.timeline));
        std::swap (regions, staged.regions);
        editCount.fetch_add (1, std::memory_order_release);
    }

    void reclaim() noexcept { timeline.reclaim(); }

private:
    std::unique_ptr<std::vector<MidiRegion>> regions;
    AtomicSnapshot<MidiTimeline>             timeline;
    std::atomic<std::uint32_t>               editCount { 0 };
};

inline MidiTakeRef makeMidiTakeRef (const MidiRegion& region)
{
    return { region.lengthInTicks, region.notes, region.ccs, region.provenance };
}

inline void applyMidiTakeRef (MidiRegion& region, const MidiTakeRef& take)
{
    region.lengthInTicks = take.lengthInTicks;
    region.notes = take.notes;
    region.ccs = take.ccs;
    region.provenance = take.provenance;
}

inline void swapMidiTakePayload (MidiRegion& region, MidiTakeRef& take)
{
    using std::swap;
    swap (region.lengthInTicks, take.lengthInTicks);
    swap (region.notes, take.notes);
    swap (region.ccs, take.ccs);
    swap (region.provenance, take.provenance);
}

// Forward brings the front of the take stack live and sends the displaced take
// to the back; backward is the mirror image, so the two directions step through
// the same ring. False when the region has no history.
inline bool cycleTake (MidiRegion& region, bool forward)
{
    auto& takes = region.previousTakes;
    if (takes.empty()) return false;
    if (forward)
    {
        auto chosen = std::move (takes.front());
        takes.erase (takes.begin());
        swapMidiTakePayload (region, chosen);
        takes.push_back (std::move (chosen));
    }
    else
    {
        auto chosen = std::move (takes.back());
        takes.pop_back();
        swapMidiTakePayload (region, chosen);
        takes.insert (takes.begin(), std::move (chosen));
    }
    return true;
}

// All shapes: shape(0)=0, shape(1)=1. EqualPower is constant-power for
// crossfades. RaisedCosine has zero slope at both endpoints - the right
// choice for very-short click-mask fades (punch in/out).
enum class FadeShape : int
{
    Linear      = 0,
    EqualPower  = 1,
    Sigmoid     = 2,
    Exp         = 3,
    Log         = 4,
    RaisedCosine = 5
};

// Used by PlaybackEngine for audio + the audio editor for envelope
// painting - keep in sync.
constexpr float kFadePi = 3.141592653589793238f;

inline float applyFadeShape (float t, FadeShape s) noexcept
{
    t = std::clamp (t, 0.0f, 1.0f);
    switch (s)
    {
        case FadeShape::Linear:      return t;
        case FadeShape::EqualPower:  return std::sin (t * kFadePi * 0.5f);
        case FadeShape::Sigmoid:     return t * t * (3.0f - 2.0f * t);
        case FadeShape::Exp:         return t * t;
        case FadeShape::Log:         return 1.0f - (1.0f - t) * (1.0f - t);
        case FadeShape::RaisedCosine:
            return 0.5f * (1.0f - std::cos (t * kFadePi));
    }
    return t;
}

struct AudioRegion
{
    juce::File file;
    std::int64_t timelineStart = 0;
    std::int64_t lengthInSamples = 0;
    std::int64_t sourceOffset = 0;
    int          numChannels    = 1;  // 1 = mono WAV, 2 = stereo WAV

    // Invariants enforced by RecordManager + defensive re-clamp in
    // PlaybackEngine::preparePlayback:
    //   fadeInSamples >= 0 && fadeOutSamples >= 0
    //   fadeInSamples + fadeOutSamples <= lengthInSamples
    // Second invariant prevents the ramps overlapping mid-region and
    // multiplying to a notch instead of a flat 1.0 hold.
    std::int64_t fadeInSamples  = 0;
    std::int64_t fadeOutSamples = 0;

    FadeShape fadeInShape  = FadeShape::Linear;
    FadeShape fadeOutShape = FadeShape::Linear;

    // Auto-fade set by the editor's auto-crossfade path (move-drag
    // produces overlap). Next move re-syncs to current overlap and
    // clears entirely when overlap is gone. Cleared by manual handle
    // drag / explicit shape pick / Reset fades - those promote the
    // fade to user-owned.
    bool fadeInAuto  = false;
    bool fadeOutAuto = false;

    // dB. Applied multiplicatively in PlaybackEngine BEFORE strip
    // processing so strip EQ/comp sees the user's chosen level.
    float gainDb = 0.0f;

    TakeProvenance provenance;

    // Default-constructed (transparent) = "use track colour".
    juce::Colour customColour;
    juce::String label;

    std::filesystem::path filePath() const { return std::filesystem::u8path (file.getFullPathName().toStdString()); }
    // File equality, which ignores case where the platform's filenames do.
    bool sameFile (const AudioRegion& other) const { return file == other.file; }
    std::string labelUtf8() const { return label.toStdString(); }
    void setLabelUtf8 (const std::string& utf8) { label = juce::String::fromUTF8 (utf8.c_str()); }
    std::uint32_t customArgb() const noexcept { return customColour.getARGB(); }
    void setCustomArgb (std::uint32_t argb) noexcept { customColour = juce::Colour (argb); }

    // Audio still on disk + other state (fades, gain, edits) preserved.
    // Takes effect on next preparePlayback (stop+play); painter dims
    // immediately.
    bool muted = false;

    // Rejects drag/resize/delete/split/nudge/gain ops. Doesn't affect
    // playback. Right-click menu toggles; painter shows lock badge.
    bool locked = false;

    // The take on the region's own track its audio came from.
    TakeId takeId = 0;

    // Set while the region plays a reversed render: the render, the span of the
    // file it reversed, and the take the region named then. Reversing the region
    // again plays that span forward instead of rendering the render in reverse.
    struct ReverseSource
    {
        decltype (AudioRegion::file) render;
        decltype (AudioRegion::file) file;
        std::int64_t sourceOffset = 0;
        std::int64_t lengthInSamples = 0;
        TakeId takeId = 0;
    };
    std::optional<ReverseSource> reversedFrom;
};

// Reversed audio's head is the original tail, so a reverse swaps the fades to keep
// each ramp on the same material.
inline void swapFadeEnds (AudioRegion& region)
{
    std::swap (region.fadeInSamples, region.fadeOutSamples);
    std::swap (region.fadeInShape, region.fadeOutShape);
    std::swap (region.fadeInAuto, region.fadeOutAuto);
}

// The region reversed back to the audio its render reversed, or nothing when it
// plays no render it remembers. Trims and splits since the reverse carry across:
// the render's sample s is sample length - 1 - s of the span it reversed.
inline std::optional<AudioRegion> forwardOfReversed (const AudioRegion& region)
{
    if (! region.reversedFrom || region.file != region.reversedFrom->render)
        return std::nullopt;
    const auto& from = *region.reversedFrom;
    const auto end = region.sourceOffset + region.lengthInSamples;
    if (region.sourceOffset < 0 || region.lengthInSamples <= 0 || end > from.lengthInSamples)
        return std::nullopt;
    auto forward = region;
    forward.file = from.file;
    forward.sourceOffset = from.sourceOffset + (from.lengthInSamples - end);
    forward.takeId = from.takeId;
    forward.reversedFrom.reset();
    swapFadeEnds (forward);
    return forward;
}

struct Track
{
    // Mono   : 1 audio in -> mono WAV -> mono playback
    // Stereo : L+R inputs -> 2-ch WAV -> stereo playback
    // Midi   : MIDI in -> .mid -> drives the strip's hosted plugin
    enum class Mode : int { Mono = 0, Stereo = 1, Midi = 2 };

    std::string name;          // UTF-8
    std::uint32_t colour = 0;  // 0xAARRGGBB
    // A track never named carries its slot's number, empty reading the same.
    static std::string defaultName (int slot) { return std::to_string (slot + 1); }
    bool hasDefaultName (int slot) const;
    ChannelStripParams strip;

    HardwareInsertParams hardwareInsert;

    std::atomic<int> mode { (int) Mode::Mono };

    std::atomic<bool> recordArmed { false };
    // OFF by default - live input NEVER passes through to master
    // without explicit opt-in (feedback / hearing safety).
    std::atomic<bool> inputMonitor { false };
    // Recorded WAV captures post-EQ/post-comp signal. Off so the user
    // can re-EQ/re-comp at mix time.
    std::atomic<bool> printEffects { false };
    // Names the settings on the strip, given the first time a recording needs
    // it. Turning a knob keeps it. Message thread only.
    StripSettingsId stripSettingsId = 0;
    // A track that plays nothing but takes recorded with PRINT has two sets of
    // settings: the ones it records with, which those takes hold, and the ones
    // it is mixed with. The set that is not on the strip waits here, under its
    // own id. A track with one set has none. Message thread only.
    std::optional<StripSettings> settingsAside;
    // Which of the two is on the strip. Message thread only.
    bool recordingSettingsOnStrip = false;
    // The strip is set up to record with PRINT, so nothing the track plays goes
    // through it. Not saved. Message thread only.
    bool takesAroundStrip = false;

    // The take was recorded with PRINT through the settings on the strip now,
    // so its audio already holds what the strip would do to it.
    bool printedThroughStrip (const TakeProvenance& take) const noexcept
    {
        return take.printed && take.stripSettings != 0 && take.stripSettings == stripSettingsId;
    }
    bool playsAroundStrip (const TakeProvenance& take) const noexcept
    {
        return takesAroundStrip || printedThroughStrip (take);
    }
    // The strip has one button for both. It reads PRINT where it can change what
    // is recorded next, on an audio track that is empty or has ARM lit, and
    // freezes or unfreezes the track everywhere else. Message thread only.
    bool printButtonFreezes() const noexcept;
    // ARM and PRINT are lit on an audio track that can record.
    bool armedToPrint() const noexcept;
    // Names the settings the track records with, giving them an id if nothing
    // has asked for it yet. Message thread only.
    StripSettingsId recordingSettingsId();
    // Gives the track its second set once all it plays was printed through its
    // only one, clean, with the insert bypassed; and leaves it with the set it
    // records with once nothing was mixed and the takes that called for two are
    // gone. Returns whether the settings on the strip changed. Message thread.
    bool sortSettings();
    // On a track with two sets, puts the one it records with or the one it is
    // mixed with on the strip. Returns whether that changed the strip. Message
    // thread.
    bool putSettingsOnStrip (bool recording);
    // Switches the insert in after the user picked one: in the settings on the
    // strip, and out in the ones aside, which were made without it. Message
    // thread.
    void engagePickedInsert() noexcept;
    // -2 = follow track index (default); -1 = no input; 0..N = device input.
    std::atomic<int>  inputSource { -2 };
    // R of stereo. -2 = inputSource + 1 (paired adjacent).
    std::atomic<int>  inputSourceR { -2 };
    std::atomic<int>  midiInputIndex { -1 };
    // Stable identifier so saved sessions resolve correctly after
    // USB-MIDI replug. Message thread only.
    std::string       midiInputIdentifier;

    // External MIDI out - drives a hardware synth/drum machine in
    // parallel with the loaded instrument plugin. Synth's audio
    // returns on a separate audio track.
    std::atomic<int>  midiOutputIndex { -1 };
    std::string       midiOutputIdentifier;
    // 0 = omni, 1..16 = filter to that channel only.
    std::atomic<int>  midiChannel    { 0 };

    // Audio thread sets true on MIDI route; UI timer poll + clear so a
    // continuous stream still flashes.
    mutable std::atomic<bool> midiActivity { false };

    // Mode flip preserves the off-mode vector (no implicit clear). A
    // "convert to MIDI" UX would explicitly clear them.
    // regions: written only at session load, audio reads via the
    // PlaybackEngine snapshot. midiRegions: written at load AND at
    // recording-stop, audio reads directly during MIDI playback -
    // wrapped in MidiRegionSnapshot for the lock-free swap.
    std::vector<AudioRegion>                regions;
    MidiRegionSnapshot                      midiRegions;

    // Oldest first. Message thread only.
    std::vector<AudioTake> takes;

    // Populated by AudioEngine::publishPluginStateForSave before save and
    // consumed by consumePluginStateAfterLoad.
    std::optional<PluginDescriptor> pluginDescriptor;
    juce::String pluginLegacyDescriptionXml;
    juce::String pluginStateBase64;

    // Native insert alternatives to the JUCE plugin above. An insert hosts at
    // most ONE of {JUCE plugin, native CLAP, native LV2, native VST3, native AU,
    // native multisample}: the non-empty native* identity names the host
    // (precedence CLAP > LV2 > VST3 > AU > multisample if several are somehow
    // set). Always present so builds without a given host round-trip its fields.
    std::string nativeClapPath;
    std::string nativeClapPluginId;   // which plugin inside the bundle; empty = first effect
    std::string nativeClapStateBase64;
    std::string nativeLv2Path;
    std::string nativeLv2PluginId;
    std::string nativeLv2StateBase64;
    // The directory under state/lv2 that holds this track's LV2 file state.
    // Empty means the slot's own trackNN; a moved track keeps the one it had,
    // so the files its state refers to stay where they are.
    std::string  lv2StateTag;
    std::string nativeVst3Path;
    std::string nativeVst3PluginId;
    std::string nativeVst3StateBase64;
    juce::String nativeAuIdentifier;
    std::string  nativeAuStateBase64;
    // Soundfont path (.sfz / .sf2) - the multisample rung has no plugin id.
    juce::String nativeMultisamplePath;
    std::string  nativeMultisampleStateBase64;
    std::optional<sfz::ManagedSfzLocator> nativeMultisampleLocator;
    // Built-in unit: the registry id is the whole identity, and the state blob
    // carries its parameter values.
    std::string builtinUnitId;
    std::string builtinStateBase64;

    // Track freeze (MIDI tracks): the instrument + pre-fader strip is rendered
    // to a WAV, the plugin is bypassed to free CPU, and playback reads the WAV
    // instead of synthesising. `frozen` gates the audio path; `frozenAudioPath`
    // is the rendered file (relative-portable, like region files); `frozenRegion`
    // is rebuilt from it on the message thread for the PlaybackEngine to read.
    std::atomic<bool> frozen { false };
    juce::String      frozenAudioPath;
    AudioRegion       frozenRegion;
    // The plugin-slot bypass state captured at freeze time, so unfreeze restores
    // the user's setting instead of force-clearing it (freeze always bypasses).
    std::atomic<bool> frozenPluginBypass { false };

    std::atomic<float> meterGrDb     { 0.0f };     // <= 0
    std::atomic<float> meterInputDb  { -100.0f };
    // Stereo R-input peak. -100 for mono/midi.
    std::atomic<float> meterInputRDb { -100.0f };
    // Post-fader / post-pan output peak (stereo). Recording-stage audio strips
    // switch to meterInput* while armed or input-monitoring; Mixing stays on
    // output unless IN explicitly retains its input-meter override.
    std::atomic<float> meterOutLDb   { -100.0f };
    std::atomic<float> meterOutRDb   { -100.0f };

    // int (not bool) - 4 states. Lock-free: UI relaxed-stores; audio
    // relaxed-loads. 3c-i wires Off + Read; Write/Touch reserved.
    std::atomic<int> automationMode { 0 };  // AutomationMode cast

    // Reader/writer partitioned by mode + touched flags, not container
    // atomicity. Audio reads when (mode==Read) || (mode==Touch && !touched).
    // Message writes when (playing && (mode==Write || (mode==Touch && touched))).
    // Predicates are mutually exclusive on (mode, touched).
    // Sync via release/acquire on automationMode and each *Touched flag.
    std::array<AutomationLane, kNumAutomationParams> automationLanes {};
};

// A track's contents copied out of its slot, for Session::stageTrackMove: the
// fields, and the value each of its snapshots will publish where it lands.
struct StagedTrack
{
    Track fields;
    MidiRegionSnapshot::Staged midiRegions;
    std::unique_ptr<HardwareInsertRouting> routing;
    std::array<std::unique_ptr<std::vector<AutomationPoint>>, kNumAutomationParams> lanes;
};

// Bus comp = Multi-Comp 2's Bus mode, a CompStage::Bus MultiCompStage.
struct BusParams
{
    std::atomic<float> faderDb { 0.0f };
    std::atomic<float> pan     { 0.0f };
    std::atomic<bool>  mute    { false };
    std::atomic<bool>  solo    { false };

    // Tone EQ (BusToneEq): LF shelf 300 Hz / MID bell 800 Hz Q 0.7 / HF shelf
    // 2 kHz, +/-9 dB, plus a 12 dB/oct highpass. The EQ's status light
    // bypasses the highpass with the bands.
    std::atomic<bool>  eqEnabled  { false };
    std::atomic<float> eqLfGainDb { 0.0f };  // -9..+9
    std::atomic<float> eqMidGainDb{ 0.0f };  // -9..+9
    std::atomic<float> eqHfGainDb { 0.0f };  // -9..+9

    // The knob's floor reads OFF and clears hpfEnabled, as on the channel strip.
    static constexpr float kHpfMinHz = 20.0f;
    static constexpr float kHpfMaxHz = 3000.0f;
    static constexpr float kHpfOffHz = 20.0f;
    std::atomic<bool>  hpfEnabled { false };
    std::atomic<float> hpfFreq    { kHpfOffHz };

    // The channel strip's rule (ChannelStripParams::moveEqBand): a band move
    // engages the EQ, and so does the highpass leaving OFF. The release pairs
    // with BusStrip's acquire.
    void moveEqGain (std::atomic<float>& gain, float db) noexcept
    {
        gain.store (db, std::memory_order_relaxed);
        eqEnabled.store (true, std::memory_order_release);
    }

    // Returns whether the move engaged the EQ.
    bool moveHpf (float hz) noexcept
    {
        const bool on = hz > kHpfOffHz + 0.5f;
        hpfFreq.store (hz, std::memory_order_relaxed);
        hpfEnabled.store (on, std::memory_order_relaxed);
        if (on) eqEnabled.store (true, std::memory_order_release);
        return on;
    }

    std::atomic<bool>  compEnabled   { false };

    CompParams comp;

    // A track that keys the bus compressor, as on a channel strip
    // (ChannelStripParams::compKeySource); buses key from tracks only.
    std::atomic<int>  compKeySource { ChannelStripParams::kNoKeySource };
    std::atomic<bool> compKeyListen { false };

    // Audio reads THESE (post-automation) so the Off/Read/Write/Touch
    // hand-off lives in the engine; BusStrip::updateGainTargets and the
    // engine's mute gate stay lane-agnostic. Only FaderDb / Pan / Mute are
    // meaningful for a bus (no aux sends; solo isn't automated). UI's timer
    // polls live* for motor-fader/pan animation in Read mode.
    mutable std::atomic<float> liveFaderDb { 0.0f };
    mutable std::atomic<float> livePan     { 0.0f };
    mutable std::atomic<bool>  liveMute    { false };

    // True while the user has the fader / pan grabbed (drag-start..end).
    std::atomic<bool> faderTouched { false };
    std::atomic<bool> panTouched   { false };

    // Same shape as ChannelStripParams for code reuse; only the FaderDb /
    // Pan / Mute lanes get populated. Sync via release/acquire on
    // automationMode and each *Touched flag (see the per-track block).
    std::atomic<int> automationMode { 0 };  // AutomationMode cast
    std::array<AutomationLane, kNumAutomationParams> automationLanes {};

    // dB = peak-of-block (LED). RMS = linear amplitude smoothed at
    // 300 ms tau (analog VU, matches TapeMachine's internal integrator).
    mutable std::atomic<float> meterPostBusLDb  { -100.0f };
    mutable std::atomic<float> meterPostBusRDb  { -100.0f };
    mutable std::atomic<float> meterPostBusRmsL { 0.0f };
    mutable std::atomic<float> meterPostBusRmsR { 0.0f };
    mutable std::atomic<float> meterGrDb        { 0.0f };
};

struct Bus
{
    std::string name;          // UTF-8
    std::uint32_t colour = 0;  // 0xAARRGGBB
    BusParams strip;
};

// Channels SEND TO via kNumAuxSends auxSendDb knobs (vs Bus which
// channels ROUTE INTO via busAssign). Hosts a plugin (typically
// reverb / delay).
struct AuxLaneParams
{
    // 1 slot - full plugin UI at comfortable size; doubling up halved
    // that budget and squeezed fixed-size editors.
    static constexpr int kMaxLanePlugins = 1;

    std::atomic<float> returnLevelDb { 0.0f };
    std::atomic<bool>  mute           { false };

    // Physical output routing for a cue / headphone mix. Encoded L*1000+R+1
    // (see dsp/OutputPairRouting.h); -1 = master-only (no hardware tap). The
    // tap is taken pre-return-fader/mute, so the hardware pair carries the full
    // processed aux mix while returnLevelDb / mute govern only the fold back
    // into the master bus.
    std::atomic<int> outputPair { -1 };

    // Audio reads THESE (not raw values) so Off/Read/Write/Touch
    // hand-off lives in the engine; AuxLaneStrip stays lane-agnostic.
    mutable std::atomic<float> liveReturnLevelDb { 0.0f };
    mutable std::atomic<bool>  liveMute          { false };

    std::atomic<bool> faderTouched { false };

    // Same shape as ChannelStripParams for code reuse, but only
    // FaderDb + Mute get populated - pan/solo/sends aren't aux concepts.
    std::atomic<int> automationMode { 0 };
    std::array<AutomationLane, kNumAutomationParams> automationLanes {};

    mutable std::atomic<float> meterPostL { -100.0f };
    mutable std::atomic<float> meterPostR { -100.0f };
};

// Message-thread only - audio thread doesn't read markers (only
// cares about playhead / loop / punch). Kept sorted by timelineSamples
// for ruler iteration + binary-search hit-testing.
struct Marker
{
    juce::String name;
    std::int64_t  timelineSamples = 0;
    juce::Colour colour;
};

struct AuxLane
{
    std::string name;          // UTF-8
    std::uint32_t colour = 0;  // 0xAARRGGBB
    AuxLaneParams params;

    // Per-slot plugin state.
    std::array<std::optional<PluginDescriptor>, AuxLaneParams::kMaxLanePlugins> pluginDescriptor;
    std::array<juce::String, AuxLaneParams::kMaxLanePlugins> pluginLegacyDescriptionXml;
    std::array<juce::String, AuxLaneParams::kMaxLanePlugins> pluginStateBase64;

    // Native host alternatives to the JUCE plugin above. A slot is JUCE /
    // native-CLAP / native-LV2 / native-VST3 / native-AU / built-in / hardware /
    // empty - at most one host per slot (precedence CLAP > LV2 > VST3 > AU >
    // built-in if several native identities are somehow set). Always present so
    // builds without a given host round-trip its fields untouched.
    std::array<juce::String, AuxLaneParams::kMaxLanePlugins> nativeClapPath;
    std::array<juce::String, AuxLaneParams::kMaxLanePlugins> nativeClapPluginId;
    std::array<std::string, AuxLaneParams::kMaxLanePlugins> nativeClapStateBase64;
    std::array<std::string, AuxLaneParams::kMaxLanePlugins> nativeLv2Path;
    std::array<std::string, AuxLaneParams::kMaxLanePlugins> nativeLv2PluginId;
    std::array<std::string, AuxLaneParams::kMaxLanePlugins> nativeLv2StateBase64;
    std::array<juce::String, AuxLaneParams::kMaxLanePlugins> nativeVst3Path;
    std::array<juce::String, AuxLaneParams::kMaxLanePlugins> nativeVst3PluginId;
    std::array<std::string, AuxLaneParams::kMaxLanePlugins> nativeVst3StateBase64;
    std::array<juce::String, AuxLaneParams::kMaxLanePlugins> nativeAuIdentifier;
    std::array<std::string, AuxLaneParams::kMaxLanePlugins> nativeAuStateBase64;
    std::array<std::string, AuxLaneParams::kMaxLanePlugins> builtinUnitId;
    std::array<std::string, AuxLaneParams::kMaxLanePlugins> builtinStateBase64;

    std::array<HardwareInsertParams, AuxLaneParams::kMaxLanePlugins> hardwareInserts;
};

// Master tape controls: every Tape Machine 2 parameter, in the plug-in's own
// ranges. Defaults mirror the plug-in's defaults so a session that predates the
// "tape" JSON object loads with the same character it had when the settings
// lived in the plugin state blob.
struct TapeParams
{
    std::atomic<int>   machine     { 0 };      // 0 Swiss, 1 American
    std::atomic<int>   speed       { 1 };      // 0 7.5, 1 15, 2 30, 3 3.75 IPS
    std::atomic<int>   type        { 0 };      // 0 456, 1 GP9, 2 900, 3 250
    std::atomic<int>   signalPath  { 0 };      // 0 Repro, 1 Sync, 2 Input, 3 Thru
    std::atomic<int>   eqStandard  { 0 };      // 0 NAB, 1 CCIR
    std::atomic<int>   calibration { 0 };      // 0..3 -> +3/+6/+7.5/+9 dB
    std::atomic<int>   headWidth   { 1 };      // 0 1/4", 1 1/2", 2 1" (American only)

    std::atomic<float> inputGainDb  { 0.0f };      // -12..+12; also sets tape drive
    std::atomic<float> bias         { 50.0f };     // 0..100 %, ignored while autoCal
    std::atomic<float> highpassHz   { 20.0f };     // 20..500
    std::atomic<float> lowpassHz    { 20000.0f };  // 3000..20000
    std::atomic<float> noiseAmount  { 0.0f };      // 0..100 %
    std::atomic<float> wow          { 7.0f };      // 0..100 %
    std::atomic<float> flutter      { 3.0f };      // 0..100 %
    std::atomic<float> outputGainDb { 0.0f };      // -12..+12, ignored while autoComp

    std::atomic<bool>  autoCal  { true };
    std::atomic<bool>  autoComp { true };
    std::atomic<bool>  noiseEnabled { false };

    // American front-panel switches; ignored on the Swiss deck.
    std::atomic<bool>  crosstalk    { true };
    std::atomic<bool>  wowFlutterOn { true };
    std::atomic<bool>  transformer  { true };

    // The Advanced page's repro-head EQ, -12..+12 dB.
    std::atomic<float> reproLfDb  { 0.0f };
    std::atomic<float> reproLmfDb { 0.0f };
    std::atomic<float> reproHmfDb { 0.0f };
    std::atomic<float> reproHfDb  { 0.0f };

    // Factory-preset calibration the plug-in hides from its controls; its
    // presets set them, so a session must keep them to keep the preset.
    std::atomic<float> levelHmfTrimDb { 0.0f };    // -24..+24
    std::atomic<float> levelHfTrimDb  { 0.0f };    // -24..+24
    std::atomic<float> lowpassQ       { 0.707f };  // 0.5..2.5
    std::atomic<float> progHmfTrimDb  { 0.0f };    // -24..+24
    std::atomic<float> progHfTrimDb   { 0.0f };    // -24..+24
    std::atomic<float> reproSubBellDb { 0.0f };    // -12..+12
    std::atomic<float> progLfTrimDb   { 0.0f };    // -24..+24
    std::atomic<float> playbackTrimDb    { 0.0f }; // -12..+12
    std::atomic<float> sustainPresenceDb { 0.0f }; // -24..+24
    std::atomic<float> sustainUpperMidDb { 0.0f }; // -24..+24
    std::atomic<float> sustainAirDb      { 0.0f }; // -24..+24
};

struct MasterBusParams
{
    std::atomic<float> faderDb     { 0.0f };

    // Physical output pair for the main mix, encoded L*1000+R+1 (see
    // dsp/OutputPairRouting.h). -1 = the default first pair (outputs 1-2); the
    // engine maps it there so the master is never silent.
    std::atomic<int>   outputPair  { -1 };

    // Zero the output bus. Cheaper than -inf fader because MasterBus
    // also skips the metering RMS smooth.
    std::atomic<bool>  mute        { false };

    // Collapse L+R to (L+R)*0.5 on both channels - mono compatibility
    // check via console monitor "Mono" button. Independent of stereo
    // width / pan; affects only the final stereo->mono fold.
    std::atomic<bool>  monoSum     { false };

    mutable std::atomic<float> liveFaderDb { 0.0f };
    // Held on screen, and on a control surface, as a channel strip's are.
    std::atomic<bool> faderTouched { false };
    std::atomic<bool> surfaceFaderTouched { false };

    // Spec lists only the master fader as automatable; lanes array
    // reuses the per-track shape for symmetry but only FaderDb is
    // meaningful.
    std::atomic<int> automationMode { 0 };
    std::array<AutomationLane, kNumAutomationParams> automationLanes {};

    // tapeHQ is dead legacy - oversampling is engine-wide now. Kept so old
    // sessions round-trip the field instead of losing it on save.
    std::atomic<bool>  tapeEnabled { false };
    std::atomic<bool>  tapeHQ      { false };

    TapeParams tape;

    // Pultec-style Tube EQ program section.
    std::atomic<bool>  eqEnabled       { false };
    std::atomic<float> eqLfBoost       { 0.0f };   // 0..10
    std::atomic<float> eqLfAtten       { 0.0f };   // 0..10 (LF cut shelf)
    std::atomic<float> eqLfFreq        { 60.0f };  // discrete: 20/30/60/100 Hz
    std::atomic<float> eqHfBoost       { 0.0f };
    std::atomic<float> eqHfBoostFreq   { 8000.0f }; // discrete: 3k/4k/5k/8k/10k/12k/16k
    std::atomic<float> eqHfBoostBandwidth { 0.5f }; // 0..10 Sharp->Broad (Q on boost peak)
    std::atomic<float> eqHfAtten       { 0.0f };   // 0..10 (HF cut shelf)
    std::atomic<float> eqHfAttenFreq   { 10000.0f }; // discrete: 5k/10k/20k Hz
    std::atomic<float> eqOutputGainDb  { 0.0f };

    // Keep the midrange stage out of sessions saved before it was exposed.
    std::atomic<bool>  eqMidEnabled   { false };
    std::atomic<bool>  eqMidIn        { true };
    std::atomic<float> eqMidLowFreq   { 500.0f };
    std::atomic<float> eqMidLowPeak   { 0.0f };
    std::atomic<float> eqMidDipFreq   { 700.0f };
    std::atomic<float> eqMidDip       { 0.0f };
    std::atomic<float> eqMidHighFreq  { 3000.0f };
    std::atomic<float> eqMidHighPeak  { 0.0f };

    std::atomic<bool>  compEnabled    { false };

    CompParams comp;

    mutable std::atomic<float> meterPostMasterLDb  { -100.0f };
    mutable std::atomic<float> meterPostMasterRDb  { -100.0f };
    mutable std::atomic<float> meterPostMasterRmsL { 0.0f };
    mutable std::atomic<float> meterPostMasterRmsR { 0.0f };
    mutable std::atomic<float> meterGrDb           { 0.0f };
};

// Independent of MasterBusParams so the user can dial different EQ /
// comp on the bounced mix vs live mix.
struct MasteringParams
{
    juce::File sourceFile;  // empty = no mix loaded

    // Band 0 = low shelf, 1-3 = peaking, 4 = high shelf. Defaults match
    // MasteringDigitalEq::prepare idle state.
    static constexpr int kNumEqBands = 5;
    std::atomic<bool>  eqEnabled       { false };
    std::atomic<float> eqBandFreq[kNumEqBands]  { 50.0f, 250.0f, 1000.0f, 4000.0f, 12000.0f };
    std::atomic<float> eqBandGainDb[kNumEqBands]{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
    std::atomic<float> eqBandQ[kNumEqBands]     { 0.7f, 1.0f, 1.0f, 1.0f, 0.7f };

    // Legacy Tube-EQ atoms - back-compat with sessions saved before
    // the digital-EQ swap. Not driven by the DSP any more.
    std::atomic<float> eqLfBoost       { 0.0f };
    std::atomic<float> eqHfBoost       { 0.0f };
    std::atomic<float> eqHfAtten       { 0.0f };
    std::atomic<float> eqTubeDrive     { 0.3f };
    std::atomic<float> eqOutputGainDb  { 0.0f };

    // The multiband compressor: its engage switch and Multi-Comp 2's
    // Multiband parameters.
    std::atomic<bool>  compEnabled    { false };
    CompParams comp;

    // -0.3 dB ceiling matches streaming-platform headroom.
    std::atomic<bool>  limiterEnabled  { true };
    std::atomic<float> limiterDriveDb  { 0.0f };
    std::atomic<float> limiterCeilingDb{ -0.3f };
    std::atomic<float> limiterReleaseMs{ 100.0f };
    // 0 Modern, 1 Transparent, 2 Punchy - shapes hold/release around the
    // release knob. Stereo link on = matched L/R gain (preserves the image);
    // off = independent per-channel limiting.
    std::atomic<int>   limiterMode       { 0 };
    std::atomic<bool>  limiterStereoLink { true };
    // Lookahead, ms. More lookahead = the gain finishes ramping further ahead
    // of the peak (cleaner transients) at the cost of more latency.
    std::atomic<float> limiterLookaheadMs { 2.0f };

    MasteringPhaseParams phase;

    mutable std::atomic<float> meterLimiterInputLDb { -100.0f };
    mutable std::atomic<float> meterLimiterInputRDb { -100.0f };
    mutable std::atomic<float> heldLimiterInputDb   { -100.0f };
    mutable std::atomic<float> heldLimiterOutputDb  { -100.0f };
    mutable std::atomic<float> heldLimiterReductionDb { 0.0f };

    void clearLimiterPeaks() const noexcept
    {
        heldLimiterInputDb.store (-100.0f, std::memory_order_relaxed);
        heldLimiterOutputDb.store (-100.0f, std::memory_order_relaxed);
        heldLimiterReductionDb.store (0.0f, std::memory_order_relaxed);
    }

    mutable std::atomic<float> meterPostMasterLDb  { -100.0f };
    mutable std::atomic<float> meterPostMasterRDb  { -100.0f };
    mutable std::atomic<float> meterPostMasterRmsL { 0.0f };
    mutable std::atomic<float> meterPostMasterRmsR { 0.0f };
    mutable std::atomic<float> meterCompGrDb     { 0.0f };
    mutable std::atomic<float> meterLimiterGrDb  { 0.0f };

    // dBTP = 4× oversampled per ITU BS.1770 Annex 2.
    mutable std::atomic<float> meterMomentaryLufs   { -100.0f };
    mutable std::atomic<float> meterShortTermLufs   { -100.0f };
    mutable std::atomic<float> meterIntegratedLufs  { -100.0f };
    mutable std::atomic<float> meterTruePeakDb      { -100.0f };

    // Drives I-LUFS / true-peak cell colour-coding in MasteringView.
    // 0 = Off (neutral). See kMasteringTargets for the preset table - it
    // static_asserts against this count, which is what the loader clamps to.
    static constexpr int kNumTargetPresets = 4;
    std::atomic<int> targetPresetIndex { 0 };
};

class Session
{
public:
    static constexpr int kNumTracks   = SessionLayout::kNumTracks;
    static constexpr int kNumBuses    = SessionLayout::kNumBuses;
    static constexpr int kNumAuxLanes = 4;
    static constexpr int kBankSize    = SessionLayout::kBankSize;
    static constexpr int kNumBanks    = SessionLayout::kNumBanks;

    Session();

    juce::File getSessionDirectory() const noexcept { return sessionDir; }
    juce::File getAudioDirectory()   const noexcept { return sessionDir.getChildFile ("audio"); }
    void setSessionDirectory (const juce::File& dir);

    // Stored paths of region / take files SessionSerializer::load could not
    // resolve (file gone, or session moved and the name isn't in audio/
    // either), and whether the mastering source is missing too; that one is
    // reported apart, since nothing plays silent for it. UI surfaces these
    // after load. Message thread only.
    std::vector<juce::String> missingAudioFilesAfterLoad;
    bool masteringSourceMissingAfterLoad = false;

    Track& track (int i) noexcept             { jassert (i >= 0 && i < kNumTracks);   return tracks[(size_t) i]; }
    const Track& track (int i) const noexcept { jassert (i >= 0 && i < kNumTracks);   return tracks[(size_t) i]; }

    Bus& bus (int i) noexcept              { jassert (i >= 0 && i < kNumBuses); return buses[(size_t) i]; }
    const Bus& bus (int i) const noexcept  { jassert (i >= 0 && i < kNumBuses); return buses[(size_t) i]; }

    AuxLane&       auxLane (int i)       noexcept { jassert (i >= 0 && i < kNumAuxLanes); return auxLanes[(size_t) i]; }
    const AuxLane& auxLane (int i) const noexcept { jassert (i >= 0 && i < kNumAuxLanes); return auxLanes[(size_t) i]; }

    // Markers kept sorted by timelineSamples. findMarkerNear returns
    // -1 outside tolerance. Message-thread only.
    std::vector<Marker>&       getMarkers()       noexcept { return markers; }
    const std::vector<Marker>& getMarkers() const noexcept { return markers; }
    int  addMarker     (std::int64_t timelineSamples, const juce::String& name = {});
    void removeMarker  (int index);
    void renameMarker  (int index, const juce::String& name);
    int  findMarkerNear (std::int64_t timelineSamples, std::int64_t toleranceSamples) const noexcept;

    // Counts the times the tracks' audio regions may have changed: a load, a
    // track move, a recording landing, a take comp, a DP import, and every
    // region edit's playback refresh, undo and redo included. A view that lays
    // the regions out compares it instead of walking them. A render's worker
    // rebuilds playback too, so any thread may count.
    std::uint64_t regionEditCount() const noexcept { return regionEdits.load (std::memory_order_relaxed); }
    void noteRegionsEdited() noexcept { regionEdits.fetch_add (1, std::memory_order_relaxed); }

    MasterBusParams& master() noexcept             { return masterParams; }
    const MasterBusParams& master() const noexcept { return masterParams; }

    MasteringParams&       mastering() noexcept       { return masteringParams; }
    const MasteringParams& mastering() const noexcept { return masteringParams; }

    // O(1) - counter-backed. Bulk write paths (SessionSerializer,
    // self-test) bypass the setters then call recomputeRtCounters.
    bool anyTrackSoloed() const noexcept;
    bool anyBusSoloed()   const noexcept;
    bool anyTrackArmed()  const noexcept;

    // Atomically toggle bool + adjust count. No-op when unchanged.
    // Message thread only.
    void setTrackSoloed (int trackIndex, bool soloed) noexcept;
    void setBusSoloed   (int busIndex,   bool soloed) noexcept;
    void setTrackArmed  (int trackIndex, bool armed)  noexcept;

    // Rebuild counters after a bulk path that wrote atoms directly.
    void recomputeRtCounters() noexcept;

    // Write a new fader dB to track `ti`. If the track belongs to a fader
    // group, shift every other member by the same dB delta so the group's
    // relative balance is preserved (DP-24 fader-group behaviour). RT-safe:
    // atomic loads/stores and a bounded loop only, no alloc/lock - callable
    // from the audio thread (MCU pitch-bend, MIDI-binding fader). The UI drag
    // path has its own gesture-anchored propagation and does NOT route here.
    void setTrackFaderGrouped (int ti, float newDb) noexcept;

    // Mirrored to/from Transport by publish/consume bookends. Plain
    // non-atomic - touched only on the message thread between bookends.
    std::int64_t savedLoopStart    = 0;
    std::int64_t savedLoopEnd      = 0;
    bool        savedLoopEnabled  = false;
    std::int64_t savedPunchIn      = 0;
    std::int64_t savedPunchOut     = 0;
    bool        savedPunchEnabled = false;

    // Two orthogonal fields: snapToGrid (master enable, SnapHelpers
    // no-op when false) + snapResolution (denomination). Toggling
    // master off and on preserves the denomination pick. Message
    // thread only.
    //
    // snapToGrid drives the TIMELINE / tape strip. The audio region editor and
    // the MIDI piano roll each carry their OWN snap-enable below so the three
    // surfaces snap independently. midiEditorSnap defaults on (the piano roll
    // historically always snapped); audioEditorSnap matches the timeline's
    // off-by-default. The piano roll picks its own resolution via its grid
    // combo; the audio editor shares snapResolution with the timeline.
    bool           snapToGrid      = false;
    SnapResolution snapResolution  = SnapResolution::Quarter;
    bool           audioEditorSnap = false;
    bool           midiEditorSnap  = true;

    // Persists across editor reopens. Message thread only.
    bool           pianoRollKeySnap = true;

    // TapeStrip / region-editor mouseDowns branch on this at the top.
    // Persisted in session.json transport block. Message thread only.
    EditMode editMode = EditMode::Grab;

    // 1 = native, 2 = 2× ox, 4 = 4× ox. Read by MasterBus + BusStrip in
    // prepare. Changing requires re-prepare. Atomic for future audio-
    // thread reads but today only message-thread prepare reads it.
    std::atomic<int> oversamplingFactor { 1 };

    // Canonical sample rate of the session's recorded/imported audio. WAVs
    // play 1:1 (no SRC in the playback path), so the device must run at this
    // rate for correct speed/pitch - the load path tries to switch the device
    // and warns when it can't. 0 = unset (pre-SR-aware session); adopted from
    // the device on load. Message thread only.
    double sessionSampleRate = 0.0;

    // tempoBpm = 0 disables beat-grid (metronome silent, snap falls
    // back to seconds). Atomics so audio picks up changes lock-free.
    std::atomic<float> tempoBpm          { 120.0f };
    std::atomic<int>   beatsPerBar       { 4 };
    std::atomic<int>   beatUnit          { 4 };
    // Piecewise tempo (Grid mode). Empty = constant tempoBpm. Message-thread
    // owned; consumers migrate onto it over the M2c phases.
    TempoMap           tempoMap;

    // Map-aware sample<->tick conversion: uses the tempo map when it has points,
    // otherwise the constant tempoBpm. Single entry point so consumers don't
    // each branch on tempoMap.empty(). Message-thread only until the RT-safe
    // published snapshot lands (the audio thread still uses tempoBpm directly).
    std::int64_t samplesToTicks (std::int64_t samples, double sr) const noexcept
    {
        return tempoMap.empty()
                 ? ::duskstudio::samplesToTicks (samples, sr, tempoBpm.load (std::memory_order_relaxed))
                 : tempoMap.samplesToTicks (samples, sr);
    }
    // Fractional ticks (no rounding) for sub-tick-smooth UI like the piano-roll
    // playhead - the integer path jumps in whole-tick steps (several pixels when
    // zoomed in), which reads as a glitchy line.
    double samplesToTicksFractional (std::int64_t samples, double sr) const noexcept
    {
        return tempoMap.empty()
                 ? ::duskstudio::samplesToTicksFractional (samples, sr, tempoBpm.load (std::memory_order_relaxed))
                 : tempoMap.samplesToTicksFractional (samples, sr);
    }
    std::int64_t ticksToSamples (std::int64_t ticks, double sr) const noexcept
    {
        return tempoMap.empty()
                 ? ::duskstudio::ticksToSamples (ticks, sr, tempoBpm.load (std::memory_order_relaxed))
                 : tempoMap.ticksToSamples (ticks, sr);
    }
    float bpmAt (std::int64_t sample) const noexcept
    {
        return tempoMap.empty()
                 ? tempoBpm.load (std::memory_order_relaxed)
                 : tempoMap.bpmAt (sample);
    }
    // `sample` itself when the beat grid is off.
    std::int64_t quarterNotesBefore (std::int64_t sample, double quarterNotes, double sr) const noexcept
    {
        if (! tempoMap.empty()) return tempoMap.quarterNotesBefore (sample, quarterNotes, sr);
        const auto bpm = (double) tempoBpm.load (std::memory_order_relaxed);
        return bpm > 0.0 ? sample - (std::int64_t) (sr * 60.0 / bpm * quarterNotes) : sample;
    }
    std::atomic<bool>  metronomeEnabled  { false };
    std::atomic<float> metronomeVolDb    { -12.0f };
    // metronomeOnlyDuringCountIn overrides clickWhileRecording for the
    // post-pre-roll portion. metronomePolyphonic: off by default to
    // match historical mono behaviour (long click bodies at high BPM
    // otherwise step on themselves).
    std::atomic<bool>  metronomeClickWhileRecording { true  };
    std::atomic<bool>  metronomeClickWhilePlaying   { false };
    std::atomic<bool>  metronomeOnlyDuringCountIn   { false };
    std::atomic<bool>  metronomePolyphonic          { false };

    // One mode for every position-display surface (transport clock,
    // TapeStrip ruler, region editors, status bar).
    std::atomic<int>   timeDisplayMode   { 0 };

    // Persisted across saves. New sessions default to Recording (0).
    // 0=Recording, 1=Mixing, 2=Aux, 3=Mastering.
    std::atomic<int>   uiStage           { 0 };

    // A StopBehavior value. Pushed from MainComponent at startup + whenever
    // the user changes the Settings dropdown. AudioEngine::pressStop reads
    // this on Stop.
    std::atomic<int>      stopBehavior              { (int) StopBehavior::ReturnToRollStart };
    // Last position the user clicked on the tape-strip ruler (samples).
    // -1 = never clicked / unknown - engine treats as PauseInPlace fall-
    // back when ReturnToLastClicked is selected.
    std::atomic<std::int64_t> lastClickedTimelineSample { -1 };

    // Shifts playhead back one bar so metronome ticks pre-roll before
    // capture. WAV's first sample still maps to playhead-at-Record-press.
    std::atomic<bool>  countInEnabled    { false };
    std::atomic<bool>  midiMergeEnabled  { false };

    // Timeline position the most recent record pass STARTED at; FFWD-
    // while-stopped jumps here. 0 = haven't recorded yet (first tap is
    // a no-op).
    std::atomic<std::int64_t> lastRecordPointSamples { 0 };

    // Auto-punch pre/post-roll. preRoll: existing material plays during
    // pre-roll; the audio callback's punch-window gate prevents
    // committing audio before punchIn. postRoll = 0 = stay rolling
    // indefinitely.
    std::atomic<float> preRollSeconds  { 0.0f };
    std::atomic<float> postRollSeconds { 0.0f };
    // Enable toggles, so a roll can be bypassed without losing its seconds
    // value. Effective roll = enabled ? seconds : 0.
    std::atomic<bool>  preRollEnabled  { true };
    std::atomic<bool>  postRollEnabled { true };

    // tuneTrackIndex = -1 disables; 0..15 selects. Audio writes Hz/level
    // per block; TunerOverlay's 30 Hz timer reads. Not persisted.
    std::atomic<int>   tuneTrackIndex { -1 };
    std::atomic<float> tuneLatestHz   { 0.0f };
    std::atomic<float> tuneLatestLevel { 0.0f };

    // Audio thread sets on Note On / clears on Note Off. SystemStatusBar
    // timer walks the array, builds a vector, runs ChordAnalyzer off-
    // thread. Per-note atomic (not packed word) keeps the update path
    // CAS-free.
    static constexpr int kNumMidiNotes = 128;
    std::array<std::atomic<bool>, kNumMidiNotes> heldMidiNotes {};

    // Lock-free swap via AtomicSnapshot. Audio sets pendingTransportAction
    // when a binding hits a transport target; TransportBar's 20 Hz timer
    // drains it (engine.play/stop/record aren't RT-safe).
    AtomicSnapshot<std::vector<MidiBinding>> midiBindings;
    std::atomic<int>         pendingTransportAction { (int) PendingTransportAction::None };
    std::atomic<int>         midiLearnPending       { -1 };

    // UI writes; audio reads to resolve bank-relative MIDI bindings
    // (TrackFaderBank etc.) -> absoluteTrack = activeBank*kBankSize + pos.
    std::atomic<int>         activeBank { 0 };
    std::atomic<std::int64_t> midiLearnCapture       { 0 };

    // Persisted as device identifier in JSON; engine resolves to index
    // on load + on every hot-plug rebuild. externalBpm: smoothed BPM
    // by MidiSyncReceiver. v1 is tempo-only - engine reads BPM but
    // ignores the rolling flag unless externalSyncChasesTransport.
    juce::String              syncSourceInputIdentifier;
    std::atomic<int>          syncSourceInputIdx      { -1 };
    mutable std::atomic<float> externalBpm            { 0.0f };
    mutable std::atomic<bool>  externalSyncRolling    { false };
    std::atomic<bool>          externalSyncFollowsTempo { true };
    std::atomic<bool>          externalSyncChasesTransport { false };

    // MIDI Clock OUT (master). v1 = single port; widen identifier to
    // comma-sep list for multi-port later.
    juce::String              syncOutputIdentifier;
    std::atomic<int>          syncOutputIdx        { -1 };
    std::atomic<bool>         syncOutputEmitClock  { false };

    // MTC slave-decoded state. Shares syncSourceInputIdx port with
    // Clock (QF + F8 multiplex). externalTimeCodeFrames has the
    // 2-frame QF transmission-delay compensation applied - matches
    // what the master's display reads RIGHT NOW.
    mutable std::atomic<std::int64_t> externalTimeCodeFrames    { 0 };
    mutable std::atomic<bool>        externalTimeCodeRolling   { false };
    mutable std::atomic<bool>        externalTimeCodeReversed  { false };
    mutable std::atomic<int>         externalTimeCodeFrameRate { 3 };  // 0=24, 1=25, 2=29.97DF, 3=30

    std::atomic<bool> externalTimeCodeChasesTransport { false };

    // -1 = nothing pending. Audio writes target sample; message-thread
    // timer drains, calls Transport::setPlayhead, stores -1.
    std::atomic<std::int64_t> pendingTransportPlayhead { -1 };

    // MTC master-emit. Reuses syncOutputIdx port (Clock + MTC mux).
    std::atomic<bool> syncOutputEmitTimeCode     { false };
    std::atomic<int>  syncOutputTimeCodeFrameRate { 3 };

    // Bank/select/assign are session-runtime, NOT persisted - a fresh
    // launch always starts on bank 0 / channel 0 / PAN so controller
    // LEDs match on-screen mixer reset state.
    struct McuSessionState
    {
        juce::String inputIdentifier;        // empty = off
        juce::String outputIdentifier;       // empty = off
        std::atomic<int> resolvedInputIdx  { -1 };
        std::atomic<int> resolvedOutputIdx { -1 };

        // 0 = PAN, 1..4 = SEND1..4, 5 = EQ, 6 = COMP. EQ/COMP target
        // selectedChannel; PAN/SEND target the 8 banked channels.
        std::atomic<int> assignMode      { 0 };

        // Which 8 of the 24 tracks the controller shows.
        std::atomic<int> bank            { 0 };

        // 0..15 - drives EQ/COMP encoder target + plugin-editor focus.
        std::atomic<int> selectedChannel { 0 };

        // REW / FFWD held-state (press = true, release = false). The
        // TransportBar timer turns a short press into a marker jump and a
        // hold into a 10x playhead scrub - same gesture as the on-screen
        // Rewind / Forward buttons.
        std::atomic<bool> rewHeld  { false };
        std::atomic<bool> ffwdHeld { false };

        // Rising-edge press counter, bumped on every press. A tap whose
        // press+release both land between two 20 Hz timer polls leaves
        // rewHeld/ffwdHeld false at both polls, so the timer would miss the
        // edge; it watches this counter to still fire the tap.
        std::atomic<std::uint32_t> rewPressCount  { 0 };
        std::atomic<std::uint32_t> ffwdPressCount { 0 };
    };
    McuSessionState mcu;

    // Unique across the session and never 0. The loader seeds it with the
    // highest id the file holds. Message thread only.
    TakeId allocateTakeId() noexcept                     { return ++lastTakeId; }
    void   seedTakeIdAllocator (TakeId highestInUse) noexcept { lastTakeId = highestInUse; }

    // A take played alone in place of its track's regions. Not saved; read
    // only by PlaybackEngine::preparePlayback. Message thread only.
    struct TakeAudition
    {
        int    trackIdx = -1;
        TakeId takeId   = 0;
    };
    TakeAudition takeAudition;

    // Compressor key sources. A strip's or bus's compressor is keyed from a
    // track (ChannelStripParams::compKeySource) or from its own input. A
    // strip may not key, directly or through other strips, from itself:
    // canKeyTrackFrom says whether the choice would make such a loop, and
    // setTrackKeySource refuses it, a source out of range or the track itself,
    // returning false with nothing changed. kNoKeySource is always accepted.
    // A bus takes any track. Message thread.
    bool canKeyTrackFrom (int trackIndex, int sourceTrack) const noexcept;
    bool setTrackKeySource (int trackIndex, int sourceTrack) noexcept;
    bool setBusKeySource (int busIndex, int sourceTrack) noexcept;
    // After a load: a source out of range, a track keyed from itself and every
    // strip on a loop fall back to their own input. Returns how many changed.
    int repairKeySources() noexcept;

    // -2 = follow track index, -1 = no input.
    int resolveInputForTrack (int trackIndex) const noexcept;
    // -1 in Mono / Midi mode (second channel meaningless).
    int resolveInputRForTrack (int trackIndex) const noexcept;

    // Puts every track where plan says, data and all, and returns false with
    // nothing changed unless plan maps the slots one to one. A moved track
    // whose input followed its track number takes the number it had as an
    // explicit input; one that lands on a slot refollow flags, with an input
    // naming that slot, follows again (the undo of a move that pinned it). A
    // moved track keeps the LV2 state directory it used. The gesture flags (a
    // fader, pan or send held down) and the MIDI activity blink are cleared,
    // not moved: they belong to the controls. Each snapshot of a moved track
    // publishes once. The solo and arm counters are the caller's to recompute.
    //
    // stageTrackMove copies the contents out and builds what each snapshot
    // will publish, and allocates; landTrackMove then refreshes the atomics
    // from the tracks, swaps values and publishes, copying nothing big and
    // freeing nothing, so AudioEngine::moveTracks runs it with the audio
    // callback held off. What it replaces goes with the stage, and what the
    // snapshots retire with reclaimTrackSnapshots(), both once the callback
    // runs again. A stage lands once. permuteTracks does all of it. Message
    // thread.
    struct StagedTrackMove
    {
        TrackMovePlan plan;
        TrackSlotMask refollow {};
        std::array<std::unique_ptr<StagedTrack>, kNumTracks> into;   // by slot, null where nothing moves
    };
    std::optional<StagedTrackMove> stageTrackMove (const TrackMovePlan& plan,
                                                   const TrackSlotMask& refollow = {}) const;
    void landTrackMove (StagedTrackMove& staged);
    void reclaimTrackSnapshots() noexcept;
    bool permuteTracks (const TrackMovePlan& plan, const TrackSlotMask& refollow = {});

    // The directory name under state/lv2 for track trackIndex's LV2 file state.
    std::string lv2StateTagFor (int trackIndex) const;
    static std::string defaultLv2StateTag (int trackIndex);
    // "track" and two digits.
    static bool isLv2StateTag (const std::string& tag) noexcept;
    // After a load: drops every kept tag that is malformed, names the track's
    // own slot, or would share a directory with another track.
    void repairLv2StateTags();

private:
    std::array<Track, kNumTracks> tracks;
    std::array<Bus, kNumBuses> buses;
    std::array<AuxLane, kNumAuxLanes> auxLanes;
    std::vector<Marker> markers;
    std::atomic<std::uint64_t> regionEdits { 0 };
    MasterBusParams masterParams;
    MasteringParams masteringParams;
    juce::File sessionDir;
    TakeId lastTakeId = 0;

    // Single relaxed load per callback instead of scanning all atoms.
    std::atomic<int> soloTrackCount { 0 };
    std::atomic<int> soloBusCount   { 0 };
    std::atomic<int> armedTrackCount { 0 };

public:
    // Capture channels the open device offers, published by AudioEngine when a
    // device starts or changes. Exactly zero means a device is open and offers
    // nothing to record from, which setTrackArmed refuses rather than letting
    // ARM light over a recording that writes no file and reports nothing.
    //
    // kCaptureWidthUnknown, the initial value, is deliberately distinct from
    // zero: before any device has started there is no evidence either way, and
    // refusing to arm then would block a headless or pre-device caller on a
    // question the engine has not answered yet.
    static constexpr int kCaptureWidthUnknown = -1;
    std::atomic<int> deviceCaptureChannels { kCaptureWidthUnknown };

    bool canArmAudioTracks() const noexcept
    {
        return deviceCaptureChannels.load (std::memory_order_relaxed) != 0;
    }

    // The input an audio track would record from that the open device does not
    // offer: the channel index when it is past the capture width, kNoInputSelected
    // when the track is set to None, or kInputAvailable when every channel the
    // track needs is there. A template routes each track to its own index, so on
    // a one-input device every track after the first asks for a channel that does
    // not exist; which input to use instead is the user's call, not ours. MIDI
    // tracks, and a device that has not reported its width yet, are available.
    static constexpr int kInputAvailable  = -1;
    static constexpr int kNoInputSelected = -2;
    int missingInputForTrack (int trackIndex) const noexcept;

    // Drops the arm on every audio track that can no longer record, for a device
    // change that takes its input away. Returns how many were disarmed so the
    // caller can decide whether to say anything. Message thread only.
    int disarmAudioTracksWithoutInput() noexcept;
};
} // namespace duskstudio
