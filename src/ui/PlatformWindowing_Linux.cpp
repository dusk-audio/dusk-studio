// Opt into JUCE's exposed-X11 surface so juce::XWindowSystem (and its
// shared ::Display* connection) is reachable. The define MUST appear
// before juce_gui_basics is included, which happens transitively via
// PlatformWindowing.h - so it sits at the very top of this file.
#define JUCE_GUI_BASICS_INCLUDE_XHEADERS 1

#include "LinuxPeerTeardown.h"
#include "NativeEmbeddedParent.h"
#include "PlatformWindowing.h"
#include "X11EditorTeardownError.h"
#include "imgui/SharedWaylandApplication.h"

#if DUSKSTUDIO_HAS_SHARED_WAYLAND
 #include <WaylandInput.hpp>
#endif

#include <X11/Xproto.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace duskstudio::platform
{
std::filesystem::path executableDirectory()
{
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink ("/proc/self/exe", ec);
    if (ec) return {};
    return exe.parent_path();
}

bool openPathInDefaultApp (const std::filesystem::path& path)
{
    // The grandchild has no other way to report a failed exec, and the caller
    // needs to tell "no handler" from "launched". CLOEXEC closes this pipe when
    // the exec takes, so an empty read is success and any bytes are the errno
    // that stopped it.
    int fds[2] {};
    if (::pipe2 (fds, O_CLOEXEC) != 0)
        return false;

    // Double fork so the viewer is reparented to init: the app never waits on
    // it, and a single fork would leave a zombie for the life of the session.
    const auto middle = ::fork();
    if (middle < 0)
    {
        ::close (fds[0]);
        ::close (fds[1]);
        return false;
    }

    if (middle == 0)
    {
        // Async-signal-safe calls only from here to the exec.
        ::close (fds[0]);
        const auto grandchild = ::fork();

        if (grandchild == 0)
        {
            ::setsid();
            ::execlp ("xdg-open", "xdg-open", path.c_str(), (char*) nullptr);
            const int failure = errno;
            (void) ::write (fds[1], &failure, sizeof (failure));
            ::_exit (127);
        }

        if (grandchild < 0)
        {
            const int failure = errno;
            (void) ::write (fds[1], &failure, sizeof (failure));
        }

        ::close (fds[1]);
        ::_exit (0);
    }

    // The grandchild owns the only remaining write end once this closes, so the
    // read below cannot block on our own copy.
    ::close (fds[1]);

    int status = 0;
    while (::waitpid (middle, &status, 0) < 0 && errno == EINTR)
        continue;

    int failure = 0;
    const auto reported = ::read (fds[0], &failure, sizeof (failure));
    ::close (fds[0]);

    return reported == 0;
}

#if DUSKSTUDIO_JUCE_HAS_WAYLAND
using juce::WaylandSymbols;
using juce::WaylandWindowSystem;
#endif

NativeEmbeddedParent describeEmbeddedParent (std::uintptr_t handle)
{
    if (handle == 0) return {};
    for (int i = 0; i < juce::ComponentPeer::getNumPeers(); ++i)
    {
        auto* const peer = juce::ComponentPeer::getPeer (i);
        if (reinterpret_cast<std::uintptr_t> (peer->getNativeHandle()) != handle)
            continue;
        NativeEmbeddedParent parent { NativeEmbeddedParent::Backend::platform,
                                      handle, peer->getUniqueID() };
       #if DUSKSTUDIO_JUCE_HAS_WAYLAND
        if (auto* const system = WaylandWindowSystem::getInstanceWithoutCreating())
            if (auto* const window = system->getWaylandWindowForPeer (peer))
            {
                if (reinterpret_cast<std::uintptr_t> (system->getSurfaceForWindow (window)) != handle)
                    return {};
                parent.backend = NativeEmbeddedParent::Backend::wayland;
            }
       #endif
        return parent;
    }
    return {};
}

bool isEmbeddedParentAlive (const NativeEmbeddedParent& parent)
{
    const auto current = describeEmbeddedParent (parent.handle);
    return current.backend != NativeEmbeddedParent::Backend::unavailable
        && current.backend == parent.backend && current.peerId == parent.peerId;
}

#if DUSKSTUDIO_HAS_SHARED_WAYLAND
namespace
{
WaylandWindowSystem* waylandHost (const NativeWaylandConnection& connection)
{
    auto* const host = WaylandWindowSystem::getInstanceWithoutCreating();
    return host != nullptr && host == connection.host && host->isWaylandAvailable()
        && host->getDisplay() == connection.display && host->getSeat() == connection.seat ? host : nullptr;
}
}

NativeWaylandConnection waylandConnectionForParent (const NativeEmbeddedParent& parent)
{
    if (parent.backend != NativeEmbeddedParent::Backend::wayland || ! isEmbeddedParentAlive (parent))
        return {};
    auto* const host = WaylandWindowSystem::getInstanceWithoutCreating();
    if (host == nullptr || ! host->isWaylandAvailable())
        return {};
    return { host, host->getDisplay(), host->getSeat() };
}

std::uint64_t attachWaylandInput (const NativeWaylandConnection& connection, const DGL::WaylandInput& input,
                                  std::shared_ptr<void> lifetime)
{
    if (auto* const host = waylandHost (connection))
        return host->attachInputForwarder ({ input.keyboard, input.pointer, input.data, input.consumed,
                                            input.hasKeyboardFocus, input.releaseFocus, input.reset,
                                            std::move (lifetime) });
    return 0;
}

void detachWaylandInput (const NativeWaylandConnection& connection, std::uint64_t registration)
{
    if (registration != 0)
        if (auto* const host = waylandHost (connection))
            host->detachInputForwarder (registration);
}

void forgetWaylandInputSurface (const NativeWaylandConnection& connection, std::uintptr_t surface)
{
    if (auto* const host = waylandHost (connection))
        host->forgetInputSurface (reinterpret_cast<wl_surface*> (surface));
}

bool commitWaylandParent (const NativeWaylandConnection& connection, const NativeEmbeddedParent& parent)
{
    auto* const host = waylandHost (connection);
    if (! (waylandConnectionForParent (parent) == connection) || host == nullptr)
        return false;
    auto* const symbols = WaylandSymbols::getInstance();
    if (! host->commitEmbeddedChildren (reinterpret_cast<wl_surface*> (parent.handle)))
        return false;
    int result;
    do { result = symbols->displayFlush (static_cast<wl_display*> (connection.display)); }
    while (result < 0 && errno == EINTR);
    return result >= 0 || errno == EAGAIN;
}

std::string readWaylandClipboard (const NativeWaylandConnection& connection)
{
    if (auto* const host = waylandHost (connection))
        return host->getTextFromClipboard().toStdString();
    return {};
}

bool writeWaylandClipboard (const NativeWaylandConnection& connection, const std::string& text)
{
    if (auto* const host = waylandHost (connection))
    {
        host->copyTextToClipboard (text);
        return true;
    }
    return false;
}
#endif

namespace
{
// JUCE owns a single ::Display* connection to the X server which we
// reuse here. Opening a fresh XOpenDisplay(nullptr) connection works
// but creates a parallel client-id whose user-time tracking is
// separate from JUCE's - some Mutter versions key focus-stealing
// prevention per connection, so a USER_TIME we set on a fresh
// connection isn't seen by Mutter's policy check against JUCE's
// connection. Reusing JUCE's display avoids that entire class of
// subtle, version-specific failure.
::Display* juceDisplay()
{
    auto* sys = juce::XWindowSystem::getInstanceWithoutCreating();
    return sys != nullptr ? sys->getDisplay() : nullptr;
}

static_assert (BadWindow == x11::kBadWindow);
static_assert (X_ChangeWindowAttributes == x11::kChangeWindowAttributes);
static_assert (X_ReparentWindow == x11::kReparentWindow);
static_assert (X_UnmapWindow == x11::kUnmapWindow);

struct EditorTeardownErrorTrap
{
    ::Display* display = nullptr;
    std::uint64_t editorWindowId = 0;
    ::XErrorHandler previous = nullptr;
};

std::atomic<EditorTeardownErrorTrap*> activeEditorTeardownTrap { nullptr };
std::atomic<int> editorTeardownHandlersInFlight { 0 };
// Xlib reads the handler pointer when it dispatches, so a handler can enter
// after a scope has unpublished its trap, or between the install and the
// publication. It must still reach the handler that was in place outside
// teardown rather than take the fatal path, so that one is kept for the
// process rather than only inside the trap.
std::atomic<::XErrorHandler> handlerBeforeEditorTeardown { nullptr };
std::mutex editorTeardownTrapMutex;

// Process lifetime, like the capture registry below: the handler is global and
// an error on another connection's thread can reach it after the teardown scope
// has gone, so what it reads cannot be that scope's own storage.
EditorTeardownErrorTrap& editorTeardownTrapStorage()
{
    static EditorTeardownErrorTrap storage;
    return storage;
}

int editorTeardownXErrorHandler (::Display* display, ::XErrorEvent* error)
{
    // Counted around every read of the trap, so a scope that has unpublished it
    // can wait for a handler that took the pointer first.
    struct InFlight
    {
        InFlight()  { editorTeardownHandlersInFlight.fetch_add (1, std::memory_order_acq_rel); }
        ~InFlight() { editorTeardownHandlersInFlight.fetch_sub (1, std::memory_order_acq_rel); }
    } counted;

    auto* trap = activeEditorTeardownTrap.load (std::memory_order_acquire);
    if (trap != nullptr && error != nullptr && display == trap->display
        && x11::shouldSuppressEditorTeardownError (
            error->error_code, error->request_code,
            static_cast<std::uint64_t> (error->resourceid), trap->editorWindowId))
    {
        std::fprintf (stderr,
                      "[Dusk Studio/X] ignored stale editor window 0x%lx "
                      "during teardown request %u\n",
                      static_cast<unsigned long> (error->resourceid),
                      static_cast<unsigned int> (error->request_code));
        std::fflush (stderr);
        return 0;
    }

    const auto previous = trap != nullptr
                            ? trap->previous
                            : handlerBeforeEditorTeardown.load (std::memory_order_acquire);
    if (previous != nullptr)
        return previous (display, error);

    if (trap == nullptr)
    {
        // Installed with nothing published: a scope is between its install and
        // its publication, or between unpublishing and restoring, and the outer
        // handler is not known yet. The error belongs to neither teardown nor a
        // handler this can reach, so it stops here rather than ending the
        // process on a window a few instructions wide.
        std::fprintf (stderr,
                      "[Dusk Studio/X] dropped an X error taken outside editor "
                      "teardown (error %u, request %u)\n",
                      error != nullptr ? static_cast<unsigned int> (error->error_code) : 0u,
                      error != nullptr ? static_cast<unsigned int> (error->request_code) : 0u);
        std::fflush (stderr);
        return 0;
    }

    // A null previous handler means Xlib's fatal default was active. Preserve
    // that contract rather than silently accepting an unrelated protocol bug.
    std::fprintf (stderr,
                  "[Dusk Studio/X] unexpected X error during editor teardown "
                  "(error %u, request %u, resource 0x%lx)\n",
                  error != nullptr ? static_cast<unsigned int> (error->error_code) : 0u,
                  error != nullptr ? static_cast<unsigned int> (error->request_code) : 0u,
                  error != nullptr ? static_cast<unsigned long> (error->resourceid) : 0ul);
    std::fflush (stderr);
    std::abort();
}

// Window captures read on connections of their own. The handler they rely on is
// installed once for the process and reads only this registry, which is never
// destroyed, so an error delivered on any thread cannot reach a capture's stack
// frame. The only Xlib call made under the mutex is the one-time
// XSetErrorHandler, which takes Xlib's global lock and nothing Xlib holds while
// it runs a handler, so a handler waiting on the mutex cannot deadlock it.
struct CaptureErrorRegistry
{
    std::mutex mutex;
    std::vector<std::pair<::Display*, bool>> failedByDisplay;
    ::XErrorHandler previous = nullptr;
    bool installed = false;
};

CaptureErrorRegistry& captureErrors()
{
    static auto* const registry = new CaptureErrorRegistry();
    return *registry;
}

int captureXErrorHandler (::Display* display, ::XErrorEvent* error)
{
    auto& registry = captureErrors();
    ::XErrorHandler previous = nullptr;
    {
        const std::lock_guard<std::mutex> lock (registry.mutex);
        for (auto& entry : registry.failedByDisplay)
        {
            if (entry.first == display)
            {
                entry.second = true;
                return 0;
            }
        }
        previous = registry.previous;
    }
    if (previous != nullptr)
        return previous (display, error);

    std::fprintf (stderr,
                  "[Dusk Studio/X] unexpected X error beside a window capture "
                  "(error %u, request %u)\n",
                  error != nullptr ? static_cast<unsigned int> (error->error_code) : 0u,
                  error != nullptr ? static_cast<unsigned int> (error->request_code) : 0u);
    std::fflush (stderr);
    std::abort();
}

// Registers one capture connection for its lifetime. The caller holds
// editorTeardownTrapMutex, so the one-time install cannot interleave with a
// teardown trap swapping the handler and then restoring over it.
class ScopedCaptureErrorTrap
{
public:
    explicit ScopedCaptureErrorTrap (::Display* captureDisplay) : display (captureDisplay)
    {
        auto& registry = captureErrors();
        const std::lock_guard<std::mutex> lock (registry.mutex);
        // Installed and published under the lock the handler takes, so an error
        // on another connection waits for the previous handler instead of
        // finding none and aborting.
        if (! registry.installed)
        {
            registry.previous = ::XSetErrorHandler (&captureXErrorHandler);
            registry.installed = true;
        }
        registry.failedByDisplay.emplace_back (display, false);
    }

    ~ScopedCaptureErrorTrap()
    {
        ::XSync (display, False);
        auto& registry = captureErrors();
        const std::lock_guard<std::mutex> lock (registry.mutex);
        auto& entries = registry.failedByDisplay;
        entries.erase (std::remove_if (entries.begin(), entries.end(),
                                       [this] (const auto& entry) { return entry.first == display; }),
                       entries.end());
    }

    ScopedCaptureErrorTrap (const ScopedCaptureErrorTrap&) = delete;
    ScopedCaptureErrorTrap& operator= (const ScopedCaptureErrorTrap&) = delete;

    // Delivers whatever the last request left queued, so a failure is seen here.
    bool ok()
    {
        ::XSync (display, False);
        auto& registry = captureErrors();
        const std::lock_guard<std::mutex> lock (registry.mutex);
        for (const auto& entry : registry.failedByDisplay)
            if (entry.first == display)
                return ! entry.second;
        return false;
    }

private:
    ::Display* const display;
};

// The handler is process-global, so an exception out of teardown() must not be
// able to leave the two mismatched. The trap is fully populated before
// publication and never mutated while published, so the handler only ever
// observes a complete one.
struct ScopedEditorTeardownTrap
{
    ScopedEditorTeardownTrap (::Display* display, std::uint64_t editorWindowId)
        : trap (editorTeardownTrapStorage())
    {
        trap.display = display;
        trap.editorWindowId = editorWindowId;
        const auto previous = ::XSetErrorHandler (&editorTeardownXErrorHandler);
        // Reachable before the trap is published, so an error delivered on
        // another connection in that gap delegates instead of aborting.
        handlerBeforeEditorTeardown.store (previous, std::memory_order_release);
        trap.previous = previous;
        activeEditorTeardownTrap.store (&trap, std::memory_order_release);
    }

    ~ScopedEditorTeardownTrap()
    {
        // Still under the narrowed policy: this is what delivers the errors
        // from whatever teardown() left queued after its own internal syncs.
        ::XSync (trap.display, False);
        ::XSetErrorHandler (trap.previous);
        activeEditorTeardownTrap.store (nullptr, std::memory_order_release);
        // Unpublished first, so no further handler can take the pointer, then
        // drained: whoever took it before that is still reading the trap, and
        // the next teardown rewrites the same storage. A handler that enters
        // after the unpublication finds no trap and delegates through
        // handlerBeforeEditorTeardown, which outlives every scope.
        while (editorTeardownHandlersInFlight.load (std::memory_order_acquire) != 0)
            std::this_thread::yield();
    }

    ScopedEditorTeardownTrap (const ScopedEditorTeardownTrap&) = delete;
    ScopedEditorTeardownTrap& operator= (const ScopedEditorTeardownTrap&) = delete;

    EditorTeardownErrorTrap& trap;
};

juce::ComponentPeer* pickSiblingFocusTargetPeer (juce::Component& departing)
{
    auto* departingPeer = departing.getPeer();
    if (departingPeer == nullptr) return nullptr;

    const int n = juce::TopLevelWindow::getNumTopLevelWindows();
    for (int i = 0; i < n; ++i)
    {
        auto* tlw = juce::TopLevelWindow::getTopLevelWindow (i);
        if (tlw == nullptr || ! tlw->isVisible()) continue;
        auto* peer = tlw->getPeer();
        if (peer == nullptr || peer == departingPeer) continue;
       #if DUSKSTUDIO_JUCE_HAS_WAYLAND
        // The caller hands this peer's native handle to Xlib as a Window ID,
        // which a real wl_surface peer would not survive.
        if (auto* sys = WaylandWindowSystem::getInstanceWithoutCreating())
            if (sys->getWaylandWindowForPeer (peer) != nullptr) continue;
       #endif
        return peer;
    }
    return nullptr;
}
} // namespace

bool hasUsableDisplay()
{
    return hasUsableWaylandDisplay() || hasUsableX11Display();
}

bool hasUsableWaylandDisplay()
{
   #if DUSKSTUDIO_HAS_SHARED_WAYLAND
    return WaylandWindowSystem::getInstance()->isWaylandAvailable();
   #else
    return false;
   #endif
}

bool hasUsableX11Display()
{
    // JUCE's XWindowSystem is lazy and not yet created at preflight time,
    // so we can't reuse its ::Display*; open a throwaway connection.
    // XOpenDisplay(nullptr) reads $DISPLAY itself and returns null when no
    // X server / XWayland is reachable - the "pure Wayland, no XWayland"
    // case that otherwise crashes deep in JUCE window creation.
    if (::Display* d = ::XOpenDisplay (nullptr))
    {
        ::XCloseDisplay (d);
        return true;
    }
    return false;
}

double nativeViewBackingScale (void*) { return 1.0; }

KeyboardFocusKeeper::KeyboardFocusKeeper (std::uintptr_t) {}
KeyboardFocusKeeper::~KeyboardFocusKeeper() = default;
void releaseKeyboardFromChild (std::uintptr_t, std::uintptr_t) {}
bool keyboardRestsInChild (std::uintptr_t) { return false; }
void raiseChildOverSiblings (std::uintptr_t) {}
bool keyboardFocusInNativeChild (std::uintptr_t) { return false; }

bool sendEscapeThroughDisplayServer (std::uintptr_t nativeWindow)
{
    if (nativeWindow == 0)
        return false;
    auto* display = ::XOpenDisplay (nullptr);
    if (display == nullptr)
        return false;

    bool sent = false;
    {
        const std::lock_guard<std::mutex> lock (editorTeardownTrapMutex);
        ScopedCaptureErrorTrap errors (display);
        ::XKeyEvent key {};
        key.display = display;
        key.window = (::Window) nativeWindow;
        key.root = DefaultRootWindow (display);
        key.time = CurrentTime;
        key.same_screen = True;
        key.keycode = ::XKeysymToKeycode (display, XK_Escape);
        if (key.keycode != 0)
        {
            // Xlib's KeyPress, whose macro the framework's X headers undefine.
            constexpr int keyPressEvent = 2;
            key.type = keyPressEvent;
            sent = ::XSendEvent (display, key.window, True, KeyPressMask,
                                 reinterpret_cast<::XEvent*> (&key)) != 0;
            key.type = KeyRelease;
            sent = sent && ::XSendEvent (display, key.window, True, KeyReleaseMask,
                                         reinterpret_cast<::XEvent*> (&key)) != 0;
            sent = sent && errors.ok();
        }
    }
    ::XCloseDisplay (display);
    return sent;
}

bool focusParentUnderPointerThroughDisplayServer (std::uintptr_t nativeChild)
{
    if (nativeChild == 0)
        return false;
    auto* display = ::XOpenDisplay (nullptr);
    if (display == nullptr)
        return false;

    bool sent = false;
    {
        const std::lock_guard<std::mutex> lock (editorTeardownTrapMutex);
        ScopedCaptureErrorTrap errors (display);
        ::Window root = 0, parent = 0, *children = nullptr;
        unsigned int count = 0;
        if (::XQueryTree (display, (::Window) nativeChild, &root, &parent, &children, &count) != 0
            && parent != 0 && parent != root)
        {
            ::XSetInputFocus (display, parent, RevertToParent, CurrentTime);
            ::XFocusChangeEvent focus {};
            focus.type = FocusIn;
            focus.display = display;
            focus.window = (::Window) nativeChild;
            focus.mode = NotifyNormal;
            focus.detail = NotifyPointer;
            sent = ::XSendEvent (display, focus.window, False, NoEventMask,
                                 reinterpret_cast<::XEvent*> (&focus)) != 0;
            sent = sent && errors.ok();
        }
        if (children != nullptr)
            ::XFree (children);
    }
    ::XCloseDisplay (display);
    return sent;
}

bool sendPointerThroughDisplayServer (std::uintptr_t nativeWindow, int x, int y, int button, bool held)
{
    if (nativeWindow == 0)
        return false;
    auto* display = ::XOpenDisplay (nullptr);
    if (display == nullptr)
        return false;

    bool sent = false;
    {
        const std::lock_guard<std::mutex> lock (editorTeardownTrapMutex);
        ScopedCaptureErrorTrap errors (display);
        const auto window = (::Window) nativeWindow;
        const auto root = DefaultRootWindow (display);
        ::Window child = 0;
        int rootX = x, rootY = y;
        ::XTranslateCoordinates (display, window, root, x, y, &rootX, &rootY, &child);

        ::XMotionEvent motion {};
        motion.type = MotionNotify;
        motion.display = display;
        motion.window = window;
        motion.root = root;
        motion.time = CurrentTime;
        motion.x = x;
        motion.y = y;
        motion.x_root = rootX;
        motion.y_root = rootY;
        motion.state = held ? (unsigned) Button1Mask : 0u;
        motion.same_screen = True;
        sent = ::XSendEvent (display, window, True,
                             held ? (PointerMotionMask | ButtonMotionMask | Button1MotionMask) : PointerMotionMask,
                             reinterpret_cast<::XEvent*> (&motion)) != 0;
        if (sent && button != 0)
        {
            ::XButtonEvent edge {};
            edge.type = button > 0 ? ButtonPress : ButtonRelease;
            edge.display = display;
            edge.window = window;
            edge.root = root;
            edge.time = CurrentTime;
            edge.x = x;
            edge.y = y;
            edge.x_root = rootX;
            edge.y_root = rootY;
            edge.state = button > 0 ? 0u : (unsigned) Button1Mask;
            edge.button = Button1;
            edge.same_screen = True;
            sent = ::XSendEvent (display, window, True, button > 0 ? ButtonPressMask : ButtonReleaseMask,
                                 reinterpret_cast<::XEvent*> (&edge)) != 0;
        }
        sent = sent && errors.ok();
    }
    ::XCloseDisplay (display);
    return sent;
}

bool captureNativeWindowToPpm (std::uintptr_t nativeWindow, const std::string& path)
{
    if (nativeWindow == 0)
        return false;
    auto* display = ::XOpenDisplay (nullptr);
    if (display == nullptr)
        return false;

    ::XImage* image = nullptr;
    {
        const std::lock_guard<std::mutex> lock (editorTeardownTrapMutex);
        ScopedCaptureErrorTrap errors (display);
        ::XWindowAttributes attributes {};
        if (::XGetWindowAttributes (display, (::Window) nativeWindow, &attributes) != 0
            && errors.ok() && attributes.map_state == IsViewable
            && attributes.width > 0 && attributes.height > 0)
        {
            image = ::XGetImage (display, (::Window) nativeWindow, 0, 0,
                                 (unsigned) attributes.width, (unsigned) attributes.height,
                                 AllPlanes, ZPixmap);
            if (image != nullptr && ! errors.ok())
            {
                XDestroyImage (image);
                image = nullptr;
            }
        }
    }

    bool written = false;
    if (image != nullptr)
    {
        const auto channel = [] (unsigned long pixel, unsigned long mask)
        {
            if (mask == 0)
                return (unsigned char) 0;
            int shift = 0;
            while (((mask >> shift) & 1ul) == 0)
                ++shift;
            return (unsigned char) (((pixel & mask) >> shift) * 255ul / (mask >> shift));
        };

        if (auto* file = std::fopen (path.c_str(), "wb"))
        {
            bool ok = std::fprintf (file, "P6\n%d %d\n255\n", image->width, image->height) > 0;
            for (int y = 0; ok && y < image->height; ++y)
                for (int x = 0; ok && x < image->width; ++x)
                {
                    const auto pixel = XGetPixel (image, x, y);
                    const unsigned char rgb[3] { channel (pixel, image->red_mask),
                                                 channel (pixel, image->green_mask),
                                                 channel (pixel, image->blue_mask) };
                    ok = std::fwrite (rgb, 1, 3, file) == 3;
                }
            written = (std::fclose (file) == 0) && ok;
        }
        XDestroyImage (image);
    }
    ::XCloseDisplay (display);
    return written;
}

std::function<std::optional<bool>()> captureX11MoveResize (std::uintptr_t nativeWindow)
{
    if (nativeWindow == 0)
        return {};
    auto* connection = ::XOpenDisplay (nullptr);
    if (connection == nullptr)
        return {};
    auto display = std::shared_ptr<::Display> (connection, ::XCloseDisplay);
    const auto window = static_cast<::Window> (nativeWindow);
    ::XWindowAttributes attributes {};
    {
        const std::lock_guard<std::mutex> lock (editorTeardownTrapMutex);
        ScopedCaptureErrorTrap errors (connection);
        if (::XGetWindowAttributes (connection, window, &attributes) == 0 || attributes.map_state != IsViewable)
            return {};
        ::XSelectInput (connection, window, StructureNotifyMask);
        if (! errors.ok())
            return {};
    }

    return [display = std::move (display), window,
            previous = std::array { attributes.x, attributes.y, attributes.width, attributes.height },
            result = std::optional<bool> {}]() mutable
    {
        ::XEvent event {};
        while (::XCheckTypedWindowEvent (display.get(), window, ConfigureNotify, &event))
        {
            const auto& bounds = event.xconfigure;
            const std::array next { bounds.x, bounds.y, bounds.width, bounds.height };
            if (next == previous) continue;
            const bool moved = next[0] != previous[0] || next[1] != previous[1];
            const bool resized = next[2] != previous[2] || next[3] != previous[3];
            result = ! result.has_value() && moved && resized;
            previous = next;
        }
        return result;
    };
}

std::optional<std::uintptr_t> topmostSiblingAtCentre (std::uintptr_t nativeChild)
{
    if (nativeChild == 0)
        return std::uintptr_t {};
    auto* display = ::XOpenDisplay (nullptr);
    if (display == nullptr)
        return std::uintptr_t {};

    std::uintptr_t topmost = 0;
    {
        const std::lock_guard<std::mutex> lock (editorTeardownTrapMutex);
        ScopedCaptureErrorTrap errors (display);
        ::Window root = 0, parent = 0, grandparent = 0;
        ::Window* children = nullptr;
        unsigned int count = 0;
        ::XWindowAttributes child {};
        if (::XGetWindowAttributes (display, (::Window) nativeChild, &child) != 0
            && ::XQueryTree (display, (::Window) nativeChild, &root, &parent, &children, &count) != 0
            && errors.ok() && parent != 0)
        {
            if (children != nullptr)
                ::XFree (children);
            children = nullptr;
            // Attribute positions are the outer corner, border included.
            const int x = child.x + child.border_width + child.width / 2;
            const int y = child.y + child.border_width + child.height / 2;
            // XQueryTree lists the children bottom to top.
            if (::XQueryTree (display, parent, &root, &grandparent, &children, &count) != 0)
            {
                for (unsigned int i = count; i-- > 0 && topmost == 0;)
                {
                    ::XWindowAttributes sibling {};
                    if (::XGetWindowAttributes (display, children[i], &sibling) == 0
                        || sibling.map_state != IsViewable)
                        continue;
                    const int edge = 2 * sibling.border_width;
                    if (x >= sibling.x && x < sibling.x + sibling.width + edge
                        && y >= sibling.y && y < sibling.y + sibling.height + edge)
                        topmost = (std::uintptr_t) children[i];
                }
                if (children != nullptr)
                    ::XFree (children);
            }
            if (! errors.ok())
                topmost = 0;
        }
    }
    ::XCloseDisplay (display);
    return topmost;
}

void runX11EditorTeardown (std::uint64_t editorWindowId,
                           const std::function<void()>& teardown)
{
    if (! teardown)
        return;

    auto* display = juceDisplay();
    if (display == nullptr || editorWindowId == 0)
    {
        teardown();
        return;
    }

    const std::lock_guard<std::mutex> lock (editorTeardownTrapMutex);

    // Deliver every older error to the normal handler before narrowing the
    // policy.
    ::XSync (display, False);

    const ScopedEditorTeardownTrap trapScope (display, editorWindowId);
    teardown();
}

void keepPressesInChild (std::uintptr_t nativeChild)
{
    if (nativeChild == 0)
        return;
    auto* display = ::XOpenDisplay (nullptr);
    if (display == nullptr)
        return;

    {
        const std::lock_guard<std::mutex> lock (editorTeardownTrapMutex);
        const ScopedCaptureErrorTrap errors (display);
        ::XSetWindowAttributes attributes {};
        attributes.do_not_propagate_mask = ButtonPressMask | ButtonReleaseMask;
        ::XChangeWindowAttributes (display, (::Window) nativeChild, CWDontPropagate, &attributes);
    }
    ::XCloseDisplay (display);
}

bool x11WindowIsInside (std::uint64_t window, std::uint64_t ancestor)
{
    if (window == 0 || ancestor == 0 || window == ancestor)
        return false;
    if (auto* framework = juceDisplay())
        ::XSync (framework, False);
    auto* display = ::XOpenDisplay (nullptr);
    if (display == nullptr)
        return false;

    bool inside = false;
    {
        const std::lock_guard<std::mutex> lock (editorTeardownTrapMutex);
        ScopedCaptureErrorTrap errors (display);
        auto current = (::Window) window;
        for (int depth = 0; depth < 64 && ! inside; ++depth)
        {
            ::Window root = 0, parent = 0;
            ::Window* children = nullptr;
            unsigned int count = 0;
            if (::XQueryTree (display, current, &root, &parent, &children, &count) == 0)
                break;
            if (children != nullptr)
                ::XFree (children);
            if (parent == 0)
                break;
            inside = parent == (::Window) ancestor;
            if (parent == root)
                break;
            current = parent;
        }
        if (! errors.ok())
            inside = false;
    }
    ::XCloseDisplay (display);
    return inside;
}

void setNativeCursorVisibleOnPeer (juce::ComponentPeer& peer, bool visible)
{
    if (describeEmbeddedParent (reinterpret_cast<std::uintptr_t> (peer.getNativeHandle())).backend
            != NativeEmbeddedParent::Backend::platform)
        return;
    auto* d = juceDisplay();
    if (d == nullptr) return;
    const auto win = (::Window) (uintptr_t) peer.getNativeHandle();
    if (win == 0) return;

    // Cache one invisible 1x1 pixmap cursor for the process - JUCE's
    // setMouseCursor(NoCursor) and image-cursor paths both go through
    // routes that get dropped on this hybrid X11/Wayland setup, so we
    // do XDefineCursor directly here. XUndefineCursor restores the
    // parent window's cursor (the WM's default arrow).
    static ::Cursor invisible = 0;
    if (invisible == 0)
    {
        // Explicitly-zeroed 1x1 depth-1 bitmap: XCreatePixmap leaves contents
        // undefined, and a non-zero mask bit would render a stray cursor
        // pixel instead of nothing. An all-zero mask draws no pixels.
        static const char zeroBit = 0;
        ::Pixmap blank = ::XCreateBitmapFromData (d, win, &zeroBit, 1, 1);
        if (blank == 0) return;   // allocation failed - skip the override rather than feed a null pixmap
        ::XColor xc{};
        invisible = ::XCreatePixmapCursor (d, blank, blank, &xc, &xc, 0, 0);
        ::XFreePixmap (d, blank);
    }

    // If the cursor never got created (pixmap failure above), leave the native
    // cursor alone instead of defining None.
    if (invisible == 0) return;

    if (visible) ::XUndefineCursor (d, win);
    else         ::XDefineCursor   (d, win, invisible);
    ::XFlush (d);
}

bool bringWindowToFront (juce::ComponentPeer& peer, const std::string& activationToken)
{
    const auto parent = describeEmbeddedParent (reinterpret_cast<std::uintptr_t> (peer.getNativeHandle()));
    if (parent.backend == NativeEmbeddedParent::Backend::wayland)
    {
       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        if (activationToken.empty()) return true;
        auto* const host = WaylandWindowSystem::getInstanceWithoutCreating();
        auto* const surface = reinterpret_cast<wl_surface*> (parent.handle);
        if (! host->isSurfaceMapped (surface)) return false;
        try
        {
            if (auto app = imgui::SharedWaylandApplication::acquire (parent))
                if (app->activateParent (parent, activationToken))
                    return true;
        }
        catch (const std::exception& error)
        {
            std::fprintf (stderr, "Dusk Studio: Wayland activation failed: %s\n", error.what());
            return true;
        }
        std::fputs ("Dusk Studio: Wayland activation is unavailable.\n", stderr);
       #endif
        return true;
    }

    auto* d = juceDisplay();
    if (d == nullptr || parent.backend == NativeEmbeddedParent::Backend::unavailable) return true;

    const auto win = (::Window) (uintptr_t) peer.getNativeHandle();
    const auto userTimeAtom    = ::XInternAtom (d, "_NET_WM_USER_TIME",   False);
    const auto changeStateAtom = ::XInternAtom (d, "WM_CHANGE_STATE",     False);
    const auto activeWinAtom   = ::XInternAtom (d, "_NET_ACTIVE_WINDOW",  False);

    // Max-int timestamp so user_time >= every prior user-input
    // timestamp the WM has on file. Mutter's focus-stealing-prevention
    // policy compares timestamps; a higher value reads as "this is
    // the most recent user gesture", which the policy honours.
    unsigned long t = 0x7FFFFFFFUL;
    ::XChangeProperty (d, win, userTimeAtom, XA_CARDINAL, 32,
                        PropModeReplace,
                        reinterpret_cast<unsigned char*> (&t), 1);

    // ICCCM "deminimise" request - the only standard way to ask the WM
    // to take a window out of the Iconic state from the client side.
    ::XEvent demin {};
    demin.xclient.type         = ClientMessage;
    demin.xclient.window       = win;
    demin.xclient.message_type = changeStateAtom;
    demin.xclient.format       = 32;
    demin.xclient.data.l[0]    = 1;  // NormalState
    ::XSendEvent (d, DefaultRootWindow (d), False,
                   SubstructureRedirectMask | SubstructureNotifyMask,
                   &demin);

    // EWMH activate. data.l[0] = 2 = "source: pager / taskbar" -
    // higher trust level than a regular client request, so Mutter
    // honours it even on its strictest focus policy.
    ::XEvent act {};
    act.xclient.type         = ClientMessage;
    act.xclient.window       = win;
    act.xclient.message_type = activeWinAtom;
    act.xclient.format       = 32;
    act.xclient.data.l[0]    = 2;
    act.xclient.data.l[1]    = (long) t;
    ::XSendEvent (d, DefaultRootWindow (d), False,
                   SubstructureRedirectMask | SubstructureNotifyMask,
                   &act);

    // EWMH activate marks the window as the X focus target, but Mutter's XWayland
    // bridge doesn't actually route keyboard input to it until the user clicks -
    // so every widget needs two clicks (first focuses, second hits). Force input
    // focus directly. Guard on viewability: XSetInputFocus on an unmapped window
    // is a BadMatch.
    ::XWindowAttributes attrs {};
    if (::XGetWindowAttributes (d, win, &attrs) != 0 && attrs.map_state == IsViewable)
        ::XSetInputFocus (d, win, RevertToParent, CurrentTime);

    ::XFlush (d);
    return true;
}

void flushWindowOperations()
{
    if (auto* d = juceDisplay())
        ::XSync (d, False);
}

void prepareNativePeerForChildAttach (juce::ComponentPeer&)
{
    // Currently no Linux-specific prep needed beyond what JUCE does
    // internally - left as a hook for the XEmbed-timing fix in
    // ChannelStripComponent::PluginEditorWindow if we want to
    // consolidate it here later.
}

void prepareForTopLevelDestruction (juce::Component& topLevel)
{
    juce::Component::unfocusAllComponents();
    topLevel.giveAwayKeyboardFocus();

    auto teardown = LinuxPeerTeardown::x11;
   #if DUSKSTUDIO_JUCE_HAS_WAYLAND
    if (auto* sys = WaylandWindowSystem::getInstanceWithoutCreating())
        teardown = linuxPeerTeardownForMapping (
            sys->getWaylandWindowForPeer (topLevel.getPeer()) != nullptr);
   #endif

    if (teardown == LinuxPeerTeardown::wayland)
    {
        // A real Wayland peer has a wl_surface native handle, not an X11
        // Window ID. Yield to the compositor without passing that handle to
        // Xlib. The peer query above deliberately ignores WAYLAND_DISPLAY:
        // forced-XWayland peers on a Wayland desktop must use the X11 path.
        requestFocusOnMainWaylandSurface();
        std::fputs ("[Dusk Studio/Wayland] focus roundtrip\n", stderr);
        std::fflush (stderr);
        return;
    }

    auto* d = juceDisplay();

    // X11-peer path, both on Xorg and when forced through XWayland. EWMH
    // _NET_ACTIVE_WINDOW on a sibling is the only path mutter actually
    // honours for X11 focus_window retargeting; when no sibling exists,
    // fall back to XIconify which routes through the WM_CHANGE_STATE handler.
    if (auto* sibling = pickSiblingFocusTargetPeer (topLevel))
    {
        bringWindowToFront (*sibling);
        std::fprintf (stderr, "[Dusk Studio/X] focus -> sibling peer (EWMH)\n");
    }
    else if (d != nullptr)
    {
        if (auto* peer = topLevel.getPeer())
        {
            const auto win = (::Window) (uintptr_t) peer->getNativeHandle();
            ::XIconifyWindow (d, win, DefaultScreen (d));
            std::fprintf (stderr, "[Dusk Studio/X] focus -> iconify (no sibling)\n");
        }
        else
        {
            std::fprintf (stderr, "[Dusk Studio/X] focus -> none (no peer)\n");
        }
    }
    else
    {
        std::fprintf (stderr, "[Dusk Studio/X] focus -> none (no display)\n");
    }
    std::fflush (stderr);

    if (d != nullptr)
        ::XSync (d, False);

    flushWindowOperations();
}

void clearXInputFocus()
{
    if (auto* d = juceDisplay())
    {
        ::XSetInputFocus (d, None, RevertToNone, CurrentTime);
        ::XSync (d, False);
    }
}

void reclaimKeyboardFromChildren (std::uintptr_t peerWindow)
{
    const auto parent = describeEmbeddedParent (peerWindow);
    if (parent.backend == NativeEmbeddedParent::Backend::wayland)
    {
       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        imgui::SharedWaylandApplication::releaseKeyboard (parent);
       #endif
        return;
    }
    if (parent.backend != NativeEmbeddedParent::Backend::platform)
        return;
    auto* d = juceDisplay();
    if (d == nullptr) return;
    ::Window focused = 0;
    int revert = 0;
    ::XGetInputFocus (d, &focused, &revert);
    if (focused == None || focused == PointerRoot || ! x11WindowIsInside (focused, peerWindow))
        return;
    ::XSetInputFocus (d, (::Window) peerWindow, RevertToParent, CurrentTime);
    ::XFlush (d);
}

// These helpers touch the plugdata-team JUCE-wayland fork's
// WaylandWindowSystem / WaylandSymbols. Upstream JUCE has no such
// types. DUSKSTUDIO_JUCE_HAS_WAYLAND is set by CMake when the fork is in
// use; absent that, these are stubs (CI builds + non-Wayland deploys
// don't need the X11/Wayland peer-creation latch or the focus
// roundtrip).
void withX11PeerCreation (const std::function<void()>& create)
{
   #if DUSKSTUDIO_JUCE_HAS_WAYLAND
    struct Restore
    {
        bool previous;
        ~Restore() { WaylandWindowSystem::setSkipForPeerCreation (previous); }
    };
    const Restore restore { WaylandWindowSystem::shouldSkipForPeerCreation() };
    WaylandWindowSystem::setSkipForPeerCreation (true);
   #endif
    create();
}

void preferX11ForNextNativeWindow()
{
   #if DUSKSTUDIO_JUCE_HAS_WAYLAND
    WaylandWindowSystem::setSkipForPeerCreation (true);
   #endif
}

void clearPreferX11ForNativeWindow()
{
    // X11 fallback and standalone editor tests keep their process backend.
    // Foreign editors in a Wayland session use withX11PeerCreation instead.
}

void requestFocusOnMainWaylandSurface()
{
   #if DUSKSTUDIO_JUCE_HAS_WAYLAND
    // The plumbed-in JUCE-wayland fork doesn't expose xdg-activation-v1
    // (no protocol XML codegen, no registry binding, no public API);
    // adding it cleanly is a separate fork-side change. Until then we
    // yield by roundtripping the Wayland connection - the compositor
    // responds only after its main loop has dispatched its queue,
    // which on a Wayland session includes processing any X11 unmaps
    // that arrived from XWayland. Mutter's focus_window for the
    // doomed X11 toplevel is therefore retargeted off it before this
    // call returns. Pair with a callAsync at the call site so the
    // subsequent X11 destroy lands an additional message-loop tick
    // later, providing extra slack for any compositor work that
    // didn't make it into the same dispatch round.
    auto* sys = WaylandWindowSystem::getInstanceWithoutCreating();
    if (sys == nullptr) return;
    auto* display = sys->getDisplay();
    if (display == nullptr) return;
    WaylandSymbols::getInstance()->displayRoundtrip (display);
   #endif
}

std::unique_ptr<juce::Component> createForeignNativeWindowEmbed (std::uint64_t)
{
    // Linux uses juce::XEmbedComponent directly in ChannelStripComponent;
    // no generic-wrapper path needed here.
    return nullptr;
}
} // namespace duskstudio::platform
