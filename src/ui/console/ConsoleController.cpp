#include "ConsoleController.h"

#include <algorithm>
#include <utility>

namespace duskstudio::console
{
namespace
{
constexpr auto kRelaxed = std::memory_order_relaxed;

template <std::size_t... Index>
std::array<AutomationPassRecorders, sizeof...(Index)> makeRecorderBanks (std::index_sequence<Index...>)
{
    return {{ ((void) Index, makeAutomationPassRecorders())... }};
}

template <std::size_t Count>
std::array<AutomationPassRecorders, Count> makeRecorderBanks()
{
    return makeRecorderBanks (std::make_index_sequence<Count>());
}
} // namespace

ConsoleController::ConsoleController (Session& s, ConsoleModel& m, const Transport& t,
                                      std::function<double()> rate)
    : session (s),
      model (m),
      transport (t),
      sampleRate (std::move (rate)),
      channelRecorders (makeRecorderBanks<SessionLayout::kNumTracks>()),
      busRecorders (makeRecorderBanks<SessionLayout::kNumBuses>()),
      masterRecorders (makeAutomationPassRecorders())
{
}

ConsoleController::~ConsoleController()
{
    stopTimer();
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        finishPasses (channelRecorders[(size_t) t], session.track (t).automationLanes);
    for (int b = 0; b < SessionLayout::kNumBuses; ++b)
        finishPasses (busRecorders[(size_t) b], session.bus (b).strip.automationLanes);
    finishPasses (masterRecorders, session.master().automationLanes);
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
            break;
        case Command::Kind::setTimelineShown:
            model.timelineShown = command.flag;
            break;
        case Command::Kind::setParameter:
            applyParameter (session, command.parameter, command.amount, &hooks.tape);
            break;
        case Command::Kind::setControl:
            setControl (command);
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
    captureAutomation();
    if (hooks.ticked) hooks.ticked();
}

std::optional<ConsoleController::Automated> ConsoleController::automated (Strip strip, int index,
                                                                         AutomationParam control) noexcept
{
    const auto p = (size_t) control;
    if (p >= (size_t) kNumAutomationParams) return std::nullopt;
    switch (strip)
    {
        case Strip::channel:
        {
            if (index < 0 || index >= SessionLayout::kNumTracks) return std::nullopt;
            auto& track = session.track (index);
            auto& params = track.strip;
            Automated a { &track.automationMode, &track.automationLanes[p], &channelRecorders[(size_t) index][p] };
            switch (control)
            {
                case AutomationParam::FaderDb:
                    a.touched = &params.faderTouched;
                    a.surfaceTouched = &params.surfaceFaderTouched;
                    a.level = &params.faderDb;
                    break;
                case AutomationParam::Pan:     a.touched = &params.panTouched;   a.level = &params.pan;     break;
                case AutomationParam::Mute:    a.on = &params.mute; break;
                case AutomationParam::Solo:    a.on = &params.solo; break;
                case AutomationParam::AuxSend1:
                case AutomationParam::AuxSend2:
                case AutomationParam::AuxSend3:
                case AutomationParam::AuxSend4:
                {
                    const auto send = p - (size_t) AutomationParam::AuxSend1;
                    a.touched = &params.auxSendTouched[send];
                    a.level = &params.auxSendDb[send];
                    break;
                }
                case AutomationParam::kCount: return std::nullopt;
            }
            return a;
        }
        case Strip::bus:
        {
            if (index < 0 || index >= SessionLayout::kNumBuses) return std::nullopt;
            auto& params = session.bus (index).strip;
            Automated a { &params.automationMode, &params.automationLanes[p], &busRecorders[(size_t) index][p] };
            // A bus records its fader, pan and mute; its solo is not automated.
            switch (control)
            {
                case AutomationParam::FaderDb: a.touched = &params.faderTouched; a.level = &params.faderDb; return a;
                case AutomationParam::Pan:     a.touched = &params.panTouched;   a.level = &params.pan;     return a;
                case AutomationParam::Mute:    a.on = &params.mute; return a;
                case AutomationParam::Solo:
                case AutomationParam::AuxSend1:
                case AutomationParam::AuxSend2:
                case AutomationParam::AuxSend3:
                case AutomationParam::AuxSend4:
                case AutomationParam::kCount:  return std::nullopt;
            }
            return std::nullopt;
        }
        case Strip::master:
        {
            if (control != AutomationParam::FaderDb) return std::nullopt;
            auto& params = session.master();
            Automated a { &params.automationMode, &params.automationLanes[p], &masterRecorders[p] };
            a.touched = &params.faderTouched;
            a.surfaceTouched = &params.surfaceFaderTouched;
            a.level = &params.faderDb;
            return a;
        }
    }
    return std::nullopt;
}

ConsoleController::CaptureClock ConsoleController::readClock() const
{
    CaptureClock clock;
    clock.playing = transport.isPlaying();
    if (clock.playing)
        clock.position = transport.getAutomationPosition();
    clock.bpm = session.tempoBpm.load (kRelaxed);
    const double rate = sampleRate ? sampleRate() : 0.0;
    clock.touchReturnSamples = (std::int64_t) (rate * AutomationPassRecorder::kTouchReturnSeconds);
    return clock;
}

// A continuous control records while playing in WRITE, or in TOUCH while held on
// screen or on a control surface; mute and solo, discrete, in WRITE only.
bool ConsoleController::recording (const Automated& control, bool playing) noexcept
{
    if (! playing) return false;
    const int mode = control.mode->load (kRelaxed);
    if (mode == (int) AutomationMode::Write) return true;
    return mode == (int) AutomationMode::Touch && control.touched != nullptr
        && (control.touched->load (kRelaxed)
            || (control.surfaceTouched != nullptr && control.surfaceTouched->load (kRelaxed)));
}

void ConsoleController::record (const Automated& control, const CaptureClock& clock, float value)
{
    const bool touch = control.mode->load (kRelaxed) == (int) AutomationMode::Touch;
    control.recorder->record (*control.lane, clock.position.samples, value, clock.bpm,
                              clock.position.locateSerial, touch ? clock.touchReturnSamples : 0);
}

// Every channel, bus and master control, shown or not: MIDI, a control surface
// or the lane can move a hidden strip. The first tick a control stops recording
// splices its pass.
void ConsoleController::captureAutomation()
{
    const auto clock = readClock();
    const auto capture = [&clock] (const Automated& control)
    {
        if (recording (control, clock.playing))
            record (control, clock,
                    control.level != nullptr ? control.level->load (kRelaxed)
                                             : (control.on->load (kRelaxed) ? 1.0f : 0.0f));
        else
            control.recorder->finish (*control.lane);
    };
    for (int p = 0; p < kNumAutomationParams; ++p)
    {
        const auto param = (AutomationParam) p;
        for (int t = 0; t < SessionLayout::kNumTracks; ++t)
            if (const auto control = automated (Strip::channel, t, param))
                capture (*control);
        for (int b = 0; b < SessionLayout::kNumBuses; ++b)
            if (const auto control = automated (Strip::bus, b, param))
                capture (*control);
        if (const auto control = automated (Strip::master, 0, param))
            capture (*control);
    }
}

void ConsoleController::finishPasses (AutomationPassRecorders& recorders,
                                      std::array<AutomationLane, kNumAutomationParams>& lanes)
{
    for (size_t p = 0; p < recorders.size(); ++p)
        recorders[p].finish (lanes[p]);
}

void ConsoleController::finishPassesBeforeTrackMove (const TrackMovePlan& plan)
{
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        if (plan.oldToNew[(size_t) t] != t)
            finishPasses (channelRecorders[(size_t) t], session.track (t).automationLanes);
}

void ConsoleController::followTrackMove (const TrackMovePlan& plan)
{
    const auto was = groupDrags;
    for (int to = 0; to < SessionLayout::kNumTracks; ++to)
    {
        auto& drag = groupDrags[(size_t) to];
        const int from = plan.newToOld[(size_t) to];
        drag.anchorDb = was[(size_t) from].anchorDb;
        for (int peer = 0; peer < SessionLayout::kNumTracks; ++peer)
        {
            const auto peerFrom = (size_t) plan.newToOld[(size_t) peer];
            drag.peer[(size_t) peer] = from == to && was[(size_t) from].peer[peerFrom];
            drag.peerAnchorDb[(size_t) peer] = was[(size_t) from].peerAnchorDb[peerFrom];
        }
    }
}

// Click capture: a mute or solo playing in WRITE records where it was clicked,
// not up to a tick later, and in the same step as the store the audio thread
// reads. Continuous controls record on the tick, and a gesture no tick recorded,
// as a click or a typed value is, records its value as it lets go. A TOUCH
// release splices its pass at once, unless WRITE or a surface's touch keeps it
// recording.
void ConsoleController::setControl (const Command& command)
{
    const auto control = automated (command.strip, command.value, command.control);
    switch (command.gesture)
    {
        case Gesture::begin:
            // Before the touch, which hands the audio thread the setpoint in place
            // of the lane the fader was playing.
            if (command.strip == Strip::channel && command.control == AutomationParam::FaderDb)
                beginGroupDrag (command.value);
            if (control && control->touched != nullptr)
                control->touched->store (true, std::memory_order_release);
            break;
        case Gesture::value:
            storeControl (command.strip, command.value, command.control, command.amount);
            if (control && control->touched == nullptr)
            {
                const auto clock = readClock();
                if (recording (*control, clock.playing))
                    record (*control, clock, command.amount);
            }
            break;
        case Gesture::end:
            if (control && control->touched != nullptr)
            {
                const auto clock = readClock();
                if (recording (*control, clock.playing) && ! control->recorder->active())
                    record (*control, clock, control->level->load (kRelaxed));
                control->touched->store (false, std::memory_order_release);
            }
            if (command.strip == Strip::channel && command.control == AutomationParam::FaderDb
                && command.value >= 0 && command.value < SessionLayout::kNumTracks)
                groupDrags[(size_t) command.value].peer.fill (false);
            if (control && ! recording (*control, transport.isPlaying()))
                control->recorder->finish (*control->lane);
            break;
    }
}

void ConsoleController::storeControl (Strip strip, int index, AutomationParam control, float amount)
{
    const bool on = amount >= 0.5f;
    switch (strip)
    {
        case Strip::channel:
        {
            if (index < 0 || index >= SessionLayout::kNumTracks) return;
            auto& params = session.track (index).strip;
            switch (control)
            {
                case AutomationParam::FaderDb:
                    params.faderDb.store (amount, kRelaxed);
                    moveGroup (index, amount);
                    break;
                case AutomationParam::Pan:  params.pan.store (amount, kRelaxed); break;
                case AutomationParam::Mute: params.mute.store (on, kRelaxed); break;
                // Through the session so its solo count stays current.
                case AutomationParam::Solo: session.setTrackSoloed (index, on); break;
                case AutomationParam::AuxSend1:
                case AutomationParam::AuxSend2:
                case AutomationParam::AuxSend3:
                case AutomationParam::AuxSend4:
                    params.auxSendDb[(size_t) control - (size_t) AutomationParam::AuxSend1].store (amount, kRelaxed);
                    break;
                case AutomationParam::kCount: break;
            }
            return;
        }
        case Strip::bus:
        {
            if (index < 0 || index >= SessionLayout::kNumBuses) return;
            auto& params = session.bus (index).strip;
            switch (control)
            {
                case AutomationParam::FaderDb: params.faderDb.store (amount, kRelaxed); break;
                case AutomationParam::Pan:     params.pan.store (amount, kRelaxed); break;
                case AutomationParam::Mute:    params.mute.store (on, std::memory_order_release); break;
                case AutomationParam::Solo:
                case AutomationParam::AuxSend1:
                case AutomationParam::AuxSend2:
                case AutomationParam::AuxSend3:
                case AutomationParam::AuxSend4:
                case AutomationParam::kCount:  break;
            }
            return;
        }
        case Strip::master:
            if (control == AutomationParam::FaderDb)
                session.master().faderDb.store (amount, kRelaxed);
            return;
    }
}

// A drag moves every fader in the dragged one's group by the same dB, from where
// each stood when it began, so the offsets between them hold. The dragged fader
// stands where the audio thread last ran it, which a surface may have moved
// since the strip last showed it.
void ConsoleController::beginGroupDrag (int track)
{
    if (track < 0 || track >= SessionLayout::kNumTracks) return;
    auto& drag = groupDrags[(size_t) track];
    drag.anchorDb = session.track (track).strip.liveFaderDb.load (kRelaxed);
    drag.peer.fill (false);
    const int group = session.track (track).strip.faderGroupId.load (kRelaxed);
    if (group == 0) return;
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
    {
        const auto& peer = session.track (t).strip;
        if (t == track || peer.faderGroupId.load (kRelaxed) != group) continue;
        drag.peer[(size_t) t] = true;
        drag.peerAnchorDb[(size_t) t] = peer.faderDb.load (kRelaxed);
    }
}

void ConsoleController::moveGroup (int track, float faderDb)
{
    if (session.track (track).strip.faderGroupId.load (kRelaxed) == 0) return;
    const auto& drag = groupDrags[(size_t) track];
    const float delta = faderDb - drag.anchorDb;
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        if (drag.peer[(size_t) t])
            session.track (t).strip.faderDb.store (
                std::clamp (drag.peerAnchorDb[(size_t) t] + delta, ChannelStripParams::kFaderMinDb,
                            ChannelStripParams::kFaderMaxDb),
                kRelaxed);
}
} // namespace duskstudio::console
