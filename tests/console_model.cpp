#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/CompModeMap.h"
#include "ui/BankMapping.h"
#include "ui/ConsoleLayout.h"
#include "ui/console/CompFacePalette.h"
#include "ui/console/ConsoleController.h"
#include "ui/console/ConsoleModel.h"
#include "ui/console/ConsoleParameters.h"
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
        rig.controller.submit ({ Command::Kind::setUserCompact, 0, true });
        rig.log.push_back ("focus done");
    };
    hooks.compactChanged = [&rig] { rig.log.push_back (rig.model.userCompact ? "compact on" : "compact off"); };
    rig.controller.setHooks (std::move (hooks));

    rig.controller.submit ({ Command::Kind::focusStrip, 0, true });
    CHECK (rig.log == std::vector<std::string> { "focus", "focus done", "compact on" });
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
    CHECK (rig.log == std::vector<std::string> { "compact" });
}

TEST_CASE ("Console controller: gate controls clamp per track and engage independently", "[console][model][gate]")
{
    Rig rig;
    using Kind = Parameter::Kind;
    const Parameter active { Kind::gateEnabled, 1 };
    const Parameter threshold { Kind::gateThresholdDb, 1 };
    const Parameter attack { Kind::gateAttackMs, 1 };
    const Parameter release { Kind::gateReleaseMs, 1 };
    const auto& gate = rig.session->track (1).strip;

    rig.controller.submit (Command::setParameterOf (threshold, -150.0f));
    rig.controller.submit (Command::setParameterOf (attack, 2.5f));
    rig.controller.submit (Command::setParameterOf (release, 9999.0f));
    CHECK_THAT (readParameter (*rig.session, threshold), WithinAbs (StripGate::kMinThresholdDb, 1e-6));
    CHECK_THAT (readParameter (*rig.session, attack), WithinAbs (2.5f, 1e-6));
    CHECK_THAT (readParameter (*rig.session, release), WithinAbs (StripGate::kMaxReleaseMs, 1e-6));
    CHECK_FALSE (gate.gateEnabled.load());

    rig.controller.submit (Command::setParameterOf (active, 1.0f));
    CHECK (gate.gateEnabled.load());
    CHECK_FALSE (rig.session->track (0).strip.gateEnabled.load());
    CHECK_THAT (rig.session->track (0).strip.gateThresholdDb.load(),
                WithinAbs (StripGate::kDefaultThresholdDb, 1e-6));

    CHECK_FALSE (applyParameter (*rig.session, attack, std::numeric_limits<float>::quiet_NaN()));
    CHECK_FALSE (applyParameter (*rig.session, { Kind::gateEnabled, -1 }, 1.0f));
    rig.controller.submit (Command::setParameterOf (active, 0.0f));
    CHECK_FALSE (gate.gateEnabled.load());
    CHECK_THAT (gate.gateAttackMs.load(), WithinAbs (2.5f, 1e-6));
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

TEST_CASE ("Console model: a strip's gain reduction reads the session's meter and rests while bypassed",
           "[console][model]")
{
    Rig rig;
    auto& track = rig.session->track (1);
    track.meterInputDb.store (-10.0f);
    track.meterGrDb.store (-6.0f);

    track.strip.compEnabled.store (true);
    rig.tick();
    const auto& shown = rig.model.channel (1);
    CHECK_FALSE (shown.compBypassed);
    CHECK (shown.grTenths == 60);

    track.strip.compEnabled.store (false);
    rig.tick();
    CHECK (shown.compBypassed);
    CHECK (shown.grTenths == 0);
}

TEST_CASE ("Console model: the gain reduction reading's ballistics, gate and rest", "[console][model][comp]")
{
    ReductionReading reading;
    reading.step (-10.0f, -6.0f, true);
    CHECK_THAT (reading.inputDb, WithinAbs (-10.0, 1.0e-6));
    CHECK_THAT (reading.grDb, WithinAbs (-6.0, 1.0e-6));

    SECTION ("a falling input releases at 0.15 a step, a falling reduction at 0.18")
    {
        reading.step (-30.0f, 0.0f, true);
        CHECK_THAT (reading.inputDb, WithinAbs (-13.0, 1.0e-5));
        CHECK_THAT (reading.grDb, WithinAbs (-4.92, 1.0e-5));
        reading.step (-30.0f, -9.0f, true);
        CHECK_THAT (reading.grDb, WithinAbs (-9.0, 1.0e-6));
    }
    SECTION ("an input that has released below -50 dB, or a bypass, rests the reading")
    {
        ReductionReading quiet;
        quiet.step (-60.0f, -6.0f, true);
        CHECK_THAT (quiet.grDb, WithinAbs (0.0, 1.0e-9));
        reading.step (-10.0f, -6.0f, false);
        CHECK_THAT (reading.grDb, WithinAbs (0.0, 1.0e-9));
    }
    SECTION ("a reduction released past -0.05 dB snaps to rest")
    {
        ReductionReading resting;
        resting.step (-10.0f, -0.06f, true);
        CHECK_THAT (resting.grDb, WithinAbs (-0.06, 1.0e-6));
        resting.step (-10.0f, 0.0f, true);
        CHECK_THAT (resting.grDb, WithinAbs (0.0, 1.0e-9));
    }
    SECTION ("a non-finite input reads as -100 dB, a non-finite reduction as none")
    {
        reading.step (std::numeric_limits<float>::infinity(), -6.0f, true);
        CHECK_THAT (reading.inputDb, WithinAbs (-23.5, 1.0e-5));
        reading.step (-10.0f, std::numeric_limits<float>::quiet_NaN(), true);
        CHECK_THAT (reading.grDb, WithinAbs (0.0, 1.0e-9));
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
    auto& track = rig.session->track (5);
    auto& strip = track.strip;
    auto& bus = rig.session->bus (0).strip;
    auto& master = rig.session->master();
    for (auto* lane : { &track.automationLanes[0], &bus.automationLanes[0], &master.automationLanes[0] })
        lane->publishPoints ({{ 0, 0.5f }});
    for (auto* mode : { &track.automationMode, &bus.automationMode, &master.automationMode })
        mode->store (static_cast<int> (AutomationMode::Read));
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

    for (auto* mode : { &track.automationMode, &bus.automationMode, &master.automationMode })
        mode->store (static_cast<int> (AutomationMode::Touch));
    strip.surfaceFaderTouched.store (true);
    bus.faderTouched.store (true);
    master.faderTouched.store (true);
    strip.faderDb.store (-9.0f);
    bus.faderDb.store (-4.0f);
    master.faderDb.store (-2.0f);
    rig.tick();
    CHECK_THAT (shown.faderDb, WithinAbs (-9.0, 1.0e-6));
    CHECK_THAT (rig.model.bus (0).faderDb, WithinAbs (-4.0, 1.0e-6));
    CHECK_THAT (rig.model.master().faderDb, WithinAbs (-2.0, 1.0e-6));

    strip.surfaceFaderTouched.store (false);
    bus.faderTouched.store (false);
    master.faderTouched.store (false);
    track.automationLanes[0].publishPoints ({});
    master.automationMode.store (static_cast<int> (AutomationMode::Write));
    rig.tick();
    CHECK_THAT (shown.faderDb, WithinAbs (-9.0, 1.0e-6));
    CHECK_THAT (rig.model.bus (0).faderDb, WithinAbs (-3.0, 1.0e-6));
    CHECK_THAT (rig.model.master().faderDb, WithinAbs (-2.0, 1.0e-6));
}
