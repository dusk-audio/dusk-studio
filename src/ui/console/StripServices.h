#pragma once

#include "ConsoleEditors.h"
#include "ValueText.h"

#include <cstdint>
#include <functional>
#include <string>

// What a native channel strip borrows from the shell: the controls whose panels,
// editors and loaders are still JUCE (the I/O panel, record arm with its alerts,
// freeze, the insert slot), and the session edits that go through the undo
// manager. The host fills it; the view and its menus only call it.
namespace duskstudio::console
{
// What the insert slot holds, as its menu offers it.
struct InsertMenuState
{
    bool loaded = false;        // a plug-in, a native instance or a built-in
    bool native = false;        // in process, so it has no crash watchdog
    bool editorOpen = false;
    bool crashed = false;
    bool autoBypassed = false;
    bool restoreFailed = false; // a native insert the session could not bring back
    bool hardware = false;      // the slot is in hardware insert mode
    bool lastTouched = false;   // a parameter was touched since the slot loaded
    bool multisample = false;   // the build has the SFZ manager
};

// What those borrowed controls show now.
struct StripResidue
{
    std::string io;             // the I/O summary: "Mono In 1", "MIDI All · Omni"
    std::string print;          // PRINT, FREEZE, or the snowflake while frozen
    bool printLit = false;      // PRINT on
    bool freezeMode = false;    // the button freezes rather than prints
    bool frozen = false;
    std::string insert;         // the slot button's label
    bool insertOccupied = false;
    bool insertLed = false;     // engaged: occupied, routed and not bypassed
    InsertMenuState insertMenu;
};

enum class StripPress
{
    io,
    arm,
    print,     // only while it freezes; PRINT itself is a session switch
    insert,
    insertLed
};

struct StripServices
{
    std::function<StripResidue (int track)> residue;
    // False when the press did nothing.
    std::function<bool (int track, StripPress press)> press;
    // Runs an insert menu item, by the id ConsoleMenus gives it.
    std::function<void (int track, int item)> insertItem;
    // Undoable edits, as "Track name" and "Track colour".
    std::function<void (int track, const std::string& name)> rename;
    std::function<void (int track, std::uint32_t argb)> colour;
    // A bus's, as "Bus name" and "Bus colour".
    std::function<void (int bus, const std::string& name)> renameBus;
    std::function<void (int bus, std::uint32_t argb)> busColour;
    // An aux lane's name, which every strip's send shows.
    std::function<void (int lane, const std::string& name)> renameAux;
    // Refused with an alert while the transport runs or either track is frozen.
    std::function<void (int source, int destination)> clone;
    // A module editor, as a click on the module's label opens it: up, or closed
    // when it is the one up. Posted, so it runs after the console's frame.
    std::function<void (EditorRef editor)> toggleEditor;
    std::function<bool (EditorRef editor)> editorOpen;
    // The rate the strip EQs run at: the device's rate times Effect Oversampling.
    std::function<double()> eqRate;
    // The compressor plug-in's own text for a value, and its reading of typed text.
    valuetext::CompText compText;
};
} // namespace duskstudio::console
