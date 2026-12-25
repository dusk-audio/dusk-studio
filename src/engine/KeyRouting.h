#pragma once

#include "../session/SessionLayout.h"

#include <array>

// Compressor keys (external sidechains) as the mixer plays them: which strip
// keys which, the order strips run in so a key is ready before the strip it
// keys, and the delays that keep a key in time with the programme it
// controls. Framework-free and allocation-free, so the audio thread resolves
// it every block from the session's atomics and any thread may resolve it to
// compute delay compensation.
namespace duskstudio::keyrouting
{
constexpr int kNone   = -1;
constexpr int kTracks = SessionLayout::kNumTracks;
constexpr int kBuses  = SessionLayout::kNumBuses;

struct Routing
{
    // The track whose key each strip's compressor takes, kNone where it keys
    // itself. A source out of range, the strip itself, a frozen strip (its
    // compressor is in its print) and a strip on a loop key themselves.
    std::array<int, kTracks> source {};
    // How many keyed strips stand between a strip and the unkeyed strip its
    // key comes from: 0 for an unkeyed strip, 1 for one keyed from it, and so
    // on down a chain.
    std::array<int, kTracks> level {};
    // Some strip, or some bus, takes its key from this strip.
    std::array<bool, kTracks> keysStrip {};
    std::array<bool, kTracks> keysBus {};
    // The track keying each bus compressor, kNone where it keys itself.
    std::array<int, kBuses> busSource {};
    int maxLevel = 0;

    // Every track once, in groups: a group is an unkeyed strip and every
    // strip keyed from it, directly or down a chain, each after its source.
    // Groups follow their first track's slot, so with no keys the order is
    // the slots' and every group holds one track. Group g is
    // order[groupStart[g] .. groupStart[g + 1]).
    std::array<int, kTracks> order {};
    std::array<int, kTracks + 1> groupStart {};
    int numGroups = 0;

    bool anyKey() const noexcept { return maxLevel > 0; }
    int groupSize (int g) const noexcept { return groupStart[(std::size_t) g + 1] - groupStart[(std::size_t) g]; }
};

// stripSource and busSource are the sources the session asks for (kNone, or
// anything else, which resolve checks); frozen marks the strips playing a
// print. Any thread.
void resolve (const int* stripSource, const bool* frozen, const int* busSource,
              Routing& out) noexcept;

// The tracks whose key can be heard: it reaches a strip or a bus in the mix
// through compressors that are on. inMix[t]: track t's strip is in the mix or
// is printed. stripCompOn: the compressor is on. busCompHeard: it is on, and
// its bus is in the mix. Any thread.
std::array<bool, kTracks> keysHeard (const Routing& routing, const bool* inMix,
                                     const bool* stripCompOn, const bool* busCompHeard) noexcept;

// The delays one strip carries for the keys, for a strips' compressor stage
// whose plug-in has `latency`. A strip's key is taken after its compressor,
// which delays it by that latency, so the strip a key reaches waits that much
// longer before its own compressor (pre, level latencies, in the strip's
// delay compensation ahead of its EQ), and every strip plays maxLevel
// latencies later in all. A strip that is keyed or keys another carries the
// rest after its compressor (post), where its key is taken; a strip with no
// key either way carries it in its compensation.
struct StripDelays
{
    int compensation = 0;   // added to the strip's delay compensation
    int pre = 0;            // the part of it that keeps the key in time
    int post = 0;           // after the key is taken, before the fader
};
StripDelays delaysFor (const Routing& routing, int track, int latency) noexcept;

// How much later every strip plays for the keys: maxLevel latencies.
int extraLatency (const Routing& routing, int latency) noexcept;

// Where one block's strips run when the engine shares them out over its DSP
// lanes (the worker pool's lanes, the audio thread's the last). A group runs
// whole on one lane, in order, so a key is always taken in the block it
// keys; a group holding a hardware insert, whose send writes device outputs
// other strips share, runs on the audio thread after the lanes are joined.
struct LanePlan
{
    // Every lane runs the tracks from fixedLaneFirstTrack(lane) to the next
    // lane's, and a group of more than one runs after the join with the held
    // ones: a test's dispatch that wakes every lane.
    bool fixed = false;
    // The lanes that run, the audio thread's included.
    int lanes = 0;
    int numBusyGroups = 0;
    std::array<int, kTracks> busyGroups {};
    std::array<bool, kTracks> groupBusy {};
    std::array<bool, kTracks> groupHeld {};
};

constexpr int fixedLaneFirstTrack (int lane, int lanes) noexcept
{
    return (kTracks * lane) / lanes;
}

// hardware[t]: track t's strip may run its hardware insert this block.
// busy[t]: its strip will run its chain (ChannelStrip::willRunChain), a hint
// that only steers the sharing; ignored when fixed. Returns the lanes to run:
// one per busy group up to laneCount, or laneCount when fixed. Audio thread.
int planLanes (const Routing& routing, const bool* hardware, const bool* busy,
               int laneCount, bool fixed, LanePlan& plan) noexcept;

template <typename Fn>
void forEachInGroup (const Routing& routing, int group, Fn&& fn)
{
    for (int i = routing.groupStart[(std::size_t) group]; i < routing.groupStart[(std::size_t) group + 1]; ++i)
        fn (routing.order[(std::size_t) i]);
}

// The tracks lane `lane` of laneCount runs, in order. The audio thread's lane,
// laneCount - 1, takes the first share and every group not busy and not held.
template <typename Fn>
void forEachInLane (const Routing& routing, const LanePlan& plan, int lane, int laneCount, Fn&& fn)
{
    if (plan.fixed)
    {
        for (int g = 0; g < routing.numGroups; ++g)
        {
            if (plan.groupHeld[(std::size_t) g]) continue;
            const int t = routing.order[(std::size_t) routing.groupStart[(std::size_t) g]];
            if (t >= fixedLaneFirstTrack (lane, laneCount) && t < fixedLaneFirstTrack (lane + 1, laneCount))
                fn (t);
        }
        return;
    }
    const bool onCaller = lane == laneCount - 1;
    const int share = onCaller ? 0 : lane + 1;
    for (int i = plan.numBusyGroups * share / plan.lanes; i < plan.numBusyGroups * (share + 1) / plan.lanes; ++i)
        forEachInGroup (routing, plan.busyGroups[(std::size_t) i], fn);
    if (onCaller)
        for (int g = 0; g < routing.numGroups; ++g)
            if (! plan.groupBusy[(std::size_t) g] && ! plan.groupHeld[(std::size_t) g])
                forEachInGroup (routing, g, fn);
}

// The held groups, in order, for the audio thread once the lanes are joined.
template <typename Fn>
void forEachHeld (const Routing& routing, const LanePlan& plan, Fn&& fn)
{
    for (int g = 0; g < routing.numGroups; ++g)
        if (plan.groupHeld[(std::size_t) g])
            forEachInGroup (routing, g, fn);
}

// Every track in order, for a block the audio thread runs alone.
template <typename Fn>
void forEachInOrder (const Routing& routing, Fn&& fn)
{
    for (int i = 0; i < kTracks; ++i)
        fn (routing.order[(std::size_t) i]);
}
} // namespace duskstudio::keyrouting
