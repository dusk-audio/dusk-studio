#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/ChannelStrip.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>

using Catch::Matchers::WithinAbs;
using duskstudio::ChannelStrip;

namespace
{
constexpr int kBlock = 64;
constexpr double kRate = 48000.0;
// The 20 ms the chain's output has to stay quiet before the strip rests.
constexpr int kHoldBlocks = 960 / kBlock;
using Block = std::array<float, kBlock>;

const Block kSilence {};

Block toneBlock (float amplitude)
{
    Block block {};
    for (std::size_t i = 0; i < block.size(); ++i)
        block[i] = amplitude * (float) std::sin (6.283185307179586 * (double) i / 16.0);
    return block;
}

// A level just over the meter floor a strip rests under: as one strip's input
// it keeps that strip's chain running through a stretch another strip rests
// in.
Block awakeBlock()
{
    Block block {};
    for (std::size_t i = 0; i < block.size(); ++i)
        block[i] = (i % 2 == 0) ? 3.0e-5f : -3.0e-5f;
    return block;
}

float peakOf (const Block& block)
{
    float peak = 0.0f;
    for (const auto v : block) peak = std::max (peak, std::abs (v));
    return peak;
}

struct Strip
{
    duskstudio::ChannelStripParams params;
    ChannelStrip strip;

    Block masterL {}, masterR {};
    std::array<Block, ChannelStrip::kNumBuses> busL {}, busR {};
    std::array<Block, ChannelStrip::kNumAuxSends> auxL {}, auxR {};
    std::array<float*, ChannelStrip::kNumBuses> busLPtrs {}, busRPtrs {};
    std::array<float*, ChannelStrip::kNumAuxSends> auxLPtrs {}, auxRPtrs {};

    explicit Strip (int oversampling = 1)
    {
        strip.bind (params);
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
        strip.prepare (kRate, kBlock, oversampling);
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

    // One block; the master pair then holds this block alone.
    void block (const float* inL, const float* inR, juce::MidiBuffer& midi, bool isMidi,
                bool passByGate = true)
    {
        masterL.fill (0.0f);
        masterR.fill (0.0f);
        strip.processAndAccumulate (inL, inR, midi, isMidi,
                                    masterL.data(), masterR.data(),
                                    busLPtrs, busRPtrs, auxLPtrs, auxRPtrs,
                                    kBlock, passByGate);
    }

    void audioBlock (const Block& in)
    {
        juce::MidiBuffer none;
        block (in.data(), nullptr, none, false);
    }

    float masterPeak() const { return std::max (peakOf (masterL), peakOf (masterR)); }
};

void loadUtility (Strip& s)
{
    std::string error;
    REQUIRE (s.strip.loadBuiltin ("dusk.builtin.utility", error));
}
} // namespace

TEST_CASE ("A strip with a plug-in rests its chain once the plug-in's output has been silent for the tail",
           "[channel-strip][rest][issue-1015]")
{
    Strip s;
    loadUtility (s);
    const Block tone = toneBlock (0.25f);

    // Nothing has played: the plug-in runs and hands over silence, and the
    // chain rests from the first block.
    for (int b = 0; b < 4; ++b)
    {
        s.audioBlock (kSilence);
        REQUIRE (s.strip.chainRestedLastBlock());
        REQUIRE (s.strip.getLastProcessedSamples() == kBlock);
        REQUIRE (s.masterPeak() <= 0.0f);
    }

    float sounding = 0.0f;
    for (int b = 0; b < 40; ++b)
    {
        s.audioBlock (tone);
        REQUIRE_FALSE (s.strip.chainRestedLastBlock());
        sounding = s.masterPeak();
    }
    REQUIRE (sounding > 0.05f);

    // The tail: every block of it runs the chain, and the strip rests only
    // after its output has been quiet for the hold, so nothing still sounding
    // is cut.
    int tailBlocks = 0, quietInRow = 0;
    for (int b = 0; b < 400; ++b)
    {
        s.audioBlock (kSilence);
        if (s.strip.chainRestedLastBlock()) break;
        ++tailBlocks;
        quietInRow = s.masterPeak() <= 2.0e-5f ? quietInRow + 1 : 0;
    }
    REQUIRE (s.strip.chainRestedLastBlock());
    REQUIRE (tailBlocks >= kHoldBlocks);
    REQUIRE (quietInRow >= kHoldBlocks);
    REQUIRE (s.masterPeak() <= 0.0f);

    // Still the plug-in's block, every block it rests.
    for (int b = 0; b < 8; ++b)
    {
        s.audioBlock (kSilence);
        REQUIRE (s.strip.chainRestedLastBlock());
        REQUIRE (s.strip.getLastProcessedSamples() == kBlock);
    }

    s.audioBlock (tone);
    REQUIRE_FALSE (s.strip.chainRestedLastBlock());
    REQUIRE (s.masterPeak() > 0.05f);
}

TEST_CASE ("Quiet insert audio reaches the mix and PRINT through the strip EQ",
           "[channel-strip][rest][issue-1015]")
{
    const bool stereo = GENERATE (false, true);
    const bool print = GENERATE (false, true);
    Strip s;
    loadUtility (s);
    s.strip.setNeedsProcessedMono (print);
    s.params.hfGainDb.store (15.0f);
    s.params.hfFreq.store (2000.0f);
    s.params.eqEnabled.store (true);
    Block tone {};
    for (std::size_t i = 0; i < tone.size(); ++i)
        tone[i] = 8.0e-6f * (float) std::sin (1.5707963267948966 * (double) i);
    juce::MidiBuffer none;
    for (int b = 0; b < 200; ++b)
        s.block (tone.data(), stereo ? tone.data() : nullptr, none, false);
    REQUIRE (s.masterPeak() > 2.0e-5f);
    if (print)
    {
        const auto* processed = s.strip.getLastProcessedMono();
        REQUIRE (processed != nullptr);
        REQUIRE (*std::max_element (processed, processed + kBlock) > 3.0e-5f);
    }
}

TEST_CASE ("An instrument strip with no note played rests its chain",
           "[channel-strip][rest][midi][issue-1015]")
{
    Strip s;
    std::string error;
    REQUIRE (s.strip.loadBuiltin ("dusk.builtin.synth", error));
    juce::MidiBuffer none;
    float peak = 0.0f, processedPeak = 0.0f;
    int rested = 0;
    for (int b = 0; b < 200; ++b)
    {
        s.block (nullptr, nullptr, none, true);
        peak = std::max (peak, s.masterPeak());
        if (const auto* processed = s.strip.getLastProcessedMono())
            for (int i = 0; i < kBlock; ++i)
                processedPeak = std::max (processedPeak, std::abs (processed[i]));
        rested += s.strip.chainRestedLastBlock() ? 1 : 0;
    }
    INFO ("master peak " << peak << ", processed peak " << processedPeak << ", rested " << rested << " of 200");
    REQUIRE (rested >= 150);
    REQUIRE (s.strip.chainRestedLastBlock());

    SECTION ("boosting the EQ wakes the chain when the shaped noise exceeds the floor")
    {
        s.params.hmGainDb.store (15.0f);
        s.params.hmFreq.store (5000.0f);
        s.params.hfGainDb.store (15.0f);
        s.params.hfFreq.store (2000.0f);
        s.params.eqEnabled.store (true);
        float boosted = 0.0f;
        for (int b = 0; b < 200; ++b)
        {
            s.block (nullptr, nullptr, none, true);
            boosted = std::max (boosted, s.masterPeak());
        }
        REQUIRE (boosted > 1.0e-5f);
    }

    SECTION ("compressor makeup keeps the chain running on quiet input")
    {
        s.params.compEnabled.store (true);
        s.params.comp.set (duskstudio::CompParamId::OptoGain, 70.0f);
        s.block (nullptr, nullptr, none, true);
        REQUIRE_FALSE (s.strip.chainRestedLastBlock());
    }
}

TEST_CASE ("A plug-in strip drains the last delayed block before resting",
           "[channel-strip][rest][pdc][issue-1015]")
{
    const bool stereo = GENERATE (false, true);
    Strip s;
    loadUtility (s);
    static constexpr int delayBlocks = 32;
    s.strip.setPdcCompensationSamples (delayBlocks * kBlock);
    juce::MidiBuffer none;
    const auto play = [&] (const Block& input)
    {
        s.block (input.data(), stereo ? input.data() : nullptr, none, false);
    };

    play (toneBlock (0.25f));
    for (int b = 1; b < delayBlocks; ++b)
    {
        REQUIRE_THAT (s.masterPeak(), WithinAbs (0.0, 1.0e-5));
        play (kSilence);
    }
    REQUIRE_THAT (s.masterPeak(), WithinAbs (0.0, 1.0e-5));
    play (kSilence);
    REQUIRE (s.masterPeak() > 0.05f);
}

TEST_CASE ("Muting a resting plug-in strip parks the fader before its next sound",
           "[channel-strip][rest][mute][issue-1015]")
{
    const bool stereo = GENERATE (false, true);
    Strip s;
    loadUtility (s);
    juce::MidiBuffer none;
    const auto play = [&] (const Block& input, bool passing)
    {
        s.block (input.data(), stereo ? input.data() : nullptr, none, false, passing);
    };
    const Block tone = toneBlock (0.25f);
    for (int b = 0; b < 40; ++b)
        play (tone, true);
    const float fullPeak = s.masterPeak();
    REQUIRE (fullPeak > 0.05f);
    for (int b = 0; b < 400 && ! s.strip.chainRestedLastBlock(); ++b)
        play (kSilence, true);
    REQUIRE (s.strip.chainRestedLastBlock());
    s.strip.setNeedsProcessedMono (true);
    for (int b = 0; b <= kHoldBlocks; ++b)
        play (kSilence, false);
    play (tone, true);
    REQUIRE (s.masterPeak() > 0.0f);
    REQUIRE (s.masterPeak() < 0.1f * fullPeak);
}

TEST_CASE ("A hardware insert, a freeze render and an unloaded plug-in slot do not rest on the insert's output",
           "[channel-strip][rest][issue-1015]")
{
    SECTION ("a freeze render takes every block")
    {
        Strip s;
        loadUtility (s);
        Block captureL {}, captureR {};
        s.strip.setFreezeCapture (captureL.data(), captureR.data());
        for (int b = 0; b < 4; ++b)
        {
            s.audioBlock (kSilence);
            REQUIRE_FALSE (s.strip.chainRestedLastBlock());
        }
        s.strip.setFreezeCapture (nullptr, nullptr);
        s.audioBlock (kSilence);
        // The chain ran through the capture, so its tail counts from here.
        for (int b = 0; b < 4 * kHoldBlocks && ! s.strip.chainRestedLastBlock(); ++b)
            s.audioBlock (kSilence);
        REQUIRE (s.strip.chainRestedLastBlock());
    }

    SECTION ("a plug-in slot with nothing loaded never rests")
    {
        Strip s;
        for (int b = 0; b < 4 * kHoldBlocks; ++b)
        {
            s.audioBlock (kSilence);
            REQUIRE_FALSE (s.strip.chainRestedLastBlock());
        }
    }

    SECTION ("a hardware insert never rests")
    {
        Strip s;
        duskstudio::HardwareInsertParams hardware;
        s.strip.bindHardwareInsert (hardware);
        s.strip.insertMode.store (ChannelStrip::kInsertHardware, std::memory_order_release);
        for (int b = 0; b < 4 * kHoldBlocks; ++b)
        {
            s.audioBlock (kSilence);
            REQUIRE_FALSE (s.strip.chainRestedLastBlock());
        }
    }
}

// `rested` gets silence where `kept` gets a level at the meter floor that
// still keeps its chain running. Once both play the same tone again their
// outputs have to match to within what that level leaves in the kept strip's
// filters: the rested strip dropped nothing it still owed, replays nothing
// stale, and comes back at the same delay. (A delay retargeted during the rest
// is the processed-buffer case in pdc_math.cpp.)
TEST_CASE ("A strip woken from a rest behind its plug-in mixes like one kept running",
           "[channel-strip][rest][pdc][issue-1015]")
{
    const int oversampling = GENERATE (1, 4);
    const int pdc = GENERATE (0, 300);
    const int restBlocks = GENERATE (150, 600);

    Strip rested { oversampling }, kept { oversampling };
    loadUtility (rested);
    loadUtility (kept);
    rested.strip.setPdcCompensationSamples (pdc);
    kept.strip.setPdcCompensationSamples (pdc);

    const Block tone = toneBlock (0.25f);
    const Block awake = awakeBlock();

    for (int b = 0; b < 60; ++b)
    {
        rested.audioBlock (tone);
        kept.audioBlock (tone);
    }

    int restedCount = 0, keptCount = 0;
    float leak = 0.0f;
    for (int b = 0; b < restBlocks; ++b)
    {
        rested.audioBlock (kSilence);
        kept.audioBlock (awake);
        if (rested.strip.chainRestedLastBlock())
        {
            ++restedCount;
            leak = std::max (leak, rested.masterPeak());
        }
        keptCount += kept.strip.chainRestedLastBlock() ? 1 : 0;
    }
    INFO ("oversampling " << oversampling << ", pdc " << pdc << ", " << restBlocks
          << " silent blocks");
    REQUIRE (restedCount > 0);
    REQUIRE (keptCount == 0);
    REQUIRE_THAT (leak, WithinAbs (0.0, 0.0));

    float peak = 0.0f, worst = 0.0f;
    for (int b = 0; b < 60; ++b)
    {
        rested.audioBlock (tone);
        kept.audioBlock (tone);
        REQUIRE_FALSE (rested.strip.chainRestedLastBlock());
        peak = std::max (peak, kept.masterPeak());
        for (std::size_t i = 0; i < kBlock; ++i)
        {
            worst = std::max (worst, std::abs (rested.masterL[i] - kept.masterL[i]));
            worst = std::max (worst, std::abs (rested.masterR[i] - kept.masterR[i]));
        }
    }
    INFO ("peak " << peak << ", worst gap " << worst);
    REQUIRE (peak > 0.05f);
    REQUIRE_THAT (worst, WithinAbs (0.0, 2.0e-4));
}

TEST_CASE ("A panic sent while an instrument strip rests reaches the instrument",
           "[channel-strip][rest][midi][multisample][issue-1015]")
{
   #if ! DUSKSTUDIO_HAS_MULTISAMPLE
    SKIP ("needs the multisample host to load an instrument into the strip");
   #else
    // Key 60 sounds half a second after it goes down, so the strip rests with
    // a note pending; key 62 sounds at once.
    const auto sfz = std::filesystem::temp_directory_path()
                   / ("dusk-strip-insert-rest-" + std::to_string (std::random_device{}()) + ".sfz");
    struct Remove
    {
        std::filesystem::path path;
        ~Remove() { std::error_code ec; std::filesystem::remove (path, ec); }
    } remove { sfz };
    {
        std::ofstream out (sfz);
        out << "<region> key=60 sample=*sine delay=0.5\n"
               "<region> key=62 sample=*sine\n";
    }

    const bool passes = GENERATE (true, false);
    const bool panic = GENERATE (true, false);
    INFO ("passing " << passes << ", panic " << panic);

    Strip s;
    std::string error;
    REQUIRE (s.strip.loadNativeMultisample (juce::File (sfz.string()), error));

    const auto midiBlock = [&s] (juce::MidiBuffer& midi, bool passByGate)
    {
        s.block (nullptr, nullptr, midi, true, passByGate);
    };
    juce::MidiBuffer none;

    juce::MidiBuffer down;
    down.addEvent (juce::MidiMessage::noteOn (1, 60, (std::uint8_t) 100), 0);
    midiBlock (down, passes);

    // A tenth of a second in, well before the note sounds, the strip rests.
    int restedBlocks = 0;
    for (int b = 0; b < 75; ++b)
    {
        midiBlock (none, passes);
        restedBlocks += s.strip.chainRestedLastBlock() ? 1 : 0;
    }
    REQUIRE (s.strip.chainRestedLastBlock());
    REQUIRE (restedBlocks >= 70);

    if (panic)
    {
        juce::MidiBuffer reset;
        for (int ch = 1; ch <= 16; ++ch)
            for (const int cc : { 64, 123, 120 })
                reset.addEvent (juce::MidiMessage::controllerEvent (ch, cc, 0), 0);
        midiBlock (reset, passes);
        REQUIRE (s.strip.chainRestedLastBlock());
    }

    // Past the half second, heard with the strip passing: the pending note
    // sounds unless the panic took it.
    float heard = 0.0f;
    bool restedWhileHeard = false;
    for (int b = 0; b < 450; ++b)
    {
        midiBlock (none, true);
        if (s.masterPeak() > 1.0e-4f)
        {
            heard = std::max (heard, s.masterPeak());
            restedWhileHeard = restedWhileHeard || s.strip.chainRestedLastBlock();
        }
    }
    REQUIRE_FALSE (restedWhileHeard);
    if (panic) REQUIRE_THAT (heard, WithinAbs (0.0, 0.0));
    else       REQUIRE (heard > 0.01f);

    if (panic)
    {
        // The next note is heard through the whole chain.
        juce::MidiBuffer next;
        next.addEvent (juce::MidiMessage::noteOn (1, 62, (std::uint8_t) 100), 0);
        midiBlock (next, true);
        float after = 0.0f;
        for (int b = 0; b < 20; ++b)
        {
            midiBlock (none, true);
            REQUIRE_FALSE (s.strip.chainRestedLastBlock());
            after = std::max (after, s.masterPeak());
        }
        REQUIRE (after > 0.01f);
    }
   #endif
}
