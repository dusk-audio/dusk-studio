#pragma once

#include "PanelDialog.h"
#include "../IoConfigModel.h"

#include <chrono>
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
// What the input settings need from the console around them.
struct IoPanelHooks
{
    // The MIDI activity lamp: a note reached the track since the console's last tick.
    std::function<bool (int track)> midiActivity;
    // Unloads the track's insert, its editor first.
    std::function<void (int track)> unloadInsert;
    // The track's mode changed, and with it what its insert slot offers.
    std::function<void (int track)> modeChanged;
    // Escape in the dialog, or its child closing by itself.
    std::function<void (int track)> dismissed;
};

// A track's input settings over the console: its mode, and its audio inputs or MIDI
// ports and channel, each row a box that drops its list. Also what the strip's I/O
// button reads, and the MIDI ports each track names, followed across a device list
// that changes. One dialog is up at a time. Message thread only.
class IoPanel
{
public:
    IoPanel (Session& session, AudioEngine& engine, EditorShell shell, IoPanelHooks hooks);
    ~IoPanel();

    IoPanel (const IoPanel&) = delete;
    IoPanel& operator= (const IoPanel&) = delete;

    // Only for a track whose settings are not up. False when they did not open, after
    // an alert saying why.
    bool open (int track);
    void close();
    bool isOpen (int track) const;
    // Steps the dialog aside while a modal covers the window, and back.
    void setShown (bool shown);
    // A key the shell received while the dialog's child did not hold the keyboard.
    bool offerKey (const std::string& description, std::uint32_t character);

    std::string summary (int track) const;
    std::string fieldText (int track, ioconfig::Field field) const;
    // A mode picked for the track, refusals and the insert of the other kind included.
    void chooseMode (int track, int mode);
    // A freshly loaded instrument makes its track a MIDI track, and one with no MIDI
    // input yet plays from the virtual keyboard.
    void adoptInstrumentDefaults (int track);
    // Finds each MIDI port the tracks name by identifier in the engine's current lists,
    // after a hot-plug, a session load or a track move.
    void resolvePorts();

    // Scenario and capture harness. The open dialog's window, null while none is.
    imgui::DuskPanelWindow* windowForScenario() const noexcept { return dialog.window(); }
    bool clickFieldForScenario (ioconfig::Field field);
    // Where a press lands, x then y in the shell window: "title" the title at its left
    // end, clear of any list, and a row's control name the middle of its box. Empty while
    // the dialog is not showing.
    std::vector<int> pointForScenario (const std::string& control) const;
    bool activityVisibleForScenario() const;
    bool activityLitForScenario (int track) const;

private:
    ioconfig::TrackIo trackIo (int track) const;
    std::vector<std::string> inputPorts() const;
    std::vector<std::string> outputPorts() const;
    // A click on a row comes with when its button went down, a key or an assistive
    // technology press without.
    void press (std::optional<ioconfig::Field> field,
                std::optional<std::chrono::steady_clock::time_point> downAt);
    void openList (ioconfig::Field field);
    void choose (ioconfig::Field field, int id);
    void setMidiInput (int track, int index);
    bool insertIsInstrument (int track, bool& loaded) const;

    Session& session;
    AudioEngine& engine;
    EditorShell shell;
    IoPanelHooks hooks;
    PanelDialog dialog;
    std::optional<int> shownTrack;
    DropListLatch<ioconfig::Field> lists;
    std::shared_ptr<char> alive = std::make_shared<char>();
};
} // namespace console
} // namespace duskstudio
