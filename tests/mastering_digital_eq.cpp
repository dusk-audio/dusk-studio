// Unit tests for MasteringDigitalEq — verifies that the shared coefficient
// math (computeCoeffs / magnitudeDb) is what the audio path actually applies,
// so the UI curve and the DSP can never disagree, and that the allocation-free
// in-place rebuild produces the expected RBJ shelf/bell response.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/MasteringDigitalEq.h"

#include <dsp/DuskFilters.hpp>
#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

using duskstudio::MasteringDigitalEq;
using Catch::Matchers::WithinAbs;

namespace
{
constexpr double kSr = 48000.0;

// RMS of a buffer's tail (after the filter has reached steady state).
float tailRms (const std::vector<float>& x, int fromIndex)
{
    double acc = 0.0;
    int n = 0;
    for (int i = fromIndex; i < (int) x.size(); ++i)
    {
        const double v = (double) x[(size_t) i];
        acc += v * v; ++n;
    }
    return n > 0 ? (float) std::sqrt (acc / n) : 0.0f;
}
} // namespace

TEST_CASE ("duskaudio::Biquad matches juce::dsp::IIR::Filter", "[mastering][eq]")
{
    // The filter swap is null-exact: for identical coefficients, the donor
    // Biquad reproduces juce::dsp::IIR::Filter sample-for-sample. So the only
    // audible change from the migration is the oversampler, not the bands.
    for (int band : { 0, 2, 4 })
    {
        const auto taps = MasteringDigitalEq::computeCoeffs (band, 192000.0, 3000.0f, 1.2f, 6.0f);
        const duskaudio::BiquadCoeffs c {
            static_cast<float> (taps.b0), static_cast<float> (taps.b1), static_cast<float> (taps.b2),
            static_cast<float> (taps.a1), static_cast<float> (taps.a2)
        };

        duskaudio::Biquad dusk;
        dusk.setCoeffs ({ c.b0, c.b1, c.b2, c.a1, c.a2 });

        juce::dsp::IIR::Filter<float> j;
        j.coefficients = new juce::dsp::IIR::Coefficients<float> (c.b0, c.b1, c.b2, 1.0f, c.a1, c.a2);
        j.reset();

        std::mt19937 rng ((unsigned) (0x5EED + band));
        std::uniform_real_distribution<float> dist (-1.0f, 1.0f);
        for (int i = 0; i < 4096; ++i)
        {
            const float x = dist (rng);
            REQUIRE (dusk.process (x) == j.processSample (x));
        }
    }
}

TEST_CASE ("MasteringDigitalEq magnitudeDb matches expected RBJ response", "[mastering][eq]")
{
    SECTION ("peak band hits its gain at centre, unity far away")
    {
        // Band 2 is a peaking bell. +6 dB at fc.
        const float atCentre = MasteringDigitalEq::magnitudeDb (2, kSr, 1000.0f, 1.0f, 6.0f, 1000.0);
        REQUIRE_THAT (atCentre, WithinAbs (6.0f, 0.15f));

        const float wayBelow = MasteringDigitalEq::magnitudeDb (2, kSr, 1000.0f, 1.0f, 6.0f, 40.0);
        const float wayAbove = MasteringDigitalEq::magnitudeDb (2, kSr, 1000.0f, 1.0f, 6.0f, 18000.0);
        REQUIRE_THAT (wayBelow, WithinAbs (0.0f, 0.5f));
        REQUIRE_THAT (wayAbove, WithinAbs (0.0f, 0.5f));
    }

    SECTION ("unity gain is exactly flat")
    {
        for (double f : { 50.0, 500.0, 5000.0, 19000.0 })
            REQUIRE_THAT (MasteringDigitalEq::magnitudeDb (2, kSr, 1000.0f, 1.0f, 0.0f, f),
                          WithinAbs (0.0f, 1.0e-4f));   // float magnitudeDb: near-flat, not bit-exact
    }

    SECTION ("low shelf boosts the low end, leaves the top alone")
    {
        const float low  = MasteringDigitalEq::magnitudeDb (0, kSr, 100.0f, 0.7f, 6.0f, 30.0);
        const float high = MasteringDigitalEq::magnitudeDb (0, kSr, 100.0f, 0.7f, 6.0f, 12000.0);
        REQUIRE_THAT (low,  WithinAbs (6.0f, 0.6f));
        REQUIRE_THAT (high, WithinAbs (0.0f, 0.3f));
    }

    SECTION ("high shelf boosts the top, leaves the bottom alone")
    {
        const float low  = MasteringDigitalEq::magnitudeDb (4, kSr, 10000.0f, 0.7f, 6.0f, 100.0);
        const float high = MasteringDigitalEq::magnitudeDb (4, kSr, 10000.0f, 0.7f, 6.0f, 20000.0);
        REQUIRE_THAT (low,  WithinAbs (0.0f, 0.3f));
        REQUIRE_THAT (high, WithinAbs (6.0f, 0.8f));   // wider tol: HF shelf cramps near Nyquist
    }
}

TEST_CASE ("MasteringDigitalEq processInPlace applies the shared response", "[mastering][eq]")
{
    MasteringDigitalEq eq;
    eq.prepare (kSr, 512);
    eq.setEnabled (true);
    eq.setBandFreq   (2, 1000.0f);
    eq.setBandQ      (2, 1.0f);
    eq.setBandGainDb (2, 6.0f);

    const int total = 48000;            // 1 s
    const float w = juce::MathConstants<float>::twoPi * 1000.0f / (float) kSr;
    std::vector<float> in ((size_t) total), L ((size_t) total), R ((size_t) total);
    for (int i = 0; i < total; ++i)
    {
        in[(size_t) i] = std::sin (w * (float) i);
        L[(size_t) i]  = in[(size_t) i];
        R[(size_t) i]  = in[(size_t) i];
    }

    for (int i = 0; i < total; i += 512)
    {
        const int n = std::min (512, total - i);
        eq.processInPlace (&L[(size_t) i], &R[(size_t) i], n);
    }

    // Measure over the settled tail. |H(fc)| for +6 dB = 10^(6/20) ≈ 1.995.
    const int from = total / 2;
    const float gainL = tailRms (L, from) / tailRms (in, from);
    const float gainR = tailRms (R, from) / tailRms (in, from);
    REQUIRE_THAT (gainL, WithinAbs (1.995f, 0.05f));
    REQUIRE_THAT (gainR, WithinAbs (1.995f, 0.05f));

    // The DSP gain must agree with the magnitude the UI would plot.
    const float curveDb = MasteringDigitalEq::magnitudeDb (2, kSr, 1000.0f, 1.0f, 6.0f, 1000.0);
    const float dspDb   = juce::Decibels::gainToDecibels (gainL);
    REQUIRE_THAT (dspDb, WithinAbs (curveDb, 0.2f));
}

TEST_CASE ("MasteringDigitalEq keeps a 22 Hz shelf stable at high sample rates", "[mastering][eq]")
{
    static constexpr int kBlock = 256;
    static constexpr double kOmega = 6.283185307179586 * 22.0;
    for (const int rate : { 48000, 96000, 192000 })
    {
        CAPTURE (rate);
        MasteringDigitalEq eq;
        eq.prepare (rate, kBlock);
        eq.setEnabled (true);
        eq.setBandFreq (0, 22.0f);
        eq.setBandGainDb (0, 3.0f);
        eq.setBandQ (0, 0.7f);
        const auto total = static_cast<std::size_t> (2 * rate);
        std::vector<float> input (total);
        for (std::size_t i = 0; i < total; ++i)
            input[i] = 0.1f * static_cast<float> (std::sin (kOmega * static_cast<double> (i) / rate));
        auto l = input;
        auto r = input;
        for (int i = 0; i < 2 * rate; i += kBlock)
            eq.processInPlace (&l[static_cast<std::size_t> (i)], &r[static_cast<std::size_t> (i)],
                               std::min (kBlock, 2 * rate - i));
        for (const auto* channel : { &l, &r })
        {
            CHECK (std::all_of (channel->begin(), channel->end(), [] (float s) { return std::isfinite (s); }));
            const float gain = tailRms (*channel, rate) / tailRms (input, rate);
            CHECK_THAT (20.0f * std::log10 (gain), WithinAbs (1.5f, 0.04f));
        }
    }
    for (const double rate : { 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 })
        for (const int band : { 0, 2, 4 })
            for (const float freq : { 20.0f, 50.0f, 1000.0f, 10000.0f, 20000.0f })
                for (const float q : { 0.3f, 0.7f, 6.0f })
                    for (const float gain : { -12.0f, -0.05f, 0.05f, 12.0f })
                    {
                        CAPTURE (rate, band, freq, q, gain);
                        const auto taps = MasteringDigitalEq::computeCoeffs (
                            band, rate * MasteringDigitalEq::kOversample, freq, q, gain);
                        // Jury stability conditions for 1 + a1*z^-1 + a2*z^-2.
                        CHECK (1.0 + taps.a1 + taps.a2 > 0.0);
                        CHECK (1.0 - taps.a1 + taps.a2 > 0.0);
                        CHECK (std::abs (taps.a2) < 1.0);
                    }
}

TEST_CASE ("MasteringDigitalEq oversampling de-crams an HF bell", "[mastering][eq]")
{
    // Near Nyquist an RBJ peak craps: the bilinear transform warps the upper
    // skirt so the band shape deviates from its analog prototype. The audio
    // path runs the biquads oversampled (kOversample), pushing Nyquist out of
    // band so the shape tracks the analog. Ground truth = the same filter
    // heavily oversampled (16x), where it has converged to its analog shape.
    // Measure off-centre, where the bandwidth distortion shows (the centre gain
    // is exact at any rate).
    const float fc = 15000.0f, Q = 2.0f, gain = 6.0f, at = 19000.0;
    const float truth = MasteringDigitalEq::magnitudeDb (2, 44100.0 * 16, fc, Q, gain, at);
    const float base  = MasteringDigitalEq::magnitudeDb (2, 44100.0,      fc, Q, gain, at);
    const float os    = MasteringDigitalEq::magnitudeDb (2, 44100.0 * MasteringDigitalEq::kOversample,
                                                         fc, Q, gain, at);
    INFO ("19 kHz (bell @15k): analog=" << truth << "  base=" << base << "  os=" << os);
    REQUIRE (std::abs (os - truth) < std::abs (base - truth));   // oversampled is closer to analog
    REQUIRE (std::abs (os - truth) < 0.5f);                      // and close in absolute terms
}

TEST_CASE ("MasteringDigitalEq per-block param re-push is inert", "[mastering][eq]")
{
    // The chain re-pushes every band's params on every audio block. With
    // dirty-on-change, an unchanged push must not rebuild coefficients or
    // perturb the output: an EQ whose params are set once must produce output
    // bit-identical to one re-pushed the same values every block.
    MasteringDigitalEq once, every;
    for (auto* eq : { &once, &every })
    {
        eq->prepare (kSr, 256);
        eq->setEnabled (true);
        eq->setBandFreq (1, 250.0f);
        eq->setBandQ (1, 1.0f);
        eq->setBandGainDb (1, -4.0f);
    }

    const float w = juce::MathConstants<float>::twoPi * 250.0f / (float) kSr;
    bool identical = true;
    for (int blk = 0; blk < 60; ++blk)
    {
        std::vector<float> la (256), ra (256), lb (256), rb (256);
        for (int i = 0; i < 256; ++i)
        {
            const float s = std::sin (w * (float) (blk * 256 + i));
            la[(size_t) i] = lb[(size_t) i] = s;
            ra[(size_t) i] = rb[(size_t) i] = s;
        }
        once.processInPlace (la.data(), ra.data(), 256);

        every.setBandFreq (1, 250.0f);   // same values, every block
        every.setBandQ (1, 1.0f);
        every.setBandGainDb (1, -4.0f);
        every.processInPlace (lb.data(), rb.data(), 256);

        for (int i = 0; i < 256; ++i)
            if (! juce::exactlyEqual (la[(size_t) i], lb[(size_t) i])
                || ! juce::exactlyEqual (ra[(size_t) i], rb[(size_t) i]))
            { identical = false; break; }
        if (! identical) break;
    }
    REQUIRE (identical);
}

TEST_CASE ("MasteringDigitalEq bounds an absurd band gain", "[mastering][eq]")
{
    // computeCoeffs falls back to passthrough only when the taps actually
    // overflow. A gain that merely dwarfs the editor's range (a hand-edited
    // 300 dB) stays finite all the way to the filter and multiplies the mix by
    // billions. The rebuild's clamp keeps the band a filter instead.
    MasteringDigitalEq eq;
    eq.prepare (kSr, 256);
    eq.setEnabled (true);
    eq.setBandFreq (2, 1000.0f);
    eq.setBandQ (2, 1.0f);
    eq.setBandGainDb (2, 300.0f);

    const float w = juce::MathConstants<float>::twoPi * 1000.0f / (float) kSr;
    float peak = 0.0f;
    bool finite = true;
    for (int blk = 0; blk < 16; ++blk)
    {
        std::vector<float> l (256), r (256);
        for (int i = 0; i < 256; ++i)
            l[(size_t) i] = r[(size_t) i] = 0.25f * std::sin (w * (float) (blk * 256 + i));
        eq.processInPlace (l.data(), r.data(), 256);

        for (int i = 0; i < 256; ++i)
        {
            finite = finite && std::isfinite (l[(size_t) i]) && std::isfinite (r[(size_t) i]);
            peak = std::max (peak, std::max (std::abs (l[(size_t) i]), std::abs (r[(size_t) i])));
        }
    }
    REQUIRE (finite);
    // +24 dB on a 0.25 input settles near 4; unclamped it reaches ~2e9.
    REQUIRE (peak < 100.0f);
}
