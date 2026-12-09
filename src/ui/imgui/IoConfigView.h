#pragma once

#include "DuskPanelWindow.h"
#include "../IoConfigModel.h"
#include "../a11y/AccessibleTree.h"

#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::imgui
{
// What the input settings dialog shows, read every frame.
struct IoConfigState
{
    std::string title;
    int mode = ioconfig::kMono;
    // What each row's box reads, indexed by ioconfig::Field.
    std::array<std::string, 6> values;
    bool activityLit = false;
    // The row whose list is open.
    std::optional<ioconfig::Field> listOpen;
};

// The track's input settings: a caption and a box for each row its mode shows, and in
// MIDI mode the activity lamp at the title's right. A box opens its list, which the
// host draws as a menu beside the dialog, on a click or, for the row Tab moved to, on
// Return, Up or Down. The view keeps those keys (keepsKey), so the host replays them
// when the shell receives them instead.
struct IoConfigContent
{
    std::function<IoConfigState()> state;

    // A click on a row's box or a key that opens its list, or a click elsewhere in the
    // dialog (no row). A click is reported when the button comes up on the box it went
    // down on, with when it went down; a key with no time. Called from inside the
    // panel's frame, so the host defers whatever opens or closes a window.
    std::function<void (std::optional<ioconfig::Field>, std::optional<std::chrono::steady_clock::time_point>)> pressed;
};

std::unique_ptr<DuskPanelView> makeIoConfigView (IoConfigContent content);

// The dialog for assistive technology: a button per row, reading its caption and value.
std::vector<a11y::Node> ioConfigNodes (const IoConfigState& state);

// The accessibility node id of a row, and the row an id names.
std::string ioConfigNodeId (ioconfig::Field field);
std::optional<ioconfig::Field> ioConfigFieldForNode (const std::string& id);
} // namespace duskstudio::imgui
