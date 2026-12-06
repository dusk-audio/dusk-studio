#pragma once

#include "ConsoleEditors.h"
#include "ShellServices.h"
#include "../imgui/ShellShortcut.h"
#include "../../session/SessionLayout.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace duskstudio
{
class AudioEngine;
class Session;
namespace imgui { class CompEditorHost; class DafEditorHost; class DuskPanelView; class DuskPanelWindow; }

namespace console
{
// What the module editors need from the shell window around them.
struct EditorShell
{
    // The native window an editor embeds in; zero while the shell has none.
    std::function<std::uintptr_t()> nativeParent;
    // Runs before an editor opens over the window, as before a modal.
    std::function<void()> beforeModal;
    // Dims the window around the editor about to open; a press on the dim closes it.
    // Taking the dim away is for the editor it was put up for only: one editor's close
    // can still be finishing after the next one opened.
    std::function<void (EditorRef editor, float alpha)> cover;
    std::function<void (EditorRef editor)> uncover;
    // Where an editor of this design size sits: centred, and scaled down rather than
    // cropped when the window cannot hold it. The dim leaves that area to the editor.
    std::function<ChildGeometry (int designWidth, int designHeight)> place;
    // Where a panel with a plate of this size sits: centred at the shell's scale.
    std::function<ChildGeometry (int plateWidth, int plateHeight)> placePanel;
    // A shell shortcut a panel's view did not claim.
    std::function<void (imgui::ShellShortcut shortcut)> shortcut;
    // The SFZ Manager's contents for a track; null when the build has no multisample support.
    std::function<std::unique_ptr<imgui::DuskPanelView> (int track)> sfzLibraryView;
    // Hands the keyboard back to the shell after a gesture in an editor.
    std::function<void()> returnFocus;
    std::function<void (const std::string& title, const std::string& message)> alert;
};

// The module editors, each in its own native child over the shell window: a channel's
// EQ, compressor, built-in unit and SFZ Manager, a bus's compressor, and the master's
// Tube EQ, compressor and tape.
// ConsoleEditors decides which is up; one is up at a time. Message thread only.
class ModuleEditors
{
public:
    ModuleEditors (Session& session, AudioEngine& engine, EditorShell shell);
    // Every editor is destroyed before this returns, so none outlives the engine's units.
    ~ModuleEditors();

    static bool handles (EditorKind kind) noexcept;

    // Only for an editor that is not open. False when it did not open, after an alert
    // saying why.
    bool open (EditorRef editor);
    void close (EditorRef editor);
    bool isOpen (EditorRef editor) const;
    // A key for an open SFZ Manager, which keeps its own Escape and text entry.
    bool offerKey (const std::string& description, std::uint32_t character);
    // Destroys the track's editors before returning, for a track about to move: the
    // engine strip they draw is handed to another slot.
    void dropTrack (int track);

    imgui::CompEditorHost* compEditorForScenario (EditorRef editor) const noexcept;
    // The channel EQ editor of the track is open and has drawn a frame.
    bool channelEqDrawnForScenario (int track) const;
    bool channelEqEditForScenario (int track, const std::string& symbol, float value);
    std::optional<float> channelEqShowsForScenario (int track, const std::string& symbol) const;
    // The track name the open channel EQ editor shows; empty until it has drawn.
    std::string channelEqTitleForScenario (int track) const;
    // A press on a control of the track's open unit editor, by its parameter id.
    bool unitPointerForScenario (int track, const std::string& control, float position, bool pressed);
    bool unitInputForScenario (int track, const std::string& input);
    const imgui::DuskPanelWindow* unitPanelForScenario (int track) const noexcept;
    const imgui::DafEditorHost* unitPluginEditorForScenario (int track) const noexcept;
    bool sfzLibraryPointerForScenario (int track, const std::string& control, float position, bool pressed);
    bool sfzLibraryInputForScenario (int track, const std::string& input);
    // The open SFZ Manager writes its next frame to the file.
    void captureSfzLibraryForScenario (int track, const std::string& path);
    // The track's unit editor, when it is drawn from the parameter table, writes its
    // next frame to the file. False when no such panel is open.
    bool captureUnitPanelForScenario (int track, const std::string& path);
    // The window of an open editor that draws itself, once it has drawn a frame; zero
    // otherwise, and for an editor drawn in a panel.
    std::uintptr_t drawnWindowForScenario (EditorRef editor) const;
    // The track's channel EQ shows its response graph the next time it opens.
    void showChannelEqGraphForScenario (int track);
    // The master tape's editor is open and has drawn a frame.
    bool tapeDrawnForScenario() const;
    // Works one of the tape editor's controls, found by its parameter symbol.
    bool tapeEditForScenario (const std::string& symbol, float value);

private:
    struct ChannelEq;
    struct UnitEditor;

    bool openComp (EditorRef editor);
    std::unique_ptr<imgui::CompEditorHost> makeCompHost (EditorRef editor);
    bool openChannelEq (int track);
   #if DUSKSTUDIO_HAS_DUSK_DSP
    ChannelEq& channelEqSlot (int track);
   #endif
    bool openUnit (int track);
    bool openSfzLibrary (int track);
    imgui::DuskPanelWindow* openSfzWindow (int track) const noexcept;
    bool openUnitPanel (int track);
    bool openUnitPlugin (int track);
    // The unit's own editor goes before the unit frees the DSP it draws.
    void dropUnitPlugin (int track);
    imgui::DafEditorHost* channelEqHost (int track) const noexcept;
    void shutDownChannelEq (int track);
    bool openMasterEq();
    bool openTape();
    bool failed (EditorRef editor, const char* title, const std::string& why);
    std::array<float, 2> tapeRecordLevels() const;

    Session& session;
    AudioEngine& engine;
    EditorShell shell;

    std::array<std::unique_ptr<ChannelEq>, SessionLayout::kNumTracks> channelEqs;
    std::array<std::unique_ptr<imgui::CompEditorHost>, SessionLayout::kNumTracks> channelComps;
    std::array<std::unique_ptr<UnitEditor>, SessionLayout::kNumTracks> units;
    std::array<std::unique_ptr<imgui::DuskPanelWindow>, SessionLayout::kNumTracks> sfzLibraries;
    std::array<std::unique_ptr<imgui::CompEditorHost>, SessionLayout::kNumBuses> busComps;
    std::unique_ptr<imgui::CompEditorHost> masterComp;
    std::unique_ptr<imgui::DafEditorHost> masterEq;
    std::unique_ptr<imgui::DafEditorHost> masterTape;
    bool masterEqGraphShown = false;
    int tapeVuL = -1, tapeVuR = -1;
};
} // namespace console
} // namespace duskstudio
