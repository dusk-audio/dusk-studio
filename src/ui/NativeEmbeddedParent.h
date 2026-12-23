#pragma once

#include <cstdint>

namespace duskstudio::platform
{
struct NativeEmbeddedParent
{
    enum class Backend { unavailable, platform, wayland };

    Backend backend = Backend::unavailable;
    std::uintptr_t handle = 0;
    std::uint32_t peerId = 0;
};

inline bool operator== (const NativeEmbeddedParent& a, const NativeEmbeddedParent& b) noexcept
{
    return a.backend == b.backend && a.handle == b.handle && a.peerId == b.peerId;
}

inline bool operator!= (const NativeEmbeddedParent& a, const NativeEmbeddedParent& b) noexcept
{
    return ! (a == b);
}

// Keeps a native child that failed from reopening on the parent it failed on. A
// close nobody asked for is a failure only while that parent is still alive; one
// that came from losing the parent, and any latch once the live parent is gone or
// replaced, lets the child open again.
class EmbeddedChildLatch
{
public:
    void opening (const NativeEmbeddedParent& parent) noexcept { on = parent; latched = false; }
    void openFailed() noexcept { latched = true; }
    void closed (bool requested, bool parentAlive) noexcept { latched = ! requested && parentAlive; }

    bool blocks (const NativeEmbeddedParent& live) noexcept
    {
        if (latched && live != on)
            latched = false;
        return latched;
    }

    bool isLatched() const noexcept { return latched; }
    const NativeEmbeddedParent& parent() const noexcept { return on; }

private:
    NativeEmbeddedParent on;
    bool latched = false;
};

// The host focuses every child it opens, which on macOS also makes the parent
// window key, and Pugl makes a macOS child its window's first responder as it
// realises it. A child its layout opens by itself opens inside one of these,
// which on macOS and Windows hands the keyboard back to the view that held it.
// Linux is left as it was, so the keeper does nothing there. Message thread only.
class KeyboardFocusKeeper final
{
public:
    explicit KeyboardFocusKeeper (std::uintptr_t nativeParent);
    ~KeyboardFocusKeeper();
    KeyboardFocusKeeper (const KeyboardFocusKeeper&) = delete;
    KeyboardFocusKeeper& operator= (const KeyboardFocusKeeper&) = delete;

private:
    void* parentWindow = nullptr;
    void* holder = nullptr;
};

// A child asked to close hands the keyboard it holds to its parent view first, so
// its teardown does not leave the window with no view to take the keys, and a
// keeper opening a sibling meanwhile does not hand the keyboard back to it. Linux
// is left as it was, so this does nothing there. Message thread only.
void releaseKeyboardFromChild (std::uintptr_t nativeChild, std::uintptr_t nativeParent);

// Whether the keyboard rests in a child, with no mouse button held. On Windows the
// shell's message loop gives it to a child whose press it takes off the queue, and
// only sometimes: a child that pumps its own messages often takes the press first.
// Cocoa and X11 pass a key the child has no use for on to the window around it, so
// this is false there. Message thread only.
bool keyboardRestsInChild (std::uintptr_t nativeChild);

// Puts a new child over its siblings. X11, Wayland and Cocoa stack it there by
// themselves, so this does nothing on them. Win32 links a new WS_CHILD below its
// siblings and the framework only ever positions it with SWP_NOZORDER, so a child
// opened over a panel would sit under it, invisible and missing its clicks. Message
// thread only.
void raiseChildOverSiblings (std::uintptr_t nativeChild);

// Whether the keyboard is in a native window inside the given one. A panel takes
// the keyboard for an open list, and the Windows peer counts only its own HWND as
// focused, so a page that closes its lists when its window loses the keyboard asks
// this too. The X11 peer already counts a descendant's focus and the macOS one a
// view in its key window, so this is false there. Message thread only.
bool keyboardFocusInNativeChild (std::uintptr_t nativeWindow);

#if defined (__linux__)
// Message-thread only. A Linux handle must belong to a live shell peer; its ID
// prevents a recycled surface address from becoming a different embed parent.
NativeEmbeddedParent describeEmbeddedParent (std::uintptr_t handle);
bool isEmbeddedParentAlive (const NativeEmbeddedParent& parent);

// Keeps the presses on an X11 child from the shell's window around it. The shell listens
// to every input device there, so it is sent a copy of each one, and a busy message
// thread reads that copy after the child has acted on its own: the press that picked
// from a list also lands on whatever the list had covered. Takes an X11 window ID, never
// a Wayland surface; no other window system delivers a press twice. Message thread only.
void keepPressesInChild (std::uintptr_t nativeChild);
#else
inline NativeEmbeddedParent describeEmbeddedParent (std::uintptr_t handle)
{
    return { handle != 0 ? NativeEmbeddedParent::Backend::platform
                         : NativeEmbeddedParent::Backend::unavailable, handle, 0 };
}

inline bool isEmbeddedParentAlive (const NativeEmbeddedParent& parent)
{
    return parent.handle != 0;
}

inline void keepPressesInChild (std::uintptr_t) {}
#endif
} // namespace duskstudio::platform
