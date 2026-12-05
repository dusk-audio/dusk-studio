#pragma once

#include "StripServices.h"
#include "../../foundation/MenuModel.h"
#include "../../session/Session.h"

#include <cstdint>
#include <functional>

namespace duskstudio { enum class MidiBindingTarget : int; }

// The console's menus as data. Each item carries its action, so whatever shows
// the menu only has to run the pick. The texts and the order are the JUCE
// strip's, which the scenarios and the manual quote.
namespace duskstudio::console::menus
{
// The insert slot's items, the JUCE slot menu's ids.
inline constexpr int kInsertEditor = 2001;
inline constexpr int kInsertReplace = 2002;
inline constexpr int kInsertRemove = 2003;
inline constexpr int kInsertReenable = 2004;
inline constexpr int kInsertLearnLastTouched = 2005;
inline constexpr int kInsertEditHardware = 2006;
inline constexpr int kInsertRemoveHardware = 2007;
inline constexpr int kInsertAdd = 2010;
inline constexpr int kInsertSfzManager = 2011;

// The strip menu's own items. Its insert rows run the insert items above under
// ids of their own, clear of the clone range.
inline constexpr int kColourFirst = 1;
inline constexpr int kRename = 1001;
inline constexpr int kStripReplaceInsert = 1010;
inline constexpr int kStripRemoveInsert = 1011;
inline constexpr int kStripReenable = 1012;
inline constexpr int kCloneFirst = 2000;
inline constexpr int kGroupFirst = 2100;

inline constexpr int kFaderGroups = 8;

struct TrackColour
{
    const char* name;
    std::uint32_t argb;
};

// The colour presets, in the order the menu lists them.
const TrackColour* trackColours (int& count) noexcept;

struct StripMenuActions
{
    std::function<void (std::uint32_t argb)> colour;
    std::function<void()> rename;
    std::function<void (int destination)> cloneTo;
    std::function<void (int group)> group;
    // An insert item, by its id above.
    std::function<void (int item)> insert;
};

// An item whose action is missing is listed but cannot be picked.
dusk::MenuModel colourItems (const StripMenuActions& actions);
dusk::MenuModel cloneMenu (const Session& session, int track, const StripMenuActions& actions);
dusk::MenuModel groupMenu (int currentGroup, const StripMenuActions& actions);

// The strip's right-click menu: colours, Rename, the insert's Replace, Remove and
// Re-enable while the slot holds something, then Clone and Fader group.
dusk::MenuModel stripMenu (const Session& session, int track, const InsertMenuState& insert,
                           const StripMenuActions& actions);

// The insert slot's right-click menu.
dusk::MenuModel insertMenu (const InsertMenuState& insert, const StripMenuActions& actions);

// Off, Read, Write, Touch, the current mode ticked.
dusk::MenuModel automationMenu (int currentMode, std::function<void (int mode)> pick);

// MIDI learn for one of a strip's controls; see midilearn::buildLearnMenu.
dusk::MenuModel learnMenu (Session& session, MidiBindingTarget target, int index);
} // namespace duskstudio::console::menus
