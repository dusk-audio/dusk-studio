#if defined (__linux__)
# include <GL/glx.h>
#endif

#include "DuskImGuiHost.h"
#include "FirstFrameProbe.h"
#include "DuskImGuiScale.h"
#include "../../foundation/MessageThread.h"
#include "PumpPacing.h"
#include "../NativeEmbeddedParent.h"
#include "SharedWaylandApplication.h"

#if defined (_WIN32)
# ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
# endif
# ifndef NOMINMAX
#  define NOMINMAX
# endif
# include <windows.h>
#endif

#include <OpenGL.hpp>

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace duskstudio::imgui
{
namespace
{
const char* glString (unsigned int name)
{
    const auto* const value = reinterpret_cast<const char*> (glGetString (name));
    return value != nullptr ? value : "(null)";
}

#if defined (__linux__)
void moveResizeX11Child (::Display* display, ::Window parent, ::Window child,
                        const DuskImGuiHost::Geometry& geometry)
{
    ::XWindowAttributes parentAttributes {};
    const bool repaintExposedArea = geometry.x11ExposedBackgroundArgb != 0
        && ::XGetWindowAttributes (display, parent, &parentAttributes)
        && (parentAttributes.depth == 24 || parentAttributes.depth == 32)
        && parentAttributes.visual->red_mask == 0xff0000
        && parentAttributes.visual->green_mask == 0xff00
        && parentAttributes.visual->blue_mask == 0xff;
    ::XSetWindowAttributes attributes {};
    if (repaintExposedArea)
    {
        // Keep the upper part of the shrinking child until it redraws. The shell
        // has no X11 background, so the exposed area would keep a second copy.
        attributes.bit_gravity = NorthWestGravity;
        ::XChangeWindowAttributes (display, child, CWBitGravity, &attributes);
        const auto pixel = parentAttributes.depth == 32 ? geometry.x11ExposedBackgroundArgb
                                                       : geometry.x11ExposedBackgroundArgb & 0xffffff;
        ::XSetWindowBackground (display, parent, pixel);
    }

    ::XMoveResizeWindow (display, child, geometry.x, geometry.y, geometry.width, geometry.height);
    if (repaintExposedArea)
    {
        attributes.bit_gravity = ForgetGravity;
        ::XChangeWindowAttributes (display, child, CWBitGravity, &attributes);
        ::XSetWindowBackgroundPixmap (display, parent, None);
    }
    ::XFlush (display);
}
#endif
} // namespace

struct DuskImGuiHost::Impl final : private dusk::Timer
{
    static constexpr int kPumpIntervalMs = 16;

    class EmbeddedApplication final : public DGL::Application
    {
    public:
        explicit EmbeddedApplication (const std::string& className)
            : DGL::Application (false, kTypeAuto,
               #if defined (__linux__)
                                kWindowSystemX11)
               #else
                                kWindowSystemAuto)
               #endif
        {
            setClassName (className.c_str());
        }
    };

    class ChildWindow final : public DGL::Window
    {
    public:
        using DGL::Window::Window;
        bool hasKeyboard() const noexcept { return focused; }

    protected:
        void onFocus (bool focus, DGL::CrossingMode) override { focused = focus; }

    private:
        bool focused = false;
    };

    Impl (DuskImGuiHost& ownerRef, Identity id, std::filesystem::path marker)
        : owner (ownerRef), identity (std::move (id)),
          probe (std::move (marker))
    {
    }

    ~Impl() override
    {
        stopTimer();
        auto& onTop = keptOnTop();
        onTop.erase (std::remove (onTop.begin(), onTop.end(), this), onTop.end());
        // The host is a member of the view whose state these callbacks reach into,
        // so anything declared after it has already been destroyed by the time this
        // runs. Drop them before the teardown below, which would otherwise call
        // widgetReleased on a half-destroyed view. Neither callback means anything
        // to an object that is going away: one clears pointers into the atlas being
        // released, the other reports a close nobody is left to hear.
        callbacks = {};
        destroyEmbeddedWindow();
    }

    bool open (platform::NativeEmbeddedParent parent, Geometry geometry)
    {
        lastFailure.clear();
        stopTimer();
        destroyEmbeddedWindow();
        probe.disarm();
       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        sharedApplication.reset();
       #endif
        closeRequested = false;
        closeWasPumped = false;
        if (! platform::isEmbeddedParentAlive (parent)
           #if ! DUSKSTUDIO_HAS_SHARED_WAYLAND
            || parent.backend == platform::NativeEmbeddedParent::Backend::wayland
           #endif
            || geometry.width < 2 || geometry.height < 2)
            return false;

       #if defined (DUSKSTUDIO_USE_WINDOWS_SOFTWARE_OPENGL)
        if (probe.clearLegacyPreviousFailure())
            owner.log ("discarded a first-frame marker written before the packaged renderer fix");
       #endif
        if (const auto failed = probe.previousFailure(); ! failed.empty())
        {
            const auto marker = probe.path().u8string();
            owner.log ("a previous run ended while the window was drawing its "
                       "first frame on %s; unavailable. Delete %s to try again",
                       failed.c_str(), marker.c_str());
            lastFailure = identity.displayName
                        + " off: a previous run ended while it drew its first frame on "
                        + failed + ". Delete " + marker + " to try again.";
            return false;
        }
        firstFrameConfirmed = false;

        try
        {
            std::optional<platform::KeyboardFocusKeeper> keepKeyboard;
            if (! takesKeyboardOnOpen)
                keepKeyboard.emplace (parent.handle);
            DGL::Application* windowApplication = nullptr;
           #if DUSKSTUDIO_HAS_SHARED_WAYLAND
            if (parent.backend == platform::NativeEmbeddedParent::Backend::wayland)
            {
                app.reset();
                sharedApplication = SharedWaylandApplication::acquire (parent);
                if (sharedApplication == nullptr)
                    throw std::runtime_error ("the native parent connection is unavailable");
                windowApplication = &sharedApplication->application();
            }
            else
           #endif
            {
                if (app == nullptr)
                    app = std::make_unique<EmbeddedApplication> (identity.className);
                windowApplication = app.get();
            }
            embeddedParent = parent;
            window = std::make_unique<ChildWindow> (
                *windowApplication, parent.handle, geometry.width, geometry.height, geometry.scaleFactor, false);
            // A display without a usable GL configuration leaves Pugl with an
            // unrealised view: no native handle, and a size hint that never took.
            if (window->getNativeWindowHandle() == 0
                || window->getWidth() < 2 || window->getHeight() < 2)
            {
                destroyEmbeddedWindow();
                return false;
            }

            bool placed = false;
           #if DUSKSTUDIO_HAS_SHARED_WAYLAND
            if (sharedApplication != nullptr)
                placed = window->setEmbeddedSurfaceGeometry (geometry.x, geometry.y, geometry.width,
                                                             geometry.height, geometry.scaleFactor)
                      && sharedApplication->commitParent (parent);
            else
           #endif
                placed = window->setEmbeddedOffset (geometry.x, geometry.y);
            if (! placed)
            {
                destroyEmbeddedWindow();
                return false;
            }

            std::string renderer;
            std::string refusal;
            {
                DGL::Window::ScopedGraphicsContext context (*window);
               #if defined (__linux__)
                if (parent.backend == platform::NativeEmbeddedParent::Backend::platform
                    && ::glXGetCurrentDrawable() == window->getNativeWindowHandle())
                    x11Display = ::glXGetCurrentDisplay();
               #endif
                logGraphicsIdentity();
                renderer = glString (GL_RENDERER);
                if (callbacks.checkGraphics)
                    refusal = callbacks.checkGraphics (glString (GL_VERSION), renderer.c_str());
                if (refusal.empty() && callbacks.createWidget)
                {
                    widget = callbacks.createWidget (*window);
                    if (widget != nullptr)
                        // DGL sizes a top-level widget from a resize event. Window creation
                        // and resize are one synchronous operation on macOS, so that event
                        // has already been delivered by the time this widget exists and it
                        // would keep a 0x0 size forever, laying the view out into nothing.
                        // Apply the window's size the way DGL's own resize path does;
                        // TopLevelWidget::setSize only forwards to the window, which is
                        // already this size and so emits no event.
                        static_cast<DGL::Widget*> (widget.get())
                            ->setSize (window->getWidth(), window->getHeight());
                }
            }

            if (! refusal.empty() || widget == nullptr)
            {
                lastFailure = std::move (refusal);
                destroyEmbeddedWindow();
                return false;
            }

           #if defined (__APPLE__)
            // The child is sized in backing pixels, and the framework converts
            // that to points against the main screen's backing scale while it
            // realises the view - before the view is attached to the parent, so
            // on a mixed-scale setup the menu-bar display's scale is used for a
            // window living on a different one. Re-applying the same size now
            // that the view has a parent converts it against the right screen.
            window->setSize (geometry.width, geometry.height);
           #endif

            if (parent.backend == platform::NativeEmbeddedParent::Backend::platform)
                platform::keepPressesInChild (window->getNativeWindowHandle());
            placeInStack();
            if (! shown)
                showChild (false);
            else if (takesKeyboardOnOpen)
                window->focus();
            appliedScaleFactor = window->getScaleFactor();
            probe.arm (renderer);
           #if DUSKSTUDIO_HAS_SHARED_WAYLAND
            if (sharedApplication != nullptr)
                sharedRegistration = sharedApplication->registerClient (parent, {
                    {},
                    [this] (bool success) {
                        if (success && window != nullptr && window->getCompletedDisplayCount() != 0
                            && ! firstFrameConfirmed)
                        {
                            firstFrameConfirmed = true;
                            probe.disarm();
                        }
                    },
                    [this] { parentLost(); },
                    [this] (const char* message) {
                        owner.log ("graphics driver failed during the shared event pump: %s", message);
                        failPump();
                    },
                    // A panel sends the shell the shortcuts it wants there itself.
                    [this] { return window != nullptr && window->hasKeyboard(); }
                });
           #endif
        }
        catch (const std::exception& error)
        {
            // A display that cannot back the child with the context the framework
            // asks for throws out of the constructor. open() runs inside a native
            // window procedure, where an escaping C++ exception is a fatal
            // callback exception that kills the process instead of something
            // the caller can act on, so the failure has to be converted here
            // into the false return the caller already handles.
            owner.log ("cannot embed: %s", error.what());
            lastFailure = identity.displayName + " unavailable: cannot embed ("
                        + error.what() + ").";
            destroyEmbeddedWindowSafely();
            return false;
        }

        startTimer (pumpIntervalMs);
        return true;
    }

    // A child the caller keeps at the bottom goes under its siblings; any other goes
    // over them, which Win32 does not do for a new child by itself, and then under
    // every child kept on top.
    void placeInStack()
    {
        if (window == nullptr)
            return;
        if (keepOnTop)
        {
            raiseToTop();
            return;
        }
        if (! keepAtBottom)
        {
            platform::raiseChildOverSiblings (window->getNativeWindowHandle());
            for (auto* other : keptOnTop())
                if (other != this && other->window != nullptr && ! other->closeRequested && other->shown
                    && other->embeddedParent.handle == embeddedParent.handle)
                    other->raiseToTop();
            return;
        }
        if (! window->setEmbeddedStacking (DGL::Window::kEmbeddedStackingBottom))
            owner.log ("could not put the child under its siblings");
       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        if (sharedApplication != nullptr)
            sharedApplication->commitParent (embeddedParent);
       #endif
    }

    void raiseToTop()
    {
        if (! window->setEmbeddedStacking (DGL::Window::kEmbeddedStackingTop))
            owner.log ("could not put the child over its siblings");
       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        if (sharedApplication != nullptr)
            sharedApplication->commitParent (embeddedParent);
       #endif
    }

    // Every host whose child stays over its siblings, on the message thread.
    static std::vector<Impl*>& keptOnTop()
    {
        static std::vector<Impl*> hosts;
        return hosts;
    }

    bool showChild (bool visible)
    {
        if (window == nullptr)
            return false;
        bool done = window->setEmbeddedVisible (visible);
       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        if (sharedApplication != nullptr)
            done = sharedApplication->commitParent (embeddedParent) && done;
       #endif
        return done;
    }

    bool setShown (bool visible)
    {
        if (window == nullptr || closeRequested)
            return false;
        if (visible == shown)
            return true;
        if (! showChild (visible))
            return false;
        shown = visible;
        if (shown)
            placeInStack();
        return true;
    }

    void setPumpInterval (int intervalMs)
    {
        if (intervalMs == pumpIntervalMs)
            return;
        pumpIntervalMs = intervalMs;
        if (isTimerRunning() && ! closeRequested)
            startTimer (intervalMs);
    }

    // An owner can ask again on every tick until isOpen() turns false. Only the first
    // call acts: each restart would put the pump off, and with it the teardown.
    void close()
    {
        if (window == nullptr || closeRequested)
            return;
        closeRequested = true;
        closeWasPumped = false;
        if (pumpIntervalMs != kPumpIntervalMs)
            startTimer (kPumpIntervalMs);
        platform::releaseKeyboardFromChild (window->getNativeWindowHandle(), embeddedParent.handle);
       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        if (sharedApplication != nullptr)
        {
            window->setEmbeddedVisible (false);
            sharedApplication->commitParent (embeddedParent);
        }
       #endif
       #if defined (_WIN32)
        // The parent can paint an alert before deferred teardown reaches this child.
        ::ShowWindow (reinterpret_cast<HWND> (window->getNativeWindowHandle()), SW_HIDE);
       #endif
    }

    bool isOpen() const noexcept { return window != nullptr || closeRequested; }

    void setGeometry (Geometry geometry)
    {
        if (window == nullptr || closeRequested
            || geometry.width < 2 || geometry.height < 2)
            return;

        if (! platform::isEmbeddedParentAlive (embeddedParent))
        {
            close();
            return;
        }

       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        if (sharedApplication != nullptr)
        {
            if (! window->setEmbeddedSurfaceGeometry (geometry.x, geometry.y, geometry.width,
                                                      geometry.height, geometry.scaleFactor)
                || ! sharedApplication->commitParent (embeddedParent))
                close();
            return;
        }
       #endif

        if (requiresScaleRecreation (appliedScaleFactor, geometry.scaleFactor))
        {
            // DGL fixes an embedded window's draw scale at construction. Rebuild
            // only that graphics shell so the caller's document, undo history and
            // in-progress editor state survive the display-scale change.
            const auto parent = embeddedParent;
            probe.disarm();
            if (! open (parent, geometry) && callbacks.closed)
                callbacks.closed();
            return;
        }

       #if defined (__linux__)
        if (const auto nativeWindow = window->getNativeWindowHandle(); x11Display != nullptr && nativeWindow != 0)
        {
            // Separate requests expose an intermediate rectangle when the timeline
            // moves the console and changes its height together. DGL picks up the
            // resulting ConfigureNotify on this same connection.
            moveResizeX11Child (x11Display, static_cast<::Window> (embeddedParent.handle),
                                static_cast<::Window> (nativeWindow), geometry);
            return;
        }
       #endif

        window->setSize (geometry.width, geometry.height);
        window->setEmbeddedOffset (geometry.x, geometry.y);
    }

    // Paced by nextPumpAfter, stamped in pumpEvents() before any callback runs. A
    // requested close is not paced, so the teardown keeps its two prompt ticks.
    void timerCallback() override
    {
       #if defined (_WIN32)
        // The child's filtered pump can take a click ahead of Alt in the
        // shell's queue. Let the shell dispatch both in order and set focus.
        static constexpr DWORD input = QS_KEY | QS_MOUSEBUTTON;
        const bool shellInputPending = (HIWORD (::GetQueueStatus (input)) & input) != 0;
       #else
        static constexpr bool shellInputPending = false;
       #endif
        if (! pumpDue (std::chrono::steady_clock::now(), nextPumpAt, closeRequested, shellInputPending))
            return;
        if (! pumpEvents())
            return;
        // Close requests come from the native host boundary. Wait until the
        // framework returns from the event pump before destroying its embedded
        // widget and native child.
        if (closeRequested && window != nullptr)
        {
            destroyEmbeddedWindow();
            probe.disarm();
            closeWasPumped = true;
            return;
        }

        if (closeRequested && closeWasPumped)
        {
            // The destroy happened on the previous tick and returned, so the
            // pump at the top of this one is the tick the platform needed to
            // finish unmapping the child before focus returns to the DAW.
            closeRequested = false;
            closeWasPumped = false;
            stopTimer();
           #if DUSKSTUDIO_HAS_SHARED_WAYLAND
            sharedApplication.reset();
           #endif
            if (callbacks.closed)
                callbacks.closed();
        }
    }

    // A graphics driver that fails a call from inside the event pump can throw
    // out of it. Letting that reach the host's message loop takes the whole
    // application down with the view. The view closes instead, and the caller
    // keeps whatever state it mirrored out as it changed.
    bool pumpEvents()
    {
        if (window != nullptr && ! platform::isEmbeddedParentAlive (embeddedParent))
        {
            parentLost();
            return false;
        }
       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        if (sharedApplication != nullptr)
        {
            if (window == nullptr)
                return true;
            const auto registrationLife = sharedRegistration->lifetime();
            const auto shared = sharedApplication;
            const bool success = shared->pump();
            return success && ! registrationLife.expired();
        }
       #endif
        try
        {
            const auto started = std::chrono::steady_clock::now();
            app->idle();
            const auto finished = std::chrono::steady_clock::now();
            nextPumpAt = nextPumpAfter (started, finished, pumpIntervalMs);
            if (! firstFrameConfirmed)
            {
                firstFrameConfirmed = true;
                probe.disarm();
            }
            return true;
        }
        catch (const std::exception& error)
        {
            owner.log ("graphics driver failed during the event pump: %s", error.what());
        }
        catch (...)
        {
            owner.log ("graphics driver failed during the event pump");
        }

        failPump();
        return false;
    }

    void parentLost()
    {
        stopTimer();
        destroyEmbeddedWindowSafely();
        probe.disarm();
        closeRequested = false;
        closeWasPumped = false;
        if (callbacks.closed)
            callbacks.closed();
    }

    void failPump()
    {
        probe.failed();
        stopTimer();
        destroyEmbeddedWindowSafely();
        closeRequested = false;
        closeWasPumped = false;
        if (callbacks.closed)
            callbacks.closed();
    }

    // Both failure paths run because the driver already failed once, and the
    // ordinary teardown makes the context current again to release the widget.
    // A second failure there must not escape into the host's message loop, so
    // the last resort drops the objects and whatever the atlas owned.
    void destroyEmbeddedWindowSafely()
    {
        try
        {
            destroyEmbeddedWindow();
        }
        catch (...)
        {
            widget.reset();
            window.reset();
            if (callbacks.widgetReleased)
                callbacks.widgetReleased();
        }
    }

    void destroyEmbeddedWindow()
    {
       #if defined (__linux__)
        x11Display = nullptr;
       #endif
       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        sharedRegistration.reset();
       #endif
        if (window == nullptr)
            return;
       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        if (sharedApplication != nullptr)
            sharedApplication->forgetSurface (window->getNativeWindowHandle());
       #endif

        if (widget != nullptr)
        {
            DGL::Window::ScopedGraphicsContext context (*window);
            widget.reset();
            if (callbacks.widgetReleased)
                callbacks.widgetReleased();
        }
        window.reset();
       #if DUSKSTUDIO_HAS_SHARED_WAYLAND
        if (sharedApplication != nullptr)
            sharedApplication->commitParent (embeddedParent);
       #endif
    }

    void logGraphicsIdentity() const
    {
        GLint maxTexture = 0;
        glGetIntegerv (GL_MAX_TEXTURE_SIZE, &maxTexture);
        owner.log ("GL vendor=%s renderer=%s version=%s glsl=%s maxTexture=%d",
                   glString (GL_VENDOR), glString (GL_RENDERER), glString (GL_VERSION),
                   glString (GL_SHADING_LANGUAGE_VERSION), (int) maxTexture);
    }

    DuskImGuiHost& owner;
    std::unique_ptr<EmbeddedApplication> app;
   #if defined (__linux__)
    ::Display* x11Display = nullptr;
   #endif
   #if DUSKSTUDIO_HAS_SHARED_WAYLAND
    std::shared_ptr<SharedWaylandApplication> sharedApplication;
    std::unique_ptr<SharedWaylandApplication::Registration> sharedRegistration;
   #endif
    Identity identity;
    PanelFirstFrame probe;
    Callbacks callbacks;
    std::string lastFailure;
    std::unique_ptr<ChildWindow> window;
    std::unique_ptr<DGL::TopLevelWidget> widget;
    platform::NativeEmbeddedParent embeddedParent;
    double appliedScaleFactor = 1.0;
    bool firstFrameConfirmed = false;
    bool closeRequested = false;
    bool closeWasPumped = false;
    bool takesKeyboardOnOpen = true;
    bool keepAtBottom = false;
    bool keepOnTop = false;
    // Kept across the rebuild a scale change forces; a caller's open() shows the child.
    bool shown = true;
    int pumpIntervalMs = kPumpIntervalMs;
    std::chrono::steady_clock::time_point nextPumpAt {};
};

DuskImGuiHost::DuskImGuiHost (Identity identity, std::filesystem::path firstFrameMarker)
    : impl (std::make_unique<Impl> (*this, std::move (identity), std::move (firstFrameMarker)))
{
}

DuskImGuiHost::~DuskImGuiHost() = default;

void DuskImGuiHost::setCallbacks (Callbacks callbacks)
{
    impl->callbacks = std::move (callbacks);
}

void DuskImGuiHost::setTakesKeyboardOnOpen (bool takes) noexcept
{
    impl->takesKeyboardOnOpen = takes;
}

void DuskImGuiHost::setKeepAtBottom (bool keep) noexcept
{
    impl->keepAtBottom = keep;
}

void DuskImGuiHost::setKeepOnTop (bool keep)
{
    impl->keepOnTop = keep;
    auto& onTop = Impl::keptOnTop();
    onTop.erase (std::remove (onTop.begin(), onTop.end(), impl.get()), onTop.end());
    if (keep)
        onTop.push_back (impl.get());
}

bool DuskImGuiHost::setShown (bool shown)
{
    return impl->setShown (shown);
}

bool DuskImGuiHost::isShown() const noexcept
{
    return impl->window != nullptr && impl->shown;
}

bool DuskImGuiHost::open (std::uintptr_t nativeParent, Geometry geometry)
{
    impl->shown = true;
    return impl->open (platform::describeEmbeddedParent (nativeParent), geometry);
}

const std::string& DuskImGuiHost::lastOpenFailure() const noexcept
{
    return impl->lastFailure;
}

void DuskImGuiHost::setGeometry (Geometry geometry)
{
    impl->setGeometry (geometry);
}

void DuskImGuiHost::setPumpIntervalMs (int intervalMs)
{
    impl->setPumpInterval (intervalMs);
}

void DuskImGuiHost::close()
{
    impl->close();
}

bool DuskImGuiHost::isOpen() const noexcept
{
    return impl->isOpen();
}

bool DuskImGuiHost::isClosing() const noexcept
{
    return impl->closeRequested;
}

DGL::Window* DuskImGuiHost::window() const noexcept
{
    return impl->window.get();
}

bool DuskImGuiHost::focusIsElsewhere() const
{
   #if defined (__linux__)
    if (impl->x11Display != nullptr && impl->window != nullptr)
    {
        ::Window focused = 0;
        int revertTo = 0;
        ::XGetInputFocus (impl->x11Display, &focused, &revertTo);
        return focused != impl->window->getNativeWindowHandle();
    }
   #endif
    return false;
}

void DuskImGuiHost::log (const char* format, ...) const
{
    char message[512] {};
    va_list args;
    va_start (args, format);
    std::vsnprintf (message, sizeof message, format, args);
    va_end (args);

    std::fprintf (stderr, "[Dusk Studio/%s] %s\n", impl->identity.logTag.c_str(), message);
    // setvbuf only binds if nothing has written to the stream yet, and static
    // initialisation order across translation units is unspecified, so the
    // unbuffered mode set in Main.cpp cannot be assumed here.
    std::fflush (stderr);
   #if defined (_WIN32)
    char forDebugger[560] {};
    std::snprintf (forDebugger, sizeof forDebugger, "[Dusk Studio/%s] %s\n",
                   impl->identity.logTag.c_str(), message);
    ::OutputDebugStringA (forDebugger);
   #endif
}
} // namespace duskstudio::imgui
