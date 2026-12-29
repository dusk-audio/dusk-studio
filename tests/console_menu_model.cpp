#include <catch2/catch_test_macros.hpp>

#include "foundation/MenuModel.h"
#include "session/MidiBindings.h"
#include "session/Session.h"

#include <memory>
#include <string>
#include <vector>

using namespace duskstudio;
using dusk::MenuItem;
using dusk::MenuModel;

TEST_CASE ("Menu model: items carry ids, ticks, enabled states, swatches, headers, separators and submenus",
           "[console][menu]")
{
    std::vector<std::string> ran;
    MenuModel fader;
    fader.addItem (31, "Group 1", true, true, [&ran] { ran.push_back ("group 1"); })
         .addItem (32, "Group 2", false, false, [&ran] { ran.push_back ("group 2"); });

    MenuModel menu;
    menu.addHeader ("Track colour")
        .addColourItem (1, "Red", 0xffd05050u, false, [&ran] { ran.push_back ("red"); })
        .addSeparator()
        .addItem (1001, "Rename track...")
        .addSubMenu ("Fader group", std::move (fader));

    const auto& items = menu.items();
    REQUIRE (items.size() == 5);
    CHECK (items[0].kind == MenuItem::Kind::header);
    CHECK_FALSE (items[0].enabled);
    CHECK (items[1].colour == 0xffd05050u);
    CHECK (items[2].kind == MenuItem::Kind::separator);
    CHECK (items[4].kind == MenuItem::Kind::submenu);
    REQUIRE (items[4].submenu.size() == 2);
    CHECK (items[4].submenu[0].ticked);

    CHECK (menu.find (31) == &items[4].submenu[0]);
    CHECK (menu.find (0) == nullptr);
    CHECK (menu.findText ("Rename track...") == &items[3]);

    CHECK (menu.trigger (1));
    CHECK (menu.trigger (31));
    // A disabled item, an item with no action and an unknown id leave the
    // pick to the caller.
    CHECK_FALSE (menu.trigger (32));
    CHECK_FALSE (menu.trigger (1001));
    CHECK_FALSE (menu.trigger (77));
    CHECK (ran == std::vector<std::string> { "red", "group 1" });
}

TEST_CASE ("Learn menu: each strip control offers learn, and per-track ones the bank-following learn",
           "[console][menu][midi]")
{
    auto session = std::make_unique<Session>();
    struct Case
    {
        MidiBindingTarget kind;
        int index;
        bool banked;
        int position;
    };
    const std::vector<Case> cases {
        { MidiBindingTarget::TrackFader, 10, true, 3 },
        { MidiBindingTarget::TrackPan, 0, true, 1 },
        { MidiBindingTarget::TrackMute, 8, true, 1 },
        { MidiBindingTarget::TrackSolo, 7, true, 8 },
        { MidiBindingTarget::TrackArm, 23, true, 8 },
        { MidiBindingTarget::TrackHpfFreq, 4, true, 5 },
        { MidiBindingTarget::TrackCompThresh, 12, true, 5 },
        { MidiBindingTarget::TrackCompMakeup, 1, true, 2 },
        { MidiBindingTarget::TrackAuxSend, packTrackAux (9, 2), true, 2 },
        { MidiBindingTarget::TrackAuxSendPrePost, packTrackAux (9, 2), false, 0 },
        { MidiBindingTarget::TrackEqGain, packTrackEqBand (17, 1), true, 2 },
        { MidiBindingTarget::TrackEqFreq, packTrackEqBand (2, 3), true, 3 },
        { MidiBindingTarget::TrackEqQ, packTrackEqBand (5, 2), true, 6 },
    };
    for (const auto& c : cases)
    {
        const auto menu = midilearn::buildLearnMenu (*session, c.kind, c.index);
        INFO (nameForTarget (c.kind));
        REQUIRE_FALSE (menu.empty());
        CHECK (menu.items().front().kind == MenuItem::Kind::header);
        CHECK (menu.items().front().text == nameForTarget (c.kind));
        REQUIRE (menu.find (midilearn::kLearnMenuLearn) != nullptr);
        CHECK (menu.find (midilearn::kLearnMenuLearn)->text == "MIDI Learn (this track)...");
        const auto* banked = menu.find (midilearn::kLearnMenuLearnBanked);
        CHECK ((banked != nullptr) == c.banked);
        if (banked != nullptr)
            CHECK (banked->text == "MIDI Learn (follow bank, position " + std::to_string (c.position) + ")...");
        CHECK (menu.find (midilearn::kLearnMenuPressMode + 2) == nullptr);
    }

    const auto bus = midilearn::buildLearnMenu (*session, MidiBindingTarget::BusFader, 2);
    CHECK (bus.find (midilearn::kLearnMenuLearnBanked) == nullptr);
}

TEST_CASE ("Learn menu: its actions arm a learn, set a button mode and forget a binding", "[console][menu][midi]")
{
    auto session = std::make_unique<Session>();
    const int fader = 10;

    auto menu = midilearn::buildLearnMenu (*session, MidiBindingTarget::TrackFader, fader);
    REQUIRE (menu.trigger (midilearn::kLearnMenuLearn));
    CHECK (session->midiLearnPending.load() == packLearnTarget (MidiBindingTarget::TrackFader, fader));
    REQUIRE (menu.trigger (midilearn::kLearnMenuLearnBanked));
    CHECK (session->midiLearnPending.load() == packLearnTarget (MidiBindingTarget::TrackFaderBank, fader % 8));

    // The slot that owns the last touch is needed until the controller moves.
    menu = midilearn::buildLearnMenu (*session, MidiBindingTarget::TrackPluginParam, 10);
    REQUIRE (menu.findText ("MIDI Learn (follow bank, position 3)...") != nullptr);
    REQUIRE (menu.trigger (midilearn::kLearnMenuLearnBanked));
    CHECK (session->midiLearnPending.load() == packLearnTarget (MidiBindingTarget::TrackPluginParamBank, 10));

    MidiBinding mute;
    mute.channel = 3;
    mute.dataNumber = 64;
    mute.target = MidiBindingTarget::TrackMute;
    mute.targetIndex = 4;
    MidiBinding mmc;
    mmc.trigger = MidiBindingTrigger::MmcCommand;
    mmc.dataNumber = 2;
    mmc.target = MidiBindingTarget::TrackMuteBank;
    mmc.targetIndex = 4;
    session->midiBindings.mutate ([&] (std::vector<MidiBinding>& binds)
    {
        binds.push_back (mute);
        binds.push_back (mmc);
    });

    menu = midilearn::buildLearnMenu (*session, MidiBindingTarget::TrackMute, 4);
    REQUIRE (menu.findText ("Bound (this track): Ch 3 CC 64") != nullptr);
    CHECK_FALSE (menu.findText ("Bound (this track): Ch 3 CC 64")->enabled);
    CHECK (menu.findText ("Bound (banked): MMC Play") != nullptr);
    REQUIRE (menu.findText ("Button mode (this track)") != nullptr);
    CHECK (menu.find (midilearn::kLearnMenuPressMode)->ticked);
    CHECK (menu.find (midilearn::kLearnMenuPressMode)->text == "Press (momentary 127 \xe2\x86\x92 0)");

    REQUIRE (menu.trigger (midilearn::kLearnMenuPressMode + 1));
    CHECK (session->midiBindings.current()[0].buttonMode == MidiButtonMode::Toggle);
    menu = midilearn::buildLearnMenu (*session, MidiBindingTarget::TrackMute, 4);
    CHECK (menu.find (midilearn::kLearnMenuPressMode + 1)->ticked);

    REQUIRE (menu.trigger (midilearn::kLearnMenuBankedPressMode + 2));
    REQUIRE (session->midiBindings.current().size() == 1);
    CHECK (session->midiBindings.current()[0].target == MidiBindingTarget::TrackMute);
    REQUIRE (menu.trigger (midilearn::kLearnMenuPressMode + 2));
    CHECK (session->midiBindings.current().empty());

    // A continuous control's binding has no button mode.
    MidiBinding cc;
    cc.dataNumber = 7;
    cc.target = MidiBindingTarget::TrackFader;
    cc.targetIndex = fader;
    session->midiBindings.mutate ([&] (std::vector<MidiBinding>& binds) { binds.push_back (cc); });
    menu = midilearn::buildLearnMenu (*session, MidiBindingTarget::TrackFader, fader);
    CHECK (menu.findText ("Bound (this track): Ch - CC 7") != nullptr);
    CHECK (menu.findText ("Button mode (this track)") == nullptr);
    CHECK (menu.find (midilearn::kLearnMenuPressMode + 2) != nullptr);
}
