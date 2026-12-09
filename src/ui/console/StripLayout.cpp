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
float faderYForDb (const Rect& fader, float db) noexcept
{
    const float prop = static_cast<float> (faderProportion (db));
    const float trackY = static_cast<float> (fader.y);
    const float trackH = static_cast<float> (fader.h);
    return trackY + trackH - static_cast<float> (kFaderTrackPad) - prop * (trackH - static_cast<float> (kFaderTrackPad) * 2.0f);
}

// The gain-reduction column: its bar starts below a 10 px caption, level with
// the meter's 0 dB tick, so the threshold handle at its top reads 0 dB.
Rect compMeterBounds (const Rect& column, const Rect& meter) noexcept
{
    const float zeroFrac = static_cast<float> (faderProportion (0.0));
    const int zeroY = meter.bottom() - 1 - static_cast<int> (std::lround (zeroFrac * static_cast<float> (meter.h - 2)));
    static constexpr int kGrCaptionReserve = 10;
    const int compTop = zeroY - kGrCaptionReserve;
    return column.withY (compTop).withHeight (meter.bottom() - compTop);
}

Rect outputVuBounds (Rect& stripArea, bool compact) noexcept
{
    const auto slot = stripArea.removeFromTop (compact ? 76 : 90);
    stripArea.removeFromTop (4);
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
KnobCell compKnob (Rect cell, int captionHeight = kCompCaptionHeight) noexcept
{
    KnobCell out;
    out.label = cell.removeFromTop (captionHeight);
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
    const bool compact = in.compact;
    const int bandHeight = kEqBandHeadingHeight + (compact ? kEqLegendHeight + kEqBandRowHeight : 3 * kEqBandRowHeight);
    const int graphHeight = std::clamp ((stripArea.w - 8) * 5 / 11, 52, compact ? 72 : 76);
    const int panelHeight = kHeaderHeight + kModeHeight + bandHeight + kEqFilterHeight + kPanelPadding;
    static constexpr int kCompactSpaceForFaderAndOtherModules = 290;
    const int compactEqBudget = stripArea.h - kCompactSpaceForFaderAndOtherModules;
    const int minimumGraph = in.timelineShown ? 34 : 0;
    const bool controlsFit = ! compact || (stripArea.w >= 96 && compactEqBudget >= panelHeight + minimumGraph);
    const bool showPanel = controlsFit && (! in.timelineShown || in.eqControlsExpanded);
    const bool showPreview = in.timelineShown && ! showPanel;
    const bool showHeader = showPanel || showPreview;
    const bool graphFits = ! compact || compactEqBudget >= panelHeight + graphHeight;
    out.eqPanelShown = showPanel;
    out.eqHeaderShown = showHeader;
    out.eqToggleShown = in.timelineShown ? controlsFit : showPanel && graphFits;

    if (! showHeader)
    {
        const auto header = stripArea.removeFromTop (20).reduced (4, 0);
        out.eqCompactPill = header;
        out.eqTypeRow = stripArea.removeFromTop (kModeHeight).reduced (4, 0);
        out.eqArea = header.getUnion (out.eqTypeRow);
        layoutEqTypeRow (out);
        stripArea.removeFromTop (4);
        return;
    }

    static constexpr int kHeaderOnlyHeight = kHeaderHeight + kModeHeight + kPanelPadding;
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
        const auto meter = compMeterGlassBounds (plate);
        const auto switchRow = compControlCell (plate, 0, 1).withY (meter.bottom() + 1).withHeight (18);
        out.optoLimit = switchRow.withSizeKeepingCentre (std::min (132, switchRow.w), 18);
        const auto dialCell = [&out, &plate] (int column)
        {
            return compControlCell (plate, column, 2).withTop (out.optoLimit.bottom() + 1).withBottom (plate.bottom() - 2);
        };
        const auto reductionCell = dialCell (1);
        const auto available = static_cast<float> (std::max (1, reductionCell.w - 4));
        out.peakReductionWraps = available < 0.75f * in.peakReductionWidth;
        const float legendWidth = out.peakReductionWraps ? in.reductionWidth : in.peakReductionWidth;
        out.peakReductionScale = legendWidth > 0.0f ? std::min (1.0f, available / legendWidth) : 1.0f;
        const int captionHeight = out.peakReductionWraps ? 18 : 10;
        out.compPrimary = compKnob (reductionCell, captionHeight);
        out.optoGain = compKnob (dialCell (0), captionHeight);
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
    const int meterWidth = in.stereo ? 18 : 12;
    auto faderArea = area;
    const auto peakRow = faderArea.removeFromBottom (kPeakLabelH);
    faderArea.removeFromBottom (2);

    // Left to right: bus assigns, the fader on the strip's centreline, the
    // level meter, the gain-reduction column.
    static constexpr int kBusColumnW = 18;
    static constexpr int kBusColumnGap = 3;
    static constexpr int kBusButtonH = 20;
    static constexpr int kGrLedW = 20;
    static constexpr int kMeterToGrGap = 1;
    static constexpr int kFaderToMeterGap = 1;
    static constexpr int kOuterPad = 3;
    static constexpr int kFaderColMinReserve = 22;
    const auto fullArea = faderArea;
    const int leftStackW = kOuterPad + kBusColumnW + kBusColumnGap;
    const int rightStackW = kFaderToMeterGap + meterWidth + kMeterToGrGap + kGrLedW + kOuterPad;
    const int symmetricSideW = std::max (leftStackW, rightStackW);
    if (fullArea.w >= symmetricSideW * 2 + kFaderColMinReserve)
    {
        const int centredFaderW = std::max (kFaderColMinReserve, std::min (40, fullArea.w - symmetricSideW * 2));
        faderArea = { fullArea.centreX() - centredFaderW / 2, fullArea.y, centredFaderW, fullArea.h };
        out.meterColumn = { faderArea.right() + kFaderToMeterGap, fullArea.y, meterWidth, fullArea.h };
        out.grColumn = { out.meterColumn.right() + kMeterToGrGap, fullArea.y, kGrLedW, fullArea.h };
        out.busColumn = { fullArea.x + kOuterPad, fullArea.y, kBusColumnW, fullArea.h };
    }
    else
    {
        // Narrower than the application allows: keep the order and give up the centreline.
        faderArea.removeFromLeft (kOuterPad);
        out.busColumn = faderArea.removeFromLeft (kBusColumnW);
        faderArea.removeFromLeft (kBusColumnGap);
        faderArea.removeFromRight (kOuterPad);
        out.grColumn = faderArea.removeFromRight (kGrLedW);
        faderArea.removeFromRight (kMeterToGrGap);
        out.meterColumn = faderArea.removeFromRight (meterWidth);
        faderArea.removeFromRight (kFaderToMeterGap);
    }

    const int clusterR = out.grColumn.isEmpty() ? out.meterColumn.right() : out.grColumn.right();
    out.peakReadout = { out.meterColumn.x, peakRow.y, std::max (1, clusterR - out.meterColumn.x), peakRow.h };

    // The meter's ends meet the fader's +6 and off ticks; compact mode also
    // keeps room below its shorter fader for the value readout.
    static constexpr int kCompactFaderBottomTrim = 26;
    const int bottomTrim = kFaderTrackPad + (in.compact ? kCompactFaderBottomTrim : 0);
    const auto meterColumn = out.meterColumn.withTrimmedBottom (bottomTrim);

    static constexpr int kPanKnobSize = 26;
    static constexpr int kPanValueH = 12;
    static constexpr int kPanBlockH = kPanKnobSize + kPanValueH + 2;
    static constexpr int kPanLabelH = 11;
    static constexpr int kPanBlockW = 56;
    static constexpr int kPanFaderGap = 4;
    out.inputMeter = meterColumn.withTrimmedTop (kPanLabelH + kPanBlockH + kPanFaderGap + kFaderTrackPad);

    const auto panSlice = faderArea.removeFromTop (kPanLabelH + kPanBlockH);
    const int faderCentreX = panSlice.centreX();
    const int labelBlockW = std::max (kPanBlockW, 40);
    out.panLabel = { faderCentreX - labelBlockW / 2, panSlice.y, labelBlockW, kPanLabelH };
    out.panKnob = { faderCentreX - kPanBlockW / 2, panSlice.y + kPanLabelH, kPanBlockW, kPanBlockH };

    auto slider = faderArea.withTrimmedTop (kPanFaderGap);
    if (in.compact)
        slider = slider.withTrimmedBottom (kCompactFaderBottomTrim);
    out.faderValue = { slider.x, peakRow.y, slider.w, peakRow.h };
    out.fader = slider;

    // The assigns stand in a stack centred on the fader's 0 dB to off span.
    const int zeroY = static_cast<int> (std::lround (faderYForDb (slider, 0.0f)));
    const int offY = static_cast<int> (std::lround (faderYForDb (slider, -90.0f)));
    const int span = std::max (4 * kBusButtonH, offY - zeroY);
    static constexpr double kBusSpacingFactor = 0.85;
    static constexpr int kMaxBusButtonStep = 48;
    const int naturalStep = (span - kBusButtonH) / 3;
    const int step = std::clamp (static_cast<int> (std::lround (naturalStep * kBusSpacingFactor)), kBusButtonH, kMaxBusButtonStep);
    const int stackH = kBusButtonH + step * 3;
    const int stackTop = zeroY + std::max (0, (span - stackH) / 2);
    for (int i = 0; i < 4; ++i)
        out.busAssign[(size_t) i] = { out.busColumn.x, stackTop + step * i, kBusColumnW, kBusButtonH };

    if (! out.grColumn.isEmpty())
        out.compMeter = compMeterBounds (out.grColumn, out.inputMeter);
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

Rect compMeterGlassBounds (const Rect& plate) noexcept
{
    const auto slot = plate.reduced (kCompMeterInsetX, 0).withY (plate.y + kCompMeterSlotTop).withHeight (kCompMeterSlotHeight);
    const int width = std::min (slot.w, kCompMeterWidth);
    return slot.withSizeKeepingCentre (width, compMeterHeightForWidth (width));
}

Rect compFooterBounds (const Rect& plate) noexcept
{
    return plate.reduced (kCompFooterInsetX, 0).withY (plate.y + kCompFooterTop).withHeight (kCompFooterHeight);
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

    if (! in.mixing)
    {
        static constexpr int kIoButtonH = 18;
        static constexpr int kIoRowH = 18;
        static constexpr int kIoGap = 3;
        auto io = area.removeFromTop (kIoButtonH + kIoGap + kIoRowH);
        out.ioConfig = io.removeFromTop (kIoButtonH);
        io.removeFromTop (kIoGap);
        auto row = io.removeFromTop (kIoRowH);
        const int colW = row.w / 3;
        out.monitor = row.removeFromLeft (colW).reduced (1);
        out.arm = row.removeFromLeft (colW).reduced (1);
        out.print = row.reduced (1);
    }

    // Full mode takes the inset of the row above; compact the pills' inset, so
    // the stacked section buttons share one width.
    const auto insertRow = area.removeFromTop (18);
    out.insertSlot = insertRow.reduced (in.compact ? 4 : 1, 0);
    out.insertBypassLed = { out.insertSlot.x, insertRow.y, 16, insertRow.h };
    area.removeFromTop (2);

    layoutEq (area, in, out);

    if (in.compact)
    {
        static constexpr int kCompactInset = 4;
        out.compCompactPill = area.removeFromTop (compactCompFaceHeight (area.w - 2 * kCompactInset)).reduced (kCompactInset, 0);
        area.removeFromTop (8);
        out.auxCompactPill = area.removeFromTop (20).reduced (4, 0);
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
        out.compCompactPill = area.removeFromTop (compactCompFaceHeight (area.w - 8)).reduced (4, 0);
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

    // Right to left from the strip's edge: pad, gain-reduction column, level
    // meter, fader, with the pan block over the fader.
    static constexpr int kMeterW = 14;
    static constexpr int kGrLedW = 20;
    static constexpr int kMeterToGrGap = 1;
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
    const auto compMeterCol = area.removeFromRight (kGrLedW);
    area.removeFromRight (kMeterToGrGap);
    out.meter = area.removeFromRight (kMeterW);
    area.removeFromRight (kFaderToMeterGap);
    out.meter = out.meter.withTop (panSlice.bottom() + kPanFaderGap + kFaderTrackPad).withTrimmedBottom (kFaderValueH + 8);
    out.peakReadout = { out.meter.x, peakRow.y, compMeterCol.right() - out.meter.x, peakRow.h };

    // Mirror the right-hand stack on the left so the fader sits on the strip's centre.
    static constexpr int kRightStackW = kRightPad + kGrLedW + kMeterToGrGap + kMeterW + kFaderToMeterGap;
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
    out.compMeter = compMeterBounds (compMeterCol, out.meter);
    out.headerLabelX = headerLabelX ({ out.eqCompactPill, out.eqHeader, out.compCompactPill, out.compHeader });
    return out;
}

namespace
{
constexpr int kTapeBodyHeight = 123;
constexpr int kMinTapeBodyHeight = 115;
constexpr int kTapeTypeRowHeight = 20;
constexpr int kTapeSettingsRowHeight = 31;
constexpr int kTapeHeaderHeight = 24;

void layoutTapeControls (MasterLayout& out)
{
    auto body = Rect { 0, 0, out.tapeControls.w, out.tapeControls.h }.reduced (8, 3);
    auto settings = body.removeFromBottom (kTapeSettingsRowHeight);
    const int deficit = kTapeBodyHeight - out.tapeControls.h;
    auto meters = body.removeFromTop (37 - deficit);
    const int width = (meters.w - 6) / 2;
    out.tapeVuL = meters.removeFromLeft (width);
    meters.removeFromLeft (6);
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

    static constexpr int kLinkWidth = 24;
    const int speedWidth = std::min (84, (settings.w - kLinkWidth) * 3 / 5);
    auto speed = settings.removeFromLeft (speedWidth);
    auto link = settings.removeFromLeft (kLinkWidth).reduced (1, 0);
    out.tapeSpeed.label = speed.removeFromTop (11);
    out.tapeSpeed.knob = speed;
    out.tapeLink = link.removeFromBottom (speed.h);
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

    out.vu = outputVuBounds (area, in.compact);

    if (in.compact)
    {
        out.eqCompactPill = area.removeFromTop (20).reduced (4, 0);
        area.removeFromTop (4);
        out.compCompactPill = area.removeFromTop (compactCompFaceHeight (area.w - 8)).reduced (4, 0);
        area.removeFromTop (6);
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

    const auto tapeRow = area.removeFromTop (in.compact ? 20 : kTapeHeaderHeight);
    const bool hasTapeControls = ! in.compact && in.hasTapeControls;
    const auto typeRow = hasTapeControls ? area.removeFromTop (kTapeTypeRowHeight) : Rect {};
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
        static constexpr int kExpandWidth = 22;
        if (hasTapeControls)
        {
            out.tapeExpand = header.removeFromRight (kExpandWidth).reduced (1);
            out.tapeArea = out.tapeArea.getUnion (typeRow);
            out.tapeTypeRow = typeRow.reduced (4, 2);
            auto cells = out.tapeTypeRow.reduced (1, 0);
            out.tapeSwiss = cells.removeFromLeft (cells.w / 2);
            out.tapeAmerican = cells;
        }
        out.tapeHeader = header;
        if (out.tapeControlsShown)
        {
            out.tapeControls = area.removeFromTop (std::min (kTapeBodyHeight, availableTapeHeight));
            out.tapeArea = out.tapeArea.getUnion (out.tapeControls);
            layoutTapeControls (out);
        }
    }

    // Room for the GR caption over the gain-reduction column.
    area.removeFromTop (12);

    // Centred left to right: fader, level meter, gain-reduction column.
    static constexpr int kMeterW = 16;
    static constexpr int kGrLedW = 20;
    static constexpr int kMeterToGrGap = 1;
    static constexpr int kFaderToMeterGap = 1;
    static constexpr int kFaderColW = 50;
    static constexpr int kFaderValueH = 18;
    static constexpr int kClusterW = kFaderColW + kFaderToMeterGap + kMeterW + kMeterToGrGap + kGrLedW;
    area.removeFromLeft (std::max (0, (area.w - kClusterW) / 2));
    const auto faderCol = area.removeFromLeft (kFaderColW);
    area.removeFromLeft (kFaderToMeterGap);
    out.meter = area.removeFromLeft (kMeterW);
    area.removeFromLeft (kMeterToGrGap);
    const auto compMeterCol = area.removeFromLeft (kGrLedW);

    out.meter = out.meter.withTop (faderCol.y + kFaderTrackPad).withTrimmedBottom (kFaderValueH + 8);
    out.fader = faderCol.withTrimmedBottom (kFaderValueH + 8);
    out.faderValue = { out.fader.x, out.fader.bottom() + 6, out.fader.w, kFaderValueH };
    out.peakReadout = { out.meter.x, out.meter.bottom() + 4, compMeterCol.right() - out.meter.x, kFaderValueH };
    out.compMeter = compMeterBounds (compMeterCol, out.meter);
    out.headerLabelX = headerLabelX ({ out.eqCompactPill, out.eqHeader, out.compCompactPill, out.compHeader,
                                       out.tapeCompactPill, out.tapeHeader });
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
