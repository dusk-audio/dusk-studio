#pragma once

#include "../console/Rect.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

// The MASTERING page without its drawing: where everything sits, what each readout
// says and which colour its cell takes, and what the source line reads. Message
// thread only, JUCE-free, so the native page and the tests share it.
namespace duskstudio::mastering
{
using console::Rect;

// Each minimum is what that module's panel needs to show all of its controls; a page
// too narrow for all four side by side shows one at a time, chosen above them.
inline constexpr int kPageInset = 12;
inline constexpr int kPanelGap = 8;
inline constexpr int kEqMin = 300, kCompMin = 400, kLimiterMin = 230, kPhaseMin = 200;
inline constexpr int kSideBySideMin = kEqMin + kCompMin + kLimiterMin + kPhaseMin + 3 * kPanelGap;

enum class Module { eq, comp, limiter, phase };
inline constexpr int kNumModules = 4;
inline constexpr std::array<const char*, kNumModules> kModuleNames {
    "Digital EQ", "Multiband compressor", "Limiter", "Phase"
};

// A control in the transport row, which is filled from both ends; one the row has
// no room left for is not shown.
struct Placed
{
    Rect bounds;
    bool shown = false;
};

struct PageLayout
{
    Rect load, loadLatest, exportMaster, source;
    Placed rewind, play, stop, clock;
    Placed target, targetCaption, resetLoudness;
    Placed integrated, shortTerm, momentary, truePeak, gainReduction;
    // The backdrop that groups the four loudness cells; empty unless TP and I show.
    Rect loudnessCluster;
    Rect waveform;
    bool compact = false;
    Rect compactPicker;
    // Indexed by Module. In compact mode each is the whole row, and only the picked
    // one shows.
    std::array<Rect, kNumModules> modules {};
};

PageLayout layoutPage (int width, int height);

// Where a control's tooltip of this size sits on a page this wide and tall: under
// the control, or over it where under would reach the modules, whose windows draw
// above the page; kept inside the page either way.
Rect tooltipBox (const PageLayout& layout, const Rect& control, int width, int height, int pageWidth,
                 int pageHeight);

// The narrowest window that shows the modules side by side, given how much wider
// the window is than the page.
constexpr int sideBySideWindowWidth (int aroundPage) noexcept
{
    return aroundPage + 2 * kPageInset + kSideBySideMin;
}

// Reference loudness targets, one row per distinct LUFS / dBTP pair; the services
// named on a row share its target. Index 0 is no target.
struct Target
{
    const char* name;
    float lufs;
    float ceilingDbTP;
};
inline constexpr std::array<Target, 4> kTargets { {
    { "Off", 0.0f, 0.0f },
    { "Spotify / YouTube / Tidal", -14.0f, -1.0f },
    { "Apple Music", -16.0f, -1.0f },
    { "Broadcast (EBU R128)", -23.0f, -1.0f },
} };
inline constexpr int kNumTargets = static_cast<int> (kTargets.size());

int clampTarget (int index) noexcept;
// The picker's entry for a target, its figures after the name.
std::string targetLabel (int index);

// The meters read at or below this when they have nothing to show.
inline constexpr float kNoReading = -99.0f;

std::string clockText (std::int64_t playhead, double sampleRate);
std::string gainReductionText (float compDb, float limiterDb);
// "M", "S" or "I" and the reading in LUFS.
std::string loudnessText (const char* prefix, float lufs);
std::string truePeakText (float dbtp);

inline constexpr std::uint32_t kCellNeutral = 0xff121214;
// The integrated cell, brighter than the others as the reading a target is about.
inline constexpr std::uint32_t kCellIntegrated = 0xff1a2228;
inline constexpr std::uint32_t kCellGreen = 0xff1a3a1a;
inline constexpr std::uint32_t kCellYellow = 0xff3a3a1a;
inline constexpr std::uint32_t kCellRed = 0xff3a1a1a;

// With a target, the integrated cell is green within 0.5 LU of it, yellow within
// 2 LU and red beyond, and the true-peak cell is green at or under the ceiling and
// red over it. Without a target, or before there is a reading, both stay neutral.
std::uint32_t integratedCellColour (int target, float lufs) noexcept;
std::uint32_t truePeakCellColour (int target, float dbtp) noexcept;

inline constexpr const char* kNoMixLoaded = "No mix loaded";
inline constexpr const char* kNoMixdown = "No mixdown.wav or bounce.wav in session dir";
inline constexpr const char* kLoadBeforeExport = "Load a mix first, then export.";

// What the source line reads. A pick that would not open is reported until the
// source changes, and so is a source the session names that the player could not
// load, which is how a reopened session shows a mix that has gone missing.
std::string sourceText (const std::string& rejectedPick, bool loaded, const std::filesystem::path& loadedFile,
                        const std::string& sessionSource);

// The waveform's plot inside its frame.
constexpr Rect waveformPlot (const Rect& waveform) noexcept { return waveform.reduced (4); }
// The source frame a press at x seeks to.
std::int64_t seekFrame (int x, const Rect& plot, std::int64_t frames) noexcept;
// Where the playhead line sits, which is also where the played colour ends.
int playheadX (const Rect& plot, std::int64_t playhead, double sampleRate, double totalSeconds) noexcept;
// Seconds between the ruler's ticks: the smallest step that keeps to ten of them.
double rulerStep (double totalSeconds) noexcept;
std::string rulerText (double seconds);
} // namespace duskstudio::mastering
