#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "ui/HardwareInsertModel.h"

#include <memory>
#include <string>
#include <vector>

namespace hw = duskstudio::hwinsert;
using duskstudio::HardwareInsertParams;
using duskstudio::HardwareInsertRouting;
using Catch::Matchers::WithinAbs;

namespace
{
hw::DeviceChannels fourByFour()
{
    hw::DeviceChannels device;
    device.present = true;
    device.outputs = { "Out 1", "Out 2", "Out 3", "Out 4" };
    device.inputs = { "In 1", "In 2", "In 3", "In 4" };
    device.sampleRate = 48000.0;
    return device;
}

void route (HardwareInsertParams& params, int outL, int outR, int inL, int inR, int format = hw::kStereo,
            int latency = 0)
{
    auto routing = std::make_unique<HardwareInsertRouting>();
    routing->outputChL = outL;
    routing->outputChR = outR;
    routing->inputChL = inL;
    routing->inputChR = inR;
    routing->format = format;
    routing->latencySamples = latency;
    params.routing.publish (std::move (routing));
}

struct Rig
{
    explicit Rig (bool mono = false) : controller (params, [this] { return device; }, mono) {}

    hw::DeviceChannels device = fourByFour();
    HardwareInsertParams params;
    hw::Controller controller;
};
} // namespace

TEST_CASE ("Hardware insert channel lists pair adjacent channels, or list singles in Mono")
{
    const std::vector<std::string> names { "A", "B", "C" };
    const auto pairs = hw::choices (names, false);
    REQUIRE (pairs.size() == 2);
    CHECK (pairs[0].text == "(none)");
    CHECK (pairs[0].left == -1);
    CHECK (pairs[1].text == "1-2  A / B");
    CHECK (pairs[1].left == 0);
    CHECK (pairs[1].right == 1);

    const auto singles = hw::choices (names, true);
    REQUIRE (singles.size() == 4);
    CHECK (singles[3].text == "3  C");
    CHECK (singles[3].left == 2);
    CHECK (singles[3].right == -1);
}

TEST_CASE ("Hardware insert boxes read the patch, a gone channel and a missing device")
{
    const auto list = hw::choices ({ "A", "B" }, false);
    CHECK (hw::channelText (list, -1, -1, true) == "(none)");
    CHECK (hw::channelText (list, 0, 1, true) == "1-2  A / B");
    CHECK (hw::channelText (list, 4, 5, true) == "5-6  (not on this device)");
    CHECK (hw::channelText (list, 0, 1, false) == "(no audio device)");

    const auto menu = hw::channelMenu (list, 0, 1, true);
    REQUIRE (menu.items().size() == 2);
    CHECK (menu.items()[1].ticked);
    CHECK_FALSE (menu.items()[0].ticked);
    const auto empty = hw::channelMenu (list, 0, 1, false);
    REQUIRE (empty.items().size() == 1);
    CHECK_FALSE (empty.items()[0].enabled);
}

TEST_CASE ("A format switch keeps the channels the new format's list offers")
{
    HardwareInsertRouting routing;
    routing.outputChL = 2;
    routing.outputChR = 3;
    routing.inputChL = 0;
    routing.inputChR = 1;

    const auto mono = hw::withFormat (routing, hw::kMono, 4, 4);
    CHECK (mono.format == hw::kMono);
    CHECK (mono.outputChL == 2);
    CHECK (mono.outputChR == -1);
    CHECK (mono.inputChL == 0);

    const auto back = hw::withFormat (mono, hw::kStereo, 4, 4);
    CHECK (back.outputChL == -1);
    CHECK (back.outputChR == -1);

    const auto midSide = hw::withFormat (routing, hw::kMidSide, 2, 4);
    CHECK (midSide.outputChL == -1);
    CHECK (midSide.inputChL == 0);
    CHECK (midSide.inputChR == 1);
}

TEST_CASE ("The ping line tells no input, a failed ping and a detected latency apart")
{
    CHECK (hw::pingStatus (-2, 48000.0).text == "No input signal - check routing / device.");
    CHECK (hw::pingStatus (-2, 48000.0).tone == hw::Tone::failed);
    CHECK (hw::pingStatus (-1, 48000.0).text == "Ping failed - check level / cables.");
    CHECK (hw::pingStatus (480, 48000.0).text == "Detected: 480 sam (10.00 ms)");
    CHECK (hw::pingStatus (480, 48000.0).tone == hw::Tone::detected);
    CHECK (hw::pingStatus (480, 0.0).text == "Detected: 480 sam (? ms)");
}

TEST_CASE ("Hardware insert values read at the step the panel moves in")
{
    CHECK (hw::gainText (-0.04f) == "0.0 dB");
    CHECK (hw::gainText (-3.46f) == "-3.5 dB");
    CHECK (hw::latencyText (321) == "321 sam");
    CHECK (hw::dryWetText (100.0f) == "100.0 %");
}

TEST_CASE ("Opening a hardware insert's panel marks the insert in use and reads its patch")
{
    Rig rig;
    CHECK (rig.params.enabled.load());
    route (rig.params, 2, 3, 0, 1);
    CHECK (rig.controller.outputText() == "3-4  Out 3 / Out 4");
    CHECK (rig.controller.inputText() == "1-2  In 1 / In 2");
}

TEST_CASE ("A pick from a box's list publishes that side's channels only")
{
    Rig rig;
    route (rig.params, -1, -1, 2, 3, hw::kMidSide, 77);
    rig.controller.pickOutput (2);
    const auto routing = rig.params.routing.current();
    CHECK (routing.outputChL == 0);
    CHECK (routing.outputChR == 1);
    CHECK (routing.inputChL == 2);
    CHECK (routing.inputChR == 3);
    CHECK (routing.format == hw::kMidSide);
    CHECK (routing.latencySamples == 77);

    rig.controller.pickInput (1);
    CHECK (rig.params.routing.current().inputChL == -1);
    rig.controller.pickInput (9);
    CHECK (rig.params.routing.current().inputChL == -1);
}

TEST_CASE ("A latency edit keeps a patch the device no longer offers")
{
    Rig rig;
    route (rig.params, 6, 7, 6, 7);
    rig.controller.setLatency (40);
    const auto routing = rig.params.routing.current();
    CHECK (routing.outputChL == 6);
    CHECK (routing.inputChR == 7);
    CHECK (routing.latencySamples == 40);
    CHECK (rig.controller.outputText() == "7-8  (not on this device)");

    rig.controller.setLatency (999999);
    CHECK (rig.params.routing.current().latencySamples == hw::kMaxLatencySamples);
}

TEST_CASE ("Without an audio device the panel keeps its patch and offers no channel")
{
    Rig rig;
    route (rig.params, 0, 1, 0, 1);
    rig.device = {};
    rig.controller.refreshDevice();
    CHECK (rig.controller.outputText() == "(no audio device)");
    rig.controller.pickOutput (1);
    rig.controller.setLatency (12);
    const auto routing = rig.params.routing.current();
    CHECK (routing.outputChL == 0);
    CHECK (routing.outputChR == 1);
    CHECK (routing.latencySamples == 12);
}

TEST_CASE ("Mono is offered on a mono track and shown where an insert already uses it")
{
    Rig stereo;
    stereo.controller.setFormat (hw::kMono);
    CHECK (stereo.controller.format() == hw::kStereo);
    CHECK_FALSE (stereo.controller.monoShown());
    route (stereo.params, 1, -1, 0, -1, hw::kMono);
    CHECK (stereo.controller.monoShown());
    CHECK (stereo.controller.outputText() == "2  Out 2");

    Rig mono (true);
    route (mono.params, 2, 3, 0, 1);
    mono.controller.setFormat (hw::kMono);
    const auto routing = mono.params.routing.current();
    CHECK (routing.format == hw::kMono);
    CHECK (routing.outputChL == 2);
    CHECK (routing.outputChR == -1);
}

TEST_CASE ("A ping's answer fills in the latency, and a failed one leaves it")
{
    Rig rig;
    route (rig.params, 0, 1, 0, 1, hw::kStereo, 5);
    rig.controller.ping();
    CHECK (rig.params.pingPending.load());
    CHECK (rig.controller.pinging());
    CHECK (rig.controller.status().text == "Measuring...");
    CHECK_FALSE (rig.controller.poll());

    rig.params.pingResult.store (240);
    rig.params.pingPending.store (false);
    CHECK (rig.controller.poll());
    CHECK_FALSE (rig.controller.pinging());
    CHECK (rig.params.routing.current().latencySamples == 240);
    CHECK (rig.controller.status().text == "Detected: 240 sam (5.00 ms)");

    rig.controller.ping();
    rig.params.pingResult.store (-1);
    rig.params.pingPending.store (false);
    CHECK (rig.controller.poll());
    CHECK (rig.params.routing.current().latencySamples == 240);
    CHECK (rig.controller.status().tone == hw::Tone::failed);
}

TEST_CASE ("Cancel puts back the levels and the patch the panel opened with")
{
    HardwareInsertParams params;
    route (params, 0, 1, 2, 3, hw::kStereo, 9);
    params.outputGainDb.store (-6.0f);
    params.dryWet.store (0.5f);
    hw::Controller controller (params, [] { return fourByFour(); }, false);

    controller.setOutputGainDb (40.0f);
    controller.setInputGainDb (-3.0f);
    controller.setDryWetPercent (10.0f);
    controller.pickOutput (3);
    controller.setLatency (100);
    CHECK_THAT (params.outputGainDb.load(), WithinAbs (hw::kGainMaxDb, 1.0e-6));
    CHECK_THAT (params.dryWet.load(), WithinAbs (0.1, 1.0e-6));

    controller.revert();
    const auto routing = params.routing.current();
    CHECK (routing.outputChL == 0);
    CHECK (routing.inputChL == 2);
    CHECK (routing.latencySamples == 9);
    CHECK_THAT (params.outputGainDb.load(), WithinAbs (-6.0, 1.0e-6));
    CHECK_THAT (params.inputGainDb.load(), WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (params.dryWet.load(), WithinAbs (0.5, 1.0e-6));
}

TEST_CASE ("The hardware insert panel lays its rows inside its width")
{
    const auto modal = hw::layout (false, true);
    const auto inlined = hw::layout (true, false);
    CHECK (modal.width == 480);
    CHECK (modal.height == 432);
    CHECK (inlined.height == 384);
    CHECK (modal.formats.size() == 2);
    CHECK (inlined.formats.size() == 3);
    CHECK (modal.area (hw::Control::done).has_value());
    CHECK_FALSE (inlined.area (hw::Control::cancel).has_value());
    CHECK_FALSE (modal.area (hw::Control::mono).has_value());
    for (const auto& laid : { modal, inlined })
        for (const auto control : { hw::Control::outputGain, hw::Control::output, hw::Control::input,
                                    hw::Control::inputGain, hw::Control::ping, hw::Control::latency,
                                    hw::Control::dryWet, hw::Control::stereo, hw::Control::midSide,
                                    hw::Control::mono, hw::Control::cancel, hw::Control::done })
            if (const auto area = laid.area (control))
            {
                CHECK (area->x + area->width <= laid.width);
                CHECK (area->y + area->height <= laid.height);
            }
}
