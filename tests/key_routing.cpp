#include <catch2/catch_test_macros.hpp>

#include "engine/KeyRouting.h"

#include <algorithm>
#include <array>
#include <set>
#include <vector>

using namespace duskstudio;
using keyrouting::kNone;
using keyrouting::kTracks;
using keyrouting::kBuses;

// The engine resolves the session's compressor keys each block into the order
// its strips run in and the delays that keep each key in time.
namespace
{
struct Asked
{
    std::array<int, kTracks> strip {};
    std::array<bool, kTracks> frozen {};
    std::array<int, kBuses> bus {};

    Asked()
    {
        strip.fill (kNone);
        bus.fill (kNone);
    }

    keyrouting::Routing resolve() const
    {
        keyrouting::Routing r;
        keyrouting::resolve (strip.data(), frozen.data(), bus.data(), r);
        return r;
    }
};

std::vector<int> positions (const keyrouting::Routing& r)
{
    std::vector<int> at ((std::size_t) kTracks, -1);
    for (int i = 0; i < kTracks; ++i)
        at[(std::size_t) r.order[(std::size_t) i]] = i;
    return at;
}

int groupOf (const keyrouting::Routing& r, int track)
{
    for (int g = 0; g < r.numGroups; ++g)
        for (int i = r.groupStart[(std::size_t) g]; i < r.groupStart[(std::size_t) g + 1]; ++i)
            if (r.order[(std::size_t) i] == track) return g;
    return -1;
}
} // namespace

TEST_CASE ("Key routing: with no keys every strip runs alone in slot order and nothing is delayed",
           "[sidechain][key-routing]")
{
    const auto r = Asked().resolve();
    CHECK_FALSE (r.anyKey());
    CHECK (r.numGroups == kTracks);
    for (int t = 0; t < kTracks; ++t)
    {
        CHECK (r.order[(std::size_t) t] == t);
        CHECK (r.groupSize (t) == 1);
        const auto d = keyrouting::delaysFor (r, t, 73);
        CHECK (d.compensation == 0);
        CHECK (d.pre == 0);
        CHECK (d.post == 0);
    }
    CHECK (keyrouting::extraLatency (r, 73) == 0);
}

TEST_CASE ("Key routing: a keyed strip runs after its source, in its group, with the delays that align it",
           "[sidechain][key-routing]")
{
    static constexpr int kLatency = 73;
    Asked asked;
    asked.strip[1] = 0;     // 0 keys 1
    asked.strip[20] = 1;    // and 1 keys 20, down a chain
    asked.strip[6] = 9;     // 9 keys 6, a source after what it keys
    asked.bus[2] = 14;
    const auto r = asked.resolve();

    CHECK (r.maxLevel == 2);
    CHECK (r.level[0] == 0);
    CHECK (r.level[1] == 1);
    CHECK (r.level[20] == 2);
    CHECK (r.level[6] == 1);
    CHECK (r.keysStrip[0]);
    CHECK (r.keysStrip[1]);
    CHECK (r.keysStrip[9]);
    CHECK_FALSE (r.keysStrip[20]);
    CHECK (r.keysBus[14]);
    CHECK (r.busSource[2] == 14);

    const auto at = positions (r);
    std::set<int> seen (r.order.begin(), r.order.end());
    CHECK ((int) seen.size() == kTracks);
    CHECK (at[0] < at[1]);
    CHECK (at[1] < at[20]);
    CHECK (at[9] < at[6]);
    CHECK (groupOf (r, 0) == groupOf (r, 1));
    CHECK (groupOf (r, 1) == groupOf (r, 20));
    CHECK (groupOf (r, 9) == groupOf (r, 6));
    CHECK (groupOf (r, 0) != groupOf (r, 9));
    CHECK (r.numGroups == kTracks - 3);

    // Every strip plays two latencies later, and each key reaches its
    // compressor as the compressor's input does: a strip's key leaves its
    // compressor (pre + latency) when the strip it keys reaches its own (pre).
    CHECK (keyrouting::extraLatency (r, kLatency) == 2 * kLatency);
    for (int t = 0; t < kTracks; ++t)
    {
        CAPTURE (t);
        const auto d = keyrouting::delaysFor (r, t, kLatency);
        CHECK (d.compensation + d.post == 2 * kLatency);
        CHECK (d.pre == r.level[(std::size_t) t] * kLatency);
        if (r.source[(std::size_t) t] != kNone)
        {
            // The compressor's input waits only for its key; the rest of the
            // delay comes after it.
            const auto from = keyrouting::delaysFor (r, r.source[(std::size_t) t], kLatency);
            CHECK (from.compensation + kLatency == d.compensation);
            CHECK (d.compensation == d.pre);
        }
        else if (! r.keysStrip[(std::size_t) t])
            CHECK (d.post == 0);
    }
    // Track 6 is keyed but keys nothing, one step down the longer chain.
    CHECK (keyrouting::delaysFor (r, 6, kLatency).post == kLatency);
}

TEST_CASE ("Key routing: bad sources, frozen strips and loops key themselves", "[sidechain][key-routing]")
{
    Asked asked;
    asked.strip[0] = 0;          // itself
    asked.strip[1] = kTracks;    // past the tracks
    asked.strip[2] = -7;
    asked.strip[3] = 4;          // a frozen strip's compressor is in its print
    asked.frozen[3] = true;
    asked.strip[10] = 11;        // 10 -> 11 -> 12 -> 10
    asked.strip[11] = 12;
    asked.strip[12] = 10;
    asked.strip[13] = 12;        // hangs off the loop
    asked.strip[5] = 3;          // a frozen strip still keys
    asked.bus[0] = kTracks;
    asked.bus[1] = 3;
    const auto r = asked.resolve();
    for (int t : { 0, 1, 2, 3, 10, 11, 12 })
    {
        CAPTURE (t);
        CHECK (r.source[(std::size_t) t] == kNone);
        CHECK (r.level[(std::size_t) t] == 0);
    }
    CHECK (r.source[13] == 12);
    CHECK (r.source[5] == 3);
    CHECK (r.busSource[0] == kNone);
    CHECK (r.busSource[1] == 3);
    CHECK (r.maxLevel == 1);
    const auto at = positions (r);
    CHECK (at[12] < at[13]);
    CHECK (at[3] < at[5]);
}

TEST_CASE ("Key routing: a key is heard only through compressors that are on", "[sidechain][key-routing]")
{
    // 7 keys 2, which keys 9; 7 keys bus 1 too; 4 keys 5.
    Asked asked;
    asked.strip[2] = 7;
    asked.strip[9] = 2;
    asked.strip[5] = 4;
    asked.bus[1] = 7;
    const auto r = asked.resolve();
    std::array<bool, kTracks> inMix {}, stripOn {};
    std::array<bool, kBuses> busOn {};
    const auto heard = [&]
    {
        const auto keys = keyrouting::keysHeard (r, inMix.data(), stripOn.data(), busOn.data());
        std::set<int> tracks;
        for (int t = 0; t < kTracks; ++t)
            if (keys[(std::size_t) t]) tracks.insert (t);
        return tracks;
    };

    inMix[9] = inMix[5] = true;
    CHECK (heard().empty());
    stripOn[9] = true;
    CHECK (heard() == std::set<int> { 2 });
    stripOn[2] = true;
    CHECK (heard() == std::set<int> { 2, 7 });
    inMix[9] = false;
    CHECK (heard().empty());
    inMix[2] = true;
    CHECK (heard() == std::set<int> { 7 });
    inMix[2] = false;
    busOn[1] = true;
    CHECK (heard() == std::set<int> { 7 });
}

TEST_CASE ("Key routing: lanes run each group whole, every strip once", "[sidechain][key-routing]")
{
    Asked asked;
    asked.strip[1] = 0;
    asked.strip[2] = 1;
    asked.strip[8] = 5;
    asked.strip[17] = 23;
    const auto r = asked.resolve();

    std::array<bool, kTracks> hardware {}, busy {};
    busy.fill (true);
    busy[4] = false;
    busy[0] = busy[1] = false;     // a group with one busy member is busy
    hardware[23] = true;           // which holds its whole group to the audio thread

    for (const bool fixed : { false, true })
        for (int laneCount = 1; laneCount <= 8; ++laneCount)
        {
            CAPTURE (fixed, laneCount);
            keyrouting::LanePlan plan;
            const int lanes = keyrouting::planLanes (r, hardware.data(), busy.data(), laneCount, fixed, plan);
            CHECK (lanes == (fixed ? laneCount : std::min (laneCount, r.numGroups - 2)));
            if (! fixed && lanes < 2) continue;

            std::array<int, kTracks> ranOn {};
            ranOn.fill (-1);
            std::array<int, kTracks> step {};
            int counter = 0;
            for (int lane = 0; lane < laneCount; ++lane)
            {
                if (! fixed && lane >= lanes - 1 && lane != laneCount - 1) continue;
                keyrouting::forEachInLane (r, plan, lane, laneCount, [&] (int t)
                {
                    CHECK (ranOn[(std::size_t) t] == -1);
                    ranOn[(std::size_t) t] = lane;
                    step[(std::size_t) t] = counter++;
                });
            }
            keyrouting::forEachHeld (r, plan, [&] (int t)
            {
                CHECK (ranOn[(std::size_t) t] == -1);
                ranOn[(std::size_t) t] = laneCount;
                step[(std::size_t) t] = counter++;
            });
            for (int t = 0; t < kTracks; ++t)
            {
                CAPTURE (t);
                CHECK (ranOn[(std::size_t) t] >= 0);
                const int from = r.source[(std::size_t) t];
                if (from != kNone)
                {
                    CHECK (ranOn[(std::size_t) from] == ranOn[(std::size_t) t]);
                    CHECK (step[(std::size_t) from] < step[(std::size_t) t]);
                }
            }
            CHECK (ranOn[17] == laneCount);
            CHECK (ranOn[23] == laneCount);
            if (fixed) CHECK (ranOn[8] == laneCount);
        }
}
