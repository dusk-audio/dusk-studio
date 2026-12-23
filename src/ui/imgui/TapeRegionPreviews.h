#pragma once

#include <juce_graphics/juce_graphics.h>

#include "../NativeRasterShell.h"
#include "../../engine/audiofile/WaveformPeaks.h"
#include "../../foundation/Decibels.h"
#include "../../foundation/MessageThread.h"
#include "../../session/Session.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace duskstudio::imgui
{
class TapeRegionPreviews final : private dusk::Timer
{
    using Peaks = dusk::audio::WaveformPeaks;
    using Source = dusk::audio::WaveformSource;

public:
    struct Box
    {
        int x, y, width, height, firstColumn, fullWidth;
    };

    void beginFrame (const Session& session, double rate, std::uint32_t inkArgb)
    {
        ++frame;
        if (std::exchange (ink, inkArgb) != inkArgb)
        {
            rasters.clear();
            totalRasterBytes = 0;
        }
        const auto bpm = session.tempoBpm.load (std::memory_order_relaxed);
        const auto& points = session.tempoMap.points();
        const auto equalPoint = [] (const TempoPoint& a, const TempoPoint& b)
        {
            return a.timelineSamples == b.timelineSamples && !(std::abs (a.bpm - b.bpm) > 0.0f);
        };
        if (std::abs (bpm - lastBpm) > 0.0f || std::abs (rate - lastRate) > 0.0
            || ! std::equal (points.begin(), points.end(), lastTempo.begin(), lastTempo.end(), equalPoint))
        {
            lastBpm = bpm;
            lastRate = rate;
            lastTempo = points;
            ++clockRevision;
        }
    }

    // Reads the waveforms of every region now, so that a timeline that opens has
    // them. They wait behind what is on screen and stop at the budget.
    void readAhead (const Session& session)
    {
        for (int t = 0; t < Session::kNumTracks; ++t)
            for (const auto& region : session.track (t).regions)
            {
                auto path = region.filePath();
                if (path.empty() || aheadFull || files.size() >= kMaxFiles) continue;
                const auto [at, isNew] = files.try_emplace (path);
                if (! isNew) continue;
                at->second.ahead = true;
                pending.push_back (std::move (path));
            }
        startNextFile();
    }

    // True once for the waveforms that came in since the last call.
    bool poll()
    {
        if (! activePath)
            retryVisibleFile();
        return std::exchange (arrived, false);
    }

    void clear()
    {
        if (source)
            source->setFile ({});
        stopTimer();
        activePath.reset();
        pending.clear();
        files.clear();
        rasters.clear();
        totalPeakBytes = 0;
        totalRasterBytes = 0;
        deferredFiles = 0;
        aheadFull = false;
    }

    void audio (juce::Graphics& g, int track, int index, const AudioRegion& region, const Box& box)
    {
        if (box.width <= 0 || box.height <= 0 || region.lengthInSamples <= 0)
            return;
        const auto* file = findFile (region.filePath());
        if (file == nullptr || ! file->peaks)
        {
            if (file == nullptr || file->pending) ++unread;
            return;
        }
        const auto& peaks = *file->peaks;
        const auto gain = dusk::audio::decibelsToGain (region.gainDb);
        const auto key = std::make_tuple (box.width, box.height, box.firstColumn, box.fullWidth,
                                         region.sourceOffset, region.lengthInSamples, file->id,
                                         std::uint64_t { 0 }, gain, region.muted);
        draw (g, { track, index, false }, box, key, [&] (Tile& tile)
        {
            const dusk::audio::WaveformDetails::Window window {
                region.sourceOffset, region.lengthInSamples, box.fullWidth, box.firstColumn, box.width
            };
            const int channels = std::min (2, peaks.info().numChannels);
            const float radius = static_cast<float> (tile.height) * 0.5f;
            for (int x = 0; x < tile.width; ++x)
            {
                const auto range = window.columnRange (x, peaks.info().numFrames);
                if (! range)
                    continue;
                float low = std::numeric_limits<float>::infinity();
                float high = -low;
                for (int channel = 0; channel < channels; ++channel)
                    if (const auto peak = peaks.query (channel, range->first, range->second))
                    {
                        low = std::min (low, peak->minimum);
                        high = std::max (high, peak->maximum);
                    }
                if (low > high || std::max (std::abs (low), std::abs (high)) < 1.0e-5f)
                    continue;
                const auto yForLevel = [gain, radius] (float value)
                {
                    return radius - radius * std::clamp (value * gain, -1.0f, 1.0f);
                };
                const float top = yForLevel (high), bottom = yForLevel (low);
                const int first = std::clamp ((int) std::floor (top), 0, tile.height - 1);
                const int last = std::clamp ((int) std::ceil (bottom) - 1, first, tile.height - 1);
                for (int y = first; y <= last; ++y)
                {
                    const float coverage = std::min (bottom, static_cast<float> (y + 1))
                                         - std::max (top, static_cast<float> (y));
                    tile.set (x, y, std::clamp (coverage, 0.30f, 1.0f));
                }
            }
        });
    }

    void midi (juce::Graphics& g, int track, int index, const MidiRegion& region, const Box& box,
               const Session& session, std::uint64_t generation)
    {
        if (box.width <= 0 || box.height <= 0 || region.notes.empty()
            || region.lengthInTicks <= 0 || region.lengthInSamples <= 0)
            return;
        const auto key = std::make_tuple (box.width, box.height, box.firstColumn, box.fullWidth,
                                         region.timelineStart, region.lengthInSamples, generation,
                                         clockRevision, 0.0f, region.muted);
        draw (g, { track, index, true }, box, key, [&] (Tile& tile)
        {
            const auto start = region.timelineStart;
            const auto startTick = session.samplesToTicks (start, lastRate);
            const bool mapped = ! session.tempoMap.empty();
            const auto column = [&] (std::int64_t tick)
            {
                const auto relative = mapped ? session.ticksToSamples (startTick + tick, lastRate) - start
                                             : session.ticksToSamples (tick, lastRate);
                const auto clipped = std::clamp<std::int64_t> (relative, 0, region.lengthInSamples);
                return static_cast<int> (static_cast<double> (clipped) * box.fullWidth
                                         / static_cast<double> (region.lengthInSamples)) - box.firstColumn;
            };
            const auto eligible = [&region] (const MidiNote& note)
            {
                return note.startTick >= 0 && note.startTick < region.lengthInTicks;
            };
            int lowest = 127, highest = 0;
            for (const auto& note : region.notes)
                if (eligible (note))
                {
                    const auto pitch = std::clamp (note.noteNumber, 0, 127);
                    lowest = std::min (lowest, pitch);
                    highest = std::max (highest, pitch);
                }
            const int middle = (lowest + highest) / 2;
            lowest = std::min (lowest - 1, middle - 6);
            highest = std::max (highest + 1, middle + 6);
            const int thickness = std::max (1, tile.height / 12);
            for (const auto& note : region.notes)
            {
                if (! eligible (note))
                    continue;
                const auto length = std::clamp<std::int64_t> (note.lengthInTicks, 0,
                                                               region.lengthInTicks - note.startTick);
                const int x0 = column (note.startTick);
                const int x1 = std::max (x0 + 1, column (note.startTick + length));
                if (x1 <= 0 || x0 >= tile.width)
                    continue;
                const auto pitch = std::clamp (note.noteNumber, 0, 127);
                const int y = (highest - pitch) * (tile.height - thickness) / (highest - lowest);
                for (int row = y; row < y + thickness; ++row)
                    for (int x = std::max (0, x0); x < std::min (tile.width, x1); ++x)
                        tile.set (x, row, 1.0f);
            }
        });
    }

    // Files whose waveform is in memory, and regions painted so far while theirs
    // was still to come.
    int filesReadForScenario() const
    {
        return static_cast<int> (std::count_if (files.begin(), files.end(),
                                                [] (const auto& file) { return file.second.peaks != nullptr; }));
    }
    int paintedUnreadForScenario() const noexcept { return unread; }

private:
    struct File
    {
        std::shared_ptr<const Peaks> peaks;
        std::uint64_t used = 0, id = 0;
        std::size_t bytes = 0, deferredBytes = 0;
        bool pending = true, ahead = false;
    };

    struct Tile
    {
        Tile (int w, int h, bool muted, std::uint32_t argb)
            : width (w), height (h), ink (argb), opacity (muted ? 110.0f : 220.0f),
              pixels (static_cast<std::size_t> (w) * static_cast<std::size_t> (h) * 4u)
        {}

        void set (int x, int y, float coverage)
        {
            auto* dst = pixels.data() + (static_cast<std::size_t> (y) * static_cast<std::size_t> (width)
                                        + static_cast<std::size_t> (x)) * 4u;
            dst[0] = static_cast<unsigned char> (ink >> 16);
            dst[1] = static_cast<unsigned char> (ink >> 8);
            dst[2] = static_cast<unsigned char> (ink);
            dst[3] = static_cast<unsigned char> (opacity * coverage);
        }

        int width, height;
        std::uint32_t ink;
        float opacity;
        std::vector<unsigned char> pixels;
    };

    using Slot = std::tuple<int, int, bool>;
    using RasterKey = std::tuple<int, int, int, int, std::int64_t, std::int64_t,
                                 std::uint64_t, std::uint64_t, float, bool>;
    struct Raster
    {
        RasterKey key;
        std::shared_ptr<const shell::RasterImage> image;
        std::size_t bytes = 0;
        std::uint64_t used = 0;
    };

    static std::size_t peakBytes (const Peaks& peaks)
    {
        const auto stride = peaks.framesPerPeak();
        const auto samples = peaks.info().numFrames;
        auto bins = samples / stride + (samples % stride != 0);
        std::size_t count = 0;
        while (bins > 0)
        {
            count += static_cast<std::size_t> (bins);
            bins = bins == 1 ? 0 : (bins + 1) / 2;
        }
        return count * static_cast<std::size_t> (peaks.info().numChannels) * sizeof (Peaks::Peak);
    }

    bool onScreen (const File& file) const noexcept { return file.used + 1 >= frame; }

    void timerCallback() override
    {
        const auto snapshot = source->snapshot();
        if (snapshot.state == Source::State::Loading)
            return;

        auto& file = files.at (*activePath);
        if (snapshot.peaks)
        {
            const auto bytes = peakBytes (*snapshot.peaks);
            const bool shown = onScreen (file);
            while (shown && bytes > kPeakBudget - totalPeakBytes && evictFile (frame)) {}
            if (bytes <= kPeakBudget - totalPeakBytes)
            {
                totalPeakBytes += bytes;
                file.bytes = bytes;
                file.peaks = snapshot.peaks;
                file.id = ++fileRevision;
                arrived = arrived || shown;
            }
            else
            {
                file.deferredBytes = bytes;
                ++deferredFiles;
                aheadFull = aheadFull || ! shown;
            }
        }
        file.pending = false;
        activePath.reset();
        startNextFile();
    }

    bool evictFile (std::uint64_t visibleFrame)
    {
        auto oldest = files.end();
        for (auto it = files.begin(); it != files.end(); ++it)
            if (! it->second.pending && it->second.used < visibleFrame
                && (oldest == files.end() || it->second.used < oldest->second.used))
                oldest = it;
        if (oldest == files.end())
            return false;
        totalPeakBytes -= oldest->second.bytes;
        if (oldest->second.deferredBytes != 0)
            --deferredFiles;
        files.erase (oldest);
        return true;
    }

    void retryVisibleFile()
    {
        if (deferredFiles == 0 || lastRetryFrame == frame)
            return;
        lastRetryFrame = frame;
        auto candidate = files.end();
        for (auto at = files.begin(); at != files.end(); ++at)
            if (at->second.used == frame && at->second.deferredBytes != 0
                && (candidate == files.end() || at->second.deferredBytes < candidate->second.deferredBytes))
                candidate = at;
        if (candidate == files.end())
            return;
        auto& file = candidate->second;
        while (file.deferredBytes > kPeakBudget - totalPeakBytes && evictFile (frame)) {}
        if (file.deferredBytes <= kPeakBudget - totalPeakBytes)
        {
            file.deferredBytes = 0;
            --deferredFiles;
            file.pending = true;
            pending.push_back (candidate->first);
            startNextFile();
        }
    }

    void startNextFile()
    {
        if (activePath)
            return;
        // Scrolled away before its turn: its next showing asks again.
        pending.erase (std::remove_if (pending.begin(), pending.end(), [this] (const auto& path)
        {
            const auto at = files.find (path);
            if ((at->second.ahead && ! aheadFull) || onScreen (at->second))
                return false;
            files.erase (at);
            return true;
        }), pending.end());
        if (pending.empty())
        {
            stopTimer();
            if (source)
                source->setFile ({});
            return;
        }
        auto next = std::find_if (pending.begin(), pending.end(),
                                  [this] (const auto& path) { return onScreen (files.at (path)); });
        if (next == pending.end())
            next = pending.begin();
        if (! source)
            source = std::make_unique<Source> (Source::Use::OverviewOnly);
        activePath = std::move (*next);
        pending.erase (next);
        source->setFile (*activePath);
        startTimer (kReadPollMs);
    }

    const File* findFile (const std::filesystem::path& path)
    {
        if (path.empty())
            return nullptr;
        auto it = files.find (path);
        if (it == files.end())
        {
            if (files.size() >= kMaxFiles && ! evictFile (frame - 1))
                return nullptr;
            it = files.try_emplace (path).first;
            it->second.used = frame;
            pending.push_back (path);
            startNextFile();
        }
        it->second.used = frame;
        return &it->second;
    }

    template <typename Paint>
    void draw (juce::Graphics& g, Slot slot, const Box& box, const RasterKey& key, const Paint& paint)
    {
        const auto bytes = static_cast<std::size_t> (box.width) * static_cast<std::size_t> (box.height) * 4u;
        if (bytes > kRasterBudget)
            return;
        auto at = rasters.find (slot);
        if (at != rasters.end() && at->second.key != key)
        {
            totalRasterBytes -= at->second.bytes;
            rasters.erase (at);
            at = rasters.end();
        }
        if (at == rasters.end())
        {
            while (bytes > kRasterBudget - totalRasterBytes || rasters.size() >= 2048u)
            {
                const auto oldest = std::min_element (rasters.begin(), rasters.end(), [] (const auto& a, const auto& b)
                {
                    return a.second.used < b.second.used;
                });
                if (oldest == rasters.end() || oldest->second.used + 1 >= frame)
                    return;
                totalRasterBytes -= oldest->second.bytes;
                rasters.erase (oldest);
            }
            Tile tile (box.width, box.height, std::get<9> (key), ink);
            paint (tile);
            auto image = shell::makeRgbaRaster (tile.pixels.data(), tile.width, tile.height);
            at = rasters.emplace (slot, Raster { key, std::move (image), bytes, frame }).first;
            totalRasterBytes += bytes;
        }
        at->second.used = frame;
        shell::paintRaster (g, *at->second.image, static_cast<float> (box.x), static_cast<float> (box.y),
                            static_cast<float> (box.width), static_cast<float> (box.height));
    }

    static constexpr std::size_t kMaxFiles = 512;
    static constexpr int kReadPollMs = 5;
    // A file takes up to 1 MiB a channel, however short it is.
    static constexpr std::size_t kPeakBudget = 512u * 1024u * 1024u;
    // The pixels of a 5K window.
    static constexpr std::size_t kRasterBudget = 64u * 1024u * 1024u;
    std::map<std::filesystem::path, File> files;
    std::deque<std::filesystem::path> pending;
    std::optional<std::filesystem::path> activePath;
    std::unique_ptr<Source> source;
    std::map<Slot, Raster> rasters;
    std::vector<TempoPoint> lastTempo;
    // Starts where a file no frame has used yet counts as off screen.
    std::uint64_t frame = 2;
    std::uint64_t fileRevision = 0, clockRevision = 0, lastRetryFrame = 0;
    std::size_t totalPeakBytes = 0, totalRasterBytes = 0, deferredFiles = 0;
    double lastRate = 0.0;
    float lastBpm = 0.0f;
    std::uint32_t ink = 0;
    bool arrived = false, aheadFull = false;
    int unread = 0;
};
} // namespace duskstudio::imgui
