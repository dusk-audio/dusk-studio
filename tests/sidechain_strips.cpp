#include <catch2/catch_test_macros.hpp>

#include "dsp/ChannelStrip.h"
#include "dsp/CompStageAlign.h"
#include "dsp/MultiCompStage.h"
#include "engine/AudioWorkerPool.h"
#include "engine/KeyRouting.h"
#include "engine/PdcMath.h"
#include "session/Session.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

// A strip compressor keyed from another track, driven as the engine drives
// its strips: the delays recomputePdc gives each strip, the key wiring
// resolveBlockKeys makes each block, and the strips shared out over a real
// worker pool by the same lane plan (keyrouting). Real worker threads run,
// as in the worker pool's own tests.
namespace
{
using namespace duskstudio;
using keyrouting::kNone;
using keyrouting::kTracks;

constexpr double kSr     = 48000.0;
constexpr int    kBlock  = 256;
constexpr int    kBlocks = 64;
constexpr int    kBurstAt = 20 * kBlock + 37;
constexpr int    kBurstLength = 4000;
constexpr double kTwoPi  = 6.283185307179586;

// A quiet 1 kHz tone that steps up into a loud burst.
float programme (int n)
{
    if (n < 0) return 0.0f;
    const float amp = n >= kBurstAt && n < kBurstAt + kBurstLength ? 0.7f : 0.05f;
    return amp * (float) std::sin (kTwoPi * 1000.0 * n / kSr);
}

float quietTone (int n)
{
    return n < 0 ? 0.0f : 0.05f * (float) std::sin (kTwoPi * 1000.0 * n / kSr);
}

struct Rig
{
    ChannelStripParams params;
    ChannelStrip strip;
    juce::MidiBuffer midi;
    std::vector<float> inL, inR, outL, outR;
    std::array<std::vector<float>, ChannelStrip::kNumBuses>    busL, busR;
    std::array<std::vector<float>, ChannelStrip::kNumAuxSends> auxL, auxR;
    std::array<float*, ChannelStrip::kNumBuses>    busLPtrs {}, busRPtrs {};
    std::array<float*, ChannelStrip::kNumAuxSends> auxLPtrs {}, auxRPtrs {};
    float (*source) (int) = programme;
    bool stereo = false;
    // The right side of a stereo input, scaled.
    float rightScale = 1.0f;
    // As from an insert with this latency: the input arrives that late, and
    // delay compensation is told so.
    int insertLatency = 0;
    bool passes = true;
    // Plays its input as a frozen track's print.
    bool frozen = false;
    std::vector<float> captureL, captureR;
    std::vector<bool> rested;

    explicit Rig (const CompStageBlock* stage)
    {
        for (auto* v : { &inL, &inR, &outL, &outR })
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
        // The VCA, which the loud burst drives 17 dB over its threshold and
        // the quiet tone leaves alone. Off until a case engages it.
        params.compMode.store (2);
        params.comp.set (CompParamId::VcaThreshold, -20.0f);
        params.faderDb.store (0.0f);
        params.liveFaderDb.store (0.0f);
        strip.bind (params);
        strip.insertMode.store (ChannelStrip::kInsertEmpty);
        strip.setCompStage (stage);
        strip.prepare (kSr, kBlock);
        captureL.reserve ((std::size_t) (kBlocks * kBlock));
        captureR.reserve ((std::size_t) (kBlocks * kBlock));
    }

    void fill (int block)
    {
        for (int i = 0; i < kBlock; ++i)
        {
            const int n = block * kBlock + i - insertLatency;
            inL[(std::size_t) i] = source (n);
            inR[(std::size_t) i] = rightScale * inL[(std::size_t) i];
        }
    }

    void run()
    {
        std::fill (outL.begin(), outL.end(), 0.0f);
        std::fill (outR.begin(), outR.end(), 0.0f);
        strip.processAndAccumulate (inL.data(), stereo || frozen ? inR.data() : nullptr, midi, false,
                                    outL.data(), outR.data(), busLPtrs, busRPtrs, auxLPtrs, auxRPtrs,
                                    kBlock, passes, nullptr, 0, nullptr, 0, frozen);
        captureL.insert (captureL.end(), outL.begin(), outL.end());
        captureR.insert (captureR.end(), outR.begin(), outR.end());
        rested.push_back (strip.chainRestedLastBlock());
    }
};

// The engine's strip pass for the tracks a case uses.
class Mixer
{
public:
    // workers < 0 runs the strips serially in reverse order: a keyed strip
    // then runs before its source, as a scheduler without the order would.
    // A pool is restarted with this mixer's job, keeping the threads it has.
    Mixer (std::initializer_list<int> tracks, int workers, bool fixed = false,
           AudioWorkerPool* workerPool = nullptr)
        : workerCount (workerPool != nullptr ? workers : std::min (workers, 0)), fixedLanes (fixed),
          pool (workerPool)
    {
        keySources.fill (kNone);
        busSources.fill (kNone);
        ChannelStrip probe;
        ChannelStripParams probeParams;
        probe.bind (probeParams);
        probe.prepare (kSr, kBlock);
        latency = probe.getCompressor (false).latencySamples();
        clock.prepare (kSr, latency);
        clock.snap (true);
        for (const int t : tracks)
            rigs[(std::size_t) t] = std::make_unique<Rig> (&clock.block());
        if (workerCount > 0)
            pool->start (workerCount, [this] (int lane)
            {
                keyrouting::forEachInLane (routing, plan, lane, pool->laneCount(), [this] (int t) { runStrip (t); });
            });
    }

    ~Mixer()
    {
        if (workerCount > 0) pool->quiesce();
    }

    Rig& rig (int t) { return *rigs[(std::size_t) t]; }
    void key (int track, int source) { keySources[(std::size_t) track] = source; }
    int compLatency() const noexcept { return latency; }
    int lanesUsed = 0;

    void run (int blocks = kBlocks)
    {
        for (int b = 0; b < blocks; ++b)
            runBlock (b);
    }

    void runBlock (int block)
    {
        clock.advance (true, false, kBlock);
        for (auto& r : rigs)
            if (r != nullptr) r->fill (block);

        // AudioEngine::recomputePdc.
        int insert[kTracks] {}, comp[kTracks] {};
        for (int t = 0; t < kTracks; ++t)
            if (rigs[(std::size_t) t] != nullptr) insert[t] = rigs[(std::size_t) t]->insertLatency;
        pdc::computeCompensations (insert, comp, kTracks);
        std::array<bool, kTracks> frozen {};
        for (int t = 0; t < kTracks; ++t)
            frozen[(std::size_t) t] = rigs[(std::size_t) t] != nullptr && rigs[(std::size_t) t]->frozen;
        keyrouting::resolve (keySources.data(), frozen.data(), busSources.data(), routing);
        for (int t = 0; t < kTracks; ++t)
            if (auto* r = rigs[(std::size_t) t].get())
            {
                r->strip.setPdcCompensationSamples (comp[t]);
                const auto d = keyrouting::delaysFor (routing, t, latency);
                r->strip.setKeyDelays (d.compensation, d.pre, d.post);
            }

        // AudioEngine::resolveBlockKeys.
        for (int t = 0; t < kTracks; ++t)
            if (auto* r = rigs[(std::size_t) t].get())
            {
                const int from = routing.source[(std::size_t) t];
                r->strip.setKeySource (from != kNone && rigs[(std::size_t) from] != nullptr
                                           ? &rigs[(std::size_t) from]->strip : nullptr);
                r->strip.setKeyTapWanted (routing.keysStrip[(std::size_t) t] || routing.keysBus[(std::size_t) t]);
            }

        // AudioEngine's dispatch.
        if (workerCount < 0)
        {
            for (int i = kTracks - 1; i >= 0; --i)
                runStrip (routing.order[(std::size_t) i]);
            return;
        }
        int lanes = 0;
        if (workerCount > 0)
        {
            std::array<bool, kTracks> hardware {}, busy {};
            for (int t = 0; t < kTracks; ++t)
                if (auto* r = rigs[(std::size_t) t].get())
                    busy[(std::size_t) t] = r->strip.willRunChain (r->inL.data(),
                                                                   r->stereo || r->frozen ? r->inR.data() : nullptr,
                                                                   false, kBlock, r->passes, r->frozen);
            lanes = keyrouting::planLanes (routing, hardware.data(), busy.data(), pool->laneCount(),
                                           fixedLanes, plan);
        }
        if (lanes >= 2)
        {
            lanesUsed = std::max (lanesUsed, lanes);
            pool->runBlock (lanes - 1);
            keyrouting::forEachHeld (routing, plan, [this] (int t) { runStrip (t); });
        }
        else
            keyrouting::forEachInOrder (routing, [this] (int t) { runStrip (t); });
    }

private:
    void runStrip (int t)
    {
        if (auto* r = rigs[(std::size_t) t].get()) r->run();
    }

    int workerCount = 0;
    bool fixedLanes = false;
    int latency = 0;
    CompStageClock clock;
    std::array<std::unique_ptr<Rig>, kTracks> rigs;
    std::array<int, kTracks> keySources {};
    std::array<int, keyrouting::kBuses> busSources {};
    keyrouting::Routing routing;
    keyrouting::LanePlan plan;
    AudioWorkerPool* pool = nullptr;
};

// Where the burst reaches the output, and where the compressor has pulled it
// 6 dB under its uncompressed level: the key's timing is the distance between
// the two.
struct Duck
{
    int arrival = -1;
    int duck = -1;
    int reaction() const noexcept { return duck - arrival; }
};

Duck measureDuck (const std::vector<float>& out)
{
    static constexpr float kArrival = 0.2f;   // the quiet tone peaks at 0.035 after the pan
    static constexpr int kWindow = 48;        // one period of the tone
    Duck d;
    for (std::size_t i = 0; i < out.size(); ++i)
        if (std::abs (out[i]) > kArrival) { d.arrival = (int) i; break; }
    if (d.arrival < 0) return d;
    const float burst = 0.7f * 0.70710678f;
    for (int i = d.arrival; i + kWindow < (int) out.size(); ++i)
    {
        float peak = 0.0f;
        for (int k = 0; k < kWindow; ++k) peak = std::max (peak, std::abs (out[(std::size_t) (i + k)]));
        if (peak < 0.5f * burst) { d.duck = i; break; }
    }
    return d;
}

// Two outputs sample for sample once their faders have ramped in from the
// prepare: a strip that rests on its first block, before its input arrives,
// starts the ramp a block later.
bool samePastFadeIn (const std::vector<float>& a, const std::vector<float>& b)
{
    static constexpr std::size_t kFadedIn = 8 * kBlock;
    return a.size() == b.size() && a.size() > kFadedIn
        && std::equal (a.begin() + (std::ptrdiff_t) kFadedIn, a.end(), b.begin() + (std::ptrdiff_t) kFadedIn);
}

// The first sample of the burst over measureDuck's arrival level.
int firstLoudSample()
{
    int n = kBurstAt;
    while (std::abs (programme (n)) * 0.70710678f <= 0.2f) ++n;
    return n;
}

float rmsDb (const std::vector<float>& v, int from, int to)
{
    REQUIRE (from >= 0);
    REQUIRE (to <= (int) v.size());
    double sum = 0.0;
    for (int i = from; i < to; ++i) sum += (double) v[(std::size_t) i] * (double) v[(std::size_t) i];
    return (float) (10.0 * std::log10 (std::max (1.0e-24, sum / std::max (1, to - from))));
}

// A stretch of the quiet tone well before the burst, the faders ramped in.
constexpr int kQuietFrom = 8 * kBlock;
constexpr int kQuietTo = kQuietFrom + 2000;

// The ducking a strip compressor gives the programme on its own key, with an
// insert of `insertLatency` on the strip.
Duck unkeyedReference (int insertLatency)
{
    Mixer m ({ 1 }, 0);
    m.rig (1).insertLatency = insertLatency;
    m.rig (1).params.compEnabled.store (true);
    m.run();
    return measureDuck (m.rig (1).captureL);
}
} // namespace

TEST_CASE ("Sidechain: a keyed compressor ducks in time with its key at every Multicore DSP setting, "
           "with plug-in latency on either track", "[sidechain][channel-strip][worker-pool]")
{
    // Keys from a source to the strip it keys, a chain of two among them,
    // and a track nothing keys. Every strip plays the same programme, so a
    // compressor whose key is on time ducks as it does on its own key. Track
    // 1's compressor is out: its strip only passes its key on to track 3's.
    struct Edge { int source; int keyed; bool compressing; };
    static constexpr Edge kEdges[] = {
        { 0, 1, false }, { 1, 3, true }, { 5, 2, true }, { 9, 10, true }, { 17, 23, true },
    };
    static constexpr int kSources[] = { 0, 5, 9, 17 };
    static constexpr int kPlain = 12;
    struct Latency { int source; int keyed; const char* name; };
    static constexpr Latency kLatencies[] = {
        { 0, 0, "no plug-in latency" },
        { 211, 0, "plug-in latency on the source" },
        { 0, 211, "plug-in latency on the keyed track" },
        { 131, 307, "plug-in latency on both" },
    };
    struct Setting { int workers; bool fixed; const char* name; };
    static constexpr Setting kSettings[] = {
        { 0, false, "Off (no workers)" },
        { 1, false, "1 worker" },
        { 2, false, "2 workers" },
        { 3, false, "3 workers" },
        { 6, false, "6 workers (Auto on 8 threads)" },
        { 3, true, "3 workers, every lane woken" },
    };

    AudioWorkerPool pool;
    for (const auto& lat : kLatencies)
    {
        const auto reference = unkeyedReference (lat.keyed);
        REQUIRE (reference.arrival >= 0);
        REQUIRE (reference.duck > reference.arrival);
        for (const auto& setting : kSettings)
        {
            CAPTURE (lat.name, setting.name);
            Mixer m ({ 0, 1, 3, 5, 2, 9, 10, 17, 23, kPlain }, setting.workers, setting.fixed, &pool);
            for (const int t : kSources)
                m.rig (t).insertLatency = lat.source;
            for (const auto& edge : kEdges)
            {
                m.rig (edge.keyed).insertLatency = lat.keyed;
                m.rig (edge.keyed).params.compEnabled.store (edge.compressing);
                m.key (edge.keyed, edge.source);
            }
            m.run();
            if (setting.workers > 0)
                CHECK (m.lanesUsed >= 2);

            // Every strip plays together: the deepest insert's latency, the
            // compressor stage's and one compressor latency for each step of
            // the longest key chain after its input.
            const int deepest = std::max (lat.source, lat.keyed);
            const int expectedArrival = firstLoudSample() + deepest + 3 * m.compLatency();
            const auto& plain = m.rig (kPlain).captureL;
            CHECK (measureDuck (plain).arrival == expectedArrival);
            for (const int t : kSources)
            {
                // A source plays as a track nothing keys, its key delay and all.
                CAPTURE (t);
                CHECK (samePastFadeIn (m.rig (t).captureL, plain));
            }
            for (const auto& edge : kEdges)
            {
                CAPTURE (edge.source, edge.keyed);
                const auto& out = m.rig (edge.keyed).captureL;
                if (! edge.compressing)
                {
                    CHECK (samePastFadeIn (out, plain));
                    continue;
                }
                const auto keyed = measureDuck (out);
                CHECK (std::abs (keyed.arrival - expectedArrival) <= 1);
                REQUIRE (keyed.duck > keyed.arrival);
                // The key on time: the compressor reacts as on its own key.
                CHECK (std::abs (keyed.reaction() - reference.reaction()) <= 2);
            }
        }
    }
}

TEST_CASE ("Sidechain: a key taken a block late shows in the timing", "[sidechain][channel-strip]")
{
    const auto reference = unkeyedReference (0);
    Mixer late ({ 0, 1 }, -1);
    late.rig (1).params.compEnabled.store (true);
    late.key (1, 0);
    late.run();
    const auto keyed = measureDuck (late.rig (1).captureL);
    INFO ("reaction on time " << reference.reaction() << ", a block late " << keyed.reaction());
    CHECK (keyed.reaction() - reference.reaction() > kBlock / 2);
}

TEST_CASE ("Sidechain: mono and stereo keys duck mono and stereo strips", "[sidechain][channel-strip]")
{
    const auto reference = unkeyedReference (0);
    struct Case { bool sourceStereo; float sourceRight; bool keyedStereo; const char* name; };
    static constexpr Case kCases[] = {
        { false, 1.0f, true, "a mono key keys both sides of a stereo strip" },
        { true, 1.0f, false, "a stereo key keys a mono strip" },
        { true, 1.0f, true, "a stereo key keys a stereo strip" },
        { true, 0.0f, false, "a stereo key on its left side keys a mono strip by its mid" },
    };
    for (const auto& c : kCases)
    {
        CAPTURE (c.name);
        Mixer m ({ 0, 1 }, 0);
        m.rig (0).stereo = c.sourceStereo;
        m.rig (0).rightScale = c.sourceRight;
        m.rig (1).stereo = c.keyedStereo;
        m.rig (1).source = quietTone;
        m.rig (1).params.compEnabled.store (true);
        m.key (1, 0);
        m.run();
        // The keyed strip carries only the quiet tone, which on its own key it
        // would leave alone; the key's burst pulls it down.
        const auto& outL = m.rig (1).captureL;
        const auto& outR = m.rig (1).captureR;
        const int burst = reference.arrival + m.compLatency() + kBlock;
        const float duckedL = rmsDb (outL, burst, burst + 2000) - rmsDb (outL, kQuietFrom, kQuietTo);
        const float duckedR = rmsDb (outR, burst, burst + 2000) - rmsDb (outR, kQuietFrom, kQuietTo);
        INFO ("ducked by " << duckedL << " dB left, " << duckedR << " dB right");
        CHECK (duckedL < (c.sourceRight > 0.0f ? -6.0f : -3.0f));
        CHECK (std::abs (duckedL - duckedR) < 0.5f);
    }
}

TEST_CASE ("Sidechain: a muted or soloed-out source still keys, and a stem of the keyed track ducks",
           "[sidechain][channel-strip]")
{
    std::vector<float> heard, stem;
    for (const bool sourcePasses : { true, false })
    {
        CAPTURE (sourcePasses);
        Mixer m ({ 0, 1 }, 0);
        m.rig (0).passes = sourcePasses;
        m.rig (1).source = quietTone;
        m.rig (1).params.compEnabled.store (true);
        m.key (1, 0);
        std::vector<float> tapL ((std::size_t) kBlock), tapR ((std::size_t) kBlock), keyedStem;
        m.rig (1).strip.setStemCapture (tapL.data(), tapR.data());
        for (int b = 0; b < kBlocks; ++b)
        {
            std::fill (tapL.begin(), tapL.end(), 0.0f);
            std::fill (tapR.begin(), tapR.end(), 0.0f);
            m.runBlock (b);
            keyedStem.insert (keyedStem.end(), tapL.begin(), tapL.end());
        }
        m.rig (1).strip.setStemCapture (nullptr, nullptr);
        if (! sourcePasses)
        {
            // Nothing of the source reaches its output, and its key does.
            CHECK (rmsDb (m.rig (0).captureL, 0, kBlocks * kBlock) < -200.0f);
            CHECK (m.rig (1).captureL == heard);
            CHECK (keyedStem == stem);
        }
        heard = m.rig (1).captureL;
        stem = keyedStem;
        CHECK (keyedStem == m.rig (1).captureL);
    }
    const auto reference = unkeyedReference (0);
    const int burst = reference.arrival + kBlock;
    CHECK (rmsDb (stem, burst, burst + 2000) - rmsDb (stem, kQuietFrom, kQuietTo) < -6.0f);
}

TEST_CASE ("Sidechain: a frozen source keys from its print, and a frozen keyed track takes no key",
           "[sidechain][channel-strip]")
{
    const auto reference = unkeyedReference (0);
    // Where the key's burst has reached the keyed strip's output.
    const int burst = reference.arrival + 2 * kBlock;
    {
        // The source plays its programme as its print: the key is the same.
        Mixer live ({ 0, 1 }, 0), printed ({ 0, 1 }, 0);
        for (auto* m : { &live, &printed })
        {
            m->rig (1).source = quietTone;
            m->rig (1).params.compEnabled.store (true);
            m->key (1, 0);
        }
        printed.rig (0).frozen = true;
        live.run();
        printed.run();
        const auto& out = printed.rig (1).captureL;
        const auto& liveOut = live.rig (1).captureL;
        CHECK (rmsDb (out, burst, burst + 2000) - rmsDb (out, kQuietFrom, kQuietTo) < -6.0f);
        CHECK (std::abs (rmsDb (out, burst, burst + 2000) - rmsDb (liveOut, burst, burst + 2000)) < 0.5f);
    }
    {
        // A frozen track's compressor is in its print: its key goes unused,
        // and its strip plays the print as it is.
        Mixer m ({ 0, 1 }, 0);
        m.rig (1).frozen = true;
        m.rig (1).source = quietTone;
        m.rig (1).params.compEnabled.store (true);
        m.key (1, 0);
        m.run();
        const auto& out = m.rig (1).captureL;
        CHECK (std::abs (rmsDb (out, burst, burst + 2000) - rmsDb (out, kQuietFrom, kQuietTo)) < 0.1f);
        CHECK (m.rig (1).strip.getCurrentGrDb() >= -1.0e-6f);
    }
}

TEST_CASE ("Sidechain: SC Listen plays the key through the keyed strip", "[sidechain][channel-strip]")
{
    const auto reference = unkeyedReference (0);
    for (const bool listen : { false, true })
    {
        CAPTURE (listen);
        Mixer m ({ 0, 1 }, 0);
        m.rig (1).source = [] (int) { return 0.0f; };
        m.rig (1).params.compEnabled.store (true);
        m.rig (1).params.compKeyListen.store (listen);
        m.key (1, 0);
        m.run();
        const auto& out = m.rig (1).captureL;
        const int burst = reference.arrival + m.compLatency() + kBlock;
        const float level = rmsDb (out, burst, burst + 2000);
        INFO ("keyed strip with silent input plays " << level << " dB through the burst");
        if (listen)
            CHECK (level > -20.0f);
        else
            CHECK (level < -200.0f);
    }
}

TEST_CASE ("Sidechain: a keyed strip rests on silence only once its key is silent and its compressor has let go",
           "[sidechain][channel-strip]")
{
    // The source plays its programme up to the end of the burst and then
    // silence; the keyed strip's own input is silence throughout.
    Mixer m ({ 0, 1 }, 0);
    m.rig (0).source = [] (int n) { return n < kBurstAt + kBurstLength ? programme (n) : 0.0f; };
    m.rig (1).source = [] (int) { return 0.0f; };
    m.rig (1).params.compEnabled.store (true);
    m.key (1, 0);
    static constexpr int kRun = 40 + (int) (2.5 * kSr) / kBlock;
    int firstRest = -1;
    bool releasedAtRest = false;
    for (int b = 0; b < kRun; ++b)
    {
        const bool releasedBefore = m.rig (1).strip.getCompressor (false).released();
        m.runBlock (b);
        if (firstRest < 0 && m.rig (1).strip.chainRestedLastBlock())
        {
            firstRest = b;
            releasedAtRest = releasedBefore;
        }
    }
    const int keyEnds = (kBurstAt + kBurstLength) / kBlock;
    INFO ("the key ends in block " << keyEnds << ", the keyed strip first rests in block " << firstRest);
    REQUIRE (firstRest >= 0);
    // Not while the key sounds, nor before the compressor has let go and run
    // its settle on (a second for the VCA).
    CHECK (firstRest > keyEnds + (int) (1.0 * kSr) / kBlock);
    CHECK (releasedAtRest);
    // A source at rest publishes no key, which reads as silence.
    CHECK (m.rig (0).strip.keyTapSamples() == 0);
}

TEST_CASE ("Sidechain: settled silent groups leave workers asleep and resume with the next key",
           "[sidechain][channel-strip][worker-pool]")
{
    AudioWorkerPool pool;
    Mixer serial ({ 0, 1, 2, 3 }, 0);
    Mixer parallel ({ 0, 1, 2, 3 }, 2, false, &pool);
    for (auto* mixer : { &serial, &parallel })
    {
        for (int t = 0; t < 4; ++t)
            mixer->rig (t).source = [] (int) { return 0.0f; };
        for (const int keyed : { 1, 3 })
        {
            mixer->key (keyed, keyed - 1);
            mixer->rig (keyed).params.compEnabled.store (true);
            mixer->rig (keyed).params.compKeyListen.store (true);
        }
    }

    static constexpr int kSettled = 600;
    static constexpr int kResume = kSettled + 32;
    parallel.run (kSettled);
    serial.run (kSettled);
    parallel.lanesUsed = 0;
    for (int b = kSettled; b < kResume; ++b)
    {
        parallel.runBlock (b);
        serial.runBlock (b);
        for (int t = 0; t < 4; ++t)
            REQUIRE (parallel.rig (t).strip.chainRestedLastBlock());
    }
    CHECK (parallel.lanesUsed == 0);

    for (auto* mixer : { &serial, &parallel })
        for (const int key : { 0, 2 })
            mixer->rig (key).source = [] (int n)
            {
                return n < (kResume + 8) * kBlock ? 14.0f * quietTone (n) : 0.0f;
            };
    parallel.runBlock (kResume);
    serial.runBlock (kResume);
    CHECK (parallel.lanesUsed >= 2);
    for (const int keyed : { 1, 3 })
        CHECK_FALSE (parallel.rig (keyed).strip.chainRestedLastBlock());

    for (int b = kResume + 1; b < kResume + 32; ++b)
    {
        parallel.runBlock (b);
        serial.runBlock (b);
    }
    for (const int keyed : { 1, 3 })
    {
        const auto& actual = parallel.rig (keyed);
        const auto& expected = serial.rig (keyed);
        CHECK_FALSE (actual.strip.chainRestedLastBlock());
        CHECK (rmsDb (actual.captureL, (kResume + 1) * kBlock, (kResume + 6) * kBlock) > -30.0f);
        CHECK (samePastFadeIn (actual.captureL, expected.captureL));
        CHECK (actual.rested == expected.rested);
    }
}

TEST_CASE ("Sidechain: Multi-Comp stage takes a key, mono or stereo, and its own input without one",
           "[sidechain][multi-comp]")
{
    for (const int channels : { 1, 2 })
    {
        CAPTURE (channels);
        MultiCompStage stage (CompStage::Strip);
        stage.prepare (kSr, kBlock, channels);
        CompParams comp;
        comp.set (CompParamId::VcaThreshold, -20.0f);
        std::vector<float> l ((std::size_t) kBlock), r ((std::size_t) kBlock), key ((std::size_t) kBlock), keyR ((std::size_t) kBlock);
        const auto runFor = [&] (bool fed, bool stereoKey, float keyRight)
        {
            stage.reset();
            float gr = 0.0f;
            for (int b = 0; b < 60; ++b)
            {
                for (int i = 0; i < kBlock; ++i)
                {
                    const int n = b * kBlock + i;
                    l[(std::size_t) i] = r[(std::size_t) i] = quietTone (n);
                    key[(std::size_t) i] = 0.7f * (float) std::sin (kTwoPi * 100.0 * n / kSr);
                    keyR[(std::size_t) i] = keyRight * key[(std::size_t) i];
                }
                stage.pushParameters (comp, true, 2);
                if (fed)
                    stage.processKeyed (l.data(), channels == 2 ? r.data() : nullptr, key.data(),
                                        stereoKey ? keyR.data() : nullptr, kBlock);
                else
                    stage.process (l.data(), channels == 2 ? r.data() : nullptr, kBlock);
                gr = stage.gainReductionDb();
            }
            return gr;
        };
        const float own = runFor (false, false, 1.0f);
        CHECK_FALSE (stage.keyedLastBlock());
        const float mono = runFor (true, false, 1.0f);
        CHECK (stage.keyedLastBlock());
        const float stereo = runFor (true, true, 1.0f);
        const float leftOnly = runFor (true, true, 0.0f);
        const float back = runFor (false, false, 1.0f);
        INFO ("GR own " << own << ", mono key " << mono << ", stereo key " << stereo
              << ", stereo key on its left " << leftOnly << ", own again " << back);
        CHECK (own > -0.5f);
        CHECK (mono < -10.0f);
        CHECK (std::abs (stereo - mono) < 0.5f);
        CHECK (back > -0.5f);
        CHECK_FALSE (stage.keyedLastBlock());
        // A stereo key with one side silent: a mono strip hears its mid, half
        // the level; a stereo strip's linked detector the louder side.
        if (channels == 1)
            CHECK (leftOnly > mono + 2.0f);
        else
            CHECK (leftOnly < own - 1.0f);
    }
}
