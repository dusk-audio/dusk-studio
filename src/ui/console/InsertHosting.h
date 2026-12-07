#pragma once

#include "StripServices.h"
#include "../NativeEditorOwner.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio { class PluginSlot; }
namespace duskstudio::imgui { class DuskPanelView; }

namespace duskstudio::console
{
// The editors over a track that the shell keeps rather than the insert.
struct InsertHooks
{
    std::function<void (int track)> toggleUnitEditor;
    std::function<void (int track)> closeUnitEditor;
    std::function<bool (int track)> unitEditorOpen;
    std::function<void (int track)> openSfzLibrary;
    std::function<void (int track)> closeSfzLibrary;
    std::function<bool (int track)> sfzLibraryOpen;
    // An instrument loaded into the insert: the track takes the instrument's defaults.
    std::function<void (int track)> instrumentLoaded;
};

// What a channel's insert needs from the shell and the native console never draws:
// the loaders and the picker, the plug-in and multisample editors in their own
// windows, and the dialogs that still sit in the shell's modal stack (hardware
// insert, freeze). One per track. Message thread only.
class InsertHosting
{
public:
    virtual ~InsertHosting() = default;

    void setHooks (InsertHooks newHooks) { hooks = std::move (newHooks); }

    virtual StripResidue residue() const = 0;
    // As a click on the slot: the loaded plug-in's editor, the picker on an empty
    // slot, or the hardware insert panel when the slot is in hardware mode.
    virtual void pressInsert() = 0;
    // False when the slot holds nothing that passes audio, so there is nothing to bypass.
    virtual bool toggleInsertBypass() = 0;
    // An insert menu item, by the id ConsoleMenus gives it.
    virtual void runInsertItem (int item) = 0;
    // Unloads whatever the slot holds, its editor first.
    virtual void unloadInsert() = 0;
    // Every console tick, shown or hidden: the slot's state, and any editor whose
    // instance a clone, an undo or a crash replaced.
    virtual void refreshInsert() = 0;
    // Before a track move: the editors and panels over this track hold its slot.
    virtual void closeEditorsForTrackMove() = 0;
    virtual void dropPluginEditor (NativeEditorTeardown teardown) = 0;

    // The SFZ Manager's contents for this track, whose picks load into its slot. The
    // plug-in editor over the track goes first, as the manager takes its place. Null
    // in a build without multisample support.
    virtual std::unique_ptr<imgui::DuskPanelView> makeSfzLibraryView() = 0;

    // FREEZE, or unfreeze, on a track that freezes; PRINT's switch on one that prints.
    virtual void pressPrint() = 0;

    // Scenario and capture harness.
    virtual void refreshInsertButtonForCapture() = 0;
    virtual std::string insertLabelForScenario() const = 0;
    virtual void loadBuiltinForScenario (const std::string& unitId) = 0;
    virtual bool openPluginEditorForScenario() = 0;
    virtual void closePluginEditorForScenario() = 0;
    virtual bool hasOpenPluginEditorForScenario() const = 0;
    virtual bool pluginWindowMissingForScenario() const = 0;
    virtual std::uint64_t remoteEditorReportedWindowForScenario() const = 0;
    virtual bool remoteEditorWindowEmbeddedForScenario() const = 0;

    virtual bool openHardwareInsertForScenario() = 0;
    virtual bool hardwareInsertOpenForScenario() const = 0;
    virtual std::vector<int> hardwareInsertPointForScenario (const std::string& control) const = 0;
    virtual std::vector<int> freezePointForScenario (const std::string& control) const = 0;
    // The hardware insert panel over the strip for a figure, without putting the slot
    // in hardware mode.
    virtual bool openHardwareInsertForCapture() = 0;
    virtual bool captureHardwareInsert (const std::string& capturePath) = 0;
    virtual void closeHardwareInsertForCapture() = 0;
    // What the SFZ Manager does with a source link, in place of opening a browser.
    virtual void setSfzSourceOpenForScenario (std::function<void (std::string)> callback) = 0;
    // The engine slot the insert hosts plug-ins from, which follows a track move.
    virtual const PluginSlot* pluginSlotForScenario() const noexcept = 0;

protected:
    InsertHooks hooks;
};
} // namespace duskstudio::console
