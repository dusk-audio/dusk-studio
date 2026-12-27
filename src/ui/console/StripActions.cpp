#include "StripActions.h"

#include "../../session/ParamEditAction.h"

#include <utility>

namespace duskstudio::console
{
StripActions::StripActions (Session& s, StripActionHooks h)
    : session (s), hooks (std::move (h))
{
}

void StripActions::toggleArm (int track)
{
    auto& source = session.track (track);
    const bool wanted = ! source.recordArmed.load (std::memory_order_relaxed);
    // Playback of a frozen track is the baked WAV, so a take would be silent and out
    // of step with it.
    if (wanted && source.frozen.load (std::memory_order_relaxed))
    {
        hooks.alert ("Track is frozen", "Unfreeze this track to record.", {});
        return;
    }
    session.setTrackArmed (track, wanted);

    // A device with no inputs at all is named in the transport bar. One that lacks
    // this track's input is not, so say which and hand the choice to the user.
    const int missing = session.missingInputForTrack (track);
    if (! wanted || source.recordArmed.load (std::memory_order_relaxed) || ! session.canArmAudioTracks()
        || missing == Session::kInputAvailable)
        return;
    const std::string name = source.name;
    const std::string message = missing == Session::kNoInputSelected
        ? name + " has no input selected. Choose one, then arm the track again."
        : name + " records from In " + std::to_string (missing + 1) + ", and the audio device has "
            + std::to_string (session.deviceCaptureChannels.load (std::memory_order_relaxed))
            + " input(s). Choose an input for this track, then arm it again.";
    hooks.alert ("No input for " + name, message, [open = hooks.openInputSettings, track]
    {
        if (open) open (track);
    });
}

void StripActions::colour (int track, std::uint32_t argb)
{
    const auto previous = session.track (track).colour;
    if (argb == previous) return;
    hooks.perform ("Track colour",
                   std::make_unique<ParamEditAction> ([&s = session, track, argb] { s.track (track).colour = argb; },
                                                      [&s = session, track, previous]
                                                      { s.track (track).colour = previous; }));
}

bool StripActions::clone (int source, int destination)
{
    const auto refusal = hooks.cloneRefusal (source, destination);
    if (refusal != CloneTrackAction::Refusal::None)
    {
        hooks.alert ("Can't clone track",
                     refusal == CloneTrackAction::Refusal::Frozen
                         ? "Unfreeze the track, then clone it again. A frozen track can't be cloned or cloned onto."
                         : "Stop playback, then clone the track again.",
                     {});
        return false;
    }
    if (hooks.perform ("Clone track", hooks.makeClone (source, destination))) return true;
    hooks.alert ("Can't clone track",
                 "A plug-in on one of these tracks could not provide its current settings. "
                 "Check both inserts and try again.", {});
    return false;
}
} // namespace duskstudio::console
