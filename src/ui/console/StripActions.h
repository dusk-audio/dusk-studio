#pragma once

#include "../../foundation/UndoManager.h"
#include "../../session/RegionEditActions.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace duskstudio::console
{
// What the strip actions borrow from the shell: its alert panel, the insert's input
// settings and the undo manager, which the engine owns.
struct StripActionHooks
{
    std::function<void (const std::string& title, const std::string& message,
                        std::function<void()> onDismiss)> alert;
    std::function<void (int track)> openInputSettings;
    std::function<CloneTrackAction::Refusal (int source, int destination)> cloneRefusal;
    std::function<std::unique_ptr<dusk::UndoableAction> (int source, int destination)> makeClone;
    // Performs the action as one undo step under the transaction name.
    std::function<void (const std::string& transaction, std::unique_ptr<dusk::UndoableAction> action)> perform;
};

// Record arm, track colour and clone, as a native strip's controls and menus ask for
// them, with the alerts that refuse them.
class StripActions
{
public:
    StripActions (Session& session, StripActionHooks hooks);

    // Arms a disarmed track or disarms an armed one. A frozen track refuses to arm,
    // and so does one whose input the device lacks; each says why.
    void toggleArm (int track);
    // Undoable as "Track colour".
    void colour (int track, std::uint32_t argb);
    // Undoable as "Clone track". False when refused, with an alert saying why.
    bool clone (int source, int destination);

private:
    Session& session;
    StripActionHooks hooks;
};
} // namespace duskstudio::console
