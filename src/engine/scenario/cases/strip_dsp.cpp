#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../../session/Session.h"
#include "../../../dsp/OutputPairRouting.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <iterator>
#include <string>

namespace duskstudio::scenario
{
namespace
{
constexpr int kTrack = 0;
constexpr int kFrames = ScenarioContext::kBlockSize;
constexpr int kWarmBlocks = 60;
constexpr int kMeasureBlocks = 40;
constexpr double kTwoPi = 6.283185307179586;

struct Levels
{
    double left = 0.0, right = 0.0, aux = 0.0;
    std::array<float, kFrames> lastLeft {}, lastRight {};
};

double db (double level, double reference)
{
    return 20.0 * std::log10 (std::max (level, 1.0e-9) / std::max (reference, 1.0e-9));
}

// A steady tone into inputs 1 and 2 at the given amplitudes, warmed up and then
// measured: RMS at the master outputs and in one aux lane's return, lane 1's
// unless another is named.
Levels playTone (ScenarioContext& ctx, double hz, float ampL, float ampR, int auxLane = 0)
{
    auto& engine = ctx.engine();
    std::array<float, kFrames> inL {}, inR {}, outL {}, outR {}, auxL {}, auxR {};
    const float* inputs[] = { inL.data(), inR.data() };
    float* outputs[] = { outL.data(), outR.data() };
    engine.setAuxStemCapture (auxLane, auxL.data(), auxR.data());

    Levels levels;
    double phase = 0.0, sumL = 0.0, sumR = 0.0, sumAux = 0.0;
    const double step = kTwoPi * hz / ScenarioContext::kSampleRate;
    for (int block = 0; block < kWarmBlocks + kMeasureBlocks; ++block)
    {
        for (int i = 0; i < kFrames; ++i)
        {
            const auto s = (float) std::sin (phase);
            inL[(std::size_t) i] = ampL * s;
            inR[(std::size_t) i] = ampR * s;
            phase = std::fmod (phase + step, kTwoPi);
        }
        auxL.fill (0.0f);
        auxR.fill (0.0f);
        engine.audioDeviceIOCallback (inputs, 2, outputs, 2, kFrames, {});
        if (block < kWarmBlocks) continue;
        for (int i = 0; i < kFrames; ++i)
        {
            const auto k = (std::size_t) i;
            sumL += (double) outL[k] * outL[k];
            sumR += (double) outR[k] * outR[k];
            sumAux += (double) auxL[k] * auxL[k];
        }
    }
    engine.setAuxStemCapture (auxLane, nullptr, nullptr);

    const double n = (double) kMeasureBlocks * kFrames;
    levels.left = std::sqrt (sumL / n);
    levels.right = std::sqrt (sumR / n);
    levels.aux = std::sqrt (sumAux / n);
    levels.lastLeft = outL;
    levels.lastRight = outR;
    return levels;
}

// Track 1 hears its live input (mono from input 1, or stereo from inputs 1 and
// 2) with its DSP flat, and the master adds nothing of its own. Everything the
// cases here change on the track, its strip, bus 1 or the master is put back as
// it was when the case ends.
void liveInput (ScenarioContext& ctx, Track::Mode mode)
{
    auto& session = ctx.session();
    auto& track = session.track (kTrack);
    auto& strip = track.strip;
    auto& bus = session.bus (0).strip;
    auto& master = session.master();

    for (auto* value : { &track.mode, &track.inputSource, &track.inputSourceR, &strip.compMode })
        ctx.keep (*value);
    for (auto* value : { &track.inputMonitor, &strip.busAssign[0], &strip.auxSendsBypassed,
                         &strip.auxSendPreFader[0], &strip.eqEnabled, &strip.hpfEnabled,
                         &strip.lpfEnabled, &strip.phaseInvert, &strip.compEnabled, &bus.eqEnabled,
                         &bus.hpfEnabled, &master.monoSum, &master.eqEnabled, &master.compEnabled,
                         &master.tapeEnabled })
        ctx.keep (*value);
    for (auto* value : { &strip.faderDb, &strip.pan, &strip.auxSendDb[0], &strip.hpfFreq, &strip.lpfFreq,
                         &bus.eqLfGainDb, &bus.eqMidGainDb, &bus.eqHfGainDb, &bus.hpfFreq })
        ctx.keep (*value);
    for (const auto id : compStageParams (CompStage::Strip))
        ctx.keep (strip.comp.atom (id));

    track.mode.store ((int) mode);
    track.inputSource.store (-2);
    track.inputSourceR.store (-2);
    track.inputMonitor.store (true);
    master.eqEnabled.store (false);
    master.compEnabled.store (false);
    master.tapeEnabled.store (false);
    session.recomputeRtCounters();
    ctx.engine().prepareForSelfTest (ScenarioContext::kSampleRate, kFrames);
}

// ---------------------------------------------------------------- filters

// The HPF runs 20 to 300 Hz and the LPF 3 to 20 kHz; at 20 Hz and 20 kHz each
// is effectively off, and at the other end it cuts well into the band. Both
// sit in the EQ section, whose status light bypasses them with the bands.
ScenarioResult filterRanges (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Mono);
    auto& strip = ctx.session().track (kTrack).strip;
    strip.eqEnabled.store (true);

    const double lowRef = playTone (ctx, 60.0, 0.25f, 0.0f).left;
    strip.hpfEnabled.store (true);
    strip.setEqFreq (ChannelStripParams::EqFreq::Hpf, 20.0f);
    const double hpfOpen = db (playTone (ctx, 60.0, 0.25f, 0.0f).left, lowRef);
    strip.setEqFreq (ChannelStripParams::EqFreq::Hpf, 300.0f);
    const double hpfShut = db (playTone (ctx, 60.0, 0.25f, 0.0f).left, lowRef);
    strip.hpfEnabled.store (false);
    ctx.note ("60 Hz through the HPF: " + std::to_string (hpfOpen) + " dB at 20 Hz, "
              + std::to_string (hpfShut) + " dB at 300 Hz");
    ctx.expect (std::abs (hpfOpen) < 0.5, "the HPF at 20 Hz is not effectively off");
    ctx.expect (hpfShut < -12.0, "the HPF at 300 Hz does not cut 60 Hz");

    const double highRef = playTone (ctx, 10000.0, 0.25f, 0.0f).left;
    strip.lpfEnabled.store (true);
    strip.setEqFreq (ChannelStripParams::EqFreq::Lpf, 20000.0f);
    const double lpfOpen = db (playTone (ctx, 10000.0, 0.25f, 0.0f).left, highRef);
    strip.setEqFreq (ChannelStripParams::EqFreq::Lpf, 3000.0f);
    const double lpfShut = db (playTone (ctx, 10000.0, 0.25f, 0.0f).left, highRef);
    ctx.note ("10 kHz through the LPF: " + std::to_string (lpfOpen) + " dB at 20 kHz, "
              + std::to_string (lpfShut) + " dB at 3 kHz");
    ctx.expect (std::abs (lpfOpen) < 0.5, "the LPF at 20 kHz is not effectively off");
    ctx.expect (lpfShut < -12.0, "the LPF at 3 kHz does not cut 10 kHz");
    return ctx.verdict();
}

ScenarioResult gateBeforeEq (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Mono);
    auto& track = ctx.session().track (kTrack);
    auto& strip = track.strip;
    ctx.keep (strip.gateEnabled);
    ctx.keep (strip.meterGateInputPeak);
    for (auto* value : { &strip.gateThresholdDb, &strip.gateAttackMs, &strip.gateReleaseMs })
        ctx.keep (*value);

    strip.gateEnabled.store (false);
    strip.gateThresholdDb.store (-30.0f);
    strip.gateAttackMs.store (1.0f);
    strip.gateReleaseMs.store (20.0f);
    strip.eqEnabled.store (true);
    const double flat = playTone (ctx, 60.0, 0.05f, 0.0f).left;
    strip.hpfEnabled.store (true);
    strip.setEqFreq (ChannelStripParams::EqFreq::Hpf, 300.0f);
    const double filtered = playTone (ctx, 60.0, 0.05f, 0.0f).left;
    ctx.expect (std::abs (strip.meterGateInputPeak.load (std::memory_order_relaxed) - 0.05f) < 0.001f,
                "the bypassed gate meter did not show the input peak before EQ");
    const double quiet = playTone (ctx, 60.0, 0.008f, 0.0f).left;
    ctx.expect (quiet > 1e-5 && db (filtered, flat) < -12.0,
                "the HPF did not put the audible 60 Hz tone below the gate threshold");

    strip.gateEnabled.store (true);
    ctx.expect (playTone (ctx, 60.0, 0.008f, 0.0f).left < quiet * 0.01,
                "the mono gate passed a tone below threshold");
    ctx.expect (std::abs (strip.meterGateInputPeak.load (std::memory_order_relaxed) - 0.008f) < 0.001f,
                "the closed gate hid its input peak");
    ctx.expect (std::abs (db (playTone (ctx, 60.0, 0.05f, 0.0f).left, filtered)) < 0.5,
                "the mono gate did not open on the level before the HPF");

    track.mode.store (static_cast<int> (Track::Mode::Stereo));
    ctx.session().recomputeRtCounters();
    strip.eqEnabled.store (false);
    strip.gateEnabled.store (false);
    const auto linkedReference = playTone (ctx, 440.0, 0.008f, 0.08f);
    const auto quietStereo = playTone (ctx, 440.0, 0.008f, 0.008f);
    strip.gateEnabled.store (true);
    const auto silentStereo = playTone (ctx, 440.0, 0.008f, 0.008f);
    ctx.expect (quietStereo.left > 1e-4 && quietStereo.right > 1e-4
                    && silentStereo.left < quietStereo.left * 0.01 && silentStereo.right < quietStereo.right * 0.01,
                "the stereo gate did not close on both quiet inputs");
    const auto linked = playTone (ctx, 440.0, 0.008f, 0.08f);
    ctx.expect (linkedReference.left > 1e-4 && linkedReference.right > 1e-4
                    && std::abs (db (linked.left, linkedReference.left)) < 0.5
                    && std::abs (db (linked.right, linkedReference.right)) < 0.5,
                "the louder right channel did not open the gate for both channels");
    ctx.expect (std::abs (strip.meterGateInputPeak.load (std::memory_order_relaxed) - 0.08f) < 0.001f,
                "the stereo meter missed the louder input");
    (void) playTone (ctx, 440.0, 0.0f, 0.0f);
    ctx.expect (strip.meterGateInputPeak.load (std::memory_order_relaxed) < 1.0e-6f,
                "the gate meter kept its reading through silence");
    return ctx.verdict();
}

// ---------------------------------------------------------------- polarity

// The phase button turns the channel's signal upside down and changes nothing
// else.
ScenarioResult phaseInverts (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Mono);
    auto& strip = ctx.session().track (kTrack).strip;

    const auto straight = playTone (ctx, 440.0, 0.25f, 0.0f);
    strip.phaseInvert.store (true);
    const auto inverted = playTone (ctx, 440.0, 0.25f, 0.0f);

    float worst = 0.0f, peak = 0.0f;
    for (int i = 0; i < kFrames; ++i)
    {
        const auto k = (std::size_t) i;
        worst = std::max (worst, std::abs (straight.lastLeft[k] + inverted.lastLeft[k]));
        peak = std::max (peak, std::abs (straight.lastLeft[k]));
    }
    ctx.note ("peak " + std::to_string (peak) + ", largest sum of the two runs "
              + std::to_string (worst));
    ctx.expect (peak > 0.05f, "the channel was silent");
    ctx.expect (worst < 0.01f * peak, "phase invert did not mirror the signal sample for sample");
    return ctx.verdict();
}

// ---------------------------------------------------------------- stereo

// A stereo track pans by balance: hard left silences R, and never moves R's
// audio across into L the way re-summing would.
ScenarioResult stereoPanIsBalance (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Stereo);
    auto& strip = ctx.session().track (kTrack).strip;

    const auto centre = playTone (ctx, 440.0, 0.25f, 0.25f);
    strip.pan.store (-1.0f);
    const auto left = playTone (ctx, 440.0, 0.25f, 0.25f);
    const auto rightOnly = playTone (ctx, 440.0, 0.0f, 0.25f);
    ctx.note ("centre L/R " + std::to_string (centre.left) + "/" + std::to_string (centre.right)
              + ", hard left L/R " + std::to_string (left.left) + "/" + std::to_string (left.right)
              + ", R input only at hard left L " + std::to_string (rightOnly.left));
    ctx.expect (centre.left > 0.05 && centre.right > 0.05, "the stereo track was not heard on both sides");
    ctx.expect (db (left.right, centre.right) < -60.0, "hard left did not silence R");
    ctx.expect (db (rightOnly.left, centre.left) < -60.0, "hard left moved R's audio into L");
    return ctx.verdict();
}

// MONO sums the master to mono on both outputs.
ScenarioResult masterMonoSums (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Stereo);
    auto& master = ctx.session().master();

    const auto stereo = playTone (ctx, 440.0, 0.25f, 0.0f);
    master.monoSum.store (true);
    const auto mono = playTone (ctx, 440.0, 0.25f, 0.0f);
    ctx.note ("L-only input: stereo L/R " + std::to_string (stereo.left) + "/" + std::to_string (stereo.right)
              + ", mono L/R " + std::to_string (mono.left) + "/" + std::to_string (mono.right));
    ctx.expect (stereo.left > 0.05 && db (stereo.right, stereo.left) < -60.0,
                "a left-only input was not left-only with MONO off");
    ctx.expect (mono.left > 0.02 && std::abs (db (mono.left, mono.right)) < 0.1,
                "MONO did not put the same signal on both outputs");
    return ctx.verdict();
}

// ---------------------------------------------------------------- bus EQ

// The bus EQ's three bands - a 300 Hz low shelf, an 800 Hz bell and a 2 kHz
// high shelf - each go to +/-9 dB, and +/-9 dB is what they play: the bell at
// its centre, each shelf on its plateau. A shelf's own frequency is its
// half-way point, so there it reads 4.5 dB. The plateau tone, 37.5 Hz, fits a
// whole number of cycles in the measuring window, so its level reads true.
ScenarioResult busEqReachesNineDb (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Mono);
    auto& session = ctx.session();
    auto& strip = session.track (kTrack).strip;
    auto& bus = session.bus (0).strip;
    strip.busAssign[0].store (true);
    bus.eqEnabled.store (true);

    struct Band { const char* name; std::atomic<float>& gain; double hz; float db; double expected; };
    const Band bands[] = {
        { "LF", bus.eqLfGainDb, 37.5, 9.0f, 9.0 },
        { "LF", bus.eqLfGainDb, 300.0, 9.0f, 4.5 },
        { "MID", bus.eqMidGainDb, 800.0, -9.0f, -9.0 },
        { "MID", bus.eqMidGainDb, 800.0, 9.0f, 9.0 },
        { "HF", bus.eqHfGainDb, 2000.0, 9.0f, 4.5 },
        { "HF", bus.eqHfGainDb, 16000.0, 9.0f, 9.0 },
    };
    for (const auto& band : bands)
    {
        const double flat = playTone (ctx, band.hz, 0.1f, 0.0f).left;
        band.gain.store (band.db);
        const double shaped = db (playTone (ctx, band.hz, 0.1f, 0.0f).left, flat);
        band.gain.store (0.0f);
        ctx.note (std::string (band.name) + " at " + std::to_string (band.db) + " dB moves "
                  + std::to_string (band.hz) + " Hz by " + std::to_string (shaped) + " dB");
        ctx.expect (std::abs (shaped - band.expected) < 0.1,
                    std::string ("the bus ") + band.name + " band at " + std::to_string ((int) band.db)
                        + " dB did not play " + std::to_string (band.expected) + " dB at "
                        + std::to_string ((int) band.hz) + " Hz");
    }
    return ctx.verdict();
}

// The bus highpass is 3 dB down at its corner and 12 dB/oct below it, and
// leaves the passband alone. Its knob's floor is OFF, and the EQ's status
// light takes it out with the bands. The corner, 93.75 Hz, and the tones an
// octave and two below it fit whole cycles in the measuring window.
ScenarioResult busHpfCornerAndSlope (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Mono);
    auto& session = ctx.session();
    auto& strip = session.track (kTrack).strip;
    auto& bus = session.bus (0).strip;
    strip.busAssign[0].store (true);
    bus.eqEnabled.store (true);

    struct Point { double hz; double expected; };
    constexpr float corner = 93.75f;
    const Point points[] = { { corner / 4.0, -24.1 }, { corner / 2.0, -12.3 }, { corner, -3.01 },
                             { corner * 10.0, 0.0 } };
    std::array<double, std::size (points)> flat {};
    for (std::size_t i = 0; i < std::size (points); ++i)
        flat[i] = playTone (ctx, points[i].hz, 0.1f, 0.0f).left;

    bus.hpfEnabled.store (true);
    bus.hpfFreq.store (corner);
    for (std::size_t i = 0; i < std::size (points); ++i)
    {
        const double cut = db (playTone (ctx, points[i].hz, 0.1f, 0.0f).left, flat[i]);
        ctx.note ("highpass at 93.75 Hz: " + std::to_string (points[i].hz) + " Hz at "
                  + std::to_string (cut) + " dB");
        ctx.expect (std::abs (cut - points[i].expected) < 0.15,
                    "the bus highpass at 93.75 Hz did not put " + std::to_string (points[i].hz)
                        + " Hz at " + std::to_string (points[i].expected) + " dB");
    }

    bus.eqEnabled.store (false);
    const double bypassed = db (playTone (ctx, points[0].hz, 0.1f, 0.0f).left, flat[0]);
    bus.eqEnabled.store (true);
    bus.hpfEnabled.store (false);
    bus.hpfFreq.store (BusParams::kHpfOffHz);
    const double off = db (playTone (ctx, points[0].hz, 0.1f, 0.0f).left, flat[0]);
    ctx.note ("23.4 Hz with the EQ bypassed " + std::to_string (bypassed) + " dB, with the highpass off "
              + std::to_string (off) + " dB");
    ctx.expect (std::abs (bypassed) < 0.05, "bypassing the bus EQ left its highpass in");
    ctx.expect (std::abs (off) < 0.05, "the bus highpass at its OFF floor still cut the low end");
    return ctx.verdict();
}

// What a bus delays outlives its input. While bus 3's compressor holds the
// buses' stage on, buses 1 and 2 carry its latency as a plain delay. The
// track feeds both; bus 2 is played on through a reference bus that never
// sleeps, and bus 1, which does, has to keep running until its delay is out
// to sound the same.
ScenarioResult busDrainsAfterInputStops (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Stereo);
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& strip = session.track (kTrack).strip;
    ctx.keep (strip.busAssign[1]);
    ctx.keep (strip.mute);
    strip.mute.store (false);
    for (int bus = 0; bus < 2; ++bus)
    {
        auto& params = session.bus (bus).strip;
        ctx.keep (params.eqEnabled);
        ctx.keep (params.compEnabled);
        ctx.keep (params.mute);
        ctx.keep (params.faderDb);
        ctx.keep (params.pan);
        params.eqEnabled.store (false);
        params.compEnabled.store (false);
        params.mute.store (false);
        params.faderDb.store (0.0f);
        params.pan.store (0.0f);
        strip.busAssign[(std::size_t) bus].store (true);
    }
    auto& stageHolder = session.bus (2).strip;
    ctx.keep (stageHolder.compEnabled);
    stageHolder.compEnabled.store (true);
    auto& trackStrip = engine.getChannelStrip (kTrack);
    ctx.cleanup ([&engine, &trackStrip]
    {
        for (int bus = 0; bus < 2; ++bus) engine.setBusStemCapture (bus, nullptr, nullptr);
        trackStrip.setStemCapture (nullptr, nullptr);
        engine.prepareForSelfTest (ScenarioContext::kSampleRate, kFrames);
    });
    engine.prepareForSelfTest (ScenarioContext::kSampleRate, kFrames);
    trackStrip.prepare (ScenarioContext::kSampleRate, kFrames, 1);
    engine.getBusStrip (0).prepare (ScenarioContext::kSampleRate, kFrames);
    engine.getBusStrip (1).prepare (ScenarioContext::kSampleRate, kFrames);
    ctx.note ("bus stage latency " + std::to_string (engine.getBusCompLatencySamples()));
    if (! ctx.expect (engine.getBusCompLatencySamples() > 0,
                      "an engaged bus compressor did not hold the buses' latency on"))
        return ctx.verdict();

    BusParams referenceParams;
    BusStrip reference;
    reference.bind (referenceParams);
    reference.prepare (ScenarioContext::kSampleRate, kFrames);
    std::array<float, kFrames> input {}, outL {}, outR {}, trackL {}, trackR {};
    std::array<std::array<float, kFrames>, 2> busL {}, busR {};
    const float* inputs[] { input.data(), input.data() };
    float* outputs[] { outL.data(), outR.data() };
    for (int bus = 0; bus < 2; ++bus)
        engine.setBusStemCapture (bus, busL[(std::size_t) bus].data(), busR[(std::size_t) bus].data());
    trackStrip.setStemCapture (trackL.data(), trackR.data());
    float error = 0.0f, expectedTail = 0.0f, actualTail = 0.0f, mutedInputPeak = 0.0f;
    for (int block = 0; block < 100; ++block)
    {
        if (block == 61 || block == 81) strip.mute.store (true);
        if (block == 80) strip.mute.store (false);
        if (block == 81)
        {
            session.bus (0).strip.mute.store (true);
            reference.prepare (ScenarioContext::kSampleRate, kFrames);
        }
        if (block == 82) session.bus (0).strip.mute.store (false);
        input.fill (0.0f);
        if (block < 60) input.fill (0.01f);
        if (block == 60 || block == 80) input.back() = 0.5f;
        for (auto& channel : busL) channel.fill (0.0f);
        for (auto& channel : busR) channel.fill (0.0f);
        trackL.fill (0.0f);
        trackR.fill (0.0f);
        engine.audioDeviceIOCallback (inputs, 2, outputs, 2, kFrames, {});
        if (strip.mute.load())
            for (int sample = 0; sample < kFrames; ++sample)
            {
                const auto i = (std::size_t) sample;
                mutedInputPeak = std::max ({ mutedInputPeak, std::abs (trackL[i]), std::abs (trackR[i]) });
            }
        // Muted, bus 1 drops what its delay held; the reference is re-prepared
        // for the same.
        if (block == 81)
        {
            busL[1].fill (0.0f);
            busR[1].fill (0.0f);
        }
        else
            reference.processInPlace (busL[1].data(), busR[1].data(), kFrames);
        if (block < 60) continue;
        for (int sample = 0; sample < kFrames; ++sample)
        {
            const auto i = (std::size_t) sample;
            error = std::max ({ error, std::abs (busL[0][i] - busL[1][i]), std::abs (busR[0][i] - busR[1][i]) });
            if (block > 60 && block < 80)
            {
                expectedTail = std::max (expectedTail, std::abs (busL[1][i]));
                actualTail = std::max (actualTail, std::abs (busL[0][i]));
            }
        }
    }
    ctx.note ("bus delayed tail " + std::to_string (actualTail) + " vs "
              + std::to_string (expectedTail) + ", reference error " + std::to_string (error)
              + ", muted source peak " + std::to_string (mutedInputPeak));
    ctx.expect (mutedInputPeak < 1.0e-9f, "the source track mute did not silence the bus input");
    ctx.expect (expectedTail > 0.1f, "the bus drain reference did not contain the delayed impulse");
    ctx.expect (error < 1.0e-5f, "the bus dropped delayed output or retained it across mute");
    return ctx.verdict();
}

// ---------------------------------------------------------------- sends

// A send is post-fader by default, so pulling the fader down takes it away;
// pre-fader it carries on. Bypassing the sends silences all of them and
// bringing them back restores the level they had.
ScenarioResult sendsPrePostAndBypass (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Mono);
    auto& strip = ctx.session().track (kTrack).strip;
    strip.auxSendDb[0].store (0.0f);

    const double post = playTone (ctx, 440.0, 0.25f, 0.0f).aux;
    strip.faderDb.store (ChannelStripParams::kFaderMinDb);
    const double postFaderDown = playTone (ctx, 440.0, 0.25f, 0.0f).aux;
    strip.auxSendPreFader[0].store (true);
    const double preFaderDown = playTone (ctx, 440.0, 0.25f, 0.0f).aux;
    strip.faderDb.store (0.0f);
    strip.auxSendPreFader[0].store (false);
    ctx.note ("send level: post " + std::to_string (post) + ", post with the fader down "
              + std::to_string (postFaderDown) + ", pre with the fader down " + std::to_string (preFaderDown));
    ctx.expect (post > 0.02, "the send did not reach the aux");
    ctx.expect (db (postFaderDown, post) < -60.0, "a post-fader send survived the fader going down");
    ctx.expect (std::abs (db (preFaderDown, post)) < 0.5, "a pre-fader send followed the fader");

    for (const float fader : { -24.0f, -12.0f, -6.0f })
    {
        strip.faderDb.store (fader);
        strip.auxSendPreFader[0].store (false);
        const double postLevel = playTone (ctx, 440.0, 0.25f, 0.0f).aux;
        ctx.expect (std::abs (db (postLevel, post) - fader) < 0.5,
                    "the post-fader send did not follow the fader's dB change");
        strip.auxSendPreFader[0].store (true);
        const double preLevel = playTone (ctx, 440.0, 0.25f, 0.0f).aux;
        ctx.expect (std::abs (db (preLevel, post)) < 0.5,
                    "the pre-fader send changed at an intermediate fader level");
    }
    strip.faderDb.store (0.0f);
    strip.auxSendPreFader[0].store (false);

    strip.auxSendsBypassed.store (true);
    const double bypassed = playTone (ctx, 440.0, 0.25f, 0.0f).aux;
    strip.auxSendsBypassed.store (false);
    const double restored = playTone (ctx, 440.0, 0.25f, 0.0f).aux;
    ctx.note ("bypassed " + std::to_string (bypassed) + ", restored " + std::to_string (restored));
    ctx.expect (db (bypassed, post) < -60.0, "bypassing the sends did not silence them");
    ctx.expect (std::abs (db (restored, post)) < 0.5, "the sends did not come back at their level");

    // The one bypass covers the other three sends too.
    for (int lane = 1; lane < ChannelStripParams::kNumAuxSends; ++lane)
    {
        const auto send = (std::size_t) lane;
        ctx.keep (strip.auxSendDb[send]);
        ctx.keep (strip.auxSendPreFader[send]);
        strip.auxSendDb[send].store (0.0f);
        strip.auxSendPreFader[send].store (false);
    }
    for (int lane = 1; lane < ChannelStripParams::kNumAuxSends; ++lane)
    {
        const auto name = "send " + std::to_string (lane + 1);
        const double open = playTone (ctx, 440.0, 0.25f, 0.0f, lane).aux;
        strip.auxSendsBypassed.store (true);
        const double muted = playTone (ctx, 440.0, 0.25f, 0.0f, lane).aux;
        strip.auxSendsBypassed.store (false);
        const double back = playTone (ctx, 440.0, 0.25f, 0.0f, lane).aux;
        ctx.note (name + ": open " + std::to_string (open) + ", bypassed " + std::to_string (muted)
                  + ", restored " + std::to_string (back));
        ctx.expect (open > 0.02, name + " did not reach its aux");
        ctx.expect (db (muted, open) < -60.0, "bypassing the sends did not silence " + name);
        ctx.expect (std::abs (db (back, open)) < 0.5, name + " did not come back at its level");
    }
    return ctx.verdict();
}

// ---------------------------------------------------------------- compressor

// Each compressor mode keeps its own settings: after a turn in another mode,
// switching back sounds exactly as it did.
ScenarioResult compModesKeepTheirSettings (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Mono);
    auto& strip = ctx.session().track (kTrack).strip;

    strip.compEnabled.store (true);
    strip.compMode.store (1);
    strip.comp.set (CompParamId::FetInput, 20.0f);
    strip.comp.set (CompParamId::FetRatio, 3.0f);
    const double fet = playTone (ctx, 440.0, 0.5f, 0.0f).left;

    strip.compMode.store (2);
    strip.comp.set (CompParamId::VcaThreshold, 0.0f);
    strip.comp.set (CompParamId::VcaCompression, 20.0f);
    const double vca = playTone (ctx, 440.0, 0.5f, 0.0f).left;

    strip.compMode.store (1);
    const double fetAgain = playTone (ctx, 440.0, 0.5f, 0.0f).left;
    strip.compMode.store (2);
    const double vcaAgain = playTone (ctx, 440.0, 0.5f, 0.0f).left;

    strip.compMode.store (comp::kDigitalMode);
    strip.comp.set (CompParamId::DigitalThreshold, -30.0f);
    const double digital = playTone (ctx, 440.0, 0.5f, 0.0f).left;
    strip.compMode.store (comp::kOptoMode);
    strip.comp.set (CompParamId::OptoPeakReduction, 45.0f);
    playTone (ctx, 440.0, 0.5f, 0.0f);
    strip.compMode.store (comp::kDigitalMode);
    const double digitalAgain = playTone (ctx, 440.0, 0.5f, 0.0f).left;
    ctx.expect (db (digital, vca) < -3.0, "Digital did not compress the tone more than VCA");
    ctx.expect (std::abs (db (digitalAgain, digital)) < 0.2, "Digital changed level after switching to Opto and back");

    ctx.note ("FET " + std::to_string (fet) + " -> " + std::to_string (fetAgain)
              + ", VCA " + std::to_string (vca) + " -> " + std::to_string (vcaAgain));
    ctx.expect (std::abs (db (fet, vca)) > 3.0, "the two settings did not sound different, so nothing was proven");
    ctx.expect (std::abs (db (fetAgain, fet)) < 0.2, "FET did not sound the same after a turn in VCA");
    ctx.expect (std::abs (db (vcaAgain, vca)) < 0.2, "VCA did not sound the same after a turn in FET");
    ctx.expect (std::abs (strip.comp.get (CompParamId::FetInput) - 20.0f) < 1.0e-6f
                    && std::abs (strip.comp.get (CompParamId::VcaThreshold)) < 1.0e-6f
                    && std::abs (strip.comp.get (CompParamId::OptoPeakReduction) - 45.0f) < 1.0e-6f
                    && std::abs (strip.comp.get (CompParamId::DigitalThreshold) + 30.0f) < 1.0e-6f,
                "switching modes changed another mode's threshold");
    return ctx.verdict();
}

// How far the compressor pulls a tone down, against the same tone uncompressed.
double reduction (ScenarioContext& ctx, int mode, double hz)
{
    auto& strip = ctx.session().track (kTrack).strip;
    strip.compEnabled.store (false);
    const double dry = playTone (ctx, hz, 0.5f, 0.0f).left;
    strip.compMode.store (mode);
    strip.compEnabled.store (true);
    const double wet = playTone (ctx, hz, 0.5f, 0.0f).left;
    strip.compEnabled.store (false);
    return db (wet, dry);
}

// VCA mode's PULL/SC switch (sidechain_hp) tilts the sidechain up with
// frequency. Out, the detector hears 100 Hz and 1 kHz alike; in, 1 kHz drives
// it harder and is pulled down further.
ScenarioResult vcaPullScCompressesMidsHarder (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Mono);
    auto& strip = ctx.session().track (kTrack).strip;
    strip.comp.set (CompParamId::VcaThreshold, -30.0f);

    strip.comp.set (CompParamId::SidechainHp, 0.0f);
    const double lowOut = reduction (ctx, 2, 100.0);
    const double midOut = reduction (ctx, 2, 1000.0);
    // 20 Hz under the control's square-root taper over 0..500 Hz, the setting
    // the face's switch first goes in at.
    strip.comp.set (CompParamId::SidechainHp, std::sqrt (20.0f / 500.0f));
    const double midIn = reduction (ctx, 2, 1000.0);
    ctx.note ("gain change, PULL/SC out: 100 Hz " + std::to_string (lowOut) + " dB, 1 kHz "
              + std::to_string (midOut) + " dB; in: 1 kHz " + std::to_string (midIn) + " dB");
    ctx.expect (midOut < -6.0, "VCA did not compress a 1 kHz tone above its threshold");
    // Out, the two sit about 0.1 dB apart; in, they sit 7 to 8 dB apart.
    ctx.expect (std::abs (lowOut - midOut) < 0.5,
                "with PULL/SC out, VCA compressed 100 Hz and 1 kHz differently");
    ctx.expect (midIn < midOut - 2.0, "PULL/SC in did not compress 1 kHz harder than with it out");
    return ctx.verdict();
}

// ------------------------------------------------------------ insert bypass

// One block of `input` (the same on inputs 1 and 2) through the engine; the
// left master output lands in `out`.
void insertBlock (ScenarioContext& ctx, const std::array<float, kFrames>& input, std::array<float, kFrames>& out)
{
    std::array<float, kFrames> outR {};
    const float* inputs[] = { input.data(), input.data() };
    float* outputs[] = { out.data(), outR.data() };
    ctx.engine().audioDeviceIOCallback (inputs, 2, outputs, 2, kFrames, {});
}

float blockPeak (const std::array<float, kFrames>& block)
{
    float peak = 0.0f;
    for (float s : block) peak = std::max (peak, std::abs (s));
    return peak;
}

bool loadInsert (ScenarioContext& ctx, const char* unitId)
{
    auto& channel = ctx.engine().getChannelStrip (kTrack);
    std::string error;
    if (! ctx.expect (channel.loadBuiltin (unitId, error), std::string ("could not load ") + unitId + ": " + error))
        return false;
    channel.insertMode.store (ChannelStrip::kInsertPlugin);
    return true;
}

// The insert's status light bypasses it by crossfading to the dry signal while
// the unit keeps running, so re-engaging brings back a tail it heard only while
// bypassed, and neither edge is a step.
ScenarioResult insertBypassKeepsProcessing (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Mono);
    auto& channel = ctx.engine().getChannelStrip (kTrack);
    auto& strip = ctx.session().track (kTrack).strip;
    ctx.keep (channel.insertMode);
    ctx.keep (strip.insertBypassed);
    ctx.cleanup ([&channel] { channel.unloadBuiltin(); });

    std::array<float, kFrames> input {}, out {};
    const std::array<float, kFrames> silence {};

    // DuskVerb 2 hears a burst only while it is bypassed.
    if (! loadInsert (ctx, "dusk.builtin.reverb")) return ctx.verdict();
    strip.insertBypassed.store (true);
    for (int b = 0; b < 40; ++b) insertBlock (ctx, silence, out);
    double phase = 0.0;
    const double step = kTwoPi * 1000.0 / ScenarioContext::kSampleRate;
    for (int b = 0; b < 20; ++b)
    {
        for (auto& s : input) { s = 0.25f * (float) std::sin (phase); phase = std::fmod (phase + step, kTwoPi); }
        insertBlock (ctx, input, out);
    }
    float bypassedAfter = 0.0f;
    for (int b = 0; b < 10; ++b)
    {
        insertBlock (ctx, silence, out);
        if (b >= 2) bypassedAfter = std::max (bypassedAfter, blockPeak (out));
    }
    strip.insertBypassed.store (false);
    float tail = 0.0f;
    for (int b = 0; b < 40; ++b)
    {
        insertBlock (ctx, silence, out);
        tail = std::max (tail, blockPeak (out));
    }
    ctx.note ("after a burst heard while bypassed: " + std::to_string (bypassedAfter)
              + " peak while still bypassed, " + std::to_string (tail) + " once engaged");
    // The strip's own filters still ring down from the burst's end, so dry
    // alone is judged against the tail the wet path carries.
    ctx.expect (tail > 1.0e-3f, "re-engaging the insert brought back no tail, so it stopped processing while bypassed");
    ctx.expect (bypassedAfter < 0.01f * tail, "the bypassed insert let its tail through instead of passing the dry signal alone");
    channel.unloadBuiltin();

    // Utility at -12 dB: bypassing it lifts a steady 100 Hz tone to the dry
    // level along a ramp, never in one step.
    if (! loadInsert (ctx, "dusk.builtin.utility")) return ctx.verdict();
    auto& slot = channel.getBuiltinSlot();
    for (int i = 0; i < slot.paramCount(); ++i)
        if (const auto* info = slot.paramInfo (i); info != nullptr && std::string (info->id) == "gain_db")
            slot.setParamValue (i, -12.0f);
    const double lowStep = kTwoPi * 100.0 / ScenarioContext::kSampleRate;
    phase = 0.0;
    const auto toneBlock = [&]
    {
        for (auto& s : input) { s = 0.25f * (float) std::sin (phase); phase = std::fmod (phase + lowStep, kTwoPi); }
        insertBlock (ctx, input, out);
    };
    const auto largestStep = [] (const std::array<float, kFrames>& block, float& previous)
    {
        float worst = 0.0f;
        for (float s : block) { worst = std::max (worst, std::abs (s - previous)); previous = s; }
        return worst;
    };
    for (int b = 0; b < 60; ++b) toneBlock();
    float engagedPeak = 0.0f;
    for (int b = 0; b < 4; ++b) { toneBlock(); engagedPeak = std::max (engagedPeak, blockPeak (out)); }
    float previous = out.back();
    strip.insertBypassed.store (true);
    toneBlock();
    const float firstPeak = blockPeak (out);
    float transitionStep = largestStep (out, previous);
    for (int b = 0; b < 16; ++b) { toneBlock(); transitionStep = std::max (transitionStep, largestStep (out, previous)); }
    float dryPeak = 0.0f, dryStep = 0.0f;
    for (int b = 0; b < 8; ++b)
    {
        toneBlock();
        dryPeak = std::max (dryPeak, blockPeak (out));
        dryStep = std::max (dryStep, largestStep (out, previous));
    }
    ctx.note ("Utility -12 dB bypassed: peak " + std::to_string (engagedPeak) + " -> first block "
              + std::to_string (firstPeak) + " -> " + std::to_string (dryPeak) + ", largest sample step "
              + std::to_string (transitionStep) + " against " + std::to_string (dryStep) + " when settled");
    ctx.expect (std::abs (db (dryPeak, engagedPeak) - 12.0) < 1.0, "bypassing the -12 dB insert did not restore the dry level");
    ctx.expect (firstPeak < 0.75f * dryPeak, "bypass jumped to the dry level within one block");
    ctx.expect (transitionStep < 1.5f * dryStep, "bypassing the insert stepped the signal");

    strip.insertBypassed.store (false);
    toneBlock();
    const float reengagedFirstPeak = blockPeak (out);
    float reengageStep = largestStep (out, previous);
    for (int b = 0; b < 16; ++b) { toneBlock(); reengageStep = std::max (reengageStep, largestStep (out, previous)); }
    float wetPeak = 0.0f;
    for (int b = 0; b < 8; ++b) { toneBlock(); wetPeak = std::max (wetPeak, blockPeak (out)); }
    ctx.note ("Utility -12 dB re-engaged: peak " + std::to_string (dryPeak) + " -> first block "
              + std::to_string (reengagedFirstPeak) + " -> " + std::to_string (wetPeak) + ", largest sample step "
              + std::to_string (reengageStep));
    ctx.expect (std::abs (db (dryPeak, wetPeak) - 12.0) < 1.0, "re-engaging the -12 dB insert did not bring back its level");
    ctx.expect (reengageStep < 1.5f * dryStep, "re-engaging the insert stepped the signal");
    return ctx.verdict();
}

// A fully wet DuskVerb 2 on aux lane 1 fed by track 1's send: once the send
// goes silent the lane keeps running, so the tail still reaches the master and
// dies away rather than stopping with the send.
ScenarioResult auxReverbTailOutlivesTheSend (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Mono);
    auto& strip = ctx.session().track (kTrack).strip;
    auto& lane = ctx.engine().getAuxLaneStrip (0);
    ctx.keep (lane.insertMode[0]);
    ctx.cleanup ([&lane] { lane.unloadBuiltin (0); });
    strip.auxSendDb[0].store (0.0f);
    strip.auxSendPreFader[0].store (true);
    strip.faderDb.store (ChannelStripParams::kFaderMinDb);

    std::string error;
    if (! ctx.expect (lane.loadBuiltin (0, "dusk.builtin.reverb", error), "could not load DuskVerb 2 on the aux lane: " + error))
        return ctx.verdict();
    lane.insertMode[0].store (AuxLaneStrip::kInsertPlugin);
    auto& slot = lane.getBuiltinSlot (0);
    for (int i = 0; i < slot.paramCount(); ++i)
        if (const auto* info = slot.paramInfo (i); info != nullptr && std::string (info->id) == "mix")
            slot.setParamValue (i, info->maxValue);

    std::array<float, kFrames> input {}, out {};
    const std::array<float, kFrames> silence {};
    for (int b = 0; b < 20; ++b) insertBlock (ctx, silence, out);
    double phase = 0.0;
    const double step = kTwoPi * 1000.0 / ScenarioContext::kSampleRate;
    float during = 0.0f;
    for (int b = 0; b < 40; ++b)
    {
        for (auto& s : input) { s = 0.25f * (float) std::sin (phase); phase = std::fmod (phase + step, kTwoPi); }
        insertBlock (ctx, input, out);
        during = std::max (during, blockPeak (out));
    }
    // Blocks of 256 at 48 kHz. The send itself has died below the lane's
    // -120 dBFS silence line well before 0.4 s, so from there on only the
    // lane's tail rule keeps the reverb running.
    float early = 0.0f, late = 0.0f;
    for (int b = 0; b < 188; ++b)
    {
        insertBlock (ctx, silence, out);
        if (b >= 75 && b < 113) early = std::max (early, blockPeak (out));
        if (b >= 169)           late  = std::max (late, blockPeak (out));
    }
    ctx.note ("master peak with the send live " + std::to_string (during) + ", 0.4-0.6 s after it stops "
              + std::to_string (early) + ", 0.9-1.0 s after " + std::to_string (late));
    ctx.expect (during > 1.0e-3f, "the reverb on the aux lane never reached the master");
    ctx.expect (early > 1.0e-3f, "the reverb tail stopped with the send");
    ctx.expect (late < early, "the reverb tail did not die away");
    return ctx.verdict();
}

ScenarioResult auxCueTailOutlivesReturnGate (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Mono);
    auto& engine = ctx.engine();
    auto& strip = ctx.session().track (kTrack).strip;
    auto& lane = engine.getAuxLaneStrip (0);
    auto& params = ctx.session().auxLane (0).params;
    ctx.keep (lane.insertMode[0]);
    ctx.keep (params.mute);
    ctx.keep (params.returnLevelDb);
    ctx.keep (params.outputPair);
    ctx.cleanup ([&lane] { lane.unloadBuiltin (0); });
    strip.auxSendDb[0].store (0.0f);
    strip.auxSendPreFader[0].store (true);
    strip.auxSendsBypassed.store (false);
    strip.faderDb.store (ChannelStripParams::kFaderMinDb);
    params.outputPair.store (2004);
    std::string error;
    if (! ctx.expect (lane.loadBuiltin (0, "dusk.builtin.reverb", error), "could not load the cue reverb: " + error))
        return ctx.verdict();
    lane.insertMode[0].store (AuxLaneStrip::kInsertPlugin);
    auto& slot = lane.getBuiltinSlot (0);
    int mixIndex = -1, decayIndex = -1;
    for (int index = 0; index < slot.paramCount(); ++index)
        if (const auto* info = slot.paramInfo (index))
        {
            if (std::string (info->id) == "mix") mixIndex = index;
            if (std::string (info->id) == "decay") decayIndex = index;
        }
    if (! ctx.expect (mixIndex >= 0 && decayIndex >= 0, "the cue reverb did not expose mix and decay controls"))
        return ctx.verdict();

    std::array<float, kFrames> input {};
    std::array<std::array<float, kFrames>, 4> physical {};
    const float* inputs[] { input.data() };
    float* outputs[] { physical[0].data(), physical[1].data(), physical[2].data(), physical[3].data() };
    for (bool muted : { true, false })
    {
        params.mute.store (muted);
        params.returnLevelDb.store (muted ? 0.0f : ChannelStripParams::kFaderMinDb);
        engine.prepareForSelfTest (ScenarioContext::kSampleRate, kFrames);
        slot.setParamValue (mixIndex, slot.paramInfo (mixIndex)->maxValue);
        slot.setParamValue (decayIndex, 8.0f);
        double phase = 0.0;
        const double step = kTwoPi * 1000.0 / ScenarioContext::kSampleRate;
        for (int block = 0; block < 40; ++block)
        {
            for (auto& sample : input)
            {
                sample = 0.25f * (float) std::sin (phase);
                phase = std::fmod (phase + step, kTwoPi);
            }
            engine.audioDeviceIOCallback (inputs, 1, outputs, 4, kFrames, {});
        }
        input.fill (0.0f);
        float lateCue = 0.0f, lateMaster = 0.0f;
        for (int block = 0; block < 600; ++block)
        {
            engine.audioDeviceIOCallback (inputs, 1, outputs, 4, kFrames, {});
            if (block < 480) continue;
            for (int sample = 0; sample < kFrames; ++sample)
            {
                const auto i = (std::size_t) sample;
                lateCue = std::max ({ lateCue, std::abs (physical[2][i]), std::abs (physical[3][i]) });
                lateMaster = std::max ({ lateMaster, std::abs (physical[0][i]), std::abs (physical[1][i]) });
            }
        }
        ctx.note (std::string (muted ? "muted return" : "return fader at floor")
                  + ": cue peak after 2.56 seconds " + std::to_string (lateCue)
                  + ", master peak " + std::to_string (lateMaster));
        ctx.expect (lateCue > 1.0e-5f, "the cue tail stopped while the master return was closed");
        ctx.expect (lateMaster < 1.0e-6f, "the closed aux return leaked into the master");
    }
    return ctx.verdict();
}

std::optional<ScenarioResult> run (ScenarioResult (*body) (ScenarioContext&), ScenarioContext& ctx)
{
    return body (ctx);
}

ScenarioResult masterOutputPair (ScenarioContext& ctx)
{
    liveInput (ctx, Track::Mode::Stereo);
    auto& session = ctx.session();
    ctx.keep (session.master().outputPair);
    session.track (kTrack).inputSource.store (0);
    session.track (kTrack).inputSourceR.store (1);
    std::array<float, kFrames> inputLeft {}, inputRight {};
    const float* inputs[] { inputLeft.data(), inputRight.data() };
    std::array<std::array<float, kFrames>, 4> output {};
    std::array<float*, 4> outputs {};
    std::array<double, 2> reference {};
    bool haveReference = false;
    for (std::size_t channel = 0; channel < outputs.size(); ++channel) outputs[channel] = output[channel].data();
    for (const auto pair : { std::array<int, 2> { 0, 1 }, { 2, 3 }, { 3, 2 }, { 0, 1 } })
    {
        session.master().outputPair.store (pair[0] == 0 ? -1 : outputpair::encodePair (pair[0], pair[1]));
        std::array<double, 4> energy {};
        double phase = 0.0;
        for (int block = 0; block < kWarmBlocks + kMeasureBlocks; ++block)
        {
            for (int frame = 0; frame < kFrames; ++frame)
            {
                inputLeft[static_cast<std::size_t> (frame)] = 0.25f * static_cast<float> (std::sin (phase));
                inputRight[static_cast<std::size_t> (frame)] = inputLeft[static_cast<std::size_t> (frame)] * 0.5f;
                phase = std::fmod (phase + kTwoPi * 1000.0 / ScenarioContext::kSampleRate, kTwoPi);
            }
            ctx.engine().audioDeviceIOCallback (inputs, 2, outputs.data(), 4, kFrames, {});
            if (block < kWarmBlocks) continue;
            for (std::size_t channel = 0; channel < output.size(); ++channel)
                for (const float sample : output[channel]) energy[channel] += static_cast<double> (sample) * sample;
        }
        if (! haveReference)
        {
            for (std::size_t channel = 0; channel < reference.size(); ++channel)
                reference[channel] = std::sqrt (energy[channel] / (kMeasureBlocks * kFrames));
            ctx.expect (reference[0] > 0.05 && reference[1] > 0.025
                        && std::abs (reference[0] / reference[1] - 2.0) < 0.01,
                        "the default output did not carry the distinct stereo input levels");
            haveReference = true;
        }
        for (int channel = 0; channel < 4; ++channel)
        {
            const double measured = std::sqrt (energy[static_cast<std::size_t> (channel)] / (kMeasureBlocks * kFrames));
            const double expected = channel == pair[0] ? reference[0]
                                  : channel == pair[1] ? reference[1] : 0.0;
            ctx.note ("pair " + std::to_string (pair[0]) + "/" + std::to_string (pair[1])
                      + " output " + std::to_string (channel) + " RMS " + std::to_string (measured)
                      + " expected " + std::to_string (expected));
            ctx.expect (std::abs (measured - expected) < 0.0001,
                        "the master signal did not reach only the selected output pair with correct left/right routing");
        }
    }
    return ctx.verdict();
}

const ScenarioRegistrar outputPairRegistrar { Scenario {
    "master.output_pair", { "master", "routing" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (masterOutputPair, ctx); } } };

const ScenarioRegistrar filterRegistrar { Scenario {
    "strip.filter_ranges", { "strip", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (filterRanges, ctx); } } };
const ScenarioRegistrar gateRegistrar { Scenario {
    "strip.gate_before_eq", { "strip", "gate", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (gateBeforeEq, ctx); } } };
const ScenarioRegistrar phaseRegistrar { Scenario {
    "strip.phase_inverts", { "strip", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (phaseInverts, ctx); } } };
const ScenarioRegistrar panRegistrar { Scenario {
    "strip.stereo_pan_is_balance", { "strip", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (stereoPanIsBalance, ctx); } } };
const ScenarioRegistrar monoRegistrar { Scenario {
    "master.mono_sums", { "master", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (masterMonoSums, ctx); } } };
const ScenarioRegistrar busEqRegistrar { Scenario {
    "bus.eq_reaches_nine_db", { "bus", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (busEqReachesNineDb, ctx); } } };
const ScenarioRegistrar busHpfRegistrar { Scenario {
    "bus.hpf_corner_and_slope", { "bus", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (busHpfCornerAndSlope, ctx); } } };
const ScenarioRegistrar busDrainRegistrar { Scenario {
    "bus.drains_after_input_stops", { "bus", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (busDrainsAfterInputStops, ctx); } } };
const ScenarioRegistrar sendsRegistrar { Scenario {
    "strip.sends_pre_post_and_bypass", { "strip", "aux", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (sendsPrePostAndBypass, ctx); } } };
const ScenarioRegistrar compModesRegistrar { Scenario {
    "strip.comp_modes_keep_their_settings", { "strip", "comp", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (compModesKeepTheirSettings, ctx); } } };
const ScenarioRegistrar insertBypassRegistrar { Scenario {
    "strip.insert_bypass_keeps_processing", { "strip", "insert", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (insertBypassKeepsProcessing, ctx); } } };
const ScenarioRegistrar auxTailRegistrar { Scenario {
    "aux.reverb_tail_outlives_the_send", { "aux", "insert", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (auxReverbTailOutlivesTheSend, ctx); } } };
const ScenarioRegistrar auxCueTailRegistrar { Scenario {
    "aux.cue_tail_outlives_return_gate", { "aux", "cue", "insert", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (auxCueTailOutlivesReturnGate, ctx); } } };
const ScenarioRegistrar vcaRegistrar { Scenario {
    "strip.vca_pull_sc_compresses_mids_harder", { "strip", "comp", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (vcaPullScCompressesMidsHarder, ctx); } } };
} // namespace
} // namespace duskstudio::scenario
