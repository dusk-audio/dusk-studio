#include "ConsoleMenus.h"

#include "ConsoleController.h"
#include "../FourKColours.h"
#include "../../engine/CompModeMap.h"
#include "../../session/MidiBindings.h"

#include <iterator>
#include <string>
#include <utility>

namespace duskstudio::console::menus
{
namespace
{
constexpr TrackColour kTrackColours[] = {
    { "Red", fourKColors::kHfRed },
    { "Orange", fourKColors::kHmOrange },
    { "Amber", fourKColors::kLmAmber },
    { "Green", fourKColors::kLfGreen },
    { "Cyan", fourKColors::kPanCyan },
    { "Blue", fourKColors::kHpfBlue },
    { "Purple", fourKColors::kSendPurple },
    { "Tan", fourKColors::kMasterTan },
};

template <typename Action, typename... Args>
std::function<void()> bind (const Action& action, Args... args)
{
    if (! action) return {};
    return [action, args...] { action (args...); };
}

void togglePreFader (ConsoleController& controller, const Session& session, int track, int send)
{
    const Parameter tap { Parameter::Kind::auxSendPreFader, track, send };
    controller.submit (Command::setParameterOf (tap, readParameter (session, tap) >= 0.5f ? 0.0f : 1.0f));
}

void resetSend (ConsoleController& controller, int track, int send, float fromDb)
{
    const auto control = (AutomationParam) ((int) AutomationParam::AuxSend1 + send);
    controller.submit (Command::setControlOf (Strip::channel, track, control, Gesture::begin, fromDb));
    controller.submit (Command::setControlOf (Strip::channel, track, control, Gesture::value,
                                              ChannelStripParams::kAuxSendOffDb));
    controller.submit (Command::setControlOf (Strip::channel, track, control, Gesture::end));
}

bool readLocked (const Session& session, int track)
{
    return session.track (track).automationMode.load (std::memory_order_relaxed) == (int) AutomationMode::Read;
}

// `id` is the row's own id, `item` the insert item it runs.
void addInsertItemAs (dusk::MenuModel& menu, int id, int item, std::string text, const StripMenuActions& actions,
                      bool enabled = true)
{
    auto run = bind (actions.insert, item);
    const bool pickable = enabled && static_cast<bool> (run);
    menu.addItem (id, std::move (text), pickable, false, std::move (run));
}

void addInsertItem (dusk::MenuModel& menu, int id, std::string text, const StripMenuActions& actions,
                    bool enabled = true)
{
    addInsertItemAs (menu, id, id, std::move (text), actions, enabled);
}

// An in-process insert has no crash watchdog to recover from.
void addReenable (dusk::MenuModel& menu, int id, const InsertMenuState& insert, const StripMenuActions& actions)
{
    if (insert.native) return;
    if (insert.crashed)
        addInsertItem (menu, id, "Re-enable plugin (crashed)", actions);
    else if (insert.autoBypassed)
        addInsertItem (menu, id, "Re-enable plugin (auto-bypassed)", actions);
}
} // namespace

const TrackColour* trackColours (int& count) noexcept
{
    count = static_cast<int> (std::size (kTrackColours));
    return kTrackColours;
}

dusk::MenuModel colourItems (const StripMenuActions& actions)
{
    dusk::MenuModel menu;
    menu.addHeader ("Track colour");
    int id = kColourFirst;
    for (const auto& colour : kTrackColours)
    {
        menu.addColourItem (id++, colour.name, colour.argb, false, bind (actions.colour, colour.argb));
    }
    return menu;
}

std::string trackMenuLabel (const Session& session, int track)
{
    const auto number = std::to_string (track + 1);
    const auto& source = session.track (track);
    return source.hasDefaultName (track) ? "Track " + number : number + ": " + source.name;
}

dusk::MenuModel cloneMenu (const Session& session, int track, const StripMenuActions& actions)
{
    dusk::MenuModel menu;
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
    {
        if (t == track) continue;
        auto run = bind (actions.cloneTo, t);
        const bool pickable = static_cast<bool> (run);
        menu.addItem (kCloneFirst + t, trackMenuLabel (session, t), pickable, false, std::move (run));
    }
    return menu;
}

dusk::MenuModel groupMenu (int currentGroup, const StripMenuActions& actions)
{
    dusk::MenuModel menu;
    for (int g = 0; g <= kFaderGroups; ++g)
    {
        auto run = bind (actions.group, g);
        const bool pickable = static_cast<bool> (run);
        menu.addItem (kGroupFirst + g, g == 0 ? std::string ("None") : "Group " + std::to_string (g), pickable,
                      currentGroup == g, std::move (run));
    }
    return menu;
}

dusk::MenuModel stripMenu (const Session& session, int track, const InsertMenuState& insert,
                           const StripMenuActions& actions)
{
    const auto& source = session.track (track);
    auto menu = colourItems (actions);
    menu.addSeparator();
    auto rename = actions.rename;
    const bool canRename = static_cast<bool> (rename);
    menu.addItem (kRename, "Rename track...", canRename, false, std::move (rename));

    if (insert.loaded || insert.hardware)
    {
        menu.addSeparator();
        addInsertItemAs (menu, kStripReplaceInsert, kInsertReplace, "Replace insert...", actions);
        addInsertItemAs (menu, kStripRemoveInsert, insert.hardware ? kInsertRemoveHardware : kInsertRemove,
                         "Remove insert", actions);
        if (insert.crashed)
            addInsertItemAs (menu, kStripReenable, kInsertReenable, "Re-enable plugin (crashed)", actions);
        else if (insert.autoBypassed)
            addInsertItemAs (menu, kStripReenable, kInsertReenable, "Re-enable plugin (auto-bypassed)", actions);
    }

    menu.addSeparator();
    menu.addSubMenu ("Clone to track...", cloneMenu (session, track, actions));
    menu.addSubMenu ("Fader group...",
                     groupMenu (source.strip.faderGroupId.load (std::memory_order_relaxed), actions));
    return menu;
}

dusk::MenuModel insertMenu (const InsertMenuState& insert, const StripMenuActions& actions)
{
    dusk::MenuModel menu;
    if (insert.loaded)
    {
        addInsertItem (menu, kInsertEditor, insert.editorOpen ? "Close editor" : "Open editor", actions);
        menu.addSeparator();
        addInsertItem (menu, kInsertReplace, "Replace insert...", actions);
        addInsertItem (menu, kInsertRemove, "Remove plugin", actions);
        addReenable (menu, kInsertReenable, insert, actions);
        menu.addSeparator();
        addInsertItem (menu, kInsertLearnLastTouched, "MIDI Learn last-touched parameter", actions, insert.lastTouched);
    }
    else if (insert.crashed)
    {
        // A crashed slot does not read as loaded, so its recovery needs its own branch.
        addInsertItem (menu, kInsertReplace, "Replace insert...", actions);
        addInsertItem (menu, kInsertRemove, "Remove plugin", actions);
        addInsertItem (menu, kInsertReenable, "Re-enable plugin (crashed)", actions);
    }
    else if (insert.restoreFailed)
    {
        addInsertItem (menu, kInsertReplace, "Replace insert...", actions);
        addInsertItem (menu, kInsertRemove, "Remove plugin", actions);
    }
    else if (insert.hardware)
    {
        addInsertItem (menu, kInsertEditHardware, "Edit hardware insert...", actions);
        menu.addSeparator();
        addInsertItem (menu, kInsertReplace, "Replace insert...", actions);
        addInsertItem (menu, kInsertRemoveHardware, "Remove hardware insert", actions);
    }
    else
    {
        addInsertItem (menu, kInsertAdd, "Add insert...", actions);
    }
    if (insert.multisample)
    {
        menu.addSeparator();
        addInsertItem (menu, kInsertSfzManager, "SFZ Manager...", actions);
    }
    return menu;
}

dusk::MenuModel automationMenu (int currentMode, std::function<void (int mode)> pick)
{
    static constexpr const char* kNames[] = { "Off", "Read", "Write", "Touch" };
    dusk::MenuModel menu;
    for (int mode = 0; mode < 4; ++mode)
        menu.addItem (mode + 1, kNames[mode], static_cast<bool> (pick), currentMode == mode, bind (pick, mode));
    return menu;
}

dusk::MenuModel eqMenu (const EqMenuState& state, const EqMenuActions& actions)
{
    using Mode = ChannelStripParams::EqMode;
    dusk::MenuModel menu;
    const auto type = [&] (int id, const char* text, Mode mode)
    {
        auto run = bind (actions.type, mode);
        const bool pickable = static_cast<bool> (run);
        menu.addItem (id, text, pickable, state.mode == mode, std::move (run));
    };
    type (kEqDigital, "Clean - Multi-Q 2", Mode::Digital);
    type (kEqEType, "Brown - E-series, classic", Mode::EType);
    type (kEqGType, "Black - G-series, modern", Mode::GType);
    if (state.bandChoice)
    {
        static constexpr const char* kBands[] { "HF", "HM", "LM", "LF" };
        menu.addSeparator();
        for (int band = 3; band >= 0; --band)
        {
            auto run = bind (actions.band, band);
            const bool pickable = static_cast<bool> (run);
            menu.addItem (kEqBandFirst + band, std::string ("Edit ") + kBands[band], pickable, state.band == band,
                          std::move (run));
        }
    }
    menu.addSeparator();
    auto reset = actions.reset;
    const bool canReset = static_cast<bool> (reset);
    menu.addItem (kEqReset, "Reset EQ", canReset, false, std::move (reset));
    menu.addSeparator();
    auto editor = actions.editor;
    const bool canOpen = static_cast<bool> (editor);
    menu.addItem (kEqEditor, "Open editor...", canOpen, false, std::move (editor));
    return menu;
}

dusk::MenuModel learnMenu (Session& session, MidiBindingTarget target, int index)
{
    return midilearn::buildLearnMenu (session, target, index);
}

dusk::MenuModel busEqLearnMenu (Session& session, int bus, int band)
{
    if (band < 0) return learnMenu (session, MidiBindingTarget::BusHpfFreq, bus);
    return learnMenu (session, MidiBindingTarget::BusEqGain, packBusEqBand (bus, band));
}

dusk::MenuModel busColourMenu (std::function<void (std::uint32_t argb)> pick)
{
    dusk::MenuModel menu;
    menu.addHeader ("Bus colour");
    int count = 0;
    const auto* colours = trackColours (count);
    for (int i = 0; i < count; ++i)
    {
        std::function<void()> action;
        if (pick) action = [pick, argb = colours[i].argb] { pick (argb); };
        menu.addColourItem (kColourFirst + i, colours[i].name, colours[i].argb, false, std::move (action));
    }
    return menu;
}

dusk::MenuModel busNameMenu (const StripServices& services, int bus)
{
    std::function<void (std::uint32_t)> pick;
    if (services.busColour)
        pick = [bus, run = services.busColour] (std::uint32_t argb) { run (bus, argb); };
    return busColourMenu (std::move (pick));
}

dusk::MenuModel eqHeaderMenu (std::function<void()> reset, std::function<void()> openEditor)
{
    dusk::MenuModel menu;
    const bool canReset = static_cast<bool> (reset);
    const bool canOpen = static_cast<bool> (openEditor);
    menu.addItem (kEqHeaderReset, "Reset EQ", canReset, false, std::move (reset));
    menu.addSeparator();
    menu.addItem (kEqHeaderEditor, "Open editor...", canOpen, false, std::move (openEditor));
    return menu;
}

dusk::MenuModel busEqSectionMenu (ConsoleController& controller, const StripServices& services, int bus)
{
    std::function<void()> openEditor;
    if (const auto toggle = services.toggleEditor)
        openEditor = [toggle, bus] { toggle ({ EditorKind::busEq, bus }); };
    return eqHeaderMenu ([&controller, bus]
    { controller.submit (Command::setParameterOf ({ Parameter::Kind::busEqReset, bus, 0 }, 1.0f)); },
                         std::move (openEditor));
}

dusk::MenuModel masterEqSectionMenu (ConsoleController& controller, const StripServices& services)
{
    std::function<void()> openEditor;
    if (const auto toggle = services.toggleEditor)
        openEditor = [toggle] { toggle ({ EditorKind::masterEq, 0 }); };
    return eqHeaderMenu ([&controller]
    { controller.submit (Command::setParameterOf ({ Parameter::Kind::masterEqReset, 0, 0 }, 1.0f)); },
                         std::move (openEditor));
}

dusk::MenuModel compModeMenu (const Session& session, ConsoleController& controller, int track)
{
    dusk::MenuModel menu;
    const int playing = comp::compModeOf (session.track (track).strip);
    const auto item = [&] (int id, const char* text, int mode)
    {
        menu.addItem (id, text, true, playing == mode, [&controller, track, mode]
        {
            controller.submit (Command::setParameterOf ({ Parameter::Kind::compMode, track, 0 }, static_cast<float> (mode)));
        });
    };
    item (kCompOpto, "OPTO", comp::kOptoMode);
    item (kCompFet, "FET", comp::kFetMode);
    item (kCompVca, "VCA", comp::kVcaMode);
    item (kCompDigital, "DIGITAL", comp::kDigitalMode);
    return menu;
}

dusk::MenuModel compMenu (const CompMenuActions& actions)
{
    dusk::MenuModel menu;
    auto reset = actions.reset;
    const bool canReset = static_cast<bool> (reset);
    menu.addItem (kCompReset, "Reset comp", canReset, false, std::move (reset));
    menu.addSeparator();
    auto editor = actions.editor;
    const bool canOpen = static_cast<bool> (editor);
    menu.addItem (kCompEditor, "Open editor...", canOpen, false, std::move (editor));
    return menu;
}

namespace
{
// None, then every track that can feed this compressor's sidechain.
void addSidechainSources (dusk::MenuModel& menu, const Session& session, ConsoleController& controller,
                          Strip strip, int index)
{
    using Kind = Parameter::Kind;
    const bool channel = strip == Strip::channel;
    const Parameter source { channel ? Kind::compKeySource : Kind::busCompKeySource, index };
    const int selected = static_cast<int> (readParameter (session, source));
    const auto pick = [&controller, source] (int track)
    {
        controller.submit (Command::setParameterOf (source, static_cast<float> (track)));
    };
    static constexpr int kNone = ChannelStripParams::kNoKeySource;
    menu.addItem (kCompKeyNone, "None", true, selected == kNone, [pick] { pick (kNone); });
    for (int track = 0; track < SessionLayout::kNumTracks; ++track)
        menu.addItem (kCompKeyTrack + track, trackMenuLabel (session, track),
                      ! channel || session.canKeyTrackFrom (index, track), selected == track,
                      [pick, track] { pick (track); });
}

void addSidechainListen (dusk::MenuModel& menu, const Session& session, ConsoleController& controller,
                         Strip strip, int index)
{
    using Kind = Parameter::Kind;
    const Parameter listen { strip == Strip::channel ? Kind::compKeyListen : Kind::busCompKeyListen, index };
    menu.addItem (kCompKeyListen, "SC Listen", true, readParameter (session, listen) >= 0.5f,
                  [&controller, &session, listen]
    {
        const bool listening = readParameter (session, listen) >= 0.5f;
        controller.submit (Command::setParameterOf (listen, listening ? 0.0f : 1.0f));
    });
}

void addCompKeyControls (dusk::MenuModel& menu, const Session& session, ConsoleController& controller,
                         Strip strip, int index)
{
    dusk::MenuModel sources;
    addSidechainSources (sources, session, controller, strip, index);
    menu.addSeparator();
    menu.addSubMenu ("Sidechain", std::move (sources));
    addSidechainListen (menu, session, controller, strip, index);
}
}

SidechainButtonFace sidechainButtonFace (const Session& session, int source)
{
    if (source < 0 || source >= SessionLayout::kNumTracks)
        return { "SIDECHAIN", false };
    return { "SC " + trackMenuLabel (session, source), true };
}

SidechainButtonFace sidechainButtonFace (const Session& session, Strip strip, int index)
{
    using Kind = Parameter::Kind;
    const Parameter source { strip == Strip::channel ? Kind::compKeySource : Kind::busCompKeySource, index };
    return sidechainButtonFace (session, static_cast<int> (readParameter (session, source)));
}

dusk::MenuModel sidechainMenu (const Session& session, ConsoleController& controller, Strip strip, int index)
{
    dusk::MenuModel menu;
    menu.dropdown.visibleRows = 8;
    addSidechainSources (menu, session, controller, strip, index);
    menu.addSeparator();
    addSidechainListen (menu, session, controller, strip, index);
    return menu;
}

dusk::MenuModel channelCompMenu (const Session& session, ConsoleController& controller, const StripServices& services,
                                 int track)
{
    CompMenuActions actions;
    actions.reset = [&controller, track]
    {
        controller.submit (Command::setParameterOf ({ Parameter::Kind::compReset, track, -1 }, 1.0f));
    };
    if (services.toggleEditor)
        actions.editor = [toggle = services.toggleEditor, isOpen = services.editorOpen, track]
        {
            const EditorRef editor { EditorKind::channelComp, track };
            if (! isOpen || ! isOpen (editor)) toggle (editor);
        };
    auto menu = compMenu (actions);
    addCompKeyControls (menu, session, controller, Strip::channel, track);
    return menu;
}

dusk::MenuModel busCompMenu (const Session& session, ConsoleController& controller, const StripServices& services, int bus)
{
    CompMenuActions actions;
    actions.reset = [&controller, bus]
    {
        controller.submit (Command::setParameterOf ({ Parameter::Kind::busCompReset, bus, -1 }, 1.0f));
    };
    if (services.toggleEditor)
        actions.editor = [toggle = services.toggleEditor, isOpen = services.editorOpen, bus]
        {
            const EditorRef editor { EditorKind::busComp, bus };
            if (! isOpen || ! isOpen (editor)) toggle (editor);
        };
    auto menu = compMenu (actions);
    addCompKeyControls (menu, session, controller, Strip::bus, bus);
    return menu;
}

dusk::MenuModel masterCompMenu (ConsoleController& controller, const StripServices& services)
{
    CompMenuActions actions;
    actions.reset = [&controller]
    {
        controller.submit (Command::setParameterOf ({ Parameter::Kind::masterCompReset, 0, -1 }, 1.0f));
    };
    if (services.toggleEditor)
        actions.editor = [toggle = services.toggleEditor, isOpen = services.editorOpen]
        {
            const EditorRef editor { EditorKind::masterComp, 0 };
            if (! isOpen || ! isOpen (editor)) toggle (editor);
        };
    return compMenu (actions);
}

dusk::MenuModel tapeMenu (std::function<void()> openEditor)
{
    dusk::MenuModel menu;
    const bool canOpen = static_cast<bool> (openEditor);
    menu.addItem (kTapeEditor, "Open editor...", canOpen, false, std::move (openEditor));
    return menu;
}

dusk::MenuModel tapeSectionMenu (const StripServices& services)
{
    std::function<void()> openEditor;
    if (const auto toggle = services.toggleEditor)
        openEditor = [toggle] { toggle ({ EditorKind::masterTape, 0 }); };
    return tapeMenu (std::move (openEditor));
}

dusk::MenuModel tapeSpeedMenu (const TapeBinding& tape, float stored, bool american,
                               std::function<void (float value)> pick)
{
    dusk::MenuModel menu;
    const auto* param = tape.param (tape.speed);
    if (param == nullptr) return menu;
    const int current = tape.speedChoice (stored);
    for (std::size_t i = 0; i < param->enumValues.size() && i < param->enumLabels.size(); ++i)
    {
        const int choice = static_cast<int> (i);
        std::function<void()> action;
        if (pick) action = [pick, value = param->enumValues[i]] { pick (value); };
        menu.addItem (choice + 1, tape.speedLabel (choice), american || ! tape.slowSpeed (choice), current == choice,
                      std::move (action));
    }
    return menu;
}

dusk::MenuModel tapeSpeedMenu (const Session& session, ConsoleController& controller)
{
    const auto& tape = controller.tape();
    const auto read = [&] (int index)
    { return readParameter (session, { Parameter::Kind::masterTapeParam, 0, index }, &tape); };
    const int index = tape.speed;
    const auto pick = [&controller, index] (float value)
    {
        controller.submit (Command::setParameterOf ({ Parameter::Kind::masterTapeParam, 0, index }, value));
    };
    return tapeSpeedMenu (tape, read (tape.speed), tape.american (read (tape.machine)), pick);
}

dusk::MenuModel sendMenu (int track, int send, bool preFader, const SendMenuActions& actions)
{
    dusk::MenuModel menu;
    menu.addHeader ("Track " + std::to_string (track + 1) + " AUX " + std::to_string (send + 1) + " send");
    const auto add = [&menu] (int id, const char* text, const std::function<void()>& action)
    {
        menu.addItem (id, text, static_cast<bool> (action), false, action);
    };
    add (kSendPrePost, preFader ? "Switch to POST-fader" : "Switch to PRE-fader", actions.togglePreFader);
    add (kSendReset, "Reset to off", actions.reset);
    menu.addSeparator();
    add (kSendLearnLevel, "MIDI Learn level...", actions.learnLevel);
    add (kSendLearnPrePost, "MIDI Learn pre/post...", actions.learnPreFader);
    return menu;
}

dusk::MenuModel sendsMenu (int track, const std::array<bool, 4>& preFader, const SendsMenuActions& actions)
{
    dusk::MenuModel menu;
    menu.addHeader ("Track " + std::to_string (track + 1) + " AUX sends");
    for (int send = 0; send < static_cast<int> (preFader.size()); ++send)
    {
        const bool pre = preFader[(std::size_t) send];
        auto run = bind (actions.togglePreFader, send);
        const bool pickable = static_cast<bool> (run);
        menu.addItem (kSendsTapFirst + send,
                      "AUX " + std::to_string (send + 1) + (pre ? ": PRE-fader" : ": POST-fader"), pickable, pre,
                      std::move (run));
    }
    menu.addSeparator();
    menu.addItem (kSendsReset, "Reset sends", static_cast<bool> (actions.reset), false, actions.reset);
    menu.addSeparator();
    menu.addItem (kSendsEditor, "Open AUX editor...", static_cast<bool> (actions.editor), false, actions.editor);
    return menu;
}

dusk::MenuModel sendMenu (Session& session, const ConsoleModel& model, ConsoleController& controller, int track,
                          int send, std::function<void (dusk::MenuModel learn)> showLearn)
{
    const bool pre = session.track (track).strip.auxSendPreFader[(std::size_t) send].load (std::memory_order_relaxed);
    const float shownDb = model.channel (track).auxSendDb[(std::size_t) send];
    const int packed = packTrackAux (track, send);
    SendMenuActions actions;
    actions.togglePreFader = [&controller, &session, track, send] { togglePreFader (controller, session, track, send); };
    // The mode can change while the menu is up, by an undo behind it among others.
    if (! readLocked (session, track))
        actions.reset = [&controller, &session, track, send, shownDb]
        {
            if (! readLocked (session, track)) resetSend (controller, track, send, shownDb);
        };
    if (showLearn)
    {
        actions.learnLevel = [showLearn, &session, packed]
        { showLearn (learnMenu (session, MidiBindingTarget::TrackAuxSend, packed)); };
        actions.learnPreFader = [showLearn, &session, packed]
        { showLearn (learnMenu (session, MidiBindingTarget::TrackAuxSendPrePost, packed)); };
    }
    return sendMenu (track, send, pre, actions);
}

dusk::MenuModel sendsMenu (Session& session, const ConsoleModel& model, ConsoleController& controller, int track,
                           std::function<void()> openEditor)
{
    const auto& source = session.track (track).strip;
    std::array<bool, 4> pre {};
    std::array<float, 4> shown {};
    for (std::size_t send = 0; send < pre.size(); ++send)
    {
        pre[send] = source.auxSendPreFader[send].load (std::memory_order_relaxed);
        shown[send] = model.channel (track).auxSendDb[send];
    }
    SendsMenuActions actions;
    actions.togglePreFader = [&controller, &session, track] (int send) { togglePreFader (controller, session, track, send); };
    if (! readLocked (session, track))
        actions.reset = [&controller, &session, track, shown]
        {
            if (readLocked (session, track)) return;
            for (int send = 0; send < static_cast<int> (shown.size()); ++send)
                resetSend (controller, track, send, shown[(std::size_t) send]);
        };
    actions.editor = std::move (openEditor);
    return sendsMenu (track, pre, actions);
}
} // namespace duskstudio::console::menus
