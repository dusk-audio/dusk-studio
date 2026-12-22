#include "TapeReturn.h"
#include "../foundation/VectorOps.h"

#include <algorithm>
#include <cmath>

namespace duskstudio
{
namespace
{
constexpr double kFadeSeconds = 0.020;

bool isSilent (const float* samples, int numSamples) noexcept
{
    const auto range = dusk::audio::findSignedMinMax (samples, numSamples);
    return range.min >= 0.0f && range.max <= 0.0f;
}

bool isSilent (const TapeReturn::Block& block, int numSamples) noexcept
{
    return block.left == nullptr
        || (isSilent (block.left, numSamples)
            && (block.right == nullptr || isSilent (block.right, numSamples)));
}

// The stretches of a ring that `count` samples from `position` on fall into:
// fn (offset in the ring, offset in the block, length).
template <typename Fn>
void forEachStretch (std::int64_t position, std::int64_t mask, int count, Fn&& fn) noexcept
{
    for (int done = 0; done < count;)
    {
        const auto offset = (position + done) & mask;
        const int length = (int) std::min<std::int64_t> (count - done, mask + 1 - offset);
        fn ((std::size_t) offset, done, length);
        done += length;
    }
}
} // namespace

void TapeReturn::prepare (double sampleRate, int blockSize, int maxDelaySamples)
{
    const double rate = std::isfinite (sampleRate) && sampleRate > 0.0 ? sampleRate : 48000.0;
    const int block = std::max (1, blockSize);
    maxDelay = std::max (0, maxDelaySamples);
    fadeSamples = std::max (1, (int) std::lround (rate * kFadeSeconds));

    std::int64_t size = 2;
    while (size < (std::int64_t) maxDelay + block)
        size <<= 1;
    mask = size - 1;
    for (auto* ring : { &ringL, &ringR, &ringGate })
        ring->assign ((std::size_t) size, 0.0f);
    for (auto* out : { &outL, &outR })
        out->assign ((std::size_t) block, 0.0f);

    level.reset (fadeSamples);
    written = 0;
    blockSamples = 0;
    clear();
}

void TapeReturn::clear() noexcept
{
    soundUntil = soundBefore = kNever;
    for (auto& tap : taps)
    {
        tap.fadeLeft = 0;
        tap.from = tap.readTo = written;
    }
    fresh = true;
}

bool TapeReturn::reaches (const Tap& tap, std::int64_t soundEnd, std::int64_t at) noexcept
{
    return soundEnd > tap.from
        && soundEnd >= at - (tap.fadeLeft > 0 ? std::max (tap.delay, tap.next) : tap.delay);
}

bool TapeReturn::sounding() const noexcept
{
    return reaches (taps[Mix], soundUntil, written - blockSamples);
}

bool TapeReturn::drained() const noexcept
{
    return ! reaches (taps[Mix], soundBefore, written - blockSamples);
}

bool TapeReturn::wouldSound (const Block& block, int numSamples) const noexcept
{
    return reaches (taps[Mix], soundUntil, written) || ! isSilent (block, numSamples);
}

bool TapeReturn::chainShut (int chainDelay) const noexcept
{
    return gateNow <= 0.0f && gateSteadyFrom <= written - blockSamples - std::clamp (chainDelay, 0, maxDelay);
}

bool TapeReturn::wouldShut (const Block& block) const noexcept
{
    return block.chainGate == nullptr && block.chainLevel <= 0.0f
        && (fresh || (gateNow <= 0.0f && gateSteadyFrom <= written - maxDelay));
}

bool TapeReturn::push (const Block& block, int numSamples) noexcept
{
    if (fresh)
    {
        fresh = false;
        level.setCurrentAndTargetValue (block.chainLevel);
        const float open = block.chainGate != nullptr ? block.chainGate[0] : 0.0f;
        gateBefore = gateNow = open + (1.0f - open) * block.chainLevel;
        gateFrom = written;
        gateSteadyFrom = kNever;
        shutUntil = gateNow < 1.0f ? written : kNever;
    }
    else if (block.chainChanged)
        level.setCurrentAndTargetValue (block.chainLevel);
    else if (block.chainGate == nullptr
             && (level.getCurrentValue() < gateNow || level.getCurrentValue() > gateNow))
        level.setCurrentAndTargetValue (gateNow);   // a gate held it open until now
    level.setTargetValue (block.chainLevel);

    const bool silent = isSilent (block, numSamples);
    if (silent && ! reaches (taps[Mix], soundUntil, written)
        && block.chainGate == nullptr && gateNow >= 1.0f && level.getTargetValue() >= 1.0f
        && shutUntil <= written - maxDelay)
    {
        blockSamples = 0;
        return false;
    }

    blockSamples = numSamples;
    const float* right = block.right != nullptr ? block.right : block.left;
    forEachStretch (written, mask, numSamples, [&] (std::size_t offset, int from, int length) noexcept
    {
        if (silent)
        {
            dusk::audio::vecClear (ringL.data() + offset, length);
            dusk::audio::vecClear (ringR.data() + offset, length);
            return;
        }
        dusk::audio::vecCopy (ringL.data() + offset, block.left + from, length);
        dusk::audio::vecCopy (ringR.data() + offset, right + from, length);
    });
    pushGate (block, numSamples);

    soundBefore = soundUntil;
    written += numSamples;
    if (! silent) soundUntil = written;
    return true;
}

void TapeReturn::pushGate (const Block& block, int numSamples) noexcept
{
    if (block.chainGate == nullptr && ! level.isSmoothing())
    {
        const float value = level.getCurrentValue();
        forEachStretch (written, mask, numSamples, [&] (std::size_t offset, int, int length) noexcept
        {
            std::fill_n (ringGate.data() + offset, length, value);
        });
        if (value < gateNow || value > gateNow) gateSteadyFrom = written;
        if (value < 1.0f) shutUntil = written + numSamples;
        gateNow = value;
        return;
    }
    for (int i = 0; i < numSamples; ++i)
    {
        const float open = block.chainGate != nullptr ? block.chainGate[i] : 0.0f;
        const float value = open + (1.0f - open) * level.getNextValue();
        ringGate[(std::size_t) ((written + i) & mask)] = value;
        if (value < gateNow || value > gateNow) gateSteadyFrom = written + i;
        if (value < 1.0f) shutUntil = written + i + 1;
        gateNow = value;
    }
}

TapeReturn::Output TapeReturn::mix (const float* chainL, const float* chainR,
                                    int chainDelay, int returnDelay) noexcept
{
    const auto gateStart = written - blockSamples - std::clamp (chainDelay, 0, maxDelay);
    if (chainL == nullptr || (gateNow <= 0.0f && gateSteadyFrom <= gateStart))
    {
        dusk::audio::vecClear (outL.data(), blockSamples);
        dusk::audio::vecClear (outR.data(), blockSamples);
    }
    else if (gateSteadyFrom > gateStart)
    {
        for (int i = 0; i < blockSamples; ++i)
        {
            const auto position = gateStart + i;
            const float gate = position < gateFrom ? gateBefore : ringGate[(std::size_t) (position & mask)];
            outL[(std::size_t) i] = chainL[i] * gate;
            outR[(std::size_t) i] = chainR[i] * gate;
        }
    }
    else if (gateNow >= 1.0f)
    {
        if (! sounding())
            return { chainL, chainR };
        dusk::audio::vecCopy (outL.data(), chainL, blockSamples);
        dusk::audio::vecCopy (outR.data(), chainR, blockSamples);
    }
    else
    {
        for (int i = 0; i < blockSamples; ++i)
        {
            outL[(std::size_t) i] = chainL[i] * gateNow;
            outR[(std::size_t) i] = chainR[i] * gateNow;
        }
    }
    addTo (Mix, outL.data(), outR.data(), returnDelay);
    return { outL.data(), outR.data() };
}

void TapeReturn::addTo (Reader reader, float* left, float* right, int returnDelay) noexcept
{
    auto& tap = taps[reader];
    const auto blockStart = written - blockSamples;
    const int wanted = std::clamp (returnDelay, 0, maxDelay);
    const bool resumes = tap.readTo != blockStart;
    tap.readTo = written;
    if (resumes || ! reaches (tap, soundBefore, blockStart))
    {
        // A jump breaks nothing off while the tap is silent. What it played at
        // a shorter delay must not come round again at this one.
        tap.from = resumes && ! drained() ? taps[Mix].from : blockStart;
        tap.delay = wanted;
        tap.fadeLeft = 0;
    }
    else if (tap.fadeLeft == 0 && wanted != tap.delay)
    {
        tap.next = wanted;
        tap.fadeLeft = fadeSamples;
    }

    int done = 0;
    if (tap.fadeLeft > 0)
    {
        const auto held = [&] (const std::vector<float>& ring, std::int64_t position) noexcept
        {
            return position < tap.from ? 0.0f : ring[(std::size_t) (position & mask)];
        };
        done = std::min (blockSamples, tap.fadeLeft);
        for (int i = 0; i < done; ++i)
        {
            const float in = (float) (fadeSamples - tap.fadeLeft + i + 1) / (float) fadeSamples;
            const auto before = blockStart + i - tap.delay;
            const auto after  = blockStart + i - tap.next;
            left[i]  += (1.0f - in) * held (ringL, before) + in * held (ringL, after);
            right[i] += (1.0f - in) * held (ringR, before) + in * held (ringR, after);
        }
        tap.fadeLeft -= done;
        if (tap.fadeLeft == 0) tap.delay = tap.next;
    }

    // A fade that goes on into the next block has used this one up, so the
    // samples past `done` all read the one delay.
    done += (int) std::clamp<std::int64_t> (tap.from - (blockStart + done - tap.delay), 0, blockSamples - done);
    forEachStretch (blockStart + done - tap.delay, mask, blockSamples - done,
                    [&] (std::size_t offset, int from, int length) noexcept
    {
        dusk::audio::vecAdd (left + done + from, ringL.data() + offset, length);
        dusk::audio::vecAdd (right + done + from, ringR.data() + offset, length);
    });
}
} // namespace duskstudio
