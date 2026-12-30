#include "PlatformWindowing.h"
#include "NativeEditorEmbedScale.h"
#include "NativeEmbeddedParent.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

// Native counterparts to the Linux windowing operations. A peer's native
// handle is its HWND; Win32 owns restoration, activation and taskbar notice.
// The remaining operations are intentionally small platform hooks:
//   flushWindowOperations  -> no-op (Win32 has no dispatch-free queue fence).
//   prepareNativePeer...   -> no-op (Win32 SetParent is synchronous).

namespace duskstudio::platform
{
std::filesystem::path executableDirectory()
{
    std::wstring buffer (MAX_PATH, L'\0');
    for (;;)
    {
        const auto written = ::GetModuleFileNameW (nullptr, buffer.data(),
                                                   (DWORD) buffer.size());
        if (written == 0) return {};
        if (written < buffer.size())
        {
            buffer.resize (written);
            return std::filesystem::path (buffer).parent_path();
        }
        // Truncated: the documented signal is a full buffer, so grow and retry.
        buffer.resize (buffer.size() * 2);
    }
}

bool openPathInDefaultApp (const std::filesystem::path& path)
{
    const auto result = ::ShellExecuteW (nullptr, L"open", path.c_str(),
                                         nullptr, nullptr, SW_SHOWNORMAL);
    // ShellExecuteW returns a fake HINSTANCE; anything above 32 is success.
    return (INT_PTR) result > 32;
}

namespace
{
bool setWindowParent (HWND child, HWND parent) noexcept
{
    if (child == nullptr || ! ::IsWindow (child)) return false;
    if (parent != nullptr && ! ::IsWindow (parent)) return false;

    ::SetLastError (ERROR_SUCCESS);
    const auto previousParent = ::SetParent (child, parent);
    return previousParent != nullptr || ::GetLastError() == ERROR_SUCCESS;
}

// Component that adopts a foreign HWND (cross-process, owned by the
// dusk-studio-plugin-host child) and reparents it into this JUCE
// component's current peer. Tracks size / position via SetWindowPos on
// moves, resizes, and peer recreation.
class ForeignHwndEmbed final : public juce::Component
{
public:
    explicit ForeignHwndEmbed (HWND foreign) : child (foreign)
    {
        setOpaque (true);
        setInterceptsMouseClicks (false, true);
    }

    ~ForeignHwndEmbed() override
    {
        detachChild();
    }

    void parentHierarchyChanged() override
    {
        if (child == nullptr || ! ::IsWindow (child))
        {
            child = nullptr;
            attachedParent = nullptr;
            return;
        }

        auto* const peer = getPeer();
        auto* const nextParent = peer != nullptr
                                   ? static_cast<HWND> (peer->getNativeHandle())
                                   : nullptr;
        if (nextParent == attachedParent) return;
        if (nextParent == nullptr || ! ::IsWindow (nextParent))
        {
            detachChild();
            return;
        }
        // Strip top-level chrome bits so the child draws as a borderless
        // sub-region of our component. The OOP host originally created
        // the window with WS_OVERLAPPEDWINDOW (native titlebar); we drop
        // those bits + add WS_CHILD so Windows treats the cross-process
        // HWND as a regular child window of our peer.
        if (! ::IsWindow (child)) return;
        const LONG_PTR originalStyle = ::GetWindowLongPtr (child, GWL_STYLE);
        LONG_PTR style = originalStyle;
        style &= ~ (LONG_PTR) (WS_OVERLAPPEDWINDOW | WS_POPUP | WS_CAPTION
                                | WS_SYSMENU | WS_THICKFRAME
                                | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
        style |= (LONG_PTR) (WS_CHILD | WS_CLIPSIBLINGS);
        if (! ::IsWindow (child)) return;
        ::SetWindowLongPtr (child, GWL_STYLE, style);
        if (! setWindowParent (child, nextParent))
        {
            // The host shows its editor window before handing over the handle,
            // so declining to host it has to put it away too. Otherwise the
            // reparent failure leaves a titlebarred plugin window loose on the
            // desktop that nothing positions and the user can still drive.
            if (::IsWindow (child))
            {
                ::SetWindowLongPtr (child, GWL_STYLE, originalStyle);
                ::SetWindowPos (child, nullptr, 0, 0, 0, 0,
                                  SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER
                                    | SWP_NOACTIVATE | SWP_FRAMECHANGED
                                    | SWP_HIDEWINDOW);
            }
            return;
        }
        attachedParent = nextParent;
        layoutChild();
        visibilityChanged();
    }

    void visibilityChanged() override
    {
        if (child == nullptr || ! ::IsWindow (child)) return;
        // Only a child we actually hold drives its own visibility. A failed
        // attach, or a detach that already put the window back on the desktop,
        // leaves it top-level and owned by the plugin host; showing it from
        // here would float the plugin's window loose over the desktop.
        if (attachedParent == nullptr || ! ::IsWindow (attachedParent)) return;
        ::ShowWindow (child, isShowing() ? SW_SHOWNA : SW_HIDE);
    }

    void resized() override
    {
        layoutChild();
    }

    void moved() override
    {
        layoutChild();
    }

private:
    void detachChild()
    {
        if (child == nullptr || ! ::IsWindow (child))
        {
            attachedParent = nullptr;
            return;
        }

        // Re-parent back to the desktop so the OOP host process can
        // cleanly destroy / hide its own window when we send HideEditor.
        // SetParent(child, nullptr) makes the window a top-level again
        // (Microsoft's docs: "A window will not be hidden after being
        // re-parented"; the HideEditor RPC handles the child side).
        if (attachedParent != nullptr && ! setWindowParent (child, nullptr)) return;
        attachedParent = nullptr;
        // Restore the original top-level style so the OOP host can
        // re-show it as a stand-alone window if the user re-opens the
        // editor before the OOP host process exits.
        if (! ::IsWindow (child)) return;
        LONG_PTR style = ::GetWindowLongPtr (child, GWL_STYLE);
        style &= ~ (LONG_PTR) WS_CHILD;
        style |=  (LONG_PTR) WS_OVERLAPPEDWINDOW;
        if (! ::IsWindow (child)) return;
        ::SetWindowLongPtr (child, GWL_STYLE, style);
        if (! ::IsWindow (child)) return;
        ::SetWindowPos (child, nullptr, 0, 0, 0, 0,
                          SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER
                            | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_HIDEWINDOW);
    }

    void layoutChild()
    {
        if (child == nullptr || attachedParent == nullptr
            || ! ::IsWindow (child) || ! ::IsWindow (attachedParent)) return;
        auto* const topLevel = getTopLevelComponent();
        if (topLevel == nullptr) return;
        const auto logical = topLevel->getLocalArea (this, getLocalBounds());
        const auto bounds = embedscale::toPhysical (*this, logical);
        if (! ::IsWindow (child)) return;
        ::SetWindowPos (child, nullptr,
                          bounds.getX(), bounds.getY(),
                          bounds.getWidth(), bounds.getHeight(),
                          SWP_NOZORDER | SWP_NOACTIVATE);
    }

    HWND child { nullptr };
    HWND attachedParent { nullptr };
};
} // namespace

bool bringWindowToFront (juce::ComponentPeer& peer, const std::string&)
{
    auto* const hwnd = static_cast<HWND> (peer.getNativeHandle());
    if (hwnd == nullptr || ! ::IsWindow (hwnd)) return true;

    if (::IsIconic (hwnd))
        ::ShowWindow (hwnd, SW_RESTORE);
    else if (! ::IsWindowVisible (hwnd))
        ::ShowWindow (hwnd, SW_SHOW);

    // A second-instance launch grants this process foreground rights before
    // handing over its payload. Respect any later refusal and flash the
    // taskbar instead of attaching input queues or otherwise forcing focus.
    if (::SetForegroundWindow (hwnd) == FALSE)
    {
        auto info = FLASHWINFO {
            sizeof (FLASHWINFO),
            hwnd,
            FLASHW_TRAY | FLASHW_TIMERNOFG,
            3,
            0
        };
        ::FlashWindowEx (&info);
    }
    return true;
}
// No-op by contract: see flushWindowOperations in PlatformWindowing.h.
void flushWindowOperations() {}
void prepareNativePeerForChildAttach (juce::ComponentPeer&) {}

// Windows: no-op. JUCE's setMouseCursor(NoCursor) on the component under the
// overlay glyph already hides the native cursor reliably and is the sole owner
// of cursor visibility. Win32 ::ShowCursor is a process-global counter; driving
// it from here too risks drifting out of sync with JUCE, so we stay out of it.
// CursorOverlay still calls this, harmlessly.
void setNativeCursorVisibleOnPeer (juce::ComponentPeer&, bool /*visible*/)
{
}
void prepareForTopLevelDestruction (juce::Component& topLevel)
{
    // Win32 doesn't have the focused-window-destroy assertion either,
    // but defocusing before destruct is good hygiene and matches the
    // contract callsites expect.
    juce::Component::unfocusAllComponents();
    topLevel.giveAwayKeyboardFocus();
}
bool hasUsableDisplay() { return true; }   // native windowing always present
bool captureNativeWindowToPpm (std::uintptr_t, const std::string&) { return false; }
bool sendEscapeThroughDisplayServer (std::uintptr_t) { return false; }
bool sendPointerThroughDisplayServer (std::uintptr_t, int, int, int, bool) { return false; }
bool focusParentUnderPointerThroughDisplayServer (std::uintptr_t) { return false; }

std::optional<std::uintptr_t> topmostSiblingAtCentre (std::uintptr_t nativeChild)
{
    const auto child = reinterpret_cast<HWND> (nativeChild);
    const auto parent = child != nullptr ? ::GetParent (child) : nullptr;
    RECT bounds {};
    if (parent == nullptr || ! ::GetWindowRect (child, &bounds))
        return std::uintptr_t {};
    POINT centre { bounds.left + (bounds.right - bounds.left) / 2,
                   bounds.top + (bounds.bottom - bounds.top) / 2 };
    if (! ::ScreenToClient (parent, &centre))
        return std::uintptr_t {};
    const auto hit = ::ChildWindowFromPointEx (parent, centre, CWP_SKIPINVISIBLE);
    return reinterpret_cast<std::uintptr_t> (hit);
}

double nativeViewBackingScale (void*) { return 1.0; }

KeyboardFocusKeeper::KeyboardFocusKeeper (std::uintptr_t) : holder (::GetFocus()) {}

KeyboardFocusKeeper::~KeyboardFocusKeeper()
{
    auto* const previous = static_cast<HWND> (holder);
    if (previous != nullptr && ::IsWindow (previous) && ::GetFocus() != previous)
        ::SetFocus (previous);
}

void releaseKeyboardFromChild (std::uintptr_t nativeChild, std::uintptr_t nativeParent)
{
    auto* const child = reinterpret_cast<HWND> (nativeChild);
    auto* const parent = reinterpret_cast<HWND> (nativeParent);
    auto* const focus = ::GetFocus();
    if (child != nullptr && parent != nullptr && focus != nullptr
        && (focus == child || ::IsChild (child, focus)))
        ::SetFocus (parent);
}

bool keyboardRestsInChild (std::uintptr_t nativeChild)
{
    auto* const child = reinterpret_cast<HWND> (nativeChild);
    auto* const focus = ::GetFocus();
    if (child == nullptr || focus == nullptr || (focus != child && ! ::IsChild (child, focus)))
        return false;
    const auto held = [] (int button) { return ::GetAsyncKeyState (button) < 0; };
    return ! held (VK_LBUTTON) && ! held (VK_RBUTTON) && ! held (VK_MBUTTON);
}

void raiseChildOverSiblings (std::uintptr_t nativeChild)
{
    ::SetWindowPos (reinterpret_cast<HWND> (nativeChild), HWND_TOP, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

bool keyboardFocusInNativeChild (std::uintptr_t nativeWindow)
{
    auto* const window = reinterpret_cast<HWND> (nativeWindow);
    auto* const focus = ::GetFocus();
    return window != nullptr && focus != nullptr && ::IsChild (window, focus) != FALSE;
}

void clearXInputFocus() {}                 // X-only; no-op on Windows
void reclaimKeyboardFromChildren (std::uintptr_t) {}
void requestFocusOnMainWaylandSurface() {} // Wayland-only; no-op on Windows
void preferX11ForNextNativeWindow() {}     // Linux-only; no-op on Windows
void withX11PeerCreation (const std::function<void()>& create) { create(); }
void clearPreferX11ForNativeWindow() {}    // Linux-only; no-op on Windows
std::unique_ptr<juce::Component> createForeignNativeWindowEmbed (std::uint64_t nativeHandle)
{
    auto* hwnd = (HWND) (uintptr_t) nativeHandle;
    if (hwnd == nullptr || ! ::IsWindow (hwnd)) return nullptr;
    return std::make_unique<ForeignHwndEmbed> (hwnd);
}
} // namespace duskstudio::platform
