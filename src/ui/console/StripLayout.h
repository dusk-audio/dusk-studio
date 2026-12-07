#pragma once

#include "Rect.h"
#include "../../session/SessionLayout.h"

#include <array>
#include <cstddef>
#include <initializer_list>

// Where every control of a channel strip, a bus strip and the master strip sits,
// in design pixels relative to the strip's own top-left. The geometry is the
// JUCE console's, so the native console draws its strips on the same pixels.
namespace duskstudio::console
{
constexpr int kEqReadoutHeight = 14;

// The face's knob and its caption above it.
struct KnobCell
{
    Rect knob, label;
};

struct ChannelLayoutInput
{
    int width = 0, height = 0;
    bool grouped = false;          // a fader group chip shows at the end of the name row
    bool mixing = false;           // the Mixing stage drops the I/O block
    bool compact = false;
    bool timelineShown = false;    // with compact: the timeline above takes the height
    bool eqControlsExpanded = false; // the user opened the EQ controls under the timeline
    bool eqGraphShown = false;
    int compactEqBand = 3;         // 0 HF, 1 HM, 2 LM, 3 LF: the band compact mode shows
    int compMode = 0;              // 0 Opto, 1 FET, 2 VCA
    bool stereo = false;           // two meter bars rather than one

    // The Opto face's PEAK REDUCTION caption wraps when its cell holds less than
    // three quarters of it on one line. Its widths in the caption font, which
    // only the drawing side can measure.
    float peakReductionWidth = 0.0f;
    float reductionWidth = 0.0f;
};

enum class EqTypeLabels { full, shortForm, letter };

struct ChannelLayout
{
    Rect groupChip, name;
    Rect ioConfig, monitor, arm, print; // empty in Mixing
    Rect insertSlot, insertBypassLed;

    // EQ. Without a header the section is one pill and the type row.
    bool eqHeaderShown = false, eqPanelShown = false, eqToggleShown = false;
    Rect eqArea, eqCompactPill, eqHeader, eqToggle;
    Rect eqTypeRow, eqDigital, eqEType, eqGType;
    EqTypeLabels eqTypeLabels = EqTypeLabels::full;
    Rect eqGraph, eqBandArea, eqFilterArea;
    // Per band, indexed as compactEqBand. A shelf band has a shape cell where a
    // bell band has its Q knob; compact mode lays out only its one band.
    std::array<Rect, 4> eqBandLabel, eqFreq, eqQ, eqGain, eqShape;
    std::array<Rect, 3> eqLegend;
    Rect hpfKnob, hpfSwitch, lpfKnob, lpfSwitch;

    // COMP. The full face, or in compact mode one pill.
    Rect compCompactPill, compArea, compHeader;
    bool narrowCaptions = false;
    KnobCell compPrimary;                 // Opto peak reduction, FET input, VCA threshold
    KnobCell optoGain;
    Rect optoLimit;
    bool peakReductionWraps = false;
    float peakReductionScale = 1.0f;      // horizontal scale of the caption font
    KnobCell fetAttack, fetRelease, fetOutput, fetRatio;
    KnobCell vcaRatio, vcaOutput;
    Rect compKey; // the sidechain badge's place, the top right corner of the face

    // Sends, or in compact mode one pill.
    Rect auxCompactPill, auxRow;
    std::array<Rect, 4> auxIndex, auxKnob, auxValue;

    Rect mute, solo, phase, autoMode;
    Rect busColumn, meterColumn, grColumn;
    std::array<Rect, 4> busAssign;
    Rect peakReadout, inputMeter, panLabel, panKnob, fader, faderValue, compMeter;

    int headerLabelX = 0; // see headerLabelX()
};

ChannelLayout layoutChannel (const ChannelLayoutInput& input);

struct BusLayoutInput
{
    int width = 0, height = 0;
    bool compact = false;
};

struct BusLayout
{
    Rect name, vu;
    Rect eqCompactPill, eqArea, eqHeader;
    KnobCell eqHpf, eqLf, eqMid, eqHf;
    Rect compCompactPill, compArea, compHeader, compKey;
    KnobCell threshold, attack, release, makeup, ratio;
    Rect mute, solo, autoMode;
    Rect peakReadout, meter, panLabel, panKnob, fader, faderValue, compMeter;

    int headerLabelX = 0; // see headerLabelX()
};

BusLayout layoutBus (const BusLayoutInput& input);

struct MasterLayoutInput
{
    int width = 0, height = 0;
    bool compact = false;
    bool tapeExpanded = true;    // the user has not folded the tape controls away
    bool hasTapeControls = true; // false in a build without Tape Machine 2
};

struct MasterLayout
{
    Rect name, mute, autoMode, monoStereo, vu;
    Rect eqCompactPill, eqArea, eqHeader;
    KnobCell lfBoost, lfAtten, lfFreq, hfBoost, hfBoostFreq, hfAtten, hfAttenFreq;
    Rect compCompactPill, compArea, compHeader, compKey;
    KnobCell threshold, attack, release, makeup, ratio;

    // TAPE: one pill in compact mode, otherwise a header, the SWISS | AMERICAN row
    // under it, and the controls, which the header's "-" folds away and its "+"
    // opens again when the strip is tall enough to keep the fader usable.
    Rect tapeCompactPill, tapeArea, tapeHeader, tapeExpand;
    bool tapeExpandShown = false, tapeExpandEnabled = false, tapeControlsShown = false;
    Rect tapeTypeRow, tapeSwiss, tapeAmerican;
    Rect tapeControls;
    // Relative to tapeControls.
    Rect tapeVuL, tapeVuR;
    KnobCell tapeInput, tapeBias, tapeOutput, tapeSpeed;
    Rect tapeLink, tapeAutoBias;

    Rect peakReadout, meter, fader, faderValue, compMeter;

    int headerLabelX = 0; // see headerLabelX()
};

MasterLayout layoutMaster (const MasterLayoutInput& input);

// Where a strip's section headers (EQ, COMP, AUX, TAPE) start their labels, in
// design pixels from the strip's left: just right of the light half of whichever
// header's light half reaches furthest, so the labels of one strip line up. A
// header's light half is the left fifth of it.
int headerLabelX (std::initializer_list<Rect> headers) noexcept;

// A full comp face's needle meter glass and its footer row, from the face's plate.
Rect compMeterGlassBounds (const Rect& plate) noexcept;
Rect compFooterBounds (const Rect& plate) noexcept;

// The levels the faders' scale is printed at, top to bottom, as DAF's fader prints
// it; the last is the floor, printed as the infinity mark.
inline constexpr std::array<float, 9> kFaderScaleDb { 6.0f, 3.0f, 0.0f, -3.0f, -6.0f, -12.0f, -24.0f, -40.0f, -90.0f };
using FaderScaleLabels = std::array<bool, kFaderScaleDb.size()>;

struct LabelSpan
{
    float top = 0.0f, bottom = 0.0f;
};

// Where a scale label's text sits on a fader `faderHeight` design pixels tall drawn
// at `scale`, in window pixels down from the fader's top.
LabelSpan faderScaleLabelSpan (std::size_t tick, int faderHeight, float scale) noexcept;

// The scale labels a fader that tall has room for: 0 dB, then the two ends, then the
// others in order of priority, each only where its text clears every label kept
// before it.
FaderScaleLabels faderScaleLabels (int faderHeight, float scale) noexcept;

// Where each strip sits in the console, in design pixels from its top-left.
struct ConsoleFramesInput
{
    int width = 0, height = 0;
    int page = 0;          // the screen page shown, when not every track fits
    bool showAll = false;  // wide enough for all the tracks at once
};

struct ConsoleFrames
{
    std::array<Rect, SessionLayout::kNumTracks> channel {};
    std::array<bool, SessionLayout::kNumTracks> shown {}; // on the page
    int channelWidth = 0;
    std::array<Rect, SessionLayout::kNumBuses> bus {};
    Rect master;
};

// The buses and the master anchor to the right edge; the page's channels fill from
// the left at the width a full page would give them, so a sparse last page keeps
// that width and leaves the rest of the row empty.
ConsoleFrames layoutConsoleFrames (const ConsoleFramesInput& input);

// The width the native console lays its frames out at for a view this wide: the
// view's own, narrowed as the JUCE console narrows it, or, where that would leave a
// page's channel strips too narrow for their full face, the narrowest width that
// keeps it. The view scrolls across the rest.
int consoleContentWidth (int viewWidth) noexcept;
// A scroll held inside the content.
float clampConsoleScroll (float scroll, float contentWidth, float viewWidth) noexcept;
// The scroll that brings a frame and its margin into the view, moving as little as
// it can; its left edge wins when the view is narrower than the frame.
float consoleScrollToShow (float scroll, float viewWidth, const Rect& frame) noexcept;
} // namespace duskstudio::console
