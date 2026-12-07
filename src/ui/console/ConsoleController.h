#pragma once

#include "ConsoleModel.h"
#include "ConsoleParameters.h"
#include "../../engine/Transport.h"
#include "../../foundation/MessageThread.h"
#include "../../session/AutomationRecorder.h"
#include "../../session/TrackMove.h"

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>

namespace duskstudio::console
{
// The strip a control sits on.
enum class Strip
{
    channel,
    bus,
    master
};

// Where a control change sits in the gesture making it. A drag begins, moves
// the value any number of times and ends; a click or a typed value is a value
// alone.
enum class Gesture
{
    begin,
    value,
    end
};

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
        setTimelineShown, // flag
        setControl,     // strip, value = its track or bus, control, gesture, amount
        setParameter    // parameter, amount: a control automation does not record
    };

    Kind kind;
    int value = 0;
    bool flag = false;

    Strip strip = Strip::channel;
    AutomationParam control = AutomationParam::FaderDb;
    Gesture gesture = Gesture::value;
    // In the control's own units: dB, pan -1..1, or 1 and 0 for on and off.
    float amount = 0.0f;
    Parameter parameter {};

    static Command setParameterOf (Parameter parameter, float amount) noexcept
    {
        Command command { Kind::setParameter };
        command.parameter = parameter;
        command.amount = amount;
        return command;
    }

    static Command setControlOf (Strip strip, int index, AutomationParam control, Gesture gesture,
                                 float amount = 0.0f) noexcept
    {
        Command command { Kind::setControl, index };
        command.strip = strip;
        command.control = control;
        command.gesture = gesture;
        command.amount = amount;
        return command;
    }
};

// Whatever the console's view has to do when the model moves. The controller
// owns the session writes; the view only lays out and repaints.
struct ConsoleHooks
{
    std::function<void()> pageMoved;
    std::function<void (int track, bool select)> focusMoved;
    std::function<void()> compactChanged;
    // Runs every tick for every track, shown or hidden: the insert button, and
    // dropping any editor whose instance a clone or undo replaced.
    std::function<void (int track)> refreshInsert;
    // Runs at the end of every tick, after the model has its new sample.
    std::function<void()> ticked;
    NeedleReadings needles;
    // The master tape's controls, which the engine resolves.
    TapeBinding tape;
};

// Runs the console's jobs at 30 Hz on the message thread whether or not the
// console shows, and executes its commands: the strips' control writes, and the
// WRITE and TOUCH passes of every channel, bus and master control automation
// records. The audio thread never sees it; it sees the session atomics and
// lanes it writes, as the recorders publish them.
class ConsoleController final : private dusk::Timer
{
public:
    static constexpr int kTickHz = 30;

    // sampleRate gives the device's rate, which sets how long a TOUCH release
    // takes to glide back to the earlier ride.
    ConsoleController (Session& session, ConsoleModel& model, const Transport& transport,
                       std::function<double()> sampleRate);
    // Splices every open pass, as the next tick would with the transport stopped;
    // a pass whose lane a session load replaced is dropped.
    ~ConsoleController() override;

    void setHooks (ConsoleHooks newHooks) { hooks = std::move (newHooks); }
    const TapeBinding& tape() const noexcept { return hooks.tape; }

    void start();
    void stop();

    // Runs the command at once, after any command already running finishes, so
    // a command a hook submits lands in order rather than inside the one that
    // triggered it.
    void submit (Command command);

    // One tick, as the timer runs it; public so tests drive it without a loop.
    void tick (Clock::time_point now);

    // Around a track move, which runs with the transport stopped. Before: every
    // open pass on a track the move takes elsewhere is spliced into its own lane,
    // so the move carries the ride and a lowered passOpen with it. After: a
    // fader-group drag follows its members, and one on a moved track ends with
    // the strip the move rebuilds.
    void finishPassesBeforeTrackMove (const TrackMovePlan& plan);
    void followTrackMove (const TrackMovePlan& plan);

private:
    // A control automation records: its strip's mode and lane, the recorder
    // feeding the lane, the TOUCH flag the console's gestures raise (none for mute
    // and solo, which record in WRITE only) and the one a control surface's touch
    // sense raises, and the value the audio thread runs from.
    struct Automated
    {
        const std::atomic<int>* mode = nullptr;
        AutomationLane* lane = nullptr;
        AutomationPassRecorder* recorder = nullptr;
        std::atomic<bool>* touched = nullptr;
        const std::atomic<bool>* surfaceTouched = nullptr;
        const std::atomic<float>* level = nullptr;
        const std::atomic<bool>* on = nullptr;
    };

    // One reading of the transport, shared by every control a tick records.
    struct CaptureClock
    {
        bool playing = false;
        Transport::AutomationPosition position {};
        float bpm = 120.0f;
        std::int64_t touchReturnSamples = 0;
    };

    struct GroupDrag
    {
        float anchorDb = 0.0f;
        std::array<bool, SessionLayout::kNumTracks> peer {};
        std::array<float, SessionLayout::kNumTracks> peerAnchorDb {};
    };

    void timerCallback() override { tick (Clock::now()); }
    void execute (const Command& command);
    void selectPage (int page);
    void focusStrip (int track, bool select);
    void publish (const BankTransition& transition);
    void pollSurfaceBank();

    std::optional<Automated> automated (Strip strip, int index, AutomationParam control) noexcept;
    CaptureClock readClock() const;
    static bool recording (const Automated& control, bool playing) noexcept;
    static void record (const Automated& control, const CaptureClock& clock, float value);
    void captureAutomation();
    void finishPasses (AutomationPassRecorders& recorders, std::array<AutomationLane, kNumAutomationParams>& lanes);

    void setControl (const Command& command);
    void storeControl (Strip strip, int index, AutomationParam control, float amount);
    void beginGroupDrag (int track);
    void moveGroup (int track, float faderDb);

    Session& session;
    ConsoleModel& model;
    const Transport& transport;
    std::function<double()> sampleRate;
    ConsoleHooks hooks;
    std::deque<Command> pending;
    bool draining = false;

    std::array<AutomationPassRecorders, SessionLayout::kNumTracks> channelRecorders;
    std::array<AutomationPassRecorders, SessionLayout::kNumBuses> busRecorders;
    AutomationPassRecorders masterRecorders;
    std::array<GroupDrag, SessionLayout::kNumTracks> groupDrags {};
};
} // namespace duskstudio::console
