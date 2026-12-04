#pragma once

#include "ConsoleModel.h"
#include "../../foundation/MessageThread.h"

#include <deque>
#include <functional>

namespace duskstudio::console
{
// One change the user, a scenario or an assistive technology asks of the
// console. Every source goes through ConsoleController::submit, so they all
// take the same path in the same order.
struct Command
{
    enum class Kind
    {
        selectPage,     // value = screen page
        focusStrip,     // value = track; flag = also select it for A/S/X
        moveFocus,      // value = strips to move by
        setUserCompact, // flag
        setMixing,      // flag
        setTimelineShown // flag
    };

    Kind kind;
    int value = 0;
    bool flag = false;
};

// Whatever the console's view has to do when the model moves. The controller
// owns the session writes; the view only lays out and repaints.
struct ConsoleHooks
{
    std::function<void()> pageMoved;
    std::function<void (int track, bool select)> focusMoved;
    std::function<void()> compactChanged;
    std::function<void()> mixingChanged;
    // Runs every tick for every track, shown or hidden: the insert button, and
    // dropping any editor whose instance a clone or undo replaced.
    std::function<void (int track)> refreshInsert;
    NeedleReadings needles;
};

// Runs the console's jobs at 30 Hz on the message thread whether or not the
// console shows, and executes its commands. Reads session atomics only; the
// audio thread never sees it.
class ConsoleController final : private dusk::Timer
{
public:
    static constexpr int kTickHz = 30;

    ConsoleController (Session& session, ConsoleModel& model);
    ~ConsoleController() override;

    void setHooks (ConsoleHooks newHooks) { hooks = std::move (newHooks); }

    void start();
    void stop();

    // Runs the command at once, after any command already running finishes, so
    // a command a hook submits lands in order rather than inside the one that
    // triggered it.
    void submit (Command command);

    // One tick, as the timer runs it; public so tests drive it without a loop.
    void tick (Clock::time_point now);

private:
    void timerCallback() override { tick (Clock::now()); }
    void execute (const Command& command);
    void selectPage (int page);
    void focusStrip (int track, bool select);
    void publish (const BankTransition& transition);
    void pollSurfaceBank();

    Session& session;
    ConsoleModel& model;
    ConsoleHooks hooks;
    std::deque<Command> pending;
    bool draining = false;
};
} // namespace duskstudio::console
