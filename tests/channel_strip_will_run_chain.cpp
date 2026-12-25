#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/ChannelStrip.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string>

// ChannelStrip::willRunChain is the engine's guess, made before a block, of
// whether the strip will run its chain in that block. These cases hold the
// guess to what processAndAccumulate then does, block by block, in the states
// the engine's multicore dispatch meets.

namespace
{
using Catch::Matchers::WithinAbs;
using duskstudio::ChannelStrip;

constexpr int kBlock = 64;
constexpr double kRate = 48000.0;
using Block = std::array<float, kBlock>;

Block toneBlock (float amplitude)
{
    Block block {};
    for (std::size_t i = 0; i < block.size(); ++i)
        block[i] = amplitude * (float) std::sin (6.283185307179586 * (double) i / 16.0);
    return block;
}

struct Strip
{
    duskstudio::ChannelStripParams params;
    duskstudio::HardwareInsertParams hardware;
    ChannelStrip strip;

    Block masterL {}, masterR {};
    std::array<Block, ChannelStrip::kNumBuses> busL {}, busR {};
    std::array<Block, ChannelStrip::kNumAuxSends> auxL {}, auxR {};
    std::array<float*, ChannelStrip::kNumBuses> busLPtrs {}, busRPtrs {};
    std::array<float*, ChannelStrip::kNumAuxSends> auxLPtrs {}, auxRPtrs {};
    juce::MidiBuffer midi;

    int ran = 0, skipped = 0;

    explicit Strip (int insertMode)
    {
        strip.bind (params);
        strip.bindHardwareInsert (hardware);
        strip.insertMode.store (insertMode, std::memory_order_release);
        strip.prepare (kRate, kBlock);
        for (std::size_t i = 0; i < busLPtrs.size(); ++i)
        {
            busLPtrs[i] = busL[i].data();
            busRPtrs[i] = busR[i].data();
        }
        for (std::size_t i = 0; i < auxLPtrs.size(); ++i)
        {
            auxLPtrs[i] = auxL[i].data();
            auxRPtrs[i] = auxR[i].data();
        }
    }

    // One block: the guess first, then the block itself, which has to agree.
    // Returns whether the chain ran.
    bool block (const float* inL, const float* inR, bool isMidi, bool passByGate,
                bool isFrozen = false, int numSamples = kBlock)
    {
        const bool predicted = strip.willRunChain (inL, inR, isMidi, numSamples, passByGate, isFrozen);
        strip.processAndAccumulate (inL, inR, midi, isMidi,
                                    masterL.data(), masterR.data(),
                                    busLPtrs, busRPtrs, auxLPtrs, auxRPtrs,
                                    numSamples, passByGate,
                                    nullptr, 0, nullptr, 0, isFrozen);
        const bool chainRan = strip.getLastProcessedSamples() > 0;
        INFO ("block " << (ran + skipped) << ": predicted " << predicted << ", chain ran " << chainRan);
        REQUIRE (predicted == chainRan);
        ++(chainRan ? ran : skipped);
        return chainRan;
    }

    // Blocks of the same input until the strip has been asleep for a few
    // blocks in a row, or the limit runs out. Returns the blocks that ran.
    int untilAsleep (const float* inL, const float* inR, bool isMidi = false, bool isFrozen = false)
    {
        int ranHere = 0, asleepInRow = 0;
        for (int b = 0; b < 2000 && asleepInRow < 4; ++b)
        {
            if (block (inL, inR, isMidi, true, isFrozen)) { ++ranHere; asleepInRow = 0; }
            else ++asleepInRow;
        }
        REQUIRE (asleepInRow == 4);
        return ranHere;
    }
};

const Block silence {};
} // namespace

TEST_CASE ("A strip's chain prediction matches its next block",
           "[channel-strip][multicore]")
{
    const Block tone = toneBlock (0.25f);

    SECTION ("an audio track with no input does not run")
    {
        Strip s { ChannelStrip::kInsertEmpty };
        for (int b = 0; b < 4; ++b)
            REQUIRE_FALSE (s.block (nullptr, nullptr, false, true));
    }

    SECTION ("silent input on an empty insert sleeps from the first block")
    {
        Strip s { ChannelStrip::kInsertEmpty };
        REQUIRE (s.untilAsleep (silence.data(), nullptr) == 0);
        s.untilAsleep (silence.data(), silence.data());
    }

    SECTION ("playing, then a silent tail, then asleep")
    {
        Strip s { ChannelStrip::kInsertEmpty };
        for (int b = 0; b < 8; ++b)
            REQUIRE (s.block (tone.data(), nullptr, false, true));
        // The tail runs on silent input until its output has been quiet for
        // the hold, and every block of it has to be predicted.
        REQUIRE (s.untilAsleep (silence.data(), nullptr) > 0);
        REQUIRE (s.block (tone.data(), nullptr, false, true));
    }

    SECTION ("a stereo track wakes on either side")
    {
        Strip s { ChannelStrip::kInsertEmpty };
        s.untilAsleep (silence.data(), silence.data());
        REQUIRE (s.block (silence.data(), tone.data(), false, true));
        s.untilAsleep (silence.data(), silence.data());
        REQUIRE (s.block (tone.data(), silence.data(), false, true));
    }

    SECTION ("monitored input far below the meter floor still runs")
    {
        Strip s { ChannelStrip::kInsertEmpty };
        s.untilAsleep (silence.data(), nullptr);
        const Block faint = toneBlock (1.0e-9f);
        REQUIRE (s.block (faint.data(), nullptr, false, true));
    }

   #if DUSKSTUDIO_HAS_DUSK_DSP
    SECTION ("the Brit spectrum follows the EQ pass even when the input meter is silent")
    {
        Strip s { ChannelStrip::kInsertEmpty };
        REQUIRE (s.block (tone.data(), nullptr, false, true));
        REQUIRE (s.strip.britEqSpectrum() != nullptr);
        REQUIRE (s.block (silence.data(), nullptr, false, true));
        REQUIRE (s.strip.britEqSpectrum() != nullptr);
        s.untilAsleep (silence.data(), nullptr);
        REQUIRE (s.strip.britEqSpectrum() == nullptr);
        REQUIRE (s.block (tone.data(), tone.data(), false, true));
        REQUIRE (s.strip.britEqSpectrum() != nullptr);
        REQUIRE_FALSE (s.block (tone.data(), tone.data(), false, false));
        REQUIRE (s.strip.britEqSpectrum() == nullptr);
        REQUIRE (s.block (tone.data(), tone.data(), false, true, true));
        REQUIRE (s.strip.britEqSpectrum() == nullptr);
    }

    SECTION ("an oversampled strip holds its tail for the filters' latency")
    {
        Strip s { ChannelStrip::kInsertEmpty };
        s.strip.prepare (kRate, kBlock, 4);
        REQUIRE (s.strip.getOversamplingLatencySamples() > 0);
        for (int b = 0; b < 4; ++b)
            REQUIRE (s.block (tone.data(), nullptr, false, true));
        REQUIRE (s.untilAsleep (silence.data(), nullptr) > 0);
    }
   #endif

    SECTION ("an insert keeps the strip running on silence")
    {
        SECTION ("plug-in mode with nothing loaded")
        {
            Strip s { ChannelStrip::kInsertPlugin };
            for (int b = 0; b < 4; ++b)
                REQUIRE (s.block (silence.data(), nullptr, false, true));
        }
        SECTION ("a built-in unit loaded")
        {
            Strip s { ChannelStrip::kInsertPlugin };
            std::string error;
            REQUIRE (s.strip.loadBuiltin ("dusk.builtin.utility", error));
            for (int b = 0; b < 4; ++b)
                REQUIRE (s.block (silence.data(), nullptr, false, true));
        }
        SECTION ("a hardware insert")
        {
            Strip s { ChannelStrip::kInsertHardware };
            for (int b = 0; b < 4; ++b)
                REQUIRE (s.block (silence.data(), nullptr, false, true));
        }
    }

    SECTION ("muted or soloed out, the gate alone decides")
    {
        Strip s { ChannelStrip::kInsertEmpty };
        for (int b = 0; b < 4; ++b)
            REQUIRE_FALSE (s.block (tone.data(), nullptr, false, false));

        s.strip.setNeedsProcessedMono (true);
        REQUIRE (s.block (tone.data(), nullptr, false, false));
        s.strip.setNeedsProcessedMono (false);
        REQUIRE_FALSE (s.block (tone.data(), nullptr, false, false));

        std::array<float, kBlock> captureL {}, captureR {};
        s.strip.setFreezeCapture (captureL.data(), captureR.data());
        REQUIRE (s.block (tone.data(), nullptr, false, false));
        s.strip.setFreezeCapture (nullptr, nullptr);
        REQUIRE_FALSE (s.block (tone.data(), nullptr, false, false));
    }

    SECTION ("a hardware-insert ping runs a muted strip")
    {
        Strip s { ChannelStrip::kInsertHardware };
        REQUIRE_FALSE (s.block (silence.data(), nullptr, false, false));
        s.hardware.pingPending.store (true, std::memory_order_release);
        REQUIRE (s.block (silence.data(), nullptr, false, false));
    }

    SECTION ("routed to a bus and the aux sends only")
    {
        Strip s { ChannelStrip::kInsertEmpty };
        s.params.busAssign[0].store (true, std::memory_order_relaxed);
        for (int a = 0; a < ChannelStrip::kNumAuxSends; ++a)
            s.params.auxSendDb[(std::size_t) a].store (-6.0f, std::memory_order_relaxed);
        for (int b = 0; b < 4; ++b)
            REQUIRE (s.block (tone.data(), nullptr, false, true));
        REQUIRE (s.untilAsleep (silence.data(), nullptr) > 0);
    }

    SECTION ("a MIDI track runs only with something loaded to play")
    {
        Strip s { ChannelStrip::kInsertPlugin };
        REQUIRE_FALSE (s.block (nullptr, nullptr, true, true));
        REQUIRE_FALSE (s.block (nullptr, nullptr, true, false));
        std::string error;
        REQUIRE (s.strip.loadBuiltin ("dusk.builtin.utility", error));
        REQUIRE (s.block (nullptr, nullptr, true, true));
        REQUIRE (s.block (nullptr, nullptr, true, false));
    }

    SECTION ("an insert mode change is predicted across the crossfade")
    {
        Strip s { ChannelStrip::kInsertEmpty };
        s.untilAsleep (silence.data(), nullptr);
        s.strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
        REQUIRE (s.block (silence.data(), nullptr, false, true));
        s.strip.insertMode.store (ChannelStrip::kInsertEmpty, std::memory_order_release);
        REQUIRE (s.untilAsleep (silence.data(), nullptr) > 0);
    }

    SECTION ("a frozen track plays its render and sleeps on silence")
    {
        Strip s { ChannelStrip::kInsertEmpty };
        REQUIRE (s.block (tone.data(), tone.data(), false, true, true));
        REQUIRE (s.untilAsleep (silence.data(), silence.data(), false, true) > 0);
    }

    SECTION ("an empty or oversized block does not run")
    {
        Strip s { ChannelStrip::kInsertPlugin };
        REQUIRE_FALSE (s.block (tone.data(), nullptr, false, true, false, 0));
        std::array<float, 2 * kBlock> big {};
        for (std::size_t i = 0; i < big.size(); ++i) big[i] = 0.25f;
        REQUIRE_FALSE (s.block (big.data(), nullptr, false, true, false, 2 * kBlock));
    }
}

// A resting strip does not tick its gains. One that came back into the mix in
// the silence, as every track that starts later than Play does, or whose
// settings moved in it, still plays the next sound at its settings from the
// first sample, as a strip that had them all along does.
TEST_CASE ("A sound after a silence starts at the strip's settings",
           "[channel-strip][smoothing]")
{
    enum class Before { noInput, notPassing, itsFirstBlock, otherSettings };
    const Before before = GENERATE (Before::noInput, Before::notPassing,
                                    Before::itsFirstBlock, Before::otherSettings);
    const bool insert = GENERATE (false, true);
    const bool stereo = GENERATE (false, true);
    CAPTURE ((int) before, insert, stereo);

    const Block tone = toneBlock (0.25f);
    const auto nextSound = [&] (bool changes)
    {
        Strip s { insert ? ChannelStrip::kInsertPlugin : ChannelStrip::kInsertEmpty };
        std::string error;
        if (insert) REQUIRE (s.strip.loadBuiltin ("dusk.builtin.utility", error));
        const auto feed = [&] (const Block& in, bool passes)
        {
            s.block (in.data(), stereo ? in.data() : nullptr, false, passes);
        };
        const auto dial = [&s] (float faderDb, float pan, float sendDb, bool bus)
        {
            s.params.liveFaderDb.store (faderDb);
            s.params.livePan.store (pan);
            s.params.liveAuxSendDb[0].store (sendDb);
            s.params.busAssign[1].store (bus);
        };

        dial (-3.0f, 0.4f, -6.0f, true);
        if (changes && before == Before::otherSettings) dial (-40.0f, -1.0f, -100.0f, false);
        if (! changes || before != Before::itsFirstBlock)
        {
            for (int b = 0; b < 40; ++b) feed (tone, true);
            for (int b = 0; b < 200; ++b) feed (silence, true);
        }
        for (int b = 0; b < 40 && changes; ++b)
        {
            if (before == Before::noInput) s.block (nullptr, nullptr, false, true);
            else if (before == Before::notPassing) feed (silence, false);
        }
        dial (-3.0f, 0.4f, -6.0f, true);
        for (int b = 0; b < 200; ++b) feed (silence, true);
        REQUIRE (s.strip.chainRestedLastBlock());

        for (auto* output : { &s.masterL, &s.masterR, &s.busL[1], &s.busR[1], &s.auxL[0], &s.auxR[0] })
            output->fill (0.0f);
        feed (tone, true);
        return std::array<Block, 6> { s.masterL, s.masterR, s.busL[1], s.busR[1], s.auxL[0], s.auxR[0] };
    };

    const auto expected = nextSound (false);
    const auto actual = nextSound (true);
    float peak = 0.0f, worst = 0.0f;
    for (std::size_t c = 0; c < expected.size(); ++c)
        for (std::size_t i = 0; i < expected[c].size(); ++i)
        {
            peak = std::max (peak, std::abs (expected[c][i]));
            worst = std::max (worst, std::abs (expected[c][i] - actual[c][i]));
        }
    REQUIRE (peak > 0.1f);
    CHECK_THAT (worst, WithinAbs (0.0, 1.0e-6));
}

// Without input a strip parks its fader, and fades in when it next plays: the
// engine lifts that for playback that cuts into nothing.
TEST_CASE ("A strip told to skip its fade-in plays its first block at its settings",
           "[channel-strip][smoothing]")
{
    const bool skips = GENERATE (false, true);
    const bool fresh = GENERATE (false, true);
    CAPTURE (skips, fresh);
    const Block tone = toneBlock (0.25f);
    Strip s { ChannelStrip::kInsertEmpty };
    s.params.liveFaderDb.store (-3.0f);
    const auto peakOfBlock = [&]
    {
        s.masterL.fill (0.0f);
        s.masterR.fill (0.0f);
        s.block (tone.data(), nullptr, false, true);
        float peak = 0.0f;
        for (const float sample : s.masterL) peak = std::max (peak, std::abs (sample));
        return peak;
    };
    for (int b = 0; b < 40 && ! fresh; ++b) peakOfBlock();
    for (int b = 0; b < 40 && ! fresh; ++b) s.block (nullptr, nullptr, false, true);

    if (skips) s.strip.skipFadeIn();
    const float first = peakOfBlock();
    for (int b = 0; b < 40; ++b) peakOfBlock();
    const float settled = peakOfBlock();
    REQUIRE (settled > 0.05f);
    if (skips) CHECK (first > 0.95f * settled);
    else       CHECK (first < 0.1f * settled);
}

// A resting strip skips its chain, gate and all, but the gate goes on through
// the silence as it would running. A phrase under the threshold after a long
// gap then meets the gate shut, not open where the last loud block left it.
TEST_CASE ("A resting strip's noise gate shuts through the silence",
           "[channel-strip][gate]")
{
    enum class Gap { silentMono, silentStereo, noInput, insertMono, insertStereo };
    const Gap gap = GENERATE (Gap::silentMono, Gap::silentStereo, Gap::noInput,
                              Gap::insertMono, Gap::insertStereo);
    const bool gateOn = GENERATE (true, false);
    CAPTURE ((int) gap, gateOn);

    const bool insert = gap == Gap::insertMono || gap == Gap::insertStereo;
    const bool stereo = gap == Gap::silentStereo || gap == Gap::insertStereo;
    Strip s { insert ? ChannelStrip::kInsertPlugin : ChannelStrip::kInsertEmpty };
    if (insert)
    {
        std::string error;
        REQUIRE (s.strip.loadBuiltin ("dusk.builtin.utility", error));
    }
    s.params.gateEnabled.store (gateOn);
    s.params.gateThresholdDb.store (-40.0f);
    s.params.gateReleaseMs.store (500.0f);

    const auto feed = [&s, stereo] (const Block& in)
    {
        s.block (in.data(), stereo ? in.data() : nullptr, false, true);
    };
    const Block loud = toneBlock (0.25f);
    for (int b = 0; b < 8; ++b)
        feed (loud);

    // The hold and ten release times: 200 dB down, had the gate gone on running.
    const int gapBlocks = (int) std::ceil ((0.020 + 10 * 0.5) * kRate / kBlock);
    for (int b = 0; b < gapBlocks; ++b)
    {
        if (gap == Gap::noInput)
            s.block (nullptr, nullptr, false, true);
        else
            feed (silence);
    }
    if (gap != Gap::noInput)
        REQUIRE (s.strip.chainRestedLastBlock());

    // -60 dB, under the threshold and its hysteresis, for longer than the
    // fader takes to come back up after a gap with no input.
    const Block under = toneBlock (1.0e-3f);
    float peak = 0.0f;
    bool finite = true;
    for (int b = 0; b < 32; ++b)
    {
        s.masterL.fill (0.0f);
        s.masterR.fill (0.0f);
        feed (under);
        for (std::size_t i = 0; i < s.masterL.size(); ++i)
        {
            finite = finite && std::isfinite (s.masterL[i]) && std::isfinite (s.masterR[i]);
            peak = std::max ({ peak, std::abs (s.masterL[i]), std::abs (s.masterR[i]) });
        }
    }
    INFO ("peak " << peak);
    REQUIRE (finite);
    // A shut gate passes none of the tone. The chain's filters still play out
    // what they held when it came to rest, more than 100 dB down; an open gate
    // lets the tone through at about -64 dB.
    if (gateOn)
        CHECK (peak < 1.0e-5f);
    else
        CHECK (peak > 1.0e-4f);
}

// ChannelStrip::outputReachesMix says whether a render needs what the strip
// plays: whether it gets to the mix through a bus or a send that is in it, or
// to a stem of its own.
namespace
{
struct Routed : Strip
{
    static constexpr int kRampBlocks = 15;   // the strip's 20 ms ramps
    const Block tone = toneBlock (0.25f);
    std::array<bool, ChannelStrip::kNumBuses> busIn {};
    std::array<bool, ChannelStrip::kNumAuxSends> auxIn {};

    Routed() : Strip (ChannelStrip::kInsertEmpty) {}

    bool reaches() const { return strip.outputReachesMix (busIn, auxIn); }
    void play (int blocks) { for (int b = 0; b < blocks; ++b) block (tone.data(), nullptr, false, true); }
};
} // namespace

TEST_CASE ("A strip reaches the mix through a bus or a send that is in it, and its own stem always",
           "[channel-strip][routing]")
{
    Routed s;
    CHECK (s.reaches());                  // no bus: straight to the master
    s.params.busAssign[1] = true;
    CHECK_FALSE (s.reaches());
    s.params.busAssign[2] = true;
    s.busIn[0] = true;
    CHECK_FALSE (s.reaches());
    s.busIn[2] = true;
    CHECK (s.reaches());
    s.busIn[2] = false;

    s.auxIn[0] = s.auxIn[1] = true;
    CHECK_FALSE (s.reaches());
    s.params.liveAuxSendDb[3] = 0.0f;     // an aux that is out
    CHECK_FALSE (s.reaches());
    s.params.liveAuxSendDb[1] = -20.0f;
    CHECK (s.reaches());
    s.params.auxSendsBypassed = true;
    CHECK_FALSE (s.reaches());

    Block tapL {}, tapR {};
    s.strip.setStemCapture (tapL.data(), tapR.data());
    CHECK (s.reaches());
}

TEST_CASE ("A strip reaches the mix until a route or a send that was closed has faded out",
           "[channel-strip][routing]")
{
    Routed s;
    const auto fadesOut = [&s]
    {
        CHECK (s.reaches());
        s.play (1);
        CHECK (s.reaches());
        s.play (Routed::kRampBlocks);
        CHECK_FALSE (s.reaches());
    };

    SECTION ("from the master to a bus that is out")
    {
        s.play (Routed::kRampBlocks + 1);
        s.params.busAssign[0] = true;
        fadesOut();
    }
    SECTION ("from a bus that is in to one that is out")
    {
        s.busIn[1] = true;
        s.params.busAssign[1] = true;
        s.play (Routed::kRampBlocks + 1);
        s.params.busAssign[1] = false;
        s.params.busAssign[0] = true;
        fadesOut();
    }
    SECTION ("a send turned off, and the sends bypassed")
    {
        s.auxIn[2] = true;
        s.params.busAssign[0] = true;
        for (const bool bypass : { false, true })
        {
            CAPTURE (bypass);
            s.params.liveAuxSendDb[2] = 0.0f;
            s.play (Routed::kRampBlocks + 1);
            if (bypass) s.params.auxSendsBypassed = true;
            else        s.params.liveAuxSendDb[2] = duskstudio::ChannelStripParams::kAuxSendOffDb;
            fadesOut();
        }
    }
}
