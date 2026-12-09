#include "MasteringPageModel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace duskstudio::mastering
{
namespace
{
std::string format (const char* pattern, double a, double b = 0.0)
{
    char text[96];
    std::snprintf (text, sizeof text, pattern, a, b);
    return text;
}

// One row filled from both ends; the order of the calls is the order of the row.
struct Row
{
    Rect remaining;

    Placed left (int width, int gapAfter = 0)
    {
        if (remaining.w <= 0) return {};
        Placed placed { remaining.removeFromLeft (std::min (width, remaining.w)), true };
        if (gapAfter > 0) remaining.removeFromLeft (std::min (gapAfter, remaining.w));
        return placed;
    }

    Placed right (int width, int gapBefore = 0)
    {
        if (remaining.w <= 0) return {};
        Placed placed { remaining.removeFromRight (std::min (width, remaining.w)), true };
        if (gapBefore > 0) remaining.removeFromRight (std::min (gapBefore, remaining.w));
        return placed;
    }
};
} // namespace

PageLayout layoutPage (int width, int height)
{
    PageLayout page;
    auto area = Rect { 0, 0, std::max (0, width), std::max (0, height) }.reduced (kPageInset);

    auto header = area.removeFromTop (28);
    page.load = header.removeFromLeft (110);
    header.removeFromLeft (4);
    page.loadLatest = header.removeFromLeft (180);
    header.removeFromLeft (8);
    page.exportMaster = header.removeFromLeft (150);
    header.removeFromLeft (12);
    page.source = header;
    area.removeFromTop (8);

    // Transport on the left; the loudness cluster pinned to the right edge, placed
    // right to left so it reads GR | TP M S I | Reset | Target.
    Row row { area.removeFromTop (36) };
    page.rewind = row.left (50, 4);
    page.play = row.left (70, 4);
    page.stop = row.left (70, 16);
    page.clock = row.left (140);
    page.target = row.right (240, 4);
    page.targetCaption = row.right (40, 12);
    page.resetLoudness = row.right (56, 10);
    page.integrated = row.right (122);
    page.shortTerm = row.right (96);
    page.momentary = row.right (96);
    page.truePeak = row.right (108, 12);
    page.gainReduction = row.right (205);
    if (page.truePeak.shown && page.integrated.shown)
    {
        const auto& tp = page.truePeak.bounds;
        page.loudnessCluster = { tp.x - 4, tp.y - 2, page.integrated.bounds.right() - tp.x + 8, tp.h + 4 };
    }
    area.removeFromTop (8);

    page.waveform = area.removeFromTop (90);
    area.removeFromTop (6);

    page.compact = area.w < kSideBySideMin;
    if (page.compact)
    {
        page.compactPicker = area.removeFromTop (24);
        area.removeFromTop (6);
        page.modules.fill (area);
        return page;
    }

    const int panelsWidth = std::max (0, area.w - 3 * kPanelGap);
    const int spare = std::max (0, panelsWidth - (kEqMin + kCompMin + kLimiterMin + kPhaseMin));
    const int widths[] = { kEqMin + static_cast<int> (std::round (spare * 0.32)),
                           kCompMin + static_cast<int> (std::round (spare * 0.30)),
                           kLimiterMin + static_cast<int> (std::round (spare * 0.14)) };
    for (int i = 0; i < 3; ++i)
    {
        page.modules[static_cast<std::size_t> (i)] = area.removeFromLeft (widths[i]);
        area.removeFromLeft (kPanelGap);
    }
    page.modules[static_cast<std::size_t> (Module::phase)] = area;
    return page;
}

Rect tooltipBox (const PageLayout& layout, const Rect& control, int width, int height, int pageWidth,
                 int pageHeight)
{
    static constexpr int kGap = 4;
    const auto& modules = layout.modules[0];
    const int floor = modules.isEmpty() ? pageHeight : std::min (pageHeight, modules.y);
    const int x = std::clamp (control.x, 0, std::max (0, pageWidth - width));
    int y = control.bottom() + kGap;
    if (y + height > floor && control.y - kGap - height >= 0)
        y = control.y - kGap - height;
    return { x, y, width, height };
}

int clampTarget (int index) noexcept
{
    return std::clamp (index, 0, kNumTargets - 1);
}

std::string targetLabel (int index)
{
    const int clamped = clampTarget (index);
    const auto& target = kTargets[static_cast<std::size_t> (clamped)];
    if (clamped == 0)
        return target.name;
    return target.name + format ("  (%g LUFS / %g dBTP)", target.lufs, target.ceilingDbTP);
}

std::string clockText (std::int64_t playhead, double sampleRate)
{
    const double seconds = sampleRate > 0.0 ? static_cast<double> (playhead) / sampleRate : 0.0;
    char text[32];
    std::snprintf (text, sizeof text, "%02d:%02d.%03d", static_cast<int> (seconds / 60.0),
                   static_cast<int> (seconds) % 60, static_cast<int> ((seconds - std::floor (seconds)) * 1000.0));
    return text;
}

std::string gainReductionText (float compDb, float limiterDb)
{
    return format ("Comp GR %5.1f dB    Lim GR %5.1f dB", compDb, limiterDb);
}

std::string loudnessText (const char* prefix, float lufs)
{
    return std::string (prefix) + (lufs <= kNoReading ? std::string ("   - LUFS") : " " + format ("%6.1f LUFS", lufs));
}

std::string truePeakText (float dbtp)
{
    return dbtp <= kNoReading ? std::string ("TP - dBTP") : format ("TP %5.1f dBTP", dbtp);
}

std::uint32_t integratedCellColour (int target, float lufs) noexcept
{
    const int index = clampTarget (target);
    if (index == 0 || lufs <= kNoReading)
        return kCellIntegrated;
    const float off = std::fabs (lufs - kTargets[static_cast<std::size_t> (index)].lufs);
    return off <= 0.5f ? kCellGreen : off <= 2.0f ? kCellYellow : kCellRed;
}

std::uint32_t truePeakCellColour (int target, float dbtp) noexcept
{
    const int index = clampTarget (target);
    if (index == 0 || dbtp <= kNoReading)
        return kCellNeutral;
    return dbtp <= kTargets[static_cast<std::size_t> (index)].ceilingDbTP ? kCellGreen : kCellRed;
}

std::string sourceText (const std::string& rejectedPick, bool loaded, const std::filesystem::path& loadedFile,
                        const std::string& sessionSource)
{
    if (! rejectedPick.empty())
        return "Failed to load: " + rejectedPick;
    if (loaded)
        return loadedFile.filename().u8string() + "  (" + loadedFile.parent_path().filename().u8string() + "/)";
    if (! sessionSource.empty())
        return "Failed to load: " + sessionSource;
    return kNoMixLoaded;
}

std::int64_t seekFrame (int x, const Rect& plot, std::int64_t frames) noexcept
{
    if (plot.w <= 0 || frames <= 0)
        return 0;
    const float fraction = std::clamp (static_cast<float> (x - plot.x) / static_cast<float> (plot.w), 0.0f, 1.0f);
    return static_cast<std::int64_t> (static_cast<double> (fraction) * static_cast<double> (frames));
}

int playheadX (const Rect& plot, std::int64_t playhead, double sampleRate, double totalSeconds) noexcept
{
    const double seconds = sampleRate > 0.0 ? static_cast<double> (playhead) / sampleRate : 0.0;
    const double shown = std::clamp (seconds, 0.0, std::max (0.0, totalSeconds));
    const float fraction = totalSeconds > 0.0 ? static_cast<float> (shown / totalSeconds) : 0.0f;
    return plot.x + static_cast<int> (fraction * static_cast<float> (plot.w));
}

double rulerStep (double totalSeconds) noexcept
{
    for (const double step : { 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0 })
        if (totalSeconds / step <= 10.0)
            return step;
    return 30.0;
}

std::string rulerText (double seconds)
{
    char text[16];
    std::snprintf (text, sizeof text, "%d:%02d", static_cast<int> (seconds / 60.0), static_cast<int> (seconds) % 60);
    return text;
}
} // namespace duskstudio::mastering
