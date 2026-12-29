#include "PlatformWindowing.h"
#include "NativeEmbeddedParent.h"
#include <juce_audio_processors/juce_audio_processors.h>
#import <AppKit/AppKit.h>   // NSCursor (hide/unhide) - not pulled in transitively

#include <mach-o/dyld.h>

#include <string>

// Native counterparts to the Linux windowing operations. A peer's native
// handle is its NSView; the containing NSWindow owns activation and ordering.
// The remaining operations are intentionally small platform hooks:
//   flushWindowOperations  -> no-op (AppKit has no dispatch-free fence).
//   prepareNativePeer...   -> no-op (NSView reparenting is
//                              synchronous, no race window).

namespace duskstudio::platform
{
std::filesystem::path executableDirectory()
{
    std::uint32_t size = 0;
    _NSGetExecutablePath (nullptr, &size);   // sets the size it needs
    if (size == 0) return {};

    std::string buffer (size, '\0');
    if (_NSGetExecutablePath (buffer.data(), &size) != 0) return {};

    return std::filesystem::path (buffer.c_str()).parent_path();
}

bool openPathInDefaultApp (const std::filesystem::path& path)
{
    NSString* const native = [NSString stringWithUTF8String: path.c_str()];
    if (native == nil) return false;
    return [[NSWorkspace sharedWorkspace] openURL: [NSURL fileURLWithPath: native]] == YES;
}

namespace
{
// Wraps a parent-process juce::AudioProcessorEditor (created from
// PluginSlot's shell instance) so it can be hosted as a regular
// juce::Component inside the main app window. Owns the editor via
// unique_ptr - when the wrapper destructs, the editor destructs,
// which fires AudioProcessor::editorBeingDeleted on the shell
// instance. PluginSlot's releaseShellInstance is then safe to run
// because the editor's processor pointer no longer references the
// shell.
//
// Resize protocol:
//   - Wrapper.resized() (host changed bounds)  -> editor.setBounds
//     to fill the wrapper. Standard JUCE pattern.
//   - Editor's componentMovedOrResized (plugin-initiated scale, e.g.
//     Diva's "150%" zoom popup) -> wrapper.setSize matches the editor.
//     A parent->resized() nudge is issued so the modal container
//     re-layouts around the new size. applyingFromEditor flag breaks
//     the resize feedback loop (editor.setBounds -> editor resized ->
//     wrapper.setSize -> wrapper.resized -> editor.setBounds -> ...).
class InProcessEditorHost final : public juce::Component,
                                    private juce::ComponentListener
{
public:
    explicit InProcessEditorHost (juce::AudioProcessorEditor* editor)
        : owned (editor)
    {
        jassert (owned != nullptr);
        setOpaque (true);
        setInterceptsMouseClicks (false, true);
        addAndMakeVisible (*owned);
        owned->addComponentListener (this);
        // Seed our size from the editor's current preferred size so the
        // first paint cycle isn't a 0×0 ghost.
        setSize (juce::jmax (1, owned->getWidth()),
                  juce::jmax (1, owned->getHeight()));
    }

    ~InProcessEditorHost() override
    {
        if (owned != nullptr)
            owned->removeComponentListener (this);
        // unique_ptr dtor runs after this body - destroys the editor,
        // which calls AudioProcessor::editorBeingDeleted on the shell
        // instance. Safe ordering because PluginSlot::releaseShellInstance
        // refuses while this wrapper is outstanding (tracked via
        // PluginSlot::outstandingShellWrapper SafePointer that
        // auto-nulls when we destruct).
    }

    void resized() override
    {
        if (applyingFromEditor || owned == nullptr) return;
        owned->setBounds (getLocalBounds());
    }

private:
    void componentMovedOrResized (juce::Component& c, bool wasMoved, bool wasResized) override
    {
        juce::ignoreUnused (wasMoved);
        if (! wasResized) return;
        if (&c != owned.get()) return;

        const int w = owned->getWidth();
        const int h = owned->getHeight();
        if (w == getWidth() && h == getHeight()) return;  // no-op, avoid loops

        applyingFromEditor = true;
        setSize (w, h);
        applyingFromEditor = false;

        // Nudge the parent container (typically pluginEditorModal) so
        // it re-runs its own layout against our new bounds. JUCE
        // component dirty-paint handles the redraw side; this call
        // is purely for any geometry parents drive against children.
        if (auto* parent = getParentComponent())
            parent->resized();
    }

    std::unique_ptr<juce::AudioProcessorEditor> owned;
    bool applyingFromEditor { false };
};
} // namespace


bool hasUsableDisplay()                                   { return true; }
bool captureNativeWindowToPpm (std::uintptr_t, const std::string&) { return false; }
bool sendEscapeThroughDisplayServer (std::uintptr_t) { return false; }
bool sendPointerThroughDisplayServer (std::uintptr_t, int, int, int, bool) { return false; }
bool focusParentUnderPointerThroughDisplayServer (std::uintptr_t) { return false; }
std::optional<std::uintptr_t> topmostSiblingAtCentre (std::uintptr_t) { return std::nullopt; }
double nativeViewBackingScale (void* nativeViewHandle)
{
    auto* const view = static_cast<NSView*> (nativeViewHandle);
    auto* const window = view != nil ? [view window] : nil;
    const double scale = window != nil ? [window backingScaleFactor]
                                       : [[NSScreen mainScreen] backingScaleFactor];
    return scale > 0.0 ? scale : 1.0;
}

KeyboardFocusKeeper::KeyboardFocusKeeper (std::uintptr_t nativeParent)
{
    auto* const view = reinterpret_cast<NSView*> (nativeParent);
    NSWindow* const window = view != nil ? [view window] : nil;
    if (window == nil) return;
    parentWindow = [window retain];
    holder = [[window firstResponder] retain];
}

KeyboardFocusKeeper::~KeyboardFocusKeeper()
{
    auto* const window = static_cast<NSWindow*> (parentWindow);
    auto* const responder = static_cast<NSResponder*> (holder);
    // A responder handed back in a window that is not key takes the framework's
    // keyboard focus from the window that is.
    NSWindow* const key = [NSApp keyWindow];
    // Only a view still in the window gets the keys back. A window that was its
    // own first responder had no view taking them, so the new child keeps them.
    const bool heldByView = [responder isKindOfClass:[NSView class]]
                         && [(NSView*) responder window] == window;
    if (window != nil && heldByView && (key == nil || key == window)
        && [window firstResponder] != responder)
        [window makeFirstResponder:responder];
    [responder release];
    [window release];
}

void releaseKeyboardFromChild (std::uintptr_t nativeChild, std::uintptr_t nativeParent)
{
    auto* const child = reinterpret_cast<NSView*> (nativeChild);
    auto* const parent = reinterpret_cast<NSView*> (nativeParent);
    NSWindow* const window = child != nil ? [child window] : nil;
    if (window == nil || parent == nil || [parent window] != window) return;
    NSResponder* const responder = [window firstResponder];
    if ([responder isKindOfClass:[NSView class]] && [(NSView*) responder isDescendantOf:child])
        [window makeFirstResponder:parent];
}

bool keyboardRestsInChild (std::uintptr_t) { return false; }
void raiseChildOverSiblings (std::uintptr_t) {}
bool keyboardFocusInNativeChild (std::uintptr_t) { return false; }

bool bringWindowToFront (juce::ComponentPeer& peer, const std::string&)
{
    auto* const view = static_cast<NSView*> (peer.getNativeHandle());
    auto* const window = view != nil ? [view window] : nil;
    if (window == nil) return true;

    // NSApplication::activate is the supported API on macOS 14+, while the
    // deployment target remains macOS 11. Keep the older API only as the
    // availability fallback for systems where activate does not exist.
    if (@available(macOS 14.0, *))
        [NSApp activate];
    else
        [NSApp activateIgnoringOtherApps:YES];

    if ([window isMiniaturized])
        [window deminiaturize:nil];
    [window makeKeyAndOrderFront:nil];
    return true;
}
// No-op by contract: see flushWindowOperations in PlatformWindowing.h.
void flushWindowOperations() {}
void prepareNativePeerForChildAttach (juce::ComponentPeer&) {}

// macOS: no-op. JUCE's setMouseCursor(NoCursor) on the component under the
// overlay glyph already hides the native cursor reliably, and that's the sole
// owner of cursor visibility. Driving AppKit's process-global [NSCursor hide]/
// [unhide] counter from here too only risks unbalancing it against JUCE, so we
// stay out of it entirely. CursorOverlay still calls this, harmlessly.
void setNativeCursorVisibleOnPeer (juce::ComponentPeer&, bool /*visible*/)
{
}
void prepareForTopLevelDestruction (juce::Component& topLevel)
{
    // macOS doesn't have Mutter's focused-window-destroy assertion,
    // but defocusing before destruct is good hygiene and matches the
    // contract callsites expect.
    juce::Component::unfocusAllComponents();
    topLevel.giveAwayKeyboardFocus();
}
void clearXInputFocus() {}                 // X-only; no-op on macOS
void reclaimKeyboardFromChildren (std::uintptr_t) {}
void requestFocusOnMainWaylandSurface() {} // Wayland-only; no-op on macOS
void preferX11ForNextNativeWindow() {}     // Wayland-only; no-op on macOS
void withX11PeerCreation (const std::function<void()>& create) { create(); }
void clearPreferX11ForNativeWindow() {}    // Wayland-only; no-op on macOS
std::unique_ptr<juce::Component> createForeignNativeWindowEmbed (std::uint64_t)
{
    // Cross-process NSView reparenting is its own research project and
    // we have decided not to ship it (private CARemoteLayer is the only
    // viable mechanism). Mac uses the dual-load shell pattern via
    // createInProcessEditorHost below instead; this overload stays
    // nullptr so existing callers fall through to the floating-window
    // default until the shell-editor pickup lands in sub-phase 3c-2.
    return nullptr;
}

std::unique_ptr<juce::Component> createInProcessEditorHost (
    juce::AudioProcessorEditor* shellEditor) noexcept
{
    if (shellEditor == nullptr) return nullptr;
    // The wrapper takes ownership of shellEditor via unique_ptr inside
    // its ctor. Caller (ChannelStripComponent on Mac) must NOT double-
    // own the editor; the raw pointer comes from
    // PluginSlot::createShellEditor which yields ownership intent
    // (AudioProcessor::createEditorIfNeeded contract = caller-owns).
    return std::make_unique<InProcessEditorHost> (shellEditor);
}
} // namespace duskstudio::platform
