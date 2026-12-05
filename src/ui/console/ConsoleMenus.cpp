#include "ConsoleMenus.h"

#include "../FourKColours.h"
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

dusk::MenuModel cloneMenu (const Session& session, int track, const StripMenuActions& actions)
{
    dusk::MenuModel menu;
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
    {
        if (t == track) continue;
        auto run = bind (actions.cloneTo, t);
        const bool pickable = static_cast<bool> (run);
        menu.addItem (kCloneFirst + t, std::to_string (t + 1) + ": " + session.track (t).name, pickable, false,
                      std::move (run));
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

dusk::MenuModel learnMenu (Session& session, MidiBindingTarget target, int index)
{
    return midilearn::buildLearnMenu (session, target, index);
}
} // namespace duskstudio::console::menus
