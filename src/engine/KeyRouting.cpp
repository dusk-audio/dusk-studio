#include "KeyRouting.h"

#include <algorithm>

namespace duskstudio::keyrouting
{
void resolve (const int* stripSource, const bool* frozen, const int* busSource,
              Routing& out) noexcept
{
    std::array<int, kTracks> asked {};
    for (int t = 0; t < kTracks; ++t)
    {
        const int s = stripSource[t];
        asked[(std::size_t) t] = s >= 0 && s < kTracks && s != t && ! frozen[t] ? s : kNone;
    }

    // A strip on a loop meets itself again within kTracks steps upstream; the
    // session refuses loops, so one is only ever a moment's mix of two edits.
    for (int t = 0; t < kTracks; ++t)
    {
        bool loop = false;
        int at = asked[(std::size_t) t];
        for (int step = 0; step < kTracks && at != kNone; ++step)
        {
            if (at == t) { loop = true; break; }
            at = asked[(std::size_t) at];
        }
        out.source[(std::size_t) t] = loop ? kNone : asked[(std::size_t) t];
    }

    out.keysStrip.fill (false);
    out.keysBus.fill (false);
    out.maxLevel = 0;
    std::array<int, kTracks> root {};
    for (int t = 0; t < kTracks; ++t)
    {
        int depth = 0;
        int at = t;
        while (out.source[(std::size_t) at] != kNone && depth < kTracks)
        {
            at = out.source[(std::size_t) at];
            ++depth;
        }
        out.level[(std::size_t) t] = depth;
        root[(std::size_t) t] = at;
        if (depth > out.maxLevel) out.maxLevel = depth;
        if (out.source[(std::size_t) t] != kNone)
            out.keysStrip[(std::size_t) out.source[(std::size_t) t]] = true;
    }

    for (int b = 0; b < kBuses; ++b)
    {
        const int s = busSource[b];
        out.busSource[(std::size_t) b] = s >= 0 && s < kTracks ? s : kNone;
        if (out.busSource[(std::size_t) b] != kNone)
            out.keysBus[(std::size_t) s] = true;
    }

    int n = 0;
    out.numGroups = 0;
    for (int r = 0; r < kTracks; ++r)
    {
        if (out.source[(std::size_t) r] != kNone) continue;
        out.groupStart[(std::size_t) out.numGroups++] = n;
        out.order[(std::size_t) n++] = r;
        if (! out.keysStrip[(std::size_t) r]) continue;
        for (int level = 1; level <= out.maxLevel; ++level)
            for (int t = 0; t < kTracks; ++t)
                if (root[(std::size_t) t] == r && out.level[(std::size_t) t] == level)
                    out.order[(std::size_t) n++] = t;
    }
    out.groupStart[(std::size_t) out.numGroups] = n;
}

std::array<bool, kTracks> keysHeard (const Routing& routing, const bool* inMix,
                                     const bool* stripCompOn, const bool* busCompHeard) noexcept
{
    std::array<bool, kTracks> heard {};
    for (int b = 0; b < kBuses; ++b)
        if (const int s = routing.busSource[(std::size_t) b]; s != kNone && busCompHeard[b])
            heard[(std::size_t) s] = true;
    // Each strip comes after its source, so from the end every strip a key
    // reaches is known before the key itself.
    for (int i = kTracks; --i >= 0;)
    {
        const int t = routing.order[(std::size_t) i];
        const int s = routing.source[(std::size_t) t];
        if (s != kNone && stripCompOn[t] && (inMix[t] || heard[(std::size_t) t]))
            heard[(std::size_t) s] = true;
    }
    return heard;
}

StripDelays delaysFor (const Routing& routing, int track, int latency) noexcept
{
    StripDelays d;
    if (track < 0 || track >= kTracks || latency <= 0 || routing.maxLevel == 0)
        return d;
    const int level = routing.level[(std::size_t) track];
    const int rest = (routing.maxLevel - level) * latency;
    d.pre = level * latency;
    d.compensation = d.pre;
    if (level > 0 || routing.keysStrip[(std::size_t) track])
        d.post = rest;
    else
        d.compensation += rest;
    return d;
}

int extraLatency (const Routing& routing, int latency) noexcept
{
    return latency > 0 ? routing.maxLevel * latency : 0;
}

int planLanes (const Routing& routing, const bool* hardware, const bool* busy,
               int laneCount, bool fixed, LanePlan& plan) noexcept
{
    plan.fixed = fixed;
    plan.numBusyGroups = 0;
    for (int g = 0; g < routing.numGroups; ++g)
    {
        bool held = fixed && routing.groupSize (g) > 1;
        bool anyBusy = fixed;
        forEachInGroup (routing, g, [&] (int t)
        {
            held = held || hardware[t];
            anyBusy = anyBusy || busy[t];
        });
        plan.groupHeld[(std::size_t) g] = held;
        plan.groupBusy[(std::size_t) g] = anyBusy && ! held;
        if (plan.groupBusy[(std::size_t) g] && ! fixed)
            plan.busyGroups[(std::size_t) plan.numBusyGroups++] = g;
    }
    plan.lanes = fixed ? laneCount : std::min (plan.numBusyGroups, laneCount);
    return plan.lanes;
}
} // namespace duskstudio::keyrouting
