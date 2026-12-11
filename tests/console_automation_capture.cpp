#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "TestTempDirectory.h"
#include "engine/McuProtocol.h"
#include "engine/McuReceiver.h"
#include "engine/Transport.h"
#include "session/SessionSerializer.h"
#include "session/SessionTemplates.h"
#include "session/TrackMove.h"
#include "ui/console/ConsoleController.h"
#include "ui/console/ConsoleModel.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;

namespace
{
constexpr double kRate = 48000.0;
// TOUCH's glide back to the earlier ride at kRate.
constexpr std::int64_t kTouchReturn = 4800;
constexpr int kTrack = 3;

constexpr AutomationParam kFader = AutomationParam::FaderDb;
constexpr AutomationParam kPan = AutomationParam::Pan;
constexpr AutomationParam kMute = AutomationParam::Mute;
constexpr AutomationParam kSolo = AutomationParam::Solo;
constexpr AutomationParam kSend2 = AutomationParam::AuxSend2;

struct CaptureRig
{
    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    std::optional<ConsoleController> controller;
    Clock::time_point now = Clock::now();

    CaptureRig() { controller.emplace (*session, model, transport, [] { return kRate; }); }

    void play() { transport.setState (Transport::State::Playing); }
    void stop() { transport.setState (Transport::State::Stopped); }
    // The audio thread finishing a block at this playhead.
    void at (std::int64_t samples) { transport.finishAudioBlock (samples); }
    void tick()
    {
        now += std::chrono::milliseconds (33);
        controller->tick (now);
    }

    void control (Strip strip, int index, AutomationParam param, Gesture gesture, float amount = 0.0f)
    {
        controller->submit (Command::setControlOf (strip, index, param, gesture, amount));
    }
    void set (int track, AutomationParam param, float amount)
    {
        control (Strip::channel, track, param, Gesture::value, amount);
    }

    AutomationLane& lane (int track, AutomationParam param)
    {
        return session->track (track).automationLanes[(size_t) param];
    }
    void setMode (int track, AutomationMode mode) { session->track (track).automationMode.store ((int) mode); }
};

// A discrete lane reads the value before a change at the change's own sample,
// so mute and solo are checked a sample after it.
float valueAt (const AutomationLane& lane, AutomationParam param, std::int64_t samples)
{
    return evaluateLane (lane.pointsConst(), samples, param);
}

void publishRide (AutomationLane& lane, AutomationParam param, float value)
{
    const float normalized = normalizeAutomationValue (param, value);
    lane.publishPoints ({ { 0, normalized, 120.0f }, { 480000, normalized, 120.0f } });
}
} // namespace

TEST_CASE ("Console capture: WRITE records every channel control each tick and splices on the stop",
           "[console][automation]")
{
    CaptureRig rig;
    rig.setMode (kTrack, AutomationMode::Write);
    rig.set (kTrack, kFader, -20.0f);
    rig.set (kTrack, kPan, -0.5f);
    rig.set (kTrack, kSend2, -12.0f);
    rig.play();
    rig.at (0);
    rig.tick();
    for (int p = 0; p < kNumAutomationParams; ++p)
    {
        CHECK (rig.lane (kTrack, (AutomationParam) p).passOpen.load());
        CHECK (rig.lane (kTrack, (AutomationParam) p).snapshot.generation() == 0);
    }
    // Another track's mode is its own.
    CHECK_FALSE (rig.lane (kTrack + 1, kFader).passOpen.load());

    rig.at (4800);
    rig.set (kTrack, kFader, -10.0f);
    rig.set (kTrack, kPan, 0.5f);
    rig.set (kTrack, kSend2, -6.0f);
    rig.set (kTrack, kSolo, 1.0f);
    rig.tick();
    rig.at (9600);
    rig.tick();

    // The stop ends every pass on the next tick: one publish each, passOpen down.
    rig.stop();
    CHECK (rig.lane (kTrack, kFader).passOpen.load());
    rig.tick();
    for (int p = 0; p < kNumAutomationParams; ++p)
    {
        const auto& lane = rig.lane (kTrack, (AutomationParam) p);
        CHECK_FALSE (lane.passOpen.load());
        CHECK (lane.snapshot.generation() == 1);
    }
    CHECK_THAT (valueAt (rig.lane (kTrack, kFader), kFader, 0), WithinAbs (-20.0, 0.05));
    CHECK_THAT (valueAt (rig.lane (kTrack, kFader), kFader, 9600), WithinAbs (-10.0, 0.05));
    CHECK_THAT (valueAt (rig.lane (kTrack, kPan), kPan, 0), WithinAbs (-0.5, 0.01));
    CHECK_THAT (valueAt (rig.lane (kTrack, kPan), kPan, 9600), WithinAbs (0.5, 0.01));
    CHECK_THAT (valueAt (rig.lane (kTrack, kSend2), kSend2, 0), WithinAbs (-12.0, 0.05));
    CHECK_THAT (valueAt (rig.lane (kTrack, kSend2), kSend2, 9600), WithinAbs (-6.0, 0.05));
    CHECK (valueAt (rig.lane (kTrack, kSolo), kSolo, 0) < 0.5f);
    CHECK (valueAt (rig.lane (kTrack, kSolo), kSolo, 4801) >= 0.5f);

    // A stopped transport records nothing more.
    rig.tick();
    CHECK (rig.lane (kTrack, kFader).snapshot.generation() == 1);
}

TEST_CASE ("Console capture: a mute or solo click in WRITE records where it was clicked", "[console][automation]")
{
    CaptureRig rig;
    rig.play();
    rig.at (1000);

    SECTION ("in WRITE, at the click and not at the next tick")
    {
        rig.setMode (kTrack, AutomationMode::Write);
        rig.set (kTrack, kMute, 1.0f);
        CHECK (rig.session->track (kTrack).strip.mute.load());
        CHECK (rig.lane (kTrack, kMute).passOpen.load());
        CHECK_FALSE (rig.lane (kTrack, kSolo).passOpen.load());

        rig.at (2000);
        rig.set (kTrack, kSolo, 1.0f);
        CHECK (rig.session->track (kTrack).strip.solo.load());
        rig.at (3000);
        rig.tick();
        rig.stop();
        rig.tick();

        const auto& mute = rig.lane (kTrack, kMute).pointsConst();
        REQUIRE_FALSE (mute.empty());
        CHECK (mute.front().timeSamples == 1000);
        CHECK (mute.front().value >= 0.5f);
        const auto& solo = rig.lane (kTrack, kSolo).pointsConst();
        REQUIRE_FALSE (solo.empty());
        CHECK (solo.front().timeSamples == 2000);
    }

    SECTION ("in TOUCH the click only stores, as mute and solo record in WRITE only")
    {
        rig.setMode (kTrack, AutomationMode::Touch);
        rig.set (kTrack, kMute, 1.0f);
        rig.set (kTrack, kSolo, 1.0f);
        CHECK (rig.session->track (kTrack).strip.mute.load());
        CHECK (rig.session->track (kTrack).strip.solo.load());
        rig.tick();
        CHECK_FALSE (rig.lane (kTrack, kMute).passOpen.load());
        CHECK_FALSE (rig.lane (kTrack, kSolo).passOpen.load());
        CHECK (rig.lane (kTrack, kMute).snapshot.generation() == 0);
    }

    SECTION ("stopped, the click only stores")
    {
        rig.setMode (kTrack, AutomationMode::Write);
        rig.stop();
        rig.set (kTrack, kMute, 1.0f);
        CHECK (rig.session->track (kTrack).strip.mute.load());
        CHECK_FALSE (rig.lane (kTrack, kMute).passOpen.load());
    }
}

TEST_CASE ("Console capture: TOUCH records a held control and its release splices the pass at once",
           "[console][automation]")
{
    const auto param = GENERATE (kFader, kPan, kSend2);
    const float ride = param == kPan ? -0.5f : -30.0f;
    const float held = param == kPan ? 0.75f : -6.0f;

    CaptureRig rig;
    rig.setMode (kTrack, AutomationMode::Touch);
    auto& lane = rig.lane (kTrack, param);
    publishRide (lane, param, ride);
    const auto before = lane.snapshot.generation();

    rig.play();
    rig.at (0);
    rig.tick();
    CHECK_FALSE (lane.passOpen.load());

    // The grab raises the control's touch flag; the tick records it.
    rig.control (Strip::channel, kTrack, param, Gesture::begin, ride);
    CHECK_FALSE (lane.passOpen.load());
    rig.at (4800);
    rig.set (kTrack, param, held);
    rig.tick();
    CHECK (lane.passOpen.load());
    for (const auto other : { kFader, kPan, kSend2 })
        if (other != param)
            CHECK_FALSE (rig.lane (kTrack, other).passOpen.load());
    rig.at (9600);
    rig.tick();

    // The release splices without waiting for a tick, and glides back.
    rig.at (12000);
    rig.control (Strip::channel, kTrack, param, Gesture::end);
    CHECK_FALSE (lane.passOpen.load());
    CHECK (lane.snapshot.generation() == before + 1);
    const float tolerance = param == kPan ? 0.01f : 0.05f;
    CHECK_THAT (valueAt (lane, param, 4800), WithinAbs (held, tolerance));
    CHECK_THAT (valueAt (lane, param, 9600), WithinAbs (held, tolerance));
    CHECK_THAT (valueAt (lane, param, 9600 + kTouchReturn + 1), WithinAbs (ride, tolerance));
    CHECK_THAT (valueAt (lane, param, 4000), WithinAbs (ride, tolerance));

    rig.tick();
    CHECK (lane.snapshot.generation() == before + 1);
}

TEST_CASE ("Console capture: TOUCH records a value set by one gesture between two ticks", "[console][automation]")
{
    const auto param = GENERATE (kFader, kPan, kSend2);
    const float ride = param == kPan ? -0.5f : -30.0f;
    const float typed = param == kPan ? 0.75f : -6.0f;

    CaptureRig rig;
    rig.setMode (kTrack, AutomationMode::Touch);
    auto& lane = rig.lane (kTrack, param);
    publishRide (lane, param, ride);
    const auto before = lane.snapshot.generation();
    rig.play();
    rig.at (0);
    rig.tick();

    // A typed value, a click or a reset: begin, value and end with no tick between.
    rig.at (4800);
    rig.control (Strip::channel, kTrack, param, Gesture::begin, ride);
    rig.set (kTrack, param, typed);
    rig.control (Strip::channel, kTrack, param, Gesture::end);
    CHECK_FALSE (lane.passOpen.load());
    CHECK (lane.snapshot.generation() == before + 1);
    const float tolerance = param == kPan ? 0.01f : 0.05f;
    CHECK_THAT (valueAt (lane, param, 4000), WithinAbs (ride, tolerance));
    CHECK_THAT (valueAt (lane, param, 4800), WithinAbs (typed, tolerance));
    CHECK_THAT (valueAt (lane, param, 4800 + kTouchReturn + 1), WithinAbs (ride, tolerance));
}

TEST_CASE ("Console capture: a release in WRITE leaves the pass recording", "[console][automation]")
{
    CaptureRig rig;
    rig.setMode (kTrack, AutomationMode::Write);
    auto& lane = rig.lane (kTrack, kFader);
    rig.play();
    rig.at (0);
    rig.control (Strip::channel, kTrack, kFader, Gesture::begin, 0.0f);
    rig.set (kTrack, kFader, -4.0f);
    rig.tick();
    rig.at (4800);
    rig.control (Strip::channel, kTrack, kFader, Gesture::end);
    CHECK (lane.passOpen.load());
    CHECK (lane.snapshot.generation() == 0);
    rig.tick();
    rig.stop();
    rig.tick();
    CHECK_FALSE (lane.passOpen.load());
    CHECK (lane.snapshot.generation() == 1);
    CHECK_THAT (valueAt (lane, kFader, 0), WithinAbs (-4.0, 0.05));
}

TEST_CASE ("Console capture: buses record fader, pan and mute, and the master its fader",
           "[console][automation]")
{
    CaptureRig rig;
    static constexpr int kBus = 2;
    auto& bus = rig.session->bus (kBus).strip;
    auto& master = rig.session->master();
    const auto busLane = [&bus] (AutomationParam p) -> AutomationLane& { return bus.automationLanes[(size_t) p]; };
    auto& masterFader = master.automationLanes[(size_t) kFader];

    SECTION ("in WRITE")
    {
        bus.automationMode.store ((int) AutomationMode::Write);
        master.automationMode.store ((int) AutomationMode::Write);
        rig.control (Strip::bus, kBus, kFader, Gesture::value, -8.0f);
        rig.control (Strip::bus, kBus, kPan, Gesture::value, -0.5f);
        rig.control (Strip::master, 0, kFader, Gesture::value, -2.0f);
        rig.play();
        rig.at (0);
        rig.tick();
        CHECK (busLane (kFader).passOpen.load());
        CHECK (busLane (kMute).passOpen.load());
        // A bus's solo is not automated.
        CHECK_FALSE (busLane (kSolo).passOpen.load());
        CHECK (masterFader.passOpen.load());
        CHECK_FALSE (master.automationLanes[(size_t) kPan].passOpen.load());

        rig.at (4800);
        rig.control (Strip::bus, kBus, kMute, Gesture::value, 1.0f);
        CHECK (bus.mute.load());
        rig.control (Strip::bus, kBus, kFader, Gesture::value, -4.0f);
        rig.control (Strip::bus, kBus, kPan, Gesture::value, 0.5f);
        rig.control (Strip::master, 0, kFader, Gesture::value, -4.0f);
        rig.tick();
        rig.stop();
        rig.tick();

        CHECK_THAT (valueAt (busLane (kFader), kFader, 0), WithinAbs (-8.0, 0.05));
        CHECK_THAT (valueAt (busLane (kFader), kFader, 4800), WithinAbs (-4.0, 0.05));
        CHECK_THAT (valueAt (busLane (kPan), kPan, 4800), WithinAbs (0.5, 0.01));
        CHECK (valueAt (busLane (kMute), kMute, 0) < 0.5f);
        CHECK (valueAt (busLane (kMute), kMute, 4801) >= 0.5f);
        CHECK_THAT (valueAt (masterFader, kFader, 0), WithinAbs (-2.0, 0.05));
        CHECK_THAT (valueAt (masterFader, kFader, 4800), WithinAbs (-4.0, 0.05));
        CHECK_FALSE (masterFader.passOpen.load());
    }

    SECTION ("in TOUCH, a master fader release splices at once")
    {
        master.automationMode.store ((int) AutomationMode::Touch);
        rig.play();
        rig.at (0);
        rig.control (Strip::master, 0, kFader, Gesture::begin);
        CHECK (master.faderTouched.load());
        rig.control (Strip::master, 0, kFader, Gesture::value, -3.0f);
        rig.tick();
        CHECK (masterFader.passOpen.load());
        rig.at (4800);
        rig.control (Strip::master, 0, kFader, Gesture::end);
        CHECK_FALSE (master.faderTouched.load());
        CHECK_FALSE (masterFader.passOpen.load());
        CHECK (masterFader.snapshot.generation() == 1);
    }

    SECTION ("in TOUCH, a bus pan release splices at once")
    {
        bus.automationMode.store ((int) AutomationMode::Touch);
        rig.play();
        rig.at (0);
        rig.control (Strip::bus, kBus, kPan, Gesture::begin);
        CHECK (bus.panTouched.load());
        CHECK_FALSE (bus.faderTouched.load());
        rig.control (Strip::bus, kBus, kPan, Gesture::value, 0.25f);
        rig.tick();
        CHECK (busLane (kPan).passOpen.load());
        CHECK_FALSE (busLane (kFader).passOpen.load());
        rig.control (Strip::bus, kBus, kPan, Gesture::end);
        CHECK_FALSE (busLane (kPan).passOpen.load());
        CHECK (busLane (kPan).snapshot.generation() == 1);
    }
}

TEST_CASE ("Console capture: a fader-group drag moves each member from where it stood at the grab",
           "[console][automation][groups]")
{
    CaptureRig rig;
    const auto fader = [&rig] (int t) { return rig.session->track (t).strip.faderDb.load(); };
    for (const int t : { 0, 2, 5 })
        rig.session->track (t).strip.faderGroupId.store (1);
    rig.session->track (1).strip.faderGroupId.store (2);
    rig.session->track (0).strip.faderDb.store (-6.0f);
    rig.session->track (1).strip.faderDb.store (-1.0f);
    rig.session->track (2).strip.faderDb.store (-10.0f);
    rig.session->track (5).strip.faderDb.store (3.0f);
    // As the audio thread runs the dragged fader's setpoint.
    rig.session->track (0).strip.liveFaderDb.store (-6.0f);

    rig.control (Strip::channel, 0, kFader, Gesture::begin, -6.0f);
    CHECK (rig.session->track (0).strip.faderTouched.load());
    CHECK_FALSE (rig.session->track (2).strip.faderTouched.load());
    rig.set (0, kFader, -3.0f);
    CHECK_THAT (fader (0), WithinAbs (-3.0, 1.0e-6));
    CHECK_THAT (fader (2), WithinAbs (-7.0, 1.0e-6));
    CHECK_THAT (fader (5), WithinAbs (6.0, 1.0e-6));
    CHECK_THAT (fader (1), WithinAbs (-1.0, 1.0e-6));

    // Each member stops at the fader's end of travel on its own.
    rig.set (0, kFader, 9.0f);
    CHECK_THAT (fader (2), WithinAbs (5.0, 1.0e-6));
    CHECK_THAT (fader (5), WithinAbs (ChannelStripParams::kFaderMaxDb, 1.0e-6));

    rig.control (Strip::channel, 0, kFader, Gesture::end);
    CHECK_FALSE (rig.session->track (0).strip.faderTouched.load());

    // Outside a drag, as a double-click or a typed value without a grab, the
    // fader moves alone.
    rig.set (0, kFader, -6.0f);
    CHECK_THAT (fader (0), WithinAbs (-6.0, 1.0e-6));
    CHECK_THAT (fader (2), WithinAbs (5.0, 1.0e-6));
}

TEST_CASE ("Console capture: a fader-group drag moves its members from where the dragged fader last ran",
           "[console][automation][groups]")
{
    CaptureRig rig;
    const auto fader = [&rig] (int t) { return rig.session->track (t).strip.faderDb.load(); };
    for (const int t : { 0, 2 })
        rig.session->track (t).strip.faderGroupId.store (1);
    rig.session->track (2).strip.faderDb.store (-20.0f);
    auto& dragged = rig.session->track (0).strip;

    SECTION ("a surface move the strip has not shown yet")
    {
        // A surface took track 1 from -12 to -6 dB and the audio thread ran it; the
        // strip, a tick behind, still shows -12 and starts the drag from there.
        dragged.faderDb.store (-6.0f);
        dragged.liveFaderDb.store (-12.0f);
        rig.control (Strip::channel, 0, kFader, Gesture::begin, -12.0f);
        rig.set (0, kFader, -11.0f);
        CHECK_THAT (fader (0), WithinAbs (-11.0, 1.0e-6));
        CHECK_THAT (fader (2), WithinAbs (-25.0, 1.0e-6));
    }

    SECTION ("a fader the TOUCH lane plays, held from where the lane had it")
    {
        rig.setMode (0, AutomationMode::Touch);
        rig.session->track (0).automationLanes[(size_t) kFader].publishPoints ({{ 0, 0.5f }});
        dragged.faderDb.store (-6.0f);
        dragged.liveFaderDb.store (-12.0f);
        rig.control (Strip::channel, 0, kFader, Gesture::begin, -12.0f);
        rig.set (0, kFader, -11.0f);
        CHECK_THAT (fader (2), WithinAbs (-19.0, 1.0e-6));
    }
    rig.control (Strip::channel, 0, kFader, Gesture::end);
}

TEST_CASE ("Console capture: a fader held on a control surface keeps its TOUCH pass through a console gesture",
           "[console][automation][mcu]")
{
    CaptureRig rig;
    McuReceiver surface (*rig.session);
    const auto touch = [&surface] (bool down)
    {
        const std::uint8_t note[] { 0x90, static_cast<std::uint8_t> (mcu::btn::FaderTouchBase + kTrack),
                                    static_cast<std::uint8_t> (down ? 0x7f : 0x00) };
        dusk::MidiBuffer midi;
        REQUIRE (midi.addEvent (note, 3, 0));
        surface.process (midi, 0);
    };
    rig.setMode (kTrack, AutomationMode::Touch);
    auto& lane = rig.lane (kTrack, kFader);
    publishRide (lane, kFader, -30.0f);
    const auto before = lane.snapshot.generation();
    rig.play();
    rig.at (0);
    rig.tick();

    SECTION ("the console lets go while the surface holds")
    {
        touch (true);
        rig.session->track (kTrack).strip.faderDb.store (-6.0f);
        rig.at (2400);
        rig.tick();
        REQUIRE (lane.passOpen.load());

        rig.at (4800);
        rig.control (Strip::channel, kTrack, kFader, Gesture::begin, -6.0f);
        rig.set (kTrack, kFader, -10.0f);
        rig.control (Strip::channel, kTrack, kFader, Gesture::end);
        CHECK (lane.passOpen.load());
        rig.at (9600);
        rig.tick();
        CHECK (lane.passOpen.load());

        touch (false);
        rig.at (12000);
        rig.tick();
    }

    SECTION ("the surface lets go while the console holds")
    {
        rig.at (2400);
        rig.control (Strip::channel, kTrack, kFader, Gesture::begin, -30.0f);
        rig.set (kTrack, kFader, -6.0f);
        rig.tick();
        REQUIRE (lane.passOpen.load());

        touch (true);
        touch (false);
        rig.at (4800);
        rig.set (kTrack, kFader, -10.0f);
        rig.tick();
        CHECK (lane.passOpen.load());
        rig.at (9600);
        rig.tick();
        CHECK (lane.passOpen.load());

        rig.at (12000);
        rig.control (Strip::channel, kTrack, kFader, Gesture::end);
    }

    CHECK_FALSE (lane.passOpen.load());
    CHECK (lane.snapshot.generation() == before + 1);
    CHECK_THAT (valueAt (lane, kFader, 9600), WithinAbs (-10.0, 0.05));
}

TEST_CASE ("Console capture: a track move splices the passes of the tracks it moves first",
           "[console][automation][move]")
{
    CaptureRig rig;
    static constexpr int kMoved = 2;
    static constexpr int kStays = 7;
    // Track 2 lands in slot 5; slots 2 to 4 take tracks 3 to 5.
    const auto plan = planBlockMove ({ kMoved }, 6);
    REQUIRE (plan.newToOld[5] == kMoved);
    REQUIRE (plan.oldToNew[(size_t) kStays] == kStays);

    for (const int t : { kMoved, kStays })
    {
        rig.setMode (t, AutomationMode::Write);
        rig.set (t, kFader, -20.0f);
    }
    rig.play();
    rig.at (0);
    rig.tick();
    rig.at (4800);
    rig.set (kMoved, kFader, -10.0f);
    rig.set (kStays, kFader, -10.0f);
    rig.tick();
    // A move needs a stopped transport, and can land before the tick that would
    // end the passes.
    rig.stop();

    rig.controller->finishPassesBeforeTrackMove (plan);
    for (int p = 0; p < kNumAutomationParams; ++p)
        CHECK_FALSE (rig.lane (kMoved, (AutomationParam) p).passOpen.load());
    CHECK (rig.lane (kStays, kFader).passOpen.load());

    REQUIRE (rig.session->permuteTracks (plan));
    rig.controller->followTrackMove (plan);

    for (int slot = 2; slot <= 5; ++slot)
        for (int p = 0; p < kNumAutomationParams; ++p)
            CHECK_FALSE (rig.lane (slot, (AutomationParam) p).passOpen.load());
    auto& landed = rig.lane (5, kFader);
    CHECK_THAT (valueAt (landed, kFader, 0), WithinAbs (-20.0, 0.05));
    CHECK_THAT (valueAt (landed, kFader, 4800), WithinAbs (-10.0, 0.05));
    const auto landedGeneration = landed.snapshot.generation();

    // The track that stayed splices on the next tick, into its own lane.
    rig.tick();
    CHECK_FALSE (rig.lane (kStays, kFader).passOpen.load());
    CHECK_THAT (valueAt (rig.lane (kStays, kFader), kFader, 4800), WithinAbs (-10.0, 0.05));
    CHECK (landed.snapshot.generation() == landedGeneration);
    CHECK (rig.lane (2, kFader).pointsConst().empty());
}

TEST_CASE ("Console capture: a fader-group drag follows its members across a track move",
           "[console][automation][groups][move]")
{
    CaptureRig rig;
    // Track 2 lands in slot 5; slots 2 to 4 take tracks 3 to 5.
    const auto plan = planBlockMove ({ 2 }, 6);
    const auto fader = [&rig] (int t) { return rig.session->track (t).strip.faderDb.load(); };
    for (const int t : { 2, 3, 7 })
        rig.session->track (t).strip.faderGroupId.store (1);
    rig.session->track (2).strip.faderDb.store (-10.0f);
    rig.session->track (3).strip.faderDb.store (-20.0f);
    rig.session->track (4).strip.faderDb.store (-30.0f);
    rig.session->track (7).strip.faderDb.store (0.0f);

    SECTION ("a drag on a track that stays moves its members in their new slots")
    {
        rig.control (Strip::channel, 7, kFader, Gesture::begin, 0.0f);
        REQUIRE (rig.session->permuteTracks (plan));
        rig.controller->followTrackMove (plan);
        rig.set (7, kFader, 4.0f);
        CHECK_THAT (fader (5), WithinAbs (-6.0, 1.0e-6));
        CHECK_THAT (fader (2), WithinAbs (-16.0, 1.0e-6));
        CHECK_THAT (fader (3), WithinAbs (-30.0, 1.0e-6));
    }

    SECTION ("a drag on a moved track ends with the move")
    {
        rig.control (Strip::channel, 2, kFader, Gesture::begin, -10.0f);
        REQUIRE (rig.session->permuteTracks (plan));
        rig.controller->followTrackMove (plan);
        rig.set (5, kFader, -6.0f);
        rig.set (2, kFader, -16.0f);
        CHECK_THAT (fader (7), WithinAbs (0.0, 1.0e-6));
        CHECK_THAT (fader (3), WithinAbs (-30.0, 1.0e-6));
    }
}

TEST_CASE ("Console capture: a session replace never splices one session's pass into another",
           "[console][automation][session]")
{
    CaptureRig rig;
    rig.setMode (0, AutomationMode::Write);
    rig.set (0, kFader, -20.0f);
    rig.play();
    rig.at (0);
    rig.tick();
    rig.at (4800);
    rig.set (0, kFader, -10.0f);
    rig.tick();
    // A session switch stops the transport and loads before any tick runs.
    rig.stop();
    auto& lane = rig.lane (0, kFader);
    REQUIRE (lane.passOpen.load());

    SECTION ("a load drops the pass as the console rebuilt after it goes")
    {
        const test::TempDirectory dir ("dusk-console-capture-");
        const auto file = dir.path() / "session.json";
        Session saved;
        publishRide (saved.track (0).automationLanes[(size_t) kFader], kFader, -40.0f);
        REQUIRE (SessionSerializer::save (saved, file));

        REQUIRE (SessionSerializer::load (*rig.session, file));
        rig.controller.reset();
        CHECK_FALSE (lane.passOpen.load());
        CHECK (lane.pointsConst().size() == 2);
        CHECK_THAT (valueAt (lane, kFader, 4800), WithinAbs (-40.0, 0.05));
    }

    SECTION ("a template keeps the session, so the pass lands in it")
    {
        applyTemplate (*rig.session, SessionTemplate::Band);
        rig.controller.reset();
        CHECK_FALSE (lane.passOpen.load());
        CHECK_THAT (valueAt (lane, kFader, 0), WithinAbs (-20.0, 0.05));
        CHECK_THAT (valueAt (lane, kFader, 4800), WithinAbs (-10.0, 0.05));
    }
}
