#pragma once

#include "FirstFrameProbe.h"
#include "../../engine/builtin/DafPlugin.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::imgui
{
// Where a host keeps its first-frame marker: one file per log tag, so an editor
// that ends a run inside its first frame does not refuse the other native views.
std::filesystem::path firstFrameMarkerPath (const std::string& logTag);

// A built-in unit's own plug-in editor, hosted inside a native parent Dusk Studio
// owns. Wayland editors share the shell's display connection and event pump.
// Other backends keep the editor's private event loop. Both are paced so a slow
// renderer leaves the shell time, and a graphics failure closes the editor.
// Wayland geometry changes retain the window; other backends rebuild for scale.
//
// It also carries the traffic between editor and unit: an edit reaches the unit's
// parameter, a gesture marks that parameter as the last touched - unless the
// editor's loop worked several parameters at once, which is a program loading
// rather than a hand on a control - and every value the unit holds, its meters
// included, is pushed into the editor as it opens and as it changes.
//
// The editor has the keyboard for the keys typed into its fields. Any other key goes
// to the shell. On X11 and macOS DAF passes it on. On Wayland SharedWaylandApplication
// takes the keyboard back for it. On Windows the host hands the keyboard back after a
// press that opened no field: the shell's window drops a letter or a Space DAF passes
// on, because the character that belongs to it is still queued for the editor.
//
// The host owns the editor's size. A user-resizable editor asking for one of its
// own is left where the host put it, because the host is what knows the room.
//
// Under a shell menu the editor dims with the panels around it and holds the
// pointer back, so a press on it ends the menu rather than working a control;
// see PanelCover.
class DafEditorHost final
{
public:
    struct Geometry
    {
        int x = 0;
        int y = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        double scaleFactor = 1.0;
    };

    // The unit the editor belongs to, supplied by the caller so the host needs
    // neither the plug-in nor its framework.
    struct Unit
    {
        std::function<std::unique_ptr<builtin::DafEditor> (
            std::uintptr_t nativeParent, std::uint32_t width, std::uint32_t height,
            double scaleFactor, builtin::DafEditorCallbacks callbacks,
            std::string& errorOut)> createEditor;
        std::function<int()> paramCount;
        std::function<float (int index)> paramValue;
        std::function<void (int index, float value)> setParam;
        std::function<void (int index)> noteTouched;
        bool reflectConformedEdits = false;
    };

    struct Callbacks
    {
        // The editor has finished closing, whether the caller asked for it or a
        // graphics failure forced it.
        std::function<void()> closed;

        // Where the editor belongs now, polled every tick so a host resized
        // underneath it follows.
        std::function<Geometry()> geometry;
    };

    // A pump interval of zero leaves the pumping to the caller's own tick().
    DafEditorHost (std::string logTag, std::string displayName,
                   std::filesystem::path firstFrameMarker, int pumpIntervalMs = 16);
    ~DafEditorHost();

    void setUnit (Unit unit);
    void setCallbacks (Callbacks callbacks);

    bool open (std::uintptr_t nativeParent, Geometry geometry);

    // Why the last open() returned false, phrased for the user. Empty when it
    // succeeded or was never called.
    const std::string& lastOpenFailure() const noexcept;

    void setGeometry (Geometry geometry);

    // Native Wayland children hide immediately; destruction takes two pump ticks.
    void close();

    // Destroys the editor before returning, rather than asking a later tick to.
    // Whatever the editor still holds - the unit's DSP among it - is free to go
    // once this call is over, which a close() cannot promise. Idempotent, and
    // for the message thread only: the editor's own pump is running inside
    // tick(), so nothing reached from there may call this.
    void shutdown();

    // True from a successful open() until the closed callback has run.
    bool isOpen() const noexcept;

    // The open editor's native window; zero while none is open.
    std::uintptr_t nativeWindow() const noexcept;

    // True while an editor is open and has completed a frame. Its window is
    // mapped before that, carrying whatever the server last had there rather
    // than the editor, and nativeWindow() is already zero once a close is asked
    // for or the editor has gone.
    bool hasRenderedFrame() const noexcept;

    // One turn: pump the editor, push what the unit's parameters now hold, and
    // follow the caller's geometry.
    void tick();

    // True while a value or a name is being typed in the open editor.
    bool typingForScenario() const;

    // Works one control of the open editor through the callbacks it was handed,
    // gesture start, edit and gesture end, as a drag in the editor would. False
    // while no editor is open.
    bool editForScenario (int index, float value);

    // Frames the open editor has completed; zero while none is open, and always
    // zero on a backend that does not count them.
    std::uint64_t completedFramesForScenario() const noexcept;

    // The dim last handed to the open editor for a shell menu over it; zero while
    // none is open.
    float coverForScenario() const noexcept;
    // The presses the open editor has held back under a shell menu since it opened.
    std::uint64_t pressesHeldForScenario() const noexcept;

    // The host with this log tag whose editor is open; null when none is.
    static const DafEditorHost* openForScenario (const std::string& logTag) noexcept;
    // The log tags of the hosts whose editor is still being torn down after a close.
    static std::vector<std::string> closingForScenario();

    // The value the open editor was last handed, or taken from it, for that
    // parameter. Empty while no editor is open or before its first push.
    std::optional<float> shownValueForScenario (int index) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace duskstudio::imgui
