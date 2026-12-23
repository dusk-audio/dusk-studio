#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/BusStrip.h"
#include "dsp/ChannelStrip.h"
#include "dsp/CompStageAlign.h"
#include "session/Session.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <vector>

using Catch::Matchers::WithinAbs;
using duskstudio::ChannelStrip;
using duskstudio::CompParamId;

// A strip's tape return joins it after its insert, gate, EQ and compressor.
// Most cases run two strips on the same input, one of them with a return: what
// the return adds is then the difference between their outputs, and it has to
// be the return's own samples, late by the strip's latency.
namespace
{
constexpr double kRate = 48000.0;
constexpr int kBlock = 64;
// The strip's 20 ms fades: its fader, its sends and the chain's level.
constexpr int kFade = 960;
// Past the fades and into the steady state.
constexpr int kWarmBlocks = 40;
constexpr int kWarm = kWarmBlocks * kBlock;
constexpr float kCentrePan = 0.70710678f;
constexpr double kTwoPi = 6.283185307179586;

using Samples = std::vector<float>;
using Signal = std::function<float (int)>;

Signal tone (double hz, float amplitude)
{
    return [hz, amplitude] (int n) { return amplitude * (float) std::sin (kTwoPi * hz * n / kRate); };
}

float silence (int) { return 0.0f; }

struct Setup
{
    int oversampling = 1;
    bool stereo = false;
    // The strips' compressor stage holds its latency.
    bool stage = false;
    // A hardware insert that plays back what it is sent this much later; none
    // below 0.
    int insertLatency = -1;
    int compensation = 0;
    // Compressor latencies the strip carries for the keys: ahead of its own
    // compressor when it is keyed, after its key when it keys another.
    int keyPre = 0;
    int keyPost = 0;
};

struct Strip
{
    using Block = std::array<float, kBlock>;

    duskstudio::ChannelStripParams params;
    duskstudio::HardwareInsertParams hardware;
    ChannelStrip strip;
    duskstudio::CompStageClock clock;
    const Setup setup;

    Signal input = silence;
    Signal tape = silence;
    // The right side of a stereo pair, scaled from the left. A mono strip has
    // no right input, whatever its return holds.
    float inputRight = -0.6f;
    float tapeRight = 0.4f;
    bool hasInput = true;
    bool passes = true;
    // Off: the engine gives the block no return at all.
    bool hasTape = true;
    float chainLevel = 1.0f;
    Signal chainGate;

    int position = 0;
    int ran = 0;
    // Blocks willRunChain got wrong, by what the chain then did.
    int ranUnpredicted = 0;
    int idleUnpredicted = 0;
    float deepestGrDb = 0.0f;

    // Every block's output since the strip was made.
    Samples masterL, masterR, stemL, stemR, printL, printR, keyL, keyR, busKeyL, busKeyR, freezeL, freezeR;
    std::array<Samples, ChannelStrip::kNumBuses> busL, busR;
    std::array<Samples, ChannelStrip::kNumAuxSends> auxL, auxR;

    explicit Strip (Setup s = {}) : setup (s)
    {
        strip.bind (params);
        strip.insertMode.store (ChannelStrip::kInsertEmpty, std::memory_order_release);
        if (setup.insertLatency >= 0)
        {
            hardware.routing.mutate ([this] (auto& routing) { routing.latencySamples = setup.insertLatency; });
            strip.bindHardwareInsert (hardware);
            strip.insertMode.store (ChannelStrip::kInsertHardware, std::memory_order_release);
        }
        strip.prepare (kRate, kBlock, setup.oversampling);
        if (setup.insertLatency >= 0)
            strip.getHardwareInsertSlot().setOfflineRender (true);
        strip.setPdcCompensationSamples (setup.compensation, std::max (0, setup.insertLatency));
        strip.setKeyDelays (setup.keyPre, setup.keyPre, setup.keyPost);
        clock.prepare (kRate, compressorLatency());
        clock.snap (setup.stage);
        strip.setCompStage (&clock.block());
    }

    int compressorLatency() { return strip.getCompressor (setup.stereo).latencySamples(); }

    // How far the strip's output trails its input, summed from its parts.
    int latency()
    {
        return std::max (0, setup.insertLatency) + setup.compensation + setup.keyPre
             + strip.getOversamplingLatencySamples() + (setup.stage ? compressorLatency() : 0) + setup.keyPost;
    }

    // The right side of the return as the strip plays it.
    float tapeSideR (int n) const { return setup.stereo ? tapeRight * tape (n) : tape (n); }

    void run (int blocks)
    {
        for (int b = 0; b < blocks; ++b)
            block();
    }

    void block()
    {
        Block inL {}, inR {}, tapeL {}, tapeR {}, gate {}, outL {}, outR {}, stemBlockL {}, stemBlockR {};
        std::array<Block, ChannelStrip::kNumBuses> busBlockL {}, busBlockR {};
        std::array<Block, ChannelStrip::kNumAuxSends> auxBlockL {}, auxBlockR {};
        std::array<float*, ChannelStrip::kNumBuses> busPtrL {}, busPtrR {};
        std::array<float*, ChannelStrip::kNumAuxSends> auxPtrL {}, auxPtrR {};
        for (std::size_t i = 0; i < busPtrL.size(); ++i)
        {
            busPtrL[i] = busBlockL[i].data();
            busPtrR[i] = busBlockR[i].data();
        }
        for (std::size_t i = 0; i < auxPtrL.size(); ++i)
        {
            auxPtrL[i] = auxBlockL[i].data();
            auxPtrR[i] = auxBlockR[i].data();
        }
        for (int i = 0; i < kBlock; ++i)
        {
            const auto at = (std::size_t) i;
            inL[at] = input (position + i);
            inR[at] = inputRight * inL[at];
            tapeL[at] = tape (position + i);
            tapeR[at] = tapeRight * tapeL[at];
            if (chainGate) gate[at] = chainGate (position + i);
        }

        clock.advance (setup.stage, false, kBlock);
        if (hasTape)
            strip.setTapeReturn ({ tapeL.data(), setup.stereo ? tapeR.data() : nullptr,
                                   chainGate ? gate.data() : nullptr, chainLevel });
        strip.setStemCapture (stemBlockL.data(), stemBlockR.data());

        const float* left = hasInput ? inL.data() : nullptr;
        const float* right = hasInput && setup.stereo ? inR.data() : nullptr;
        const bool predicted = strip.willRunChain (left, right, false, kBlock, passes, false);
        juce::MidiBuffer none;
        strip.processAndAccumulate (left, right, none, false, outL.data(), outR.data(),
                                    busPtrL, busPtrR, auxPtrL, auxPtrR, kBlock, passes);
        strip.setStemCapture (nullptr, nullptr);

        const bool chainRan = strip.getLastProcessedSamples() > 0;
        ran += chainRan ? 1 : 0;
        ranUnpredicted += chainRan && ! predicted ? 1 : 0;
        idleUnpredicted += predicted && ! chainRan ? 1 : 0;
        deepestGrDb = std::min (deepestGrDb, strip.getCurrentGrDb());
        position += kBlock;

        append (masterL, outL.data());
        append (masterR, outR.data());
        append (stemL, stemBlockL.data());
        append (stemR, stemBlockR.data());
        append (printL, strip.getLastProcessedMono());
        append (printR, strip.getLastProcessedR());
        append (keyL, strip.keyTapL());
        append (keyR, strip.keyTapR());
        append (busKeyL, strip.busKeyTapL());
        append (busKeyR, strip.busKeyTapR());
        if (freezing)
        {
            append (freezeL, captureL.data());
            append (freezeR, captureR.data());
        }
        for (std::size_t i = 0; i < busPtrL.size(); ++i)
        {
            append (busL[i], busPtrL[i]);
            append (busR[i], busPtrR[i]);
        }
        for (std::size_t i = 0; i < auxPtrL.size(); ++i)
        {
            append (auxL[i], auxPtrL[i]);
            append (auxR[i], auxPtrR[i]);
        }
    }

    void freeze()
    {
        freezing = true;
        strip.setFreezeCapture (captureL.data(), captureR.data());
    }

    // Settings that leave nothing of the input as it was.
    void processHard()
    {
        params.phaseInvert.store (true);
        params.gateEnabled.store (true);
        params.gateThresholdDb.store (-10.0f);
        params.hpfEnabled.store (true);
        params.hpfFreq.store (300.0f);
        params.hfGainDb.store (15.0f);
        params.hfFreq.store (2000.0f);
        params.eqEnabled.store (true);
        compressHard();
    }

    // The VCA at about 9:1, far under anything loud played here.
    void compressHard()
    {
        params.compEnabled.store (true);
        params.compMode.store (2);
        params.comp.set (CompParamId::VcaThreshold, -30.0f);
        params.comp.set (CompParamId::VcaCompression, 80.0f);
    }

    // Engaged with nothing to do: its threshold is over anything played here.
    void compressNothing()
    {
        params.compEnabled.store (true);
        params.compMode.store (2);
        params.comp.set (CompParamId::VcaThreshold, 0.0f);
    }

private:
    static void append (Samples& to, const float* block)
    {
        if (block != nullptr) to.insert (to.end(), block, block + kBlock);
        else                  to.insert (to.end(), (std::size_t) kBlock, 0.0f);
        // std::max passes over a NaN, so the measures below would not see one.
        if (! std::all_of (to.end() - kBlock, to.end(), [] (float sample) { return std::isfinite (sample); }))
            FAIL ("not a number in the block that ends at " << to.size());
    }

    bool freezing = false;
    Block captureL {}, captureR {};
};

float peakIn (const Samples& samples, int from, int to)
{
    float peak = 0.0f;
    for (int i = from; i < to; ++i) peak = std::max (peak, std::abs (samples[(std::size_t) i]));
    return peak;
}

int peakAt (const Samples& samples, int from, int to)
{
    int best = from;
    for (int i = from; i < to; ++i)
        if (std::abs (samples[(std::size_t) i]) > std::abs (samples[(std::size_t) best])) best = i;
    return best;
}

// The furthest `samples` strays from `expected` in [from, to).
float worstGap (const Samples& samples, const Signal& expected, int from, int to)
{
    float worst = 0.0f;
    for (int i = from; i < to; ++i)
        worst = std::max (worst, std::abs (samples[(std::size_t) i] - expected (i)));
    return worst;
}

Signal at (const Samples& samples)
{
    return [&samples] (int n) { return samples[(std::size_t) n]; };
}

// `base` with the return beside it, `late` samples behind the input.
Signal plusReturn (const Samples& base, const Signal& side, int late, float gain)
{
    return [&base, side, late, gain] (int n) { return base[(std::size_t) n] + gain * side (n - late); };
}
} // namespace

TEST_CASE ("The tape return reaches the master with nothing but the fader and pan on it",
           "[channel-strip][tape-return]")
{
    const bool stereo = GENERATE (false, true);
    CAPTURE (stereo);
    Setup setup;
    setup.stereo = stereo;
    setup.stage = true;
    setup.oversampling = 2;
    const Signal programme = tone (110.0, 0.25f);

    SECTION ("under a gate, EQ and compressor that change the same audio on the input")
    {
        Strip returned { setup }, chained { setup };
        returned.processHard();
        chained.processHard();
        returned.tape = programme;
        chained.input = programme;
        chained.hasTape = false;
        returned.run (2 * kWarmBlocks);
        chained.run (2 * kWarmBlocks);

        const int late = returned.latency();
        const auto left  = [&] (int n) { return kCentrePan * programme (n - late); };
        const auto right = [&] (int n) { return kCentrePan * returned.tapeSideR (n - late); };
        CHECK_THAT (worstGap (returned.masterL, left,  kWarm, returned.position), WithinAbs (0.0, 1.0e-6));
        CHECK_THAT (worstGap (returned.masterR, right, kWarm, returned.position), WithinAbs (0.0, 1.0e-6));
        CHECK (worstGap (chained.masterL, left, kWarm, chained.position) > 0.1f);
    }

    SECTION ("at the fader's level and the pan's side")
    {
        Strip s { setup };
        s.processHard();
        s.tape = programme;
        s.params.liveFaderDb.store (-20.0f);
        s.params.livePan.store (-1.0f);
        s.run (2 * kWarmBlocks);

        const int late = s.latency();
        CHECK_THAT (worstGap (s.masterL, [&] (int n) { return 0.1f * programme (n - late); }, kWarm, s.position),
                    WithinAbs (0.0, 1.0e-6));
        CHECK_THAT (peakIn (s.masterR, kWarm, s.position), WithinAbs (0.0, 1.0e-6));
    }

    SECTION ("beside what the chain makes of the input")
    {
        Strip both { setup }, chain { setup };
        both.processHard();
        chain.processHard();
        both.input = chain.input = tone (400.0, 0.5f);
        both.tape = programme;
        both.run (2 * kWarmBlocks);
        chain.run (2 * kWarmBlocks);

        const int late = both.latency();
        REQUIRE (peakIn (chain.masterL, kWarm, chain.position) > 0.01f);
        CHECK_THAT (worstGap (both.masterL, plusReturn (chain.masterL, programme, late, kCentrePan),
                              kWarm, both.position), WithinAbs (0.0, 1.0e-6));
        CHECK_THAT (worstGap (both.masterR,
                              plusReturn (chain.masterR, [&] (int n) { return both.tapeSideR (n); }, late, kCentrePan),
                              kWarm, both.position), WithinAbs (0.0, 1.0e-6));
        CHECK_THAT (both.strip.getCurrentGrDb(), WithinAbs (chain.strip.getCurrentGrDb(), 1.0e-6));
    }
}

TEST_CASE ("A click on the tape return lands on the sample the same click on the input does",
           "[channel-strip][tape-return][pdc]")
{
    enum class Stage { off, held, compressing };
    enum class Delays { none, insert, compensation, keyed, keysAnother, all };
    const Delays delays = GENERATE (Delays::none, Delays::insert, Delays::compensation, Delays::keyed,
                                    Delays::keysAnother, Delays::all);
    const bool alone = delays != Delays::none && delays != Delays::all;
    // Each delay by itself on one kind of strip, all of them on every kind.
    const Stage stage = alone ? Stage::held : GENERATE (Stage::off, Stage::held, Stage::compressing);
    const int oversampling = alone ? 1 : GENERATE (1, 2, 4);
    const bool stereo = alone ? false : GENERATE (false, true);
    CAPTURE ((int) delays, (int) stage, oversampling, stereo);

    const auto has = [delays] (Delays one) { return delays == one || delays == Delays::all; };
    static constexpr int kKeyDelay = 59;
    Setup setup;
    setup.stereo = stereo;
    setup.oversampling = oversampling;
    setup.stage = stage != Stage::off;
    setup.insertLatency = has (Delays::insert) ? 96 : -1;
    setup.compensation = has (Delays::compensation) ? 300 : 0;
    setup.keyPre = has (Delays::keyed) ? kKeyDelay : 0;
    setup.keyPost = has (Delays::keysAnother) ? kKeyDelay : 0;

    Strip s { setup };
    if (stage == Stage::compressing) s.compressNothing();
    // The same sign on both sides: oversampled, the console moves the peak of
    // a negative click by a sample.
    s.inputRight = s.tapeRight = 0.8f;

    static constexpr int kApart = 32 * kBlock;
    static constexpr int kInputAt = kWarm + kApart + 5;
    static constexpr int kTapeAt = kInputAt + kApart;
    const Signal warm = tone (1000.0, 0.1f);
    s.input = [warm] (int n) { return n < kWarm ? warm (n) : (n == kInputAt ? 0.5f : 0.0f); };
    s.tape = [] (int n) { return n == kTapeAt ? 0.5f : 0.0f; };
    s.run (kWarmBlocks + 3 * kApart / kBlock);

    CHECK (s.strip.getProcessedLatencySamples() == s.latency());
    for (const auto* side : { &s.masterL, &s.masterR })
    {
        // The 4x oversampler's delay ends on half a sample, which the strip
        // reports rounded up, so the peak can fall on either side of it.
        const int inputLate = peakAt (*side, kInputAt, kTapeAt) - kInputAt;
        CHECK (inputLate <= s.latency());
        CHECK (inputLate >= s.latency() - (oversampling == 4 ? 1 : 0));
        CHECK (peakAt (*side, kTapeAt, s.position) - kTapeAt == s.latency());
    }
    CHECK_THAT (peakIn (s.masterL, kTapeAt, s.position), WithinAbs (0.5f * kCentrePan, 1.0e-3));
}

TEST_CASE ("The tape return and the chain take a new delay compensation once neither sounds",
           "[channel-strip][tape-return][pdc]")
{
    static constexpr int kMoved = 96;
    static constexpr int kInputStops = 2 * kWarm;
    static constexpr int kTapeStops = 3 * kWarm;
    static constexpr int kGoesOn = 4 * kWarm;
    const auto until = [] (int stops, const Signal& signal)
    {
        return [stops, signal] (int n) { return n >= stops && n < kGoesOn ? 0.0f : signal (n); };
    };
    // With the chain at rest behind the return as well as with it playing.
    const float chainLevel = GENERATE (1.0f, 0.0f);
    CAPTURE (chainLevel);
    Strip both, chain;
    both.input = chain.input = until (kInputStops, tone (400.0, 0.25f));
    both.tape = until (kTapeStops, tone (110.0, 0.25f));
    both.chainLevel = chain.chainLevel = chainLevel;
    both.run (kWarmBlocks);
    chain.run (kWarmBlocks);
    both.strip.setPdcCompensationSamples (kMoved);
    chain.strip.setPdcCompensationSamples (kMoved);
    both.run (2 * kWarmBlocks);
    REQUIRE (both.strip.getProcessedLatencySamples() == 0);
    both.run (2 * kWarmBlocks);
    // A chain at rest takes it when it next runs; the return does not wait for that.
    if (chainLevel > 0.0f) REQUIRE (both.strip.getProcessedLatencySamples() == kMoved);
    chain.run (4 * kWarmBlocks);

    CHECK_THAT (worstGap (both.masterL, plusReturn (chain.masterL, both.tape, 0, kCentrePan), kFade, kTapeStops),
                WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (worstGap (both.masterL, plusReturn (chain.masterL, both.tape, kMoved, kCentrePan),
                          kGoesOn, both.position), WithinAbs (0.0, 1.0e-6));
}

TEST_CASE ("A mono strip plays a stereo tape return on both its sides",
           "[channel-strip][tape-return]")
{
    Strip s;
    const Signal programme = tone (110.0, 0.25f);
    std::array<float, kBlock> in {}, left {}, right {}, outL {}, outR {};
    std::array<float, kBlock> discard {};
    std::array<float*, ChannelStrip::kNumBuses> buses {};
    std::array<float*, ChannelStrip::kNumAuxSends> sends {};
    buses.fill (discard.data());
    sends.fill (discard.data());
    juce::MidiBuffer none;
    float worst = 0.0f;
    for (int b = 0; b < 2 * kWarmBlocks; ++b)
    {
        for (int i = 0; i < kBlock; ++i)
        {
            left[(std::size_t) i] = programme (b * kBlock + i);
            right[(std::size_t) i] = -0.3f * left[(std::size_t) i];
        }
        outL.fill (0.0f);
        outR.fill (0.0f);
        s.strip.setTapeReturn ({ left.data(), right.data(), nullptr, 0.0f });
        s.strip.processAndAccumulate (in.data(), nullptr, none, false, outL.data(), outR.data(),
                                      buses, buses, sends, sends, kBlock, true);
        if (b < kWarmBlocks) continue;
        for (std::size_t i = 0; i < outL.size(); ++i)
            worst = std::max ({ worst, std::abs (outL[i] - kCentrePan * left[i]),
                                std::abs (outR[i] - kCentrePan * right[i]) });
    }
    CHECK_THAT (worst, WithinAbs (0.0, 1.0e-6));
}

TEST_CASE ("PRINT records the chain's output without the tape return beside it",
           "[channel-strip][tape-return][print]")
{
    const bool stereo = GENERATE (false, true);
    const bool keysAnother = GENERATE (false, true);
    const float chainLevel = GENERATE (1.0f, 0.0f);
    CAPTURE (stereo, keysAnother, chainLevel);
    Setup setup;
    setup.stereo = stereo;
    setup.stage = true;

    Strip both { setup }, chain { setup };
    for (auto* s : { &both, &chain })
    {
        s->processHard();
        s->input = tone (400.0, 0.5f);
        s->strip.setNeedsProcessedMono (true);
        s->strip.setKeyTapWanted (keysAnother);
    }
    both.tape = tone (110.0, 0.25f);
    both.chainLevel = chainLevel;
    both.run (kWarmBlocks);
    chain.run (kWarmBlocks);

    REQUIRE (peakIn (chain.printL, kFade, kWarm) > 0.01f);
    REQUIRE (peakIn (both.masterL, kFade, kWarm) > 0.1f);
    CHECK_THAT (worstGap (both.printL, at (chain.printL), 0, kWarm), WithinAbs (0.0, 0.0));
    CHECK_THAT (worstGap (both.printR, at (chain.printR), 0, kWarm), WithinAbs (0.0, 0.0));
    CHECK ((both.strip.getLastProcessedR() != nullptr) == stereo);
}

TEST_CASE ("A freeze render captures the chain and the tape return on the same sample",
           "[channel-strip][tape-return][freeze]")
{
    const bool stereo = GENERATE (false, true);
    const bool keyed = GENERATE (false, true);
    CAPTURE (stereo, keyed);
    Setup setup;
    setup.stereo = stereo;
    setup.stage = true;
    setup.oversampling = 2;
    setup.compensation = 300;
    setup.keyPre = keyed ? 59 : 0;
    // The delay after the key lines strips up, so the render leaves it out.
    setup.keyPost = 118;

    Strip both { setup }, chain { setup };
    for (auto* s : { &both, &chain })
    {
        s->compressHard();
        s->input = tone (400.0, 0.5f);
        s->passes = false;
        s->freeze();
    }
    both.tape = tone (110.0, 0.25f);
    both.run (kWarmBlocks);
    chain.run (kWarmBlocks);

    // The compensation stays out too, unless it keeps the strip with its key.
    const int late = both.latency() - setup.keyPost - (keyed ? 0 : setup.compensation);
    CHECK (both.strip.getProcessedLatencySamples() == late);
    REQUIRE (peakIn (chain.freezeL, kFade, kWarm) > 0.01f);
    CHECK_THAT (worstGap (both.freezeL, plusReturn (chain.freezeL, both.tape, late, 1.0f), kFade, kWarm),
                WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (worstGap (both.freezeR,
                          plusReturn (chain.freezeR, [&] (int n) { return both.tapeSideR (n); }, late, 1.0f),
                          kFade, kWarm), WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (peakIn (both.masterL, 0, kWarm), WithinAbs (0.0, 0.0));
}

TEST_CASE ("The keys a strip and a bus take from a strip hold its tape return",
           "[channel-strip][tape-return][sidechain]")
{
    const bool stereo = GENERATE (false, true);
    const bool passes = GENERATE (true, false);
    const float chainLevel = GENERATE (1.0f, 0.0f);
    CAPTURE (stereo, passes, chainLevel);
    Setup setup;
    setup.stereo = stereo;
    setup.stage = true;
    setup.compensation = 100;
    setup.keyPost = 59;

    Strip both { setup }, chain { setup };
    for (auto* s : { &both, &chain })
    {
        s->input = tone (400.0, 0.02f);
        s->passes = passes;
        s->strip.setKeyTapWanted (true);
    }
    both.tape = tone (110.0, 0.7f);
    both.chainLevel = chainLevel;

    Setup keyedSetup;
    keyedSetup.stage = true;
    Strip keyed { keyedSetup };
    keyed.compressHard();
    keyed.params.comp.set (CompParamId::VcaThreshold, -20.0f);
    keyed.input = tone (1000.0, 0.02f);
    keyed.strip.setKeySource (&both.strip);

    duskstudio::BusParams busParams;
    duskstudio::BusStrip bus;
    busParams.compEnabled.store (true);
    busParams.comp.set (CompParamId::BusThreshold, -20.0f);
    bus.bind (busParams);
    bus.prepare (kRate, kBlock);
    duskstudio::CompStageClock busClock;
    busClock.prepare (kRate, 59);
    busClock.snap (true);
    bus.setCompStage (&busClock.block());

    for (int b = 0; b < 2 * kWarmBlocks; ++b)
    {
        both.block();
        chain.block();
        keyed.block();
        std::array<float, kBlock> busL {}, busR {};
        for (int i = 0; i < kBlock; ++i)
            busL[(std::size_t) i] = busR[(std::size_t) i] = 0.02f * (float) std::sin (kTwoPi * i / 16.0);
        busClock.advance (true, false, kBlock);
        bus.processInPlace (busL.data(), busR.data(), kBlock, both.strip.busKeyTapL(), both.strip.busKeyTapR());
    }

    const auto right = [&] (int n) { return both.tapeSideR (n); };
    const int busLate = both.latency();
    const int stripLate = busLate - setup.keyPost;
    REQUIRE (peakIn (chain.keyL, kWarm, chain.position) > 0.01f);
    CHECK_THAT (worstGap (both.keyL, plusReturn (chain.keyL, both.tape, stripLate, 1.0f), kFade, both.position),
                WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (worstGap (both.keyR, plusReturn (chain.keyR, right, stripLate, 1.0f), kFade, both.position),
                WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (worstGap (both.busKeyL, plusReturn (chain.busKeyL, both.tape, busLate, 1.0f), kFade, both.position),
                WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (worstGap (both.busKeyR, plusReturn (chain.busKeyR, right, busLate, 1.0f), kFade, both.position),
                WithinAbs (0.0, 1.0e-6));
    CHECK (keyed.strip.getCurrentGrDb() < -6.0f);
    CHECK (busParams.meterGrDb.load() < -3.0f);
    if (! passes)
        CHECK_THAT (peakIn (both.masterL, 0, both.position), WithinAbs (0.0, 0.0));
}

TEST_CASE ("A strip that plays only its tape return does not run its chain",
           "[channel-strip][tape-return][rest]")
{
    const bool stereo = GENERATE (false, true);
    const bool insert = GENERATE (false, true);
    CAPTURE (stereo, insert);
    Setup setup;
    setup.stereo = stereo;
    setup.stage = true;
    if (insert) setup.insertLatency = 0;

    Strip s { setup };
    s.processHard();
    s.input = tone (400.0, 0.5f);
    const Signal programme = tone (110.0, 0.25f);
    static constexpr int kTapeAt = 10 * kBlock;
    s.tape = [programme] (int n) { return n < kTapeAt ? 0.0f : programme (n); };
    s.chainLevel = 0.0f;
    s.run (2 * kWarmBlocks);

    CHECK (s.ran == 0);
    CHECK_THAT (s.deepestGrDb, WithinAbs (0.0, 0.0));
    CHECK_THAT (peakIn (s.masterL, 0, kTapeAt), WithinAbs (0.0, 0.0));
    const int late = s.latency();
    CHECK_THAT (worstGap (s.masterL, [&] (int n) { return kCentrePan * programme (n - late); }, kWarm, s.position),
                WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (worstGap (s.masterR, [&] (int n) { return kCentrePan * s.tapeSideR (n - late); }, kWarm, s.position),
                WithinAbs (0.0, 1.0e-6));
}

// A strip whose chain and return are both silent does not tick its gains. What
// is left of its fade-in runs in that silence first.
TEST_CASE ("A take on the tape return plays at its level from its first sample after a silence",
           "[channel-strip][tape-return]")
{
    // From the strip's first block, or since a stretch it had no input in.
    const bool cutBefore = GENERATE (false, true);
    CAPTURE (cutBefore);
    Strip s;
    s.chainLevel = 0.0f;
    if (cutBefore)
    {
        s.tape = tone (110.0, 0.25f);
        s.run (kWarmBlocks);
        s.hasInput = false;
        s.run (kWarmBlocks);
        s.hasInput = true;
    }
    const int from = s.position;
    const int start = from + kWarm + 17;
    const Signal take = [start] (int n) { return n < start ? 0.0f : 0.25f; };
    s.tape = take;
    s.run (2 * kWarmBlocks);
    CHECK_THAT (worstGap (s.masterL, [&] (int n) { return kCentrePan * take (n - s.latency()); },
                          from + kBlock, s.position), WithinAbs (0.0, 1.0e-6));
    CHECK (s.ran == 0);
    CHECK (s.ranUnpredicted + s.idleUnpredicted == 0);
}

TEST_CASE ("The chain fades out with the input its level fell on, and then rests",
           "[channel-strip][tape-return][rest]")
{
    Setup setup;
    setup.stage = true;
    setup.oversampling = 2;
    setup.compensation = 300;
    Strip faded { setup }, kept { setup };
    for (auto* s : { &faded, &kept })
    {
        s->compressHard();
        s->input = tone (400.0, 0.5f);
        s->run (kWarmBlocks);
    }
    REQUIRE (faded.strip.getCurrentGrDb() < -6.0f);
    faded.chainLevel = 0.0f;
    faded.run (kWarmBlocks);
    kept.run (kWarmBlocks);

    // The level moves in time with the input: what was already in the chain's
    // delays still plays in full, and the fade follows it out.
    const int late = faded.latency();
    const auto fading = [&] (int n)
    {
        const int into = n - late - kWarm + 1;
        return kept.masterL[(std::size_t) n] * (1.0f - (float) std::clamp (into, 0, kFade) / (float) kFade);
    };
    CHECK_THAT (worstGap (faded.masterL, at (kept.masterL), 0, kWarm + late), WithinAbs (0.0, 0.0));
    CHECK_THAT (worstGap (faded.masterL, fading, kWarm, faded.position), WithinAbs (0.0, 1.0e-4));
    CHECK_THAT (peakIn (faded.masterL, kWarm + late + kFade, faded.position), WithinAbs (0.0, 0.0));
    CHECK (faded.strip.getLastProcessedSamples() == 0);
    CHECK_THAT (faded.strip.getCurrentGrDb(), WithinAbs (0.0, 0.0));
}

TEST_CASE ("A chain that rested behind the tape return comes back holding nothing",
           "[channel-strip][tape-return][rest]")
{
    Setup setup;
    setup.stage = true;
    setup.oversampling = 2;
    setup.compensation = 4000;
    Strip s { setup };
    s.compressHard();
    const Signal loud = tone (1000.0, 0.5f);
    const Signal quiet = tone (1000.0, 1.0e-3f);
    static constexpr int kLoudBlocks = 100;
    static constexpr int kRestBlocks = 100;
    static constexpr int kBackAt = (kLoudBlocks + kRestBlocks) * kBlock;
    s.input = [loud] (int n) { return n < kBackAt ? loud (n) : 0.0f; };
    s.run (kLoudBlocks);
    REQUIRE (peakIn (s.masterL, 0, s.position) > 0.02f);
    REQUIRE (s.strip.getCurrentGrDb() < -6.0f);
    s.chainLevel = 0.0f;
    s.run (kRestBlocks);
    REQUIRE (s.strip.getLastProcessedSamples() == 0);

    s.chainLevel = 1.0f;
    s.deepestGrDb = 0.0f;
    SECTION ("its delays play none of the input from before")
    {
        s.run (100);
        CHECK_THAT (peakIn (s.masterL, kBackAt, s.position), WithinAbs (0.0, 1.0e-4));
    }
    SECTION ("its compressor starts with no gain reduction")
    {
        s.params.comp.set (CompParamId::VcaThreshold, -20.0f);
        s.input = quiet;
        s.run (100);
        CHECK (s.strip.getLastProcessedSamples() == kBlock);
        CHECK (peakIn (s.masterL, s.position - kBlock, s.position) > 1.0e-4f);
        CHECK_THAT (s.deepestGrDb, WithinAbs (0.0, 0.1));
    }
}

TEST_CASE ("A chain wanted by PRINT or a key runs unheard behind the tape return",
           "[channel-strip][tape-return]")
{
    enum class Reader { print, key };
    const Reader reader = GENERATE (Reader::print, Reader::key);
    const bool stereo = GENERATE (false, true);
    CAPTURE ((int) reader, stereo);
    Setup setup;
    setup.stereo = stereo;
    setup.stage = true;

    Strip s { setup }, chain { setup };
    for (auto* each : { &s, &chain })
    {
        each->compressHard();
        each->input = tone (400.0, 0.5f);
        each->strip.setNeedsProcessedMono (reader == Reader::print);
        each->strip.setKeyTapWanted (reader == Reader::key);
    }
    s.chainLevel = 0.0f;
    const Signal programme = tone (110.0, 0.25f);
    s.tape = [programme] (int n) { return n < kWarm ? 0.0f : programme (n); };
    s.run (2 * kWarmBlocks);
    chain.run (2 * kWarmBlocks);

    CHECK (s.ran == 2 * kWarmBlocks);
    CHECK_THAT (s.strip.getCurrentGrDb(), WithinAbs (chain.strip.getCurrentGrDb(), 0.0));
    const auto& wanted = reader == Reader::print ? s.printL : s.keyL;
    const auto& reference = reader == Reader::print ? chain.printL : chain.keyL;
    REQUIRE (peakIn (reference, kFade, kWarm) > 0.01f);
    CHECK_THAT (worstGap (wanted, at (reference), 0, kWarm), WithinAbs (0.0, 0.0));

    const int late = s.latency();
    CHECK_THAT (peakIn (s.masterL, 0, kWarm + late), WithinAbs (0.0, 0.0));
    CHECK_THAT (worstGap (s.masterL, [&] (int n) { return kCentrePan * programme (n - late); },
                          kWarm + late, s.position), WithinAbs (0.0, 1.0e-6));
}

TEST_CASE ("The chain's gate opens on the output of the very input it came in with",
           "[channel-strip][tape-return]")
{
    const int insertLatency = GENERATE (-1, 96);
    CAPTURE (insertLatency);
    Setup setup;
    setup.stage = true;
    setup.compensation = 100;
    setup.insertLatency = insertLatency;
    Strip gated { setup }, open { setup };
    // Something is keyed from the strip, so its chain runs behind a shut gate.
    for (auto* s : { &gated, &open })
    {
        s->input = tone (400.0, 0.25f);
        s->strip.setKeyTapWanted (true);
    }
    static constexpr int kOpenAt = kWarm + 21;
    static constexpr int kShutAt = kOpenAt + 700;
    const auto gate = [] (int n) { return n >= kOpenAt && n < kShutAt ? 1.0f : 0.0f; };
    gated.chainLevel = 0.0f;
    gated.chainGate = gate;
    gated.tape = tone (110.0, 0.25f);
    gated.run (2 * kWarmBlocks);
    open.run (2 * kWarmBlocks);

    const int late = gated.latency();
    const auto expected = [&] (int n)
    {
        return open.masterL[(std::size_t) n] * gate (n - late) + kCentrePan * gated.tape (n - late);
    };
    REQUIRE (peakIn (open.masterL, kWarm, open.position) > 0.1f);
    CHECK_THAT (worstGap (gated.masterL, expected, kFade, gated.position), WithinAbs (0.0, 1.0e-6));
}

TEST_CASE ("A strip that is cut drops its tape return and never plays it later",
           "[channel-strip][tape-return][mute]")
{
    enum class Cut { mutedOrSoloedOut, noInput };
    const Cut cut = GENERATE (Cut::mutedOrSoloedOut, Cut::noInput);
    const float chainLevel = GENERATE (1.0f, 0.0f);
    CAPTURE ((int) cut, chainLevel);
    Setup setup;
    setup.compensation = 2000;
    Strip s { setup };
    s.chainLevel = chainLevel;

    // The return still sounds up to the last block of the cut, so the strip
    // would have 2000 samples of it to play.
    static constexpr int kCutBlocks = 8;
    static constexpr int kBack = kWarm + kCutBlocks * kBlock;
    static constexpr int kAgain = kBack + 2 * kWarm;
    const Signal programme = tone (110.0, 0.25f);
    s.tape = [programme] (int n) { return n < kBack || n >= kAgain ? programme (n) : 0.0f; };
    s.run (kWarmBlocks);
    REQUIRE (peakIn (s.masterL, 0, kWarm) > 0.1f);

    if (cut == Cut::noInput) s.hasInput = false;
    else                     s.passes = false;
    s.run (kCutBlocks);
    CHECK_THAT (peakIn (s.masterL, kWarm, kBack), WithinAbs (0.0, 0.0));
    CHECK_THAT (peakIn (s.masterR, kWarm, kBack), WithinAbs (0.0, 0.0));

    s.hasInput = s.passes = true;
    s.run (4 * kWarmBlocks);
    CHECK_THAT (peakIn (s.masterL, kBack, kAgain + setup.compensation), WithinAbs (0.0, 0.0));
    CHECK_THAT (peakIn (s.masterR, kBack, kAgain + setup.compensation), WithinAbs (0.0, 0.0));
    CHECK_THAT (worstGap (s.masterL, [&] (int n) { return kCentrePan * programme (n - setup.compensation); },
                          kAgain + setup.compensation + kFade + kBlock, s.position), WithinAbs (0.0, 1.0e-6));
}

TEST_CASE ("Buses, aux sends and the stem tap carry the tape return",
           "[channel-strip][tape-return][routing]")
{
    const bool stereo = GENERATE (false, true);
    CAPTURE (stereo);
    Setup setup;
    setup.stereo = stereo;
    setup.stage = true;
    Strip s { setup };
    s.input = tone (400.0, 0.5f);
    s.tape = tone (110.0, 0.25f);
    s.chainLevel = 0.0f;
    s.params.liveFaderDb.store (-20.0f);
    s.params.busAssign[2].store (true);
    s.params.liveAuxSendDb[0].store (-20.0f);
    s.params.liveAuxSendDb[1].store (-20.0f);
    s.params.auxSendPreFader[1].store (true);
    s.run (2 * kWarmBlocks);

    const int late = s.latency();
    const auto gap = [&] (const Samples& left, const Samples& right, float gain)
    {
        gain *= kCentrePan;
        return std::max (
            worstGap (left,  [&] (int n) { return gain * s.tape (n - late); },      kWarm, s.position),
            worstGap (right, [&] (int n) { return gain * s.tapeSideR (n - late); }, kWarm, s.position));
    };
    CHECK_THAT (gap (s.busL[2], s.busR[2], 0.1f), WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (gap (s.stemL, s.stemR, 0.1f), WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (gap (s.auxL[0], s.auxR[0], 0.01f), WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (gap (s.auxL[1], s.auxR[1], 0.1f), WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (peakIn (s.busL[0], 0, s.position), WithinAbs (0.0, 0.0));
    // A bus takes the strip off the master.
    CHECK_THAT (peakIn (s.masterL, 0, s.position), WithinAbs (0.0, 0.0));
}

TEST_CASE ("A strip's chain prediction matches its next block with a tape return",
           "[channel-strip][tape-return][multicore]")
{
    const Signal programme = tone (110.0, 0.25f);
    Setup setup;
    setup.stage = true;
    setup.compensation = 300;

    SECTION ("a return keeps a chain at full level running through its tail, and then lets it rest")
    {
        Strip s { setup };
        static constexpr int kTapeAt = 10 * kBlock;
        static constexpr int kTapeEnd = kTapeAt + 20 * kBlock;
        s.tape = [programme] (int n) { return n >= kTapeAt && n < kTapeEnd ? programme (n) : 0.0f; };
        s.run (10);
        CHECK (s.ran == 0);
        s.run (20);
        CHECK (s.ran == 20);
        s.run (10 * kWarmBlocks);
        CHECK (s.ran > 20 + setup.compensation / kBlock);
        CHECK (s.strip.getLastProcessedSamples() == 0);
        CHECK (s.ranUnpredicted == 0);
        CHECK (s.idleUnpredicted == 0);
    }

    SECTION ("a chain at level 0 stays idle whatever its input and insert, until it is wanted")
    {
        const int insertLatency = GENERATE (-1, 96);
        setup.insertLatency = insertLatency;
        Strip s { setup };
        s.input = tone (400.0, 0.5f);
        s.tape = programme;
        s.chainLevel = 0.0f;
        s.run (kWarmBlocks);
        CHECK (s.ran == 0);
        s.strip.setNeedsProcessedMono (true);
        s.run (4);
        s.strip.setNeedsProcessedMono (false);
        CHECK (s.ran == 4);
        s.run (4);
        s.strip.setKeyTapWanted (true);
        s.run (4);
        s.strip.setKeyTapWanted (false);
        s.run (4);
        CHECK (s.ran == 8);
        CHECK (s.ranUnpredicted == 0);
        CHECK (s.idleUnpredicted == 0);
    }

    SECTION ("a chain whose level or gate opens runs from that block")
    {
        const bool byGate = GENERATE (false, true);
        Strip s { setup };
        s.input = tone (400.0, 0.5f);
        s.tape = programme;
        s.chainLevel = 0.0f;
        s.run (kWarmBlocks);
        if (byGate) s.chainGate = [] (int) { return 1.0f; };
        else        s.chainLevel = 1.0f;
        s.run (kWarmBlocks);
        CHECK (s.ran == kWarmBlocks);
        CHECK (s.ranUnpredicted == 0);
        CHECK (s.idleUnpredicted == 0);
    }

    SECTION ("a muted strip and one with no input stay idle under a return")
    {
        Strip s { setup };
        s.tape = programme;
        s.passes = false;
        s.run (4);
        s.passes = true;
        s.hasInput = false;
        s.run (4);
        CHECK (s.ran == 0);
        CHECK (s.idleUnpredicted == 0);
    }

    SECTION ("a chain whose level fell is never taken for idle while it runs")
    {
        Strip s { setup };
        s.input = tone (400.0, 0.5f);
        s.tape = programme;
        s.run (kWarmBlocks);
        s.chainLevel = 0.0f;
        // Until the level has been down for as long as the longest delay a
        // strip can have, the prediction may still say that the chain runs.
        s.run (2 * ChannelStrip::kMaxPdcSamples / kBlock);
        CHECK (s.strip.getLastProcessedSamples() == 0);
        CHECK (s.ranUnpredicted == 0);
        s.idleUnpredicted = 0;
        s.run (4);
        CHECK (s.idleUnpredicted == 0);
    }
}

TEST_CASE ("A block given no tape return plays as on a strip that never had one",
           "[channel-strip][tape-return]")
{
    const float chainLevel = GENERATE (1.0f, 0.0f);
    CAPTURE (chainLevel);
    Setup setup;
    setup.stage = true;
    setup.compensation = 100;
    Strip once { setup }, never { setup };
    never.hasTape = false;
    once.hasTape = false;
    for (auto* s : { &once, &never })
    {
        s->compressHard();
        s->input = tone (400.0, 0.5f);
        s->run (kWarmBlocks);
    }
    once.tape = tone (110.0, 0.25f);
    once.chainLevel = chainLevel;
    once.hasTape = true;
    once.block();
    once.hasTape = false;
    once.run (kWarmBlocks);
    never.run (kWarmBlocks + 1);

    const int late = once.latency();
    const int from = kWarm + late;
    const int to = from + kBlock;
    CHECK_THAT (worstGap (once.masterL, at (never.masterL), 0, from), WithinAbs (0.0, 0.0));
    REQUIRE (worstGap (once.masterL, at (never.masterL), from, to) > 0.05f);
    if (chainLevel >= 1.0f)
        CHECK_THAT (worstGap (once.masterL, plusReturn (never.masterL, once.tape, late, kCentrePan), from, to),
                    WithinAbs (0.0, 1.0e-6));
    // A level that was down for the block takes one fade to come back.
    const int settled = chainLevel >= 1.0f ? to : to + kFade;
    CHECK_THAT (worstGap (once.masterL, at (never.masterL), settled, once.position), WithinAbs (0.0, 0.0));
    CHECK (once.ran == never.ran);
}
