#include <catch2/catch_test_macros.hpp>

#include "../src/dsp/MasterBus.h"
#include "../src/session/Session.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

using duskstudio::MasterBus;
using duskstudio::MasterBusParams;

namespace
{
constexpr double kSampleRate = 48000.0;
constexpr int    kBlock      = 256;
constexpr int    kBlocks     = 8;

struct Arrival
{
    int   index = -1;
    float value = 0.0f;
};

// Feeds a single unit impulse at index 0 and reports where the output first
// leaves silence.
Arrival impulseArrival (MasterBus& master)
{
    std::vector<float> l ((size_t) kBlock, 0.0f);
    std::vector<float> r ((size_t) kBlock, 0.0f);
    for (int b = 0; b < kBlocks; ++b)
    {
        std::fill (l.begin(), l.end(), 0.0f);
        std::fill (r.begin(), r.end(), 0.0f);
        if (b == 0) l[0] = r[0] = 1.0f;
        master.processInPlace (l.data(), r.data(), kBlock);
        for (int i = 0; i < kBlock; ++i)
            if (std::abs (l[(size_t) i]) > 1.0e-6f)
                return { b * kBlock + i, l[(size_t) i] };
    }
    return {};
}

// Feeds a single unit impulse at index 0 and reports where the output peaks.
int impulsePeak (MasterBus& master)
{
    std::vector<float> l ((size_t) kBlock, 0.0f);
    std::vector<float> r ((size_t) kBlock, 0.0f);
    int at = -1;
    float peak = 0.0f;
    for (int b = 0; b < kBlocks; ++b)
    {
        std::fill (l.begin(), l.end(), 0.0f);
        std::fill (r.begin(), r.end(), 0.0f);
        if (b == 0) l[0] = r[0] = 1.0f;
        master.processInPlace (l.data(), r.data(), kBlock);
        for (int i = 0; i < kBlock; ++i)
            if (std::abs (l[(size_t) i]) > peak)
            {
                peak = std::abs (l[(size_t) i]);
                at = b * kBlock + i;
            }
    }
    return at;
}

void quietTape (MasterBusParams& params)
{
    params.tape.autoCal.store (false);
    params.tape.autoComp.store (false);
    params.tape.noiseAmount.store (0.0f);
    params.tape.wow.store (0.0f);
    params.tape.flutter.store (0.0f);
}
}

TEST_CASE ("the master tape's output arrives where its reported latency says", "[master][tape][latency]")
{
    MasterBusParams params;
    quietTape (params);

    MasterBus master;
    master.bind (params);
    master.prepare (kSampleRate, kBlock, 1);

    const int reported = master.getTapeLatencySamples();
    REQUIRE (reported > 0);
    // The program EQ is out, and holds its own delay ahead of the tape.
    const int ahead = master.getOversamplingLatencySamples();

    SECTION ("disengaged, the master still holds the compensation")
    {
        params.tapeEnabled.store (false);
        const auto arrival = impulseArrival (master);
        REQUIRE (arrival.index == ahead + reported);
        REQUIRE (arrival.value == 1.0f);
    }

    SECTION ("a passthrough path does not arrive early")
    {
        // Thru hands back the input delayed by the plug-in's latency, so the
        // mix does not jump forward by the compensation the bounce trim
        // removes. Silence first, past the plug-in's own morph to Thru.
        params.tapeEnabled.store (true);
        params.tape.signalPath.store (3);
        REQUIRE (master.getTapeLatencySamples() == reported);
        std::vector<float> l ((size_t) kBlock, 0.0f), r ((size_t) kBlock, 0.0f);
        for (int b = 0; b < 40; ++b)
            master.processInPlace (l.data(), r.data(), kBlock);
        const auto arrival = impulseArrival (master);
        REQUIRE (arrival.index == ahead + reported);
        REQUIRE (arrival.value == 1.0f);
    }

    SECTION ("a processing path peaks where the latency says")
    {
        // The tape smears an impulse, and its anti-aliasing filters ring for
        // about 20 samples ahead of their centre, so the leading edge is early
        // by design. The peak is what delay compensation lines up.
        params.tapeEnabled.store (true);
        params.tape.signalPath.store (0);
        REQUIRE (impulsePeak (master) == ahead + reported);
    }
}

TEST_CASE ("the master tape comes back on Thru with the input, not what it held", "[master][tape][latency]")
{
    // The tape is not run while it is out, so when it comes back its delay
    // still holds the programme from before it went out. On Thru its output
    // is otherwise the delayed dry itself, so every sample, through the fade
    // out, the time out and the fade back in, is the input at the latency.
    MasterBusParams params;
    quietTape (params);
    params.tape.signalPath.store (3);
    params.tapeEnabled.store (true);

    MasterBus master;
    master.bind (params);
    master.prepare (kSampleRate, kBlock, 1);
    const int latency = master.getOversamplingLatencySamples() + master.getTapeLatencySamples();
    REQUIRE (latency > 0);

    static constexpr int kOnBlocks = 40, kOffBlocks = 20, kBackBlocks = 20;
    static constexpr int kTotal = (kOnBlocks + kOffBlocks + kBackBlocks) * kBlock;
    std::vector<float> in ((size_t) kTotal), out ((size_t) kTotal);
    std::uint32_t seed = 0x9e3779b9u;
    for (auto& x : in)
    {
        seed = seed * 1664525u + 1013904223u;
        x = 0.5f * ((float) (seed >> 8) / 8388608.0f - 1.0f);
    }

    std::vector<float> l ((size_t) kBlock), r ((size_t) kBlock);
    for (int b = 0; b < kTotal / kBlock; ++b)
    {
        params.tapeEnabled.store (b < kOnBlocks || b >= kOnBlocks + kOffBlocks);
        const auto at = (std::ptrdiff_t) b * kBlock;
        std::copy (in.begin() + at, in.begin() + at + kBlock, l.begin());
        std::copy (l.begin(), l.end(), r.begin());
        master.processInPlace (l.data(), r.data(), kBlock);
        std::copy (l.begin(), l.end(), out.begin() + at);
    }

    for (int n = kOnBlocks * kBlock; n < kTotal; ++n)
    {
        INFO ("sample " << n << ", the tape back from sample " << (kOnBlocks + kOffBlocks) * kBlock);
        REQUIRE (std::abs (out[(size_t) n] - in[(size_t) (n - latency)]) <= 1.0e-6f);
    }
}
