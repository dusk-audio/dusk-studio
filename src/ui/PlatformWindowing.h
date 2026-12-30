#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

// Forward-decl in the juce namespace so createInProcessEditorHost's
// AudioProcessorEditor* parameter (Mac-only) doesn't force every
// includer to pull juce_audio_processors. Linux + Windows transitively
// include it via other engine headers; Apple clang on macOS does not
// and chokes on the bare juce::AudioProcessorEditor reference. Forward-
// decl is cheaper than the full include AND keeps this header's
// dependency surface narrow.
namespace juce
{
class AudioProcessorEditor;
}

namespace duskstudio::platform
{
// The directory the running executable sits in. Package layouts arrange the
// user-facing documents around it, so a caller resolves those from here rather
// than from the working directory, which is wherever the launcher happened to
// be. Empty if the platform would not say.
std::filesystem::path executableDirectory();

// Hand a path to the desktop's default handler for its type. False when
// nothing could be launched; the caller decides what to say about it.
bool openPathInDefaultApp (const std::filesystem::path& path);

// Cross-platform window-management primitives. Per-platform
// implementations live in PlatformWindowing_{Linux,Mac,Windows}.{cpp,mm}.
// Callsites stay platform-agnostic; only this header is included.
//
// Why a dedicated module rather than scattered #if guards: every
// "Linux fix" we've needed (focus-stealing-prevention defeat, X server
// flush before window destruction) has a Mac and Windows analogue
// (NSApp activation, foreground activation / taskbar notice on Win,
// RunLoop drain on Mac). Keeping the contract uniform makes the
// fix slot obvious when the equivalent bug surfaces on the other
// platforms - and the user develops on macOS but only smoke-tests on
// Linux, so the platform asymmetry of past bug reports does NOT mean
// the other platforms are bug-free.

// Preflight before peer creation. Linux accepts a supported native Wayland
// connection or X11; macOS and Windows use their existing GUI session.
bool hasUsableDisplay();

// Backing scale of the native view behind a peer's native handle, for a child
// window that renders itself. Cocoa peer coordinates are points and the
// framework's platform scale is 1 there, while DAF/Pugl sizes the child in
// backing pixels; AppKit is the only source for that factor. X11 and Win32
// have no separate backing scale - the peer's own platform scale already
// carries DPI - so they report 1 and the caller uses the peer scale instead.
double nativeViewBackingScale (void* nativeViewHandle);

// Read a native window's pixels back as the display server holds them and write
// them as a binary PPM. The manual's capture harness uses it for a built-in
// unit's own plug-in editor, which draws through a GL surface the framework's
// snapshot cannot reach.
//
// Linux: XGetImage on a connection of its own. False when the window is not
//        viewable or the file cannot be written.
// macOS / Windows: false; nothing captures there.
bool captureNativeWindowToPpm (std::uintptr_t nativeWindow, const std::string& path);

#if defined (__linux__)
// X11 scenario probe. Empty until the window changes bounds, then true if one
// ConfigureNotify moved and resized it together.
std::function<std::optional<bool>()> captureX11MoveResize (std::uintptr_t nativeWindow);
#endif

// Of a native child window and its siblings, the one the display server stacks
// topmost at the child's centre: the window a click there reaches. GUI scenarios
// use it to prove a panel opened over another one is not underneath it.
//
// Linux: XQueryTree's bottom-to-top child list of the parent, on a connection of
//        its own.
// Win:   ChildWindowFromPointEx on the parent, which walks its children top down.
// macOS: empty, not read there. Elsewhere 0 when the window is gone or
//        the query failed.
std::optional<std::uintptr_t> topmostSiblingAtCentre (std::uintptr_t nativeChild);

// Tap Escape at a window through the display server, so it arrives the way a
// key the user presses does: queued on the application's own connection and
// read only when its message loop gets back to the window system. GUI
// scenarios use it to prove that loop is still being reached.
//
// Linux: KeyPress then KeyRelease via XSendEvent on a connection of its own.
//        False when the window is gone or the server refused either event.
// macOS / Windows: false, not implemented. SendInput / CGEventPost would
//        reach the input queue but need the window focused at the OS level.
bool sendEscapeThroughDisplayServer (std::uintptr_t nativeWindow);

// One edge of the left button at a native window through the display server,
// read by the window's own event loop as it reads the user's pointer: the
// pointer moves to x, y in the window's own pixels, the button held through
// the move when `held`, then the button goes down (button 1), comes up (-1)
// or neither (0). GUI scenarios use it to work a plug-in's own editor.
//
// Linux: MotionNotify, then ButtonPress or ButtonRelease, via XSendEvent on a
//        connection of its own. False when the window is gone or the server
//        refused an event.
// macOS / Windows: false, not implemented.
bool sendPointerThroughDisplayServer (std::uintptr_t nativeWindow, int x, int y, int button, bool held);

// Gives the focus to the window a native child sits in, then tells the child it has it,
// as the X server tells the one under the pointer. GUI scenarios use it to check that a
// panel does not take that for the keyboard.
//
// Linux: XSetInputFocus, then FocusIn with the detail NotifyPointer via XSendEvent, on a
//        connection of its own. False when a window is gone or the server refused either.
// macOS / Windows: false, no such event.
bool focusParentUnderPointerThroughDisplayServer (std::uintptr_t nativeChild);

// Bring the given window's native peer to the foreground and grant it
// focus. Used after creating a fresh top-level window (main window,
// plugin editor) so the WM doesn't bury it under existing windows or
// open it iconified.
//
// X11:   _NET_WM_USER_TIME = max-int + WM_CHANGE_STATE NormalState +
//        _NET_ACTIVE_WINDOW (source = pager) - the ICCCM/EWMH dance
//        that defeats Mutter's focus-stealing-prevention policy.
// Wayland: xdg-activation with a launcher token, after the surface maps.
// macOS: activate NSApp, restore if minimized, then makeKeyAndOrderFront.
// Win:   restore if minimized, request foreground focus, and flash the
//        taskbar if Windows' focus policy denies activation.
//
// Must be called on the message thread, AFTER the peer exists (i.e.
// after addToDesktop / setVisible(true)). On Wayland, activation requires a
// fresh launcher token. False means the surface is not mapped yet; retry with
// the same token after mapping. True means the caller must discard the token.
bool bringWindowToFront (juce::ComponentPeer& peer, const std::string& activationToken = {});

// Hide / restore the native mouse cursor for the supplied peer's
// window. Used by CursorOverlay to suppress the platform cursor while
// our painted glyph (hand / scissors / pencil) is showing.
//
// Linux-only / best-effort: this is where the actual hide happens.
// Linux: XDefineCursor on the peer's X11 window with a 1x1 invisible
// pixmap cursor; XUndefineCursor on show. Bypasses JUCE's
// setMouseCursor pipeline (which on this hybrid Wayland/X11 setup
// dispatches to the wrong path).
// macOS / Windows: NO-OP. JUCE's setMouseCursor(NoCursor) on the component
// under the overlay glyph already hides the native cursor reliably and is the
// sole owner of cursor visibility there; driving AppKit's [NSCursor hide]
// counter or Win32's process-global ShowCursor counter from here too only
// risks unbalancing it against JUCE.
//
// Must be called on the message thread.
void setNativeCursorVisibleOnPeer (juce::ComponentPeer& peer, bool visible);

// Let the windowing system finish the window operations this process has
// already queued, on the platforms that have a fence for it. Used to space
// out window-destruction events during shutdown so the compositor isn't asked
// to process N native-window destroys + the main window destroy back to back -
// which on Mutter+XWayland has crashed the compositor and taken the GNOME
// session with it.
//
// Never a dispatch, on any platform: a fence where the platform has one,
// nothing at all where it doesn't, but never the application's own queued
// work. The callers sit inside MainComponent::beginSafeShutdown, past the
// phase that dropped every plugin editor, so dispatching here runs timer ticks
// and async callbacks in the middle of teardown - a stale-editor timer tick
// closing an editor over a blocking cross-process call, or a queued quit
// re-entering the shutdown sequence. A caller that genuinely needs pending
// messages processed pumps on its own path, not through this one.
//
// Linux: XSync on JUCE's display - a true fence: it waits for the server to
//        finish what we sent and runs none of our queued work.
// Win:   no-op. Win32 has no queue fence that isn't also a dispatch.
// macOS: no-op. AppKit has none either - draining the run loop is a dispatch.
//
// Deterministic, not time-based, and cheap on a clean compositor
// (microseconds). Callers use it to space out window destruction, never for
// correctness: where it is a no-op the shutdown phases that follow are already
// deferred across message-loop ticks of their own.
void flushWindowOperations();

// Linux/XEmbed-only today. JUCE's VST3 editor on Linux uses
// XEmbedComponent whose host X11 window is initially parented to root
// and reparented into the host peer only when componentVisibilityChanged
// fires. Calling this before attaching a plugin editor as content of
// a freshly-mapped DocumentWindow gives the parent peer time to be
// fully realised so the reparent lands on a mapped window.
//
// Empty stub on macOS / Windows.
void prepareNativePeerForChildAttach (juce::ComponentPeer& parentPeer);

// Call BEFORE destroying any top-level juce::DocumentWindow / DialogWindow.
// On Wayland (Mutter), destroying an xdg_toplevel that the compositor
// still records as its focus_window aborts the desktop session with
// "meta_window_unmanage: focus_window != window". This helper transfers
// keyboard focus off `topLevel`'s component tree and flushes the
// windowing system so the compositor processes the focus-out event
// before the subsequent destroy lands.
//
// Cross-platform: the focus-transfer is a JUCE call (works everywhere);
// the flush is the same XSync-via-JUCE-display on Linux and a stub on
// other platforms (Mac/Windows compositors don't have the same focused-
// window-destroy assertion).
void prepareForTopLevelDestruction (juce::Component& topLevel);

// Force the X protocol's input focus to "no window" (None /
// RevertToNone) and round-trip with the server. Used as a final
// authoritative focus clear AFTER the main-window unmap and before
// the actual JUCE destroy. Plugin teardown (Diva's
// AM_VST3_Processor::terminate, etc.) can re-arm focus through
// transient helper windows we don't iterate via
// juce::TopLevelWindow; reasserting "no focus" here keeps mutter's
// focus_window NULL at the moment meta_window_unmanage runs.
//
// Linux: XSetInputFocus(None, RevertToNone) + XSync.
// Mac/Windows: no-op (the compositor / WM doesn't have the same
// focused-window-destroy assertion).
void clearXInputFocus();

// Takes the keyboard back for the shell's window from a native child inside it. A
// press on an X11 child moves the input focus into it, and the shell's peer then
// counts itself focused, its descendant holding the focus, while the keys go to
// the child.
//
// Linux X11: XSetInputFocus to the peer window when the focus is on a window
//            inside it; nothing when the peer or a window elsewhere holds it.
// Native Wayland: the shared DAF application releases the child it selected,
//                 which the shell's seat otherwise does only on its own press.
// macOS, Windows: nothing.
void reclaimKeyboardFromChildren (std::uintptr_t peerWindow);

// Wayland-session focus retarget. When the main window is a wl_surface
// and a plugin editor is an X11 toplevel via XWayland, mutter's
// focus_window can still be the doomed editor when its destroy lands -
// XSetInputFocus / EWMH _NET_ACTIVE_WINDOW are no-ops on Wayland sessions.
// The proper fix is xdg-activation-v1 (request the compositor activate
// the main wl_surface); the JUCE-wayland fork doesn't expose it yet, so
// the implementation today does a wl_display_roundtrip - blocks until
// mutter has dispatched its main loop, which has the side effect of
// processing the X11 unmap from XWayland and retargeting focus_window.
//
// Linux: WaylandSymbols::displayRoundtrip on JUCE's main wl_display.
// Mac/Windows: no-op.
void requestFocusOnMainWaylandSurface();

// Select X11 for the process's main window or standalone editor probe.
// Linux keeps this fallback sticky so later peers use the same backend;
// clear is a no-op. Both calls are no-ops on macOS and Windows.
void preferX11ForNextNativeWindow();
void clearPreferX11ForNativeWindow();

// Foreign plug-in editor constructors may create peers before attachment.
// Restore the caller's backend preference even when construction throws.
void withX11PeerCreation (const std::function<void()>& create);

#if JUCE_LINUX
bool hasUsableX11Display();
bool hasUsableWaylandDisplay();

// Run an OOP editor's XEmbed teardown under a local X error trap. The child may
// already have freed editorWindowId, so the exact BadWindow responses made by
// the detach sequence are swallowed. Pending errors are drained before the
// trap, teardown is drained while it is active, and every unrelated error
// chains to the previously installed handler.
void runX11EditorTeardown (std::uint64_t editorWindowId,
                           const std::function<void()>& teardown);

// Whether the X server holds window anywhere below ancestor, read on a
// connection of its own after the framework's requests have been processed.
// False when either window is gone or the query failed. GUI scenarios use it to
// tell an embedded editor window from one left on the root.
bool x11WindowIsInside (std::uint64_t window, std::uint64_t ancestor);
#endif

// Factory for a Component that adopts a foreign native window handle
// (HWND on Windows, NSView on macOS, X11 Window on Linux) and embeds
// it into the JUCE component hierarchy. Used by ChannelStripComponent's
// OOP plugin-editor path to host the child process's editor window
// inside the DAW UI instead of letting it float as a separate top-level.
//
// Linux  : returns nullptr - the Linux OOP editor path already uses
//          juce::XEmbedComponent directly (better fit for the XEmbed
//          protocol than a generic foreign-window wrapper).
// Windows: returns a Component that SetParents the HWND on attach,
//          strips its top-level styles (WS_POPUP / WS_CAPTION -> WS_CHILD),
//          and tracks SetWindowPos to the Component's bounds on resize.
//          On destruction, detaches the HWND back to the desktop so the
//          OOP host can cleanly destroy its window.
// macOS  : returns nullptr today - cross-process NSView reparenting is
//          its own research project; the Mac OOP editor stays floating.
std::unique_ptr<juce::Component> createForeignNativeWindowEmbed (
    std::uint64_t nativeHandle);

#if JUCE_MAC
// macOS-only: wraps a parent-process juce::AudioProcessorEditor inside
// a juce::Component. The editor's processor is the in-process "shell"
// instance owned by PluginSlot; DSP runs in the OOP child via IPC.
//
// Linux + Windows do NOT declare this overload - they reparent the
// child's native editor window into the parent process via XEmbed
// (Linux) or SetParent (Windows) and have no need for a parent-side
// shell instance. Call sites must gate on JUCE_MAC before invoking.
//
// Sub-phase 3c-1: stub returns nullptr so existing Mac OOP behaviour
// (child opens its own floating native-titlebar top-level) is
// preserved unchanged. Sub-phase 3c-2 wires the real shell-editor
// pickup + InProcessEditorHost wrapper.
//
// Threading: message thread only. The shell editor's AppKit NSView
// lives in the parent process so addAndMakeVisible / addToDesktop on
// the returned Component runs on JUCE's main MessageManager dispatch
// the same way every other parent-side editor does.
std::unique_ptr<juce::Component> createInProcessEditorHost (
    juce::AudioProcessorEditor* shellEditor) noexcept;
#endif
} // namespace duskstudio::platform
