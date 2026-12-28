// Native VST3 state revisions and Save-time parameter capture, driven through
// the state-probe fixture: a processor whose saved state changes only through
// parameter changes delivered to process().

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/hosting/InsertAdapter.h"
#include "engine/vst3/NativeVst3Slot.h"
#include "engine/vst3/Vst3Bundle.h"
#include "engine/vst3/Vst3HostContext.h"
#include "engine/vst3/Vst3Instance.h"
#include "engine/vst3/Vst3ParameterChanges.h"
#include "foundation/MidiBuffer.h"
#include "fixtures/ManyParamsVst3.h"
#include "fixtures/StateProbeVst3.h"
#include "support/AllocationObserver.h"

#if defined(__GNUC__)
 #pragma GCC diagnostic push
 #pragma GCC diagnostic ignored "-Wshadow"
#endif
#include <pluginterfaces/vst/ivsteditcontroller.h>
#if defined(__GNUC__)
 #pragma GCC diagnostic pop
#endif

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace
{
namespace Probe = duskstudio::test::stateprobevst3;
using Catch::Matchers::WithinAbs;

constexpr int kFrames = 64;

struct ProbeInstance
{
    ProbeInstance()
    {
        REQUIRE (bundle.load (DUSKSTUDIO_STATE_PROBE_VST3_FIXTURE_PATH, error));
        REQUIRE (bundle.plugins().size() == 1);
        REQUIRE (instance.create (bundle, bundle.plugins().front().id, error));
        REQUIRE (instance.activate (48000.0, kFrames, error));
        adapter.prepare (instance.portLayout(), kFrames);
    }
    void process (float trigger = 0.0f, const dusk::MidiBuffer* midi = nullptr)
    {
        left.fill (0.0f);
        right.fill (0.0f);
        left[0] = trigger;
        adapter.process (instance, left.data(), right.data(), kFrames, nullptr, nullptr, midi);
    }
    double value (std::uint32_t id) const
    {
        double result = -1.0;
        REQUIRE (instance.getParamValue (id, result));
        return result;
    }
    long counter (std::uint32_t id) const { return std::lround (value (id) * Probe::kCounterScale); }
    Steinberg::Vst::IComponentHandler& handler()
    {
        return *static_cast<Steinberg::Vst::IComponentHandler*> (instance.getHost().componentHandler());
    }

    duskstudio::vst3::Vst3Bundle bundle;
    duskstudio::vst3::Vst3Instance instance;
    duskstudio::hosting::InsertAdapter adapter;
    std::string error;
    std::array<float, kFrames> left {}, right {};
};

// The gain a saved blob carries, read back through a fresh instance.
double restoredGain (const std::vector<std::uint8_t>& blob)
{
    ProbeInstance restored;
    REQUIRE (restored.instance.loadState (blob));
    return restored.value (Probe::kGain);
}
} // namespace

TEST_CASE ("VST3 output parameter changes give the plug-in bounded writable queues",
           "[vst3][allocation][state]")
{
    using namespace Steinberg;
    duskstudio::vst3::detail::OutputParameterChanges changes;
    changes.prepare (3);

    SECTION ("queues follow the SDK collector's indexing and point ordering")
    {
        changes.beginBlock();
        int32 first = -1, again = -1, second = -1;
        auto* gain = changes.addParameterData (7, first);
        REQUIRE (gain != nullptr);
        CHECK (first == 0);
        CHECK (changes.addParameterData (7, again) == gain);
        CHECK (again == 0);
        auto* other = changes.addParameterData (9, second);
        REQUIRE (other != nullptr);
        CHECK (second == 1);
        CHECK (changes.getParameterCount() == 2);
        CHECK (changes.getParameterData (0) == gain);
        CHECK (changes.getParameterData (1) == other);
        CHECK (changes.getParameterData (2) == nullptr);
        CHECK (changes.getParameterData (-1) == nullptr);
        CHECK (gain->getParameterId() == 7);

        int32 index = -1;
        REQUIRE (gain->addPoint (20, 0.2, index) == kResultTrue);
        CHECK (index == 0);
        REQUIRE (gain->addPoint (5, 0.05, index) == kResultTrue);
        CHECK (index == 0);
        REQUIRE (gain->addPoint (20, 0.25, index) == kResultTrue);
        CHECK (index == 1);
        REQUIRE (gain->addPoint (63, 0.63, index) == kResultTrue);
        CHECK (index == 2);
        REQUIRE (gain->getPointCount() == 3);
        const std::array<std::pair<int32, double>, 3> expected { { { 5, 0.05 }, { 20, 0.25 }, { 63, 0.63 } } };
        for (int32 i = 0; i < 3; ++i)
        {
            int32 offset = -1;
            double value = -1.0;
            REQUIRE (gain->getPoint (i, offset, value) == kResultTrue);
            CHECK (offset == expected[(std::size_t) i].first);
            CHECK_THAT (value, WithinAbs (expected[(std::size_t) i].second, 1e-12));
        }
        int32 offset = -1;
        double value = -1.0;
        CHECK (gain->getPoint (3, offset, value) == kResultFalse);
        CHECK (other->getPointCount() == 0);

        changes.beginBlock();
        CHECK (changes.getParameterCount() == 0);
        auto* reused = changes.addParameterData (9, index);
        REQUIRE (reused != nullptr);
        CHECK (index == 0);
        CHECK (reused->getPointCount() == 0);
    }

    SECTION ("a full pool refuses instead of growing")
    {
        changes.beginBlock();
        int32 index = -1;
        for (Vst::ParamID id = 1; id <= 3; ++id)
            REQUIRE (changes.addParameterData (id, index) != nullptr);
        CHECK (changes.addParameterData (4, index) == nullptr);
        CHECK (index == -1);
        CHECK (changes.addParameterData (Vst::kNoParamId, index) == nullptr);
        auto* queue = changes.addParameterData (2, index);
        REQUIRE (queue != nullptr);
        CHECK (index == 1);
        for (int32 point = 0; point < duskstudio::vst3::detail::OutputParameterChanges::kPointsPerQueue; ++point)
            REQUIRE (queue->addPoint (point, 0.5, index) == kResultTrue);
        CHECK (queue->addPoint (1000, 0.5, index) == kResultFalse);
        CHECK (index == -1);
        CHECK (queue->addPoint (3, 0.75, index) == kResultTrue);
        CHECK (index == 3);
    }

    SECTION ("a block of writes allocates nothing")
    {
        changes.prepare (512);
        for (int pass = 0; pass < 2; ++pass)
        {
            std::size_t allocations = 0;
            bool accepted = true;
            {
                duskstudio::test::AllocationObserver observer;
                changes.beginBlock();
                for (Vst::ParamID id = 0; id < 512; ++id)
                {
                    int32 index = -1;
                    auto* queue = changes.addParameterData (id * 977u + 1u, index);
                    accepted = queue != nullptr && accepted;
                    if (queue != nullptr)
                        for (int32 point = 0; point < 4; ++point)
                            accepted = queue->addPoint (point * 16, 0.5, index) == kResultTrue && accepted;
                }
                allocations = observer.count();
            }
            CHECK (accepted);
            CHECK (allocations == 0);
            CHECK (changes.getParameterCount() == 512);
        }
    }
}

TEST_CASE ("Vst3Instance revisions follow the plug-in's persistent edits only", "[vst3][instance][state]")
{
    using namespace Steinberg;
    ProbeInstance probe;
    auto& handler = probe.handler();
    probe.process();
    REQUIRE (probe.counter (Probe::kQueueErrors) == 0);

    SECTION ("editor edits count; gestures and read-only parameters do not")
    {
        const auto before = probe.instance.stateRevision();
        handler.beginEdit (Probe::kGain);
        handler.endEdit (Probe::kGain);
        handler.performEdit (Probe::kMeter, 0.5);
        CHECK (probe.instance.stateRevision() == before);
        handler.performEdit (Probe::kGain, 0.6);
        const auto edited = probe.instance.stateRevision();
        CHECK (edited > before);
        // An id missing from the snapshot may be one the controller announced
        // since, so an edit to it is not dismissed as read-only.
        handler.performEdit (Probe::kUndeclared, 0.5);
        CHECK (probe.instance.stateRevision() > edited);
        probe.process();
        CHECK (probe.counter (Probe::kQueueErrors) == 0);
    }

    SECTION ("the plug-in can mark itself dirty through IComponentHandler2")
    {
        FUnknownPtr<Vst::IComponentHandler2> handler2 (&handler);
        REQUIRE (handler2);
        const auto before = probe.instance.stateRevision();
        CHECK (handler2->setDirty (false) == kResultOk);
        CHECK (handler2->startGroupEdit() == kResultOk);
        CHECK (handler2->finishGroupEdit() == kResultOk);
        CHECK (probe.instance.stateRevision() == before);
        CHECK (handler2->setDirty (true) == kResultOk);
        CHECK (probe.instance.stateRevision() > before);
    }

    SECTION ("restarts count only when they announce changed values or assignments")
    {
        const auto before = probe.instance.stateRevision();
        for (const auto flags : { Vst::kLatencyChanged, Vst::kIoChanged, Vst::kParamTitlesChanged,
                                  Vst::kIoTitlesChanged, Vst::kNoteExpressionChanged,
                                  Vst::kRoutingInfoChanged, Vst::kKeyswitchChanged })
            handler.restartComponent (flags);
        CHECK (probe.instance.stateRevision() == before);
        (void) probe.instance.consumeLatencyChanged();
        (void) probe.instance.consumeIoChanged();
        // A plug-in that asks to be reloaded is restarted, as for a new latency.
        handler.restartComponent (Vst::kReloadComponent);
        CHECK (probe.instance.consumeLatencyChanged());
        CHECK (probe.instance.stateRevision() == before);
        handler.restartComponent (Vst::kParamValuesChanged);
        const auto afterValues = probe.instance.stateRevision();
        CHECK (afterValues > before);
        handler.restartComponent (Vst::kMidiCCAssignmentChanged);
        CHECK (probe.instance.stateRevision() > afterValues);
    }

    SECTION ("processor reports count only for writable declared parameters")
    {
        const auto before = probe.instance.stateRevision();
        for (int block = 0; block < 4; ++block) probe.process();
        probe.process (Probe::kReportUndeclared);
        probe.process (Probe::kReportEmptyQueue);
        CHECK (probe.instance.stateRevision() == before);
        probe.process (Probe::kReportGain);
        CHECK (probe.instance.stateRevision() > before);
        CHECK (probe.counter (Probe::kQueueErrors) == 0);
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (Probe::kReportedGain, 1e-12));
    }

    SECTION ("host writes count when accepted and again when applied")
    {
        const auto before = probe.instance.stateRevision();
        probe.instance.setParamValue (Probe::kMeter, 1.0);
        CHECK (probe.instance.stateRevision() == before);
        probe.instance.setParamValue (Probe::kGain, 0.25);
        const auto queued = probe.instance.stateRevision();
        CHECK (queued > before);
        probe.process();
        CHECK (probe.instance.stateRevision() > queued);
    }

    SECTION ("capture, restore and reactivation keep the revision monotonic")
    {
        std::vector<std::uint8_t> saved;
        const auto before = probe.instance.stateRevision();
        REQUIRE (probe.instance.saveState (saved));
        CHECK (probe.instance.stateRevision() == before);
        auto corrupt = saved;
        corrupt.front() = 'X';
        CHECK_FALSE (probe.instance.loadState (corrupt));
        CHECK (probe.instance.stateRevision() == before);
        REQUIRE (probe.instance.loadState (saved));
        const auto restored = probe.instance.stateRevision();
        CHECK (restored > before);
        REQUIRE (probe.instance.reactivate (96000.0, kFrames, probe.error));
        probe.process();
        CHECK (probe.instance.stateRevision() == restored);
    }
}

TEST_CASE ("Vst3Instance flushes queued parameter changes into the state Save captures",
           "[vst3][instance][state][regression]")
{
    ProbeInstance probe;
    probe.process();

    SECTION ("an active instance hands them over in a zero-sample process call")
    {
        CHECK (probe.instance.flushPendingWrites());
        CHECK (probe.counter (Probe::kFlushes) == 0);
        probe.instance.setParamValue (Probe::kGain, 0.8);
        const auto queued = probe.instance.stateRevision();
        REQUIRE (probe.instance.flushPendingWrites());
        CHECK (probe.counter (Probe::kFlushes) == 1);
        const auto flushed = probe.instance.stateRevision();
        CHECK (flushed > queued);
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK (probe.instance.stateRevision() == flushed);
        CHECK_THAT (restoredGain (saved), WithinAbs (0.8, 1e-12));
        CHECK_THAT (probe.value (Probe::kGain), WithinAbs (0.8, 1e-12));
        CHECK (probe.instance.isActive());
        probe.process();
        CHECK (probe.instance.stateRevision() == flushed);
        CHECK (probe.counter (Probe::kQueueErrors) == 0);
    }

    SECTION ("a plug-in that announces new values from the call gets each change once")
    {
        probe.instance.setParamValue (Probe::kAnnounce, 1.0);
        probe.instance.setParamValue (Probe::kGain, 0.8);
        REQUIRE (probe.instance.flushPendingWrites());
        const auto flushed = probe.instance.stateRevision();
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.8, 1e-12));
        probe.process();
        CHECK (probe.instance.stateRevision() == flushed);

        // The next edit does not have to wait for the timer.
        probe.handler().performEdit (Probe::kGain, 0.3);
        probe.process();
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.3, 1e-12));
    }

    SECTION ("an editor edit reaches the processor before the capture")
    {
        probe.handler().performEdit (Probe::kGain, 0.3);
        REQUIRE (probe.instance.flushPendingWrites());
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.3, 1e-12));
    }

    // The processor stops the gain at its highest and reports that, which is when the editor
    // sends its own.
    SECTION ("an edit the editor answers a flush with is in the save too")
    {
        probe.instance.setParamValue (Probe::kGain, 1.0);
        static_cast<Steinberg::Vst::IEditController*> (probe.instance.editController())
            ->setParamNormalized (Probe::kMeanwhile, 0.3);
        REQUIRE (probe.instance.flushPendingWrites());
        const auto flushed = probe.instance.stateRevision();
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.3, 1e-12));
        CHECK_THAT (probe.value (Probe::kGain), WithinAbs (0.3, 1e-12));
        CHECK (probe.instance.stateRevision() == flushed);
    }

    SECTION ("an editor that answers every flush fails it, and does not hold it up")
    {
        probe.instance.setParamValue (Probe::kStubborn, 1.0);
        probe.instance.setParamValue (Probe::kGain, 1.0);
        CHECK_FALSE (probe.instance.flushPendingWrites());
        probe.instance.setParamValue (Probe::kStubborn, 0.0);
        CHECK (probe.instance.flushPendingWrites());
    }

    SECTION ("an inactive instance is activated only for the flush")
    {
        const auto activations = probe.counter (Probe::kActivations);
        probe.instance.deactivate();
        probe.instance.setParamValue (Probe::kGain, 0.7);
        REQUIRE (probe.instance.flushPendingWrites());
        CHECK_FALSE (probe.instance.isActive());
        CHECK (probe.counter (Probe::kActivations) == activations + 1);
        CHECK (probe.counter (Probe::kFlushes) == 1);
        CHECK (probe.counter (Probe::kQueueErrors) == 0);
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.7, 1e-12));
        REQUIRE (probe.instance.activate (48000.0, kFrames, probe.error));
        CHECK (probe.counter (Probe::kActivations) == activations + 2);
    }

    SECTION ("a plug-in refusing the flush gets the changes with its next block")
    {
        probe.instance.setParamValue (Probe::kRefuseFlushes, 1.0);
        probe.instance.setParamValue (Probe::kGain, 0.6);
        CHECK_FALSE (probe.instance.flushPendingWrites());
        CHECK (probe.counter (Probe::kFlushes) == 1);
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (Probe::kDefaultGain, 1e-12));
        const auto before = probe.instance.stateRevision();
        probe.process();
        CHECK (probe.instance.stateRevision() > before);
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.6, 1e-12));
    }

    SECTION ("so does one refusing more than the queue holds")
    {
        probe.instance.setParamValue (Probe::kRefuseFlushes, 1.0);
        for (int i = 0; i <= 1000; ++i)
            probe.handler().performEdit (Probe::kGain, 0.6 * i / 1000);
        CHECK_FALSE (probe.instance.flushPendingWrites());
        CHECK (probe.counter (Probe::kFlushes) == 1);
        probe.process();
        probe.instance.moveWaitingChanges();
        probe.process();
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.6, 1e-12));
    }

    SECTION ("the first block after a restart gets the end of a drag even if the flush fails")
    {
        probe.instance.setParamValue (Probe::kRefuseFlushes, 1.0);
        for (int i = 0; i <= 1000; ++i)
            probe.handler().performEdit (Probe::kGain, 0.6 * i / 1000);
        REQUIRE (probe.instance.reactivate (96000.0, kFrames, probe.error));
        probe.process();
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.6, 1e-12));
    }

    SECTION ("more distinct edits than a block holds can still play after a refused flush")
    {
        probe.instance.setParamValue (Probe::kRefuseFlushes, 1.0);
        for (std::uint32_t id = 10000; id < 10600; ++id)
            probe.handler().performEdit (id, 0.2);
        probe.handler().performEdit (Probe::kGain, 0.6);
        REQUIRE (probe.instance.reactivate (96000.0, kFrames, probe.error));
        probe.process();
        probe.instance.moveWaitingChanges();
        probe.process();
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.6, 1e-12));
    }

    SECTION ("an edit callback inside an audio block does not allocate, and counts as an edit")
    {
        probe.instance.setParamValue (Probe::kLateGain, 0.9);
        const auto before = probe.instance.stateRevision();
        std::size_t allocations = 0;
        {
            duskstudio::test::AllocationObserver observer;
            probe.process (Probe::kRefuseBlock);
            allocations = observer.count();
        }
        CHECK (probe.instance.lastBlockFailed());
        CHECK (allocations == 0);
        CHECK (probe.instance.stateRevision() > before);
    }

    SECTION ("an edit made while it refuses stays the newest")
    {
        // One that leaves room in the queue, and one that does not.
        const int moves = GENERATE (3, 1000);
        CAPTURE (moves);
        probe.instance.setParamValue (Probe::kRefuseFlushes, 1.0);
        probe.instance.setParamValue (Probe::kLateGain, 0.9);
        for (int i = 0; i <= moves; ++i)
            probe.handler().performEdit (Probe::kGain, 0.6 * i / moves);
        CHECK_FALSE (probe.instance.flushPendingWrites());
        for (int block = 0; block < 3; ++block)
        {
            probe.process();
            probe.instance.moveWaitingChanges();
        }
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.9, 1e-12));
    }

    SECTION ("one refusing a block gets its changes again")
    {
        probe.instance.setParamValue (Probe::kGain, 0.6);
        probe.process (Probe::kRefuseBlock);
        CHECK (probe.instance.lastBlockFailed());
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (Probe::kDefaultGain, 1e-12));
        const auto refused = probe.instance.stateRevision();
        SECTION ("with the next one") { probe.process(); }
        SECTION ("when it is saved") { REQUIRE (probe.instance.flushPendingWrites()); }
        const auto taken = probe.instance.stateRevision();
        CHECK (taken > refused);
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.6, 1e-12));
        probe.process();
        CHECK (probe.instance.stateRevision() == taken);
    }

    SECTION ("an instance that was never set up keeps its changes queued")
    {
        duskstudio::vst3::Vst3Instance fresh;
        REQUIRE (fresh.create (probe.bundle, probe.bundle.plugins().front().id, probe.error));
        fresh.setParamValue (Probe::kGain, 0.9);
        CHECK_FALSE (fresh.flushPendingWrites());
        REQUIRE (fresh.activate (48000.0, kFrames, probe.error));
        REQUIRE (fresh.flushPendingWrites());
        std::vector<std::uint8_t> saved;
        REQUIRE (fresh.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.9, 1e-12));
    }
}

// A bypassed, sleeping or offline insert runs no blocks while its editor goes on
// sending, far more than the ring between the threads holds.
TEST_CASE ("VST3 edits that outrun the blocks reach the plug-in and the save",
           "[vst3][instance][state][regression]")
{
    enum class Taken { BySave, ByBlocks, ByRestart };
    const auto taken = GENERATE (Taken::BySave, Taken::ByBlocks, Taken::ByRestart);
    CAPTURE ((int) taken);
    ProbeInstance probe;
    probe.process();
    static constexpr int kMoves = 1000;
    for (int i = 0; i <= kMoves; ++i)
        probe.handler().performEdit (Probe::kGain, 0.8 * i / kMoves);
    double expected = 0.8;
    SECTION ("a long drag") {}
    SECTION ("a MIDI-bound control behind it")
    {
        probe.instance.setParamValue (Probe::kGain, 0.3);
        expected = 0.3;
    }
    SECTION ("another long drag, then the first knob again")
    {
        for (int i = 0; i <= kMoves; ++i)
            probe.handler().performEdit (Probe::kGroupA1, (double) i / kMoves);
        probe.handler().performEdit (Probe::kGain, 0.2);
        expected = 0.2;
    }
    if (taken == Taken::BySave)
        REQUIRE (probe.instance.flushPendingWrites());
    // A render runs its blocks faster than the timer comes round.
    if (taken == Taken::ByRestart)
        REQUIRE (probe.instance.reactivate (96000.0, kFrames, probe.error));
    if (taken == Taken::ByBlocks)
        for (int block = 0; block < 4; ++block)
        {
            probe.process();
            // The engine's timer comes round between the blocks.
            probe.instance.moveWaitingChanges();
        }
    std::vector<std::uint8_t> saved;
    REQUIRE (probe.instance.saveState (saved));
    CHECK_THAT (restoredGain (saved), WithinAbs (expected, 1e-12));
    CHECK (probe.counter (Probe::kQueueErrors) == 0);

    // Nothing is left behind that would make a saved session count as changed.
    const auto settled = probe.instance.stateRevision();
    probe.instance.moveWaitingChanges();
    probe.process();
    CHECK (probe.instance.stateRevision() == settled);
}

// A preset picked in the editor goes into the plug-in at once, while the knob moves
// from before it wait for a block.
TEST_CASE ("A VST3 plug-in ends with the gain the user set last, from the knob or a preset",
           "[vst3][instance][state][regression]")
{
    // k3 turns the knob in the editor to 0.3, d3 drags it there in more steps than the
    // queue holds, and m3 is a MIDI-bound control doing it. p7 is a preset with a gain
    // of 0.7, and o7 one that the plug-in announces from a thread of its own. After w4
    // the editor turns the knob to 0.4 while the host is taking in the next preset, as
    // that of a bridged plug-in may. The gain starts at 0.5.
    const auto [edits, expected] = GENERATE (table<std::string, double> (
        { { "p7", 0.7 }, { "k3 p7", 0.7 }, { "p7 k3", 0.3 }, { "k3 p7 k4", 0.4 }, { "k3 p7 k4 p6", 0.6 },
          { "d3 p7", 0.7 }, { "p7 d3", 0.3 }, { "d3 p7 k4", 0.4 }, { "m3 p7", 0.7 }, { "m3 p5", 0.5 },
          { "p7 m3", 0.3 }, { "k3 p7 m4", 0.4 }, { "d3 p7 m4", 0.4 }, { "k3 o7", 0.7 }, { "d3 o7", 0.7 },
          { "d3 p7 o6", 0.6 }, { "d3 o7 p6", 0.6 }, { "k3 o7 o6", 0.6 }, { "d3 o7 k4 o6", 0.6 },
          { "k3 o7 k4", 0.4 }, { "k3 o7 m4", 0.4 }, { "k3 w4 p7", 0.4 }, { "k3 w4 o7", 0.4 } }));
    enum class Taken { ByBlocks, BeforeTimer, BySave, ByRestart };
    const auto taken = GENERATE (Taken::ByBlocks, Taken::BeforeTimer, Taken::BySave, Taken::ByRestart);
    const bool behind = GENERATE (false, true);
    CAPTURE (edits, (int) taken, behind);

    ProbeInstance probe;
    probe.instance.setParamValue (Probe::kBehind, behind ? 1.0 : 0.0);
    probe.process();
    auto& controller = *static_cast<Steinberg::Vst::IEditController*> (probe.instance.editController());
    for (std::size_t at = 0; at < edits.size(); at += 3)
    {
        const char kind = edits[at];
        const double value = (edits[at + 1] - '0') / 10.0;
        const auto pick = [&] { controller.setParamNormalized (Probe::kPreset, value); };
        if (kind == 'k') controller.setParamNormalized (Probe::kKnob, value);
        if (kind == 'd')
            for (int i = 0; i <= 1000; ++i)
            {
                probe.handler().performEdit (Probe::kGroupA1, i / 1000.0);
                controller.setParamNormalized (Probe::kKnob, value * i / 1000);
            }
        if (kind == 'm') probe.instance.setParamValue (Probe::kGain, value);
        if (kind == 'w') controller.setParamNormalized (Probe::kMeanwhile, value);
        if (kind == 'p') pick();
        if (kind == 'o') std::thread (pick).join();
    }

    if (taken == Taken::BySave) REQUIRE (probe.instance.flushPendingWrites());
    if (taken == Taken::ByRestart) REQUIRE (probe.instance.reactivate (96000.0, kFrames, probe.error));
    // What a thread of the plug-in's own announces waits for the engine's timer.
    if (taken == Taken::BeforeTimer) probe.process();
    if (edits.find ('o') != std::string::npos) probe.instance.moveWaitingChanges();
    if (taken != Taken::BySave)
        for (int block = 0; block < 4; ++block)
        {
            probe.process();
            if (block == 0 && (edits == "d3 p7" || edits == "d3 o7"))
            {
                std::vector<std::uint8_t> first;
                REQUIRE (probe.instance.saveState (first));
                CHECK_THAT (restoredGain (first), WithinAbs (expected, 1e-12));
            }
            probe.instance.moveWaitingChanges();
        }
    std::vector<std::uint8_t> saved;
    REQUIRE (probe.instance.saveState (saved));
    CHECK_THAT (restoredGain (saved), WithinAbs (expected, 1e-12));
    CHECK_THAT (probe.value (Probe::kGain), WithinAbs (expected, 1e-12));
    CHECK (probe.counter (Probe::kQueueErrors) == 0);

    const auto settled = probe.instance.stateRevision();
    probe.instance.moveWaitingChanges();
    probe.process();
    CHECK (probe.instance.stateRevision() == settled);
}

// The edit controller, and with it the editor, knows only what the host tells it: how
// high a meter stands, where the processor took a knob. DAF's VST3s announce a new
// latency that way too.
TEST_CASE ("A VST3's edit controller gets what its processor reports",
           "[vst3][instance][state][regression]")
{
    ProbeInstance probe;
    probe.process();
    probe.instance.moveWaitingChanges();
    const auto blockAndTimer = [&probe] (float trigger, const dusk::MidiBuffer* midi = nullptr)
    {
        probe.process (trigger, midi);
        probe.instance.moveWaitingChanges();
    };
    const auto gain = [&probe] { return probe.value (Probe::kGain); };
    auto& controller = *static_cast<Steinberg::Vst::IEditController*> (probe.instance.editController());

    SECTION ("a meter, which leaves the session unchanged")
    {
        const auto before = probe.instance.stateRevision();
        for (const float level : { 0.3f, 0.7f, 0.7f, 0.0f })
        {
            blockAndTimer (level);
            CHECK_THAT (probe.value (Probe::kMeter), WithinAbs (level, 1e-12));
        }
        CHECK (probe.instance.stateRevision() == before);
    }

    SECTION ("a control, every time the processor moves it")
    {
        for (int pass = 0; pass < 2; ++pass)
        {
            blockAndTimer (Probe::kReportGain);
            CHECK_THAT (gain(), WithinAbs (Probe::kReportedGain, 1e-12));
            probe.instance.setParamValue (Probe::kGain, 0.3);
            CHECK_THAT (gain(), WithinAbs (0.3, 1e-12));
        }
        blockAndTimer (Probe::kReportGain);
        controller.setParamNormalized (Probe::kPreset, 0.2);
        CHECK_THAT (gain(), WithinAbs (0.2, 1e-12));
        blockAndTimer (Probe::kReportGain);
        CHECK_THAT (gain(), WithinAbs (Probe::kReportedGain, 1e-12));
    }

    SECTION ("but not over an edit made since")
    {
        probe.process (Probe::kReportGain);
        int told = 0;   // times the controller hears of the gain
        SECTION ("with a MIDI-bound control")
        {
            probe.instance.setParamValue (Probe::kGain, 0.3);
        }
        SECTION ("in the editor")
        {
            controller.setParamNormalized (Probe::kKnob, 0.3);
        }
        // One of a bridged plug-in sends its edits from a thread of its own.
        SECTION ("in the editor while the report comes")
        {
            controller.setParamNormalized (Probe::kMeanwhile, 0.3);
            told = 2;
        }
        const auto before = probe.counter (Probe::kGainsHeard);
        probe.instance.moveWaitingChanges();
        CHECK (probe.counter (Probe::kGainsHeard) == before + told);
        CHECK_THAT (gain(), WithinAbs (0.3, 1e-12));
        blockAndTimer (0.0f);
        CHECK_THAT (gain(), WithinAbs (0.3, 1e-12));
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.3, 1e-12));
    }

    SECTION ("but not over a preset picked since")
    {
        // Between the block and the timer, with and without an edit of the host's before it.
        // Two of the presets have a gain the controller held already.
        const auto report = GENERATE (Probe::kReportGain, Probe::kReportProgram);
        const bool edited = GENERATE (false, true);
        const double preset = GENERATE (0.0, 0.2, 0.3, Probe::kDefaultGain, 0.9);
        CAPTURE (report, edited, preset);
        if (edited) probe.instance.setParamValue (Probe::kGain, 0.3);
        probe.process (report);
        SECTION ("in the editor") { controller.setParamNormalized (Probe::kPreset, preset); }
        SECTION ("on a thread of the plug-in's own")
        {
            std::thread ([&] { controller.setParamNormalized (Probe::kPreset, preset); }).join();
        }
        probe.instance.moveWaitingChanges();
        CHECK_THAT (gain(), WithinAbs (preset, 1e-12));
        CHECK_THAT (probe.value (Probe::kProgram), WithinAbs (0.0, 1e-12));
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.flushPendingWrites());
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (preset, 1e-12));

        // The next report is news again, to the editor and to the save.
        const auto before = probe.instance.stateRevision();
        blockAndTimer (Probe::kReportGain);
        CHECK_THAT (gain(), WithinAbs (Probe::kReportedGain, 1e-12));
        CHECK (probe.instance.stateRevision() > before);
    }

    SECTION ("a processor correction after a restart during the same flush")
    {
        probe.instance.setParamValue (Probe::kAnnounce, 1.0);
        probe.instance.setParamValue (Probe::kGain, 1.0);
        REQUIRE (probe.instance.flushPendingWrites());
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (Probe::kHighestGain, 1e-12));
        CHECK_THAT (gain(), WithinAbs (Probe::kHighestGain, 1e-12));
    }

    SECTION ("nor over one picked after a program the processor changed")
    {
        double preset = 0.2;
        SECTION ("with another gain") {}
        SECTION ("with the gain it had, once the controller knows the program")
        {
            controller.setParamNormalized (Probe::kProgram, 1.0);
            preset = Probe::kDefaultGain;
        }
        probe.process (Probe::kReportProgram);
        controller.setParamNormalized (Probe::kPreset, preset);
        probe.instance.moveWaitingChanges();
        CHECK_THAT (gain(), WithinAbs (preset, 1e-12));
    }

    // A preset from a thread of the plug-in's own waits for the timer, and a block may
    // come first. What the processor reports then is newer.
    SECTION ("over a preset picked before it")
    {
        std::thread ([&] { controller.setParamNormalized (Probe::kPreset, 0.2); }).join();
        blockAndTimer (Probe::kReportGain);
        CHECK_THAT (gain(), WithinAbs (Probe::kReportedGain, 1e-12));
        const auto before = probe.instance.stateRevision();
        blockAndTimer (Probe::kReportGain);
        CHECK (probe.instance.stateRevision() == before);
    }

    SECTION ("nor over one picked before the processor announced what it reported")
    {
        blockAndTimer (Probe::kReportThenPreset);
        CHECK_THAT (gain(), WithinAbs (Probe::kPresetMeanwhile, 1e-12));
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.flushPendingWrites());
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (Probe::kPresetMeanwhile, 1e-12));
    }

    // As a synth built with JUCE does it when a program change comes in as MIDI.
    SECTION ("a program the processor changed, announced only after it")
    {
        const bool background = GENERATE (false, true);
        CAPTURE (background);
        SECTION ("with no edit before it") {}
        SECTION ("after an earlier preset reached the editor")
        {
            controller.setParamNormalized (Probe::kPreset, 0.2);
            probe.instance.moveWaitingChanges();
            REQUIRE_THAT (gain(), WithinAbs (0.2, 1e-12));
        }
        SECTION ("behind an edit") { probe.instance.setParamValue (Probe::kGain, 0.3); }
        SECTION ("behind an edit in the editor") { controller.setParamNormalized (Probe::kKnob, 0.3); }
        SECTION ("after the editor knob returned to its starting value")
        {
            controller.setParamNormalized (Probe::kKnob, 0.3);
            controller.setParamNormalized (Probe::kKnob, Probe::kDefaultGain);
        }
        SECTION ("behind an edit in the editor and one of the host's to the same control")
        {
            controller.setParamNormalized (Probe::kKnob, 0.3);
            probe.instance.setParamValue (Probe::kGain, 0.4);
        }
        SECTION ("after the processor moved what the editor had")
        {
            controller.setParamNormalized (Probe::kKnob, 0.3);
            blockAndTimer (0.0f);
            blockAndTimer (Probe::kReportGain);
        }
        SECTION ("after an edit of the host's that moved another control along")
        {
            probe.instance.setParamValue (Probe::kGain, 0.3);
            controller.setParamNormalized (Probe::kGroupA1, 0.4);
            blockAndTimer (0.0f);
        }
        SECTION ("behind an edit that the controller rounds back to where it was")
        {
            probe.instance.setParamValue (Probe::kQuarters, 1.0);
            probe.instance.setParamValue (Probe::kGain, 0.52);
            REQUIRE_THAT (gain(), WithinAbs (Probe::kDefaultGain, 1e-12));
        }
        probe.process (Probe::kReportProgram);
        auto& handler = probe.handler();
        const auto announce = [&handler] { handler.restartComponent (Steinberg::Vst::kParamValuesChanged); };
        if (background) std::thread (announce).join();
        else announce();
        probe.instance.moveWaitingChanges();
        CHECK_THAT (gain(), WithinAbs (Probe::kReportedGain, 1e-12));
        CHECK_THAT (probe.value (Probe::kProgram), WithinAbs (1.0, 1e-12));
    }

    SECTION ("a program followed by a knob turn before the timer")
    {
        const bool preset = GENERATE (false, true);
        CAPTURE (preset);
        probe.process (Probe::kReportProgram);
        if (preset) controller.setParamNormalized (Probe::kPreset, 0.2);
        else probe.handler().restartComponent (Steinberg::Vst::kParamValuesChanged);
        controller.setParamNormalized (Probe::kKnob, 0.3);
        probe.instance.moveWaitingChanges();
        CHECK_THAT (gain(), WithinAbs (0.3, 1e-12));
        CHECK_THAT (probe.value (Probe::kProgram), WithinAbs (preset ? 0.0 : 1.0, 1e-12));
    }

    // The controller has these. One that picks a preset by a parameter would pick it once
    // more, and undo the knob turned since.
    SECTION ("but nothing the host wrote itself")
    {
        probe.instance.setParamValue (Probe::kPreset, 0.2);
        probe.process();
        controller.setParamNormalized (Probe::kKnob, 0.6);
        for (int tick = 0; tick < 2; ++tick)
        {
            probe.instance.moveWaitingChanges();
            CHECK_THAT (gain(), WithinAbs (0.6, 1e-12));
            probe.process();
        }
    }

    SECTION ("what it made of the user's own edit")
    {
        SECTION ("in a block")
        {
            probe.instance.setParamValue (Probe::kGain, 1.0);
            blockAndTimer (0.0f);
        }
        SECTION ("in a save")
        {
            probe.instance.setParamValue (Probe::kGain, 1.0);
            REQUIRE (probe.instance.flushPendingWrites());
        }
        SECTION ("on the way into a render")
        {
            for (int i = 0; i <= 1000; ++i)
                probe.handler().performEdit (Probe::kGain, i / 1000.0);
            REQUIRE (probe.instance.reactivate (96000.0, kFrames, probe.error));
        }
        CHECK_THAT (gain(), WithinAbs (Probe::kHighestGain, 1e-12));
    }

    SECTION ("the control a MIDI controller moves")
    {
        const std::array<std::uint8_t, 3> message { (std::uint8_t) (0xB0 | Probe::kMappedChannel),
                                                    (std::uint8_t) Probe::kMappedController, 32 };
        dusk::MidiBuffer midi;
        REQUIRE (midi.addEvent (message.data(), (int) message.size(), 7));
        const auto before = probe.instance.stateRevision();
        blockAndTimer (0.0f, &midi);
        CHECK_THAT (gain(), WithinAbs (32.0 / 127.0, 1e-12));
        CHECK (probe.instance.stateRevision() == before);
        // One the plug-in turned down has not moved it.
        probe.instance.setParamValue (Probe::kGain, 0.4);
        blockAndTimer (0.0f);
        blockAndTimer (Probe::kRefuseBlock, &midi);
        CHECK_THAT (gain(), WithinAbs (0.4, 1e-12));
    }

    // Older DAF builds report the latency from before the change, so the value can be the
    // one the controller has.
    SECTION ("a new latency, whatever value comes with it")
    {
        CHECK (probe.instance.getLatencySamples() == 0);
        CHECK_FALSE (probe.instance.consumeLatencyChanged());
        for (int pass = 0; pass < 2; ++pass)
        {
            blockAndTimer (Probe::kReportLatency);
            CHECK (probe.instance.consumeLatencyChanged());
            REQUIRE (probe.instance.reactivate (48000.0, kFrames, probe.error));
            CHECK (probe.instance.getLatencySamples() == (int) Probe::kNewLatency);
            blockAndTimer (0.0f);
            CHECK_FALSE (probe.instance.consumeLatencyChanged());
        }
    }

    // DAF's report it with the first block too, when it is what the plug-in was activated
    // with. A restart would cut the sound as playback starts.
    SECTION ("but no latency it was activated with")
    {
        REQUIRE (probe.instance.reactivate (48000.0, kFrames, probe.error));
        blockAndTimer (Probe::kReportLatency);
        CHECK (probe.instance.consumeLatencyChanged());
        REQUIRE (probe.instance.reactivate (48000.0, kFrames, probe.error));
        blockAndTimer (Probe::kReportLatency);
        CHECK_FALSE (probe.instance.consumeLatencyChanged());

        probe.handler().restartComponent (Steinberg::Vst::kLatencyChanged);
        REQUIRE (probe.instance.reactivate (48000.0, kFrames, probe.error));
        blockAndTimer (Probe::kReportLatency);
        CHECK (probe.instance.consumeLatencyChanged());
    }

    CHECK (probe.counter (Probe::kQueueErrors) == 0);
}

// A Save asks about a state it could not read, and must not about a plug-in that has
// none to read. Both answer getState() with an error.
TEST_CASE ("Vst3Instance tells a state it could not read from a plug-in that keeps none",
           "[vst3][instance][state][regression]")
{
    ProbeInstance probe;
    std::vector<std::uint8_t> saved { 1, 2, 3 };
    const auto answer = [&probe] (double value) { probe.instance.setParamValue (Probe::kStateAnswer, value); };
    const auto editorState = [] (ProbeInstance& of, double value) { of.instance.setParamValue (Probe::kEditorState, value); };

    SECTION ("one that has never had a state keeps none")
    {
        for (const double none : { Probe::kAnswerNotImplemented, Probe::kAnswerFalse })
        {
            CAPTURE (none);
            saved = { 1, 2, 3 };
            probe.instance.setParamValue (Probe::kNextAnswer, none);
            ProbeInstance stateless;
            probe.instance.setParamValue (Probe::kNextAnswer, 0.0);
            CHECK (stateless.instance.saveState (saved));
            CHECK (saved.empty());
        }
    }

    SECTION ("one that gave a state as it was made does keep one")
    {
        for (const double refusal : { Probe::kAnswerNotImplemented, Probe::kAnswerFalse })
        {
            CAPTURE (refusal);
            ProbeInstance fresh;
            fresh.instance.setParamValue (Probe::kStateAnswer, refusal);
            CHECK_FALSE (fresh.instance.saveState (saved));
            CHECK (saved.empty());
        }
    }

    SECTION ("an error is a failure at any time")
    {
        answer (Probe::kAnswerError);
        CHECK_FALSE (probe.instance.saveState (saved));
        CHECK (saved.empty());
    }

    SECTION ("so is any refusal after a state was read")
    {
        REQUIRE (probe.instance.saveState (saved));
        for (const double refusal : { Probe::kAnswerNotImplemented, Probe::kAnswerFalse, Probe::kAnswerError })
        {
            CAPTURE (refusal);
            answer (refusal);
            CHECK_FALSE (probe.instance.saveState (saved));
            CHECK (saved.empty());
        }
        answer (0.0);
        CHECK (probe.instance.saveState (saved));
        CHECK_FALSE (saved.empty());
    }

    SECTION ("and after one was restored")
    {
        REQUIRE (probe.instance.saveState (saved));
        ProbeInstance reopened;
        REQUIRE (reopened.instance.loadState (saved));
        reopened.instance.setParamValue (Probe::kStateAnswer, Probe::kAnswerFalse);
        CHECK_FALSE (reopened.instance.saveState (saved));
    }

    SECTION ("an edit controller that has never given a state keeps none")
    {
        for (const double none : { Probe::kEditorStateNone, Probe::kEditorStateFalse, Probe::kEditorStateError })
        {
            CAPTURE (none);
            editorState (probe, none);
            CHECK (probe.instance.saveState (saved));
            CHECK_FALSE (saved.empty());
        }
    }

    SECTION ("one that has given a state fails when it no longer does")
    {
        editorState (probe, Probe::kEditorStateGiven);
        REQUIRE (probe.instance.saveState (saved));
        const auto whole = saved;
        for (const double refusal : { Probe::kEditorStateNone, Probe::kEditorStateFalse, Probe::kEditorStateError })
        {
            CAPTURE (refusal);
            editorState (probe, refusal);
            CHECK_FALSE (probe.instance.saveState (saved));
            CHECK (saved.empty());
        }
        editorState (probe, Probe::kEditorStateGiven);
        REQUIRE (probe.instance.saveState (saved));
        CHECK (saved == whole);
    }

    SECTION ("one that was given a state may be from a version of the plug-in without one")
    {
        editorState (probe, Probe::kEditorStateGiven);
        REQUIRE (probe.instance.saveState (saved));
        ProbeInstance reopened;
        REQUIRE (reopened.instance.loadState (saved));
        editorState (reopened, Probe::kEditorStateNone);
        CHECK (reopened.instance.saveState (saved));
        editorState (reopened, Probe::kEditorStateFalse);
        CHECK_FALSE (reopened.instance.saveState (saved));
    }
}

TEST_CASE ("NativeVst3Slot flushes bindings and queued edits before a capture",
           "[vst3][slot][state][regression]")
{
    duskstudio::vst3::NativeVst3Slot slot;
    std::string error;
    REQUIRE (slot.load (std::filesystem::u8path (DUSKSTUDIO_STATE_PROBE_VST3_FIXTURE_PATH),
                        48000.0, kFrames, error));
    int gainIndex = -1;
    for (int i = 0; i < slot.paramCount(); ++i)
        if (slot.paramInfo (i)->id == Probe::kGain) gainIndex = i;
    REQUIRE (gainIndex >= 0);

    SECTION ("a MIDI-binding write still in the slot's queue")
    {
        slot.queueParamBinding ((std::uint32_t) gainIndex, 0.375f);
        const auto before = slot.stateRevision();
        REQUIRE (slot.flushPendingWrites());
        CHECK (slot.stateRevision() > before);
        std::vector<std::uint8_t> saved;
        REQUIRE (slot.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.375, 1e-6));
    }

    SECTION ("an edit made while the slot is bypassed")
    {
        slot.setBypassed (true);
        slot.setParamValue (Probe::kGain, 0.125);
        std::array<float, kFrames> left {}, right {};
        slot.processStereo (left.data(), right.data(), left.data(), right.data(), kFrames);
        REQUIRE (slot.flushPendingWrites());
        std::vector<std::uint8_t> saved;
        REQUIRE (slot.saveState (saved));
        CHECK_THAT (restoredGain (saved), WithinAbs (0.125, 1e-12));
    }

    SECTION ("an empty slot has nothing to flush")
    {
        slot.unload();
        CHECK (slot.flushPendingWrites());
        CHECK (slot.stateRevision() == 0);
    }
}

#if defined(DUSKSTUDIO_MANY_PARAMS_VST3_FIXTURE_PATH)
namespace
{
namespace Many = duskstudio::test::manyparamsvst3;

struct ManyParamsInstance
{
    ManyParamsInstance()
    {
        std::string error;
        REQUIRE (bundle.load (DUSKSTUDIO_MANY_PARAMS_VST3_FIXTURE_PATH, error));
        REQUIRE (bundle.plugins().size() == 1);
        REQUIRE (instance.create (bundle, bundle.plugins().front().id, error));
        REQUIRE (instance.activate (48000.0, kFrames, error));
        adapter.prepare (instance.portLayout(), kFrames);
    }
    void process (float trigger = 0.0f)
    {
        std::array<float, kFrames> left {}, right {};
        left[0] = trigger;
        adapter.process (instance, left.data(), right.data(), kFrames);
    }
    long counter (std::uint32_t id) const
    {
        double result = -1.0;
        REQUIRE (instance.getParamValue (id, result));
        return std::lround (result * Many::kCounterScale);
    }

    duskstudio::vst3::Vst3Bundle bundle;
    duskstudio::vst3::Vst3Instance instance;
    duskstudio::hosting::InsertAdapter adapter;
};
} // namespace

// A plug-in may report every parameter it has in one block, as one echoing its
// values after a preset load does. A queue the host refuses is a null pointer
// the plug-in may dereference, so every declared parameter needs one however
// many there are.
TEST_CASE ("Vst3Instance gives every declared parameter an output queue", "[vst3][instance][state]")
{
    ManyParamsInstance plugin;
    plugin.process (Many::kReportAll);
    CHECK (plugin.counter (Many::kRefusedQueues) == 0);
}

// An editor that loads a preset sends every parameter it moves, all of them at once.
TEST_CASE ("Vst3Instance hands over every parameter of a preset larger than its queue",
           "[vst3][instance][state][regression]")
{
    ManyParamsInstance plugin;
    auto& handler = *static_cast<Steinberg::Vst::IComponentHandler*> (
        plugin.instance.getHost().componentHandler());
    // Two presets, one tried after the other.
    for (const double value : { 0.5, Many::kPresetValue })
        for (std::uint32_t id = 0; id < Many::kParameterCount; ++id)
            handler.performEdit (id, value);

    SECTION ("when it is saved") { REQUIRE (plugin.instance.flushPendingWrites()); }
    SECTION ("while it plays")
    {
        for (int block = 0; block < 20; ++block)
        {
            plugin.process();
            plugin.instance.moveWaitingChanges();
        }
    }
    CHECK (plugin.counter (Many::kPresetValues) == (long) Many::kParameterCount);
}
#endif
