#pragma once

#include "../../foundation/MenuModel.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>

namespace duskstudio::console
{
// Whether this run shows the native console. Read once, before the window exists;
// off by default until the native console replaces the JUCE one.
inline bool nativeConsoleRequested()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    static const bool requested = []
    {
        const char* value = std::getenv ("DUSKSTUDIO_NATIVE_CONSOLE");
        return value != nullptr && std::strcmp (value, "1") == 0;
    }();
    return requested;
   #else
    return false;
   #endif
}

// Where the console's native child belongs in the host window, in the units the
// platform's embedding takes.
struct ChildGeometry
{
    int x = 0;
    int y = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    double scaleFactor = 1.0;
};

// What the native console needs from the shell window around it. The host fills
// these in; the console and everything it opens use nothing else of the shell.
// Message thread only.
struct ShellServices
{
    std::function<ChildGeometry()> geometry;
    // The native window the child embeds in; zero while the shell has none.
    std::function<std::uintptr_t()> nativeParent;
    // Shown, laid out, and not stepped aside for a surface the shell put over it.
    std::function<bool()> wanted;
    // How dark a surface over the console asks the console to draw itself; zero
    // when nothing covers it. A framework child is opaque, so the shell's own dim
    // cannot reach over it.
    std::function<float()> coverDim;
    // A press on the shell's dim has just closed what covered the console. Under X11
    // the console gets its own copy of that press, which may arrive after the cover
    // has gone.
    std::function<bool()> coverJustPressed;
    // A key the console does not keep, described as JUCE's KeyPress describes one.
    // Posted to the shell, so it runs after the console's frame.
    std::function<void (const std::string& description)> forwardKey;
    // Hands the keyboard back to the shell when a field closes, and after a press
    // that ends with none open. Posted, like forwardKey.
    std::function<void()> returnFocus;
    // Text to show beside the pointer at a point in design pixels from the console's
    // top-left; empty hides it.
    std::function<void (const std::string& text, float x, float y)> tooltip;
    // The pointer went down in the console: the shell closes any list or menu it
    // has open.
    std::function<void()> pressed;
    // Opens a menu at a point in design pixels from the console's top-left, through
    // the shell's native menus, keeping the console up behind it. Posted, so it runs
    // after the console's frame.
    std::function<void (dusk::MenuModel menu, float x, float y)> showMenu;
    // The console's window could not open, or closed by itself on a parent that is
    // still there. The shell shows what it showed before the native console.
    std::function<void()> unavailable;
};
} // namespace duskstudio::console
