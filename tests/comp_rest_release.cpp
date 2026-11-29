#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "dsp/BusStrip.h"
#include "dsp/ChannelStrip.h"
#include "dsp/CompStageAlign.h"
#include "session/Session.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <string>
#include <system_error>
#include <vector>

using duskstudio::BusParams;
using duskstudio::BusStrip;
using duskstudio::ChannelStrip;
using duskstudio::ChannelStripParams;
using duskstudio::CompParamId;
using duskstudio::CompStageClock;

// A strip or bus that rests on silence stops running its compressor. In a DAW
// Multi-Comp 2 runs on through the silence and lets go of its reduction, so
// the next phrase meets it released. These cases hold a strip or bus that may
// rest to one kept running through the same silence, block for block.
namespace
{
constexpr double kSr    = 48000.0;
constexpr int    kBlock = 64;
constexpr double kTwoPi = 6.283185307179586;

int secondsToBlocks (double seconds) { return (int) std::ceil (seconds * kSr / kBlock); }

// What a gain `db` short of the one kept running leaves on a tone of `peak`.
float gainGap (float peak, float db) { return peak * (1.0f - std::pow (10.0f, -db / 20.0f)); }

void fillTone (std::vector<float>& v, int block, float amp)
{
    for (int i = 0; i < kBlock; ++i)
        v[(std::size_t) i] = amp * (float) std::sin (kTwoPi * 997.0 * (double) (block * kBlock + i) / kSr);
}

enum class Source { Track, Insert, Instrument };

const char* nameOf (Source s)
{
    return s == Source::Track ? "audio track" : s == Source::Insert ? "insert plug-in" : "instrument";
}

// An instrument that plays exact silence between notes, so its strip rests on
// what it hands over.
struct SineInstrument
{
    std::filesystem::path path = std::filesystem::temp_directory_path()
        / ("dusk-comp-rest-" + std::to_string (std::random_device{}()) + ".sfz");
    SineInstrument() { std::ofstream (path) << "<region> key=57 sample=*sine\n"; }
    ~SineInstrument() { std::error_code ec; std::filesystem::remove (path, ec); }
};

struct StripRig
{
    ChannelStripParams params;
    ChannelStrip strip;
    std::vector<float> inL, inR, masterL, masterR, captureL, captureR;
    std::array<std::vector<float>, ChannelStrip::kNumBuses>    busL, busR;
    std::array<std::vector<float>, ChannelStrip::kNumAuxSends> auxL, auxR;
    std::array<float*, ChannelStrip::kNumBuses>    busLPtrs {}, busRPtrs {};
    std::array<float*, ChannelStrip::kNumAuxSends> auxLPtrs {}, auxRPtrs {};
    Source source;
    bool stereo;

    StripRig (const duskstudio::CompStageBlock* stage, Source src, bool twoChannels, bool keptAwake,
              const SineInstrument& instrument)
        : source (src), stereo (twoChannels || src == Source::Instrument)
    {
        for (auto* v : { &inL, &inR, &masterL, &masterR, &captureL, &captureR })
            v->assign ((std::size_t) kBlock, 0.0f);
        for (std::size_t i = 0; i < busL.size(); ++i)
        {
            busL[i].assign ((std::size_t) kBlock, 0.0f);
            busR[i].assign ((std::size_t) kBlock, 0.0f);
            busLPtrs[i] = busL[i].data();
            busRPtrs[i] = busR[i].data();
        }
        for (std::size_t i = 0; i < auxL.size(); ++i)
        {
            auxL[i].assign ((std::size_t) kBlock, 0.0f);
            auxR[i].assign ((std::size_t) kBlock, 0.0f);
            auxLPtrs[i] = auxL[i].data();
            auxRPtrs[i] = auxR[i].data();
        }
        // FET at its default 400 ms release, about 8 dB off the loud phrase.
        params.compEnabled.store (true);
        params.compMode.store (1);
        params.comp.set (CompParamId::FetThreshold, -4.0f);
        strip.bind (params);
        strip.setCompStage (stage);
        // An audio track's strip with an empty insert rests on silent input.
        // The one kept running holds an empty plug-in slot instead, which
        // never rests and plays its input as it is.
        strip.insertMode.store (src == Source::Track && ! keptAwake ? ChannelStrip::kInsertEmpty
                                                                     : ChannelStrip::kInsertPlugin);
        strip.prepare (kSr, kBlock);
        std::string error;
        if (src == Source::Insert)
            REQUIRE (strip.loadBuiltin ("dusk.builtin.utility", error));
       #if DUSKSTUDIO_HAS_MULTISAMPLE
        if (src == Source::Instrument)
            REQUIRE (strip.loadNativeMultisample (juce::File (instrument.path.string()), error));
       #else
        (void) instrument;
       #endif
        // A freeze capture takes every block, and changes nothing a strip
        // without a delay compensation plays.
        if (keptAwake && src != Source::Track)
            strip.setFreezeCapture (captureL.data(), captureR.data());
    }

    void block (juce::MidiBuffer& midi)
    {
        std::fill (masterL.begin(), masterL.end(), 0.0f);
        std::fill (masterR.begin(), masterR.end(), 0.0f);
        const bool midiSource = source == Source::Instrument;
        strip.processAndAccumulate (midiSource ? nullptr : inL.data(),
                                    midiSource || ! stereo ? nullptr : inR.data(),
                                    midi, midiSource, masterL.data(), masterR.data(),
                                    busLPtrs, busRPtrs, auxLPtrs, auxRPtrs, kBlock, true);
    }
};

struct Outcome
{
    float loudGrDb = 0.0f;
    float nextGrDb = 0.0f;
    float beforeRest = 0.0f;
    int restedAt = -1;
    bool restedBeforeMove = false;
    bool restedToTheEnd = false;
    bool keptRested = false;
    bool predictionHeld = true;
    float peak = 0.0f;
    float worst = 0.0f;
};

float worstGap (const std::vector<float>& aL, const std::vector<float>& aR,
                const std::vector<float>& bL, const std::vector<float>& bR, float& peakB)
{
    float gap = 0.0f;
    for (std::size_t i = 0; i < aL.size(); ++i)
    {
        // std::max passes a NaN over.
        if (! std::isfinite (aL[i] + aR[i] + bL[i] + bR[i]))
            return std::numeric_limits<float>::infinity();
        gap = std::max ({ gap, std::abs (aL[i] - bL[i]), std::abs (aR[i] - bR[i]) });
        peakB = std::max ({ peakB, std::abs (bL[i]), std::abs (bR[i]) });
    }
    return gap;
}

// The compressor's mode for the loud phrase, and a mode both strips switch
// to `at` seconds into the silence (none when negative).
struct ModeMove
{
    int from = 1;
    int to = -1;
    double at = 0.0;
};

// A loud phrase, `gapSeconds` of silence, then the next, through a strip that
// may rest and one kept running. The next phrase is compressed too, or stays
// under the threshold.
Outcome stripPhrases (Source source, bool stereo, double gapSeconds, bool nextCompressed, ModeMove move = {})
{
    ChannelStrip probe;
    ChannelStripParams probeParams;
    probe.bind (probeParams);
    probe.prepare (kSr, kBlock);
    CompStageClock clock;
    clock.prepare (kSr, probe.getCompressor (false).latencySamples());
    clock.snap (true);

    const SineInstrument instrument;
    StripRig rested (&clock.block(), source, stereo, false, instrument);
    StripRig kept (&clock.block(), source, stereo, true, instrument);
    const bool midiSource = source == Source::Instrument;
    for (auto* rig : { &rested, &kept })
    {
        rig->params.compMode.store (move.from);
        rig->params.comp.set (CompParamId::OptoPeakReduction, 60.0f);
    }

    const int loudBlocks = secondsToBlocks (0.75);
    const int gapBlocks  = secondsToBlocks (gapSeconds);
    const int nextAt     = loudBlocks + gapBlocks;
    const int moveAt     = move.to >= 0 ? loudBlocks + secondsToBlocks (move.at) : -1;
    Outcome out;
    for (int b = 0; b < nextAt + secondsToBlocks (0.5); ++b)
    {
        clock.advance (true, false, kBlock);
        if (b == moveAt)
        {
            out.restedBeforeMove = rested.strip.chainRestedLastBlock();
            for (auto* rig : { &rested, &kept })
                rig->params.compMode.store (move.to);
        }
        const bool loud = b < loudBlocks;
        const bool next = b >= nextAt;
        juce::MidiBuffer midi;
        if (b == 0)              midi.addEvent (juce::MidiMessage::noteOn (1, 57, (std::uint8_t) 127), 0);
        if (b == loudBlocks - 1) midi.addEvent (juce::MidiMessage::noteOff (1, 57), kBlock - 1);
        if (b == nextAt)
            midi.addEvent (juce::MidiMessage::noteOn (1, 57, (std::uint8_t) (nextCompressed ? 100 : 40)), 0);
        for (auto* rig : { &rested, &kept })
        {
            if (loud)       fillTone (rig->inL, b, 0.5f);
            else if (next) fillTone (rig->inL, b, nextCompressed ? 0.3f : 0.05f);
            else           std::fill (rig->inL.begin(), rig->inL.end(), 0.0f);
            for (int i = 0; i < kBlock; ++i)
                rig->inR[(std::size_t) i] = -0.5f * rig->inL[(std::size_t) i];
        }
        // The engine's guess at the resting strip's chain is what it then does.
        const bool predicted = rested.strip.willRunChain (midiSource ? nullptr : rested.inL.data(),
                                                          midiSource || ! stereo ? nullptr : rested.inR.data(),
                                                          midiSource, kBlock, true, false);
        juce::MidiBuffer keptMidi (midi);
        rested.block (midi);
        kept.block (keptMidi);
        if (source == Source::Track && predicted == rested.strip.chainRestedLastBlock())
            out.predictionHeld = false;

        float keptPeak = 0.0f;
        const float gap = worstGap (rested.masterL, rested.masterR, kept.masterL, kept.masterR, keptPeak);
        out.keptRested = out.keptRested || kept.strip.chainRestedLastBlock();
        if (loud)
            out.loudGrDb = std::min (out.loudGrDb, kept.strip.getCurrentGrDb());
        else if (next)
            out.nextGrDb = std::min (out.nextGrDb, kept.strip.getCurrentGrDb());
        if (! next)
        {
            if (out.restedAt < 0)
                out.beforeRest = std::max (out.beforeRest, gap);
            if (rested.strip.chainRestedLastBlock() && out.restedAt < 0)
                out.restedAt = b - loudBlocks;
            out.restedToTheEnd = rested.strip.chainRestedLastBlock();
        }
        else
        {
            out.peak = std::max (out.peak, keptPeak);
            out.worst = std::max (out.worst, gap);
        }
    }
    return out;
}

void requireLikeKept (const Outcome& out, float allowedDb)
{
    INFO ("GR on the loud phrase " << out.loudGrDb << " dB and the next " << out.nextGrDb << " dB, rested "
          << out.restedAt << " blocks into the silence; next phrase peak " << out.peak << ", worst gap "
          << out.worst << " against " << gainGap (out.peak, allowedDb));
    REQUIRE (out.loudGrDb < -6.0f);
    REQUIRE (out.beforeRest <= 1.0e-6f);
    REQUIRE_FALSE (out.keptRested);
    REQUIRE (out.predictionHeld);
    REQUIRE (out.peak > 1.0e-3f);
    REQUIRE (out.worst <= gainGap (out.peak, allowedDb) + 1.0e-6f);
}
} // namespace

TEST_CASE ("A strip whose compressor is still releasing does not rest on the silence",
           "[channel-strip][rest][compressor]")
{
    const auto source = GENERATE (Source::Track, Source::Insert, Source::Instrument);
   #if ! DUSKSTUDIO_HAS_MULTISAMPLE
    if (source == Source::Instrument) SKIP ("needs the multisample host to load an instrument into the strip");
   #endif
    const bool stereo = source != Source::Instrument && GENERATE (false, true);
    const bool nextCompressed = GENERATE (false, true);
    INFO (nameOf (source) << (stereo ? ", stereo" : ", mono")
          << (nextCompressed ? ", next phrase compressed" : ", next phrase under the threshold"));

    // Two seconds after the loud phrase FET is still letting go, so the strip
    // runs on: the next phrase meets the compressor where the one kept
    // running has it.
    const auto out = stripPhrases (source, stereo, 2.0, nextCompressed);
    requireLikeKept (out, 0.0f);
    REQUIRE (out.restedAt < 0);
}

TEST_CASE ("A strip whose compressor has let go rests, and meets the next phrase as one kept running",
           "[channel-strip][rest][compressor]")
{
    const auto source = GENERATE (Source::Track, Source::Instrument);
   #if ! DUSKSTUDIO_HAS_MULTISAMPLE
    if (source == Source::Instrument) SKIP ("needs the multisample host to load an instrument into the strip");
   #endif
    INFO (nameOf (source));

    // An idle strip still comes to rest, once FET has let go of its reduction
    // and run its settle on silence, 16 s. What it froze then is within a
    // hundredth of a dB of unity, and its slow populations, which only a
    // compressed phrase reads, leave under 0.02 dB more against a compressor
    // run on through the rest of the silence.
    const auto out = stripPhrases (source, false, 21.0, true);
    REQUIRE (out.nextGrDb < -3.0f);
    requireLikeKept (out, 0.03f);
    REQUIRE (out.restedAt >= secondsToBlocks (16.0));
    REQUIRE (out.restedAt < secondsToBlocks (20.0));
    REQUIRE (out.restedToTheEnd);
}

TEST_CASE ("A strip whose compressor's mode moved while it rested meets the next phrase as one kept running",
           "[channel-strip][rest][compressor]")
{
    // The VCA lets go and settles in under two seconds; switched to Opto in
    // the silence, the plug-in ducks its output for a few milliseconds to
    // take the switch. The strip takes it in that silence too, rather than on
    // the next phrase's first notes, and rests again.
    const auto out = stripPhrases (Source::Track, false, 5.0, true, ModeMove { 2, 0, 2.5 });
    requireLikeKept (out, 0.0f);
    REQUIRE (out.restedBeforeMove);
    REQUIRE (out.restedToTheEnd);
}

TEST_CASE ("A strip whose compressor's mode moved in its tail takes the switch before it rests",
           "[channel-strip][rest][compressor]")
{
    // Six seconds into FET's settle the count is past the second the VCA and
    // Opto ask for. The switch starts the settle again, so the strip runs the
    // plug-in's duck out in the silence and rests a second later.
    const int to = GENERATE (2, 0);
    const auto out = stripPhrases (Source::Track, false, 8.0, true, ModeMove { 1, to, 6.0 });
    requireLikeKept (out, 0.0f);
    REQUIRE_FALSE (out.restedBeforeMove);
    REQUIRE (out.restedAt >= secondsToBlocks (6.9));
    REQUIRE (out.restedToTheEnd);
}

TEST_CASE ("A strip rests on its compressor's release, not on a time since the phrase",
           "[channel-strip][rest][compressor]")
{
    // Opto lets go over about six seconds, far longer than the second it
    // settles for: a strip resting on the settle alone would freeze it there.
    const auto out = stripPhrases (Source::Track, false, 10.0, true, ModeMove { 0, -1, 0.0 });
    requireLikeKept (out, 0.02f);
    REQUIRE (out.restedAt >= secondsToBlocks (5.0));
    REQUIRE (out.restedToTheEnd);
}

namespace
{
struct BusRig
{
    BusParams params;
    BusStrip bus;
    std::vector<float> L, R;
    bool asleep = false;

    explicit BusRig (const duskstudio::CompStageBlock* stage)
    {
        L.assign ((std::size_t) kBlock, 0.0f);
        R.assign ((std::size_t) kBlock, 0.0f);
        params.compEnabled.store (true);
        bus.bind (params);
        bus.setCompStage (stage);
        bus.prepare (kSr, kBlock);
    }

    // The engine's bus pass: a bus whose input is silent sleeps once it owes
    // no drain, its output silent.
    void block (bool mayRest)
    {
        float peak = 0.0f;
        for (std::size_t i = 0; i < L.size(); ++i)
            peak = std::max ({ peak, std::abs (L[i]), std::abs (R[i]) });
        asleep = mayRest && peak <= 1.0e-6f && ! bus.hasPendingDrain();
        if (asleep)
        {
            std::fill (L.begin(), L.end(), 0.0f);
            std::fill (R.begin(), R.end(), 0.0f);
            return;
        }
        bus.processInPlace (L.data(), R.data(), kBlock);
    }
};

struct BusOutcome
{
    float loudGrDb = 0.0f;
    int sleptAt = -1;
    bool asleepAtTheEnd = false;
    float beforeSleep = 0.0f;
    float peak = 0.0f;
    float worst = 0.0f;
};

// A loud phrase, `gapSeconds` of silence, then a quiet one, through a bus the
// engine may put to sleep and one kept running. `change` may move both buses'
// settings before each block, given the block and the first silent one.
template <typename Change>
BusOutcome busPhrases (double gapSeconds, float threshold, Change change)
{
    BusStrip probe;
    BusParams probeParams;
    probe.bind (probeParams);
    probe.prepare (kSr, kBlock);
    CompStageClock clock;
    clock.prepare (kSr, probe.getCompressor().latencySamples());
    clock.snap (true);

    BusRig rested (&clock.block()), kept (&clock.block());
    for (auto* rig : { &rested, &kept })
        rig->params.comp.set (CompParamId::BusThreshold, threshold);

    const int loudBlocks = secondsToBlocks (0.75);
    const int quietAt = loudBlocks + secondsToBlocks (gapSeconds);
    BusOutcome out;
    for (int b = 0; b < quietAt + secondsToBlocks (0.5); ++b)
    {
        clock.advance (true, false, kBlock);
        const bool loud = b < loudBlocks;
        const bool quiet = b >= quietAt;
        for (auto* rig : { &rested, &kept })
            change (rig->params, b, loudBlocks);
        for (auto* rig : { &rested, &kept })
        {
            if (loud)       fillTone (rig->L, b, 0.5f);
            else if (quiet) fillTone (rig->L, b, 0.05f);
            else            std::fill (rig->L.begin(), rig->L.end(), 0.0f);
            for (int i = 0; i < kBlock; ++i)
                rig->R[(std::size_t) i] = 0.8f * rig->L[(std::size_t) i];
        }
        rested.block (true);
        kept.block (false);
        if (loud)
            out.loudGrDb = std::min (out.loudGrDb, kept.params.meterGrDb.load());

        float keptPeak = 0.0f;
        const float gap = worstGap (rested.L, rested.R, kept.L, kept.R, keptPeak);
        if (! quiet)
        {
            if (out.sleptAt < 0)
                out.beforeSleep = std::max (out.beforeSleep, gap);
            if (rested.asleep && out.sleptAt < 0)
                out.sleptAt = b - loudBlocks;
            out.asleepAtTheEnd = rested.asleep;
        }
        else
        {
            out.peak = std::max (out.peak, keptPeak);
            out.worst = std::max (out.worst, gap);
        }
    }
    return out;
}

// The bus compressor's longest fixed release, 1.2 s.
void slowRelease (BusParams& params, int block, int)
{
    if (block == 0) params.comp.set (CompParamId::BusRelease, 3.0f);
}
} // namespace

TEST_CASE ("A bus whose compressor is still releasing does not sleep on the silence",
           "[BusStrip][rest][compressor]")
{
    // About 20 dB off the loud phrase; it lets go in about two seconds, then
    // runs its settle.
    const auto out = busPhrases (2.0, -10.0f, slowRelease);
    INFO ("GR " << out.loudGrDb << " dB, slept " << out.sleptAt << " blocks into the silence, worst gap "
          << out.worst << " of " << out.peak);
    REQUIRE (out.loudGrDb < -10.0f);
    REQUIRE (out.sleptAt < 0);
    REQUIRE (out.peak > 1.0e-3f);
    REQUIRE (out.worst <= 1.0e-6f);
}

TEST_CASE ("A bus whose compressor has let go sleeps, and meets the next phrase as one kept running",
           "[BusStrip][rest][compressor]")
{
    const auto out = busPhrases (6.0, -10.0f, slowRelease);
    INFO ("GR " << out.loudGrDb << " dB, slept " << out.sleptAt << " blocks into the silence, worst gap "
          << out.worst << " of " << out.peak << " against " << gainGap (out.peak, 0.01f));
    REQUIRE (out.loudGrDb < -10.0f);
    REQUIRE (out.beforeSleep <= 1.0e-6f);
    REQUIRE (out.sleptAt >= 0);
    REQUIRE (out.asleepAtTheEnd);
    REQUIRE (out.peak > 1.0e-3f);
    REQUIRE (out.worst <= gainGap (out.peak, 0.01f) + 1.0e-6f);
}

TEST_CASE ("A bus does not sleep while its compressor's fade is on its way", "[BusStrip][rest][compressor]")
{
    // A threshold over anything here, so nothing but the fade moves, at its
    // shortest rate, a second end to end. Released, it comes back from where
    // the loud phrase left it, three quarters of the way out. Pressed late in
    // the silence, it finds the bus asleep, which wakes for it.
    const bool fadeOut = GENERATE (true, false);
    const double movedAt = GENERATE (0.0, 3.0);
    INFO ((fadeOut ? "FADE pressed " : "FADE released ") << movedAt << " s into the silence");
    const auto out = busPhrases (7.0, 15.0f, [fadeOut, movedAt] (BusParams& params, int block, int silentFrom)
    {
        if (block == 0)
        {
            params.comp.set (CompParamId::BusFadeRate, 0.0f);
            params.comp.set (CompParamId::BusFade, fadeOut ? 0.0f : 1.0f);
        }
        if (block == silentFrom + secondsToBlocks (movedAt))
            params.comp.set (CompParamId::BusFade, fadeOut ? 1.0f : 0.0f);
    });
    INFO ("slept " << out.sleptAt << " blocks into the silence, worst gap " << out.worst << " of " << out.peak);
    REQUIRE (out.beforeSleep <= 1.0e-6f);
    REQUIRE (out.sleptAt >= 0);
    if (movedAt > 0.0) REQUIRE (out.sleptAt < secondsToBlocks (movedAt));
    else               REQUIRE (out.sleptAt >= secondsToBlocks (fadeOut ? 1.0 : 0.7));
    REQUIRE (out.asleepAtTheEnd);
    REQUIRE (out.worst <= 1.0e-6f);
    if (fadeOut) REQUIRE (out.peak <= 1.0e-6f);
    else         REQUIRE (out.peak > 1.0e-3f);
}
