#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../BounceEngine.h"
#include "../../audiofile/FileWriter.h"
#include "../../../session/Session.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

// A compressor keyed from another track ducks it in the running engine: in
// time with the key, as it ducks on its own key, with the strips on the audio
// thread alone and shared out over the DSP workers, while the source is muted
// (the key is taken before the mute). A bus compressor keyed from a track
// ducks the bus the same way.
namespace duskstudio::scenario
{
namespace
{
constexpr double kRate = ScenarioContext::kSampleRate;
constexpr int kFrames = ScenarioContext::kBlockSize;
constexpr double kTwoPi = 6.283185307179586;
constexpr int kFileFrames = 2 * 48000;
constexpr int kBurstAt = 30000;
constexpr int kBurstLength = 6000;
constexpr int kPlayFrames = 54000;

using SessionFile = std::decay_t<decltype (std::declval<const Session&>().getSessionDirectory())>;

// A quiet 1 kHz tone; with `burst`, one that steps up into a loud stretch.
float programme (int n, bool burst)
{
    const bool loud = burst && n >= kBurstAt && n < kBurstAt + kBurstLength;
    return (loud ? 0.7f : 0.05f) * (float) std::sin (kTwoPi * 1000.0 * n / kRate);
}

bool writeProgramme (const std::filesystem::path& path, bool burst)
{
    std::vector<float> samples ((std::size_t) kFileFrames);
    for (int i = 0; i < kFileFrames; ++i)
        samples[(std::size_t) i] = programme (i, burst);
    dusk::audio::WriteSpec spec;
    spec.sampleRate = kRate;
    spec.numChannels = 1;
    spec.bitsPerSample = 32;
    auto writer = dusk::audio::FileWriter::create (path, spec);
    const float* channels[] = { samples.data() };
    return writer != nullptr && writer->write (channels, 1, (std::int64_t) samples.size())
        && writer->flush();
}

void placeRegion (ScenarioContext& ctx, int track, const std::filesystem::path& file)
{
    AudioRegion region;
    region.file = SessionFile (file.u8string().c_str());
    region.timelineStart = 0;
    region.lengthInSamples = kFileFrames;
    region.numChannels = 1;
    auto& t = ctx.session().track (track);
    t.mode.store ((int) Track::Mode::Mono, std::memory_order_relaxed);
    t.regions.clear();
    t.regions.push_back (region);
}

void keepSettings (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    for (int t = 0; t < 3; ++t)
    {
        auto& strip = session.track (t).strip;
        for (auto* value : { &strip.compEnabled, &strip.eqEnabled, &strip.mute, &strip.compKeyListen })
            ctx.keep (*value);
        ctx.keep (strip.compMode);
        ctx.keep (strip.compKeySource);
        ctx.keep (strip.busAssign[0]);
        ctx.cleanup ([&strip, values = strip.comp.values()] { strip.comp.setValues (values); });
        ctx.cleanup ([&track = session.track (t)] { track.regions.clear(); });
    }
    auto& bus = session.bus (0).strip;
    ctx.keep (bus.compEnabled);
    ctx.keep (bus.compKeySource);
    ctx.cleanup ([&bus, values = bus.comp.values()] { bus.comp.setValues (values); });
    auto& master = session.master();
    for (auto* value : { &master.compEnabled, &master.tapeEnabled, &master.eqEnabled })
        ctx.keep (*value);
    ctx.cleanup ([&session] { session.recomputeRtCounters(); });
}

// The master's left channel over the play.
std::vector<float> play (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    ctx.session().recomputeRtCounters();
    engine.stop();
    engine.prepareForSelfTest (kRate, kFrames);
    engine.getTransport().setPlayhead (0);
    engine.getPlaybackEngine().preparePlayback();
    engine.play();
    std::vector<float> out;
    out.reserve ((std::size_t) kPlayFrames + (std::size_t) kFrames);
    while ((int) out.size() < kPlayFrames)
    {
        if (out.size() % (16 * kFrames) == 0) engine.servicePlaybackForScenario();
        ctx.pump (1);
        const auto& block = ctx.lastBlock (0);
        out.insert (out.end(), block.begin(), block.end());
    }
    engine.stop();
    return out;
}

// Where the burst reaches the output, and where the compressor has it 6 dB
// under its uncompressed level.
struct Duck
{
    int arrival = -1;
    int duck = -1;
    int reaction() const noexcept { return duck - arrival; }
};

Duck measureDuck (const std::vector<float>& out, float burstLevel)
{
    static constexpr int kWindow = 48;
    Duck d;
    for (std::size_t i = 0; i < out.size(); ++i)
        if (std::abs (out[i]) > 0.4f * burstLevel) { d.arrival = (int) i; break; }
    if (d.arrival < 0) return d;
    for (int i = d.arrival; i + kWindow < (int) out.size(); ++i)
    {
        float peak = 0.0f;
        for (int k = 0; k < kWindow; ++k) peak = std::max (peak, std::abs (out[(std::size_t) (i + k)]));
        if (peak < 0.5f * burstLevel) { d.duck = i; break; }
    }
    return d;
}

double rmsDb (const std::vector<float>& v, int from, int to)
{
    double sum = 0.0;
    for (int i = std::max (0, from); i < std::min (to, (int) v.size()); ++i)
        sum += (double) v[(std::size_t) i] * (double) v[(std::size_t) i];
    return 10.0 * std::log10 (std::max (1.0e-24, sum / std::max (1, to - from)));
}

std::string str (double v)
{
    char text[32] {};
    std::snprintf (text, sizeof text, "%.2f", v);
    return text;
}

ScenarioResult keyedTrackDucks (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    keepSettings (ctx);
    ctx.cleanup ([&engine] { engine.applyDesiredWorkers(); });

    const auto withBurst = ctx.tempDir() / "burst.wav";
    const auto quiet = ctx.tempDir() / "quiet.wav";
    if (! writeProgramme (withBurst, true) || ! writeProgramme (quiet, false))
        return ScenarioResult::fail ("could not write the programme");
    session.master().compEnabled.store (false);
    session.master().tapeEnabled.store (false);
    session.master().eqEnabled.store (false);
    session.bus (0).strip.compEnabled.store (false);
    for (int t = 0; t < 3; ++t)
    {
        auto& strip = session.track (t).strip;
        strip.eqEnabled.store (false);
        strip.compEnabled.store (false);
        strip.mute.store (false);
        strip.busAssign[0].store (false);
        session.setTrackKeySource (t, ChannelStripParams::kNoKeySource);
        session.track (t).regions.clear();
    }
    auto& keyed = session.track (1).strip;
    keyed.compMode.store (2);
    keyed.comp.set (CompParamId::VcaThreshold, -20.0f);
    keyed.compEnabled.store (true);

    // The burst through a centred mono strip, on the master's left side.
    const float burstLevel = 0.7f * 0.70710678f;

    // On its own key.
    placeRegion (ctx, 1, withBurst);
    session.track (0).strip.mute.store (true);
    const auto own = measureDuck (play (ctx), burstLevel);
    const int ownLatency = engine.getMixLatencySamples();
    const int compLatency = engine.getChannelStrip (0).getCompressor (false).latencySamples();
    ctx.note ("on its own key the burst arrives at " + std::to_string (own.arrival) + " and is 6 dB down "
              + std::to_string (own.reaction()) + " samples later; mix latency " + std::to_string (ownLatency));
    if (! ctx.expect (own.arrival >= 0 && own.duck > own.arrival, "the compressor did not duck the burst on its own key"))
        return ctx.verdict();

    const int maxWorkers = std::max (1, std::min (6, (int) std::thread::hardware_concurrency() - 2));
    for (const int workers : { 0, maxWorkers })
    {
        engine.setWorkerCountForTest (workers);
        const std::string at = " with " + std::to_string (engine.activeDspWorkersForTest()) + " DSP workers";

        // Keyed from a muted track that plays the same programme: it ducks as
        // on its own key, one compressor latency later on every track.
        placeRegion (ctx, 0, withBurst);
        session.track (0).strip.mute.store (true);
        if (! ctx.expect (session.setTrackKeySource (1, 0), "the session refused to key track 2 from track 1"))
            return ctx.verdict();
        ctx.expect (! session.setTrackKeySource (0, 1), "the session let track 1 key from the track it keys");
        const auto out = play (ctx);
        const auto fromKey = measureDuck (out, burstLevel);
        const int keyedLatency = engine.getMixLatencySamples();
        ctx.note ("keyed" + at + ": arrives at " + std::to_string (fromKey.arrival) + ", 6 dB down "
                  + std::to_string (fromKey.reaction()) + " samples later; mix latency "
                  + std::to_string (keyedLatency));
        ctx.expect (keyedLatency == ownLatency + compLatency,
                    "a key moved the mix latency by " + std::to_string (keyedLatency - ownLatency)
                        + ", not the compressor latency " + std::to_string (compLatency) + at);
        ctx.expect (std::abs (fromKey.arrival - (own.arrival + compLatency)) <= 1,
                    "the keyed track's burst arrived at " + std::to_string (fromKey.arrival) + ", not "
                        + std::to_string (own.arrival + compLatency) + at);
        ctx.expect (fromKey.duck > fromKey.arrival && std::abs (fromKey.reaction() - own.reaction()) <= 2,
                    "keyed, the compressor took " + std::to_string (fromKey.reaction())
                        + " samples to duck the burst, on its own key " + std::to_string (own.reaction()) + at);

        // Keyed, a quiet tone the compressor would leave alone ducks under
        // the key's burst and nowhere else.
        placeRegion (ctx, 1, quiet);
        const auto ducked = play (ctx);
        const int burst = kBurstAt + keyedLatency;
        const double before = rmsDb (ducked, burst - 9000, burst - 3000);
        const double under = rmsDb (ducked, burst + 1000, burst + kBurstLength - 500);
        ctx.note ("a quiet tone keyed from the burst" + at + ": " + str (before) + " dB before it, "
                  + str (under) + " dB under it");
        ctx.expect (under < before - 10.0, "the key's burst ducked the keyed tone by only "
                                               + str (before - under) + " dB" + at);
        placeRegion (ctx, 1, withBurst);
        session.setTrackKeySource (1, ChannelStripParams::kNoKeySource);
    }
    // A plug-in with latency on the source: its delay compensation holds the
    // key in time too. Tape Machine 2 also colours the key, its level and the
    // rise of its envelope (the source heard alone shows the rise), which
    // moves when the detector reacts by a few dozen samples; so the reaction
    // is held to half the plug-in's latency, which a key left uncompensated
    // would be off by in full.
    {
        engine.setWorkerCountForTest (0);
        auto& sourceStrip = engine.getChannelStrip (0);
        ctx.keep (sourceStrip.insertMode);
        ctx.cleanup ([&sourceStrip] { sourceStrip.unloadBuiltin(); });
        sourceStrip.insertMode.store (ChannelStrip::kInsertPlugin);
        std::string error;
        if (sourceStrip.loadBuiltin ("dusk.builtin.tape", error))
        {
            placeRegion (ctx, 0, withBurst);
            placeRegion (ctx, 1, withBurst);
            session.track (0).strip.mute.store (true);
            session.setTrackKeySource (1, 0);
            const int insertLatency = sourceStrip.getInsertPluginLatencySamples();
            const auto fromTape = measureDuck (play (ctx), burstLevel);
            const int tapeLatency = engine.getMixLatencySamples();
            ctx.note ("keyed through a source with " + std::to_string (insertLatency)
                      + " samples of plug-in latency: arrives at " + std::to_string (fromTape.arrival)
                      + ", 6 dB down " + std::to_string (fromTape.reaction()) + " samples later; mix latency "
                      + std::to_string (tapeLatency));
            ctx.expect (insertLatency > 0, "the tape on the source reports no latency");
            ctx.expect (tapeLatency == ownLatency + compLatency + insertLatency,
                        "the source's plug-in latency moved the mix latency by "
                            + std::to_string (tapeLatency - ownLatency - compLatency));
            ctx.expect (fromTape.duck > fromTape.arrival
                            && std::abs (fromTape.reaction() - own.reaction()) < insertLatency / 2,
                        "keyed through the tape, the compressor took " + std::to_string (fromTape.reaction())
                            + " samples to duck the burst, on its own key " + std::to_string (own.reaction()));
            // The source alone, through the tape, against the keyed track's own
            // burst in the same mix: where its envelope crosses the same level.
            session.track (0).strip.mute.store (false);
            session.track (1).strip.mute.store (true);
            const auto taped = measureDuck (play (ctx), burstLevel);
            session.track (1).strip.mute.store (false);
            session.track (0).strip.mute.store (true);
            ctx.note ("the source alone through the tape reaches the arrival level at " + std::to_string (taped.arrival)
                      + ", " + std::to_string (taped.arrival - fromTape.arrival)
                      + " samples after the keyed track's own burst");
            session.setTrackKeySource (1, ChannelStripParams::kNoKeySource);
        }
        else
            ctx.note ("no Tape Machine 2 here to give the source latency: " + error);
        sourceStrip.unloadBuiltin();
    }
    keyed.compEnabled.store (false);

    // A bus keyed from the muted track: a quiet tone routed to it ducks.
    {
        engine.setWorkerCountForTest (0);
        session.track (1).strip.mute.store (true);
        placeRegion (ctx, 2, quiet);
        session.track (2).strip.busAssign[0].store (true);
        auto& bus = session.bus (0).strip;
        bus.comp.set (CompParamId::BusThreshold, -20.0f);
        bus.compEnabled.store (true);
        if (! ctx.expect (session.setBusKeySource (0, 0), "the session refused to key bus 1 from track 1"))
            return ctx.verdict();
        const auto out = play (ctx);
        const int burst = kBurstAt + engine.getMixLatencySamples();
        const double before = rmsDb (out, burst - 9000, burst - 3000);
        const double under = rmsDb (out, burst + 2000, burst + kBurstLength - 500);
        ctx.note ("a bus keyed from the burst: " + str (before) + " dB before it, " + str (under) + " dB under it");
        ctx.expect (under < before - 6.0, "the key's burst ducked the bus by only " + str (before - under) + " dB");
        session.setBusKeySource (0, ChannelStripParams::kNoKeySource);
    }

    // A third strip's latency makes both the programme and its key wait. The
    // keyed strip needs one more compressor delay before its own detector.
    {
        session.bus (0).strip.compEnabled.store (false);
        auto& latencyTrack = session.track (2);
        latencyTrack.regions.clear();
        auto& latencyStrip = engine.getChannelStrip (2);
        ctx.keep (latencyStrip.insertMode);
        ctx.cleanup ([&latencyTrack, routing = latencyTrack.hardwareInsert.routing.current()]
        {
            latencyTrack.hardwareInsert.routing.publish (std::make_unique<HardwareInsertRouting> (routing));
        });
        auto routing = std::make_unique<HardwareInsertRouting>();
        routing->latencySamples = ChannelStrip::kMaxPdcSamples;
        latencyTrack.hardwareInsert.routing.publish (std::move (routing));
        latencyStrip.insertMode.store (ChannelStrip::kInsertHardware);

        keyed.mute.store (false);
        keyed.compEnabled.store (true);
        if (! ctx.expect (session.setTrackKeySource (1, 0), "the session refused the key source"))
            return ctx.verdict();
        const auto atCeiling = measureDuck (play (ctx), burstLevel);
        const int extraDelay = ChannelStrip::kMaxPdcSamples + compLatency;
        ctx.expect (engine.getMixLatencySamples() == ownLatency + extraDelay,
                    "the reported mix delay did not include the insert and key delays");
        ctx.expect (engine.getChannelStrip (1).getFreezeCaptureDelaySamples() == extraDelay,
                    "the freeze capture delay did not include the insert and key delays");
        ctx.expect (std::abs (atCeiling.arrival - (own.arrival + extraDelay)) <= 1,
                    "the burst arrived at " + std::to_string (atCeiling.arrival) + " instead of "
                        + std::to_string (own.arrival + extraDelay));
        ctx.expect (atCeiling.duck > atCeiling.arrival && std::abs (atCeiling.reaction() - own.reaction()) <= 2,
                    "the key and programme did not align at the insert compensation limit");
    }
    return ctx.verdict();
}

// Freezes `track` as the Freeze command does, with the render run here at
// the playback's own oversampling, so the print is what the track played.
bool freezeTrack (ScenarioContext& ctx, int track)
{
    auto& engine = ctx.engine();
    SessionFile out;
    std::int64_t length = 0;
    if (! engine.freezePrepare (track, out, length)) return false;
    BounceEngine bounce (engine, ctx.session(), OfflineRenderQuality::MatchPlayback);
    const bool rendered = bounce.renderFreezeTrack (track, out, length, kRate);
    // A render hands the engine back to the device, whose restart re-prepares
    // it; this world has no device, and its blocks come from the pump.
    engine.detachAudioCallback();
    if (! rendered) return false;
    engine.commitFreeze (track, out, length);
    engine.prepareForSelfTest (kRate, kFrames);
    return ctx.session().track (track).frozen.load();
}

// A keyed track frozen keeps the ducking its key gave it, in time, and a
// frozen source still keys from its print.
ScenarioResult frozenKeys (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    keepSettings (ctx);
    ctx.cleanup ([&engine] { engine.unfreezeTrack (0); engine.unfreezeTrack (1); });
    const auto withBurst = ctx.tempDir() / "burst.wav";
    if (! writeProgramme (withBurst, true))
        return ScenarioResult::fail ("could not write the programme");
    session.master().compEnabled.store (false);
    session.master().tapeEnabled.store (false);
    session.master().eqEnabled.store (false);
    for (int t = 0; t < 3; ++t)
    {
        auto& strip = session.track (t).strip;
        strip.eqEnabled.store (false);
        strip.compEnabled.store (false);
        strip.mute.store (false);
        strip.busAssign[0].store (false);
        session.setTrackKeySource (t, ChannelStripParams::kNoKeySource);
        session.track (t).regions.clear();
    }
    auto& keyed = session.track (1).strip;
    keyed.compMode.store (2);
    keyed.comp.set (CompParamId::VcaThreshold, -20.0f);
    keyed.compEnabled.store (true);
    placeRegion (ctx, 0, withBurst);
    placeRegion (ctx, 1, withBurst);
    session.track (0).strip.mute.store (true);
    if (! ctx.expect (session.setTrackKeySource (1, 0), "the session refused to key track 2 from track 1"))
        return ctx.verdict();
    const float burstLevel = 0.7f * 0.70710678f;

    const auto live = measureDuck (play (ctx), burstLevel);
    const int liveLatency = engine.getMixLatencySamples();
    ctx.note ("live: arrives at " + std::to_string (live.arrival) + ", 6 dB down " + std::to_string (live.reaction())
              + " samples later; mix latency " + std::to_string (liveLatency));
    if (! ctx.expect (live.arrival >= 0 && live.duck > live.arrival, "the keyed track did not duck live"))
        return ctx.verdict();

    if (! ctx.expect (freezeTrack (ctx, 1), "track 2 did not freeze: " + engine.getLastFreezeError().toStdString()))
        return ctx.verdict();
    const auto frozen = measureDuck (play (ctx), burstLevel);
    const int frozenLatency = engine.getMixLatencySamples();
    ctx.note ("keyed track frozen: arrives at " + std::to_string (frozen.arrival) + ", 6 dB down "
              + std::to_string (frozen.reaction()) + " samples later; mix latency " + std::to_string (frozenLatency));
    ctx.expect (frozen.arrival >= 0
                    && std::abs ((frozen.arrival - frozenLatency) - (live.arrival - liveLatency)) <= 1,
                "the frozen keyed track does not sound where it did");
    ctx.expect (frozen.duck > frozen.arrival && std::abs (frozen.reaction() - live.reaction()) <= 2,
                "frozen, the keyed track ducks " + std::to_string (frozen.reaction())
                    + " samples after the burst, live " + std::to_string (live.reaction()));
    engine.unfreezeTrack (1);

    if (! ctx.expect (freezeTrack (ctx, 0), "track 1 did not freeze: " + engine.getLastFreezeError().toStdString()))
        return ctx.verdict();
    const auto fromPrint = measureDuck (play (ctx), burstLevel);
    ctx.note ("keyed from a frozen source: arrives at " + std::to_string (fromPrint.arrival) + ", 6 dB down "
              + std::to_string (fromPrint.reaction()) + " samples later");
    ctx.expect (std::abs (fromPrint.arrival - live.arrival) <= 1,
                "keyed from a frozen source, the track does not sound where it did");
    ctx.expect (fromPrint.duck > fromPrint.arrival && std::abs (fromPrint.reaction() - live.reaction()) <= 2,
                "keyed from a frozen source, the track ducks " + std::to_string (fromPrint.reaction())
                    + " samples after the burst, from the live source " + std::to_string (live.reaction()));
    engine.unfreezeTrack (0);
    session.setTrackKeySource (1, ChannelStripParams::kNoKeySource);
    return ctx.verdict();
}

const ScenarioRegistrar frozenKeysRegistrar { Scenario {
    "comp.sidechain_freeze", { "comp", "sidechain", "strip", "freeze" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult> { return frozenKeys (ctx); }, 180000 } };

const ScenarioRegistrar keyedTrackDucksRegistrar { Scenario {
    "comp.sidechain_key_ducks", { "comp", "sidechain", "strip", "bus", "multicore" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult> { return keyedTrackDucks (ctx); } } };
} // namespace
} // namespace duskstudio::scenario
