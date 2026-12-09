#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/OutputPairRouting.h"
#include "session/MidiBindings.h"
#include "ui/console/AuxLaneModel.h"

#include <limits>
#include <memory>
#include <string>
#include <vector>

// The AUX stage's return strip and Sources panel as data, with no drawing: what the
// strip shows, what each change writes to the lane, and what the Sources rows read.

using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;

namespace
{
constexpr int kLane = 1;

std::vector<std::string> texts (const dusk::MenuModel& menu)
{
    std::vector<std::string> out;
    for (const auto& item : menu.items())
        if (item.kind == dusk::MenuItem::Kind::item) out.push_back (item.text);
    return out;
}

const dusk::MenuItem* ticked (const dusk::MenuModel& menu)
{
    for (const auto& item : menu.items())
        if (item.ticked) return &item;
    return nullptr;
}

auxlane::OutputChannels fourOutputs (bool thirdOpen = true)
{
    auxlane::OutputChannels outputs;
    outputs.total = 4;
    outputs.active.setRange (0, 4, true);
    outputs.active.setBit (2, thirdOpen);
    return outputs;
}

struct Rig
{
    explicit Rig (auxlane::OutputChannels device = fourOutputs())
    {
        outputs = device;
        auxlane::ReturnHost host;
        host.rename = [this] (const std::string& name) { renames.push_back (name); };
        host.muteClicked = [this] (bool muted) { muteClicks.push_back (muted); };
        host.outputs = [this] { return outputs; };
        controller = auxlane::ReturnController::create (*session, kLane, host);
    }

    AuxLaneParams& params() { return session->auxLane (kLane).params; }

    std::unique_ptr<Session> session = std::make_unique<Session>();
    auxlane::OutputChannels outputs;
    std::vector<std::string> renames;
    std::vector<bool> muteClicks;
    std::shared_ptr<auxlane::ReturnController> controller;
};
} // namespace

TEST_CASE ("Aux lane model: the meter scale runs -60 to +6 dB, green to red", "[console][aux]")
{
    CHECK_THAT (auxlane::meterFraction (-100.0f), WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (auxlane::meterFraction (-60.0f), WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (auxlane::meterFraction (-27.0f), WithinAbs (0.5, 1.0e-6));
    CHECK_THAT (auxlane::meterFraction (12.0f), WithinAbs (1.0, 1.0e-6));
    CHECK (auxlane::meterZone (auxlane::meterFraction (-6.0f)) == 0);
    CHECK (auxlane::meterZone (auxlane::meterFraction (1.0f)) == 1);
    CHECK (auxlane::meterZone (auxlane::meterFraction (5.5f)) == 2);
    CHECK (auxlane::meterColour (0.5f) == 0xff60c060u);
    CHECK (auxlane::meterColour (0.95f) == 0xffd0a040u);
    CHECK (auxlane::meterColour (1.0f) == 0xffd04040u);
}

TEST_CASE ("Aux lane model: the output menu lists the open pairs after Master only", "[console][aux]")
{
    const auto all = auxlane::outputPairs (fourOutputs());
    REQUIRE (all.size() == 3);
    CHECK (all[0].label == "Master only");
    CHECK (all[0].id == auxlane::kMasterOnly);
    CHECK (all[1].label == "Out 1-2");
    CHECK (all[1].id == outputpair::encodePair (0, 1));
    CHECK (all[2].label == "Out 3-4");

    const auto halfOpen = auxlane::outputPairs (fourOutputs (false));
    REQUIRE (halfOpen.size() == 2);
    CHECK (halfOpen[1].label == "Out 1-2");
    CHECK (auxlane::outputPairs ({}).size() == 1);

    CHECK (auxlane::shownOutputPair (all, outputpair::encodePair (2, 3)).label == "Out 3-4");
    CHECK (auxlane::shownOutputPair (halfOpen, outputpair::encodePair (2, 3)).label == "Master only");
    CHECK (auxlane::shownOutputPair (all, -1).label == "Master only");
    CHECK (auxlane::storedOutputPair (auxlane::kMasterOnly) == -1);
    CHECK (auxlane::storedOutputPair (outputpair::encodePair (2, 3)) == outputpair::encodePair (2, 3));
}

TEST_CASE ("Aux lane model: a default track name reads Trk N in the Sources", "[console][aux]")
{
    CHECK (auxlane::sourceName ("3", 2) == "Trk 3");
    CHECK (auxlane::sourceName ("  ", 2) == "Trk 3");
    CHECK (auxlane::sourceName (" Lead voice ", 0) == "Lead voice");
    CHECK (auxlane::sourceName ("4", 2) == "4");
    CHECK (auxlane::automationLabel ((int) AutomationMode::Touch) == std::string ("TOUCH"));
    CHECK (auxlane::automationName ((int) AutomationMode::Read) == std::string ("Read"));
}

TEST_CASE ("Aux lane model: the return strip and the Sources panel lay out their controls", "[console][aux]")
{
    const auto l = auxlane::returnLayout (auxlane::kReturnWidth, 600);
    CHECK (l.plate == Rect { 0, 0, 150, 600 });
    CHECK (l.name == Rect { 6, 12, 106, 22 });
    CHECK (l.mute == Rect { 116, 12, 28, 22 });
    CHECK (l.output == Rect { 6, 34, 90, 18 });
    CHECK (l.automation == Rect { 100, 34, 44, 18 });
    CHECK (l.fader == Rect { 6, 58, 116, 516 });
    CHECK (l.faderValue == Rect { 6, 576, 116, 18 });
    CHECK (l.meter == Rect { 126, 58, 18, 536 });

    const auto s = auxlane::sourcesLayout (auxlane::kSourcesWidth, 600);
    CHECK (s.header == Rect { 8, 8, 264, 16 });
    REQUIRE (s.rows.size() == (std::size_t) SessionLayout::kNumTracks);
    CHECK (s.rows[0].row == Rect { 8, 28, 264, 23 });
    CHECK (s.rows[0].swatch == Rect { 8, 28, 22, 23 });
    CHECK (s.rows[0].name == Rect { 30, 28, 121, 23 });
    CHECK (s.rows[0].value == Rect { 220, 28, 52, 23 });
    CHECK (s.rows[0].meter == Rect { 153, 31, 65, 17 });
    CHECK (auxlane::sourcesLayout (auxlane::kSourcesWidth, 200).rows.size() < (std::size_t) SessionLayout::kNumTracks);
}

TEST_CASE ("Aux lane model: a control's help sits under it, or over it near the foot, inside the strip", "[console][aux]")
{
    const auto l = auxlane::returnLayout (auxlane::kReturnWidth, 600);
    CHECK (auxlane::helpBox (l, l.output, 120, 40) == Rect { 6, 54, 120, 40 });
    CHECK (auxlane::helpBox (l, l.mute, 120, 40) == Rect { 26, 36, 120, 40 });
    CHECK (auxlane::helpBox (l, l.faderValue, 120, 40) == Rect { 6, 534, 120, 40 });
    CHECK (auxlane::helpBox (l, l.output, 400, 40).w == 142);
    const auto squeezed = auxlane::helpBox (auxlane::returnLayout (auxlane::kReturnWidth, 80), l.output, 120, 70);
    CHECK (squeezed.y == 4);
}

TEST_CASE ("Aux lane model: the fader follows the live level only when it moves", "[console][aux]")
{
    auxlane::FaderFollow fader;
    fader.shown = -6.0f;
    fader.follow (0.0f, false);
    CHECK_THAT (fader.shown, WithinAbs (-6.0, 1.0e-6));
    fader.follow (0.04f, false);
    CHECK_THAT (fader.shown, WithinAbs (-6.0, 1.0e-6));
    fader.follow (-10.0f, false);
    CHECK_THAT (fader.shown, WithinAbs (-10.0, 1.0e-6));
    fader.shown = -3.0f;
    fader.follow (-20.0f, true);
    CHECK_THAT (fader.shown, WithinAbs (-3.0, 1.0e-6));
    fader.follow (-20.0f, false);
    CHECK_THAT (fader.shown, WithinAbs (-3.0, 1.0e-6));
}

TEST_CASE ("Aux return controller: a load moves the fader to the stored level with the engine stopped",
           "[console][aux]")
{
    Rig rig;
    rig.controller->beginFader();
    rig.params().returnLevelDb.store (-20.0f);
    rig.controller->sample();
    REQUIRE_THAT (rig.controller->faderDb(), WithinAbs (0.0, 1.0e-6));

    rig.controller->sessionReplaced();
    CHECK_THAT (rig.controller->faderDb(), WithinAbs (-20.0, 1.0e-6));
    CHECK_FALSE (rig.params().faderTouched.load());
    rig.controller->sample();
    CHECK_THAT (rig.controller->faderDb(), WithinAbs (-20.0, 1.0e-6));
    rig.params().liveReturnLevelDb.store (-5.0f);
    rig.controller->sample();
    CHECK_THAT (rig.controller->faderDb(), WithinAbs (-5.0, 1.0e-6));
}

TEST_CASE ("Aux return controller: mute and fader write the lane, READ locks them", "[console][aux]")
{
    Rig rig;
    SECTION ("a mute click stores it and tells the lane")
    {
        rig.controller->setMuted (true);
        CHECK (rig.params().mute.load());
        CHECK (rig.muteClicks == std::vector<bool> { true });
        CHECK (rig.controller->muteShown());
    }
    SECTION ("a drag touches the fader until it ends")
    {
        rig.controller->beginFader();
        CHECK (rig.params().faderTouched.load());
        rig.controller->moveFader (-12.5f);
        CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (-12.5, 1.0e-6));
        CHECK_THAT (rig.controller->faderDb(), WithinAbs (-12.5, 1.0e-6));
        rig.controller->sample();
        CHECK_THAT (rig.controller->faderDb(), WithinAbs (-12.5, 1.0e-6));
        rig.controller->endFader();
        CHECK_FALSE (rig.params().faderTouched.load());
    }
    SECTION ("a set level is one gesture, clamped to the fader's travel")
    {
        rig.controller->setFaderDb (40.0f);
        CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (ChannelStripParams::kFaderMaxDb, 1.0e-6));
        CHECK_FALSE (rig.params().faderTouched.load());
        rig.controller->setFaderDb (std::numeric_limits<float>::quiet_NaN());
        CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (ChannelStripParams::kFaderMaxDb, 1.0e-6));
    }
    SECTION ("READ shows the lane's mute and takes neither")
    {
        rig.controller->setAutomationMode ((int) AutomationMode::Read);
        CHECK (rig.controller->readLocked());
        rig.params().liveMute.store (true);
        CHECK (rig.controller->muteShown());
        rig.controller->setMuted (true);
        rig.controller->setFaderDb (-20.0f);
        rig.controller->beginFader();
        CHECK_FALSE (rig.params().mute.load());
        CHECK_FALSE (rig.params().faderTouched.load());
        CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (0.0, 1.0e-6));
        CHECK (rig.muteClicks.empty());
    }
    SECTION ("the live level moves the fader once the engine plays it")
    {
        rig.controller->setFaderDb (-6.0f);
        rig.controller->sample();
        CHECK_THAT (rig.controller->faderDb(), WithinAbs (-6.0, 1.0e-6));
        rig.params().liveReturnLevelDb.store (-18.0f);
        rig.controller->sample();
        CHECK_THAT (rig.controller->faderDb(), WithinAbs (-18.0, 1.0e-6));
    }
}

TEST_CASE ("Aux return controller: the meter and the output routing are sampled", "[console][aux]")
{
    Rig rig;
    rig.params().meterPostL.store (-27.0f);
    rig.params().meterPostR.store (-100.0f);
    CHECK_THAT (rig.controller->meterLeft(), WithinAbs (0.0, 1.0e-6));
    rig.controller->sample();
    CHECK_THAT (rig.controller->meterLeft(), WithinAbs (0.5, 1.0e-6));
    CHECK_THAT (rig.controller->meterRight(), WithinAbs (0.0, 1.0e-6));

    CHECK (rig.controller->outputLabel() == "Master only");
    rig.params().outputPair.store (outputpair::encodePair (2, 3));
    rig.controller->sample();
    CHECK (rig.controller->outputLabel() == "Out 3-4");
    rig.outputs = fourOutputs (false);
    rig.controller->sample();
    CHECK (rig.controller->outputLabel() == "Master only");
    CHECK (rig.params().outputPair.load() == outputpair::encodePair (2, 3));
}

TEST_CASE ("Aux return controller: the menus do their own work, after the strip is gone too", "[console][aux]")
{
    Rig rig;
    SECTION ("automation")
    {
        const auto menu = rig.controller->automationMenu();
        CHECK (texts (menu) == std::vector<std::string> { "Off", "Read", "Write", "Touch" });
        REQUIRE (ticked (menu) != nullptr);
        CHECK (ticked (menu)->text == "Off");
        CHECK (menu.trigger (menu.findText ("Write")->id));
        CHECK (rig.params().automationMode.load() == (int) AutomationMode::Write);
    }
    SECTION ("output")
    {
        const auto menu = rig.controller->outputMenu();
        CHECK (texts (menu) == std::vector<std::string> { "Master only", "Out 1-2", "Out 3-4" });
        CHECK (ticked (menu)->text == "Master only");
        CHECK (menu.trigger (menu.findText ("Out 3-4")->id));
        CHECK (rig.params().outputPair.load() == outputpair::encodePair (2, 3));
        CHECK (rig.controller->outputLabel() == "Out 3-4");
        const auto again = rig.controller->outputMenu();
        CHECK (again.trigger (again.findText ("Master only")->id));
        CHECK (rig.params().outputPair.load() == -1);
    }
    SECTION ("learn")
    {
        const auto menu = rig.controller->learnMenu (MidiBindingTarget::AuxLaneFader);
        CHECK_FALSE (menu.empty());
    }
    SECTION ("a pick after the strip went")
    {
        const auto menu = rig.controller->automationMenu();
        rig.controller.reset();
        CHECK (menu.trigger (menu.findText ("Read")->id));
        CHECK (rig.params().automationMode.load() == (int) AutomationMode::Off);
    }
}

TEST_CASE ("Aux return controller: a rename reaches the lane only when it changes the name", "[console][aux]")
{
    Rig rig;
    rig.session->auxLane (kLane).name = "Plate";
    rig.controller->rename ("");
    rig.controller->rename ("Plate");
    CHECK (rig.renames.empty());
    rig.controller->rename ("Hall");
    CHECK (rig.renames == std::vector<std::string> { "Hall" });
}

TEST_CASE ("Aux Sources model: each row reads its send to the lane and its input meter", "[console][aux]")
{
    auto session = std::make_unique<Session>();
    for (int track = 0; track < SessionLayout::kNumTracks; ++track)
        session->track (track).name = std::to_string (track + 1);
    session->track (0).name = "Lead voice";
    session->track (0).strip.auxSendDb[(std::size_t) kLane].store (-6.0f);
    auxlane::SourcesModel model (*session, kLane);
    model.setSize (auxlane::kSourcesWidth, 600);
    model.sample();

    CHECK (model.row (0).sendOn);
    CHECK (model.row (0).value == "-6.0 dB");
    CHECK (model.row (0).shownName == "Lead voice");
    CHECK_FALSE (model.row (1).sendOn);
    CHECK (model.row (1).value == "-inf");
    CHECK (model.row (1).shownName == "Trk 2");

    SECTION ("a live send, which automation plays, wins over the set one")
    {
        session->track (0).strip.liveAuxSendDb[(std::size_t) kLane].store (-3.5f);
        CHECK (model.sample());
        CHECK (model.row (0).value == "-3.5 dB");
    }
    SECTION ("a meter moves the rows only by a pixel of fill or a colour")
    {
        const auto before = model.generation();
        session->track (0).meterInputDb.store (-30.0f);
        CHECK (model.sample());
        session->track (0).meterInputDb.store (-29.95f);
        CHECK_FALSE (model.sample());
        CHECK (model.generation() == before + 1);
        session->track (0).meterInputDb.store (-10.0f);
        CHECK (model.sample());
        CHECK_THAT (model.row (0).level, WithinAbs (auxlane::meterFraction (-10.0f), 1.0e-6));
    }
    SECTION ("a track that does not send draws no level")
    {
        session->track (1).meterInputDb.store (-6.0f);
        CHECK_FALSE (model.sample());
    }
    SECTION ("a name or a colour")
    {
        session->track (23).name = "Last channel";
        CHECK (model.sample());
        CHECK (model.row (23).shownName == "Last channel");
        session->track (23).colour = 0xff102030u;
        CHECK (model.sample());
        CHECK (model.row (23).colour == 0xff102030u);
        CHECK_FALSE (model.sample());
    }
}
