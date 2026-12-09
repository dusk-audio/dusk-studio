#pragma once

#include "PanelDialog.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio
{
class AudioEngine;
class Session;
namespace imgui { class HardwareInsertPanel; }

namespace console
{
// What a track's hardware insert panel needs from the console around it.
struct HardwareInsertHooks
{
    // Unloads the track's insert, its editor first.
    std::function<void (int track)> unloadInsert;
    // What the track's insert slot reads changed.
    std::function<void (int track)> insertChanged;
    // Done or Cancel, Escape in the panel, or its child closing by itself.
    std::function<void (int track)> finished;
};

// A track's hardware insert panel over the console: the send and return channels,
// their levels, Ping and the latency it measures, the dry/wet and the format. Each
// channel box drops its list. Message thread only.
class HardwareInsertDialog
{
public:
    HardwareInsertDialog (Session& session, AudioEngine& engine, EditorShell shell, HardwareInsertHooks hooks);
    ~HardwareInsertDialog();

    HardwareInsertDialog (const HardwareInsertDialog&) = delete;
    HardwareInsertDialog& operator= (const HardwareInsertDialog&) = delete;

    // Puts the track's insert in hardware mode, so its crossfade starts before a
    // control is touched. A native plug-in that failed to restore goes first: choosing
    // hardware over it is the recovery.
    void engage (int track);

    // Only for a track whose panel is not up. False when it did not open, after an
    // alert saying why.
    bool open (int track);
    void close();
    // Escape: puts back what the panel changed, then closes.
    void cancel();
    bool isOpen (int track) const;
    void setShown (bool shown);
    bool offerKey (const std::string& description, std::uint32_t character);

    // Scenario and capture harness. A control ("title", "focus" or a hwinsert control
    // name, "name@fraction" for a point that far across it) in the shell window, x
    // then y; empty while the panel is not showing.
    std::vector<int> pointForScenario (const std::string& control) const;
    imgui::DuskPanelWindow* windowForScenario() const noexcept { return dialog.window(); }
    // The panel over the track for a figure, its insert left as it is; the enabled
    // switch the panel may turn on goes back when the figure is done.
    void keepEnabledForCapture (int track);
    void restoreEnabledAfterCapture (int track);

private:
    Session& session;
    AudioEngine& engine;
    EditorShell shell;
    HardwareInsertHooks hooks;
    PanelDialog dialog;
    std::optional<int> shownTrack;
    std::shared_ptr<imgui::HardwareInsertPanel> panel;
    std::optional<bool> enabledBeforeCapture;
    std::shared_ptr<char> alive = std::make_shared<char>();
};
} // namespace console
} // namespace duskstudio
