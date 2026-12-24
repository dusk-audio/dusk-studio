#pragma once

#include <algorithm>
#include <vector>

// Single-channel integer delay line, bit-for-bit equivalent to JUCE
// dsp::DelayLine<float, DelayLineInterpolationTypes::None>: setDelay truncates
// to whole samples (floor), push writes at the write head and decrements it
// mod totalSize, pop reads at (readPos + delayInt) mod totalSize and decrements
// readPos the same way. totalSize = max(4, maxDelay + 2) matches JUCE so the
// index arithmetic - and therefore the delayed output - is identical. JUCE's
// DelayLine is per-instance-multichannel; Dusk only ever uses one channel per
// instance, so this drops the channel argument.
namespace dusk::audio
{
class IntDelayLine
{
public:
    void setMaximumDelayInSamples (int maxDelay) noexcept
    {
        totalSize = std::max (4, maxDelay + 2);
        buffer.assign ((size_t) totalSize, 0.0f);
        delayInt = std::min (delayInt, totalSize - 2);
        reset();
    }

    void setDelay (int newDelayInSamples) noexcept
    {
        delayInt = std::clamp (newDelayInSamples, 0, totalSize - 2);
    }

    void reset() noexcept
    {
        std::fill (buffer.begin(), buffer.end(), 0.0f);
        writePos = 0;
        readPos  = 0;
    }

    void pushSample (float sample) noexcept
    {
        buffer[(size_t) writePos] = sample;
        writePos = previous (writePos);
    }

    float popSample() noexcept
    {
        const int at = readPos + delayInt;
        const float result = buffer[(size_t) (at < totalSize ? at : at - totalSize)];
        readPos = previous (readPos);
        return result;
    }

private:
    // A comparison, because a division per sample is what a silent strip or a
    // bypassed stage would cost most.
    int previous (int pos) const noexcept { return pos > 0 ? pos - 1 : totalSize - 1; }

    std::vector<float> buffer;
    int totalSize = 4;
    int writePos  = 0;
    int readPos   = 0;
    int delayInt  = 0;
};
} // namespace dusk::audio
