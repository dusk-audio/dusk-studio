#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/MasterTape.h"
#include "engine/builtin/DafPlugin.h"
#include "session/Session.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The master tape is Tape Machine 2, and the session's TapeParams are its
// parameters: every control the plug-in's editor can move must land in a field
// the session saves, and every field must reach the plug-in.

using namespace duskstudio;
using Catch::Matchers::WithinAbs;

namespace
{
int indexOf (MasterTape& tape, const char* symbol)
{
    const auto& params = tape.plugin().params();
    for (std::size_t i = 0; i < params.size(); ++i)
        if (params[i].symbol == symbol) return (int) i;
    FAIL ("no parameter with symbol " << symbol);
    return -1;
}

// A value away from the default, on the parameter's own grid.
float probeValue (const builtin::DafParamDesc& d)
{
    if (! d.enumValues.empty())
        return d.enumValues.back() != d.defaultValue ? d.enumValues.back() : d.enumValues.front();
    const float v = d.minValue + 0.37f * (d.maxValue - d.minValue);
    return d.isInteger || d.isBoolean ? std::round (v) : v;
}
} // namespace

TEST_CASE ("every Tape Machine 2 control has a home in the session", "[tape][session]")
{
    MasterTape tape;
    MasterBusParams params;

    int engageParams = 0;
    const auto& descs = tape.plugin().params();
    for (std::size_t i = 0; i < descs.size(); ++i)
    {
        const auto& d = descs[i];
        INFO ("parameter " << d.symbol);
        if (d.isOutput || d.symbol == "oversampling")
            continue;

        if (tape.isEngageParam ((int) i))
        {
            ++engageParams;
            tape.setSessionValue (params, (int) i, 1.0f);
            REQUIRE_FALSE (params.tapeEnabled.load());
            REQUIRE_THAT (tape.sessionValue (params, (int) i), WithinAbs (1.0, 1e-6));
            tape.setSessionValue (params, (int) i, 0.0f);
            REQUIRE (params.tapeEnabled.load());
            continue;
        }

        const float v = probeValue (d);
        tape.setSessionValue (params, (int) i, v);
        REQUIRE_THAT (tape.sessionValue (params, (int) i), WithinAbs (v, 1e-4));
    }
    REQUIRE (engageParams == 1);
}

TEST_CASE ("the master tape pushes the session into the plug-in", "[tape][session]")
{
    MasterTape tape;
    MasterBusParams params;

    SECTION ("the plug-in receives the session controls")
    {
        tape.prepare (48000.0, 256);

        params.tape.inputGainDb.store (5.0f);
        params.tape.headWidth.store (2);
        params.tape.reproHfDb.store (-3.0f);
        tape.pushParameters (params.tape);

        auto& plugin = tape.plugin();
        REQUIRE_THAT (plugin.getParameterValue ((std::uint32_t) indexOf (tape, "inputGain")), WithinAbs (5.0, 1e-6));
        REQUIRE_THAT (plugin.getParameterValue ((std::uint32_t) indexOf (tape, "headWidth")), WithinAbs (2.0, 1e-6));
        REQUIRE_THAT (plugin.getParameterValue ((std::uint32_t) indexOf (tape, "reproHF")),   WithinAbs (-3.0, 1e-6));
    }

    SECTION ("the record VUs read the stereo inputs after linked input trim")
    {
        static constexpr int kBlock = 480;
        static constexpr int kBlocks = 60;
        static constexpr double kSineStep = 6.283185307179586 / 48.0;
        std::vector<float> left (kBlock), right (kBlock);

        params.tapeEnabled.store (true);
        params.tape.inputGainDb.store (-12.0f);
        params.tape.outputGainDb.store (12.0f);
        params.tape.autoComp.store (true);
        params.tape.wow.store (0.0f);
        params.tape.flutter.store (0.0f);
        params.tape.crosstalk.store (false);

        for (int machine = 0; machine < 2; ++machine)
        {
            CAPTURE (machine);
            params.tape.machine.store (machine);
            tape.prepare (48000.0, kBlock);
            tape.pushParameters (params.tape);

            for (int block = 0; block < kBlocks; ++block)
            {
                for (std::size_t sample = 0; sample < left.size(); ++sample)
                {
                    left[sample] = (float) std::sin (kSineStep * (double) sample);
                    right[sample] = 0.125f * left[sample];
                }
                tape.processInPlace (left.data(), right.data(), kBlock);
            }

            const auto recordVu = builtin::tapeMachineInputVu (tape.plugin());
            const auto asVu = [] (float linear) { return 20.0 * std::log10 (linear) + 15.92; };
            REQUIRE_THAT (asVu (recordVu[0]), WithinAbs (0.0, 0.08));
            REQUIRE_THAT (asVu (recordVu[1]), WithinAbs (-18.06, 0.08));

            const auto outIndex = (std::uint32_t) indexOf (tape, "vuR");
            REQUIRE (tape.plugin().getParameterValue (outIndex) > 2.0f * recordVu[1]);
        }
    }
}

TEST_CASE ("the master tape's latency is the same on every signal path", "[tape][session]")
{
    // MasterBus sizes the dry side of its tape on/off crossfade from this one
    // figure, read once in prepare, and runs the plug-in on every path.
    static constexpr int kBlock = 256;
    MasterTape tape;
    MasterBusParams params;
    tape.prepare (48000.0, kBlock);
    REQUIRE (tape.latencySamples() == 87);

    std::vector<float> L ((size_t) kBlock, 0.0f), R ((size_t) kBlock, 0.0f);
    for (int path = 0; path <= 3; ++path)
    {
        INFO ("signal path " << path);
        params.tape.signalPath.store (path);
        for (int b = 0; b < 8; ++b)
        {
            tape.pushParameters (params.tape);
            tape.processInPlace (L.data(), R.data(), kBlock);
        }
        REQUIRE (tape.plugin().latencySamples() == tape.latencySamples());
    }

    // Prepared again with Thru kept, it reads the same figure at once.
    tape.prepare (48000.0, kBlock);
    REQUIRE (tape.latencySamples() == 87);
}

TEST_CASE ("on Thru the master tape hands back the input delayed by its latency", "[tape][session]")
{
    static constexpr int kBlock = 256;
    static constexpr int kBlocks = 120;   // 0.64 s, well past the plug-in's own morph
    MasterTape tape;
    MasterBusParams params;
    tape.prepare (48000.0, kBlock);
    const int latency = tape.latencySamples();
    REQUIRE (latency > 0);

    params.tape.signalPath.store (3);   // Thru
    std::vector<float> in ((size_t) (kBlock * kBlocks)), outL (in.size()), outR (in.size());
    std::uint32_t seed = 0x2545f491u;
    for (auto& x : in)
    {
        seed = seed * 1664525u + 1013904223u;
        x = 0.5f * ((float) (seed >> 8) / 8388608.0f - 1.0f);
    }

    std::vector<float> L ((size_t) kBlock), R ((size_t) kBlock);
    for (int b = 0; b < kBlocks; ++b)
    {
        const auto at = (std::ptrdiff_t) b * kBlock;
        std::copy (in.begin() + at, in.begin() + at + kBlock, L.begin());
        std::copy (L.begin(), L.end(), R.begin());
        tape.pushParameters (params.tape);
        tape.processInPlace (L.data(), R.data(), kBlock);
        std::copy (L.begin(), L.end(), outL.begin() + at);
        std::copy (R.begin(), R.end(), outR.begin() + at);
    }

    for (size_t n = in.size() - (size_t) (8 * kBlock); n < in.size(); ++n)
    {
        INFO ("sample " << n);
        REQUIRE_THAT (outL[n], WithinAbs (in[n - (size_t) latency], 1e-6));
        REQUIRE_THAT (outR[n], WithinAbs (in[n - (size_t) latency], 1e-6));
    }
}
