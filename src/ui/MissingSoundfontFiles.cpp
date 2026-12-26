#include "MissingSoundfontFiles.h"

#include "Alerts.h"
#include "../engine/AudioEngine.h"
#include "../engine/KeyRouting.h"
#include "../session/Session.h"

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio
{
#if DUSKSTUDIO_HAS_MULTISAMPLE
namespace
{
struct Missing
{
    int track = 0;
    std::vector<std::string> files;   // none when the whole soundfont is offline
};

DuskMultisampleProcessor* soundfontOn (AudioEngine& engine, int track)
{
    return engine.getChannelStrip (track).getNativeMultisampleSlot().getInstance();
}

// Whether a lane works the track's mute or solo, which can then change in the render.
bool isAutomated (const Track& track, AutomationParam param)
{
    const int mode = track.automationMode.load (std::memory_order_relaxed);
    return (mode == (int) AutomationMode::Read || mode == (int) AutomationMode::Touch)
        && ! track.automationLanes[(std::size_t) param].pointsConst().empty();
}

// For a mix, the tracks that mute and solo let through. For one track's freeze that
// track. In both the ones whose sound a compressor among them follows.
std::array<bool, keyrouting::kTracks> renderedTracks (const Session& session, std::optional<int> only)
{
    std::array<bool, keyrouting::kTracks> rendered {};
    int keySource[keyrouting::kTracks], busKeySource[keyrouting::kBuses];
    bool frozen[keyrouting::kTracks], compOn[keyrouting::kTracks], busCompOn[keyrouting::kBuses];
    bool soloed = false;
    for (int t = 0; t < keyrouting::kTracks; ++t)
    {
        const auto& track = session.track (t);
        keySource[t] = track.strip.compKeySource.load (std::memory_order_relaxed);
        compOn[t] = track.strip.compEnabled.load (std::memory_order_relaxed);
        frozen[t] = track.frozen.load (std::memory_order_relaxed);
        soloed = soloed || (track.strip.solo.load (std::memory_order_relaxed) && ! isAutomated (track, AutomationParam::Solo));
    }
    for (int t = 0; t < keyrouting::kTracks; ++t)
    {
        const auto& track = session.track (t);
        rendered[(std::size_t) t] = only ? t == *only
            : (! track.strip.mute.load (std::memory_order_relaxed) || isAutomated (track, AutomationParam::Mute))
              && (! soloed || track.strip.solo.load (std::memory_order_relaxed) || isAutomated (track, AutomationParam::Solo));
    }
    for (int b = 0; b < keyrouting::kBuses; ++b)
    {
        busKeySource[b] = session.bus (b).strip.compKeySource.load (std::memory_order_relaxed);
        busCompOn[b] = ! only && session.bus (b).strip.compEnabled.load (std::memory_order_relaxed);
    }
    keyrouting::Routing keys;
    keyrouting::resolve (keySource, frozen, busKeySource, keys);
    const auto heard = keyrouting::keysHeard (keys, rendered.data(), compOn, busCompOn);
    for (std::size_t t = 0; t < heard.size(); ++t) rendered[t] = rendered[t] || heard[t];
    return rendered;
}

std::vector<Missing> findMissing (AudioEngine& engine, const Session& session, std::optional<int> only)
{
    std::vector<Missing> found;
    // One still loading counts as offline, and the render says itself that it waits for it.
    if (engine.hasPendingMultisampleLoads()) return found;
    const auto rendered = renderedTracks (session, only);
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& track = session.track (t);
        if (! rendered[(std::size_t) t] || track.mode.load (std::memory_order_relaxed) != (int) Track::Mode::Midi
            || track.frozen.load (std::memory_order_relaxed) || track.midiRegions.current().empty())
            continue;
        const auto* soundfont = soundfontOn (engine, t);
        if (engine.getChannelStrip (t).nativeMultisampleReloadFailed())
            found.push_back ({ t, {} });
        else if (auto files = soundfont != nullptr ? soundfont->getMissingFiles() : std::vector<std::string> {}; ! files.empty())
            found.push_back ({ t, std::move (files) });
    }
    return found;
}

std::string questionAbout (const Session& session, const std::vector<Missing>& missing)
{
    std::string text = "Notes that need these files will be silent. To hear them, cancel and put the files back. "
                       "Then choose Reload in the soundfont's editor, or open the session again for a soundfont "
                       "that is offline.\n";
    for (const auto& soundfont : missing)
    {
        const auto& track = session.track (soundfont.track);
        text += "\nTrack " + std::to_string (soundfont.track + 1)
              + (track.hasDefaultName (soundfont.track) ? "" : " (" + track.name + ")") + ": "
              + (soundfont.files.empty() ? "the whole soundfont (offline)"
                                         : DuskMultisampleProcessor::nameFiles (soundfont.files));
    }
    return text;
}
} // namespace

bool askAboutMissingSoundfontFiles (AudioEngine& engine, const Session& session, std::optional<int> track,
                                    std::weak_ptr<char> alive, const std::vector<int>& agreed,
                                    std::function<void (std::vector<int> agreed)> again)
{
    const auto missing = findMissing (engine, session, track);
    if (std::all_of (missing.begin(), missing.end(), [&agreed] (const Missing& soundfont)
                     { return soundfont.files.empty() && std::find (agreed.begin(), agreed.end(), soundfont.track) != agreed.end(); }))
        return false;
    alerts::confirm ("Soundfont files missing", questionAbout (session, missing), "Render without them",
                     [&engine, alive = std::move (alive), missing, again = std::move (again)]
                     {
                         if (alive.expired()) return;
                         // Another soundfont can have been loaded while the question was up,
                         // so the answer is for the files it named.
                         std::vector<int> offline;
                         for (const auto& named : missing)
                             if (named.files.empty())
                                 offline.push_back (named.track);
                             else if (auto* soundfont = soundfontOn (engine, named.track);
                                      soundfont != nullptr && soundfont->getMissingFiles() == named.files)
                                 soundfont->playWithoutMissingFiles();
                         again (std::move (offline));
                     },
                     "Cancel", {});
    return true;
}
#else
bool askAboutMissingSoundfontFiles (AudioEngine&, const Session&, std::optional<int>, std::weak_ptr<char>,
                                    const std::vector<int>&, std::function<void (std::vector<int>)>)
{
    return false;
}
#endif
} // namespace duskstudio
