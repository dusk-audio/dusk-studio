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
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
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

struct NoteLevel
{
    double early = 0.0, late = 0.0;
};

// Each note of the song as the file has it, in two windows of 100 ms clear of the
// note's start and end. Empty, after a failed expectation, without a file to read.
std::vector<NoteLevel> noteLevels (ScenarioContext& ctx, const std::filesystem::path& path)
{
    auto reader = dusk::audio::FileReader::open (path);
    if (! ctx.expect (reader != nullptr, "the bounce wrote no readable file")) return {};
    const auto frames = reader->info().numFrames;
    std::vector<float> left ((std::size_t) frames, 0.0f), right ((std::size_t) frames, 0.0f);
    float* dest[] = { left.data(), right.data() };
    reader->read (dest, std::min (2, reader->info().numChannels), 0, frames);

    constexpr std::int64_t kWindow = 4800, kMargin = 2400;
    std::vector<NoteLevel> levels;
    for (int note = 0; note < kNotes; ++note)
    {
        const auto start = note * kSpacing;
        levels.push_back ({ rms (left, start + kMargin, start + kMargin + kWindow),
                            rms (left, start + kNoteFrames - kMargin - kWindow, start + kNoteFrames - kMargin) });
        ctx.note ("note " + std::to_string (note + 1) + ": level " + std::to_string (levels.back().early)
                  + " near its start, " + std::to_string (levels.back().late) + " near its end");
    }
    return levels;
}

// `silent` is a note the file is meant to have nothing of.
bool checkNotes (ScenarioContext& ctx, const std::vector<NoteLevel>& levels, int silent = -1)
{
    if (levels.empty()) return false;
    int cutShort = 0;
    for (int note = 0; note < (int) levels.size(); ++note)
    {
        const auto [early, late] = levels[(std::size_t) note];
        if (note == silent)
            ctx.expect (early < 1.0e-6 && late < 1.0e-6, "the note without a sample made a sound in the bounce");
        else if (early < 1.0e-3 || std::abs (late - early) > 0.05 * early)
            ++cutShort;
    }
    return ctx.expect (cutShort == 0, std::to_string (cutShort) + " of " + std::to_string (kNotes)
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
                                   "choose Reload in the soundfont's editor, then render again.",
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

std::filesystem::path sampleOf (ScenarioContext& ctx, int note)
{
    return ctx.tempDir() / (std::to_string (note) + ".wav");
}

NativeMultisampleSlot& soundfontSlot (ScenarioContext& ctx)
{
    return ctx.engine().getChannelStrip (kTrack).getNativeMultisampleSlot();
}

// Writes a sample for each of the song's notes, puts the song on the track, and
// takes both away again. False when something of it failed.
bool writeSong (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (kTrack);
    for (int note = 0; note < kNotes; ++note)
        if (! ctx.expect (writeSample (sampleOf (ctx, note)), "could not write a sample"))
            return false;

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
    return true;
}

// Loads an instrument with a region for each of the song's notes into the track.
void loadInstrument (ScenarioContext& ctx, const std::shared_ptr<Run>& run, const std::string& globals,
                     std::function<void()> then)
{
    std::string instrument = globals + "\n";
    for (int note = 0; note < kNotes; ++note)
        instrument += "<region> key=" + std::to_string (kFirstKey + note) + " sample=" + std::to_string (note) + ".wav\n";
    auto& engine = ctx.engine();
    const auto soundfont = ctx.tempDir() / "tails.sfz";
    run->loaded = false;
    if (! ctx.expect (dusk::fs::writeStringToFile (soundfont, instrument), "could not create the instrument")
        || ! ctx.expect (engine.requestNativeMultisampleLoad (kTrack, soundfont, {},
                             [run] (bool success, std::string error)
                             { run->loaded = true; run->loadSucceeded = success; run->error = std::move (error); },
                             -1, false),
                         "the soundfont load was refused"))
    { ctx.complete (ctx.verdict()); return; }

    ctx.waitUntil ([&engine, run]
    {
        engine.serviceMultisampleLoads();
        return run->loaded && ! engine.hasPendingMultisampleLoads();
    }, 10000, [&ctx, run, then]
    {
        if (ctx.expect (run->loadSucceeded, "the soundfont did not load: " + run->error)) then();
        else ctx.complete (ctx.verdict());
    }, "the soundfont load did not finish");
}

constexpr const char* kWholeSamples = "<global> loop_mode=one_shot transpose=48";

// An offline bounce outruns the disk. The sampler has to be told, or every
// sample that was not played before loses its tail in the file. With a sample
// gone there is no whole file to make, so the bounce fails and the one from
// before stays.
std::optional<ScenarioResult> bouncePlaysWholeSamples (ScenarioContext& ctx)
{
    if (soundfontSlot (ctx).getInstance() != nullptr)
        return ScenarioResult::skip ("requires an empty soundfont slot");
    if (! writeSong (ctx)) return ctx.verdict();
    const auto run = std::make_shared<Run>();
    ctx.cleanup ([run] { run->bounce.reset(); });
    loadInstrument (ctx, run, kWholeSamples, [&ctx, run]
    {
        const auto out = ctx.sessionDir() / "tails.wav";
        const auto sample = sampleOf (ctx, kLostNote);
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
                        checkNotes (ctx, noteLevels (ctx, out));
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
    });
    return std::nullopt;
}

struct Held
{
    std::string what;
    std::function<void()> press, release;
    bool realtime = false;
};

// Bounces with each of these held as the render starts. The file has the song as
// the one bounced with nothing held does.
void bounceWhileHeld (ScenarioContext& ctx, const std::shared_ptr<Run>& run, const std::vector<NoteLevel>& atRest,
                      const std::shared_ptr<const std::vector<Held>>& legs, std::size_t index)
{
    if (index == legs->size()) { ctx.complete (ctx.verdict()); return; }
    const auto& leg = (*legs)[index];
    leg.press();
    ctx.pump (2);
    const auto out = ctx.sessionDir() / ("held-" + std::to_string (index) + ".wav");
    bounceTo (ctx, run, out, [&ctx, run, atRest, legs, index, out]
    {
        const auto& ended = (*legs)[index];
        const auto name = std::string (ended.realtime ? "a realtime" : "an offline") + " bounce with " + ended.what;
        ended.release();
        ctx.pump (2);
        if (ctx.expect (run->ok, name + " failed: " + run->error))
        {
            ctx.note (name + ":");
            const auto levels = noteLevels (ctx, out);
            const auto differs = [] (double level, double rest) { return std::abs (level - rest) > 0.05 * rest; };
            int changed = 0;
            for (std::size_t note = 0; note < levels.size(); ++note)
                if (differs (levels[note].early, atRest[note].early) || differs (levels[note].late, atRest[note].late))
                    ++changed;
            ctx.expect (changed == 0, name + " changed " + std::to_string (changed) + " of its "
                                          + std::to_string (kNotes) + " notes");
        }
        bounceWhileHeld (ctx, run, atRest, legs, index + 1);
    }, BounceEngine::Mode::MasterMix, leg.realtime);
}

// A render prints the timeline alone. A key held on the piano roll's keyboard or
// on the player's own as it starts neither takes the first note's place nor
// makes one legato, a controller moved live does not set its level, and a note
// let go that rings on is not in the file.
std::optional<ScenarioResult> bounceStartsFromRest (ScenarioContext& ctx)
{
    if (soundfontSlot (ctx).getInstance() != nullptr)
        return ScenarioResult::skip ("requires an empty soundfont slot");
    auto& engine = ctx.engine();
    auto& track = ctx.session().track (kTrack);
    ctx.keep (track.inputMonitor);
    ctx.keep (track.midiInputIndex);
    ctx.keep (track.midiChannel);
    const int keyboard = engine.getVirtualKeyboardInputIndex();
    track.inputMonitor.store (true);
    track.midiInputIndex.store (keyboard);
    track.midiChannel.store (0);
    if (! writeSong (ctx)) return ctx.verdict();

    static constexpr int kHeldKey = kFirstKey - 1;
    const auto audition = [&ctx, &engine]
    {
        ctx.expect (engine.auditionNoteOn (kTrack, 1, kHeldKey, 127), "the piano roll's note was not taken");
    };
    const auto endAudition = [&engine] { engine.auditionNoteOff (kTrack, 1, kHeldKey); };
    using Message = std::array<std::uint8_t, 3>;
    const auto play = [&ctx, keyboard] (std::initializer_list<Message> messages)
    {
        dusk::MidiBuffer events;
        for (const auto& message : messages) events.addEvent (message.data(), 3, 0);
        ctx.pumpWithMidi (keyboard, std::move (events));
    };
    const auto press = [play] { play ({ { 0xB0, 11, 20 }, { 0xB0, 64, 127 }, { 0x90, kHeldKey, 100 } }); };
    const auto release = [play] { play ({ { 0xB0, 11, 127 }, { 0xB0, 64, 0 }, { 0x80, kHeldKey, 100 } }); };
    const auto turn = [play] { play ({ { 0xB0, 20, 30 } }); };
    const auto turnBack = [play] { play ({ { 0xB0, 20, 127 } }); };
    // The second key is legato: its tone has no end of its own.
    const auto ring = [play]
    {
        play ({ { 0x90, kHeldKey, 100 }, { 0x90, kFirstKey, 100 } });
        play ({ { 0x80, kFirstKey, 0 }, { 0x80, kHeldKey, 0 } });
    };
    ctx.cleanup ([&engine] { engine.releaseAuditions(); });
    const auto legs = std::make_shared<const std::vector<Held>> (std::vector<Held> {
        { "a key held in the piano roll", audition, endAudition },
        { "a key held in the piano roll", audition, endAudition, true },
        { "a key, the pedal and expression held live", press, release },
        { "a key, the pedal and expression held live", press, release, true },
        { "a controller turned live", turn, turnBack },
        { "a controller turned live", turn, turnBack, true },
        { "a note let go that rings on", ring, [] {}, true },
    });

    const auto run = std::make_shared<Run>();
    ctx.cleanup ([run] { run->bounce.reset(); });
    const std::string instrument = "<control> set_cc11=127 set_cc20=127\n"
                                   "<global> loop_mode=one_shot amplitude_oncc11=100 amplitude_oncc20=100 "
                                   "amplitude_smoothcc20=200\n"
                                   "<group> trigger=legato lokey=" + std::to_string (kFirstKey) + " hikey="
                                   + std::to_string (kFirstKey + kNotes - 1) + "\n<region> sample=*saw\n"
                                   "<group> trigger=first transpose=48";
    loadInstrument (ctx, run, instrument, [&ctx, run, legs]
    {
        const auto out = ctx.sessionDir() / "at-rest.wav";
        bounceTo (ctx, run, out, [&ctx, run, legs, out]
        {
            const auto atRest = noteLevels (ctx, out);
            if (ctx.expect (run->ok, "the bounce with nothing held failed: " + run->error) && checkNotes (ctx, atRest))
                bounceWhileHeld (ctx, run, atRest, legs, 0);
            else
                ctx.complete (ctx.verdict());
        });
    });
    return std::nullopt;
}

// A soundfont that loads without one of its samples still plays the rest. A bounce
// stops over a note that needs the lost one, and the file from before stays, until
// the user goes on without it or puts it back and loads the soundfont again.
std::optional<ScenarioResult> bounceStopsOverAFileMissingAtLoad (ScenarioContext& ctx)
{
    if (soundfontSlot (ctx).getInstance() != nullptr)
        return ScenarioResult::skip ("requires an empty soundfont slot");
    if (! writeSong (ctx)) return ctx.verdict();
    const auto sample = sampleOf (ctx, kLostNote), away = ctx.tempDir() / "unplugged.wav";
    std::error_code moved;
    std::filesystem::rename (sample, away, moved);
    if (! ctx.expect (! moved, "could not take a sample away")) return ctx.verdict();

    const auto run = std::make_shared<Run>();
    ctx.cleanup ([run] { run->bounce.reset(); });
    loadInstrument (ctx, run, kWholeSamples, [&ctx, run, sample, away]
    {
        const auto missing = soundfontSlot (ctx).getInstance()->getMissingFiles();
        ctx.expect (missing == std::vector<std::string> { sample.filename().u8string() },
                    "the soundfont names " + std::to_string (missing.size()) + " missing files");
        const auto out = ctx.sessionDir() / "tails.wav";
        const std::string earlier = "the bounce before this one";
        if (! ctx.expect (dusk::fs::writeStringToFile (out, earlier), "could not write the earlier bounce"))
        { ctx.complete (ctx.verdict()); return; }

        const auto whole = [&ctx, run, out, sample, away]
        {
            std::error_code returned;
            std::filesystem::rename (away, sample, returned);
            if (! ctx.expect (! returned, "could not put the sample back"))
            { ctx.complete (ctx.verdict()); return; }
            loadInstrument (ctx, run, kWholeSamples, [&ctx, run, out]
            {
                ctx.expect (soundfontSlot (ctx).getInstance()->getMissingFiles().empty(),
                            "the soundfont still names a missing file with all of them back");
                bounceTo (ctx, run, out, [&ctx, run, out]
                {
                    if (ctx.expect (run->ok, "the bounce with the sample back failed: " + run->error))
                        checkNotes (ctx, noteLevels (ctx, out));
                    ctx.complete (ctx.verdict());
                });
            });
        };
        const auto agreed = [&ctx, run, out, whole]
        {
            soundfontSlot (ctx).getInstance()->playWithoutMissingFiles();
            bounceTo (ctx, run, out, [&ctx, run, out, whole]
            {
                if (ctx.expect (run->ok, "the bounce the user agreed to failed: " + run->error))
                    checkNotes (ctx, noteLevels (ctx, out), kLostNote);
                whole();
            });
        };
        bounceTo (ctx, run, out, [&ctx, run, out, earlier, agreed]
        {
            expectLostSample (ctx, *run, "a bounce");
            bounceTo (ctx, run, out, [&ctx, run, out, earlier, agreed]
            {
                expectLostSample (ctx, *run, "a realtime bounce");
                ctx.expect (dusk::fs::loadFileAsString (out) == earlier,
                            "a bounce with a missing sample replaced the file from before");
                agreed();
            }, BounceEngine::Mode::MasterMix, true);
        });
    });
    return std::nullopt;
}

const ScenarioRegistrar registrar { Scenario {
    "sfz.bounce_plays_whole_samples", { "sfz", "bounce", "midi" }, Needs::Engine, {},
    bouncePlaysWholeSamples, 120000 } };
const ScenarioRegistrar restRegistrar { Scenario {
    "sfz.bounce_starts_from_rest", { "sfz", "bounce", "midi" }, Needs::Engine, {},
    bounceStartsFromRest, 120000 } };
const ScenarioRegistrar missingRegistrar { Scenario {
    "sfz.bounce_stops_over_a_file_missing_at_load", { "sfz", "bounce", "midi" }, Needs::Engine, {},
    bounceStopsOverAFileMissingAtLoad, 120000 } };
} // namespace
} // namespace duskstudio::scenario
#endif
