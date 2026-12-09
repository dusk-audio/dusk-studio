#pragma once

#include "PanelDialog.h"
#include "../FreezeModel.h"
#include "../RenderInProgress.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio
{
class AudioEngine;
class Session;

namespace console
{
// What a track's freeze needs from the console around it.
struct FreezeHooks
{
    // The panel's button ended it, or its child closed by itself.
    std::function<void (int track)> finished;
};

// A track's freeze over the console: the render to audio on its worker behind a
// progress panel whose one button cancels it and then closes it. The panel owns the
// render and lists it in hostedRenders, so a quit, a save, an autosave, a session
// switch or a track move waits for it. A panel that goes before its render was taken
// in, its child closing by itself or something closing it over the render, hands the
// render to freeze::Retired: cancelled, still listed, until its worker has handed the
// engine back, and let go then. Nothing waits for the worker on the message thread,
// which the worker needs to hand the engine back. Message thread only.
class FreezePanel
{
public:
    FreezePanel (Session& session, AudioEngine& engine, EditorShell shell, FreezeHooks hooks);
    // Closes the panel. A render still running then is cancelled and its worker joined:
    // every path that destroys the console waits for hostedRenders to finish first.
    ~FreezePanel();

    FreezePanel (const FreezePanel&) = delete;
    FreezePanel& operator= (const FreezePanel&) = delete;

    // PRINT's switch on a track that freezes (a MIDI track, or one with audio): unfreezes
    // a frozen track at once. True when the panel should open to freeze it. Refused,
    // with an alert, while the transport rolls or a cancelled freeze is still stopping.
    bool pressPrint (int track);

    // Starts the track's freeze behind the panel. False when it did not open, after an
    // alert saying why.
    bool open (int track);
    // Takes the panel down at once, its render cancelled if it still runs.
    void close();
    bool isOpen (int track) const;
    void setShown (bool shown);
    bool offerKey (const std::string& description, std::uint32_t character);

    // A part of the open panel (freeze::controlNamed, or "focus" for the button while
    // the focus ring is on it) in the shell window, x then y; empty while not showing.
    std::vector<int> pointForScenario (const std::string& control) const;

private:
    void pressButton (int track);
    bool refusedWhileStopping();

    Session& session;
    AudioEngine& engine;
    EditorShell shell;
    FreezeHooks hooks;
    PanelDialog dialog;
    std::optional<int> shownTrack;
    std::shared_ptr<freeze::Controller> run;
    std::unique_ptr<HostedRender> listed;
    freeze::Retired retired;
    std::shared_ptr<char> alive = std::make_shared<char>();
};
} // namespace console
} // namespace duskstudio
