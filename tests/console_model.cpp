#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/CompModeMap.h"
#include "ui/BankMapping.h"
#include "ui/ConsoleLayout.h"
#include "ui/console/CompFacePalette.h"
#include "ui/console/ConsoleController.h"
#include "ui/console/ConsoleModel.h"
#include "ui/console/VuNeedle.h"

#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;

namespace
{
// Narrow enough that a page holds the minimum three strips, so there are eight pages.
constexpr int kNarrowWidth = 1000;

struct Rig
{
    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    ConsoleController controller { *session, model, transport, [] { return 48000.0; } };
    std::vector<std::string> log;
    Clock::time_point now = Clock::now();

    Rig()
    {
        model.setWidth (kNarrowWidth);
        ConsoleHooks hooks;
        hooks.pageMoved = [this] { log.push_back ("page " + std::to_string (model.page())); };
        hooks.focusMoved = [this] (int track, bool select)
        { log.push_back ("focus " + std::to_string (track) + (select ? " select" : "")); };
        hooks.compactChanged = [this] { log.push_back ("compact"); };
        hooks.mixingChanged = [this] { log.push_back ("mixing"); };
        controller.setHooks (std::move (hooks));
    }

    void tick (int times = 1)
    {
        for (int i = 0; i < times; ++i)
        {
            now += std::chrono::milliseconds (33);
            controller.tick (now);
        }
    }
};
} // namespace

TEST_CASE ("Console controller: a page press publishes the hardware bank holding the page", "[console][model]")
{
    Rig rig;
    REQUIRE (rig.model.pageStride() == 3);
    REQUIRE (rig.model.pageCount() == 8);

    rig.controller.submit ({ Command::Kind::selectPage, 3 });
    CHECK (rig.model.page() == 3);
    CHECK (rig.session->activeBank.load() == hardwareBankForScreenBank (3, 3));
    CHECK (rig.session->mcu.bank.load() == hardwareBankForScreenBank (3, 3));
    CHECK (rig.log == std::vector<std::string> { "page 3" });

    // Naming the page already on screen moves nothing.
    rig.controller.submit ({ Command::Kind::selectPage, 3 });
    CHECK (rig.log.size() == 1);
}

TEST_CASE ("Console controller: a surface Bank press moves the page on the next tick", "[console][model]")
{
    Rig rig;
    rig.session->mcu.bank.store (2);
    rig.tick();
    CHECK (rig.model.page() == screenBankForHardwareBank (2, 3, 8));
    CHECK (rig.session->activeBank.load() == 2);
    CHECK (rig.log == std::vector<std::string> { "page " + std::to_string (rig.model.page()) });
}

TEST_CASE ("Console controller: focus brings its page into view, then reports", "[console][model]")
{
    Rig rig;
    rig.controller.submit ({ Command::Kind::focusStrip, 10, true });
    CHECK (rig.model.focusedStrip() == 10);
    CHECK (rig.model.page() == 3);
    CHECK (rig.log == std::vector<std::string> { "page 3", "focus 10 select" });

    rig.log.clear();
    rig.controller.submit ({ Command::Kind::moveFocus, 1 });
    CHECK (rig.model.focusedStrip() == 11);
    CHECK (rig.log == std::vector<std::string> { "focus 11 select" });

    rig.controller.submit ({ Command::Kind::moveFocus, 40 });
    CHECK (rig.model.focusedStrip() == SessionLayout::kNumTracks - 1);

    rig.log.clear();
    rig.controller.submit ({ Command::Kind::focusStrip, SessionLayout::kNumTracks, true });
    CHECK (rig.model.focusedStrip() == SessionLayout::kNumTracks - 1);
    CHECK (rig.log.empty());

    SECTION ("with every strip on screen the page stays")
    {
        rig.model.setWidth (consolelayout::allTracksContentWidth());
        rig.controller.submit ({ Command::Kind::focusStrip, 2, false });
        CHECK (rig.log == std::vector<std::string> { "focus 2" });
    }
}

TEST_CASE ("Console controller: a command a hook submits runs after the one that raised it",
           "[console][model]")
{
    Rig rig;
    ConsoleHooks hooks;
    hooks.focusMoved = [&rig] (int, bool)
    {
        rig.log.push_back ("focus");
        rig.controller.submit ({ Command::Kind::setMixing, 0, true });
        rig.log.push_back ("focus done");
    };
    hooks.mixingChanged = [&rig] { rig.log.push_back (rig.model.mixing ? "mixing on" : "mixing off"); };
    rig.controller.setHooks (std::move (hooks));

    rig.controller.submit ({ Command::Kind::focusStrip, 0, true });
    CHECK (rig.log == std::vector<std::string> { "focus", "focus done", "mixing on" });
}

TEST_CASE ("Console controller: the mode flags land in the model and tell the view", "[console][model]")
{
    Rig rig;
    rig.controller.submit ({ Command::Kind::setUserCompact, 0, true });
    rig.controller.submit ({ Command::Kind::setMixing, 0, true });
    rig.controller.submit ({ Command::Kind::setTimelineShown, 0, true });
    CHECK (rig.model.userCompact);
    CHECK (rig.model.compact());
    CHECK (rig.model.mixing);
    CHECK (rig.model.timelineShown);
    CHECK (rig.log == std::vector<std::string> { "compact", "mixing" });
}

TEST_CASE ("Console controller: MIDI activity is read and cleared once a tick, and every insert refreshes",
           "[console][model]")
{
    Rig rig;
    std::vector<int> refreshed;
    ConsoleHooks hooks;
    hooks.refreshInsert = [&refreshed] (int track) { refreshed.push_back (track); };
    rig.controller.setHooks (std::move (hooks));

    rig.session->track (4).midiActivity.store (true);
    rig.tick();
    CHECK (rig.model.channel (4).midiActivity);
    CHECK_FALSE (rig.model.channel (3).midiActivity);
    CHECK_FALSE (rig.session->track (4).midiActivity.load());
    CHECK (refreshed.size() == (size_t) SessionLayout::kNumTracks);

    rig.tick();
    CHECK_FALSE (rig.model.channel (4).midiActivity);
    CHECK (refreshed.size() == 2 * (size_t) SessionLayout::kNumTracks);
}

TEST_CASE ("Console model: a channel meter follows the strip's source and holds a clip for a second",
           "[console][model]")
{
    Rig rig;
    auto& track = rig.session->track (0);
    track.meterOutLDb.store (-20.0f);
    track.meterOutRDb.store (-6.0f);
    track.meterInputDb.store (-40.0f);
    rig.tick();
    const auto& shown = rig.model.channel (0);
    CHECK_FALSE (shown.meterShowsInput);
    CHECK_FALSE (shown.meterStereo);
    // A mono output reads its hotter side.
    CHECK_THAT (shown.meterL.displayed, WithinAbs (-6.0, 1.0e-6));
    CHECK (std::strcmp (shown.peakReadout.text, "-6.0") == 0);

    track.recordArmed.store (true);
    rig.tick();
    CHECK (shown.meterShowsInput);
    rig.controller.submit ({ Command::Kind::setMixing, 0, true });
    rig.tick();
    CHECK_FALSE (shown.meterShowsInput);

    track.meterOutRDb.store (0.5f);
    rig.tick();
    CHECK (shown.clipLit);
    track.meterOutRDb.store (-30.0f);
    rig.tick (29);
    CHECK (shown.clipLit);
    rig.tick (2);
    CHECK_FALSE (shown.clipLit);

    track.mode.store ((int) Track::Mode::Stereo);
    track.meterOutRDb.store (-12.0f);
    rig.tick();
    CHECK (shown.meterStereo);
    CHECK_THAT (shown.meterR.peak, WithinAbs (-12.0, 1.0e-6));
    track.mode.store ((int) Track::Mode::Mono);
    rig.tick();
    CHECK_THAT (shown.meterR.peak, WithinAbs (-100.0, 1.0e-6));
}

TEST_CASE ("Console model: the compressor needle follows the face, the bypass and the plug-in's reading",
           "[console][model]")
{
    Rig rig;
    auto& track = rig.session->track (1);
    track.meterGrDb.store (-6.0f);

    track.strip.compEnabled.store (true);
    rig.tick();
    const auto& shown = rig.model.channel (1);
    const auto face = shown.compFace;
    CHECK_FALSE (shown.compBypassed);
    CHECK (shown.grTenths == 60);
    CHECK (shown.needleStep == compNeedleStep (face, false, -6.0f));

    ConsoleHooks hooks;
    hooks.needles.channel = [] (int index, CompressorFace) -> std::optional<float>
    { return index == 1 ? std::optional<float> (-3.0f) : std::nullopt; };
    rig.controller.setHooks (std::move (hooks));
    rig.tick();
    CHECK (shown.needleStep == compNeedleStep (face, false, -6.0f, -3.0f));

    track.strip.compEnabled.store (false);
    rig.tick();
    CHECK (shown.compBypassed);
    CHECK (shown.grTenths == 0);

    // A bypassed FET rests hard left whatever the meter says.
    CHECK (compNeedleStep (CompressorFace::fet, true, -12.0f, -12.0f) == 0);
    CHECK (compNeedleStep (CompressorFace::bus, false, -4.0f)
           == (int) std::lround (kCompNeedleSteps * compressorNeedlePosition (CompressorFace::bus, 4.0f)));
}

TEST_CASE ("Console model: the gain reduction column's ballistics, gate and rest", "[console][model][comp]")
{
    GrColumn column;
    column.step (-10.0f, -6.0f, true);
    CHECK_THAT (column.inputDb, WithinAbs (-10.0, 1.0e-6));
    CHECK_THAT (column.grDb, WithinAbs (-6.0, 1.0e-6));

    SECTION ("a falling input releases at 0.15 a step, a falling reduction at 0.18")
    {
        column.step (-30.0f, 0.0f, true);
        CHECK_THAT (column.inputDb, WithinAbs (-13.0, 1.0e-5));
        CHECK_THAT (column.grDb, WithinAbs (-4.92, 1.0e-5));
        column.step (-30.0f, -9.0f, true);
        CHECK_THAT (column.grDb, WithinAbs (-9.0, 1.0e-6));
    }
    SECTION ("an input that has released below -50 dB, or a bypass, rests the column")
    {
        GrColumn quiet;
        quiet.step (-60.0f, -6.0f, true);
        CHECK_THAT (quiet.grDb, WithinAbs (0.0, 1.0e-9));
        column.step (-10.0f, -6.0f, false);
        CHECK_THAT (column.grDb, WithinAbs (0.0, 1.0e-9));
    }
    SECTION ("a reduction released past -0.05 dB snaps to rest")
    {
        GrColumn resting;
        resting.step (-10.0f, -0.06f, true);
        CHECK_THAT (resting.grDb, WithinAbs (-0.06, 1.0e-6));
        resting.step (-10.0f, 0.0f, true);
        CHECK_THAT (resting.grDb, WithinAbs (0.0, 1.0e-9));
    }
    SECTION ("a non-finite input reads as -100 dB, a non-finite reduction as none")
    {
        column.step (std::numeric_limits<float>::infinity(), -6.0f, true);
        CHECK_THAT (column.inputDb, WithinAbs (-23.5, 1.0e-5));
        column.step (-10.0f, std::numeric_limits<float>::quiet_NaN(), true);
        CHECK_THAT (column.grDb, WithinAbs (0.0, 1.0e-9));
    }
}

TEST_CASE ("Console model: the VCA jewels read the plug-in's input against the threshold while the VCA is in",
           "[console][model][comp]")
{
    Rig rig;
    auto& strip = rig.session->track (1).strip;
    strip.compMode.store (comp::kVcaMode);
    strip.compEnabled.store (true);
    strip.comp.set (CompParamId::VcaThreshold, -27.0f);
    std::optional<float> input;
    const auto& shown = rig.model.channel (1);

    rig.tick();
    CHECK_FALSE (shown.vcaAboveThreshold.has_value());

    ConsoleHooks hooks;
    hooks.needles.vcaInput = [&input] (int track) { return track == 1 ? input : std::nullopt; };
    rig.controller.setHooks (std::move (hooks));
    rig.tick();
    CHECK_FALSE (shown.vcaAboveThreshold.has_value());

    input = -20.0f;
    rig.tick();
    REQUIRE (shown.vcaAboveThreshold.has_value());
    CHECK (*shown.vcaAboveThreshold);
    input = -27.0f;
    rig.tick();
    CHECK (shown.vcaAboveThreshold.value_or (false));
    input = -30.0f;
    rig.tick();
    REQUIRE (shown.vcaAboveThreshold.has_value());
    CHECK_FALSE (*shown.vcaAboveThreshold);

    input = std::numeric_limits<float>::quiet_NaN();
    rig.tick();
    CHECK_FALSE (shown.vcaAboveThreshold.has_value());

    input = -20.0f;
    strip.compEnabled.store (false);
    rig.tick();
    CHECK_FALSE (shown.vcaAboveThreshold.has_value());

    strip.compEnabled.store (true);
    strip.compMode.store (comp::kFetMode);
    rig.tick();
    CHECK_FALSE (shown.vcaAboveThreshold.has_value());
}

TEST_CASE ("Console model: a bus VU rises on the IEC law and settles on its reading", "[console][model]")
{
    Rig rig;
    auto& bus = rig.session->bus (2).strip;
    // 0 VU: the RMS level at the console's reference.
    bus.meterPostBusRmsL.store (std::pow (10.0f, ConsoleModel::kVuReferenceDbFs / 20.0f));
    bus.meterPostBusRmsR.store (0.0f);
    rig.tick();
    const auto& shown = rig.model.bus (2);
    CHECK_THAT (shown.vuDbL, WithinAbs (0.0, 1.0e-3));
    CHECK (shown.vuL.position > -1.0f);
    CHECK (shown.vuL.position < vuDbToAngleFrac (0.0f));

    rig.tick (90);
    CHECK_THAT (shown.vuL.position, WithinAbs (vuDbToAngleFrac (0.0f), 2.0e-3));
    CHECK_THAT (shown.vuR.position, WithinAbs (-1.0, 1.0e-6));
}

TEST_CASE ("Console model: the shown fader, pan, sends, mute and solo are the values the audio runs",
           "[console][model]")
{
    Rig rig;
    auto& strip = rig.session->track (5).strip;
    strip.liveFaderDb.store (-7.5f);
    strip.livePan.store (0.25f);
    strip.liveAuxSendDb[2].store (-12.0f);
    strip.liveMute.store (true);
    strip.liveSolo.store (true);
    rig.session->bus (0).strip.liveFaderDb.store (-3.0f);
    rig.session->master().liveFaderDb.store (-1.5f);
    rig.tick();

    const auto& shown = rig.model.channel (5);
    CHECK_THAT (shown.faderDb, WithinAbs (-7.5, 1.0e-6));
    CHECK_THAT (shown.pan, WithinAbs (0.25, 1.0e-6));
    CHECK_THAT (shown.auxSendDb[2], WithinAbs (-12.0, 1.0e-6));
    CHECK (shown.mute);
    CHECK (shown.solo);
    CHECK_THAT (rig.model.bus (0).faderDb, WithinAbs (-3.0, 1.0e-6));
    CHECK_THAT (rig.model.master().faderDb, WithinAbs (-1.5, 1.0e-6));
}
