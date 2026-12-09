#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "ui/mastering/MasteringPageModel.h"

using namespace duskstudio::mastering;
using Catch::Matchers::WithinAbs;

namespace
{
bool same (const Rect& r, int x, int y, int w, int h)
{
    return r.x == x && r.y == y && r.w == w && r.h == h;
}

std::size_t index (Module module)
{
    return static_cast<std::size_t> (module);
}
} // namespace

// The rectangles are what the JUCE page's resized() laid out at the same sizes.
TEST_CASE ("The mastering page lays out its top bar, waveform and modules", "[mastering][layout]")
{
    SECTION ("wide enough for the four modules side by side")
    {
        const auto page = layoutPage (1600, 900);
        CHECK (same (page.load, 12, 12, 110, 28));
        CHECK (same (page.loadLatest, 126, 12, 180, 28));
        CHECK (same (page.exportMaster, 314, 12, 150, 28));
        CHECK (same (page.source, 476, 12, 1112, 28));

        CHECK (same (page.rewind.bounds, 12, 48, 50, 36));
        CHECK (same (page.play.bounds, 66, 48, 70, 36));
        CHECK (same (page.stop.bounds, 140, 48, 70, 36));
        CHECK (same (page.clock.bounds, 226, 48, 140, 36));
        CHECK (same (page.target.bounds, 1348, 48, 240, 36));
        CHECK (same (page.targetCaption.bounds, 1304, 48, 40, 36));
        CHECK (same (page.resetLoudness.bounds, 1236, 48, 56, 36));
        CHECK (same (page.integrated.bounds, 1104, 48, 122, 36));
        CHECK (same (page.shortTerm.bounds, 1008, 48, 96, 36));
        CHECK (same (page.momentary.bounds, 912, 48, 96, 36));
        CHECK (same (page.truePeak.bounds, 804, 48, 108, 36));
        CHECK (same (page.gainReduction.bounds, 587, 48, 205, 36));
        CHECK (page.gainReduction.shown);
        CHECK (same (page.loudnessCluster, 800, 46, 430, 40));

        CHECK (same (page.waveform, 12, 92, 1576, 90));
        CHECK_FALSE (page.compact);
        CHECK (page.compactPicker.isEmpty());
        CHECK (same (page.modules[index (Module::eq)], 12, 188, 435, 700));
        CHECK (same (page.modules[index (Module::comp)], 455, 188, 527, 700));
        CHECK (same (page.modules[index (Module::limiter)], 990, 188, 289, 700));
        CHECK (same (page.modules[index (Module::phase)], 1287, 188, 301, 700));
    }

    SECTION ("too narrow: one module at a time under the picker, and the row runs out")
    {
        const auto page = layoutPage (1000, 700);
        CHECK (page.compact);
        CHECK (same (page.compactPicker, 12, 188, 976, 24));
        for (const auto& module : page.modules)
            CHECK (same (module, 12, 218, 976, 470));

        CHECK (same (page.momentary.bounds, 366, 48, 42, 36));
        CHECK_FALSE (page.truePeak.shown);
        CHECK_FALSE (page.gainReduction.shown);
        CHECK (page.loudnessCluster.isEmpty());
    }

    SECTION ("narrower still: the transport takes the whole row")
    {
        const auto page = layoutPage (300, 600);
        CHECK (same (page.clock.bounds, 226, 48, 62, 36));
        for (const auto* placed : { &page.target, &page.targetCaption, &page.resetLoudness, &page.integrated })
            CHECK_FALSE (placed->shown);
    }

    SECTION ("the side-by-side threshold")
    {
        CHECK (sideBySideWindowWidth (0) == 2 * kPageInset + kSideBySideMin);
        CHECK_FALSE (layoutPage (sideBySideWindowWidth (0), 800).compact);
        CHECK (layoutPage (sideBySideWindowWidth (0) - 1, 800).compact);
    }
}

// The modules' windows draw over the page, so a tooltip that reached them would be
// hidden under them.
TEST_CASE ("The mastering page puts a tooltip at its control, clear of the modules", "[mastering][layout]")
{
    SECTION ("under the control where it fits above the modules")
    {
        const auto page = layoutPage (1600, 900);
        CHECK (same (tooltipBox (page, page.target.bounds, 312, 90, 1600, 900), 1288, 88, 312, 90));
        CHECK (same (tooltipBox (page, page.resetLoudness.bounds, 200, 30, 1600, 900), 1236, 88, 200, 30));
    }

    SECTION ("over the compact picker, whose module sits right under it")
    {
        const auto page = layoutPage (1000, 700);
        CHECK (same (tooltipBox (page, page.compactPicker, 300, 30, 1000, 700), 12, 154, 300, 30));
    }

    SECTION ("under the control when over it would leave the page")
    {
        const auto page = layoutPage (1000, 700);
        CHECK (same (tooltipBox (page, page.load, 300, 200, 1000, 700), 12, 44, 300, 200));
    }
}

TEST_CASE ("The mastering page's readouts and loudness cells", "[mastering]")
{
    CHECK (clockText (48000 * 61 + 24000, 48000.0) == "01:01.500");
    CHECK (clockText (12345, 0.0) == "00:00.000");
    CHECK (gainReductionText (-1.3f, -0.5f) == "Comp GR  -1.3 dB    Lim GR  -0.5 dB");
    CHECK (loudnessText ("I", -14.04f) == "I  -14.0 LUFS");
    CHECK (loudnessText ("M", -100.0f) == "M   - LUFS");
    CHECK (truePeakText (-0.3f) == "TP  -0.3 dBTP");
    CHECK (truePeakText (-120.0f) == "TP - dBTP");

    CHECK (targetLabel (0) == "Off");
    CHECK (targetLabel (1) == "Spotify / YouTube / Tidal  (-14 LUFS / -1 dBTP)");
    CHECK (targetLabel (99) == "Broadcast (EBU R128)  (-23 LUFS / -1 dBTP)");

    CHECK (integratedCellColour (0, -14.0f) == kCellIntegrated);
    CHECK (integratedCellColour (1, kNoReading) == kCellIntegrated);
    CHECK (integratedCellColour (1, -14.3f) == kCellGreen);
    CHECK (integratedCellColour (1, -15.5f) == kCellYellow);
    CHECK (integratedCellColour (1, -17.0f) == kCellRed);
    CHECK (truePeakCellColour (0, 3.0f) == kCellNeutral);
    CHECK (truePeakCellColour (1, -1.0f) == kCellGreen);
    CHECK (truePeakCellColour (1, -0.5f) == kCellRed);
}

TEST_CASE ("The mastering page's source line", "[mastering]")
{
    const std::filesystem::path mix = std::filesystem::u8path ("/music/Song/Mixes/mix.wav");
    CHECK (sourceText ({}, true, mix, mix.u8string()) == "mix.wav  (Mixes/)");
    CHECK (sourceText ("/tmp/bad.wav", true, mix, mix.u8string()) == "Failed to load: /tmp/bad.wav");
    CHECK (sourceText ({}, false, {}, "/gone/mix.wav") == "Failed to load: /gone/mix.wav");
    CHECK (sourceText ({}, false, {}, {}) == kNoMixLoaded);
}

TEST_CASE ("The mastering waveform seeks, places its playhead and spaces its ruler", "[mastering]")
{
    const auto plot = waveformPlot ({ 12, 92, 1576, 90 });
    CHECK (same (plot, 16, 96, 1568, 82));

    CHECK (seekFrame (plot.x, plot, 1000) == 0);
    CHECK (seekFrame (plot.x + plot.w / 2, plot, 1000) == 500);
    CHECK (seekFrame (plot.x - 50, plot, 1000) == 0);
    CHECK (seekFrame (plot.right() + 50, plot, 1000) == 1000);
    CHECK (seekFrame (plot.x + 10, Rect {}, 1000) == 0);

    CHECK (playheadX (plot, 0, 48000.0, 10.0) == plot.x);
    CHECK (playheadX (plot, 240000, 48000.0, 10.0) == plot.x + plot.w / 2);
    CHECK (playheadX (plot, 48000 * 20, 48000.0, 10.0) == plot.right());
    CHECK (playheadX (plot, 48000, 0.0, 10.0) == plot.x);

    CHECK_THAT (rulerStep (9.0), WithinAbs (1.0, 1e-9));
    CHECK_THAT (rulerStep (25.0), WithinAbs (5.0, 1e-9));
    CHECK_THAT (rulerStep (3000.0), WithinAbs (300.0, 1e-9));
    CHECK_THAT (rulerStep (5000.0), WithinAbs (30.0, 1e-9));
    CHECK (rulerText (125.0) == "2:05");
}
