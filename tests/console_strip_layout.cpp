#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "ui/ConsoleLayout.h"
#include "ui/console/StripLayout.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace duskstudio::console;

// The golden rectangles are what the JUCE strips' resized() laid out, dumped
// once from a running build over every density, stage, compact and timeline
// state, compressor mode, EQ band and graph state, and the master's tape, at UI
// scale 1 and 2 (the rectangles are in design pixels and came out the same at
// both). Only the controls each state lays out are recorded. The regular master
// strips come from the current console layout.
namespace
{
struct ChannelGolden
{
    ChannelLayoutInput input;
    bool eqHeaderShown, eqPanelShown, eqToggleShown;
    bool narrowKnown, narrow;
    int typeLabels;
    const char* rects;
};

struct BusGolden
{
    BusLayoutInput input;
    const char* rects;
};

struct MasterGolden
{
    MasterLayoutInput input;
    bool expandShown, expandEnabled, controlsShown;
    const char* rects;
};

#include "console_strip_layout_golden.inc"

std::map<std::string, Rect> parse (const char* text)
{
    std::map<std::string, Rect> out;
    std::stringstream all (text);
    std::string entry;
    while (std::getline (all, entry, ';'))
    {
        std::stringstream fields (entry);
        std::string name;
        Rect r;
        fields >> name >> r.x >> r.y >> r.w >> r.h;
        out[name] = r;
    }
    return out;
}

std::string str (const Rect& r)
{
    return std::to_string (r.x) + "," + std::to_string (r.y) + " " + std::to_string (r.w) + "x" + std::to_string (r.h);
}

void addCell (std::map<std::string, Rect>& out, const std::string& name, const KnobCell& cell)
{
    out[name + "Knob"] = cell.knob;
    out[name + "Label"] = cell.label;
}

std::map<std::string, Rect> named (const ChannelLayout& l)
{
    std::map<std::string, Rect> out {
        { "groupChip", l.groupChip }, { "name", l.name }, { "io", l.ioConfig }, { "monitor", l.monitor },
        { "arm", l.arm }, { "print", l.print }, { "insert", l.insertSlot }, { "insertLed", l.insertBypassLed },
        { "eqArea", l.eqArea }, { "eqCompact", l.eqCompactPill }, { "eqHeader", l.eqHeader }, { "eqToggle", l.eqToggle },
        { "eqMode", l.eqTypeRow }, { "eqDigital", l.eqDigital }, { "eqE", l.eqEType }, { "eqG", l.eqGType },
        { "eqGraph", l.eqGraph }, { "eqBand", l.eqBandArea }, { "eqFilter", l.eqFilterArea },
        { "hpfKnob", l.hpfKnob }, { "hpfSwitch", l.hpfSwitch }, { "lpfKnob", l.lpfKnob }, { "lpfSwitch", l.lpfSwitch },
        { "compCompact", l.compCompactPill }, { "compArea", l.compArea }, { "compHeader", l.compHeader },
        { "optoLimit", l.optoLimit }, { "auxCompact", l.auxCompactPill }, { "auxRow", l.auxRow },
        { "mute", l.mute }, { "solo", l.solo }, { "phase", l.phase }, { "autoMode", l.autoMode },
        { "peak", l.peakReadout }, { "inputMeter", l.inputMeter }, { "panLabel", l.panLabel }, { "panKnob", l.panKnob },
        { "fader", l.fader }, { "faderValue", l.faderValue },
    };
    for (int i = 0; i < 4; ++i)
    {
        const auto n = std::to_string (i);
        const auto b = (size_t) i;
        out["rowLabel" + n] = l.eqBandLabel[b];
        out["freq" + n] = l.eqFreq[b];
        out["gain" + n] = l.eqGain[b];
        out["q" + n] = l.eqQ[b];
        out["shape" + n] = l.eqShape[b];
        out["auxIndex" + n] = l.auxIndex[b];
        out["auxKnob" + n] = l.auxKnob[b];
        out["auxValue" + n] = l.auxValue[b];
        out["bus" + n] = l.busAssign[b];
    }
    for (int i = 0; i < 3; ++i)
        out["legend" + std::to_string (i)] = l.eqLegend[(size_t) i];
    addCell (out, "primary", l.compPrimary);
    addCell (out, "optoGain", l.optoGain);
    addCell (out, "fetAttack", l.fetAttack);
    addCell (out, "fetRelease", l.fetRelease);
    addCell (out, "fetOutput", l.fetOutput);
    addCell (out, "fetRatio", l.fetRatio);
    addCell (out, "vcaRatio", l.vcaRatio);
    addCell (out, "vcaOutput", l.vcaOutput);
    return out;
}

std::map<std::string, Rect> named (const BusLayout& l)
{
    std::map<std::string, Rect> out {
        { "name", l.name }, { "vu", l.vu }, { "eqCompact", l.eqCompactPill }, { "eqArea", l.eqArea },
        { "eqHeader", l.eqHeader }, { "eqHpf", l.eqHpf.knob }, { "eqHpfLabel", l.eqHpf.label },
        { "eqLf", l.eqLf.knob }, { "eqLfLabel", l.eqLf.label }, { "eqMid", l.eqMid.knob },
        { "eqMidLabel", l.eqMid.label }, { "eqHf", l.eqHf.knob }, { "eqHfLabel", l.eqHf.label },
        { "compCompact", l.compCompactPill }, { "compArea", l.compArea }, { "compHeader", l.compHeader },
        { "mute", l.mute }, { "solo", l.solo }, { "autoMode", l.autoMode }, { "peak", l.peakReadout },
        { "meter", l.meter }, { "panLabel", l.panLabel }, { "panKnob", l.panKnob }, { "fader", l.fader },
        { "faderValue", l.faderValue },
    };
    addCell (out, "threshold", l.threshold);
    addCell (out, "attack", l.attack);
    addCell (out, "release", l.release);
    addCell (out, "makeup", l.makeup);
    addCell (out, "ratio", l.ratio);
    return out;
}

std::map<std::string, Rect> named (const MasterLayout& l)
{
    std::map<std::string, Rect> out {
        { "name", l.name }, { "mute", l.mute }, { "autoMode", l.autoMode }, { "monoStereo", l.monoStereo },
        { "vu", l.vu }, { "eqCompact", l.eqCompactPill }, { "eqArea", l.eqArea }, { "eqHeader", l.eqHeader },
        { "lfBoost", l.lfBoost.knob }, { "lfBoostLabel", l.lfBoost.label }, { "lfAtten", l.lfAtten.knob },
        { "lfAttenLabel", l.lfAtten.label }, { "lfFreq", l.lfFreq.knob }, { "lfFreqLabel", l.lfFreq.label },
        { "hfBoost", l.hfBoost.knob }, { "hfBoostLabel", l.hfBoost.label }, { "hfBoostFreq", l.hfBoostFreq.knob },
        { "hfBoostFreqLabel", l.hfBoostFreq.label }, { "hfAtten", l.hfAtten.knob }, { "hfAttenLabel", l.hfAtten.label },
        { "hfAttenFreq", l.hfAttenFreq.knob }, { "hfAttenFreqLabel", l.hfAttenFreq.label },
        { "compCompact", l.compCompactPill }, { "compArea", l.compArea }, { "compHeader", l.compHeader },
        { "tapeButton", l.tapeCompactPill }, { "tapeArea", l.tapeArea }, { "tapeHeader", l.tapeHeader },
        { "tapeExpand", l.tapeExpand }, { "tapeControls", l.tapeControls },
        { "tapeSwiss", l.tapeSwiss },
        { "tapeAmerican", l.tapeAmerican }, { "tapeVuL", l.tapeVuL }, { "tapeVuR", l.tapeVuR },
        { "tapeInput", l.tapeInput.knob }, { "tapeInputLabel", l.tapeInput.label }, { "tapeBias", l.tapeBias.knob },
        { "tapeBiasLabel", l.tapeBias.label }, { "tapeOutput", l.tapeOutput.knob },
        { "tapeOutputLabel", l.tapeOutput.label }, { "tapeSpeed", l.tapeSpeed.knob },
        { "tapeSpeedLabel", l.tapeSpeed.label }, { "tapeLink", l.tapeLink }, { "tapeAutoBias", l.tapeAutoBias },
        { "peak", l.peakReadout }, { "meter", l.meter }, { "fader", l.fader }, { "faderValue", l.faderValue },
    };
    addCell (out, "threshold", l.threshold);
    addCell (out, "attack", l.attack);
    addCell (out, "release", l.release);
    addCell (out, "makeup", l.makeup);
    addCell (out, "ratio", l.ratio);
    return out;
}

// Every rectangle the JUCE strip laid out in this state is where the layout puts it.
template <typename Layout>
void expectRects (const Layout& layout, const char* golden)
{
    const auto got = named (layout);
    const auto expected = parse (golden);
    REQUIRE_FALSE (expected.empty());
    for (const auto& [name, rect] : expected)
    {
        const auto it = got.find (name);
        INFO (name << ": expected " << str (rect) << ", laid out " << (it == got.end() ? "nothing" : str (it->second)));
        CHECK ((it != got.end() && it->second == rect));
    }
}

bool holds (const Rect& outer, const Rect& inner)
{
    return inner.x >= outer.x && inner.y >= outer.y && inner.right() <= outer.right()
        && inner.bottom() <= outer.bottom();
}

std::string describe (const ChannelLayoutInput& in)
{
    std::ostringstream s;
    s << in.width << "x" << in.height << (in.mixing ? " mixing" : " recording") << (in.compact ? " compact" : "")
      << (in.timelineShown ? " timeline" : "") << (in.eqControlsExpanded ? " eq-expanded" : "")
      << (in.eqGraphShown ? " graph" : "") << " band " << in.compactEqBand << " comp " << in.compMode
      << (in.stereo ? " stereo" : "") << (in.grouped ? " grouped" : "");
    return s.str();
}
} // namespace

TEST_CASE ("Strip layout: a channel strip lays out where the JUCE strip did", "[console][layout]")
{
    REQUIRE (kChannelGolden.size() >= 30);
    for (const auto& golden : kChannelGolden)
    {
        INFO (describe (golden.input));
        const auto layout = layoutChannel (golden.input);
        CHECK (layout.eqHeaderShown == golden.eqHeaderShown);
        CHECK (layout.eqPanelShown == golden.eqPanelShown);
        CHECK (layout.eqToggleShown == golden.eqToggleShown);
        CHECK ((int) layout.eqTypeLabels == golden.typeLabels);
        if (golden.narrowKnown)
            CHECK (layout.narrowCaptions == golden.narrow);
        if (golden.input.compact)
        {
            for (const auto& control : { layout.ioConfig, layout.eqArea, layout.eqCompactPill, layout.compCompactPill,
                                         layout.auxCompactPill, layout.gateArea })
                if (! control.isEmpty() && ! layout.insertSlot.isEmpty())
                {
                    CHECK (control.x == layout.insertSlot.x);
                    CHECK (control.w == layout.insertSlot.w);
                }
            CHECK (layout.gateArea.h == kCompactGateHeight);
            auto engaged = golden.input;
            engaged.gateEngaged = true;
            const auto open = layoutChannel (engaged);
            CHECK (open.gateArea.y == layout.gateArea.y);
            CHECK (open.gateArea.h == kCompactEngagedGateHeight);
        }
        expectRects (layout, golden.rects);
    }

    ChannelLayoutInput timeline;
    timeline.width = 126;
    timeline.height = 520;
    timeline.compact = true;
    timeline.timelineShown = true;
    timeline.gateEngaged = true;
    for (const bool stereo : { false, true })
    {
        timeline.stereo = stereo;
        const auto layout = layoutChannel (timeline);
        CHECK (layout.fader.h >= 120);
        CHECK (layout.inputMeter.h >= 100);
        CHECK (layout.inputMeter.centreX() == layout.peakReadout.centreX());
        CHECK (layout.faderValue.right() <= layout.peakReadout.x);
        CHECK (layout.panLabel.right() <= layout.panKnob.x);
        CHECK (layout.panReadout.x >= layout.panKnob.right());
        CHECK (layout.panKnob.bottom() <= layout.fader.y);
    }

    timeline.width = 108;
    for (const int height : { 370, 410 })
        for (const bool gateEngaged : { false, true })
        {
            timeline.height = height;
            timeline.gateEngaged = gateEngaged;
            const auto layout = layoutChannel (timeline);
            CHECK_FALSE (layout.eqCompactPill.isEmpty());
            CHECK (layout.eqGraph.isEmpty());
            CHECK (layout.fader.h >= 56);
            CHECK (layout.inputMeter.h >= 32);
            CHECK (layout.inputMeter.centreX() == layout.peakReadout.centreX());
            for (const auto& assign : layout.busAssign)
            {
                CHECK_FALSE (assign.isEmpty());
                CHECK (assign.y >= layout.fader.y);
                CHECK (assign.bottom() <= layout.fader.bottom());
            }
        }

    // From the first height that shows the EQ preview, the preview leaves the
    // fader room to travel.
    int firstPreview = 0;
    for (const int width : { 96, 108, 126 })
        for (int height = 300; height <= 700; ++height)
            for (const bool expanded : { false, true })
                for (const bool gateEngaged : { false, true })
                {
                    timeline.width = width;
                    timeline.height = height;
                    timeline.eqControlsExpanded = expanded;
                    timeline.gateEngaged = gateEngaged;
                    const auto layout = layoutChannel (timeline);
                    if (! layout.eqHeaderShown || layout.eqPanelShown) continue;
                    if (firstPreview == 0 || height < firstPreview) firstPreview = height;
                    INFO (width << " x " << height << ", controls " << expanded << ", gate " << gateEngaged);
                    CHECK (layout.fader.h >= 56);
                }
    INFO ("the EQ preview shows from " << firstPreview << " px");
    CHECK (firstPreview > 0);
}

TEST_CASE ("Channel EQ groups each band below the filters in gain, frequency and Q or shape order",
           "[console][layout][eq]")
{
    for (const int width : { 110, 123, 161, 188 })
        for (const int selected : { -1, 0, 1, 2, 3 })
        {
            CAPTURE (width, selected);
            ChannelLayoutInput in;
            in.width = width;
            in.height = 871;
            in.compact = selected >= 0;
            in.compactEqBand = std::max (selected, 0);
            in.eqGraphShown = true;
            const auto l = layoutChannel (in);
            REQUIRE_FALSE (l.eqFilterArea.isEmpty());
            REQUIRE (l.eqFilterArea.bottom() <= l.eqBandArea.y);
            CHECK_FALSE (l.eqGraph.isEmpty());
            CHECK (l.eqGraph.bottom() <= l.eqFilterArea.y);
            CHECK (l.fader.h >= 90);
            CHECK (l.busAssign.back().bottom() <= l.autoMode.y);
            int edge = l.eqBandArea.x;
            for (const auto& caption : l.eqLegend)
            {
                CHECK_FALSE (caption.isEmpty());
                CHECK (holds (l.eqBandArea, caption));
                CHECK (caption.x >= edge);
                CHECK (caption.y == l.eqLegend[0].y);
                edge = caption.right();
            }
            int top = l.eqLegend[0].bottom();
            for (std::size_t b = 0; b < 4; ++b)
            {
                CAPTURE (b);
                const auto& label = l.eqBandLabel[b];
                CHECK_FALSE (label.isEmpty());
                CHECK (holds (l.eqBandArea, label));
                if (in.compact)
                {
                    CHECK (label.bottom() <= l.eqLegend[0].y);
                    if (b > 0) CHECK (label.right() <= l.eqBandLabel[b - 1].x);
                }
                if (in.compact && b != static_cast<std::size_t> (selected))
                {
                    CHECK (l.eqGain[b].isEmpty());
                    CHECK (l.eqFreq[b].isEmpty());
                    CHECK (l.eqQ[b].isEmpty());
                    CHECK (l.eqShape[b].isEmpty());
                    continue;
                }
                const auto& gain = l.eqGain[b];
                CHECK (gain.y >= top);
                if (! in.compact)
                {
                    CHECK (label.y == gain.y);
                    CHECK (label.h == gain.h);
                    CHECK (label.right() <= gain.x);
                }
                const bool mid = b == 1 || b == 2;
                CHECK ((mid ? l.eqShape : l.eqQ)[b].isEmpty());
                const Rect cells[] { gain, l.eqFreq[b], (mid ? l.eqQ : l.eqShape)[b] };
                int left = l.eqBandArea.x;
                for (std::size_t i = 0; i < 3; ++i)
                {
                    const auto& cell = cells[i];
                    CHECK (holds (l.eqBandArea, cell));
                    CHECK (cell.x >= left);
                    CHECK (cell.y == gain.y);
                    CHECK (cell.h == gain.h);
                    CHECK (cell.centreX() == l.eqLegend[i].centreX());
                    CHECK (std::min (cell.w, cell.h - kEqReadoutHeight) >= 28);
                    left = cell.right();
                }
                top = gain.bottom();
            }
        }
}

TEST_CASE ("Strip layout: a bus strip lays out where the JUCE strip did", "[console][layout]")
{
    REQUIRE (kBusGolden.size() >= 6);
    for (const auto& golden : kBusGolden)
    {
        INFO (golden.input.width << "x" << golden.input.height << (golden.input.compact ? " compact" : ""));
        expectRects (layoutBus (golden.input), golden.rects);
    }
}

TEST_CASE ("Strip layout: the master strip and its tape module lay out where the record puts them",
           "[console][layout]")
{
    REQUIRE (kMasterGolden.size() >= 6);
    bool sawTapeControls = false;
    for (const auto& golden : kMasterGolden)
    {
        INFO (golden.input.width << "x" << golden.input.height << (golden.input.compact ? " compact" : "")
                                 << (golden.input.tapeExpanded ? " tape expanded" : ""));
        const auto layout = layoutMaster (golden.input);
        CHECK (layout.tapeExpandShown == golden.expandShown);
        CHECK (layout.tapeExpandEnabled == golden.expandEnabled);
        CHECK (layout.tapeControlsShown == golden.controlsShown);
        sawTapeControls = sawTapeControls || golden.controlsShown;
        expectRects (layout, golden.rects);
    }
    CHECK (sawTapeControls);
}

TEST_CASE ("Strip layout: the master's TAPE header holds both deck selectors with the tape open or folded",
           "[console][layout]")
{
    CHECK (MasterLayoutInput {}.tapeExpanded);
    for (const auto& golden : kMasterGolden)
    {
        const auto& in = golden.input;
        INFO (in.width << "x" << in.height << (in.compact ? " compact" : "")
                       << (in.tapeExpanded ? " tape expanded" : ""));
        for (const bool expanded : { true, false })
        {
            auto input = in;
            input.tapeExpanded = expanded;
            const auto l = layoutMaster (input);
            if (in.compact)
            {
                CHECK (l.tapeSwiss.isEmpty());
                CHECK (l.tapeAmerican.isEmpty());
                continue;
            }
            REQUIRE_FALSE (l.tapeSwiss.isEmpty());
            REQUIRE_FALSE (l.tapeAmerican.isEmpty());
            CHECK (holds (l.tapeArea, l.tapeSwiss));
            CHECK (holds (l.tapeArea, l.tapeAmerican));
            CHECK (l.tapeHeader.centreY() == l.tapeSwiss.centreY());
            CHECK (l.tapeHeader.centreY() == l.tapeAmerican.centreY());
            CHECK (l.tapeHeader.right() <= l.tapeSwiss.x);
            CHECK (l.tapeSwiss.right() <= l.tapeAmerican.x);
            CHECK (l.tapeAmerican.right() <= l.tapeExpand.x);
            if (l.tapeControlsShown)
            {
                CHECK (l.tapeControls.y >= l.tapeHeader.bottom());
                CHECK (l.tapeSpeed.knob.w <= l.tapeInput.knob.w);
                CHECK (l.tapeSpeed.knob.centreX() == l.tapeInput.knob.centreX());
            }
            CHECK (l.tapeControlsShown == (expanded && l.tapeExpandEnabled));
        }
    }

    MasterLayoutInput bare { 172, 1144 };
    bare.hasTapeControls = false;
    const auto l = layoutMaster (bare);
    CHECK (l.tapeSwiss.isEmpty());
    CHECK (l.tapeAmerican.isEmpty());
    CHECK (l.tapeExpand.isEmpty());
}

TEST_CASE ("Strip layout: a strip's section header labels start at one x right of every header's light",
           "[console][layout]")
{
    // A header's left fifth is its light half, as the pills split their clicks.
    const auto check = [] (int labelX, std::initializer_list<Rect> headers)
    {
        int shown = 0;
        for (const auto& header : headers)
        {
            if (header.isEmpty()) continue;
            ++shown;
            INFO ("header " << str (header));
            CHECK (labelX > header.x + static_cast<int> (std::lround (static_cast<float> (header.w) * 0.2f)));
            CHECK (labelX < header.right() - 20);
        }
        CHECK (shown >= 2);
    };
    for (const auto& golden : kChannelGolden)
    {
        INFO (describe (golden.input));
        const auto l = layoutChannel (golden.input);
        check (l.headerLabelX, { l.eqCompactPill, l.eqHeader, l.compCompactPill, l.compHeader, l.auxCompactPill });
    }
    for (const auto& golden : kBusGolden)
    {
        const auto l = layoutBus (golden.input);
        check (l.headerLabelX, { l.eqCompactPill, l.eqHeader, l.compCompactPill, l.compHeader });
    }
    for (const auto& golden : kMasterGolden)
    {
        const auto l = layoutMaster (golden.input);
        const auto& tape = golden.input.compact ? l.tapeCompactPill : l.tapeHeader;
        const auto& eq = golden.input.compact ? l.eqCompactPill : l.eqHeader;
        const auto& comp = golden.input.compact ? l.compCompactPill : l.compHeader;
        CHECK (l.headerLabelX == headerLabelX ({ tape }));
        for (const auto& header : { eq, comp, tape })
        {
            CHECK (l.headerLabelX > header.x);
            CHECK (l.headerLabelX < header.right() - 20);
        }
    }

    // The EQ header loses its right end to the graph switch, so the COMP header's
    // light half reaches further and sets the strip's label x.
    ChannelLayoutInput regular;
    regular.width = 169;
    regular.height = 1144;
    regular.eqGraphShown = true;
    const auto l = layoutChannel (regular);
    REQUIRE_FALSE (l.eqToggle.isEmpty());
    const int compLight = static_cast<int> (std::lround (static_cast<float> (l.compHeader.w) * 0.2f));
    CHECK (l.headerLabelX == l.compHeader.x + compLight + 3);
}

TEST_CASE ("Strip layout: the console's frames page the channels and anchor the buses and master",
           "[console][layout]")
{
    static constexpr int kTracks = duskstudio::SessionLayout::kNumTracks;
    static constexpr int kHeight = 900;
    const int width = duskstudio::consolelayout::allTracksContentWidth() - 200;
    const auto fit = duskstudio::consolelayout::channelFitForWidth (width);
    REQUIRE (fit.channels < kTracks);
    const int pages = duskstudio::consolelayout::screenPageCountForWidth (width);
    REQUIRE (pages >= 2);

    const auto firstPage = layoutConsoleFrames ({ width, kHeight, 0, false });
    const auto geometry = duskstudio::consolelayout::makeStripGeometry (width, fit.channels, fit.channels, fit.density);
    CHECK (firstPage.channel[0] == Rect { geometry.contentLeft, 6, geometry.channelWidth, kHeight - 12 });
    for (int t = 0; t < kTracks; ++t)
        CHECK (firstPage.shown[(size_t) t] == (t < fit.channels));

    for (int b = 1; b < duskstudio::SessionLayout::kNumBuses; ++b)
        CHECK (firstPage.bus[(size_t) b].x == firstPage.bus[(size_t) b - 1].right() + geometry.stripGap);
    CHECK (firstPage.bus[0].x == geometry.busColumnLeft);
    CHECK (firstPage.master.x == firstPage.bus.back().right() + geometry.sectionGap);
    CHECK (firstPage.master.w == geometry.masterWidth);

    const auto lastPage = layoutConsoleFrames ({ width, kHeight, pages - 1, false });
    const int first = (pages - 1) * fit.channels;
    REQUIRE (first < kTracks);
    CHECK (lastPage.shown[(size_t) first]);
    CHECK (lastPage.channel[(size_t) first].w == firstPage.channel[0].w);
    CHECK (lastPage.channel[(size_t) first].x == firstPage.channel[0].x);
    CHECK_FALSE (lastPage.shown[0]);
    CHECK (lastPage.master == firstPage.master);

    const auto all = layoutConsoleFrames ({ duskstudio::consolelayout::allTracksContentWidth(), kHeight, 0, true });
    for (int t = 0; t < kTracks; ++t)
        CHECK (all.shown[(size_t) t]);
    CHECK (all.channel.back().right() <= all.bus[0].x);
}

TEST_CASE ("Strip layout: a view too narrow for a page of full-face strips scrolls across one instead",
           "[console][layout]")
{
    namespace cl = duskstudio::consolelayout;
    static constexpr int kTracks = duskstudio::SessionLayout::kNumTracks;
    static constexpr int kHeight = 900;
    for (const int window : { 1200, 1280, 1424, 1920, 2560 })
        for (const float scale : { 1.0f, 1.5f, 2.0f })
        {
            const int view = static_cast<int> ((static_cast<float> (window) - 2.0f * cl::kMainPadding) / scale);
            INFO (window << " px window at " << scale << "x: a console view " << view << " design px wide");
            const int content = consoleContentWidth (view);
            CHECK (content >= view);
            CHECK (cl::screenPageCountForWidth (content) == cl::screenPageCountForWidth (view));
            const auto asJuce = layoutConsoleFrames ({ view, kHeight, 0, view >= cl::allTracksContentWidth() });
            if (asJuce.channelWidth >= cl::kFullFaceChannelWidth)
                CHECK (content == view);
            else
                CHECK (layoutConsoleFrames ({ content - 1, kHeight, 0, false }).channelWidth < cl::kFullFaceChannelWidth);

            const int pages = cl::screenPageCountForWidth (view);
            const bool showAll = content >= cl::allTracksContentWidth();
            for (const int page : { 0, pages - 1 })
            {
                const auto frames = layoutConsoleFrames ({ content, kHeight, page, showAll });
                CHECK (frames.channelWidth >= cl::kFullFaceChannelWidth);
                int lastRight = 0;
                for (int t = 0; t < kTracks; ++t)
                    if (frames.shown[(size_t) t])
                    {
                        CHECK (frames.channel[(size_t) t].w == frames.channelWidth);
                        lastRight = std::max (lastRight, frames.channel[(size_t) t].right());
                    }
                CHECK (lastRight > 0);
                CHECK (lastRight + cl::kSectionGap <= frames.bus[0].x);
                for (const auto& bus : frames.bus)
                    CHECK (bus.w >= cl::kMinBusWidth);
                CHECK (frames.master.w >= cl::kMinMasterWidth);
                CHECK (frames.master.right() <= content - cl::kComponentInset);
            }
        }
}

TEST_CASE ("Strip layout: the console's scroll stays inside its content and brings a frame into view",
           "[console][layout]")
{
    using Catch::Matchers::WithinAbs;
    static constexpr float kContent = 1378.0f, kView = 700.0f;
    CHECK_THAT (clampConsoleScroll (-10.0f, kContent, kView), WithinAbs (0.0f, 1.0e-4));
    CHECK_THAT (clampConsoleScroll (5000.0f, kContent, kView), WithinAbs (kContent - kView, 1.0e-4));
    CHECK_THAT (clampConsoleScroll (120.0f, kContent, kView), WithinAbs (120.0f, 1.0e-4));
    CHECK_THAT (clampConsoleScroll (120.0f, kContent, kContent + 10.0f), WithinAbs (0.0f, 1.0e-4));
    CHECK_THAT (clampConsoleScroll (std::numeric_limits<float>::quiet_NaN(), kContent, kView),
                WithinAbs (0.0f, 1.0e-4));

    const Rect strip { 320, 6, 154, 888 };
    CHECK_THAT (consoleScrollToShow (0.0f, kView, strip), WithinAbs (0.0f, 1.0e-4));
    CHECK_THAT (consoleScrollToShow (400.0f, kView, strip), WithinAbs (314.0f, 1.0e-4));
    const Rect master { 1200, 6, 172, 888 };
    CHECK_THAT (consoleScrollToShow (0.0f, kView, master), WithinAbs (1378.0f - kView, 1.0e-4));
    CHECK_THAT (consoleScrollToShow (0.0f, 100.0f, master), WithinAbs (1194.0f, 1.0e-4));
}

TEST_CASE ("Strip layout: a short fader's scale keeps 0 dB and its ends first and leaves off labels that would overlap",
           "[console][layout]")
{
    static constexpr std::size_t kZero = 2, kTop = 0, kFloor = kFaderScaleDb.size() - 1;
    REQUIRE_THAT (kFaderScaleDb[kZero], Catch::Matchers::WithinAbs (0.0, 1.0e-6));

    std::vector<int> heights;
    for (int height = 300; height <= 1400; ++height)
        for (const bool compact : { false, true })
        {
            for (const bool mixing : { false, true })
            {
                ChannelLayoutInput channel;
                channel.width = 116;
                channel.height = height;
                channel.compact = compact;
                channel.mixing = mixing;
                heights.push_back (layoutChannel (channel).fader.h);
            }
            heights.push_back (layoutBus ({ 172, height, compact }).fader.h);
        }
    std::sort (heights.begin(), heights.end());
    heights.erase (std::unique (heights.begin(), heights.end()), heights.end());
    heights.erase (heights.begin(), std::upper_bound (heights.begin(), heights.end(), 0));

    for (const float scale : { 1.0f, 1.5f, 2.0f })
        for (const int height : heights)
        {
            INFO (height << " px fader at " << scale << "x");
            const auto kept = faderScaleLabels (height, scale);
            CHECK (kept[kZero]);
            if (height >= 130)
            {
                CHECK (kept[kTop]);
                CHECK (kept[kFloor]);
            }
            float lastBottom = -1.0e9f;
            for (std::size_t tick = 0; tick < kept.size(); ++tick)
            {
                if (! kept[tick]) continue;
                const auto span = faderScaleLabelSpan (tick, height, scale);
                INFO ("label " << kFaderScaleDb[tick] << " dB");
                CHECK (span.top >= lastBottom + scale);
                lastBottom = span.bottom;
            }
        }

    const auto tall = faderScaleLabels (heights.back(), 1.0f);
    CHECK (std::all_of (tall.begin(), tall.end(), [] (bool keep) { return keep; }));
}
