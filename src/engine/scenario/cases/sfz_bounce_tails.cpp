#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../BounceEngine.h"
#include "../../audiofile/FileReader.h"
#include "../../audiofile/FileWriter.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../foundation/Fs.h"
#include "../../../session/Session.h"

#if DUSKSTUDIO_HAS_MULTISAMPLE
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace duskstudio::scenario
{
namespace
{
constexpr double kRate = ScenarioContext::kSampleRate;
constexpr int kTrack = 20;
constexpr int kOtherTrack = 21;
constexpr int kKeyedBus = 2;
constexpr int kAux = 1;
constexpr int kNotes = 8;
constexpr int kFirstKey = 48;
constexpr int kLostNote = kNotes / 2;
// The instrument plays its samples four octaves up, which takes a voice past
// the part sfizz keeps in memory within its first block.
constexpr int kSpeed = 16;
constexpr std::int64_t kNoteFrames = 24000;
constexpr std::int64_t kSpacing = 2 * kNoteFrames;

bool writeSample (const std::filesystem::path& path)
{
    std::vector<float> samples ((std::size_t) (kNoteFrames * kSpeed));
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = 0.25f * (float) std::sin (2.0 * 3.141592653589793 * (440.0 / kSpeed) * (double) i / kRate);
    dusk::audio::WriteSpec spec;
    spec.sampleRate = kRate;
    spec.numChannels = 1;
    spec.bitsPerSample = 16;
    auto writer = dusk::audio::FileWriter::create (path, spec);
    return writer != nullptr && writer->writeInterleaved (samples.data(), (std::int64_t) samples.size());
}

double rms (const std::vector<float>& samples, std::int64_t from, std::int64_t to)
{
    to = std::min (to, (std::int64_t) samples.size());
    if (to <= from) return 0.0;
    double sum = 0.0;
    for (auto i = from; i < to; ++i) sum += (double) samples[(std::size_t) i] * samples[(std::size_t) i];
    return std::sqrt (sum / (double) (to - from));
}

struct Run
{
    bool loaded = false, loadSucceeded = false;
    std::unique_ptr<BounceEngine> bounce;
    std::atomic<bool> finished { false };
    bool ok = false;
    std::string error;
};

void checkBounce (ScenarioContext& ctx, const std::filesystem::path& path)
{
    auto reader = dusk::audio::FileReader::open (path);
    if (! ctx.expect (reader != nullptr, "the bounce wrote no readable file")) return;
    const auto frames = reader->info().numFrames;
    std::vector<float> left ((std::size_t) frames, 0.0f), right ((std::size_t) frames, 0.0f);
    float* dest[] = { left.data(), right.data() };
    reader->read (dest, std::min (2, reader->info().numChannels), 0, frames);

    // Two windows of 100 ms, clear of the note's start and end.
    constexpr std::int64_t kWindow = 4800, kMargin = 2400;
    int cutShort = 0;
    for (int note = 0; note < kNotes; ++note)
    {
        const auto start = note * kSpacing;
        const auto early = rms (left, start + kMargin, start + kMargin + kWindow);
        const auto late = rms (left, start + kNoteFrames - kMargin - kWindow, start + kNoteFrames - kMargin);
        ctx.note ("note " + std::to_string (note + 1) + ": level " + std::to_string (early)
                  + " near its start, " + std::to_string (late) + " near its end");
        if (early < 1.0e-3 || std::abs (late - early) > 0.05 * early) ++cutShort;
    }
    ctx.expect (cutShort == 0, std::to_string (cutShort) + " of " + std::to_string (kNotes)
                               + " samples did not sound to their end in the bounce");
}

// A realtime render is clocked by the blocks pumped here.
void renderTo (ScenarioContext& ctx, const std::shared_ptr<Run>& run,
               const std::function<bool (BounceEngine&)>& start, std::function<void()> then,
               bool realtime = false)
{
    run->finished.store (false, std::memory_order_relaxed);
    run->bounce = std::make_unique<BounceEngine> (ctx.engine(), ctx.session());
    run->bounce->onFinished = [raw = run.get()] (bool ok, std::string error)
    {
        raw->ok = ok;
        raw->error = std::move (error);
        raw->finished.store (true, std::memory_order_release);
    };
    if (! ctx.expect (start (*run->bounce), "the render refused to start: " + run->bounce->getLastError()))
    { ctx.complete (ctx.verdict()); return; }
    ctx.waitUntil ([&ctx, run, realtime]
    {
        if (realtime) ctx.pump (8);
        return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering();
    }, 90000, std::move (then), "the render never finished");
}

void bounceTo (ScenarioContext& ctx, const std::shared_ptr<Run>& run, const std::filesystem::path& out,
               std::function<void()> then, BounceEngine::Mode mode = BounceEngine::Mode::MasterMix,
               bool realtime = false)
{
    renderTo (ctx, run, [out, mode, realtime] (BounceEngine& bounce)
    {
        return bounce.start (out, kRate, 1024, 0.2, mode, BounceEngine::Format::Wav, 320, 24, realtime);
    }, std::move (then), realtime);
}

void expectLostSample (ScenarioContext& ctx, const Run& run, const std::string& render)
{
    ctx.expect (! run.ok, render + " with a missing sample finished as if it were whole");
    ctx.expect (run.error == "A sample of the soundfont on track " + std::to_string (kTrack + 1)
                                 + " could not be read. Check that the drive holding its files is connected, "
                                   "then render again.",
                render + " with a missing sample ended with '" + run.error + "'");
}

// With the sample gone and its track muted, keying a bus: a bus out of the mix
// does not need the key, and one in it does.
void bounceKeyedBus (ScenarioContext& ctx, const std::shared_ptr<Run>& run, const std::filesystem::path& out,
                     std::function<void()> then)
{
    auto& session = ctx.session();
    auto& bus = session.bus (kKeyedBus).strip;
    if (! ctx.expect (session.setBusKeySource (kKeyedBus, kTrack), "the session refused the bus's key"))
    { ctx.complete (ctx.verdict()); return; }
    bus.compEnabled.store (true);
    bus.mute.store (true);
    session.track (kTrack).strip.mute.store (true);
    bounceTo (ctx, run, out, [&ctx, &session, &bus, run, out, then = std::move (then)]
    {
        ctx.expect (run->ok, "a missing sample that keys a muted bus failed the bounce: " + run->error);
        bus.mute.store (false);
        bounceTo (ctx, run, out, [&ctx, &session, &bus, run, then]
        {
            expectLostSample (ctx, *run, "a bounce with a bus keyed from the track");
            session.setBusKeySource (kKeyedBus, ChannelStripParams::kNoKeySource);
            bus.compEnabled.store (false);
            session.track (kTrack).strip.mute.store (false);
            then();
        });
    });
}

// The song with nothing but this note, at its start.
std::unique_ptr<std::vector<MidiRegion>> songOfOne (const std::vector<MidiRegion>& song, int note)
{
    auto one = std::make_unique<std::vector<MidiRegion>> (1, song.front());
    auto& region = one->front();
    auto only = region.notes[(std::size_t) note];
    only.startTick = 0;
    region.notes.assign (1, only);
    region.lengthInSamples /= kNotes;
    region.lengthInTicks /= kNotes;
    return one;
}

struct Leg
{
    std::string render;
    std::function<void()> prepare;
    bool needsSample = false;
    BounceEngine::Mode mode = BounceEngine::Mode::MasterMix;
    bool realtime = false;
};

void bounceLegs (ScenarioContext& ctx, const std::shared_ptr<Run>& run, const std::filesystem::path& out,
                 const std::shared_ptr<const std::vector<Leg>>& legs, std::size_t index, std::function<void()> then)
{
    if (index == legs->size()) { then(); return; }
    const auto& leg = (*legs)[index];
    leg.prepare();
    bounceTo (ctx, run, out, [&ctx, run, out, legs, index, then = std::move (then)]
    {
        const auto& done = (*legs)[index];
        if (done.needsSample) expectLostSample (ctx, *run, done.render);
        else                  ctx.expect (run->ok, done.render + " failed over a missing sample: " + run->error);
        bounceLegs (ctx, run, out, legs, index + 1, then);
    }, leg.mode, leg.realtime);
}

// With the sample gone, a track that plays needs it only where its sound gets
// into the file: not through a muted bus or a muted aux return, but through an
// open one, and in the stem it has of its own.
void bounceRoutedTrack (ScenarioContext& ctx, const std::shared_ptr<Run>& run, const std::filesystem::path& out,
                        std::function<void()> then)
{
    auto& regions = ctx.session().track (kTrack).midiRegions;
    const auto song = regions.current();
    regions.publish (songOfOne (song, kLostNote));
    auto& strip = ctx.session().track (kTrack).strip;
    auto& busMute = ctx.session().bus (kKeyedBus).strip.mute;
    auto& auxMute = ctx.session().auxLane (kAux).params.mute;
    auto& send = strip.auxSendDb[(std::size_t) kAux];
    auto& assigned = strip.busAssign[(std::size_t) kKeyedBus];
    const auto legs = std::make_shared<const std::vector<Leg>> (std::vector<Leg> {
        { "a bounce with the track on a muted bus", [&] { assigned.store (true); busMute.store (true); } },
        { "a stem of a track on a muted bus", [] {}, true, BounceEngine::Mode::Stems },
        { "a bounce with the track on a muted bus and sent to a muted aux",
          [&] { send.store (0.0f); auxMute.store (true); } },
        { "a bounce with the track on a muted bus and sent to an aux", [&] { auxMute.store (false); }, true },
        { "a bounce with the track on a bus",
          [&] { send.store (ChannelStripParams::kAuxSendOffDb); busMute.store (false); }, true },
        { "a realtime bounce with the track on a bus", [] {}, true, BounceEngine::Mode::MasterMix, true },
        { "a realtime bounce with the track on a muted bus", [&] { busMute.store (true); }, false,
          BounceEngine::Mode::MasterMix, true },
    });
    bounceLegs (ctx, run, out, legs, 0, [&assigned, &busMute, &regions, song, then = std::move (then)]
    {
        regions.publish (std::make_unique<std::vector<MidiRegion>> (song));
        assigned.store (false);
        busMute.store (false);
        then();
    });
}

// With the sample gone, a note of it played live after the render was accepted,
// while the engine still plays live, is not the render's.
void bounceAfterLiveLoss (ScenarioContext& ctx, const std::shared_ptr<Run>& run, const std::filesystem::path& out,
                          bool realtime, std::function<void()> then)
{
    auto& regions = ctx.session().track (kTrack).midiRegions;
    const auto song = regions.current();
    regions.publish (songOfOne (song, 0));

    renderTo (ctx, run, [&ctx, out, realtime] (BounceEngine& bounce)
    {
        bounce.onAccepted = [&ctx]
        {
            auto& engine = ctx.engine();
            const auto& strip = engine.getChannelStrip (kTrack);
            const auto before = strip.soundfontReadFailures();
            ctx.expect (engine.auditionNoteOn (kTrack, 1, kFirstKey + kLostNote, 127), "the live note was not taken");
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (10);
            while (strip.soundfontReadFailures() == before && std::chrono::steady_clock::now() < deadline)
            {
                ctx.pump (1);
                std::this_thread::sleep_for (std::chrono::milliseconds (1));
            }
            ctx.expect (strip.soundfontReadFailures() != before, "the live note did not miss its sample");
            engine.auditionNoteOff (kTrack, 1, kFirstKey + kLostNote);
        };
        return bounce.start (out, kRate, 1024, 0.2, BounceEngine::Mode::MasterMix, BounceEngine::Format::Wav,
                             320, 24, realtime);
    }, [&ctx, &regions, run, song, realtime, then = std::move (then)]
    {
        ctx.expect (run->ok, std::string ("a sample missed by a live note before the render failed the ")
                                 + (realtime ? "realtime " : "") + "bounce: " + run->error);
        regions.publish (std::make_unique<std::vector<MidiRegion>> (song));
        then();
    }, realtime);
}

// With the sample gone, renders the soundfont's track has no part in finish, and
// one in which it is muted but keys another track's compressor does not, once
// that compressor is on.
void renderAroundLostSample (ScenarioContext& ctx, const std::shared_ptr<Run>& run, std::function<void()> then)
{
    auto& session = ctx.session();
    const auto out = ctx.sessionDir() / "without.wav";
    const auto freeze = [out] (BounceEngine& bounce)
    {
        return bounce.startFreeze (kOtherTrack, out, kNotes * kSpacing, kRate);
    };
    const auto keyed = [&ctx, &session, run, out, freeze, then = std::move (then)]
    {
        session.track (kOtherTrack).strip.compEnabled.store (true);
        bounceTo (ctx, run, out, [&ctx, &session, run, freeze, then]
        {
            expectLostSample (ctx, *run, "a bounce keyed from the track");
            renderTo (ctx, run, freeze, [&ctx, &session, run, then]
            {
                expectLostSample (ctx, *run, "a freeze keyed from the track");
                session.setTrackKeySource (kOtherTrack, ChannelStripParams::kNoKeySource);
                session.track (kOtherTrack).strip.compEnabled.store (false);
                session.track (kTrack).strip.mute.store (false);
                then();
            });
        });
    };
    session.track (kOtherTrack).strip.compEnabled.store (false);
    if (! ctx.expect (session.setTrackKeySource (kOtherTrack, kTrack), "the session refused the key"))
    { ctx.complete (ctx.verdict()); return; }
    renderTo (ctx, run, freeze, [&ctx, &session, run, out, keyed]
    {
        ctx.expect (run->ok, "a missing sample on a track that keys a compressor that is off failed a freeze: "
                                 + run->error);
        session.track (kTrack).strip.mute.store (true);
        bounceTo (ctx, run, out, [&ctx, run, keyed]
        {
            ctx.expect (run->ok, "a missing sample on a muted track that keys a compressor that is off "
                                 "failed the bounce: " + run->error);
            keyed();
        });
    });
}

// An offline bounce outruns the disk. The sampler has to be told, or every
// sample that was not played before loses its tail in the file. With a sample
// gone there is no whole file to make, so the bounce fails and the one from
// before stays.
std::optional<ScenarioResult> bouncePlaysWholeSamples (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (kTrack);
    if (engine.getChannelStrip (kTrack).getNativeMultisampleSlot().getInstance() != nullptr)
        return ScenarioResult::skip ("requires an empty soundfont slot");

    std::string instrument = "<global> loop_mode=one_shot transpose=48\n";
    for (int note = 0; note < kNotes; ++note)
    {
        const auto name = std::to_string (note) + ".wav";
        if (! ctx.expect (writeSample (ctx.tempDir() / name), "could not write a sample"))
            return ctx.verdict();
        instrument += "<region> key=" + std::to_string (kFirstKey + note) + " sample=" + name + "\n";
    }
    const auto soundfont = ctx.tempDir() / "tails.sfz";
    if (! ctx.expect (dusk::fs::writeStringToFile (soundfont, instrument), "could not create the instrument"))
        return ctx.verdict();

    ctx.keep (track.mode);
    ctx.keep (track.strip.mute);
    ctx.keep (session.track (kOtherTrack).strip.compEnabled);
    ctx.keep (session.bus (kKeyedBus).strip.compEnabled);
    ctx.keep (session.bus (kKeyedBus).strip.mute);
    ctx.keep (session.auxLane (kAux).params.mute);
    ctx.keep (track.strip.busAssign[(std::size_t) kKeyedBus]);
    ctx.keep (track.strip.auxSendDb[(std::size_t) kAux]);
    ctx.cleanup ([&session]
    {
        session.setTrackKeySource (kOtherTrack, ChannelStripParams::kNoKeySource);
        session.setBusKeySource (kKeyedBus, ChannelStripParams::kNoKeySource);
    });
    ctx.cleanup ([&engine, &track]
    {
        track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>>());
        engine.cancelNativeMultisampleLoad (kTrack);
        engine.suspendProcessing();
        engine.getChannelStrip (kTrack).unloadNativeMultisample();
        engine.resumeProcessing();
    });

    track.mode.store ((int) Track::Mode::Midi);
    const float bpm = session.tempoBpm.load (std::memory_order_relaxed);
    MidiRegion region;
    region.lengthInSamples = kNotes * kSpacing;
    region.lengthInTicks = samplesToTicks (region.lengthInSamples, kRate, bpm);
    for (int note = 0; note < kNotes; ++note)
        region.notes.push_back ({ 1, kFirstKey + note, 127,
                                  samplesToTicks (note * kSpacing, kRate, bpm),
                                  samplesToTicks (kNoteFrames, kRate, bpm) });
    track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (1, region));

    const auto run = std::make_shared<Run>();
    if (! ctx.expect (engine.requestNativeMultisampleLoad (kTrack, soundfont, {},
                          [run] (bool success, std::string error)
                          { run->loaded = true; run->loadSucceeded = success; run->error = std::move (error); },
                          -1, false),
                      "the soundfont load was refused"))
        return ctx.verdict();

    ctx.waitUntil ([&engine, run]
    {
        engine.serviceMultisampleLoads();
        return run->loaded && ! engine.hasPendingMultisampleLoads();
    }, 10000, [&ctx, run]
    {
        if (! ctx.expect (run->loadSucceeded, "the soundfont did not load: " + run->error))
        { ctx.complete (ctx.verdict()); return; }

        ctx.cleanup ([run] { run->bounce.reset(); });
        const auto out = ctx.sessionDir() / "tails.wav";
        const auto sample = ctx.tempDir() / (std::to_string (kLostNote) + ".wav");
        const auto away = ctx.tempDir() / "unplugged.wav";
        std::error_code moved;
        std::filesystem::rename (sample, away, moved);
        if (! ctx.expect (! moved && dusk::fs::writeStringToFile (out, "the bounce before this one"),
                          "could not take a sample away"))
        { ctx.complete (ctx.verdict()); return; }

        bounceTo (ctx, run, out, [&ctx, run, out, sample, away]
        {
            expectLostSample (ctx, *run, "a bounce");
            ctx.expect (dusk::fs::loadFileAsString (out) == "the bounce before this one",
                        "the bounce with a missing sample replaced the file from before");
            const auto putBack = [&ctx, run, out, sample, away]
            {
                std::error_code returned;
                std::filesystem::rename (away, sample, returned);
                if (! ctx.expect (! returned, "could not put the sample back"))
                { ctx.complete (ctx.verdict()); return; }

                bounceTo (ctx, run, out, [&ctx, run, out]
                {
                    if (ctx.expect (run->ok, "the bounce failed: " + run->error))
                        checkBounce (ctx, out);
                    ctx.complete (ctx.verdict());
                });
            };
            const auto without = ctx.sessionDir() / "without.wav";
            const auto liveLoss = [&ctx, run, without, putBack]
            {
                bounceAfterLiveLoss (ctx, run, without, false, [&ctx, run, without, putBack]
                {
                    bounceAfterLiveLoss (ctx, run, without, true, putBack);
                });
            };
            renderAroundLostSample (ctx, run, [&ctx, run, without, liveLoss]
            {
                bounceKeyedBus (ctx, run, without, [&ctx, run, without, liveLoss]
                {
                    bounceRoutedTrack (ctx, run, without, liveLoss);
                });
            });
        });
    }, "the soundfont load did not finish");
    return std::nullopt;
}

const ScenarioRegistrar registrar { Scenario {
    "sfz.bounce_plays_whole_samples", { "sfz", "bounce", "midi" }, Needs::Engine, {},
    bouncePlaysWholeSamples, 120000 } };
} // namespace
} // namespace duskstudio::scenario
#endif
