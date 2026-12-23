#pragma once

#include "LoopTimeline.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace duskstudio
{
// How loud a track being recorded plays the take it already holds, sample by
// sample: at full level outside what the recording captures, not at all inside
// it. The take fades over kFadeSamples from the punch-in sample and comes back
// over as many from the punch-out sample. One window serves every track of a
// recording. prepare allocates; the rest is for the audio thread.
class OwnTakeWindow
{
public:
    // The length of the fades a punched region is committed with.
    static constexpr int kFadeSamples = 64;

    void prepare (int blockSize)
    {
        gains.assign ((std::size_t) std::max (1, blockSize), 0.0f);
        for (std::size_t i = 0; i < curve.size(); ++i)
            curve[i] = 0.5f - 0.5f * std::cos (3.14159265358979f * (float) i / (float) kFadeSamples);
        stop();
    }

    // The transport stands: the next recording starts on its own side of the
    // window, with nothing to fade from.
    void stop() noexcept { position = kUnset; }
    // The transport plays, so a recording that starts next takes over from a
    // take at full level.
    void play() noexcept { position = kFadeSamples; }

    // A recording's block, stretch by stretch: beginBlock, then the timeline
    // spans the block plays, in order, with the range the recording captures.
    void beginBlock() noexcept
    {
        audible = false;
        full = true;
    }
    void cover (const LoopTimelineSpan& span, std::int64_t captureStart, std::int64_t captureEnd) noexcept
    {
        forEachPartAround (span, captureStart, captureEnd,
                           [this] (const LoopTimelineSpan& part, bool captured) noexcept
        {
            run (part.bufferOffset, part.length, ! captured);
        });
    }

    const float* gain() const noexcept { return gains.data(); }
    // Some of the block's take is heard, and all of it at full level.
    bool heard() const noexcept { return audible; }
    bool whole() const noexcept { return full; }

private:
    static constexpr int kUnset = -1;

    void run (int offset, int length, bool open) noexcept
    {
        const int end = open ? kFadeSamples : 0;
        if (position == kUnset) position = end;
        auto* out = gains.data() + offset;
        int i = 0;
        for (; i < length && position != end; ++i)
        {
            position += open ? 1 : -1;
            out[i] = curve[(std::size_t) position];
        }
        std::fill (out + i, out + length, curve[(std::size_t) end]);
        audible = audible || open || i > 0;
        full = full && open && i == 0;
    }

    std::vector<float> gains;
    std::array<float, kFadeSamples + 1> curve {};
    int position = kUnset;
    bool audible = false;
    bool full = true;
};
} // namespace duskstudio
