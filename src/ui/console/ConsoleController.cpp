#include "ConsoleController.h"

#include <algorithm>

namespace duskstudio::console
{
ConsoleController::ConsoleController (Session& s, ConsoleModel& m) : session (s), model (m) {}

ConsoleController::~ConsoleController()
{
    stopTimer();
}

void ConsoleController::start()
{
    startTimerHz (kTickHz);
}

void ConsoleController::stop()
{
    stopTimer();
}

void ConsoleController::submit (Command command)
{
    pending.push_back (command);
    if (draining) return;
    draining = true;
    while (! pending.empty())
    {
        const auto next = pending.front();
        pending.pop_front();
        execute (next);
    }
    draining = false;
}

void ConsoleController::execute (const Command& command)
{
    switch (command.kind)
    {
        case Command::Kind::selectPage:
            selectPage (command.value);
            break;
        case Command::Kind::focusStrip:
            focusStrip (command.value, command.flag);
            break;
        case Command::Kind::moveFocus:
        {
            const int start = std::max (0, model.focusedStrip());
            focusStrip (std::clamp (start + command.value, 0, SessionLayout::kNumTracks - 1), true);
            break;
        }
        case Command::Kind::setUserCompact:
            model.userCompact = command.flag;
            if (hooks.compactChanged) hooks.compactChanged();
            break;
        case Command::Kind::setMixing:
            model.mixing = command.flag;
            if (hooks.mixingChanged) hooks.mixingChanged();
            break;
        case Command::Kind::setTimelineShown:
            model.timelineShown = command.flag;
            break;
    }
}

void ConsoleController::selectPage (int page)
{
    publish (model.bankState().selectScreenBank (page, model.pageCount(), model.pageStride()));
}

void ConsoleController::focusStrip (int track, bool select)
{
    if (track < 0 || track >= SessionLayout::kNumTracks) return;
    model.setFocusedStrip (track);
    if (! model.showsAllTracks())
    {
        const int stride = model.pageStride();
        if (stride > 0) selectPage (screenBankForTrack (track, stride, model.pageCount()));
    }
    if (hooks.focusMoved) hooks.focusMoved (track, select);
}

void ConsoleController::publish (const BankTransition& transition)
{
    if (transition.publishActiveBank)
        session.activeBank.store (transition.hardwareBank, std::memory_order_relaxed);
    if (transition.publishSurfaceBank)
        session.mcu.bank.store (transition.hardwareBank, std::memory_order_release);
    if (transition.pageMoved && hooks.pageMoved)
        hooks.pageMoved();
}

// The MCU Bank Left/Right buttons write session.mcu.bank on the audio thread.
// This tick is the only place that reads it, and - together with an explicit
// page press - the only place that writes it, so a surface press always gets
// seen before any screen-derived move goes out. A press landing between the
// load and the exchange wins it: the exchange fails, the surface keeps its
// position, and the next tick follows it.
void ConsoleController::pollSurfaceBank()
{
    const int surfaceBank = session.mcu.bank.load (std::memory_order_acquire);
    publish (model.bankState().pollTick (
        surfaceBank, model.pageCount(), model.pageStride(),
        [this] (int expected, int desired)
        {
            return session.mcu.bank.compare_exchange_strong (expected, desired, std::memory_order_release,
                                                             std::memory_order_relaxed);
        }));
}

void ConsoleController::tick (Clock::time_point now)
{
    pollSurfaceBank();

    // Read and clear: a continuous stream sets the flag again on its next block,
    // so the LED stays lit while traffic flows and goes dark a tick after it stops.
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
    {
        model.channel (t).midiActivity = session.track (t).midiActivity.exchange (false, std::memory_order_relaxed);
        if (hooks.refreshInsert) hooks.refreshInsert (t);
    }

    model.sample (session, now, 1.0f / (float) kTickHz, hooks.needles);
}
} // namespace duskstudio::console
