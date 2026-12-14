#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "../src/dsp/MasterBus.h"

#include <core/MultiQTube.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace
{
constexpr double kTubeRates[] { 22050.0, 32000.0, 44100.0, 48000.0, 88200.0, 96000.0 };
}

TEST_CASE ("MasterBus plays the Multi-Q 2 Tube core and its delay while bypassed", "[tube][ab]")
{
    // In, out for long enough that its 20 ms fade completes and the core
    // stops, and in again: the core is reset and plays after its own delay
    // and a fade. Compared where no fade is running.
    static constexpr int kBlock = 64;
    static constexpr int kOff = 8 * kBlock;
    static constexpr int kOn = kOff + 64 * kBlock;
    static constexpr int kTotal = kOn + 64 * kBlock;

    std::vector<float> inL (kTotal), inR (kTotal);
    for (int i = 0; i < kTotal; ++i)
    {
        const auto sample = static_cast<float> (i);
        inL[static_cast<std::size_t> (i)] = 0.2f * std::sin (sample * 0.13f);
        inR[static_cast<std::size_t> (i)] = 0.1f * std::cos (sample * 0.23f);
    }

    for (const double rate : kTubeRates)
    {
        for (const int mode : { 0, 1, 2 })
        {
            CAPTURE (rate, mode);
            duskaudio::MultiQTube reference;
            reference.prepare (rate, kBlock, 2);
            reference.setOversampling (mode);
            const int latency = static_cast<int> (std::lround (reference.oversamplingDelay (mode)));
            REQUIRE (latency > 0);

            auto refParams = reference.getParameters();
            refParams.midEnabled = mode != 0;
            refParams.midIn = mode != 2;
            refParams.tubeDrive = duskstudio::MasterBus::kTubeDrive;
            refParams.lfBoostGain = 4.0f;
            refParams.outputGain = -1.5f;
            refParams.midLowFreq = 700.0f;
            refParams.midLowPeak = 3.0f;
            refParams.midDipFreq = 1500.0f;
            refParams.midDip = 4.0f;
            refParams.midHighFreq = 4000.0f;
            refParams.midHighPeak = 5.0f;
            reference.setParameters (refParams);

            duskstudio::MasterBusParams params;
            params.eqLfBoost.store (refParams.lfBoostGain);
            params.eqOutputGainDb.store (refParams.outputGain);
            params.eqMidEnabled.store (refParams.midEnabled);
            params.eqMidIn.store (refParams.midIn);
            params.eqMidLowFreq.store (refParams.midLowFreq);
            params.eqMidLowPeak.store (refParams.midLowPeak);
            params.eqMidDipFreq.store (refParams.midDipFreq);
            params.eqMidDip.store (refParams.midDip);
            params.eqMidHighFreq.store (refParams.midHighFreq);
            params.eqMidHighPeak.store (refParams.midHighPeak);
            duskstudio::MasterBus master;
            master.bind (params);
            master.prepare (rate, kBlock, 1 << mode);
            REQUIRE (master.getOversamplingLatencySamples() == latency);
            const int tapeDelay = master.getTapeLatencySamples();
            const int fade = static_cast<int> (std::floor (0.020 * rate));

            auto refL = inL;
            auto refR = inR;
            float* first[] { refL.data(), refR.data() };
            reference.process (first, 2, kOff);
            reference.reset();
            float* second[] { refL.data() + kOn, refR.data() + kOn };
            reference.process (second, 2, kTotal - kOn);

            auto outL = inL;
            auto outR = inR;
            outL.resize (static_cast<std::size_t> (kTotal + tapeDelay));
            outR.resize (outL.size());
            for (int offset = 0; offset < kTotal + tapeDelay; offset += kBlock)
            {
                params.eqEnabled.store (offset < kOff || offset >= kOn);
                master.processInPlace (outL.data() + offset, outR.data() + offset,
                                       std::min (kBlock, kTotal + tapeDelay - offset));
            }

            for (int i = 0; i < kTotal; ++i)
            {
                const bool wet = i < kOff || i >= kOn + latency + fade;
                const bool dry = i >= kOff + fade && i < kOn + latency;
                if (! wet && ! dry)
                    continue;
                CAPTURE (i);
                const auto source = static_cast<std::size_t> (dry ? i - latency : i);
                const auto output = static_cast<std::size_t> (i + tapeDelay);
                using Catch::Matchers::WithinAbs;
                REQUIRE_THAT (outL[output], WithinAbs (dry ? inL[source] : refL[source], 1.0e-6));
                REQUIRE_THAT (outR[output], WithinAbs (dry ? inR[source] : refR[source], 1.0e-6));
            }
        }
    }
}

TEST_CASE ("The master EQ reports the delay it plays at every rate and factor", "[tube][latency]")
{
    // Cross-correlate the engaged EQ's output with white noise: the lag of the
    // peak is the delay the EQ plays, which the engine's compensation and a
    // render's trim take from getOversamplingLatencySamples(). The bypassed
    // path is held to the same number by the A/B case above. The modelled
    // networks add their own phase on top, up to 0.2 samples with the
    // midrange off and 0.7 at 96 kHz with it on (its amplifier rolls off near
    // 45 kHz); that is the unit's sound, not latency, so the peak may land
    // that much late but never early.
    static constexpr int kBlock = 256;
    static constexpr int kTotal = 1 << 14;
    static constexpr int kSkip = 4096;
    static constexpr int kMaxLag = 160;

    std::vector<float> noise (kTotal);
    std::uint32_t state = 0x4d415354u;
    for (auto& sample : noise)
    {
        state = state * 1664525u + 1013904223u;
        sample = 0.1f * (static_cast<float> (state >> 8) / 8388608.0f - 1.0f);
    }

    for (const double rate : kTubeRates)
    {
        for (const int factor : { 1, 2, 4 })
        {
            for (const bool mid : { false, true })
            {
                CAPTURE (rate, factor, mid);
                duskstudio::MasterBusParams params;
                params.eqEnabled.store (true);
                params.eqMidEnabled.store (mid);
                duskstudio::MasterBus master;
                master.bind (params);
                master.prepare (rate, kBlock, factor);
                const int tapeDelay = master.getTapeLatencySamples();

                std::vector<float> outL = noise, outR = noise;
                for (int offset = 0; offset < kTotal; offset += kBlock)
                    master.processInPlace (outL.data() + offset, outR.data() + offset, kBlock);

                std::vector<double> correlation (kMaxLag + 1);
                int bestLag = 0;
                for (int lag = 0; lag <= kMaxLag; ++lag)
                {
                    double sum = 0.0;
                    for (int i = kSkip; i < kTotal; ++i)
                        sum += static_cast<double> (outL[static_cast<std::size_t> (i)])
                             * static_cast<double> (noise[static_cast<std::size_t> (i - tapeDelay - lag)]);
                    correlation[static_cast<std::size_t> (lag)] = sum;
                    if (sum > correlation[static_cast<std::size_t> (bestLag)])
                        bestLag = lag;
                }
                REQUIRE (bestLag > 0);
                REQUIRE (bestLag < kMaxLag);
                const double before = correlation[static_cast<std::size_t> (bestLag - 1)];
                const double at = correlation[static_cast<std::size_t> (bestLag)];
                const double after = correlation[static_cast<std::size_t> (bestLag + 1)];
                const double peak = bestLag + 0.5 * (before - after) / (before - 2.0 * at + after);
                CAPTURE (peak);
                const int reported = master.getOversamplingLatencySamples();
                REQUIRE (peak >= reported);
                REQUIRE (peak < reported + (mid ? 0.75 : 0.25));
            }
        }
    }

    duskstudio::MasterBus master;
    master.prepare (48000.0, kBlock, 1);
    const int atOne = master.getOversamplingLatencySamples();
    master.prepare (48000.0, kBlock, 2);
    CHECK (master.getOversamplingLatencySamples() == atOne);
    CHECK (atOne == 69);
    master.prepare (96000.0, kBlock, 1);
    CHECK (master.getOversamplingLatencySamples() == 11);
    master.prepare (96000.0, kBlock, 2);
    CHECK (master.getOversamplingLatencySamples() == 69);
}

TEST_CASE ("The master EQ plays the modelled unit at rest, at its own drive", "[tube]")
{
    // A 1 kHz sine through the master with the EQ in, every knob at 0, against
    // the same master with it out. The tape is out and plays its delayed dry,
    // so only the EQ differs between the two.
    static constexpr double kRate = 48000.0;
    static constexpr int kBlock = 512;
    static constexpr int kSettle = 96;
    static constexpr int kMeasure = 32;
    static constexpr double kTwoPi = 6.283185307179586;

    const auto render = [] (bool eqIn, float amplitude)
    {
        duskstudio::MasterBusParams params;
        params.eqEnabled.store (eqIn);
        duskstudio::MasterBus master;
        master.bind (params);
        master.prepare (kRate, kBlock, 1);
        std::vector<float> l (kBlock), r (kBlock), out;
        double phase = 0.0;
        for (int b = 0; b < kSettle + kMeasure; ++b)
        {
            for (int i = 0; i < kBlock; ++i)
            {
                l[static_cast<std::size_t> (i)] = r[static_cast<std::size_t> (i)]
                    = amplitude * static_cast<float> (std::sin (phase));
                phase += kTwoPi * 1000.0 / kRate;
            }
            master.processInPlace (l.data(), r.data(), kBlock);
            if (b >= kSettle) out.insert (out.end(), l.begin(), l.end());
        }
        return out;
    };
    const auto toneDb = [] (const std::vector<float>& v, double hz)
    {
        double re = 0.0, im = 0.0, wsum = 0.0;
        for (std::size_t i = 0; i < v.size(); ++i)
        {
            const double w = 0.5 - 0.5 * std::cos (kTwoPi * static_cast<double> (i) / static_cast<double> (v.size() - 1));
            const double a = kTwoPi * hz * static_cast<double> (i) / kRate;
            re += w * v[i] * std::cos (a);
            im -= w * v[i] * std::sin (a);
            wsum += w;
        }
        return 20.0 * std::log10 (std::max (2.0 * std::hypot (re, im) / wsum, 1.0e-15));
    };

    const double levelIn = toneDb (render (true, 0.1f), 1000.0) - toneDb (render (false, 0.1f), 1000.0);
    CAPTURE (levelIn);
    CHECK (levelIn > 0.9);
    CHECK (levelIn < 1.4);

    // The reference unit's own drive: at 0 dBFS the third harmonic leads, about
    // 70 dB down, with the second some 8 dB under it.
    const auto full = render (true, 1.0f);
    const double fundamental = toneDb (full, 1000.0);
    const double h2 = toneDb (full, 2000.0) - fundamental;
    const double h3 = toneDb (full, 3000.0) - fundamental;
    CAPTURE (h2, h3);
    CHECK (h3 > -73.0);
    CHECK (h3 < -67.0);
    CHECK (h2 < h3 - 4.0);
    CHECK (h2 > -85.0);
}

TEST_CASE ("Engaging and bypassing the master EQ crossfades at an unchanged latency", "[tube][latency]")
{
    // A steady 100 Hz tone, whose own sample-to-sample change is small next to
    // the EQ's level at rest (+1.15 dB): a hard switch between the delayed dry
    // and the EQ steps by more than the tone ever moves. Blocks of 300 samples
    // put every switch at a different point of the 480-sample cycle, and the
    // two-block bypass turns round inside the fade.
    static constexpr double kRate = 48000.0;
    static constexpr int kBlock = 300;
    static constexpr double kTwoPi = 6.283185307179586;
    struct Span { bool eqIn; int blocks; };
    static constexpr Span kSpans[] { { false, 60 }, { true, 60 }, { false, 2 }, { true, 60 }, { false, 60 }, { true, 60 } };

    for (const int factor : { 1, 4 })
    {
        CAPTURE (factor);
        duskstudio::MasterBusParams params;
        duskstudio::MasterBus master;
        master.bind (params);
        master.prepare (kRate, kBlock, factor);
        const int eqDelay = master.getOversamplingLatencySamples();
        const int delay = eqDelay + master.getTapeLatencySamples();

        std::vector<float> in, out;
        std::vector<int> spanEnd;
        std::vector<float> l (kBlock), r (kBlock);
        double phase = 0.0;
        for (const auto& span : kSpans)
        {
            params.eqEnabled.store (span.eqIn);
            for (int b = 0; b < span.blocks; ++b)
            {
                for (int i = 0; i < kBlock; ++i)
                {
                    const auto x = 0.5f * static_cast<float> (std::sin (phase));
                    phase += kTwoPi * 100.0 / kRate;
                    in.push_back (x);
                    l[static_cast<std::size_t> (i)] = r[static_cast<std::size_t> (i)] = x;
                }
                master.processInPlace (l.data(), r.data(), kBlock);
                out.insert (out.end(), l.begin(), l.end());
            }
            spanEnd.push_back (static_cast<int> (out.size()));
        }
        REQUIRE (master.getOversamplingLatencySamples() == eqDelay);

        // The largest change from one sample to the next, over [from, to).
        const auto largestStep = [&out] (int from, int to)
        {
            float largest = 0.0f;
            for (int n = std::max (1, from); n < to; ++n)
                largest = std::max (largest, std::abs (out[static_cast<std::size_t> (n)]
                                                       - out[static_cast<std::size_t> (n - 1)]));
            return largest;
        };
        static constexpr int kSettled = 20 * kBlock;
        const float settledIn = largestStep (spanEnd[1] - kSettled, spanEnd[1]);
        const float settledOut = largestStep (spanEnd[0] - kSettled, spanEnd[0]);
        CAPTURE (settledIn, settledOut);
        REQUIRE (settledIn > settledOut * 1.1f);

        const float anywhere = largestStep (delay + 1, static_cast<int> (out.size()));
        CAPTURE (anywhere);
        CHECK (anywhere <= settledIn * 1.02f);

        // Bypassed and settled, the output is the input at the same delay as
        // before the first engage.
        for (const int end : { spanEnd[0], spanEnd[4] })
            for (int n = end - kSettled; n < end; ++n)
                REQUIRE_THAT (out[static_cast<std::size_t> (n)],
                              Catch::Matchers::WithinAbs (in[static_cast<std::size_t> (n - delay)], 1.0e-6));
    }
}
