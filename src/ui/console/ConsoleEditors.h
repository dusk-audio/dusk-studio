#pragma once

#include "../../session/TrackMove.h"

#include <functional>
#include <optional>
#include <vector>

namespace duskstudio::console
{
// The module editors the console opens over the window.
enum class EditorKind
{
    channelEq,
    channelComp,
    channelUnit, // the built-in unit in the strip's insert
    soundfont,
    sfzLibrary,  // the SFZ Manager, which loads into the strip's insert
    busComp,
    busEq,
    masterEq,    // the Tube EQ
    masterComp,
    masterTape,
    channelGate,
    channelSends, // the AUX sends panel compact mode opens from the strip's AUX pill
    // The dialogs over a track, which sit in the shell's modal stack: a press outside
    // and a modal opening over one leave it up.
    channelInput,          // the input settings
    channelHardwareInsert, // the hardware insert panel
    channelFreeze          // a freeze's progress, which only its own button ends
};

// One editor: a channel kind's index is its track, a bus kind's its bus, and the
// master's is 0.
struct EditorRef
{
    EditorKind kind = EditorKind::channelEq;
    int index = 0;

    bool operator== (const EditorRef& other) const noexcept { return kind == other.kind && index == other.index; }
    bool operator!= (const EditorRef& other) const noexcept { return ! (*this == other); }
};

bool isChannelEditor (EditorKind kind) noexcept;
bool isDialog (EditorKind kind) noexcept;

// What the host does for each editor: its window, the dim over the shell around
// it, and the alert a failed open raises.
struct EditorBackend
{
    // Only called for an editor that is not open. False when it did not open.
    std::function<bool (EditorRef)> open;
    std::function<void (EditorRef)> close;
    // The editor's own word: one closes itself on a press on its dim, on its own
    // Escape, or when its unit goes.
    std::function<bool (EditorRef)> isOpen;
    // Escape on an editor that keeps its own Cancel: puts back what it changed and
    // closes. Unset, Escape closes.
    std::function<void (EditorRef)> cancel;
    // True while the bus EQ is the native panel, which Escape and a modal close
    // as they do the AUX sends panel. Unset, it is the JUCE modal, left alone.
    std::function<bool()> busEqNative;
};

// Opens, covers and closes the console's module editors. One is up at a time,
// as opening any of them closes every other first. An editor belongs to its
// track, not to the place the console draws the strip, so a page flip leaves it
// up; it closes when its track moves to another slot or its strip goes.
// Message thread only.
class ConsoleEditors
{
public:
    explicit ConsoleEditors (EditorBackend backend);

    // True when the editor is up afterwards.
    bool open (EditorRef editor);
    void close (EditorRef editor);
    // As a click on a module's label: opens it, or closes it when it is up.
    bool toggle (EditorRef editor);
    bool isOpen (EditorRef editor) const;

    // The editor a press outside dismisses: the one opened last that is still up,
    // then any other in the order Escape takes them.
    std::optional<EditorRef> top() const;
    // Escape. The JUCE bus EQ and the SFZ Manager are left alone: each takes its
    // own Escape, before the shell sees the key. So is the freeze panel, which only
    // its own button ends.
    bool closeTopEditor();
    // A press outside the editor, on the shell's dim or on the console under it.
    // Every editor closes but the freeze panel.
    void pressOutside (EditorRef editor);
    // The session is being replaced. The JUCE bus EQ is a modal itself, so it is
    // left to the modal stack.
    void closeAll();
    // A modal is about to show over the window, or the stage changes. As closeAll,
    // but the dialogs stay up under the modal, as they did in the modal stack.
    void closeForModal();
    // The editor a list is dropping over while set: a modal that shows then leaves it up
    // under the list, as it leaves the dialogs. Cleared, the next modal closes it.
    void keepUnderList (std::optional<EditorRef> editor);
    // Before a track move: the editors over every strip whose track changes slot.
    void closeForTrackMove (const TrackMovePlan& plan);
    // The strip has gone.
    void closeTrack (int track);

private:
    bool shown (EditorRef editor) const;
    bool escapeCloses (EditorKind kind) const;
    bool modalOwns (EditorKind kind) const;
    void closeEvery (bool keepDialogs);
    void forget (EditorRef editor);

    EditorBackend backend;
    std::vector<EditorRef> opened; // oldest first
    std::optional<EditorRef> listOwner;
};
} // namespace duskstudio::console
