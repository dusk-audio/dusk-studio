#include "../Scenario.h"
#include "../RecordingMidiBackend.h"
#include "MidiProbeHarness.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace duskstudio::scenario
{
namespace
{
std::optional<ScenarioResult> runAuditionOutput (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (0);
    auto owned = std::make_unique<RecordingMidiBackend> (2);
    auto* recorder = owned.get();
    engine.installMidiOutputBackend (std::move (owned));
    track.mode.store ((int) Track::Mode::Midi);
    track.inputMonitor.store (false);
    track.recordArmed.store (false);
    track.midiInputIndex.store (-1);
    track.midiOutputIndex.store (-1);
    track.midiChannel.store (5);
    session.recomputeRtCounters();
    ctx.pump (3);
    if (! ctx.expect (engine.ensureMidiOutputOpen (1), "the second MIDI output did not open"))
        return ctx.verdict();
    track.midiOutputIndex.store (1);
    ctx.cleanup ([&engine, &track]
    {
        engine.releaseAuditions();
        track.midiOutputIndex.store (-1);
    });
    struct Trace
    {
        AudioEngine::MidiRoutingTrace routing;
        std::uint64_t delivered;
        std::size_t recorded;
        int outputIndex, notices;
        bool held, settled, dropped;
    };
    const auto snapshot = [&engine, &track, recorder]() -> Trace
    {
        return { engine.midiRoutingTraceForScenario (-1, 0, 1), engine.auditionMessagesDelivered(),
                 recorder->count(), track.midiOutputIndex.load (std::memory_order_relaxed),
                 engine.midiHotplugNoticesForScenario(), engine.isAuditionHeld (0, 3, 60),
                 engine.midiHotplugSettledForScenario(), recorder->hasDropped() };
    };
    const auto before = track.midiRegions.edits();
    const auto baseline = snapshot();
    ctx.expect (engine.auditionNoteOn (0, 3, 60, 100), "the audition onset was rejected");
    ctx.pump (1);
    const auto afterOnset = snapshot();
    engine.auditionNoteOff (0, 3, 60);
    ctx.pump (1);
    const auto afterRelease = snapshot();
    ctx.pump (2);
    ctx.cleanup ([&ctx, recorder, snapshot, baseline, afterOnset, afterRelease]
    {
        const auto report = [&ctx, &baseline] (std::string phase, const Trace& trace)
        {
            const auto& queue = trace.routing.output;
            ctx.note (std::move (phase) + " held=" + std::to_string (trace.held)
                      + " delivered=" + std::to_string (trace.delivered - baseline.delivered)
                      + " trackEvents=" + std::to_string (trace.routing.trackEvents)
                      + " gatedBlocks=" + std::to_string (trace.routing.gatedBlocks - baseline.routing.gatedBlocks)
                      + " route=" + std::to_string (trace.outputIndex)
                      + " queue(published/retired/generation/open)=" + std::to_string (queue.published)
                      + "/" + std::to_string (queue.retired) + "/" + std::to_string (queue.generation)
                      + "/" + std::to_string (queue.portOpen)
                      + " recorder(count/dropped)=" + std::to_string (trace.recorded)
                      + "/" + std::to_string (trace.dropped)
                      + " topology(notices/settled)=" + std::to_string (trace.notices)
                      + "/" + std::to_string (trace.settled));
        };
        report ("Before onset", baseline);
        report ("After onset", afterOnset);
        report ("After release", afterRelease);
        report ("Before cleanup", snapshot());

        const auto messages = recorder->captured();
        std::string seen;
        for (const auto& message : messages)
            seen += " " + std::to_string (message.port) + ":" + std::to_string (message.bytes[0]) + "/"
                  + std::to_string (message.bytes[1]) + "/" + std::to_string (message.bytes[2]);
        ctx.note ("Recorded " + std::to_string (messages.size()) + " messages" + seen);
    });
    auto drain = std::make_shared<std::pair<std::size_t, int>> (0, 0);
    ctx.waitUntil ([recorder, drain]
        {
            const auto count = recorder->count();
            if (count == drain->first) ++drain->second;
            else { drain->first = count; drain->second = 0; }
            return count >= 2 && drain->second >= 3;
        }, 4000,
        [&ctx, &engine, &track, recorder, before]
        {
            const auto messages = recorder->captured();
            ctx.expect (! recorder->hasDropped(), "the MIDI output recorder overflowed");
            if (ctx.expect (messages.size() == 2, "external audition did not deliver exactly one onset and release"))
                for (std::size_t index = 0; index < messages.size(); ++index)
                {
                    const auto& message = messages[index];
                    ctx.expect (message.port == 1 && message.numBytes == 3 && message.bytes[1] == 60
                                    && message.bytes[0] == (index == 0 ? 0x92 : 0x82)
                                    && message.bytes[2] == (index == 0 ? 100 : 0),
                                "external audition changed its destination, channel, pitch, velocity or release");
                }
            ctx.expect (! engine.getRecordManager().isActive(), "external audition started a recording");
            ctx.expect (track.midiRegions.edits() == before, "external audition edited the MIDI timeline");
            ctx.complete (ctx.verdict());
        }, "the external output did not receive the audition's release");
    return std::nullopt;
}

const ScenarioRegistrar auditionOutput { Scenario {
    "midi.out_audition", { "midi", "output", "piano" }, Needs::Engine, {}, runAuditionOutput
} };
}
}
