#pragma once

#include "DuskPanelWindow.h"
#include "../a11y/AccessibleTree.h"
#include "../mastering/MasteringPageModel.h"
#include "../../engine/audiofile/WaveformPeaks.h"
#include "../../foundation/MenuModel.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::imgui
{
// What the MASTERING page shows, read when the view draws and between frames.
struct MasteringPageState
{
    std::string source = mastering::kNoMixLoaded;
    bool loaded = false;
    bool playing = false;
    std::int64_t playhead = 0;
    std::int64_t length = 0;
    double sampleRate = 0.0;
    float compGrDb = 0.0f;
    float limiterGrDb = 0.0f;
    float momentary = mastering::kNoReading;
    float shortTerm = mastering::kNoReading;
    float integrated = mastering::kNoReading;
    float truePeak = mastering::kNoReading;
    int target = 0;
    int compactModule = 0;
    dusk::audio::WaveformSource::Snapshot waveform;
};

// What the page's controls ask of the page. Each is called from inside the view's
// frame, or from an accessibility request; whatever opens a window or a dialog is
// the page's to post. Points are design pixels from the page's top-left.
struct MasteringPageServices
{
    std::function<MasteringPageState()> state;
    std::function<void()> load;
    std::function<void()> loadLatest;
    // Where the format menu opens: the button's bottom-left.
    std::function<void (float x, float y)> exportMaster;
    std::function<void()> rewind;
    std::function<void()> play;
    std::function<void()> stop;
    std::function<void()> resetLoudness;
    std::function<void (std::int64_t frame)> seek;
    std::function<void (int target)> setTarget;
    std::function<void (int module)> setCompactModule;
    std::function<void (dusk::MenuModel menu, float x, float y)> showMenu;
    // Empty text hides it.
    std::function<void (const std::string& text, float x, float y)> tooltip;
    // Called inside every frame: the page keeps no key, so the host passes on to the
    // shell whatever was pressed in it (pressedShellKeys).
    std::function<void()> passKeysOn;
    // How dark a surface over the page asks it to draw itself; the page takes no
    // input while one is there.
    std::function<float()> coverDim;
};

// The MASTERING page's own controls, drawn inline in the window that fills the
// page: the header, the transport and loudness row, the waveform and the compact
// module picker. The four module panels are windows of their own over it, so it
// draws only the page's background where they sit. It never takes the keyboard.
class MasteringPageView final : public DuskPanelView
{
public:
    enum class Control
    {
        load,
        loadLatest,
        exportMaster,
        rewind,
        play,
        stop,
        resetLoudness,
        target,
        compactPicker,
        waveform
    };
    static constexpr int kNumControls = 10;

    explicit MasteringPageView (MasteringPageServices services);

    ImVec2 preferredSize() const override;
    bool wantsPlate() const override { return false; }
    bool escapeDismisses() const override { return false; }
    bool claimsShortcut (ShellShortcut) const override { return true; }
    bool marksMissingGlyphs() const override { return true; }
    GlyphTally nameGlyphsForScenario() const override { return glyphs; }
    std::optional<std::uint64_t> liveStamp() override;
    // The stamp folds in everything the page draws.
    std::chrono::milliseconds frameFloor() const override { return std::chrono::milliseconds (1000); }
    void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2 size) override;
    void focusLost() override { armed = -1; }

    // A control by its name (controlName), or "waveform" at `position` across it,
    // while the last frame showed it.
    bool controlPointForScenario (const std::string& control, ImVec2& point, float position) const override;
    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override;

    static const char* controlName (Control control) noexcept;

    // The page's controls and readouts for assistive technology, in design pixels
    // from the page's top-left, as the last frame laid them out.
    std::vector<a11y::Node> accessibleNodes() const;
    a11y::ActionResult accessibleAction (const std::string& id, a11y::Action action);

private:
    struct Columns
    {
        std::shared_ptr<const dusk::audio::WaveformPeaks> peaks;
        int width = 0;
        // Minimum and maximum, channel by channel and column by column; a column with
        // nothing to draw has its minimum above its maximum.
        std::vector<std::array<float, 2>> extents;
    };

    MasteringPageState readState() const;
    float coverDim() const;
    bool enabled (Control control) const;
    std::optional<mastering::Rect> rectFor (Control control) const;
    void activate (Control control);
    void openMenu (Control control);
    std::optional<std::string> tooltipFor (Control control) const;
    void takePointer();
    void drawButton (const DuskWidgets::Context& ctx, Control control, const char* label, std::uint32_t fill,
                     std::uint32_t text) const;
    void drawPicker (const DuskWidgets::Context& ctx, Control control, const std::string& label);
    void drawReadouts (const DuskWidgets::Context& ctx);
    void drawWaveform (const DuskWidgets::Context& ctx);
    const Columns& columnsFor (const std::shared_ptr<const dusk::audio::WaveformPeaks>& peaks, int width);
    ImVec2 toWindow (float x, float y) const;
    ImVec2 toWindow (const mastering::Rect& r, bool bottomRight) const;

    MasteringPageServices services;
    MasteringPageState state;
    mastering::PageLayout layout;
    ImVec2 origin {}, size {};
    float scale = 1.0f;
    int hovered = -1;
    int armed = -1;
    double hoverSince = 0.0;
    std::string shownTooltip;
    Columns columns;
    GlyphTally glyphs;
};
} // namespace duskstudio::imgui
