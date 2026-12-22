#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "ui/console/ConsoleSemantics.h"
#include "TestConsoleTape.h"

#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;

namespace
{
struct Rig
{
    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    ConsoleController controller { *session, model, transport, [] { return 48000.0; } };
    ConsoleSemantics semantics { *session, model, controller };
    std::vector<std::string> pressed, menus;

    Rig()
    {
        SemanticsHooks hooks;
        hooks.press = [this] (const std::string& id) { pressed.push_back (id); return true; };
        hooks.showMenu = [this] (const std::string& id) { menus.push_back (id); return true; };
        semantics.setHooks (std::move (hooks));
    }

    SemanticNode node (const std::string& title) const
    {
        const auto found = semantics.findByTitle (title);
        INFO (title);
        REQUIRE (found.has_value());
        return *found;
    }

    ActionResult setText (const std::string& title, const std::string& text)
    {
        return semantics.perform (node (title).id, semantics.generation(), Action::setValueText, 0.0, text);
    }

    ActionResult act (const std::string& title, Action action, double value = 0.0)
    {
        return semantics.perform (node (title).id, semantics.generation(), action, value);
    }
};
} // namespace

TEST_CASE ("Console semantics: every strip on every page has its controls, by stable id and title",
           "[console][semantics]")
{
    Rig rig;
    const auto nodes = rig.semantics.nodes();
    std::set<std::string> ids, titles;
    for (const auto& node : nodes)
    {
        CHECK (ids.insert (node.id).second);
        titles.insert (node.title);
        CHECK_FALSE (node.help.empty());
        CHECK (node.bounds.isEmpty());
    }
    for (int track = 1; track <= SessionLayout::kNumTracks; ++track)
    {
        const auto tn = "Track " + std::to_string (track);
        CHECK (ids.count ("track." + std::to_string (track - 1) + ".fader") == 1);
        for (const auto* suffix : { "", " fader", " pan", " mute", " solo", " record arm", " input monitor",
                                    " print effects on record", " high-pass filter frequency",
                                    " low-pass filter frequency", " high-pass filter enable",
                                    " low-pass filter enable", " insert slot", " Digital EQ", " E-Type EQ",
                                    " G-Type EQ", " HF gain", " HM frequency", " LM Q", " LF gain",
                                    " LF shape", " HF shape", " EQ enable / type", " peak reduction",
                                    " phase invert", " bus 1 assign", " bus 4 assign", " automation mode",
                                    " name", " input and output" })
        {
            INFO (tn + suffix);
            CHECK (titles.count (tn + suffix) == 1);
        }
        for (int aux = 1; aux <= 4; ++aux)
            CHECK (titles.count (tn + " aux " + std::to_string (aux) + " send") == 1);
    }
    for (int bus = 1; bus <= SessionLayout::kNumBuses; ++bus)
    {
        const auto bn = "Bus " + std::to_string (bus);
        for (const auto* suffix : { " EQ low shelf gain", " EQ mid bell gain", " EQ high shelf gain",
                                    " high-pass filter frequency", " compressor threshold", " fader", " pan" })
            CHECK (titles.count (bn + suffix) == 1);
    }
    for (int aux = 1; aux <= Session::kNumAuxLanes; ++aux)
    {
        const auto an = "Aux " + std::to_string (aux);
        for (const auto* suffix : { "", " return fader", " mute", " plugin slot 1" })
            CHECK (titles.count (an + suffix) == 1);
    }
    CHECK (titles.count ("Master compressor threshold") == 1);
    CHECK (titles.count ("Master fader") == 1);
    CHECK (titles.count ("EQ enabled") > 0);
    CHECK (titles.count ("Open EQ editor") > 0);
}

TEST_CASE ("Console semantics: each compressor face has its own controls, by stable id", "[console][semantics][comp]")
{
    Rig rig;
    const auto ids = [&rig]
    {
        std::set<std::string> out;
        for (const auto& node : rig.semantics.nodes())
            if (node.id.rfind ("track.0.comp.", 0) == 0) out.insert (node.id);
        return out;
    };
    const std::set<std::string> header { "track.0.comp.enabled", "track.0.comp.editor", "track.0.comp.mode",
                                         "track.0.comp.key" };
    const auto with = [&header] (std::set<std::string> controls)
    {
        controls.insert (header.begin(), header.end());
        return controls;
    };
    auto& strip = rig.session->track (0).strip;
    strip.compMode.store (0);
    CHECK (ids() == with ({ "track.0.comp.peakReduction", "track.0.comp.optoGain", "track.0.comp.limit" }));
    strip.compMode.store (1);
    CHECK (ids() == with ({ "track.0.comp.fetInput", "track.0.comp.fetAttack", "track.0.comp.fetRelease",
                            "track.0.comp.fetOutput", "track.0.comp.fetRatio" }));
    strip.compMode.store (2);
    CHECK (ids() == with ({ "track.0.comp.vcaThreshold", "track.0.comp.vcaCompression", "track.0.comp.vcaOutput" }));
    CHECK (rig.node ("Track 1 VCA threshold").id == "track.0.comp.vcaThreshold");
    strip.compMode.store (6);
    CHECK (ids() == with ({ "track.0.comp.digitalThreshold", "track.0.comp.digitalRatio", "track.0.comp.digitalOutput" }));
    CHECK (rig.node ("Track 1 compressor mode").valueText == "DIGITAL");
    CHECK (rig.node ("Bus 1 compressor threshold").id == "bus.0.comp.threshold");
    CHECK (rig.node ("Master compressor threshold").id == "master.comp.threshold");
    CHECK (rig.node ("Master gain reduction").id == "master.gr");

    // A menu is offered where a right-click opens one: MIDI learn on the controls
    // that learn the threshold or the makeup.
    const auto menuOffered = [&rig] (int mode, const std::string& id)
    {
        rig.session->track (0).strip.compMode.store (mode);
        for (const auto& node : rig.semantics.nodes())
            if (node.id == id) return (node.actions & (unsigned) Action::showMenu) != 0;
        FAIL ("no node " << id);
        return false;
    };
    for (const char* id : { "peakReduction", "optoGain" })
        CHECK (menuOffered (0, std::string ("track.0.comp.") + id));
    for (const char* id : { "fetInput", "fetOutput" })
        CHECK (menuOffered (1, std::string ("track.0.comp.") + id));
    for (const char* id : { "fetAttack", "fetRelease", "fetRatio" })
        CHECK_FALSE (menuOffered (1, std::string ("track.0.comp.") + id));
    for (const char* id : { "vcaThreshold", "vcaOutput" })
        CHECK (menuOffered (2, std::string ("track.0.comp.") + id));
    CHECK_FALSE (menuOffered (2, "track.0.comp.vcaCompression"));
    for (const char* id : { "bus.0.comp.threshold", "bus.0.comp.attack", "bus.0.comp.release", "bus.0.comp.makeup",
                            "master.comp.threshold", "master.comp.makeup", "track.0.gr", "bus.0.gr",
                            "master.gr" })
        CHECK_FALSE (menuOffered (0, id));
}

TEST_CASE ("Console semantics: values read as the strip shows them", "[console][semantics]")
{
    Rig rig;
    auto& strip = rig.session->track (0).strip;
    strip.faderDb.store (-4.2f);
    strip.pan.store (-0.42f);
    CHECK (rig.node ("Track 1 fader").valueText == "-4.2 dB");
    CHECK (rig.node ("Track 1 pan").valueText == "L42");
    CHECK (rig.node ("Track 1 high-pass filter frequency").valueText == "OFF");
    CHECK (rig.node ("Track 1 aux 1 send").valueText == "OFF");
    strip.faderDb.store (-95.0f);
    CHECK (rig.node ("Track 1 fader").valueText == "-INF dB");

    const auto fader = rig.node ("Track 1 fader");
    CHECK (fader.role == Role::slider);
    CHECK_THAT (fader.minimum, WithinAbs (ChannelStripParams::kFaderMinDb, 1.0e-6));
    CHECK_THAT (fader.maximum, WithinAbs (ChannelStripParams::kFaderMaxDb, 1.0e-6));
    CHECK_THAT (fader.step, WithinAbs (0.1, 1.0e-9));

    strip.compMode.store (1);
    CHECK (rig.node ("Track 1 FET ratio").valueText == "4:1");
    CHECK (rig.node ("COMP - FET module").role == Role::group);

    // Read replays the lane: the strip shows the value the audio runs, and its
    // controls are locked.
    rig.session->track (0).automationMode.store ((int) AutomationMode::Read);
    rig.session->track (0).automationLanes[(size_t) AutomationParam::FaderDb].publishPoints ({{ 0, 0.5f }});
    strip.liveFaderDb.store (-6.0f);
    CHECK (rig.node ("Track 1 fader").valueText == "-6.0 dB");
    CHECK_FALSE (rig.node ("Track 1 fader").enabled);
    CHECK (rig.node ("Track 1 automation mode").valueText == "Read");
}

TEST_CASE ("Console semantics: a level set from outside moves as a drag does", "[console][semantics]")
{
    Rig rig;
    REQUIRE (rig.setText ("Track 1 fader", "-4.2") == ActionResult::done);
    CHECK_THAT (rig.session->track (0).strip.faderDb.load(), WithinAbs (-4.2, 1.0e-5));
    REQUIRE (rig.setText ("Track 1 fader", "-INF") == ActionResult::done);
    CHECK_THAT (rig.session->track (0).strip.faderDb.load(), WithinAbs (ChannelStripParams::kFaderMinDb, 1.0e-5));
    CHECK_FALSE (rig.session->track (0).strip.faderTouched.load());

    // The begin anchors a fader group, so the other member moves with it.
    rig.session->track (0).strip.faderDb.store (0.0f);
    rig.session->track (0).strip.faderGroupId.store (1);
    rig.session->track (1).strip.faderGroupId.store (1);
    rig.session->track (1).strip.faderDb.store (-10.0f);
    REQUIRE (rig.act ("Track 1 fader", Action::setValue, -3.0) == ActionResult::done);
    CHECK_THAT (rig.session->track (1).strip.faderDb.load(), WithinAbs (-13.0, 1.0e-4));

    REQUIRE (rig.setText ("Track 1 pan", "R42") == ActionResult::done);
    CHECK_THAT (rig.session->track (0).strip.pan.load(), WithinAbs (0.42, 1.0e-5));
    REQUIRE (rig.setText ("Track 1 aux 1 send", "+3 dB") == ActionResult::done);
    CHECK_THAT (rig.session->track (0).strip.auxSendDb[0].load(), WithinAbs (3.0, 1.0e-5));
    REQUIRE (rig.setText ("Track 1 aux 1 send", "-60") == ActionResult::done);
    CHECK_THAT (rig.session->track (0).strip.auxSendDb[0].load(), WithinAbs (ChannelStripParams::kAuxSendOffDb, 1.0e-5));

    REQUIRE (rig.act ("Track 2 mute", Action::toggle) == ActionResult::done);
    CHECK (rig.session->track (1).strip.mute.load());
    REQUIRE (rig.act ("Track 2 fader", Action::increment) == ActionResult::done);
}

TEST_CASE ("Console semantics: EQ, filters, the compressor and switches write as the strip does",
           "[console][semantics]")
{
    Rig rig;
    auto& strip = rig.session->track (2).strip;
    REQUIRE (rig.setText ("Track 3 high-pass filter frequency", "150") == ActionResult::done);
    CHECK_THAT (strip.hpfFreq.load(), WithinAbs (150.0, 1.0e-4));
    CHECK (strip.hpfEnabled.load());
    CHECK (strip.eqEnabled.load());
    REQUIRE (rig.setText ("Track 3 high-pass filter frequency", "OFF") == ActionResult::done);
    CHECK_FALSE (strip.hpfEnabled.load());
    CHECK (rig.node ("Track 3 high-pass filter frequency").valueText == "OFF");
    REQUIRE (rig.setText ("Track 3 low-pass filter frequency", "8k") == ActionResult::done);
    CHECK_THAT (strip.lpfFreq.load(), WithinAbs (8000.0, 1.0e-3));

    REQUIRE (rig.setText ("Track 3 HM gain", "+4") == ActionResult::done);
    CHECK_THAT (strip.hmGainDb.load(), WithinAbs (4.0, 1.0e-5));
    REQUIRE (rig.act ("Track 3 LF shape", Action::toggle) == ActionResult::done);
    CHECK (strip.eqLfBell.load());
    CHECK (rig.node ("Track 3 LF shape").valueText == "Bell");
    REQUIRE (rig.act ("Track 3 Digital EQ", Action::press) == ActionResult::done);
    CHECK (strip.eqMode() == ChannelStripParams::EqMode::Digital);
    CHECK (rig.node ("Track 3 Digital EQ").checked == true);

    CHECK (rig.node ("Track 3 gate threshold").id == "track.2.gate.threshold");
    REQUIRE (rig.setText ("Track 3 gate threshold", "-35 dBFS") == ActionResult::done);
    REQUIRE (rig.act ("Track 3 gate attack", Action::setValue, 5.0) == ActionResult::done);
    REQUIRE (rig.setText ("Track 3 gate release", "230 ms") == ActionResult::done);
    CHECK_THAT (strip.gateThresholdDb.load(), WithinAbs (-35.0, 1e-6));
    CHECK_THAT (strip.gateAttackMs.load(), WithinAbs (5.0, 1e-6));
    CHECK_THAT (strip.gateReleaseMs.load(), WithinAbs (230.0, 1e-6));
    CHECK_FALSE (strip.gateEnabled.load());
    REQUIRE (rig.act ("Track 3 gate in", Action::toggle) == ActionResult::done);
    CHECK (rig.node ("Track 3 gate in").checked == true);

    strip.compMode.store (1);
    REQUIRE_FALSE (strip.compEnabled.load());
    REQUIRE (rig.setText ("Track 3 FET ratio", "8:1") == ActionResult::done);
    CHECK_THAT (strip.comp.get (CompParamId::FetRatio), WithinAbs (1.0, 1.0e-6));
    CHECK (strip.compEnabled.load());

    REQUIRE (rig.act ("Track 3 bus 2 assign", Action::press) == ActionResult::done);
    CHECK (strip.busAssign[1].load());
    REQUIRE (rig.act ("Track 3 phase invert", Action::toggle) == ActionResult::done);
    CHECK (strip.phaseInvert.load());
    REQUIRE (rig.setText ("Track 3 automation mode", "write") == ActionResult::done);
    CHECK (rig.session->track (2).automationMode.load() == (int) AutomationMode::Write);

    REQUIRE (rig.setText ("Bus 1 EQ low shelf gain", "3") == ActionResult::done);
    CHECK_THAT (rig.session->bus (0).strip.eqLfGainDb.load(), WithinAbs (3.0, 1.0e-5));
    REQUIRE (rig.act ("Bus 1 solo", Action::toggle) == ActionResult::done);
    CHECK (rig.session->bus (0).strip.solo.load());
    REQUIRE (rig.setText ("Aux 2 return fader", "-6") == ActionResult::done);
    CHECK_THAT (rig.session->auxLane (1).params.returnLevelDb.load(), WithinAbs (-6.0, 1.0e-5));
}

TEST_CASE ("Console semantics: PRINT is a switch where the next recording can use it, and a freeze button elsewhere",
           "[console][semantics]")
{
    static const std::string print = "Track 2 print effects on record", freeze = "Track 2 freeze track";
    Rig rig;
    auto& track = rig.session->track (1);
    const auto offers = [&rig] (const std::string& title) { return rig.semantics.findByTitle (title).has_value(); };
    track.regions.resize (1);
    CHECK (offers (freeze));
    CHECK_FALSE (offers (print));
    REQUIRE (rig.act (freeze, Action::press) == ActionResult::done);
    CHECK (rig.pressed == std::vector<std::string> { "track.1.print" });
    CHECK_FALSE (track.printEffects.load());

    track.recordArmed.store (true);
    CHECK (offers (print));
    CHECK_FALSE (offers (freeze));
    REQUIRE (rig.act (print, Action::toggle) == ActionResult::done);
    CHECK (track.printEffects.load());
    CHECK (rig.node (print).checked == true);

    track.settingsAside = StripSettings::clean();
    track.recordingSettingsOnStrip = true;
    CHECK (rig.node (print).help.find ("the settings you record with") != std::string::npos);
    track.recordArmed.store (false);
    REQUIRE (track.putSettingsOnStrip (false));
    CHECK (rig.node (freeze).help.find ("the settings you mix with") != std::string::npos);
}

TEST_CASE ("Console semantics: stale, locked, covered and read-only controls refuse", "[console][semantics]")
{
    Rig rig;
    const auto fader = rig.node ("Track 1 fader");
    const auto generation = rig.semantics.generation();
    rig.semantics.newWindow();
    CHECK (rig.semantics.perform (fader.id, generation, Action::setValue, -3.0) == ActionResult::staleGeneration);
    CHECK_THAT (rig.session->track (0).strip.faderDb.load(), WithinAbs (0.0, 1.0e-6));

    rig.semantics.setBlocked (true);
    CHECK (rig.act ("Track 1 fader", Action::setValue, -3.0) == ActionResult::blocked);
    rig.semantics.setBlocked (false);

    rig.session->track (0).automationMode.store ((int) AutomationMode::Read);
    CHECK (rig.act ("Track 1 fader", Action::setValue, -3.0) == ActionResult::disabled);
    CHECK (rig.act ("Track 1 level", Action::setValue, -3.0) == ActionResult::unsupported);
    CHECK (rig.setText ("Track 2 pan", "left") == ActionResult::badValue);
    CHECK (rig.semantics.perform ("track.99.fader", rig.semantics.generation(), Action::setValue)
           == ActionResult::unknownNode);
    CHECK_THAT (rig.session->track (0).strip.faderDb.load(), WithinAbs (0.0, 1.0e-6));
}

TEST_CASE ("Console semantics: presses, menus and focus reach the view and the controller", "[console][semantics]")
{
    Rig rig;
    CHECK (rig.act ("Track 5 record arm", Action::press) == ActionResult::done);
    CHECK (rig.act ("Track 5 insert slot", Action::press) == ActionResult::done);
    CHECK (rig.act ("Track 5 fader", Action::showMenu) == ActionResult::done);
    CHECK (rig.pressed == std::vector<std::string> { "track.4.arm", "track.4.insert" });
    CHECK (rig.menus == std::vector<std::string> { "track.4.fader" });

    CHECK (rig.act ("Track 12 pan", Action::focus) == ActionResult::done);
    CHECK (rig.model.focusedStrip() == 11);

    rig.semantics.setFrameBounds ({ { "track.11.pan", Rect { 10, 20, 30, 40 } } });
    CHECK (rig.node ("Track 12 pan").bounds == Rect { 10, 20, 30, 40 });
    CHECK (rig.node ("Track 13 pan").bounds.isEmpty());
}

TEST_CASE ("Console semantics: the master's mute, Tube EQ and tape write as its strip does",
           "[console][semantics][master]")
{
    using namespace duskstudio::console::testing;
    Rig rig;
    FakeTape tape;
    ConsoleHooks hooks;
    hooks.tape = tape.binding;
    rig.controller.setHooks (std::move (hooks));
    auto& master = rig.session->master();

    SECTION ("M mutes the master in READ too, where the fader is locked")
    {
        master.automationMode.store ((int) AutomationMode::Read);
        REQUIRE (rig.act ("Master mute", Action::toggle) == ActionResult::done);
        CHECK (master.mute.load());
        CHECK (rig.node ("Master mute").checked == true);
        CHECK_FALSE (rig.node ("Master fader").enabled);
    }
    SECTION ("the Tube EQ's gains, and its frequencies one step at a time")
    {
        REQUIRE (rig.setText ("Master EQ low boost", "+4.5") == ActionResult::done);
        CHECK_THAT (master.eqLfBoost.load(), WithinAbs (4.5, 1.0e-5));
        CHECK (master.eqEnabled.load());
        CHECK (rig.node ("Master EQ low boost").valueText == "4.5");

        master.eqHfBoostFreq.store (8000.0f);
        const auto freq = rig.node ("Master EQ high boost frequency");
        CHECK (freq.id == "master.eq.hfBoostFreq");
        CHECK (freq.valueText == "8k");
        CHECK_THAT (freq.value, WithinAbs (3.0, 1.0e-9));
        CHECK_THAT (freq.maximum, WithinAbs (6.0, 1.0e-9));
        REQUIRE (rig.act ("Master EQ high boost frequency", Action::increment) == ActionResult::done);
        CHECK_THAT (master.eqHfBoostFreq.load(), WithinAbs (10000.0, 1.0e-3));
        REQUIRE (rig.setText ("Master EQ low frequency", "55 Hz") == ActionResult::done);
        CHECK_THAT (master.eqLfFreq.load(), WithinAbs (60.0, 1.0e-3));
        CHECK (rig.setText ("Master EQ low frequency", "off") == ActionResult::badValue);

        CHECK (rig.act ("Master EQ high boost", Action::showMenu) == ActionResult::done);
        CHECK (rig.act ("Master EQ low attenuation", Action::showMenu) == ActionResult::unsupported);
        CHECK (rig.menus == std::vector<std::string> { "master.eq.hfBoost" });
    }
    SECTION ("the tape's controls by Tape Machine 2's own indices")
    {
        tape[kAutoComp] = 0.0f;
        REQUIRE (rig.setText ("Tape input gain", "3") == ActionResult::done);
        CHECK_THAT (tape[kInput], WithinAbs (3.0, 1.0e-5));
        CHECK (master.tapeEnabled.load());
        CHECK (rig.node ("Tape input gain").valueText == "3.0 dB");

        CHECK (rig.node ("Tape bias").valueText == "AUTO");
        CHECK (rig.setText ("Tape bias", "+12") == ActionResult::disabled);
        REQUIRE (rig.act ("Tape automatic bias", Action::toggle) == ActionResult::done);
        CHECK_THAT (tape[kAutoCal], WithinAbs (0.0, 1.0e-6));
        REQUIRE (rig.setText ("Tape bias", "+12") == ActionResult::done);
        CHECK_THAT (tape[kBias], WithinAbs (62.0, 1.0e-4));
        CHECK (rig.node ("Tape bias").valueText == "+12%");

        REQUIRE (rig.act ("American tape machine", Action::press) == ActionResult::done);
        CHECK_THAT (tape[kMachine], WithinAbs (1.0, 1.0e-6));
        CHECK (rig.node ("American tape machine").checked == true);
        CHECK (rig.node ("Swiss tape machine").checked == false);
        tape[kSpeed] = 3.0f;
        CHECK (rig.node ("Tape speed in inches per second").valueText == "3.75");
        REQUIRE (rig.act ("Swiss tape machine", Action::press) == ActionResult::done);
        CHECK (rig.node ("Tape speed in inches per second").valueText == "15*");

        REQUIRE (rig.act ("Tape gain link", Action::toggle) == ActionResult::done);
        CHECK_THAT (tape[kAutoComp], WithinAbs (1.0, 1.0e-6));
        REQUIRE (rig.setText ("Tape output gain", "4") == ActionResult::done);
        CHECK_THAT (tape[kInput], WithinAbs (-4.0, 1.0e-5));

        CHECK (rig.act ("Tape speed in inches per second", Action::showMenu) == ActionResult::done);
        CHECK (rig.act ("Show tape controls", Action::press) == ActionResult::done);
        CHECK (rig.pressed == std::vector<std::string> { "master.tape.expand" });
    }
    SECTION ("without Tape Machine 2 the module keeps its switch and editor")
    {
        rig.controller.setHooks ({});
        CHECK_FALSE (rig.semantics.findByTitle ("Tape input gain").has_value());
        CHECK_FALSE (rig.semantics.find ("master.tape.speed").has_value());
        CHECK (rig.semantics.find ("master.tape.enabled").has_value());
        CHECK (rig.semantics.find ("master.tape.editor").has_value());
        REQUIRE (rig.act ("TAPE enabled", Action::toggle) == ActionResult::done);
        CHECK (master.tapeEnabled.load());
    }
}
