#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#if defined(_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
#endif

#include "ui/a11y/AccessibilityBridge.h"
#include "ui/a11y/AccessibilityRegistry.h"
#include "ui/console/ConsoleAccessibility.h"
#include "ui/console/ConsoleMenus.h"
#include "session/MidiBindings.h"
#include "TestConsoleTape.h"

#if DUSKSTUDIO_HAS_ACCESSKIT
#include "ui/a11y/AccessKitAdapter.h"
#include "ui/a11y/AccessKitTree.h"
#endif

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;
namespace a11y = duskstudio::a11y;

namespace
{
struct Rig
{
    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    ConsoleController controller { *session, model, transport, [] { return 48000.0; } };
    StripServices strips;
    ShellServices shell;
    std::vector<std::pair<int, StripPress>> pressed;
    std::vector<EditorRef> editors;
    std::vector<std::pair<Strip, int>> renames;
    std::vector<std::pair<int, std::uint32_t>> busColours;
    dusk::MenuModel lastMenu;
    int menusShown = 0, framesRequested = 0;
    float cover = 0.0f;
    bool windowShown = true;
    std::unique_ptr<ConsoleAccessibility> accessibility;
    a11y::AccessibilityBridge bridge;

    Rig()
    {
        strips.press = [this] (int track, StripPress press) { pressed.emplace_back (track, press); return true; };
        strips.toggleEditor = [this] (EditorRef editor) { editors.push_back (editor); };
        strips.busColour = [this] (int bus, std::uint32_t argb) { busColours.emplace_back (bus, argb); };
        shell.showMenu = [this] (dusk::MenuModel menu, float, float)
        {
            if (menu.empty()) return;
            ++menusShown;
            lastMenu = std::move (menu);
        };
        shell.coverDim = [this] { return cover; };
        accessibility = std::make_unique<ConsoleAccessibility> (*session, model, controller, strips, shell);
        accessibility->setRename ([this] (Strip strip, int index) { renames.emplace_back (strip, index); });
        attach (bridge);
    }

    void attach (a11y::AccessibilityBridge& target)
    {
        accessibility->attach (target, [this] { ++framesRequested; }, [this] { return windowShown; });
    }

    // What an adapter does when a screen reader first reads the window.
    void activate()
    {
        REQUIRE (bridge.enrollWithoutAdapterForTest());
        REQUIRE (a11y::AccessibilityRegistry::process().requestActivation (bridge.tokenForTest()));
        bridge.pump();
        REQUIRE (bridge.isActive());
    }

    a11y::Node node (const std::string& id)
    {
        const auto nodes = accessibility->accessibleNodes();
        const auto found = std::find_if (nodes.begin(), nodes.end(), [&id] (const a11y::Node& n) { return n.id == id; });
        INFO (id);
        REQUIRE (found != nodes.end());
        return *found;
    }

    a11y::ActionResult act (const std::string& id, a11y::Action action, double value = 0.0)
    {
        return accessibility->perform (id, accessibility->semantics().generation(), action, value, {});
    }
};
} // namespace

TEST_CASE ("Console accessibility builds its tree only once assistive technology reads the window",
           "[a11y][console]")
{
    Rig rig;
    REQUIRE (rig.bridge.enrollWithoutAdapterForTest());
    rig.bridge.pump();
    CHECK_FALSE (rig.bridge.isActive());
    CHECK (rig.framesRequested == 0);

    REQUIRE (a11y::AccessibilityRegistry::process().requestActivation (rig.bridge.tokenForTest()));
    rig.bridge.pump();
    CHECK (rig.bridge.isActive());
    CHECK (rig.framesRequested == 1);
    rig.bridge.pump();
    CHECK (rig.framesRequested == 1);

    REQUIRE (a11y::AccessibilityRegistry::process().requestDeactivation (rig.bridge.tokenForTest()));
    rig.bridge.pump();
    CHECK_FALSE (rig.bridge.isActive());
}

TEST_CASE ("Console accessibility gives every strip its titles, values and roles", "[a11y][console]")
{
    Rig rig;
    const auto nodes = rig.accessibility->accessibleNodes();
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
    {
        const auto id = "track." + std::to_string (t);
        const auto strip = std::find_if (nodes.begin(), nodes.end(), [&id] (const a11y::Node& n) { return n.id == id; });
        INFO (id);
        REQUIRE (strip != nodes.end());
        CHECK (strip->label == "Track " + std::to_string (t + 1));
        CHECK (strip->role == a11y::Role::group);
        CHECK (strip->parent.empty());
    }

    rig.session->track (2).strip.faderDb.store (-95.0f);
    rig.session->track (2).strip.pan.store (-0.42f);
    rig.session->track (2).strip.mute.store (true);
    const auto fader = rig.node ("track.2.fader");
    CHECK (fader.label == "Track 3 fader");
    CHECK (fader.parent == "track.2");
    CHECK (fader.role == a11y::Role::slider);
    CHECK (fader.valueText == "-INF dB");
    CHECK_THAT (fader.minimum, WithinAbs (ChannelStripParams::kFaderMinDb, 1.0e-6));
    CHECK (a11y::offers (fader.actions, a11y::Action::setValue));
    CHECK (a11y::offers (fader.actions, a11y::Action::showMenu));
    CHECK (rig.node ("track.2.pan").valueText == "L42");
    const auto mute = rig.node ("track.2.mute");
    CHECK (mute.label == "Track 3 mute");
    CHECK (mute.role == a11y::Role::toggle);
    CHECK (mute.checked == std::optional<bool> (true));
    CHECK (rig.node ("track.2.meter").role == a11y::Role::meter);
    CHECK (rig.node ("aux.0.return").label == "Aux 1 return fader");
}

TEST_CASE ("Console accessibility places what the frame drew, and leaves the rest of the strips empty",
           "[a11y][console]")
{
    Rig rig;
    rig.activate();

    ConsoleFrames frames;
    frames.shown[0] = true;
    frames.channel[0] = { 0, 0, 100, 500 };
    frames.bus[1] = { 900, 0, 120, 500 };
    rig.accessibility->frameDrawn ({ { "track.0.fader", Rect { 10, 20, 30, 40 } } }, frames, 5.0f, 7.0f, 2.0f);

    const auto fader = rig.node ("track.0.fader");
    CHECK_THAT (fader.bounds.x, WithinAbs (25.0, 1.0e-9));
    CHECK_THAT (fader.bounds.y, WithinAbs (47.0, 1.0e-9));
    CHECK_THAT (fader.bounds.width, WithinAbs (60.0, 1.0e-9));
    CHECK_THAT (fader.bounds.height, WithinAbs (80.0, 1.0e-9));
    CHECK_THAT (rig.node ("track.0").bounds.width, WithinAbs (200.0, 1.0e-9));
    CHECK_THAT (rig.node ("bus.1").bounds.x, WithinAbs (1805.0, 1.0e-9));
    // Drawn controls only: a section not drawn yet, and every strip off the page.
    CHECK (rig.node ("track.0.eq.hf.gain").bounds.isEmpty());
    CHECK (rig.node ("track.23").bounds.isEmpty());
    CHECK (rig.node ("track.23.fader").bounds.isEmpty());

    SECTION ("the horizontal scrollbar stays in the viewport and moves the console")
    {
        using a11y::Action;
        using a11y::ActionResult;
        CHECK (rig.act ("scroll", Action::setValue, 0.0) == ActionResult::unknownNode);
        float offset = 48.0f;
        rig.accessibility->setScrollHandler ([&offset] (float value) { offset = value; return true; });
        rig.accessibility->scrollBarDrawn ({ 8.0, 540.0, 620.0, 10.0 }, offset, 400.0, 48.0);
        const auto bar = rig.node ("scroll");
        CHECK (bar.role == a11y::Role::horizontalScrollBar);
        CHECK (bar.label == "Console horizontal scrollbar");
        CHECK (bar.parent.empty());
        CHECK_THAT (bar.bounds.x, WithinAbs (8.0, 1.0e-9));
        CHECK_THAT (bar.bounds.y, WithinAbs (540.0, 1.0e-9));
        CHECK_THAT (bar.bounds.width, WithinAbs (620.0, 1.0e-9));
        CHECK_THAT (bar.bounds.height, WithinAbs (10.0, 1.0e-9));
        CHECK_THAT (bar.value, WithinAbs (48.0, 1.0e-9));
        CHECK_THAT (bar.minimum, WithinAbs (0.0, 1.0e-9));
        CHECK_THAT (bar.maximum, WithinAbs (400.0, 1.0e-9));
       #if DUSKSTUDIO_HAS_ACCESSKIT
        const std::unique_ptr<accesskit_node, decltype (&accesskit_node_free)> built (a11y::buildNode (bar),
                                                                                    accesskit_node_free);
        CHECK (accesskit_node_role (built.get()) == ACCESSKIT_ROLE_SCROLL_BAR);
        const auto orientation = accesskit_node_orientation (built.get());
        REQUIRE (orientation.has_value);
        CHECK (orientation.value == ACCESSKIT_ORIENTATION_HORIZONTAL);
        CHECK (accesskit_node_supports_action (built.get(), ACCESSKIT_ACTION_SET_VALUE));
        CHECK (accesskit_node_supports_action (built.get(), ACCESSKIT_ACTION_INCREMENT));
        CHECK (accesskit_node_supports_action (built.get(), ACCESSKIT_ACTION_DECREMENT));
       #endif

        const auto requested = rig.framesRequested;
        REQUIRE (rig.act ("scroll", Action::setValue, 200.0) == ActionResult::done);
        CHECK (rig.framesRequested == requested + 1);
        CHECK_THAT (offset, WithinAbs (200.0, 1.0e-9));
        REQUIRE (rig.act ("scroll", Action::increment) == ActionResult::done);
        CHECK_THAT (offset, WithinAbs (248.0, 1.0e-9));
        REQUIRE (rig.act ("scroll", Action::decrement) == ActionResult::done);
        CHECK_THAT (offset, WithinAbs (200.0, 1.0e-9));
        REQUIRE (rig.act ("scroll", Action::setValue, 600.0) == ActionResult::done);
        CHECK_THAT (offset, WithinAbs (400.0, 1.0e-9));

        const auto generation = rig.accessibility->semantics().generation();
        CHECK (rig.accessibility->perform ("scroll", generation - 1, Action::increment, 0.0, {})
               == ActionResult::staleGeneration);
        CHECK (rig.act ("scroll", Action::setValue, std::numeric_limits<double>::infinity()) == ActionResult::badValue);
        rig.cover = 0.5f;
        CHECK (rig.act ("scroll", Action::decrement) == ActionResult::blocked);
        CHECK_THAT (offset, WithinAbs (400.0, 1.0e-9));
        rig.cover = 0.0f;
        rig.windowShown = false;
        CHECK (rig.act ("scroll", Action::decrement) == ActionResult::blocked);
        CHECK_THAT (offset, WithinAbs (400.0, 1.0e-9));
        rig.windowShown = true;
        rig.accessibility->hideScrollBar();
        const auto nodes = rig.accessibility->accessibleNodes();
        CHECK (std::none_of (nodes.begin(), nodes.end(), [] (const a11y::Node& node) { return node.id == "scroll"; }));
        CHECK (rig.act ("scroll", Action::setValue, 0.0) == ActionResult::unknownNode);
    }
}

TEST_CASE ("Console accessibility runs requests through the semantics and refuses stale, covered and locked ones",
           "[a11y][console]")
{
    Rig rig;
    REQUIRE (rig.act ("track.2.fader", a11y::Action::setValue, -6.0) == a11y::ActionResult::done);
    CHECK_THAT (rig.session->track (2).strip.faderDb.load(), WithinAbs (-6.0, 1.0e-5));
    CHECK_FALSE (rig.session->track (2).strip.faderTouched.load());
    REQUIRE (rig.act ("track.0.mute", a11y::Action::toggle) == a11y::ActionResult::done);
    CHECK (rig.session->track (0).strip.mute.load());

    const auto oldGeneration = rig.accessibility->semantics().generation();
    a11y::AccessibilityBridge next;
    rig.attach (next);
    CHECK (rig.accessibility->perform ("track.2.fader", oldGeneration, a11y::Action::setValue, -3.0, {})
           == a11y::ActionResult::staleGeneration);
    CHECK_THAT (rig.session->track (2).strip.faderDb.load(), WithinAbs (-6.0, 1.0e-5));

    rig.cover = 0.5f;
    CHECK (rig.act ("track.2.fader", a11y::Action::setValue, -3.0) == a11y::ActionResult::blocked);
    rig.cover = 0.0f;

    rig.session->track (2).automationMode.store ((int) AutomationMode::Read);
    CHECK_FALSE (rig.node ("track.2.fader").enabled);
    CHECK (rig.act ("track.2.fader", a11y::Action::setValue, -3.0) == a11y::ActionResult::disabled);
    CHECK (rig.act ("track.2.nothing", a11y::Action::press) == a11y::ActionResult::unknownNode);
}

TEST_CASE ("Console accessibility hands presses, menus and focus to the strip, the shell and the model",
           "[a11y][console]")
{
    Rig rig;
    REQUIRE (rig.act ("track.2.arm", a11y::Action::press) == a11y::ActionResult::done);
    REQUIRE (rig.pressed.size() == 1);
    CHECK (rig.pressed[0] == std::make_pair (2, StripPress::arm));

    REQUIRE (rig.act ("track.0.fader", a11y::Action::showMenu) == a11y::ActionResult::done);
    REQUIRE (rig.act ("track.0.name", a11y::Action::showMenu) == a11y::ActionResult::done);
    REQUIRE (rig.act ("track.0.automation", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (rig.menusShown == 3);

    REQUIRE (rig.act ("track.4.fader", a11y::Action::focus) == a11y::ActionResult::done);
    CHECK (rig.model.focusedStrip() == 4);
    CHECK (rig.node ("track.4.fader").focused);
    CHECK_FALSE (rig.node ("track.4").focused);
    REQUIRE (rig.act ("bus.1.pan", a11y::Action::focus) == a11y::ActionResult::done);
    CHECK (rig.node ("bus.1.pan").focused);
    CHECK_FALSE (rig.node ("track.4").focused);
    REQUIRE (rig.act ("master.fader", a11y::Action::focus) == a11y::ActionResult::done);
    CHECK (rig.node ("master.fader").focused);
    CHECK_FALSE (rig.node ("bus.1.pan").focused);
    REQUIRE (rig.act ("track.5.pan", a11y::Action::focus) == a11y::ActionResult::done);
    CHECK (rig.node ("track.5.pan").focused);
    CHECK_FALSE (rig.node ("master.fader").focused);
    REQUIRE (rig.act ("master.fader", a11y::Action::focus) == a11y::ActionResult::done);
    rig.controller.submit ({ Command::Kind::focusStrip, 6, false });
    CHECK (rig.node ("track.6").focused);
    CHECK_FALSE (rig.node ("master.fader").focused);
}

TEST_CASE ("Console accessibility presses a bus's name, editors and automation as a pointer does", "[a11y][console]")
{
    Rig rig;
    REQUIRE (rig.act ("bus.1.name", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (rig.renames == std::vector<std::pair<Strip, int>> { { Strip::bus, 1 } });

    REQUIRE (rig.act ("bus.1.eq.editor", a11y::Action::press) == a11y::ActionResult::done);
    REQUIRE (rig.act ("bus.3.comp.editor", a11y::Action::press) == a11y::ActionResult::done);
    REQUIRE (rig.editors.size() == 2);
    CHECK (rig.editors[0] == EditorRef { EditorKind::busEq, 1 });
    CHECK (rig.editors[1] == EditorRef { EditorKind::busComp, 3 });

    REQUIRE (rig.act ("bus.2.automation", a11y::Action::press) == a11y::ActionResult::done);
    REQUIRE (rig.menusShown == 1);
    const auto* write = rig.lastMenu.findText ("Write");
    REQUIRE (write != nullptr);
    REQUIRE (rig.lastMenu.trigger (write->id));
    CHECK (rig.session->bus (2).strip.automationMode.load() == (int) AutomationMode::Write);

    const bool eqWasOn = rig.session->bus (1).strip.eqEnabled.load();
    REQUIRE (rig.act ("bus.1.eq.enabled", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (rig.session->bus (1).strip.eqEnabled.load() != eqWasOn);
    REQUIRE (rig.act ("bus.0.solo", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (rig.session->anyBusSoloed());
    CHECK (rig.act ("bus.4.name", a11y::Action::press) == a11y::ActionResult::unknownNode);
}

TEST_CASE ("Console accessibility reaches every compressor's editor and COMP menu", "[a11y][console][comp]")
{
    Rig rig;
    REQUIRE (rig.act ("track.3.comp.editor", a11y::Action::press) == a11y::ActionResult::done);
    REQUIRE (rig.editors.size() == 1);
    CHECK (rig.editors[0] == EditorRef { EditorKind::channelComp, 3 });

    for (const auto action : { a11y::Action::press, a11y::Action::showMenu })
    {
        rig.session->track (3).strip.compMode.store (0);
        REQUIRE (rig.act ("track.3.comp.mode", action) == a11y::ActionResult::done);
        const auto* digital = rig.lastMenu.findText ("DIGITAL");
        REQUIRE (digital != nullptr);
        REQUIRE (rig.lastMenu.trigger (digital->id));
        CHECK (rig.session->track (3).strip.compMode.load() == 6);
        REQUIRE (rig.act ("track.3.comp.mode", action) == a11y::ActionResult::done);
        const auto* vca = rig.lastMenu.findText ("VCA");
        REQUIRE (vca != nullptr);
        REQUIRE (rig.lastMenu.trigger (vca->id));
        CHECK (rig.session->track (3).strip.compMode.load() == 2);
    }
    REQUIRE (rig.act ("track.3.comp", a11y::Action::showMenu) == a11y::ActionResult::done);
    CHECK (rig.lastMenu.findText ("Reset comp") != nullptr);
    CHECK (rig.lastMenu.findText ("VCA") == nullptr);

    REQUIRE (rig.act ("track.3.comp.vcaThreshold", a11y::Action::showMenu) == a11y::ActionResult::done);
    CHECK (rig.lastMenu.findText ("MIDI Learn (this track)...") != nullptr);
    REQUIRE (rig.lastMenu.trigger (midilearn::kLearnMenuLearn));
    CHECK (rig.session->midiLearnPending.load() == packLearnTarget (MidiBindingTarget::TrackCompThresh, 3));

    for (const char* id : { "bus.2.comp", "master.comp" })
    {
        INFO (id);
        REQUIRE (rig.act (id, a11y::Action::showMenu) == a11y::ActionResult::done);
        CHECK (rig.lastMenu.findText ("Reset comp") != nullptr);
        CHECK (rig.lastMenu.findText ("Open editor...") != nullptr);
        CHECK (rig.lastMenu.findText ("VCA") == nullptr);
    }
}

TEST_CASE ("Console accessibility opens a bus's menus as a right-click does", "[a11y][console]")
{
    Rig rig;
    REQUIRE (rig.act ("bus.2.name", a11y::Action::showMenu) == a11y::ActionResult::done);
    CHECK (rig.lastMenu.findText ("Bus colour") != nullptr);
    const auto* cyan = rig.lastMenu.findText ("Cyan");
    REQUIRE (cyan != nullptr);
    REQUIRE (rig.lastMenu.trigger (cyan->id));
    REQUIRE (rig.busColours.size() == 1);
    CHECK (rig.busColours[0].first == 2);
    CHECK (rig.busColours[0].second == cyan->colour);

    rig.session->bus (2).strip.eqLfGainDb.store (4.0f);
    REQUIRE (rig.act ("bus.2.eq", a11y::Action::showMenu) == a11y::ActionResult::done);
    REQUIRE (rig.lastMenu.trigger (menus::kEqHeaderReset));
    CHECK_THAT (rig.session->bus (2).strip.eqLfGainDb.load(), WithinAbs (0.0, 1.0e-6));
    REQUIRE (rig.lastMenu.trigger (menus::kEqHeaderEditor));
    REQUIRE (rig.editors.size() == 1);
    CHECK (rig.editors[0] == EditorRef { EditorKind::busEq, 2 });

    const std::pair<const char*, int> learned[] = {
        { "fader", packLearnTarget (MidiBindingTarget::BusFader, 2) },
        { "pan", packLearnTarget (MidiBindingTarget::BusPan, 2) },
        { "mute", packLearnTarget (MidiBindingTarget::BusMute, 2) },
        { "solo", packLearnTarget (MidiBindingTarget::BusSolo, 2) },
        { "eq.hpf", packLearnTarget (MidiBindingTarget::BusHpfFreq, 2) },
        { "eq.lf", packLearnTarget (MidiBindingTarget::BusEqGain, packBusEqBand (2, 0)) },
        { "eq.hf", packLearnTarget (MidiBindingTarget::BusEqGain, packBusEqBand (2, 2)) },
    };
    for (const auto& [control, pending] : learned)
    {
        INFO (control);
        REQUIRE (rig.act (std::string ("bus.2.") + control, a11y::Action::showMenu) == a11y::ActionResult::done);
        REQUIRE (rig.lastMenu.trigger (midilearn::kLearnMenuLearn));
        CHECK (rig.session->midiLearnPending.load() == pending);
    }
    CHECK (rig.act ("bus.2.comp.threshold", a11y::Action::showMenu) == a11y::ActionResult::unsupported);
}

#if DUSKSTUDIO_HAS_ACCESSKIT
TEST_CASE ("Console accessibility takes a screen reader's request through the bridge to the session",
           "[a11y][console]")
{
    Rig rig;
    rig.activate();
    const auto nodes = rig.accessibility->accessibleNodes();
    const auto indexOf = [&nodes] (const std::string& id)
    {
        const auto found = std::find_if (nodes.begin(), nodes.end(), [&id] (const a11y::Node& n) { return n.id == id; });
        REQUIRE (found != nodes.end());
        // Node ids follow the first tree's order, after the window's own.
        return static_cast<accesskit_node_id> (2 + (found - nodes.begin()));
    };
    const auto post = [&rig] (accesskit_node_id target, accesskit_action action, std::optional<double> value = {})
    {
        accesskit_action_request request {};
        request.action = action;
        request.target_node = target;
        if (value)
        {
            request.data.has_value = true;
            request.data.value.tag = ACCESSKIT_ACTION_DATA_NUMERIC_VALUE;
            request.data.value.numeric_value = *value;
        }
        REQUIRE (a11y::postRequest (rig.bridge.tokenForTest(), request));
        rig.bridge.pump();
        const auto outcomes = rig.bridge.takeOutcomes();
        REQUIRE (outcomes.size() == 1);
        return outcomes[0].result;
    };

    CHECK (post (indexOf ("track.2.fader"), ACCESSKIT_ACTION_SET_VALUE, -12.0) == a11y::ActionResult::done);
    CHECK_THAT (rig.session->track (2).strip.faderDb.load(), WithinAbs (-12.0, 1.0e-5));
    CHECK (post (indexOf ("track.5.mute"), ACCESSKIT_ACTION_CLICK) == a11y::ActionResult::done);
    CHECK (rig.session->track (5).strip.mute.load());
    rig.session->track (1).automationMode.store ((int) AutomationMode::Read);
    rig.bridge.pump();
    rig.accessibility->refresh (true);
    rig.bridge.pump();
    CHECK (post (indexOf ("track.1.fader"), ACCESSKIT_ACTION_SET_VALUE, -3.0) == a11y::ActionResult::disabled);
}
#endif

TEST_CASE ("Console accessibility presses the master's editors and opens its menus as a pointer does",
           "[a11y][console][master]")
{
    using namespace duskstudio::console::testing;
    Rig rig;
    FakeTape tape;
    ConsoleHooks hooks;
    hooks.tape = tape.binding;
    rig.controller.setHooks (std::move (hooks));
    int expanded = 0;
    rig.accessibility->setExpandTape ([&expanded] { ++expanded; });

    CHECK (rig.act ("master.eq.editor", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (rig.act ("master.comp.editor", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (rig.act ("master.tape.editor", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::masterEq, 0 }, { EditorKind::masterComp, 0 },
                                                   { EditorKind::masterTape, 0 } });
    CHECK (rig.act ("master.tape.expand", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (expanded == 1);

    auto& master = rig.session->master();
    master.eqLfBoost.store (5.0f);
    REQUIRE (rig.act ("master.eq", a11y::Action::showMenu) == a11y::ActionResult::done);
    REQUIRE (rig.lastMenu.trigger (menus::kEqHeaderReset));
    CHECK_THAT (master.eqLfBoost.load(), WithinAbs (0.0, 1.0e-6));

    REQUIRE (rig.act ("master.tape", a11y::Action::showMenu) == a11y::ActionResult::done);
    REQUIRE (rig.lastMenu.trigger (menus::kTapeEditor));
    CHECK (rig.editors.back() == EditorRef { EditorKind::masterTape, 0 });

    REQUIRE (rig.act ("master.tape.speed", a11y::Action::press) == a11y::ActionResult::done);
    REQUIRE (rig.lastMenu.trigger (3));
    CHECK_THAT (tape[kSpeed], WithinAbs (2.0, 1.0e-6));
    CHECK (master.tapeEnabled.load());

    const int before = rig.menusShown;
    for (const char* control : { "master.fader", "master.eq.lfBoost", "master.eq.hfBoost" })
    {
        INFO (control);
        CHECK (rig.act (control, a11y::Action::showMenu) == a11y::ActionResult::done);
    }
    CHECK (rig.menusShown == before + 3);

    REQUIRE (rig.act ("master.automation", a11y::Action::press) == a11y::ActionResult::done);
    REQUIRE (rig.lastMenu.trigger (2));
    CHECK (master.automationMode.load() == (int) AutomationMode::Read);
}
