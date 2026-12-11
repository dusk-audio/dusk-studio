#include "StripLayout.h"

#include "CompFacePalette.h"
#include "../ConsoleLayout.h"
#include "../../session/Session.h"

#include <algorithm>
#include <cmath>

namespace duskstudio::console
{
namespace
{
// The fader cap's half height: the track stops this far inside the slider so
// the cap fits at either end.
constexpr int kFaderTrackPad = 18;

// The strip faders' range, skewed so -12 dB sits at mid travel. Computed as
// JUCE's NormalisableRange does, in double, so a tick lands on the same pixel.
double faderProportion (double db) noexcept
{
    const double start = ChannelStripParams::kFaderMinDb;
    const double end = ChannelStripParams::kFaderMaxDb;
    const double skew = std::log (0.5) / std::log ((-12.0 - start) / (end - start));
    const double proportion = std::clamp ((db - start) / (end - start), 0.0, 1.0);
    return std::pow (proportion, skew);
}

// Where a level sits on a fader laid out in `fader`, which carries no text box.
float faderYForDb (const Rect& fader, float db, int inset = kFaderTrackPad) noexcept
{
    const float prop = static_cast<float> (faderProportion (db));
    const float trackY = static_cast<float> (fader.y);
    const float trackH = static_cast<float> (fader.h);
    const float pad = static_cast<float> (inset);
    return trackY + trackH - pad - prop * (trackH - pad * 2.0f);
}

Rect outputVuBounds (Rect& stripArea, bool compact, int compactModulesHeight = 0) noexcept
{
    static constexpr int kGap = 4;
    const int vuHeight = compact ? std::clamp (stripArea.h - kGap - compactModulesHeight, 0, 76) : 90;
    const auto slot = stripArea.removeFromTop (vuHeight);
    stripArea.removeFromTop (kGap);
    return slot.reduced (4, 0);
}

Rect compHeaderBounds (const Rect& plate) noexcept
{
    return plate.reduced (kCompHeaderInsetX, kCompHeaderInsetY).withHeight (kCompHeaderHeight);
}

Rect compControlCell (const Rect& plate, int column, int columns) noexcept
{
    const auto row = plate.reduced (kCompControlInsetX, 0).withY (plate.y + kCompControlRowTop).withHeight (kCompControlRowHeight);
    const int start = row.w * column / columns;
    const int end = row.w * (column + 1) / columns;
    return { row.x + start, row.y, end - start, row.h };
}

constexpr int kCompKeyWidth = 20;

// The top right corner of the face, at the end of its header.
Rect compKeyBounds (const Rect& plate) noexcept
{
    auto header = compHeaderBounds (plate);
    return header.removeFromRight (std::min (kCompKeyWidth, header.w)).reduced (1, 2);
}

// Every face knob but the ratio bank has a 10 px value box under its dial.
KnobCell compKnob (Rect cell) noexcept
{
    KnobCell out;
    out.label = cell.removeFromTop (kCompCaptionHeight);
    out.knob = cell.removeFromTop (kCompDialHeight + kCompCaptionHeight);
    return out;
}

KnobCell compRatio (const Rect& plate) noexcept
{
    auto row = compFooterBounds (plate);
    KnobCell out;
    out.label = row.removeFromLeft (kCompRatioLabelWidth);
    out.knob = row;
    return out;
}

// The output-strip comp face: threshold, attack, release, makeup and the ratio bank.
void layoutOutputComp (const Rect& plate, Rect& header, KnobCell& threshold, KnobCell& attack,
                       KnobCell& release, KnobCell& makeup, KnobCell& ratio) noexcept
{
    header = compHeaderBounds (plate);
    threshold = compKnob (compControlCell (plate, 0, 4));
    attack = compKnob (compControlCell (plate, 1, 4));
    release = compKnob (compControlCell (plate, 2, 4));
    makeup = compKnob (compControlCell (plate, 3, 4));
    ratio = compRatio (plate);
}

constexpr int kEqBandHeadingHeight = 16;
constexpr int kEqBandRowHeight = 47;
constexpr int kEqLegendHeight = 13;
constexpr int kEqFilterHeight = 36;
constexpr int kConsoleToggleHeight = 21;
constexpr int kConsoleToggleMaxWidth = 36;

constexpr bool bandHasQ (int band) noexcept { return band == 1 || band == 2; }

void layoutEqTypeRow (ChannelLayout& out)
{
    auto row = out.eqTypeRow.reduced (1, 0);
    const bool fullLabels = row.w >= 144;
    const bool shortLabels = ! fullLabels && row.w >= 82;
    out.eqTypeLabels = fullLabels ? EqTypeLabels::full : shortLabels ? EqTypeLabels::shortForm : EqTypeLabels::letter;
    out.eqDigital = row.removeFromLeft (shortLabels ? 49 : row.w / 3);
    out.eqEType = row.removeFromLeft (row.w / 2);
    out.eqGType = row;
}

void layoutEq (Rect& stripArea, const ChannelLayoutInput& in, ChannelLayout& out)
{
    static constexpr int kHeaderHeight = 16;
    static constexpr int kModeHeight = 16;
    static constexpr int kPanelPadding = 3;
    static constexpr int kHeaderOnlyHeight = kHeaderHeight + kModeHeight + kPanelPadding;
    const bool compact = in.compact;
    const int bandHeight = kEqBandHeadingHeight + (compact ? kEqLegendHeight + kEqBandRowHeight : 3 * kEqBandRowHeight);
    const int graphHeight = std::clamp ((stripArea.w - 8) * 5 / 11, 52, compact ? 72 : 76);
    const int panelHeight = kHeaderHeight + kModeHeight + bandHeight + kEqFilterHeight + kPanelPadding;
    static constexpr int kCompactSpaceForFaderAndOtherModules = 290 + kCompactCompFaceHeight - 20;
    const int compactEqBudget = stripArea.h - kCompactSpaceForFaderAndOtherModules;
    const int minimumGraph = in.timelineShown ? 34 : 0;
    const bool controlsFit = ! compact || (stripArea.w >= 96 && compactEqBudget >= panelHeight + minimumGraph);
    const bool showPanel = controlsFit && (! in.timelineShown || in.eqControlsExpanded);
    const bool shortStrip = compact && in.height < kShortCompactStripHeight;
    // The modules and footer below EQ take 166 px in compact mode. Reserve
    // another 84 px for the fader and meter before giving height to the graph.
    static constexpr int kCompactHeightBelowPreview = 166 + 84;
    const bool previewFits = ! compact || stripArea.h >= kHeaderOnlyHeight + minimumGraph + kCompactHeightBelowPreview;
    const bool showPreview = in.timelineShown && ! showPanel && previewFits;
    const bool showHeader = showPanel || showPreview;
    const bool graphFits = ! compact || compactEqBudget >= panelHeight + graphHeight;
    out.eqPanelShown = showPanel;
    out.eqHeaderShown = showHeader;
    out.eqToggleShown = in.timelineShown ? controlsFit : showPanel && graphFits;

    if (! showHeader)
    {
        const auto header = stripArea.removeFromTop (20);
        out.eqCompactPill = header;
        if (! shortStrip && (! in.timelineShown || previewFits))
            out.eqTypeRow = stripArea.removeFromTop (kModeHeight);
        out.eqArea = header.getUnion (out.eqTypeRow);
        layoutEqTypeRow (out);
        stripArea.removeFromTop (4);
        return;
    }

    const int visibleGraphHeight = showPreview ? std::clamp (compactEqBudget - kHeaderOnlyHeight, 34, std::min (60, graphHeight))
                                 : in.timelineShown ? std::min (graphHeight, compactEqBudget - panelHeight)
                                 : graphFits && in.eqGraphShown ? graphHeight : 0;
    out.eqArea = stripArea.removeFromTop ((showPanel ? panelHeight : kHeaderOnlyHeight) + visibleGraphHeight);
    stripArea.removeFromTop (compact ? 4 : 3);
    auto body = out.eqArea.reduced (3, 0);
    auto header = body.removeFromTop (kHeaderHeight);
    if (out.eqToggleShown)
        out.eqToggle = header.removeFromRight (22).reduced (1);
    out.eqHeader = header;

    out.eqTypeRow = body.removeFromTop (kModeHeight);
    layoutEqTypeRow (out);
    if (visibleGraphHeight > 0)
        out.eqGraph = body.removeFromTop (visibleGraphHeight).reduced (1, 1);
    if (! showPanel) return;

    out.eqBandArea = body.removeFromTop (bandHeight);
    auto controls = out.eqBandArea;
    auto headings = controls.removeFromTop (kEqBandHeadingHeight);
    // The bands run LF to HF across the strip, the reverse of their index.
    for (int i = 4; i > 0; --i)
        out.eqBandLabel[(size_t) (i - 1)] = headings.removeFromLeft (headings.w / i);

    if (compact)
    {
        const auto band = (size_t) std::clamp (in.compactEqBand, 0, 3);
        auto captions = controls.removeFromTop (kEqLegendHeight);
        for (int i = 0; i < 3; ++i)
            out.eqLegend[(size_t) i] = captions.removeFromLeft (captions.w / (3 - i));
        out.eqFreq[band] = controls.removeFromLeft (out.eqLegend[0].w);
        const auto middle = controls.removeFromLeft (out.eqLegend[1].w);
        (bandHasQ ((int) band) ? out.eqQ : out.eqShape)[band] = middle;
        out.eqGain[band] = controls;
    }
    else
    {
        for (size_t axis = 0; axis < out.eqLegend.size(); ++axis)
        {
            auto row = controls.removeFromTop (kEqBandRowHeight);
            // At 32 px per band the two mid readouts have room for a unit between them.
            if (row.w >= 4 * 32)
                out.eqLegend[axis] = { out.eqBandLabel[1].x - 8, row.bottom() - kEqReadoutHeight, 16, kEqReadoutHeight };
            else
                out.eqLegend[axis] = row.removeFromTop (10);
            for (size_t band = 0; band < out.eqBandLabel.size(); ++band)
            {
                const auto& column = out.eqBandLabel[band];
                const Rect cell { column.x, row.y, column.w, row.h };
                if (axis == 0) out.eqFreq[band] = cell;
                else if (axis == 2) out.eqGain[band] = cell;
                else (bandHasQ (static_cast<int> (band)) ? out.eqQ : out.eqShape)[band] = cell;
            }
        }
    }

    out.eqFilterArea = body.removeFromTop (kEqFilterHeight);
    const int toggleWidth = std::clamp (out.eqFilterArea.w / 4 - 2, 0, kConsoleToggleMaxWidth);
    const auto placeFilter = [toggleWidth] (Rect cell, Rect& knob, Rect& toggle)
    {
        cell.reduce (1, 1);
        cell = cell.withSizeKeepingCentre (std::min (cell.w, toggleWidth + 36), cell.h);
        const auto switchArea = cell.removeFromLeft (toggleWidth);
        toggle = switchArea.withSizeKeepingCentre (switchArea.w, kConsoleToggleHeight);
        knob = cell;
    };
    auto filterCells = out.eqFilterArea;
    placeFilter (filterCells.removeFromLeft (filterCells.w / 2), out.hpfKnob, out.hpfSwitch);
    placeFilter (filterCells, out.lpfKnob, out.lpfSwitch);
}

void layoutChannelComp (const ChannelLayoutInput& in, ChannelLayout& out)
{
    const auto& plate = out.compArea;
    out.compHeader = compHeaderBounds (plate);
    out.compKey = compKeyBounds (plate);
    out.narrowCaptions = plate.w < 132;
    if (in.compMode == 0)
    {
        static constexpr int kSwitchHeight = 18;
        out.compPrimary = compKnob (compControlCell (plate, 1, 2));
        out.optoGain = compKnob (compControlCell (plate, 0, 2));
        const int switchTop = plate.y + kCompFooterTop + (kCompFooterHeight - kSwitchHeight) / 2;
        const auto switchRow = compControlCell (plate, 0, 1).withY (switchTop).withHeight (kSwitchHeight);
        out.optoLimit = switchRow.withSizeKeepingCentre (std::min (132, switchRow.w), kSwitchHeight);
    }
    else if (in.compMode == 1)
    {
        out.compPrimary = compKnob (compControlCell (plate, 0, 4));
        out.fetAttack = compKnob (compControlCell (plate, 1, 4));
        out.fetRelease = compKnob (compControlCell (plate, 2, 4));
        out.fetOutput = compKnob (compControlCell (plate, 3, 4));
        out.fetRatio = compRatio (plate);
    }
    else
    {
        out.compPrimary = compKnob (compControlCell (plate, 0, 3));
        out.vcaRatio = compKnob (compControlCell (plate, 1, 3));
        out.vcaOutput = compKnob (compControlCell (plate, 2, 3));
    }
}

void layoutSends (Rect& area, ChannelLayout& out)
{
    static constexpr int kKnobSize = 24;
    static constexpr int kStaggerY = 10;   // odd knobs sit lower so four fit a narrow strip
    static constexpr int kValueH = 10;
    static constexpr int kBlockH = kStaggerY + kKnobSize + 2 + kValueH;
    static constexpr int kTopInset = 3;
    static constexpr int kLabelH = 11;
    static constexpr int kLabelGap = 1;
    out.auxRow = area.removeFromTop (kTopInset + kLabelH + kLabelGap + kBlockH);

    auto inner = out.auxRow.reduced (3, 0);
    inner.removeFromTop (kTopInset);
    const auto headerRow = inner.removeFromTop (kLabelH);
    inner.removeFromTop (kLabelGap);
    const auto block = inner.removeFromTop (kBlockH);
    const int colW = block.w / 4;
    for (int i = 0; i < 4; ++i)
    {
        const Rect col { block.x + i * colW, block.y, colW, block.h };
        out.auxIndex[(size_t) i] = { col.x, headerRow.y, col.w, kLabelH };
        out.auxKnob[(size_t) i] = { col.x + (col.w - kKnobSize) / 2, col.y + (i % 2 == 0 ? 0 : kStaggerY), kKnobSize, kKnobSize };
        out.auxValue[(size_t) i] = { col.x, col.bottom() - kValueH, col.w, kValueH };
    }
    area.removeFromTop (3);
}

void layoutChannelFader (Rect area, const ChannelLayoutInput& in, ChannelLayout& out)
{
    auto buttons = area.removeFromBottom (20);
    const int btnW = buttons.w / 3;
    out.mute = buttons.removeFromLeft (btnW).reduced (1);
    out.solo = buttons.removeFromLeft (btnW).reduced (1);
    out.phase = buttons.reduced (1);
    area.removeFromBottom (2);
    out.autoMode = area.removeFromBottom (16).reduced (1, 0);
    area.removeFromBottom (4);

    static constexpr int kPeakLabelH = 18;
    static constexpr int kCompactPeakWidth = 30;
    const int meterWidth = (in.stereo ? 18 : 12) + (in.compact ? 2 : 0);
    auto faderArea = area;
    const auto peakRow = faderArea.removeFromBottom (kPeakLabelH);
    faderArea.removeFromBottom (2);

    // Left to right: bus assigns, the fader on the strip's centreline, the
    // level meter. The peak readout under the meter runs on past it.
    static constexpr int kBusColumnW = 18;
    static constexpr int kBusColumnGap = 3;
    const int readoutTail = in.compact ? (kCompactPeakWidth - meterWidth) / 2 : 21;
    const int faderToMeterGap = in.compact ? 8 : 1;
    static constexpr int kOuterPad = 3;
    static constexpr int kFaderColMinReserve = 22;
    const auto fullArea = faderArea;
    const int leftStackW = kOuterPad + kBusColumnW + kBusColumnGap;
    const int rightStackW = faderToMeterGap + meterWidth + readoutTail + kOuterPad;
    const int symmetricSideW = std::max (leftStackW, rightStackW);
    if (fullArea.w >= symmetricSideW * 2 + kFaderColMinReserve)
    {
        const int centredFaderW = std::max (kFaderColMinReserve, std::min (40, fullArea.w - symmetricSideW * 2));
        faderArea = { fullArea.centreX() - centredFaderW / 2, fullArea.y, centredFaderW, fullArea.h };
        out.meterColumn = { faderArea.right() + faderToMeterGap, fullArea.y, meterWidth, fullArea.h };
        out.busColumn = { fullArea.x + kOuterPad, fullArea.y, kBusColumnW, fullArea.h };
    }
    else
    {
        // Narrower than the application allows: keep the order and give up the centreline.
        faderArea.removeFromLeft (kOuterPad);
        out.busColumn = faderArea.removeFromLeft (kBusColumnW);
        faderArea.removeFromLeft (kBusColumnGap);
        faderArea.removeFromRight (kOuterPad);
        faderArea.removeFromRight (readoutTail);
        out.meterColumn = faderArea.removeFromRight (meterWidth);
        faderArea.removeFromRight (faderToMeterGap);
    }

    const int peakX = in.compact ? out.meterColumn.centreX() - kCompactPeakWidth / 2 : out.meterColumn.x;
    const int peakWidth = in.compact ? kCompactPeakWidth : out.meterColumn.w + readoutTail;
    out.peakReadout = { peakX, peakRow.y, peakWidth, peakRow.h };

    static constexpr int kPanKnobSize = 26;
    static constexpr int kPanValueH = 12;
    static constexpr int kPanBlockH = kPanKnobSize + kPanValueH + 2;
    static constexpr int kPanLabelH = 11;
    static constexpr int kPanBlockW = 56;
    static constexpr int kPanFaderGap = 4;
    const bool shortStrip = in.compact && in.height < kShortCompactStripHeight;
    const int panSize = shortStrip ? 20 : kPanKnobSize;
    const int panHeight = in.compact ? panSize + 2 : kPanLabelH + kPanBlockH;

    const auto panSlice = faderArea.removeFromTop (panHeight);
    const int faderCentreX = panSlice.centreX();
    if (in.compact)
    {
        out.panKnob = { faderCentreX - panSize / 2, panSlice.y + 1, panSize, panSize };
        const auto row = Rect { fullArea.x, panSlice.y, fullArea.w, panSlice.h }.reduced (3, 0);
        out.panLabel = row.withRight (out.panKnob.x - 2);
        out.panReadout = row.withLeft (out.panKnob.right() + 2);
    }
    else
    {
        out.panLabel = { faderCentreX - kPanBlockW / 2, panSlice.y, kPanBlockW, kPanLabelH };
        out.panKnob = { faderCentreX - kPanBlockW / 2, panSlice.y + kPanLabelH, kPanBlockW, kPanBlockH };
    }

    const auto slider = faderArea.withTrimmedTop (kPanFaderGap);
    const int inset = shortStrip ? kShortFaderInset : kFaderTrackPad;
    out.inputMeter = out.meterColumn.withTrimmedBottom (inset).withTrimmedTop (panHeight + kPanFaderGap + inset);
    out.faderValue = { slider.x, peakRow.y, slider.w, peakRow.h };
    out.fader = slider;

    // The assigns stand in a stack centred on the fader's 0 dB to off span.
    const int zeroY = static_cast<int> (std::lround (faderYForDb (slider, 0.0f, inset)));
    const int offY = static_cast<int> (std::lround (faderYForDb (slider, -90.0f, inset)));
    const int buttonHeight = in.compact ? std::min (20, slider.h / 4) : 20;
    const int span = std::max (4 * buttonHeight, offY - zeroY);
    static constexpr double kBusSpacingFactor = 0.85;
    static constexpr int kMaxBusButtonStep = 48;
    const int naturalStep = (span - buttonHeight) / 3;
    const int stepLimit = in.compact ? std::min (kMaxBusButtonStep, (slider.h - buttonHeight) / 3) : kMaxBusButtonStep;
    const int step = std::clamp (static_cast<int> (std::lround (naturalStep * kBusSpacingFactor)), buttonHeight, stepLimit);
    const int stackH = buttonHeight + step * 3;
    const int preferredTop = zeroY + std::max (0, (span - stackH) / 2);
    const int stackTop = in.compact ? std::clamp (preferredTop, slider.y, slider.bottom() - stackH) : preferredTop;
    for (int i = 0; i < 4; ++i)
        out.busAssign[(size_t) i] = { out.busColumn.x, stackTop + step * i, kBusColumnW, buttonHeight };
}
} // namespace

int headerLabelX (std::initializer_list<Rect> headers) noexcept
{
    static constexpr int kGap = 3;
    int x = 0;
    for (const auto& header : headers)
        if (! header.isEmpty())
            x = std::max (x, header.x + static_cast<int> (std::lround (static_cast<float> (header.w) * 0.2f)));
    return x + kGap;
}

Rect compFooterBounds (const Rect& plate) noexcept
{
    return plate.reduced (kCompFooterInsetX, 0).withY (plate.y + kCompFooterTop).withHeight (kCompFooterHeight);
}

Rect compBarBounds (const Rect& plate) noexcept
{
    return plate.reduced (kCompBarInsetX, 0).withY (plate.y + kCompBarTop).withHeight (kCompBarHeight);
}

ChannelLayout layoutChannel (const ChannelLayoutInput& in)
{
    ChannelLayout out;
    auto area = Rect { 0, 0, in.width, in.height }.reduced (4);
    area.removeFromTop (6);

    auto nameRow = area.removeFromTop (20);
    if (in.grouped)
        out.groupChip = nameRow.removeFromRight (22).reduced (2, 4);
    out.name = nameRow;
    area.removeFromTop (2);

    const bool shortStrip = in.compact && in.height < kShortCompactStripHeight;
    if (! in.mixing)
    {
        const int ioButtonH = shortStrip ? 14 : 18;
        const int ioRowH = shortStrip ? 14 : 18;
        static constexpr int kIoGap = 3;
        auto io = area.removeFromTop (ioButtonH + kIoGap + ioRowH);
        out.ioConfig = io.removeFromTop (ioButtonH);
        io.removeFromTop (kIoGap);
        auto row = io.removeFromTop (ioRowH);
        const int colW = row.w / 3;
        out.monitor = row.removeFromLeft (colW).reduced (1);
        out.arm = row.removeFromLeft (colW).reduced (1);
        out.print = row.reduced (1);
        if (in.compact)
        {
            --out.monitor.x;
            ++out.monitor.w;
            ++out.print.w;
        }
    }

    // In compact mode the whole-width buttons share the I/O button's edges.
    const auto insertRow = area.removeFromTop (shortStrip ? 14 : 18);
    out.insertSlot = insertRow.reduced (in.compact ? 0 : 1, 0);
    out.insertBypassLed = { out.insertSlot.x, insertRow.y, 16, insertRow.h };
    area.removeFromTop (2);

    const int gateHeight = ! in.compact ? kGateSectionHeight
                         : in.gateEngaged ? kCompactEngagedGateHeight : kCompactGateHeight;
    out.gateArea = area.removeFromTop (gateHeight);
    area.removeFromTop (kGateSectionGap);

    layoutEq (area, in, out);

    if (in.compact)
    {
        out.compCompactPill = area.removeFromTop (kCompactCompFaceHeight);
        area.removeFromTop (4);
        out.auxCompactPill = area.removeFromTop (20);
        area.removeFromTop (4);
    }
    else
    {
        out.compArea = area.removeFromTop (kCompFaceHeight);
        layoutChannelComp (in, out);
        area.removeFromTop (6);
        layoutSends (area, out);
    }

    layoutChannelFader (area, in, out);
    out.headerLabelX = headerLabelX ({ out.eqCompactPill, out.eqHeader, out.compCompactPill, out.compHeader,
                                       out.auxCompactPill });
    return out;
}

BusLayout layoutBus (const BusLayoutInput& in)
{
    BusLayout out;
    auto area = Rect { 0, 0, in.width, in.height }.reduced (6);
    area.removeFromTop (6);
    out.name = area.removeFromTop (20);
    area.removeFromTop (3);
    out.vu = outputVuBounds (area, in.compact);

    static constexpr int kKnobDia = 26;
    static constexpr int kTextBoxH = 14;
    static constexpr int kKnobBlockH = kKnobDia + kTextBoxH + 2;
    static constexpr int kKnobBlockW = 40;

    if (in.compact)
    {
        out.eqCompactPill = area.removeFromTop (20).reduced (4, 0);
        area.removeFromTop (4);
        out.compCompactPill = area.removeFromTop (kCompactCompFaceHeight).reduced (4, 0);
        area.removeFromTop (3);
    }
    else
    {
        static constexpr int kEqSectionH = 16 + 1 + 10 + kKnobBlockH;
        out.eqArea = area.removeFromTop (kEqSectionH);
        area.removeFromTop (3);
        auto section = out.eqArea;
        out.eqHeader = section.removeFromTop (16).reduced (4, 0);
        section.removeFromTop (1);
        // Four blocks fill the narrowest bus strip exactly; below that they share what there is.
        const int blockW = std::min (kKnobBlockW, section.w / 4);
        auto labelRow = section.removeFromTop (10);
        auto knobRow = section.removeFromTop (kKnobBlockH);
        const int leftPad = std::max (0, (labelRow.w - 4 * kKnobBlockW) / 2);
        labelRow.removeFromLeft (leftPad);
        knobRow.removeFromLeft (leftPad);
        for (auto* cell : { &out.eqHpf, &out.eqLf, &out.eqMid, &out.eqHf })
        {
            cell->label = labelRow.removeFromLeft (blockW);
            cell->knob = knobRow.removeFromLeft (blockW);
        }

        out.compArea = area.removeFromTop (kCompFaceHeight);
        layoutOutputComp (out.compArea, out.compHeader, out.threshold, out.attack, out.release, out.makeup, out.ratio);
        out.compKey = compKeyBounds (out.compArea);
        area.removeFromTop (3);
    }

    auto buttons = area.removeFromBottom (24);
    out.mute = buttons.removeFromLeft (buttons.w / 2).reduced (2);
    out.solo = buttons.reduced (2);
    area.removeFromBottom (2);
    out.autoMode = area.removeFromBottom (16).reduced (1, 0);
    area.removeFromBottom (4);
    const auto peakRow = area.removeFromBottom (14);
    area.removeFromBottom (2);

    // Right to left from the strip's edge: pad, the peak readout's run past the
    // meter, level meter, fader, with the pan block over the fader.
    static constexpr int kMeterW = 14;
    static constexpr int kReadoutTail = 21;
    static constexpr int kFaderToMeterGap = 1;
    static constexpr int kRightPad = 14;
    static constexpr int kPanKnobSize = 26;
    static constexpr int kPanValueH = 12;
    static constexpr int kPanBlockH = kPanKnobSize + kPanValueH + 2;
    static constexpr int kPanLabelH = 11;
    static constexpr int kPanBlockW = 56;
    static constexpr int kPanFaderGap = 4;
    static constexpr int kFaderValueH = 18;

    const auto panSlice = area.removeFromTop (kPanLabelH + kPanBlockH);
    area.removeFromRight (kRightPad);
    area.removeFromRight (kReadoutTail);
    out.meter = area.removeFromRight (kMeterW);
    area.removeFromRight (kFaderToMeterGap);
    out.meter = out.meter.withTop (panSlice.bottom() + kPanFaderGap + kFaderTrackPad).withTrimmedBottom (kFaderValueH + 8);
    out.peakReadout = { out.meter.x, peakRow.y, kMeterW + kReadoutTail, peakRow.h };

    // Mirror the right-hand stack on the left so the fader sits on the strip's centre.
    static constexpr int kRightStackW = kRightPad + kReadoutTail + kMeterW + kFaderToMeterGap;
    area.removeFromLeft (std::clamp (kRightStackW, 0, std::max (0, area.w - 20)));
    static constexpr int kFaderColW = 50;
    if (area.w > kFaderColW)
        area = area.removeFromRight (kFaderColW);

    const int faderCentreX = area.centreX();
    const int labelBlockW = std::max (kPanBlockW, 40);
    out.panLabel = { faderCentreX - labelBlockW / 2, panSlice.y, labelBlockW, kPanLabelH };
    out.panKnob = { faderCentreX - kPanBlockW / 2, panSlice.y + kPanLabelH, kPanBlockW, kPanBlockH };
    out.fader = area.withTrimmedTop (kPanFaderGap).withTrimmedBottom (kFaderValueH + 8);
    out.faderValue = { out.fader.x, peakRow.y, out.fader.w, peakRow.h };
    out.headerLabelX = headerLabelX ({ out.eqCompactPill, out.eqHeader, out.compCompactPill, out.compHeader });
    return out;
}

namespace
{
constexpr int kTapeBodyHeight = 139;
constexpr int kMinTapeBodyHeight = 135;
constexpr int kTapeSettingsRowHeight = 31;
constexpr int kTapeHeaderHeight = 24;

void layoutTapeControls (MasterLayout& out)
{
    auto body = Rect { 0, 0, out.tapeControls.w, out.tapeControls.h }.reduced (8, 3);
    auto settings = body.removeFromBottom (kTapeSettingsRowHeight);
    const int deficit = kTapeBodyHeight - out.tapeControls.h;
    auto meters = body.removeFromTop (53 - deficit).expanded (4, 0);
    const int width = (meters.w - 4) / 2;
    out.tapeVuL = meters.removeFromLeft (width);
    meters.removeFromLeft (4);
    out.tapeVuR = meters;
    body.removeFromTop (3);
    const int dialWidth = body.w / 3;
    const auto layoutGain = [] (Rect cell, KnobCell& knob)
    {
        knob.label = cell.removeFromTop (11);
        knob.knob = cell;
    };
    layoutGain (body.removeFromLeft (dialWidth), out.tapeInput);
    layoutGain (body.removeFromLeft (dialWidth), out.tapeBias);
    layoutGain (body, out.tapeOutput);

    auto speed = settings.removeFromLeft (dialWidth);
    auto link = settings.removeFromLeft (dialWidth);
    out.tapeSpeed.label = speed.removeFromTop (11);
    out.tapeSpeed.knob = speed.withSizeKeepingCentre (std::min (44, speed.w), speed.h);
    out.tapeLink = link.removeFromBottom (speed.h).withSizeKeepingCentre (std::min (22, link.w), speed.h);
    out.tapeAutoBias = settings.reduced (1, 0).removeFromBottom (speed.h);
}
} // namespace

MasterLayout layoutMaster (const MasterLayoutInput& in)
{
    MasterLayout out;
    auto area = Rect { 0, 0, in.width, in.height }.reduced (6);
    area.removeFromTop (6);
    out.name = area.removeFromTop (20);
    area.removeFromTop (3);

    auto bottom = area.removeFromBottom (24);
    const int third = bottom.w / 3;
    out.mute = bottom.removeFromLeft (third).reduced (1);
    out.autoMode = bottom.removeFromLeft (third).reduced (1);
    out.monoStereo = bottom.reduced (1);
    area.removeFromBottom (4);

    static constexpr int kCompactEqHeight = 20;
    static constexpr int kCompactTapeHeight = 20;
    static constexpr int kEqGap = 4;
    static constexpr int kCompGap = 6;
    static constexpr int kCompactModulesHeight = kCompactEqHeight + kEqGap + kCompactCompFaceHeight
                                                  + kCompGap + kCompactTapeHeight;
    out.vu = outputVuBounds (area, in.compact, kCompactModulesHeight);

    if (in.compact)
    {
        out.eqCompactPill = area.removeFromTop (kCompactEqHeight).reduced (4, 0);
        area.removeFromTop (kEqGap);
        out.compCompactPill = area.removeFromTop (kCompactCompFaceHeight).reduced (4, 0);
        area.removeFromTop (kCompGap);
    }
    else
    {
        static constexpr int kCaptionH = 10;
        static constexpr int kKnobBlockH = 38;
        static constexpr int kRowGap = 2;
        static constexpr int kEqSectionH = 20 + 2 + 2 * (kCaptionH + kKnobBlockH) + kRowGap;
        out.eqArea = area.removeFromTop (kEqSectionH);
        area.removeFromTop (3);
        auto section = out.eqArea;
        out.eqHeader = section.removeFromTop (20).reduced (4, 0);
        section.removeFromTop (2);

        {
            auto label = section.removeFromTop (kCaptionH);
            auto knob = section.removeFromTop (kKnobBlockH);
            const int colW = label.w / 3;
            for (auto* cell : { &out.lfBoost, &out.lfAtten })
            {
                cell->label = label.removeFromLeft (colW);
                cell->knob = knob.removeFromLeft (colW);
            }
            out.lfFreq = { knob, label };
            section.removeFromTop (kRowGap);
        }
        {
            auto label = section.removeFromTop (kCaptionH);
            auto knob = section.removeFromTop (kKnobBlockH);
            const int colW = label.w / 4;
            for (auto* cell : { &out.hfBoost, &out.hfBoostFreq, &out.hfAtten })
            {
                cell->label = label.removeFromLeft (colW);
                cell->knob = knob.removeFromLeft (colW);
            }
            out.hfAttenFreq = { knob, label };
        }

        out.compArea = area.removeFromTop (kCompFaceHeight);
        layoutOutputComp (out.compArea, out.compHeader, out.threshold, out.attack, out.release, out.makeup, out.ratio);
        out.compKey = compKeyBounds (out.compArea);
        area.removeFromTop (6);
    }

    const auto tapeRow = area.removeFromTop (in.compact ? kCompactTapeHeight : kTapeHeaderHeight);
    const bool hasTapeControls = ! in.compact && in.hasTapeControls;
    // Leave room for the fader's scale, cap and readout even just above the
    // automatic compact threshold.
    static constexpr int kMinFaderSpace = 145;
    const int availableTapeHeight = area.h - kMinFaderSpace;
    out.tapeExpandEnabled = hasTapeControls && availableTapeHeight >= kMinTapeBodyHeight;
    out.tapeExpandShown = hasTapeControls;
    out.tapeControlsShown = out.tapeExpandEnabled && in.tapeExpanded;
    if (in.compact)
    {
        out.tapeCompactPill = tapeRow.reduced (4, 0);
    }
    else
    {
        out.tapeArea = tapeRow;
        auto header = tapeRow.reduced (4, 2);
        out.tapeHeader = header;
        if (hasTapeControls)
        {
            out.tapeExpand = header.removeFromRight (18).reduced (1);
            const int titleEnd = headerLabelX ({ out.eqHeader, out.compHeader }) + 26;
            out.tapeHeader = header.removeFromLeft (std::max (0, titleEnd - header.x)).withTrimmedLeft (9);
            out.tapeSwiss = header.removeFromLeft (header.w * 2 / 5).reduced (1, 2);
            out.tapeAmerican = header.reduced (1, 2);
        }
        if (out.tapeControlsShown)
        {
            out.tapeControls = area.removeFromTop (std::min (kTapeBodyHeight, availableTapeHeight));
            out.tapeArea = out.tapeArea.getUnion (out.tapeControls);
            layoutTapeControls (out);
        }
    }

    area.removeFromTop (4);

    // Centred left to right: fader, level meter. The peak readout under the meter
    // runs on past it.
    static constexpr int kMeterW = 16;
    static constexpr int kReadoutTail = 21;
    static constexpr int kFaderToMeterGap = 1;
    static constexpr int kFaderColW = 50;
    static constexpr int kFaderValueH = 18;
    static constexpr int kClusterW = kFaderColW + kFaderToMeterGap + kMeterW;
    area.removeFromLeft (std::max (0, (area.w - kClusterW) / 2));
    const auto faderCol = area.removeFromLeft (kFaderColW);
    area.removeFromLeft (kFaderToMeterGap);
    out.meter = area.removeFromLeft (kMeterW);

    out.meter = out.meter.withTop (faderCol.y + kFaderTrackPad).withTrimmedBottom (kFaderValueH + 8);
    out.fader = faderCol.withTrimmedBottom (kFaderValueH + 8);
    out.faderValue = { out.fader.x, out.fader.bottom() + 6, out.fader.w, kFaderValueH };
    out.peakReadout = { out.meter.x, out.meter.bottom() + 4, kMeterW + kReadoutTail, kFaderValueH };
    out.headerLabelX = headerLabelX ({ out.tapeCompactPill, out.tapeHeader });
    return out;
}
ConsoleFrames layoutConsoleFrames (const ConsoleFramesInput& input)
{
    static constexpr int kTracks = SessionLayout::kNumTracks;
    static constexpr int kInset = 6;
    ConsoleFrames frames;
    const auto area = Rect { 0, 0, input.width, input.height }.reduced (kInset);

    const auto fit = consolelayout::channelFitForWidth (input.width);
    const int stride = fit.channels;
    const int first = input.showAll ? 0 : input.page * stride;
    const int visible = input.showAll ? kTracks : std::min (stride, kTracks - first);
    const auto geometry = consolelayout::makeStripGeometry (input.width, input.showAll ? kTracks : stride,
                                                            visible, fit.density);

    frames.channelWidth = geometry.channelWidth;
    int x = geometry.contentLeft;
    for (int i = 0; i < visible; ++i)
    {
        const int track = first + i;
        if (track < 0 || track >= kTracks) break;
        frames.channel[(size_t) track] = { x, area.y, geometry.channelWidth, area.h };
        frames.shown[(size_t) track] = true;
        x += geometry.channelWidth + (i + 1 < visible ? geometry.stripGap : 0);
    }

    x = geometry.busColumnLeft;
    for (int i = 0; i < SessionLayout::kNumBuses; ++i)
    {
        frames.bus[(size_t) i] = { x, area.y, geometry.busWidth, area.h };
        x += geometry.busWidth + (i + 1 < SessionLayout::kNumBuses ? geometry.stripGap : 0);
    }
    x += geometry.sectionGap;
    frames.master = { x, area.y, geometry.masterWidth, area.h };
    return frames;
}

// DAF's fader sets the numbers at 10.5 px and the floor's infinity mark at 16, each
// raised from its tick by part of its size.
LabelSpan faderScaleLabelSpan (std::size_t tick, int faderHeight, float scale) noexcept
{
    const bool isFloor = tick + 1 == kFaderScaleDb.size();
    const float pad = static_cast<float> (kFaderTrackPad) * scale;
    const float track = std::max (1.0f, static_cast<float> (faderHeight) * scale - pad * 2.0f);
    const float y = pad + track * (1.0f - static_cast<float> (faderProportion (kFaderScaleDb[tick])));
    const float size = (isFloor ? 16.0f : 10.5f) * scale;
    const float top = y - size * (isFloor ? 0.75f : 0.55f);
    return { top, top + size };
}

FaderScaleLabels faderScaleLabels (int faderHeight, float scale) noexcept
{
    // Indices into kFaderScaleDb: 0 dB, +6, the floor, then mid travel outwards.
    static constexpr std::array<std::size_t, kFaderScaleDb.size()> kPriority { 2, 0, 8, 5, 6, 4, 7, 1, 3 };
    FaderScaleLabels kept {};
    for (const auto tick : kPriority)
    {
        const auto span = faderScaleLabelSpan (tick, faderHeight, scale);
        bool clear = true;
        for (std::size_t other = 0; other < kept.size() && clear; ++other)
            if (kept[other])
            {
                const auto placed = faderScaleLabelSpan (other, faderHeight, scale);
                clear = span.bottom + scale <= placed.top || placed.bottom + scale <= span.top;
            }
        kept[tick] = clear;
    }
    return kept;
}

int consoleContentWidth (int viewWidth) noexcept
{
    namespace cl = consolelayout;
    static constexpr int kNarrowest = cl::kMinStride * cl::kFullFaceChannelWidth + (cl::kMinStride - 1) * cl::kStripGap
                                    + cl::rightColumnWidth() + cl::kOuterPadding;
    return std::max (viewWidth, kNarrowest);
}

float clampConsoleScroll (float scroll, float contentWidth, float viewWidth) noexcept
{
    if (! std::isfinite (scroll)) return 0.0f;
    return std::clamp (scroll, 0.0f, std::max (0.0f, contentWidth - viewWidth));
}

float consoleScrollToShow (float scroll, float viewWidth, const Rect& frame) noexcept
{
    const auto left = static_cast<float> (frame.x - consolelayout::kComponentInset);
    const auto right = static_cast<float> (frame.right() + consolelayout::kComponentInset);
    if (right > scroll + viewWidth) scroll = right - viewWidth;
    if (left < scroll) scroll = left;
    return scroll;
}
} // namespace duskstudio::console
