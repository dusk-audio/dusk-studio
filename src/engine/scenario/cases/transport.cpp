#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../audiofile/FileReader.h"
#include "../../audiofile/FileWriter.h"
#include "../../../session/AutomationRecorder.h"
#include "../../../session/MidiBindings.h"
#include "../../../session/Session.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace duskstudio::scenario
{
namespace
{
constexpr int kTrack = 5;
constexpr std::int64_t kSecond = 48000;
// RecordManager's click-mask crossfade at a punch edge.
constexpr std::int64_t kPunchFade = 64;
// How long the strip and the master go on after a tone stops.
constexpr std::int64_t kRingOut = kSecond / 10;

void armTrack (ScenarioContext& ctx)
{
    // The track follows its own index for input, so it records from input
    // kTrack + 1. The arm is stored directly, past Session's input check, so
    // pin a capture width that offers that input: the armed state stays one
    // the session would accept whatever the default device's width is.
    auto& captureWidth = ctx.session().deviceCaptureChannels;
    ctx.keep (captureWidth);
    captureWidth.store (kTrack + 1);
    auto& track = ctx.session().track (kTrack);
    track.mode.store ((int) Track::Mode::Mono, std::memory_order_relaxed);
    track.inputSource.store (-2, std::memory_order_relaxed);
    track.recordArmed.store (true, std::memory_order_relaxed);
    ctx.session().recomputeRtCounters();
}

std::int64_t endOf (const AudioRegion& r) { return r.timelineStart + r.lengthInSamples; }

// Play with the loop on starts inside it: from outside, the playhead snaps to
// the loop start first.
ScenarioResult playSnapsToLoopStart (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    transport.setLoopRange (kSecond, 2 * kSecond);
    transport.setLoopEnabled (true);

    for (const std::int64_t from : { std::int64_t (0), 3 * kSecond })
    {
        transport.setPlayhead (from);
        engine.play();
        ctx.expect (transport.getPlayhead() == kSecond,
                    "Play from " + std::to_string (from) + " did not snap to the loop start");
        engine.stop();
    }

    transport.setPlayhead (kSecond + kSecond / 2);
    engine.play();
    ctx.expect (transport.getPlayhead() == kSecond + kSecond / 2, "Play inside the loop moved the playhead");
    engine.stop();

    transport.setLoopEnabled (false);
    transport.setPlayhead (0);
    engine.play();
    ctx.expect (transport.getPlayhead() == 0, "Play snapped to a loop that was switched off");
    engine.stop();

    transport.setLoopRange (1000, 4000);
    transport.setLoopEnabled (true);
    engine.play();
    for (const std::int64_t target : { std::int64_t (500), std::int64_t (5000) })
    {
        const auto heard = transport.getCommittedPlayhead();
        const auto serial = transport.getLocateCount();
        engine.getPlaybackEngine().holdLocateReadyForTest (true);
        transport.locate (target);
        ctx.pump (1);
        ctx.expect (transport.getCommittedPlayhead() == heard + ScenarioContext::kBlockSize,
                    "a pending loop seek changed the committed timeline");
        ctx.expect (transport.getLocateCount() == serial, "a pending loop seek changed its serial");
        engine.getPlaybackEngine().holdLocateReadyForTest (false);
        ctx.pump (1);
        // A seek before the loop plays from there into it; one past its end wraps in.
        const auto landed = target < 1000 ? target : 2000;
        ctx.expect (transport.getCommittedPlayhead() == landed + ScenarioContext::kBlockSize,
                    "a loop seek to " + std::to_string (target) + " committed at "
                        + std::to_string (transport.getCommittedPlayhead() - ScenarioContext::kBlockSize)
                        + ", not " + std::to_string (landed));
        ctx.expect (transport.getLocateCount() == serial + 1, "a ready loop seek did not commit once");
        if (target >= 1000) continue;
        auto before = transport.getCommittedPlayhead();
        bool wrapped = false;
        for (int block = 0; block < 64 && ! wrapped; ++block)
        {
            ctx.pump (1);
            const auto after = transport.getCommittedPlayhead();
            wrapped = after < before;
            if (! wrapped)
                ctx.expect (after == before + ScenarioContext::kBlockSize,
                            "playback from before the loop did not run straight on at " + std::to_string (before));
            else
                ctx.expect (before + ScenarioContext::kBlockSize >= 4000
                                && after == 1000 + before + ScenarioContext::kBlockSize - 4000,
                            "playback from before the loop wrapped from " + std::to_string (before)
                                + " to " + std::to_string (after) + " instead of at the loop end");
            before = after;
        }
        ctx.expect (wrapped, "playback from before the loop never reached the loop end");
    }
    engine.stop();
    return ctx.verdict();
}

ScenarioResult clickFollowsBusAlignment (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    const int factorWas = session.oversamplingFactor.load();
    const bool enabledWas = session.metronomeEnabled.load();
    const bool playingWas = session.metronomeClickWhilePlaying.load();
    const float bpmWas = session.tempoBpm.load();
    const float volumeWas = session.metronomeVolDb.load();
    ctx.cleanup ([&session, &engine, factorWas, enabledWas, playingWas, bpmWas, volumeWas]
    {
        engine.stop();
        session.oversamplingFactor.store (factorWas);
        engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
        session.metronomeEnabled.store (enabledWas);
        session.metronomeClickWhilePlaying.store (playingWas);
        session.tempoBpm.store (bpmWas);
        session.metronomeVolDb.store (volumeWas);
    });
    session.metronomeEnabled.store (true);
    session.metronomeClickWhilePlaying.store (true);
    session.tempoBpm.store (120.0f);
    session.metronomeVolDb.store (0.0f);

    for (int factor : { 1, 2, 4 })
    {
        engine.stop();
        session.oversamplingFactor.store (factor);
        engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
        engine.applyMasterPdcTargetsNow();
        constexpr int kLeadIn = 100;
        transport.setPlayhead (kSecond / 2 - kLeadIn);
        engine.play();
        // The sine click is zero at its first sample and audible at the next.
        // The master EQ and tape delay the mix at every factor, which can
        // carry the click past the first block.
        std::array<std::vector<float>, 2> heard;
        while ((int) heard[0].size() <= kLeadIn + 1 + engine.getMixLatencySamples())
        {
            ctx.pump (1);
            for (int channel = 0; channel < 2; ++channel)
            {
                const auto& block = ctx.lastBlock (channel);
                heard[(std::size_t) channel].insert (heard[(std::size_t) channel].end(), block.begin(), block.end());
            }
        }
        const int expected = kLeadIn + 1 + engine.getMixLatencySamples();
        for (int channel = 0; channel < 2; ++channel)
        {
            const auto& block = heard[(std::size_t) channel];
            const auto first = std::find_if (block.begin(), block.end(),
                                            [] (float v) { return std::abs (v) > 1.0e-5f; });
            const int onset = first == block.end() ? -1 : (int) (first - block.begin());
            ctx.expect (onset == expected,
                        std::to_string (factor) + "x click on channel " + std::to_string (channel)
                            + " starts at " + std::to_string (onset)
                            + ", expected " + std::to_string (expected));
        }
    }
    return ctx.verdict();
}

ScenarioResult clickKeepsTempoMapPhase (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    const auto mapWas = session.tempoMap;
    ctx.cleanup ([&session, &engine, mapWas]
    {
        engine.stop();
        session.tempoMap = mapWas;
        engine.publishTempoMap();
        engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    });
    ctx.keep (session.oversamplingFactor);
    ctx.keep (session.tempoBpm);
    ctx.keep (session.beatsPerBar);
    ctx.keep (session.metronomeEnabled);
    ctx.keep (session.metronomeClickWhilePlaying);
    ctx.keep (session.metronomeVolDb);
    ctx.keep (session.metronomePolyphonic);
    session.tempoBpm.store (120.0f);
    session.beatsPerBar.store (4);
    session.metronomeEnabled.store (true);
    session.metronomeClickWhilePlaying.store (true);
    session.metronomeVolDb.store (0.0f);
    session.metronomePolyphonic.store (false);
    transport.setLoopEnabled (false);
    for (const int factor : { 1, 4 })
        for (const std::int64_t change : { std::int64_t (84000), std::int64_t (96000) })
        {
            engine.stop();
            session.oversamplingFactor.store (factor);
            session.tempoMap.setPoints ({ { 0, 120.0f }, { change, 90.0f } });
            engine.publishTempoMap();
            engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
            engine.applyMasterPdcTargetsNow();
            const auto latency = engine.getMixLatencySamples();
            const auto start = change - 1000;
            const auto firstBeat = change == 84000 ? 100000 : 96000;
            const auto secondBeat = firstBeat + 32000;
            transport.setPlayhead (start);
            engine.play();
            std::vector<float> actual;
            while (transport.getCommittedPlayhead() < secondBeat + latency + 300)
            {
                ctx.pump (1);
                const auto& block = ctx.lastBlock (0);
                actual.insert (actual.end(), block.begin(), block.end());
            }
            std::vector<float> expected (actual.size());
            for (int beat = 4; beat <= 5; ++beat)
            {
                Metronome reference;
                reference.prepare (ScenarioContext::kSampleRate);
                reference.setEnabled (true);
                reference.setBpm (120.0f);
                reference.setVolumeDb (0.0f);
                std::array<float, 241> left {}, right {};
                reference.process ((std::int64_t) beat * 24000 - 1, true,
                                    left.data(), right.data(), (int) left.size());
                const auto offset = (beat == 4 ? firstBeat : secondBeat) + latency - start;
                if (! ctx.expect (offset >= 0 && (std::size_t) offset + 240 <= expected.size(),
                                  "the mapped click reference fell outside the captured output"))
                    return ctx.verdict();
                std::copy (left.begin() + 1, left.end(), expected.begin() + offset);
            }
            float difference = 0.0f;
            for (std::size_t i = 0; i < actual.size(); ++i)
                difference = std::max (difference, std::abs (actual[i] - expected[i]));
            ctx.expect (difference < 1.0e-5f,
                        std::to_string (factor) + "x metronome lost beat phase or accents at tempo change "
                            + std::to_string (change) + "; waveform difference " + std::to_string (difference));
        }
    engine.stop();
    return ctx.verdict();
}

// Count-in rolls the playhead back one bar and clicks through it, metronome
// off or not; the take itself starts where Record was pressed.
ScenarioResult countInRollsBackABar (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    const bool countInWas = session.countInEnabled.load (std::memory_order_relaxed);
    const bool metronomeWas = session.metronomeEnabled.load (std::memory_order_relaxed);
    ctx.cleanup ([&session, countInWas, metronomeWas]
    {
        session.countInEnabled.store (countInWas, std::memory_order_relaxed);
        session.metronomeEnabled.store (metronomeWas, std::memory_order_relaxed);
    });
    session.countInEnabled.store (true, std::memory_order_relaxed);
    session.metronomeEnabled.store (false, std::memory_order_relaxed);

    const double beats = (double) session.beatsPerBar.load (std::memory_order_relaxed);
    const double bpm = (double) session.tempoBpm.load (std::memory_order_relaxed);
    const auto bar = (std::int64_t) ((double) kSecond * 60.0 / bpm * beats);
    const std::int64_t takeStart = 4 * kSecond;

    armTrack (ctx);
    transport.setPlayhead (takeStart);
    engine.record();
    if (! ctx.expect (transport.isRecording(), "Record did not start"))
        return ctx.verdict();
    ctx.expect (transport.getPlayhead() == takeStart - bar,
                "count-in rolled back to " + std::to_string (transport.getPlayhead())
                    + ", not one bar (" + std::to_string (bar) + " samples) before the take");

    float click = 0.0f;
    for (int block = 0; transport.getPlayhead() < takeStart && block < 10000; ++block)
        click = std::max (click, ctx.pump (1));
    ctx.note ("peak during the count-in " + std::to_string (click));
    ctx.expect (click > 0.01f, "the count-in bar was silent");

    ctx.pump (40);
    engine.stop();
    const auto& regs = session.track (kTrack).regions;
    ctx.expect (regs.size() == 1 && regs[0].timelineStart == takeStart,
                "the take did not start where Record was pressed");
    return ctx.verdict();
}

// Mono audio on `track` from the timeline start, in one region.
bool placeAudio (ScenarioContext& ctx, int track, const std::vector<float>& samples)
{
    using SessionFile = std::decay_t<decltype (std::declval<const Session&>().getSessionDirectory())>;
    using SessionString = std::decay_t<decltype (std::declval<const Session&>()
                                                     .getSessionDirectory().getFullPathName())>;
    const auto source = ctx.tempDir() / ("audio-" + std::to_string (track) + ".wav");
    const auto length = (std::int64_t) samples.size();
    dusk::audio::WriteSpec spec;
    spec.sampleRate = (double) kSecond;
    spec.numChannels = 1;
    spec.bitsPerSample = 32;
    auto writer = dusk::audio::FileWriter::create (source, spec);
    const float* channels[] { samples.data() };
    if (writer == nullptr || ! writer->write (channels, 1, length) || ! writer->flush()) return false;
    AudioRegion region;
    region.file = SessionFile (SessionString::fromUTF8 (source.u8string().c_str()));
    region.lengthInSamples = length;
    region.numChannels = 1;
    ctx.keep (ctx.session().track (track).mode);
    ctx.session().track (track).mode.store ((int) Track::Mode::Mono, std::memory_order_relaxed);
    ctx.session().track (track).regions = { region };
    return true;
}

std::vector<float> tone (std::int64_t length)
{
    std::vector<float> samples ((std::size_t) length);
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = 0.5f * (float) std::sin (6.283185307179586 * 1000.0 * (double) i / (double) kSecond);
    return samples;
}

// Play on a region's first sample plays its attack at the track's level. Into
// the middle of one the strip fades in, so the cut is no click.
ScenarioResult playFadesInOnlyIntoARegion (ScenarioContext& ctx)
{
    if (! ctx.expect (placeAudio (ctx, kTrack, tone (kSecond)), "could not write the track's audio"))
        return ctx.verdict();
    ctx.session().track (kTrack).regions.front().timelineStart = kSecond;

    auto& engine = ctx.engine();
    const auto levelOfFirstBlock = [&] (std::int64_t from)
    {
        engine.getTransport().setPlayhead (from);
        ctx.pump (8);
        engine.play();
        const float first = ctx.pump (1);
        ctx.pump (40);
        const float settled = ctx.pump (1);
        engine.stop();
        ctx.note ("Play at " + std::to_string (from) + ": first block " + std::to_string (first)
                  + ", settled " + std::to_string (settled));
        ctx.expect (settled > 0.05f, "the region was not heard");
        return first / std::max (settled, 1.0e-6f);
    };
    ctx.expect (levelOfFirstBlock (kSecond) > 0.95f,
                "Play on a region's first sample faded its attack in");
    ctx.expect (levelOfFirstBlock (kSecond + kSecond / 4) < 0.5f,
                "Play into the middle of a region cut in at full level");
    return ctx.verdict();
}

// Punch: pre-roll plays from before the punch-in, the take covers exactly the
// punch range with raised-cosine crossfades against the audio it cuts into,
// and post-roll rolls past the punch-out, then stops on its own. The audio the
// track already holds is heard up to the punch-in and from the punch-out on.
ScenarioResult punchPreAndPostRoll (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    const bool preWas = session.preRollEnabled.load (std::memory_order_relaxed);
    const float preSecondsWas = session.preRollSeconds.load (std::memory_order_relaxed);
    const bool postWas = session.postRollEnabled.load (std::memory_order_relaxed);
    const float postSecondsWas = session.postRollSeconds.load (std::memory_order_relaxed);
    ctx.cleanup ([&session, preWas, preSecondsWas, postWas, postSecondsWas]
    {
        session.preRollEnabled.store (preWas, std::memory_order_relaxed);
        session.preRollSeconds.store (preSecondsWas, std::memory_order_relaxed);
        session.postRollEnabled.store (postWas, std::memory_order_relaxed);
        session.postRollSeconds.store (postSecondsWas, std::memory_order_relaxed);
    });
    session.preRollEnabled.store (true, std::memory_order_relaxed);
    session.preRollSeconds.store (1.0f, std::memory_order_relaxed);
    session.postRollEnabled.store (true, std::memory_order_relaxed);
    session.postRollSeconds.store (0.5f, std::memory_order_relaxed);

    // The click plays through a pre-roll, and is not what is listened for.
    ctx.keep (session.metronomeVolDb);
    session.metronomeVolDb.store (-200.0f, std::memory_order_relaxed);

    const std::int64_t punchIn = 2 * kSecond, punchOut = 3 * kSecond;
    auto& regs = session.track (kTrack).regions;
    if (! ctx.expect (placeAudio (ctx, kTrack, tone (3 * kSecond)), "could not write the track's audio"))
        return ctx.verdict();
    regs.front().timelineStart = kSecond;
    transport.setPunchRange (punchIn, punchOut);
    transport.setPunchEnabled (true);
    armTrack (ctx);

    // Pre-roll only ever rolls back: from further back than it reaches,
    // playback starts where the playhead already is.
    transport.setPlayhead (0);
    engine.record();
    ctx.expect (transport.isRecording() && transport.getPlayhead() == 0,
                "Record from before the pre-roll point moved the playhead forward");
    engine.stop();

    transport.setPlayhead (punchIn);
    engine.record();
    if (! ctx.expect (transport.isRecording(), "Record did not start"))
        return ctx.verdict();
    ctx.expect (transport.getPlayhead() == punchIn - kSecond,
                "pre-roll did not start playback one second before the punch-in");

    engine.getPlaybackEngine().holdLocateReadyForTest (true);
    transport.locate (punchOut + kSecond);
    ctx.pump (1);
    if (! ctx.expect (! engine.serviceTransportRequests().stopped,
                      "post-roll stopped at a requested position that audio had not reached"))
        return ctx.verdict();
    transport.locate (transport.getCommittedPlayhead());
    engine.getPlaybackEngine().holdLocateReadyForTest (false);
    ctx.pump (1);

    std::int64_t stoppedAt = -1;
    float heardBefore = 0.0f, heardInside = 0.0f, heardAfter = 0.0f;
    for (int block = 0; block < 10000; ++block)
    {
        const auto from = transport.getPlayhead();
        const float heard = ctx.pump (1);
        const auto playhead = transport.getPlayhead();
        if (playhead <= punchIn) heardBefore = std::max (heardBefore, heard);
        else if (from >= punchIn + kRingOut && playhead <= punchOut) heardInside = std::max (heardInside, heard);
        else if (from >= punchOut) heardAfter = std::max (heardAfter, heard);
        if (engine.serviceTransportRequests().stopped)
        {
            stoppedAt = playhead;
            break;
        }
    }
    const auto postRollEnd = punchOut + kSecond / 2;
    ctx.note ("auto-stopped with the playhead at " + std::to_string (stoppedAt));
    ctx.expect (transport.isStopped(), "post-roll never stopped the transport");
    ctx.expect (stoppedAt >= postRollEnd && stoppedAt < postRollEnd + ScenarioContext::kBlockSize,
                "post-roll did not stop in the block that passed punch-out plus half a second");
    ctx.note ("heard before the punch " + std::to_string (heardBefore) + ", inside " + std::to_string (heardInside)
              + ", after " + std::to_string (heardAfter));
    ctx.expect (heardBefore > 0.05f && heardAfter > 0.05f,
                "the audio on the track was not heard on both sides of the punch");
    ctx.expect (heardInside < 1.0e-4f, "the audio the punch replaces was heard inside it");

    const AudioRegion* take = nullptr;
    const AudioRegion* before = nullptr;
    const AudioRegion* after = nullptr;
    for (const auto& r : regs)
    {
        if (r.timelineStart == punchIn) take = &r;
        else if (r.timelineStart == kSecond) before = &r;
        else after = &r;
    }
    if (! ctx.expect (take != nullptr && before != nullptr && after != nullptr,
                      "the punch did not leave the old region on both sides of the take ("
                          + std::to_string (regs.size()) + " regions)"))
        return ctx.verdict();

    ctx.expect (endOf (*take) == punchOut, "the take does not end at the punch-out");
    ctx.expect (take->fadeInSamples == kPunchFade && take->fadeInShape == FadeShape::RaisedCosine
                    && take->fadeOutSamples == kPunchFade && take->fadeOutShape == FadeShape::RaisedCosine,
                "the take lacks its raised-cosine punch fades");
    ctx.expect (endOf (*before) == punchIn + kPunchFade && before->fadeOutSamples == kPunchFade
                    && before->fadeOutShape == FadeShape::RaisedCosine,
                "the audio before the punch does not crossfade into it");
    ctx.expect (after->timelineStart == punchOut - kPunchFade && after->fadeInSamples == kPunchFade
                    && after->fadeInShape == FadeShape::RaisedCosine && endOf (*after) == 4 * kSecond,
                "the audio after the punch does not crossfade out of it");
    return ctx.verdict();
}

// Loop recording needs a loop of at least 128 samples; a shorter one refuses
// Record and says why.
ScenarioResult shortLoopRefused (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    std::string refusal;
    engine.setRecordBlockedSink ([&refusal] (auto message) { refusal = message.toStdString(); });
    ctx.cleanup ([&engine] { engine.setRecordBlockedSink ({}); });
    armTrack (ctx);

    transport.setLoopRange (kSecond, kSecond + 127);
    transport.setLoopEnabled (true);
    transport.setPlayhead (kSecond);
    engine.record();
    ctx.expect (! transport.isRecording(), "a 127-sample loop recorded");
    ctx.expect (refusal.find ("128") != std::string::npos,
                "the refusal did not give the 128-sample minimum: '" + refusal + "'");

    refusal.clear();
    transport.setLoopRange (kSecond, kSecond + 128);
    engine.record();
    ctx.expect (transport.isRecording() && refusal.empty(), "a 128-sample loop was refused");
    engine.stop();
    engine.setRecordBlockedSink ({});
    return ctx.verdict();
}

// A stop from the chased master leaves the playhead where the master stopped;
// the Stop control returns it to where playback began.
ScenarioResult chaseStopLeavesPlayhead (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();

    const auto rollThenStop = [&] (PendingTransportAction action)
    {
        transport.setPlayhead (0);
        session.pendingTransportPlayhead.store (kSecond / 10, std::memory_order_relaxed);
        session.pendingTransportAction.store ((int) PendingTransportAction::Play,
                                              std::memory_order_release);
        engine.serviceTransportRequests();
        ctx.expect (transport.isPlaying() && transport.getPlayhead() == kSecond / 10
                        && transport.getRollStart() == kSecond / 10,
                    "the queued play did not start at its published playhead");
        ctx.pump (50);
        const auto rolledTo = transport.getPlayhead();
        session.pendingTransportAction.store ((int) action, std::memory_order_release);
        const bool stopped = engine.serviceTransportRequests().stopped;
        ctx.expect (stopped && transport.isStopped(), "the queued stop did not stop the transport");
        return std::make_pair (rolledTo, transport.getPlayhead());
    };

    const auto chase = rollThenStop (PendingTransportAction::SyncStop);
    ctx.expect (chase.second == chase.first,
                "a chase stop moved the playhead from " + std::to_string (chase.first)
                    + " to " + std::to_string (chase.second));

    const auto local = rollThenStop (PendingTransportAction::Stop);
    ctx.expect (local.second == kSecond / 10,
                "the Stop control did not return to where playback began");
    return ctx.verdict();
}

ScenarioResult seeksKeepCaptureRunning (ScenarioContext& ctx)
{
    constexpr int kFrames = ScenarioContext::kBlockSize;
    constexpr int kSeeks = 32, kBlocksPerSeek = 3;
    constexpr int kMidiTrack = kTrack + 1;
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    auto& session = ctx.session();
    auto& midiTrack = session.track (kMidiTrack);
    const int midiInput = engine.getVirtualKeyboardInputIndex();
    if (! ctx.expect (midiInput >= 0, "the virtual MIDI input is missing")) return ctx.verdict();
    ctx.keep (session.countInEnabled);
    ctx.keep (session.preRollEnabled);
    ctx.keep (session.postRollEnabled);
    ctx.keep (session.tempoBpm);
    ctx.keep (session.midiMergeEnabled);
    ctx.keep (session.track (kTrack).printEffects);
    ctx.keep (midiTrack.mode);
    ctx.keep (midiTrack.midiInputIndex);
    ctx.keep (midiTrack.midiChannel);
    ctx.keep (midiTrack.recordArmed);
    ctx.cleanup ([&engine, &session, tempoMap = session.tempoMap,
                  latency = engine.getRecordingLatencyOffsetSamples(),
                  loop = transport.isLoopEnabled(), loopStart = transport.getLoopStart(),
                  loopEnd = transport.getLoopEnd()]
    {
        engine.stop();
        session.tempoMap = tempoMap;
        engine.publishTempoMap();
        engine.setRecordingLatencyOffsetSamples (latency);
        engine.getTransport().setLoopRange (loopStart, loopEnd);
        engine.getTransport().setLoopEnabled (loop);
    });
    session.countInEnabled.store (false);
    session.preRollEnabled.store (false);
    session.postRollEnabled.store (false);
    session.tempoBpm.store (120.0f);
    session.tempoMap.clear();
    engine.publishTempoMap();
    session.midiMergeEnabled.store (false);
    session.track (kTrack).printEffects.store (false);
    engine.setRecordingLatencyOffsetSamples (0);
    transport.setLoopEnabled (false);
    transport.setPunchEnabled (false);
    armTrack (ctx);
    midiTrack.mode.store ((int) Track::Mode::Midi);
    midiTrack.midiInputIndex.store (midiInput);
    midiTrack.midiChannel.store (0);
    midiTrack.recordArmed.store (true);
    session.recomputeRtCounters();
    transport.setPlayhead (kSecond);
    engine.record();
    if (! ctx.expect (transport.isRecording(), "Record did not start before seeking"))
        return ctx.verdict();

    const auto suspends = engine.getProcessingSuspendCount();
    const auto gated = engine.getGatedBlockCount();
    std::array<float, kFrames> input {}, silence {}, outputLeft {}, outputRight {};
    std::array<const float*, kTrack + 1> inputs;
    inputs.fill (silence.data());
    inputs[kTrack] = input.data();
    float* outputs[] { outputLeft.data(), outputRight.data() };
    const auto sampleAt = [] (int frame)
    {
        return (float) ((frame % 2 == 0 ? 1 : -1) * (frame % 1023 + 1)) / 4096.0f;
    };
    std::vector<MidiNote> expectedNotes;
    std::vector<MidiCc> expectedControls;
    std::chrono::steady_clock::duration locateTime {};
    std::int64_t heardPosition = kSecond;
    for (int i = 0; i < kSeeks; ++i)
    {
        if (i == kSeeks / 2)
        {
            transport.setLoopRange (0, kSecond);
            transport.setLoopEnabled (true);
        }
        const auto target = (i == kSeeks - 1 ? 11 : i % 2 == 0 ? 1 : 10) * kSecond;
        engine.getPlaybackEngine().holdLocateReadyForTest (true);
        const auto serial = transport.getLocateCount();
        const auto before = std::chrono::steady_clock::now();
        transport.locate (target);
        locateTime += std::chrono::steady_clock::now() - before;
        ctx.expect (transport.getPlayhead() == target, "seek did not expose its requested position");
        ctx.expect (transport.getAutomationPosition().samples == heardPosition,
                    "a requested seek changed the heard automation position");
        for (int leg = 0; leg < kBlocksPerSeek; ++leg)
        {
            const bool commit = leg == kBlocksPerSeek - 1;
            if (commit) engine.getPlaybackEngine().holdLocateReadyForTest (false);
            const auto blockStart = commit ? target : heardPosition;
            const int blockIndex = i * kBlocksPerSeek + leg;
            for (int frame = 0; frame < kFrames; ++frame)
                input[(std::size_t) frame] = sampleAt (blockIndex * kFrames + frame);
            const int note = 36 + blockIndex % 48, velocity = 64 + blockIndex % 63;
            const int controlValue = 1 + blockIndex % 126;
            dusk::MidiBuffer events;
            const std::uint8_t noteOn[] { 0x91, (std::uint8_t) note, (std::uint8_t) velocity };
            const std::uint8_t control[] { 0xb1, 11, (std::uint8_t) controlValue };
            const std::uint8_t noteOff[] { 0x81, (std::uint8_t) note, 0 };
            events.addEvent (noteOn, 3, 32);
            events.addEvent (control, 3, 64);
            events.addEvent (noteOff, 3, 160);
            engine.stageTestMidiInjection (midiInput, std::move (events));
            engine.audioDeviceIOCallback (inputs.data(), (int) inputs.size(), outputs, 2, kFrames, {});
            heardPosition = blockStart + kFrames;
            ctx.expect (transport.getCommittedPlayhead() == heardPosition,
                        "a pending seek stopped capture advancing or a live loop redirected the linear take");
            ctx.expect (transport.getLocateCount() == serial + (commit ? 1u : 0u),
                        "a seek's serial changed before readiness or failed to change at commit");
            const auto offset = blockStart - kSecond;
            const auto startTick = samplesToTicks (offset + 32, ScenarioContext::kSampleRate, 120.0f);
            const auto endTick = samplesToTicks (offset + 160, ScenarioContext::kSampleRate, 120.0f);
            expectedNotes.push_back ({ 2, note, velocity, startTick, endTick - startTick });
            expectedControls.push_back ({ 2, 11, controlValue,
                samplesToTicks (offset + 64, ScenarioContext::kSampleRate, 120.0f) });
        }
    }
    ctx.expect (engine.getProcessingSuspendCount() == suspends, "seeking gated the recording callback");
    ctx.expect (engine.getGatedBlockCount() == gated, "a seek silenced a capture block");
    ctx.expect (transport.getRollStart() == kSecond, "seeking moved the take's roll start");
    ctx.note ("mean locate us: " + std::to_string (
        std::chrono::duration<double, std::micro> (locateTime).count() / kSeeks));
    engine.stop();
    const auto& takes = session.track (kTrack).takes;
    if (ctx.expect (takes.size() == 1, "seeking did not preserve one continuous take"))
    {
        const auto reader = dusk::audio::FileReader::open (
            std::filesystem::u8path (takes.back().file.getFullPathName().toStdString()));
        if (ctx.expect (reader != nullptr && reader->info().numFrames == kSeeks * kBlocksPerSeek * kFrames,
                        "the take lost captured frames while seeking"))
        {
            std::array<float, kSeeks * kBlocksPerSeek * kFrames> recorded {};
            float* destination[] { recorded.data() };
            ctx.expect (reader->read (destination, 1, 0, (std::int64_t) recorded.size())
                            == (std::int64_t) recorded.size(), "the take could not be read completely");
            for (std::size_t frame = 0; frame < recorded.size(); ++frame)
                if (! ctx.expect (std::abs (recorded[frame] - sampleAt ((int) frame)) < 1.0e-6f,
                                  "seeking changed captured input at frame " + std::to_string (frame))) break;
        }
    }
    const auto& midi = midiTrack.midiRegions.current();
    if (ctx.expect (midi.size() == 1, "seeking did not preserve one MIDI take"))
    {
        ctx.expect (midi.front().timelineStart == kSecond, "seeking moved the MIDI take's start");
        ctx.expect (midi.front().notes.size() == kSeeks * kBlocksPerSeek,
                    "the MIDI take has " + std::to_string (midi.front().notes.size()) + " notes, expected 96");
        ctx.expect (midi.front().ccs.size() == kSeeks * kBlocksPerSeek,
                    "the MIDI take has " + std::to_string (midi.front().ccs.size()) + " controls, expected 96");
        ctx.expect (std::is_permutation (midi.front().notes.begin(), midi.front().notes.end(),
                                        expectedNotes.begin(), expectedNotes.end()),
                    "seeking lost MIDI notes or changed their values or committed timestamps");
        ctx.expect (std::is_permutation (midi.front().ccs.begin(), midi.front().ccs.end(),
                                        expectedControls.begin(), expectedControls.end()),
                    "seeking lost MIDI controls or changed their values or committed timestamps");
    }
    return ctx.verdict();
}

// Record pressed while a rolling seek still waits for its readers commits the
// seek as a locate: a WRITE pass ends where the audio was, and the stretch the
// seek skipped keeps the ride it had.
ScenarioResult recordDuringSeekEndsAutomationPass (ScenarioContext& ctx)
{
    constexpr auto kFader = AutomationParam::FaderDb;
    constexpr std::int64_t kTarget = 6 * kSecond;
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    ctx.keep (session.countInEnabled);
    ctx.keep (session.preRollEnabled);
    ctx.keep (session.postRollEnabled);
    ctx.cleanup ([&engine, &transport, loop = transport.isLoopEnabled(), punch = transport.isPunchEnabled()]
    {
        engine.getPlaybackEngine().holdLocateReadyForTest (false);
        engine.stop();
        transport.setLoopEnabled (loop);
        transport.setPunchEnabled (punch);
    });
    session.countInEnabled.store (false);
    session.preRollEnabled.store (false);
    session.postRollEnabled.store (false);
    transport.setLoopEnabled (false);
    transport.setPunchEnabled (false);
    armTrack (ctx);

    AutomationLane lane;
    lane.publishPoints ({ { 0, normalizeAutomationValue (kFader, -30.0f), 120.0f },
                          { 10 * kSecond, normalizeAutomationValue (kFader, -30.0f), 120.0f } });
    const auto earlier = lane.pointsConst();
    const auto nearDb = [] (float a, float b) { return std::abs (a - b) < 0.05f; };
    AutomationPassRecorder recorder (kFader);
    const auto tick = [&]
    {
        const auto position = transport.getAutomationPosition();
        recorder.record (lane, position.samples, -10.0f, 120.0f, position.locateSerial, 0);
    };

    transport.setPlayhead (kSecond);
    engine.play();
    for (int block = 0; block < 8; ++block) { ctx.pump (1); tick(); }
    const auto heard = transport.getCommittedPlayhead();
    const auto serial = transport.getLocateCount();
    engine.getPlaybackEngine().holdLocateReadyForTest (true);
    transport.locate (kTarget);
    ctx.pump (1);
    tick();
    if (! ctx.expect (transport.getCommittedPlayhead() == heard + ScenarioContext::kBlockSize,
                      "the seek committed before Record was pressed"))
        return ctx.verdict();

    engine.record();
    engine.getPlaybackEngine().holdLocateReadyForTest (false);
    if (! ctx.expect (transport.isRecording(), "Record did not start")) return ctx.verdict();
    ctx.expect (transport.getCommittedPlayhead() == kTarget, "Record did not roll on from the seek's target");
    ctx.expect (transport.getLocateCount() == serial + 1, "Record committed the seek without counting a locate");
    ctx.expect (transport.getRollStart() == kTarget, "Record moved the roll start away from the seek's target");
    for (int block = 0; block < 8; ++block) { ctx.pump (1); tick(); }
    recorder.finish (lane);
    engine.stop();

    const auto& now = lane.pointsConst();
    const auto skipped = (heard + kTarget) / 2;
    ctx.expect (nearDb (evaluateLane (now, skipped, kFader), evaluateLane (earlier, skipped, kFader)),
                "the pass wrote over the stretch the seek skipped");
    ctx.expect (nearDb (evaluateLane (now, kSecond + ScenarioContext::kBlockSize, kFader), -10.0f)
                    && nearDb (evaluateLane (now, kTarget + ScenarioContext::kBlockSize, kFader), -10.0f),
                "the ride on either side of the seek was not kept");
    return ctx.verdict();
}

// A rolling MTC master at 30 fps, sending quarter frames block by block. Each
// run of eight carries the frame the master showed as its first piece went out.
struct MtcMaster
{
    static constexpr std::int64_t kSamplesPerQuarter = 400;
    static constexpr std::int64_t kSamplesPerFrame = 4 * kSamplesPerQuarter;

    std::int64_t originFrame = 0;
    std::int64_t clock = 0;
    std::int64_t nextQuarter = 0;
    std::int64_t pendingJumpFrames = 0;

    // Where the master is now, in timeline samples.
    std::int64_t position() const { return originFrame * kSamplesPerFrame + clock; }

    // Jumps at the start of the next run of eight, so no run is torn.
    void jump (std::int64_t frames) { pendingJumpFrames += frames; }

    dusk::MidiBuffer block (int numSamples)
    {
        dusk::MidiBuffer events;
        for (; nextQuarter * kSamplesPerQuarter < clock + numSamples; ++nextQuarter)
        {
            const int piece = (int) (nextQuarter % 8);
            if (piece == 0)
            {
                originFrame += pendingJumpFrames;
                pendingJumpFrames = 0;
            }
            const auto frame = originFrame + (nextQuarter - piece) / 4;
            const int ff = (int) (frame % 30), ss = (int) (frame / 30 % 60);
            const int mm = (int) (frame / 1800 % 60), hh = (int) (frame / 108000 % 24);
            const int nibbles[] { ff & 0x0f, ff >> 4, ss & 0x0f, ss >> 4, mm & 0x0f, mm >> 4,
                                  hh & 0x0f, (3 << 1) | (hh >> 4) };
            const std::uint8_t bytes[] { 0xf1, (std::uint8_t) ((piece << 4) | nibbles[piece]) };
            events.addEvent (bytes, 2, (int) (nextQuarter * kSamplesPerQuarter - clock));
        }
        clock += numSamples;
        return events;
    }
};

// Frames of one track's region that read back as silence, and where its last
// block read began.
struct RegionSilence
{
    int track = -1;
    std::int64_t regionEnd = 0;
    std::int64_t frames = 0;
    std::int64_t lastStart = -1;

    static void observe (void* context, int track, std::int64_t start, std::int64_t, std::int64_t,
                         const float* left, const float*, int samples) noexcept
    {
        auto& probe = *static_cast<RegionSilence*> (context);
        if (track != probe.track) return;
        probe.lastStart = start;
        for (int i = 0; i < samples; ++i)
            if (start + i >= 0 && start + i < probe.regionEnd && std::fpclassify (left[i]) == FP_ZERO)
                ++probe.frames;
    }
};

constexpr std::int64_t kLevelRegionLength = 40 * kSecond;

// A steady level on `track` from the timeline start, so any frame of silence
// is one its readers did not hold when the transport got there.
bool placeLevelRegion (ScenarioContext& ctx, int track)
{
    return placeAudio (ctx, track, std::vector<float> ((std::size_t) kLevelRegionLength, 0.25f));
}

// A chase run at one block size: its own buffers, a rolling MTC master, and
// readers filled before every block, so what plays silent is what they were
// never asked to hold. A new seek target warms for `holdBlocks` blocks first.
struct ChaseRig
{
    ScenarioContext& ctx;
    AudioEngine& engine;
    Transport& transport;
    PlaybackEngine& playback;
    const int input;
    const int block;
    MtcMaster master;
    int holdBlocks = 0;
    std::vector<std::vector<float>> inputs, outputs;
    std::vector<const float*> in;
    std::vector<float*> out;
    device::CallbackContext callback {};
    std::int64_t warming = -1;
    int warmedFor = 0, blocks = 0;

    ChaseRig (ScenarioContext& c, int inputIndex, int blockSize)
        : ctx (c), engine (c.engine()), transport (c.engine().getTransport()),
          playback (c.engine().getPlaybackEngine()), input (inputIndex), block (blockSize),
          inputs (16, std::vector<float> ((std::size_t) blockSize)),
          outputs (2, std::vector<float> ((std::size_t) blockSize))
    {
        for (auto& channel : inputs) in.push_back (channel.data());
        for (auto& channel : outputs) out.push_back (channel.data());
        auto& session = ctx.session();
        engine.stop();
        engine.prepareForSelfTest ((double) kSecond, block);
        session.syncSourceInputIdx.store (-1);
        pump ({});
        engine.stop();
        transport.setPlayhead (0);
        session.syncSourceInputIdx.store (input);
        master.originFrame = 300;
    }

    int blocksFor (int ms) const
    {
        return std::max (1, (int) (((std::int64_t) ms * (kSecond / 1000) + block - 1) / block));
    }

    void pump (dusk::MidiBuffer events)
    {
        engine.stageTestMidiInjection (input, std::move (events));
        engine.audioDeviceIOCallback (in.data(), (int) in.size(), out.data(), (int) out.size(), block, callback);
    }

    bool pending() const { return transport.getPlayhead() != transport.getCommittedPlayhead(); }
    std::int64_t drift() const { return transport.getCommittedPlayhead() - master.position(); }

    void step()
    {
        if (pending() && transport.getPlayhead() != warming)
        {
            warming = transport.getPlayhead();
            warmedFor = 0;
        }
        if (! pending()) warming = -1;
        playback.holdLocateReadyForTest (pending() && warmedFor++ < holdBlocks);
        playback.settleReadersForTest();
        pump (master.block (block));
        // The transport bar services queued transport requests at 20 Hz.
        if (++blocks % blocksFor (50) == 0) engine.serviceTransportRequests();
    }

    void run (int ms) { for (int b = blocksFor (ms); b > 0; --b) step(); }

    // Steps until a re-locate waits, at most a second.
    bool runUntilPending()
    {
        for (int b = blocksFor (1000); b > 0 && ! pending(); --b) step();
        return pending();
    }
};

// The chase trusts its own clock while it is under three whole frames off.
constexpr std::int64_t kChaseTolerance = 3 * MtcMaster::kSamplesPerFrame - 1;
// The chase scenarios play their steady level here, clear of the track Record arms.
constexpr int kChaseTrack = kTrack + 3;

void prepareChase (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    ctx.keep (session.syncSourceInputIdx);
    ctx.keep (session.externalTimeCodeChasesTransport);
    ctx.keep (session.countInEnabled);
    ctx.keep (session.preRollEnabled);
    ctx.cleanup ([&engine, &session, &transport, loop = transport.isLoopEnabled(),
                  loopStart = transport.getLoopStart(), loopEnd = transport.getLoopEnd()]
    {
        engine.getPlaybackEngine().holdLocateReadyForTest (false);
        engine.stop();
        engine.setPlaybackReadObserver (nullptr, nullptr);
        session.track (kChaseTrack).regions.clear();
        transport.setLoopRange (loopStart, loopEnd);
        transport.setLoopEnabled (loop);
        engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    });
    session.countInEnabled.store (false);
    session.preRollEnabled.store (false);
    transport.setLoopEnabled (false);
    session.externalTimeCodeChasesTransport.store (true);
}

// MTC chase against a master that jumps while its seeks warm slowly, at block
// sizes from 256 to 8192 samples: the transport must land on the master with a
// single re-locate and stop re-locating. A warm-up longer than the two-frame
// tolerance must not leave each re-locate behind the master, one longer than the
// four-update drift window must not keep restarting itself, and a second jump
// while a re-locate waits must replace it rather than follow it.
ScenarioResult mtcChaseLocksThroughSlowSeeks (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    const int input = engine.getVirtualKeyboardInputIndex();
    if (! ctx.expect (input >= 0, "the virtual MIDI input is missing")) return ctx.verdict();
    prepareChase (ctx);
    if (! ctx.expect (placeLevelRegion (ctx, kChaseTrack), "could not write the chased track's audio"))
        return ctx.verdict();
    RegionSilence silence;
    silence.track = kChaseTrack;
    silence.regionEnd = kLevelRegionLength;
    engine.setPlaybackReadObserver (&RegionSilence::observe, &silence);

    // 128 ms of warm-up is past two frames; 341 ms is past the 300 ms locate
    // limit and the 267 ms a chase waits before it asks again, which at 256
    // samples also leaves room for a second jump while the first re-locate waits.
    struct Variant { int blockSize; int warmMs; bool secondJump; };
    for (const auto& variant : { Variant { 256, 128, false }, Variant { 256, 341, true },
                                 Variant { 512, 341, false }, Variant { 4096, 341, false },
                                 Variant { 8192, 341, false } })
    {
        ChaseRig rig (ctx, input, variant.blockSize);
        rig.holdBlocks = rig.blocksFor (variant.warmMs);
        const std::string label = "at " + std::to_string (variant.blockSize) + "-sample blocks with seeks warming for "
                                + std::to_string (variant.warmMs) + " ms: ";

        rig.run (3000);
        if (! ctx.expect (transport.isPlaying() && std::abs (rig.drift()) <= kChaseTolerance,
                          label + "the chase did not lock onto the rolling master, drift "
                              + std::to_string (rig.drift())))
            return ctx.verdict();

        silence.frames = 0;
        rig.master.jump (10 * 30);
        const auto locatesBefore = transport.getLocateCount();
        if (variant.secondJump)
        {
            if (! ctx.expect (rig.runUntilPending(), label + "the chase never asked to re-locate"))
                return ctx.verdict();
            rig.master.jump (5 * 30);
        }
        rig.run (4000);
        const auto locatesSettled = transport.getLocateCount();
        rig.run (2000);
        ctx.note (label + std::to_string (locatesSettled - locatesBefore) + " re-locates, drift "
                  + std::to_string (rig.drift()) + " samples, " + std::to_string (silence.frames) + " silent frames");
        ctx.expect (transport.isPlaying(), label + "the transport stopped");
        ctx.expect (std::abs (rig.drift()) <= kChaseTolerance,
                    label + "the transport did not land on the master after it jumped, drift "
                        + std::to_string (rig.drift()) + " samples");
        ctx.expect (transport.getLocateCount() == locatesSettled,
                    label + "the chase kept re-locating: " + std::to_string (transport.getLocateCount() - locatesBefore)
                        + " re-locates");
        ctx.expect (locatesSettled - locatesBefore == 1,
                    label + std::to_string (locatesSettled - locatesBefore) + " re-locates committed, not one");
        // The re-locate can land past what its readers warmed; that block plays
        // cold, and the readers have it by the next.
        ctx.expect (silence.frames <= variant.blockSize,
                    label + std::to_string (silence.frames) + " frames of the chased track played silent");
    }
    return ctx.verdict();
}

// A chase re-locate still waiting when chase is turned off, the transport stops,
// a take starts, or the loop is on.
ScenarioResult mtcChasePendingLocateEdges (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& transport = engine.getTransport();
    const int input = engine.getVirtualKeyboardInputIndex();
    if (! ctx.expect (input >= 0, "the virtual MIDI input is missing")) return ctx.verdict();
    prepareChase (ctx);
    if (! ctx.expect (placeLevelRegion (ctx, kChaseTrack), "could not write the chased track's audio"))
        return ctx.verdict();
    RegionSilence reads;
    reads.track = kChaseTrack;
    reads.regionEnd = kLevelRegionLength;
    engine.setPlaybackReadObserver (&RegionSilence::observe, &reads);
    constexpr int kForever = std::numeric_limits<int>::max();

    // Locked, then the master jumps and the re-locate it asks for waits.
    const auto waitingRelocate = [&] (ChaseRig& rig, const std::string& label)
    {
        rig.run (3000);
        if (! ctx.expect (transport.isPlaying() && std::abs (rig.drift()) <= kChaseTolerance,
                          label + "the chase did not lock onto the rolling master")) return false;
        rig.holdBlocks = kForever;
        rig.master.jump (10 * 30);
        if (! ctx.expect (rig.runUntilPending(), label + "the chase never asked to re-locate")) return false;
        // Long enough for its readers to warm, short of another drift window.
        for (int b = 0; b < 4; ++b) rig.step();
        return true;
    };

    {
        ChaseRig rig (ctx, input, ScenarioContext::kBlockSize);
        const std::string label = "chase turned off while its re-locate waits: ";
        if (! waitingRelocate (rig, label)) return ctx.verdict();
        const auto target = transport.getPlayhead();
        const auto locates = transport.getLocateCount();
        session.externalTimeCodeChasesTransport.store (false);
        rig.holdBlocks = 0;
        rig.step();
        ctx.expect (transport.getLocateCount() == locates + 1
                        && transport.getCommittedPlayhead() == target + rig.block,
                    label + "the waiting seek did not land where it was asked, as an ordinary one would: "
                        + std::to_string (transport.getLocateCount() - locates) + " locates, at "
                        + std::to_string (transport.getCommittedPlayhead() - rig.block) + " for " + std::to_string (target));
        rig.run (1000);
        ctx.expect (transport.getLocateCount() == locates + 1, label + "the transport still re-located");
        session.externalTimeCodeChasesTransport.store (true);
    }
    {
        ChaseRig rig (ctx, input, ScenarioContext::kBlockSize);
        const std::string label = "Stop while a chase re-locate waits: ";
        if (! waitingRelocate (rig, label)) return ctx.verdict();
        engine.stop();
        rig.holdBlocks = 0;
        const auto stoppedAt = transport.getCommittedPlayhead();
        auto locates = transport.getLocateCount();
        // A landing for the cancelled re-locate would come at once. A drift
        // re-locate needs four MTC updates, 50 blocks, and a transport service.
        for (int b = 0; b < 20; ++b) rig.step();
        ctx.expect (transport.isStopped(), label + "the transport rolled on");
        ctx.expect (transport.getLocateCount() == locates && transport.getCommittedPlayhead() == stoppedAt,
                    label + "the cancelled re-locate landed after Stop, at "
                        + std::to_string (transport.getCommittedPlayhead()));
        // Stopped under a rolling master, the playhead follows it through drift
        // re-locates, each landing on the master.
        int followed = 0;
        for (int b = rig.blocksFor (2000); b > 0; --b)
        {
            rig.step();
            if (transport.getLocateCount() == locates) continue;
            locates = transport.getLocateCount();
            ++followed;
            ctx.expect (std::abs (rig.drift()) <= kChaseTolerance,
                        label + "a drift re-locate left the stopped playhead "
                            + std::to_string (rig.drift()) + " samples from the master");
        }
        ctx.expect (transport.isStopped() && followed > 0,
                    label + "the stopped playhead never followed the master");
    }
    {
        ChaseRig rig (ctx, input, ScenarioContext::kBlockSize);
        const std::string label = "a chase re-locate with the loop on: ";
        rig.run (3000);
        transport.setLoopRange (2 * kSecond, 12 * kSecond);
        transport.setLoopEnabled (true);
        auto locates = transport.getLocateCount();
        int landed = 0;
        for (int b = rig.blocksFor (3000); b > 0; --b)
        {
            rig.step();
            if (transport.getLocateCount() == locates) continue;
            locates = transport.getLocateCount();
            ++landed;
            ctx.expect (reads.lastStart >= 2 * kSecond && reads.lastStart < 12 * kSecond,
                        label + "a re-locate landed at " + std::to_string (reads.lastStart) + ", outside the loop");
        }
        ctx.expect (landed > 0, label + "the chase never re-located the looping transport");
        transport.setLoopEnabled (false);
    }
    {
        armTrack (ctx);
        ChaseRig rig (ctx, input, ScenarioContext::kBlockSize);
        const std::string label = "Record while a chase re-locate waits: ";
        if (! waitingRelocate (rig, label)) return ctx.verdict();
        // Long enough that its target falls well behind the master.
        for (int b = 0; b < 30; ++b) rig.step();
        engine.record();
        if (! ctx.expect (transport.isRecording(), label + "Record did not start")) return ctx.verdict();
        ctx.expect (std::abs (rig.drift()) <= kChaseTolerance,
                    label + "the take started " + std::to_string (rig.drift()) + " samples from the master");
        const auto locates = transport.getLocateCount();
        rig.holdBlocks = 0;
        rig.run (2000);
        ctx.expect (transport.isRecording() && transport.getLocateCount() == locates,
                    label + "the transport re-located during the take");
        engine.stop();
    }
    return ctx.verdict();
}

std::optional<ScenarioResult> run (ScenarioResult (*body) (ScenarioContext&), ScenarioContext& ctx)
{
    return body (ctx);
}

const ScenarioRegistrar snapRegistrar { Scenario {
    "transport.play_snaps_to_loop_start", { "transport", "loop" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (playSnapsToLoopStart, ctx); } } };
const ScenarioRegistrar countInRegistrar { Scenario {
    "transport.count_in_rolls_back_a_bar", { "transport", "record", "metronome" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (countInRollsBackABar, ctx); } } };
const ScenarioRegistrar clickAlignmentRegistrar { Scenario {
    "transport.click_follows_bus_alignment", { "transport", "metronome", "pdc" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (clickFollowsBusAlignment, ctx); } } };
const ScenarioRegistrar clickTempoMapRegistrar { Scenario {
    "transport.click_keeps_tempo_map_phase", { "transport", "metronome", "tempo-map", "pdc" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (clickKeepsTempoMapPhase, ctx); } } };
const ScenarioRegistrar playAttackRegistrar { Scenario {
    "transport.play_keeps_a_region_attack", { "transport", "playback" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (playFadesInOnlyIntoARegion, ctx); } } };
const ScenarioRegistrar punchRegistrar { Scenario {
    "transport.punch_pre_and_post_roll", { "transport", "record", "punch" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (punchPreAndPostRoll, ctx); } } };
const ScenarioRegistrar shortLoopRegistrar { Scenario {
    "transport.short_loop_refused", { "transport", "record", "loop" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (shortLoopRefused, ctx); } } };
const ScenarioRegistrar chaseRegistrar { Scenario {
    "transport.chase_stop_leaves_playhead", { "transport", "sync" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (chaseStopLeavesPlayhead, ctx); } } };
const ScenarioRegistrar seekCaptureRegistrar { Scenario {
    "transport.seeks_keep_capture_running", { "transport", "record", "playback" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (seeksKeepCaptureRunning, ctx); } } };
const ScenarioRegistrar mtcChaseRegistrar { Scenario {
    "transport.mtc_chase_locks_through_slow_seeks", { "transport", "sync", "playback" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (mtcChaseLocksThroughSlowSeeks, ctx); } } };
const ScenarioRegistrar mtcChaseEdgesRegistrar { Scenario {
    "transport.mtc_chase_pending_locate_edges", { "transport", "sync", "record", "loop" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (mtcChasePendingLocateEdges, ctx); } } };
const ScenarioRegistrar recordDuringSeekRegistrar { Scenario {
    "transport.record_during_seek_ends_automation_pass", { "transport", "record", "automation" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (recordDuringSeekEndsAutomationPass, ctx); } } };
} // namespace
} // namespace duskstudio::scenario
