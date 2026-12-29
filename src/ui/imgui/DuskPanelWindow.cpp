#include "DuskPanelWindow.h"
#include "DuskImGuiHost.h"
#include "DuskTheme.h"
#include "PanelCover.h"
#include "PanelText.h"
#include "PanelFontFallback.h"
#include "../../foundation/AppConfigDir.h"
#include "../../foundation/MessageThread.h"
#include "../a11y/AccessibilityBridge.h"

#include <DearImGui.hpp>
#include <DearImGui/imgui_internal.h>
#include <OpenGL.hpp>
#ifndef DGL_NO_SHARED_RESOURCES
# include "src/Resources.hpp"
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if ! defined (_WIN32)
 #include <time.h>
#endif

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;

// The calling thread's CPU time; zero where the platform has no such clock.
std::chrono::nanoseconds threadCpuTime() noexcept
{
   #if defined (_WIN32)
    return {};
   #else
    timespec now {};
    if (clock_gettime (CLOCK_THREAD_CPUTIME_ID, &now) != 0) return {};
    return std::chrono::seconds (now.tv_sec) + std::chrono::nanoseconds (now.tv_nsec);
   #endif
}

// EmbeddedModal's Backdrop, in the framework's colour order. A ported panel has to
// land in the same plate the JUCE modals draw, or the family stops reading as one.
constexpr float kPlateMargin = 6.0f;
constexpr float kPlateRounding = 8.0f;
constexpr unsigned int kPlateFill = 0x202024ffu;
constexpr unsigned int kPlateBorder = 0x3a3a42ffu;

// A scenario's input counts as seen once the view has drawn this many frames with
// nothing left in the queue: the frame that took the last event, and the one after
// it for whatever that event set in motion.
constexpr int kSettledFrames = 2;
constexpr float kFrameSeconds = 1.0f / 60.0f;
// The most a scenario run rests after a slow frame, long enough for the runner to
// see that its input was drawn and to send the next.
constexpr auto kScenarioFrameRest = std::chrono::milliseconds (50);
int panelsWithUnseenScenarioInput = 0;
int scenarioInputHeldBack = 0;
int panelFramesDrawing = 0;

// A panel draws only when a frame is wanted: for kInputHold after input and at least
// kFramesAfterInput frames, while Dear ImGui is in the middle of something, when the
// view's liveStamp changes, and every kFrameFloor whatever happens, so a model change
// a view's stamp misses is late rather than lost.
constexpr auto kInputHold = std::chrono::milliseconds (750);
constexpr int kFramesAfterInput = 3;
constexpr auto kFrameFloor = std::chrono::milliseconds (250);

// The event pump and the geometry poll run at kActivePumpMs while frames are wanted
// and at kIdlePumpMs once kInputHold passes without one. Input a child reads from its
// own display connection waits for the next pump, so an idle panel answers the first
// event at most kIdlePumpMs late. Input and state the shell hands a panel from outside
// its own event handlers must call wake(), which asks for the frames input asks for
// and puts an idle pump back on kActivePumpMs, so the panel draws within that.
constexpr int kActivePumpMs = 16;
constexpr int kIdlePumpMs = 32;

bool scenarioFramesOnDemand = false;
bool scenarioFrameFloor = true;

// The scenario runner and the screenshot harness count frames and wait for them, so
// under either one the panels draw continuously unless a case asks otherwise. One
// dimmed behind a dialog draws as it does in use: on a software renderer its frames
// would hold up the dialog in front.
bool harnessDrawsContinuously()
{
    static const bool continuous = std::getenv ("DUSKSTUDIO_RUN_SCENARIOS") != nullptr
                                || std::getenv ("DUSKSTUDIO_CAPTURE_DIR") != nullptr;
    return continuous && ! scenarioFramesOnDemand;
}

// A cover's darkness in steps the eye cannot tell apart, so a fade does not ask
// for a frame per tick.
int coverStep (float alpha) noexcept
{
    return static_cast<int> (std::lround (alpha * 64.0f));
}

// Never freed, so a window destroyed during static teardown still finds it.
std::vector<DuskPanelWindow*>& liveWindows()
{
    static auto* windows = new std::vector<DuskPanelWindow*>();
    return *windows;
}

// A scenario run can hold the panels to the frame rate of a loaded software
// renderer, which is where a case's timing assumptions break. 0 leaves them alone.
int scenarioFrameIntervalMs()
{
    static const int interval = []
    {
        const char* const spec = std::getenv ("DUSKSTUDIO_SCENARIO_FRAME_MS");
        if (spec == nullptr || std::getenv ("DUSKSTUDIO_RUN_SCENARIOS") == nullptr)
            return 0;
        return std::clamp (std::atoi (spec), 0, 1000);
    }();
    return interval;
}

ImU32 rgba (unsigned int hex)
{
    return IM_COL32 ((hex >> 24) & 0xff, (hex >> 16) & 0xff, (hex >> 8) & 0xff, hex & 0xff);
}

struct ShortcutBinding
{
    ImGuiKey key;
    ShellShortcut shortcut;
};

// The bare keys EmbeddedModal forwards. A modifier chord is never one of them: the
// shell binds Ctrl+R and Cmd+. to entirely different things, and reading a chord as
// its unmodified key would fire the wrong one from behind a panel.
const std::array<ShortcutBinding, 9>& shortcutBindings()
{
    static const std::array<ShortcutBinding, 9> bindings { {
        { ImGuiKey_Space, ShellShortcut::playStop },
        { ImGuiKey_R, ShellShortcut::record },
        { ImGuiKey_Home, ShellShortcut::playheadToZero },
        { ImGuiKey_Period, ShellShortcut::stopAndRewind },
        { ImGuiKey_L, ShellShortcut::toggleLoop },
        { ImGuiKey_P, ShellShortcut::togglePunch },
        { ImGuiKey_LeftBracket, ShellShortcut::setLoopIn },
        { ImGuiKey_RightBracket, ShellShortcut::setLoopOut },
        { ImGuiKey_F11, ShellShortcut::toggleFullscreen },
    } };
    return bindings;
}

// Held with the command key, these are the session's own shortcuts.
constexpr std::array<ImGuiKey, 4> kSessionKeys { ImGuiKey_Z, ImGuiKey_Y, ImGuiKey_S, ImGuiKey_Q };

// A native panel renders into its own framework child, which the JUCE screenshot
// harness cannot reach through createComponentSnapshot. The application reads its
// own frame back instead, the way the gate spike's --capture does, so the manual's
// figures for a ported panel come from the same run as everything else.
//
// PPM because it needs no encoder; the capture script converts.
bool writePpm (const std::string& path, int width, int height,
               const std::vector<unsigned char>& rgb)
{
    std::FILE* const file = std::fopen (path.c_str(), "wb");
    if (file == nullptr)
        return false;
    const bool wrote = std::fprintf (file, "P6\n%d %d\n255\n", width, height) > 0
                    && std::fwrite (rgb.data(), 1, rgb.size(), file) == rgb.size();
    const bool closed = std::fclose (file) == 0;
    if (! wrote || ! closed)
    {
        std::remove (path.c_str());
        return false;
    }
    return true;
}

std::filesystem::path firstFrameMarkerPath (const std::string& logTag)
{
    const auto cfg = dusk::fs::appConfigDir();
    if (cfg.empty())
        return {};
    return cfg / (logTag + "-first-frame");
}

struct NamedKey
{
    const char* name;
    ImGuiKey key;
    unsigned int code;
    bool forwardToShell = true;
};

const std::array<NamedKey, 34>& namedKeys()
{
    static const std::array<NamedKey, 34> keys { {
        { "spacebar", ImGuiKey_Space, DGL::kKeySpace },
        { "space", ImGuiKey_Space, DGL::kKeySpace },
        { "return", ImGuiKey_Enter, DGL::kKeyEnter },
        { "enter", ImGuiKey_Enter, DGL::kKeyEnter },
        { "numpad enter", ImGuiKey_KeypadEnter, DGL::kKeyPadEnter },
        { "escape", ImGuiKey_Escape, DGL::kKeyEscape },
        { "backspace", ImGuiKey_Backspace, DGL::kKeyBackspace },
        { "delete", ImGuiKey_Delete, DGL::kKeyDelete },
        { "tab", ImGuiKey_Tab, '\t' },
        { "home", ImGuiKey_Home, DGL::kKeyHome },
        { "end", ImGuiKey_End, DGL::kKeyEnd },
        { "page up", ImGuiKey_PageUp, DGL::kKeyPageUp },
        { "page down", ImGuiKey_PageDown, DGL::kKeyPageDown },
        { "cursor left", ImGuiKey_LeftArrow, DGL::kKeyLeft },
        { "cursor right", ImGuiKey_RightArrow, DGL::kKeyRight },
        { "cursor up", ImGuiKey_UpArrow, DGL::kKeyUp },
        { "cursor down", ImGuiKey_DownArrow, DGL::kKeyDown },
        { "insert", ImGuiKey_Insert, DGL::kKeyInsert },
        { "f11", ImGuiKey_F11, DGL::kKeyF11 },
        { "numpad +", ImGuiKey_KeypadAdd, DGL::kKeyPadAdd },
        { "numpad add", ImGuiKey_KeypadAdd, DGL::kKeyPadAdd },
        { "numpad -", ImGuiKey_KeypadSubtract, DGL::kKeyPadSubtract },
        { "numpad subtract", ImGuiKey_KeypadSubtract, DGL::kKeyPadSubtract },
        { "left ctrl", ImGuiKey_LeftCtrl, DGL::kKeyControlL, false },
        { "right ctrl", ImGuiKey_RightCtrl, DGL::kKeyControlR, false },
        { "left alt", ImGuiKey_LeftAlt, DGL::kKeyAltL, false },
        { "right alt", ImGuiKey_RightAlt, DGL::kKeyAltR, false },
        { "left shift", ImGuiKey_LeftShift, DGL::kKeyShiftL, false },
        { "right shift", ImGuiKey_RightShift, DGL::kKeyShiftR, false },
        { "left super", ImGuiKey_LeftSuper, DGL::kKeySuperL, false },
        { "right super", ImGuiKey_RightSuper, DGL::kKeySuperR, false },
        { "caps lock", ImGuiKey_CapsLock, DGL::kKeyCapsLock, false },
        { "num lock", ImGuiKey_NumLock, DGL::kKeyNumLock, false },
        { "scroll lock", ImGuiKey_ScrollLock, DGL::kKeyScrollLock, false },
    } };
    return keys;
}

// The printable keys, by the character the key carries unshifted.
struct PrintableKey
{
    char character;
    ImGuiKey key;
};

const std::array<PrintableKey, 11>& printableKeys()
{
    static const std::array<PrintableKey, 11> keys { {
        { '[', ImGuiKey_LeftBracket }, { ']', ImGuiKey_RightBracket }, { '=', ImGuiKey_Equal },
        { '-', ImGuiKey_Minus }, { '.', ImGuiKey_Period }, { ',', ImGuiKey_Comma },
        { '/', ImGuiKey_Slash }, { ';', ImGuiKey_Semicolon }, { '\'', ImGuiKey_Apostrophe },
        { '\\', ImGuiKey_Backslash }, { '`', ImGuiKey_GraveAccent },
    } };
    return keys;
}

// The framework's key code for a chord's key: the unshifted character for a printable
// key, the framework's own code otherwise. Zero for a key it has no code for.
unsigned int frameworkKeyCode (ImGuiKey key)
{
    if (key >= ImGuiKey_A && key <= ImGuiKey_Z)
        return static_cast<unsigned int> ('a' + (key - ImGuiKey_A));
    if (key >= ImGuiKey_0 && key <= ImGuiKey_9)
        return static_cast<unsigned int> ('0' + (key - ImGuiKey_0));
    for (const auto& printable : printableKeys())
        if (printable.key == key)
            return static_cast<unsigned char> (printable.character);
    for (const auto& named : namedKeys())
        if (named.key == key)
            return named.code;
    return 0;
}

// Pointer and key modifiers in the framework's bits. Cmd is the command key on macOS
// and Ctrl everywhere else, as JUCE reads "command".
unsigned int frameworkModifiers (bool shift, bool ctrl, bool super, bool alt)
{
    return (shift ? DGL::kModifierShift : 0u) | (ctrl ? DGL::kModifierControl : 0u)
         | (super ? DGL::kModifierSuper : 0u) | (alt ? DGL::kModifierAlt : 0u);
}

void encodeUtf8 (std::uint32_t c, char (&out)[8])
{
    std::fill (std::begin (out), std::end (out), '\0');
    const auto byte = [] (std::uint32_t v) { return static_cast<char> (static_cast<unsigned char> (v)); };
    if (c < 0x80)
    {
        out[0] = byte (c);
    }
    else if (c < 0x800)
    {
        out[0] = byte (0xc0 | (c >> 6));
        out[1] = byte (0x80 | (c & 0x3f));
    }
    else if (c < 0x10000)
    {
        out[0] = byte (0xe0 | (c >> 12));
        out[1] = byte (0x80 | ((c >> 6) & 0x3f));
        out[2] = byte (0x80 | (c & 0x3f));
    }
    else
    {
        out[0] = byte (0xf0 | (c >> 18));
        out[1] = byte (0x80 | ((c >> 12) & 0x3f));
        out[2] = byte (0x80 | ((c >> 6) & 0x3f));
        out[3] = byte (0x80 | (c & 0x3f));
    }
}

// The code point starting at `at`, advancing past it. A malformed sequence yields
// U+FFFD and consumes one byte.
std::uint32_t decodeUtf8 (const std::string& text, std::size_t& at)
{
    const auto lead = static_cast<unsigned char> (text[at++]);
    if (lead < 0x80)
        return lead;
    const int extra = lead >= 0xf0 && lead < 0xf8 ? 3 : lead >= 0xe0 ? 2 : lead >= 0xc0 ? 1 : -1;
    if (extra < 0 || at + static_cast<std::size_t> (extra) > text.size())
        return 0xfffd;
    std::uint32_t c = lead & (0x3fu >> extra);
    for (int i = 0; i < extra; ++i)
    {
        const auto next = static_cast<unsigned char> (text[at + static_cast<std::size_t> (i)]);
        if ((next & 0xc0) != 0x80)
            return 0xfffd;
        c = (c << 6) | (next & 0x3fu);
    }
    at += static_cast<std::size_t> (extra);
    return c;
}

bool commandIsSuper()
{
   #if defined (__APPLE__)
    return true;
   #else
    return false;
   #endif
}

DGL::MouseCursor frameworkCursor (ImGuiMouseCursor cursor)
{
    switch (cursor)
    {
        case ImGuiMouseCursor_None:       return DGL::kMouseCursorNone;
        case ImGuiMouseCursor_TextInput:  return DGL::kMouseCursorCaret;
        case ImGuiMouseCursor_ResizeAll:  return DGL::kMouseCursorAllScroll;
        case ImGuiMouseCursor_ResizeNS:   return DGL::kMouseCursorUpDown;
        case ImGuiMouseCursor_ResizeEW:   return DGL::kMouseCursorLeftRight;
        case ImGuiMouseCursor_ResizeNESW: return DGL::kMouseCursorUpRightDownLeft;
        case ImGuiMouseCursor_ResizeNWSE: return DGL::kMouseCursorUpLeftDownRight;
        case ImGuiMouseCursor_Hand:       return DGL::kMouseCursorHand;
        case ImGuiMouseCursor_NotAllowed: return DGL::kMouseCursorNotAllowed;
        default:                          return DGL::kMouseCursorArrow;
    }
}
} // namespace

std::string shellKeyName (ImGuiKey key)
{
    if (key >= ImGuiKey_A && key <= ImGuiKey_Z)
        return std::string (1, static_cast<char> ('a' + key - ImGuiKey_A));
    if (key >= ImGuiKey_0 && key <= ImGuiKey_9)
        return std::string (1, static_cast<char> ('0' + key - ImGuiKey_0));
    if (key == ImGuiKey_KeypadEnter) return "return";
    for (const auto& printable : printableKeys())
        if (printable.key == key)
            return std::string (1, printable.character);
    for (const auto& named : namedKeys())
        if (named.key == key && named.forwardToShell)
            return named.name;
    return {};
}

std::vector<std::string> pressedShellKeys()
{
    std::vector<std::string> pressed;
    const auto& io = ImGui::GetIO();
    for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END; ++key)
    {
        if (! ImGui::IsKeyPressed (static_cast<ImGuiKey> (key))) continue;
        auto description = shellKeyName (static_cast<ImGuiKey> (key));
        if (description.empty()) continue;
        if (io.KeyShift) description = "shift + " + description;
        if (io.KeyAlt) description = "alt + " + description;
       #if defined (__APPLE__)
        if (io.KeySuper) description = "ctrl + " + description;
        if (io.KeyCtrl) description = "command + " + description;
       #else
        if (io.KeyCtrl) description = "ctrl + " + description;
        if (io.KeySuper) description = "command + " + description;
       #endif
        pressed.push_back (std::move (description));
    }
    return pressed;
}

std::uint32_t shellKeyText (const KeyChord& chord)
{
    if (chord.ctrl || chord.super || chord.alt)
        return 0;
    if (chord.key == ImGuiKey_Space)
        return ' ';
    if (chord.key >= ImGuiKey_A && chord.key <= ImGuiKey_Z)
        return static_cast<std::uint32_t> ((chord.shift ? 'A' : 'a') + (chord.key - ImGuiKey_A));
    static constexpr std::string_view unshifted = "0123456789[]=-.,/;'\\`";
    static constexpr std::string_view shifted   = ")!@#$%^&*({}+_><?:\"|~";
    static_assert (unshifted.size() == shifted.size());
    const auto name = shellKeyName (chord.key);
    const auto at = name.size() == 1 ? unshifted.find (name.front()) : std::string_view::npos;
    if (at == std::string_view::npos)
        return 0;
    return static_cast<unsigned char> ((chord.shift ? shifted : unshifted)[at]);
}

std::optional<KeyChord> parseKeyDescription (const std::string& description)
{
    std::vector<std::string> parts;
    for (std::size_t start = 0;;)
    {
        const auto at = description.find (" + ", start);
        parts.push_back (description.substr (start, at == std::string::npos ? std::string::npos : at - start));
        if (at == std::string::npos)
            break;
        start = at + 3;
    }

    const auto lower = [] (std::string text)
    {
        for (auto& c : text)
            c = static_cast<char> (std::tolower (static_cast<unsigned char> (c)));
        return text;
    };

    KeyChord chord;
    auto name = parts.back();
    parts.pop_back();
    for (const auto& part : parts)
    {
        const auto modifier = lower (part);
        if (modifier == "shift") chord.shift = true;
        else if (modifier == "ctrl" || modifier == "control") chord.ctrl = true;
        else if (modifier == "alt" || modifier == "option") chord.alt = true;
        else if (modifier == "command" || modifier == "cmd")
            (commandIsSuper() ? chord.super : chord.ctrl) = true;
        else return std::nullopt;
    }

    if (name.size() > 1 && name.front() == '#')
    {
        unsigned int code = 0;
        const auto* end = name.data() + name.size();
        const auto parsed = std::from_chars (name.data() + 1, end, code, 16);
        if (parsed.ec != std::errc {} || parsed.ptr != end || code > 0x7f)
            return std::nullopt;
        name.assign (1, static_cast<char> (code));
    }

    if (name.size() == 1)
    {
        const char c = name.front();
        const auto folded = static_cast<char> (std::tolower (static_cast<unsigned char> (c)));
        if (folded >= 'a' && folded <= 'z')
            chord.key = static_cast<ImGuiKey> (ImGuiKey_A + (folded - 'a'));
        else if (c >= '0' && c <= '9')
            chord.key = static_cast<ImGuiKey> (ImGuiKey_0 + (c - '0'));
        else if (c == ' ')
            chord.key = ImGuiKey_Space;
        else
        {
            // Some platforms report the shifted glyph rather than the key under it.
            static constexpr std::array<std::pair<char, char>, 4> shifted { {
                { '{', '[' }, { '}', ']' }, { '+', '=' }, { '_', '-' } } };
            char unshifted = c;
            for (const auto& [glyph, base] : shifted)
                if (c == glyph)
                {
                    unshifted = base;
                    chord.shift = true;
                }
            for (const auto& printable : printableKeys())
                if (printable.character == unshifted)
                    chord.key = printable.key;
        }
    }
    else
    {
        const auto lowered = lower (name);
        for (const auto& named : namedKeys())
            if (lowered == named.name)
                chord.key = named.key;
    }

    if (chord.key == ImGuiKey_None)
        return std::nullopt;
    return chord;
}

std::optional<ShellShortcut> shellShortcutFor (const KeyChord& chord)
{
    if (chord.alt)
        return std::nullopt;
    const bool command = commandIsSuper() ? chord.super : chord.ctrl;
    const bool otherModifier = commandIsSuper() ? chord.ctrl : chord.super;
    if (command && ! otherModifier)
    {
        switch (chord.key)
        {
            case ImGuiKey_Z: return chord.shift ? ShellShortcut::redo : ShellShortcut::undo;
            case ImGuiKey_S: return chord.shift ? ShellShortcut::saveAs : ShellShortcut::save;
            case ImGuiKey_Y: return chord.shift ? std::nullopt : std::optional<ShellShortcut> (ShellShortcut::redo);
            case ImGuiKey_Q: return chord.shift ? std::nullopt : std::optional<ShellShortcut> (ShellShortcut::quit);
            default:         return std::nullopt;
        }
    }
    if (chord.ctrl || chord.super)
        return std::nullopt;
    for (const auto& binding : shortcutBindings())
    {
        if (binding.key != chord.key)
            continue;
        if (! chord.shift)
            return binding.shortcut;
        // Shift turns the bracket keys into the punch pair, the way the shell's own
        // bindings read the shifted glyph.
        if (binding.shortcut == ShellShortcut::setLoopIn)
            return ShellShortcut::setPunchIn;
        if (binding.shortcut == ShellShortcut::setLoopOut)
            return ShellShortcut::setPunchOut;
        return std::nullopt;
    }
    return std::nullopt;
}

bool operator!= (const DuskPanelWindow::Geometry& a, const DuskPanelWindow::Geometry& b)
{
    return a.x != b.x || a.y != b.y || a.width != b.width || a.height != b.height
        || a.scaleFactor < b.scaleFactor || b.scaleFactor < a.scaleFactor;
}

struct DuskPanelWindow::Impl final : private dusk::Timer
{
    class PanelWidget final : public DGL::ImGuiTopLevelWidget
    {
    public:
        PanelWidget (DGL::Window& window, Impl& ownerRef)
            : DGL::ImGuiTopLevelWidget (window, 13.0f), owner (ownerRef)
        {
            lastInputAt = std::chrono::steady_clock::now();
            lastActivity = "the panel opening";
            framesOwed = kFramesAfterInput;
            owner.pace (true);
        }

        ~PanelWidget() override
        {
            owner.releaseAccessibility();
            if (quietFrames < kSettledFrames)
                --panelsWithUnseenScenarioInput;
        }

        void clickForScenario (ImVec2 point)
        {
            noteScenarioInput();
            MotionEvent motion;
            motion.pos = { point.x, point.y };
            motion.absolutePos = motion.pos;
            scenarioMotion (motion);
            MouseEvent click;
            click.button = DGL::kMouseButtonLeft;
            click.pos = motion.pos;
            click.absolutePos = motion.pos;
            click.press = true;
            scenarioButton (click);
            releasePending = point;
        }

        // For a panel that has yet to draw: the click waits for its second frame, and
        // counts as input not seen until then.
        void clickOnceDrawnForScenario (const std::string& control)
        {
            noteScenarioInput();
            clickOnceDrawn = control;
        }

        // Pointer input a new panel would lose (see takesPointerForScenario) waits for
        // its second frame, in the order it was sent.
        void sendOnceTakenForScenario (std::function<void()> send)
        {
            if (framesShown >= 2)
            {
                send();
                return;
            }
            noteScenarioInput();
            waitingPointer.push_back (std::move (send));
        }

        // Both clicks are queued at once: the view takes one button event a frame and
        // the clock is held while any wait, so the two presses land two short frames
        // apart however long a frame takes to draw and whenever the runner's timers fire.
        void doubleClickForScenario (ImVec2 point)
        {
            noteScenarioInput();
            MotionEvent motion;
            motion.pos = { point.x, point.y };
            motion.absolutePos = motion.pos;
            scenarioMotion (motion);
            MouseEvent click;
            click.button = DGL::kMouseButtonLeft;
            click.pos = motion.pos;
            click.absolutePos = motion.pos;
            for (const bool press : { true, false, true, false })
            {
                click.press = press;
                scenarioButton (click);
            }
        }

        void pointerForScenario (ImVec2 point, bool pressed, int modifiers)
        {
            noteScenarioInput();
            scenarioPointerHeld = pressed;
            const bool command = (modifiers & scenarioCommand) != 0;
            const auto mods = frameworkModifiers ((modifiers & scenarioShift) != 0,
                                                  command && ! commandIsSuper(),
                                                  command && commandIsSuper(),
                                                  (modifiers & scenarioAlt) != 0);
            movePointerForScenario (point, mods);
            MouseEvent button;
            if (pressed)
                heldButton = (modifiers & scenarioRightButton) != 0 ? DGL::kMouseButtonRight
                                                                     : DGL::kMouseButtonLeft;
            button.button = heldButton;
            button.mod = mods;
            button.pos = { point.x, point.y };
            button.absolutePos = button.pos;
            button.press = pressed;
            scenarioButton (button);
        }

        // A button a scenario sends straight to the widget, which no copy of the
        // press the shell received can have overtaken.
        void scenarioButton (const MouseEvent& event)
        {
            fromScenario = true;
            onMouse (event);
            fromScenario = false;
        }

        void scenarioMotion (const MotionEvent& event)
        {
            fromScenario = true;
            onMotion (event);
            fromScenario = false;
        }

        void hoverForScenario (ImVec2 point)
        {
            noteScenarioInput();
            movePointerForScenario (point);
        }

        bool dragForScenario (ImVec2 point, int pixelsUp)
        {
            if (scenarioDrag || releasePending || owner.coverDim() > 0.0f
                || point.x < 0.0f || point.x >= static_cast<float> (getWidth())
                || point.y < 0.0f || point.y >= static_cast<float> (getHeight()))
                return false;

            getWindow().focus();
            scenarioDrag = ScenarioDrag { { point.x, point.y - static_cast<float> (pixelsUp) } };
            pointerForScenario (point, true, 0);
            return true;
        }

        void scrollForScenario (double wheel)
        {
            noteScenarioInput();
            MotionEvent motion;
            motion.pos = { getWidth() * 0.5, getHeight() * 0.5 };
            motion.absolutePos = motion.pos;
            scenarioMotion (motion);
            ScrollEvent scroll;
            scroll.pos = motion.pos;
            scroll.absolutePos = motion.pos;
            scroll.delta = { 0.0, wheel };
            onScroll (scroll);
        }

        void typeForScenario (const std::string& text)
        {
            noteScenarioInput();
            for (std::size_t at = 0; at < text.size();)
                type (decodeUtf8 (text, at));
        }

        const ImDrawData* drawDataForScenario() const noexcept
        {
            if (imguiContext == nullptr || imguiContext->Viewports.empty()) return nullptr;
            const auto& data = imguiContext->Viewports[0]->DrawDataP;
            return data.Valid ? &data : nullptr;
        }

        std::optional<std::string> activeInputTextForScenario() const
        {
            if (imguiContext == nullptr || imguiContext->ActiveId == 0) return std::nullopt;
            const auto& input = imguiContext->InputTextState;
            if (input.ID != imguiContext->ActiveId || input.TextA.Data == nullptr) return std::nullopt;
            return std::string (input.TextA.Data, static_cast<std::size_t> (input.TextLen));
        }

        bool inputForScenario (const std::string& input)
        {
            if (input == "focus-out")
            {
                focusForScenario (false);
                noteScenarioInput();
                return true;
            }
            if (input == "scroll-down")
            {
                scrollForScenario (-20.0);
                return true;
            }
            if (input == "hover" || input == "shift + hover")
            {
                noteScenarioInput();
                MotionEvent motion;
                if (input != "hover") motion.mod = DGL::kModifierShift;
                motion.pos = { getWidth() * 0.5, getHeight() * 0.5 };
                motion.absolutePos = motion.pos;
                scenarioMotion (motion);
                return true;
            }
            const auto chord = parseKeyDescription (input);
            if (! chord || ! press (*chord))
                return false;
            noteScenarioInput();
            return true;
        }

        // The key as the platform would have delivered it to a focused child: the press
        // now, its release after the next frame, and the character it types.
        void replayShellKey (const std::string& description, std::uint32_t character)
        {
            const auto chord = parseKeyDescription (description);
            if (chord)
                press (*chord);
            const bool typesText = character >= 0x20 && character != 0x7f && character <= 0x10ffff;
            if (typesText && ! (chord && chord->command()))
                type (character);
        }

        bool hasKeyboard() const noexcept { return keyboardFocused; }

        bool drawnAtPresentSizeForScenario() const
        {
            return framesShown > 0 && getWidth() == drawnWidth && getHeight() == drawnHeight
                && std::abs (getWindow().getScaleFactor() - drawnScale) <= 1.0e-6;
        }

        bool drawnCurrentForScenario() const
        {
            if (! drawnAtPresentSizeForScenario()
                || coverStep (owner.coverDim()) != drawnCoverStep
                || owner.paletteKey() != drawnPalette)
                return false;
            const auto stamp = owner.view != nullptr ? owner.view->liveStamp() : std::nullopt;
            return ! stamp || stamp == drawnStamp;
        }

        std::chrono::steady_clock::time_point frameBegunForScenario() const noexcept { return drawnAt - drawTook; }

        // `what` names the event, for a scenario that finds a panel drawing when
        // nothing should have reached it.
        void noteActivity (const char* what)
        {
            const auto now = std::chrono::steady_clock::now();
            lastInputAt = now;
            lastActivity = what;
            framesOwed = kFramesAfterInput;
            owner.pace (true);
            // The first event after a rest draws at once. Later ones are left to the
            // idle callback, so a pointer reporting at 1 kHz cannot drive more than a
            // frame per tick on a platform that paints on every invalidate.
            if (now - drawnAt >= std::chrono::milliseconds (kActivePumpMs))
            {
                noteFrameRequest (what);
                repaint();
            }
        }

        void noteScenarioInput()
        {
            if (quietFrames >= kSettledFrames)
            {
                ++panelsWithUnseenScenarioInput;
                unseenSince = std::chrono::steady_clock::now();
            }
            quietFrames = 0;
        }

        // A hidden panel draws no frame, and a key it had not seen would act when it is
        // next shown.
        void dropWaitingKeys()
        {
            if (imguiContext == nullptr) return;
            auto& queue = imguiContext->InputEventsQueue;
            for (int i = queue.Size - 1; i >= 0; --i)
                if (queue[i].Type == ImGuiInputEventType_Key || queue[i].Type == ImGuiInputEventType_Text)
                    queue.erase (queue.Data + i);
            imguiContext->IO.ClearInputKeys();
        }

        // A hidden panel draws no frame, so the input it had is not waited for.
        void forgetScenarioInput()
        {
            const bool held = std::exchange (scenarioPointerHeld, false);
            const bool dragging = std::exchange (scenarioDrag, std::nullopt).has_value();
            if ((held || dragging) && imguiContext != nullptr)
            {
                auto& queue = imguiContext->InputEventsQueue;
                for (int i = queue.Size - 1; i >= 0; --i)
                    if (queue[i].Type == ImGuiInputEventType_MouseButton)
                        queue.erase (queue.Data + i);
                imguiContext->IO.ClearInputMouse();
            }
            if (quietFrames < kSettledFrames)
                --panelsWithUnseenScenarioInput;
            quietFrames = kSettledFrames;
            clickOnceDrawn.reset();
            waitingPointer.clear();
        }

        void focusForScenario (bool focused)
        {
            FocusEvent event;
            event.focus = focused;
            event.mode = DGL::kCrossingNormal;
            applyFocus (event);
        }

    protected:
        void idleCallback() override
        {
            owner.pumpAccessibility (getWindow());
            const auto now = std::chrono::steady_clock::now();
            const bool yields = yieldsToScenario (now);
            if (! yields && frameWanted (now))
            {
                lastWantedAt = now;
                noteFrameRequest (wantedFor);
                DGL::ImGuiTopLevelWidget::idleCallback();
            }
            else
            {
                afterGap = afterGap || ! yields;
                if (owner.shown && (! scenarioFramesOnDemand || scenarioFrameFloor) && now - drawnAt >= owner.frameFloor())
                {
                    noteFrameRequest ("the periodic frame");
                    DGL::ImGuiTopLevelWidget::idleCallback();
                }
            }
            owner.pace (now - lastWantedAt < kInputHold);
        }

        bool onMouse (const MouseEvent& event) override
        {
            noteActivity ("a mouse button");
            if (event.press && owner.callbacks.pressed)
                owner.callbacks.pressed();
            if (event.press && owner.takesPanelCover())
            {
                if (PanelCover::over (owner.openedStamp))
                {
                    PanelCover::dismissOver (owner.openedStamp);
                    return true;
                }
                if (! fromScenario && std::chrono::steady_clock::now() < owner.latePressUntil)
                    return true;
            }
            if (event.press && owner.coverDim() > 0.0f)
                return true;
            return DGL::ImGuiTopLevelWidget::onMouse (event);
        }

        bool onMotion (const MotionEvent& event) override
        {
            // The system's own pointer has no knowledge of a scenario's. Windows sends a
            // move for it, resting, whenever a window opens or closes under it.
            if (! fromScenario && (scenarioPointerHeld || quietFrames < kSettledFrames))
                return false;
            noteActivity ("pointer motion");
            return DGL::ImGuiTopLevelWidget::onMotion (event);
        }

        bool onScroll (const ScrollEvent& event) override
        {
            noteActivity ("a scroll");
            // A transparent menu also blocks the wheel on views that draw their own dim.
            if (owner.coverDim() > 0.0f || (! owner.coversPanels && PanelCover::over (owner.openedStamp)))
                return true;
            return DGL::ImGuiTopLevelWidget::onScroll (event);
        }

        bool onCharacterInput (const CharacterInputEvent& event) override
        {
            noteActivity ("typed text");
            return DGL::ImGuiTopLevelWidget::onCharacterInput (event);
        }

        void onResize (const ResizeEvent& event) override
        {
            noteActivity ("a resize");
            owner.resizeAskedAt.reset();
            DGL::ImGuiTopLevelWidget::onResize (event);
        }

        void onFocusChanged (const FocusEvent& event) override
        {
            // Keys for the shell are replayed here only while this is not focused.
            if (! event.focus || ! owner.host.focusIsElsewhere())
                applyFocus (event);
        }

        void applyFocus (const FocusEvent& event)
        {
            noteActivity ("a focus change");
            keyboardFocused = event.focus;
            if (owner.accessibility != nullptr)
                owner.accessibility->setWindowFocused (event.focus);
            ImVector<ImGuiInputEvent> waiting;
            ImGuiKeyChord modifiers = ImGuiMod_None;
            if (! event.focus && event.mode == DGL::kCrossingNormal && imguiContext != nullptr && owner.shown)
            {
                waiting = imguiContext->InputEventsQueue;
                modifiers = imguiContext->IO.KeyMods;
            }
            DGL::ImGuiTopLevelWidget::onFocusChanged (event);
            keepWaitingInput (waiting, modifiers);
            // A grab crossing lends the focus to a grab and gets it back; it does
            // not mean the user has left the window.
            if (! event.focus && event.mode == DGL::kCrossingNormal && owner.view != nullptr)
                owner.view->focusLost();
        }

        // A key the widget reports as unused is handed to the host window, where the
        // shell's own bindings claim it - so a note letter typed at the panel would
        // also toggle mute behind it. The panel names the shortcuts it wants the shell
        // to keep through forwardShortcuts; every other key stays here.
        bool onKeyboard (const DGL::Widget::KeyboardEvent& event) override
        {
            noteActivity ("a key");
            auto key = event;
            // The framework's ImGui adapter does not map keypad Enter.
            if (key.key == DGL::kKeyPadEnter) key.key = DGL::kKeyEnter;
            DGL::ImGuiTopLevelWidget::onKeyboard (key);
            return true;
        }

        // The framework forgets every key when the focus goes, the ones that wait for the
        // next frame included. The console hands the focus back after each press, so a
        // shell shortcut can be among them, or the Alt of a click. They are kept, and let
        // go behind the last event, because their releases go to another window. Of what
        // is typed into a field only the modifiers stay: the field closes with the focus.
        void keepWaitingInput (const ImVector<ImGuiInputEvent>& waiting, ImGuiKeyChord modifiers)
        {
            const auto usesKeys = [] (const ImGuiInputEvent& event)
            { return event.Type != ImGuiInputEventType_MousePos && event.Type != ImGuiInputEventType_Focus; };
            if (std::none_of (waiting.begin(), waiting.end(), usesKeys)) return;

            auto& queue = imguiContext->InputEventsQueue;
            queue.resize (0);
            std::vector<ImGuiKey> held;
            const auto add = [&queue, &held] (const ImGuiInputEvent& event)
            {
                queue.push_back (event);
                if (event.Type != ImGuiInputEventType_Key) return;
                held.erase (std::remove (held.begin(), held.end(), event.Key.Key), held.end());
                if (event.Key.Down) held.push_back (event.Key.Key);
            };
            const auto addKey = [this, &add] (ImGuiKey key, bool down)
            {
                ImGuiInputEvent event;
                event.Type = ImGuiInputEventType_Key;
                event.Source = ImGuiInputSource_Keyboard;
                event.EventId = imguiContext->InputEventsNextEventId++;
                event.Key.Key = key;
                event.Key.Down = down;
                event.Key.AnalogValue = down ? 1.0f : 0.0f;
                add (event);
            };
            for (const auto modifier : { ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiMod_Alt, ImGuiMod_Super })
                if ((modifiers & modifier) != 0) addKey (modifier, true);
            const bool typing = imguiContext->IO.WantTextInput;
            for (const auto& event : waiting)
            {
                const bool typed = event.Type == ImGuiInputEventType_Text
                    || (event.Type == ImGuiInputEventType_Key && (event.Key.Key & ImGuiMod_Mask_) == 0);
                if (! (typing && typed)) add (event);
            }
            const auto left = held;
            for (const auto key : left) addKey (key, false);
        }

        // Dear ImGui times a double-click on the wall clock, and the scenario runner
        // waits for each input to be drawn before it sends the next, so a slow
        // renderer would age two clicks apart. While scenario input is waiting to be
        // drawn the clock moves no faster than a 60 Hz frame; the time between one
        // input being drawn and the next being sent still counts in full.
        //
        // The frame after the input was drawn is held too. A slow renderer can start
        // that frame before the runner's timer for its next step fires, however short
        // the step's delay, so it is time no step asked to wait.
        void onImGuiPrepareFrame() override
        {
            imguiContext = ImGui::GetCurrentContext();
            routeClipboard();
            if (std::exchange (clipboardRead, false))
                ImGui::GetIO().ClearInputKeys();
            // The clock ran on through the frames not drawn, and a hover delay or a
            // fade would otherwise jump by all of it.
            drawingAfterGap = std::exchange (afterGap, false);
            if (drawingAfterGap)
                ImGui::GetIO().DeltaTime = std::min (ImGui::GetIO().DeltaTime, kFrameSeconds);
            const auto scale = static_cast<float> (getWindow().getScaleFactor());
            bool glyphsChanged = false;
            if (owner.view != nullptr && owner.view->marksMissingGlyphs())
            {
                if (auto* input = ImGui::GetInputTextState (GImGui->ActiveId))
                    if (input->TextA.Data != nullptr && input->TextLen > 0)
                        owner.fontFallback.request ({ input->TextA.Data, static_cast<std::size_t> (input->TextLen) });
                glyphsChanged = owner.fontFallback.update (owner.view->panelFontSizes().textEntry * scale);
            }
            if (glyphsChanged || std::abs (owner.fontScale - scale) > 0.0001f)
            {
                owner.buildFonts (scale);
                rebuildFontTexture();
            }
            if (quietFrames >= kSettledFrames && ! std::exchange (holdNextFrame, false))
                return;
            const auto now = std::chrono::steady_clock::now();
            const float waited = std::chrono::duration<float> (now - unseenSince).count();
            unseenSince = now;
            auto& io = ImGui::GetIO();
            io.DeltaTime = std::max (io.DeltaTime - std::max (0.0f, waited - kFrameSeconds),
                                     std::min (io.DeltaTime, kFrameSeconds));
        }

        void onImGuiDisplay() override
        {
            if (std::exchange (drawingAfterGap, false))
                clockAfterGap = ImGui::GetIO().DeltaTime;
            owner.draw (static_cast<float> (getWidth()), static_cast<float> (getHeight()),
                        static_cast<float> (getWindow().getScaleFactor()));
            // The framework does not act on the cursor a view asks Dear ImGui for.
            if (const auto cursor = ImGui::GetMouseCursor(); cursor != appliedCursor)
            {
                appliedCursor = cursor;
                setCursor (frameworkCursor (cursor));
            }
            for (const auto code : std::exchange (keyReleases, {}))
            {
                KeyboardEvent key;
                key.key = code;
                onKeyboard (key);
            }
            if (const auto point = std::exchange (releasePending, std::nullopt))
            {
                // Native focus can move the pointer between a scenario's press and release.
                movePointerForScenario (*point);
                MouseEvent release;
                release.button = DGL::kMouseButtonLeft;
                release.pos = { point->x, point->y };
                release.absolutePos = release.pos;
                onMouse (release);
            }
            if (clickOnceDrawn && framesShown > 0)
            {
                ImVec2 point;
                if (owner.view != nullptr && owner.view->controlPointForScenario (*clickOnceDrawn, point))
                    clickForScenario (point);
                else
                    std::fprintf (stderr, "[Dusk Studio/%s] drew no '%s' to click\n",
                                  owner.logTag.c_str(), clickOnceDrawn->c_str());
                clickOnceDrawn.reset();
            }
            if (framesShown > 0)
                for (const auto& send : std::exchange (waitingPointer, {}))
                    send();
            advanceScenarioDrag();
            if (quietFrames < kSettledFrames)
            {
                if (scenarioDrag || ImGui::GetCurrentContext()->InputEventsQueue.Size > 0
                    || (owner.view != nullptr && ! owner.view->inputSettledForScenario()))
                    quietFrames = 0;
                else if (++quietFrames == kSettledFrames)
                {
                    --panelsWithUnseenScenarioInput;
                    holdNextFrame = true;
                }
            }
        }

        void onDisplay() override
        {
            if (owner.framesPausedForScenario) return;
            // Input replay during drawing can request the next frame.
            const char* const asked = std::exchange (askedFor, nullptr);
            if (const int interval = scenarioFrameIntervalMs(); interval > 0)
            {
                // Held on the message thread, as a software renderer's frame is: no
                // timer can fire until the frame is out.
                std::this_thread::sleep_until (lastFrameAt + std::chrono::milliseconds (interval));
                lastFrameAt = std::chrono::steady_clock::now();
            }
            drawnStamp = owner.view != nullptr ? owner.view->liveStamp() : std::nullopt;
            drawnCoverStep = coverStep (owner.coverDim());
            drawnPalette = owner.paletteKey();
            drawnWidth = getWidth();
            drawnHeight = getHeight();
            drawnScale = getWindow().getScaleFactor();
            {
                struct Drawing
                {
                    Drawing() { ++panelFramesDrawing; }
                    ~Drawing() { --panelFramesDrawing; }
                } drawing;
                const auto cpuBefore = threadCpuTime();
                const auto begun = std::chrono::steady_clock::now();
                DGL::ImGuiTopLevelWidget::onDisplay();
                owner.frameCpu += threadCpuTime() - cpuBefore;
                drawnAt = std::chrono::steady_clock::now();
                drawTook = drawnAt - begun;
            }
            framesOwed = std::max (0, framesOwed - 1);
            // A frame nothing here asked for is the system's: an expose, a resize.
            if (asked == nullptr) ++systemRepaints;
            latestFrameCause = asked != nullptr ? asked : "a repaint the system asked for";
            if (firstFrameCause == nullptr)
                firstFrameCause = latestFrameCause;
            ++owner.completedFrames;
            ++framesShown;
            owner.captureFrameIfAsked (static_cast<int> (getWidth()),
                                       static_cast<int> (getHeight()));
        }

    private:
        void noteFrameRequest (const char* reason) noexcept
        {
            if (askedFor == nullptr)
                askedFor = reason;
        }

        // Panels share the message thread, and a software renderer holds it for a whole
        // frame. Drawing continuously, a panel leaves it to the one whose input is not
        // drawn yet, and after a slow frame to the runner.
        bool yieldsToScenario (std::chrono::steady_clock::time_point now) const
        {
            if (! harnessDrawsContinuously() || quietFrames < kSettledFrames) return false;
            return panelsWithUnseenScenarioInput > 0
                || now - drawnAt < std::min<std::chrono::steady_clock::duration> (drawTook, kScenarioFrameRest);
        }

        // Asked between frames, so Dear ImGui's state is what the last frame left.
        bool frameWanted (std::chrono::steady_clock::time_point now)
        {
            const auto wanted = [this] (const char* why) { wantedFor = why; return true; };
            if (! owner.shown) return false;
            if (harnessDrawsContinuously() && owner.coverDim() <= 0.0f)
                return wanted ("the harness draws every frame");
            if (! owner.capturePath.empty()) return wanted ("a capture");
            if (owner.view == nullptr || imguiContext == nullptr) return wanted ("no view yet");
            if (framesOwed > 0 || now - lastInputAt < kInputHold) return wanted (lastActivity);
            if (getWidth() != drawnWidth || getHeight() != drawnHeight
                || std::abs (getWindow().getScaleFactor() - drawnScale) > 1.0e-6)
                return wanted ("a new size or scale");
            const auto& g = *imguiContext;
            if (g.InputEventsQueue.Size > 0) return wanted ("queued input");
            if (g.ActiveId != 0) return wanted ("an active control");
            if (g.IO.WantTextInput) return wanted ("a text field");
            if (g.OpenPopupStack.Size > 0) return wanted ("an open list");
            if (g.DragDropActive || owner.drag.active != 0) return wanted ("a drag");
            for (const bool down : g.IO.MouseDown)
                if (down) return wanted ("a mouse button held");
            // Not the modifier entries: the framework sets those from every pointer
            // event, and a pointer that leaves the window takes their release with it.
            for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_ReservedForModCtrl; ++key)
                if (g.IO.KeysData[key - ImGuiKey_NamedKey_BEGIN].Down) return wanted ("a key held");
            if (owner.fontFallback.waiting())
                return wanted ("a fallback font loading");
            const auto stamp = owner.view->liveStamp();
            if (! stamp) return wanted ("a view with no stamp");
            if (coverStep (owner.coverDim()) != drawnCoverStep) return wanted ("a cover changing");
            if (owner.paletteKey() != drawnPalette) return wanted ("the appearance changing");
            return stamp != drawnStamp && wanted ("what the view shows changing");
        }

        bool press (const KeyChord& chord)
        {
            KeyboardEvent key;
            key.key = frameworkKeyCode (chord.key);
            if (key.key == 0)
                return false;
            key.mod = frameworkModifiers (chord.shift, chord.ctrl, chord.super, chord.alt);
            switch (chord.key)
            {
                case ImGuiKey_LeftCtrl: case ImGuiKey_RightCtrl: key.mod |= DGL::kModifierControl; break;
                case ImGuiKey_LeftAlt: case ImGuiKey_RightAlt: key.mod |= DGL::kModifierAlt; break;
                case ImGuiKey_LeftShift: case ImGuiKey_RightShift: key.mod |= DGL::kModifierShift; break;
                case ImGuiKey_LeftSuper: case ImGuiKey_RightSuper: key.mod |= DGL::kModifierSuper; break;
                default: break;
            }
            key.press = true;
            onKeyboard (key);
            keyReleases.push_back (key.key);
            return true;
        }

        // The framework drops every key event while a paste waits for the X11 selection,
        // the releases of Ctrl and V among them, so both would read held and Dear ImGui
        // would repeat the paste until another key came. A paste lets go of every key on
        // the next frame instead.
        void routeClipboard()
        {
            auto& io = ImGui::GetIO();
            if (io.GetClipboardTextFn == &readClipboard)
                return;
            frameworkRead = io.GetClipboardTextFn;
            frameworkWrite = io.SetClipboardTextFn;
            frameworkClipboard = io.ClipboardUserData;
            io.GetClipboardTextFn = &readClipboard;
            io.SetClipboardTextFn = &writeClipboard;
            io.ClipboardUserData = this;
        }

        static const char* readClipboard (void* userData)
        {
            auto* widget = static_cast<PanelWidget*> (userData);
            widget->clipboardRead = true;
            return widget->frameworkRead != nullptr ? widget->frameworkRead (widget->frameworkClipboard) : nullptr;
        }

        static void writeClipboard (void* userData, const char* text)
        {
            auto* widget = static_cast<PanelWidget*> (userData);
            if (widget->frameworkWrite != nullptr)
                widget->frameworkWrite (widget->frameworkClipboard, text);
        }

        void type (std::uint32_t character)
        {
            CharacterInputEvent input;
            input.character = character;
            encodeUtf8 (character, input.string);
            onCharacterInput (input);
        }

        void movePointerForScenario (ImVec2 point, unsigned int modifiers = 0)
        {
            MotionEvent motion;
            motion.mod = modifiers;
            motion.pos = { point.x, point.y };
            motion.absolutePos = motion.pos;
            scenarioMotion (motion);
        }

        // Let the widget consume the press and motion on separate frames before
        // releasing, so a drawn control sees the movement while it is held.
        void advanceScenarioDrag()
        {
            if (! scenarioDrag || ImGui::GetCurrentContext()->InputEventsQueue.Size > 0)
                return;
            if (scenarioDrag->next == DragPhase::settle || ! ImGui::IsMouseDown (ImGuiMouseButton_Left))
            {
                scenarioDrag.reset();
                return;
            }
            if (scenarioDrag->next == DragPhase::move)
            {
                scenarioDrag->next = DragPhase::release;
                movePointerForScenario (scenarioDrag->target);
            }
            else
            {
                scenarioDrag->next = DragPhase::settle;
                pointerForScenario (scenarioDrag->target, false, 0);
            }
        }

        enum class DragPhase { move, release, settle };
        struct ScenarioDrag
        {
            ImVec2 target;
            DragPhase next = DragPhase::move;
        };

        Impl& owner;
        bool keyboardFocused = false;
        bool fromScenario = false;
        bool scenarioPointerHeld = false;
        std::optional<ImVec2> releasePending;
        std::optional<std::string> clickOnceDrawn;
        std::vector<std::function<void()>> waitingPointer;
        std::optional<ScenarioDrag> scenarioDrag;
        int quietFrames = kSettledFrames;
        bool holdNextFrame = false;
        std::chrono::steady_clock::time_point unseenSince;
        std::vector<unsigned int> keyReleases;
        const char* (*frameworkRead) (void*) = nullptr;
        void (*frameworkWrite) (void*, const char*) = nullptr;
        void* frameworkClipboard = nullptr;
        bool clipboardRead = false;
        DGL::MouseButton heldButton = DGL::kMouseButtonLeft;
        ImGuiMouseCursor appliedCursor = ImGuiMouseCursor_Arrow;
        std::chrono::steady_clock::time_point lastFrameAt;
        ImGuiContext* imguiContext = nullptr;
        std::chrono::steady_clock::time_point lastInputAt, lastWantedAt, drawnAt;
        std::chrono::steady_clock::duration drawTook {};
        std::optional<std::uint64_t> drawnStamp;
        unsigned int drawnWidth = 0, drawnHeight = 0;
        double drawnScale = 0.0;
        int framesOwed = 0;
        bool afterGap = false, drawingAfterGap = false;
        const char* lastActivity = "";
        const char* wantedFor = "";
        const char* askedFor = nullptr;   // why the frame now on its way was asked for

    public:
        const char* firstFrameCause = nullptr;
        const char* latestFrameCause = nullptr;
        std::uint64_t systemRepaints = 0;
        // Dear ImGui's frame time on the last frame drawn after a gap.
        std::optional<float> clockAfterGap;
        // Frames this widget has drawn since it opened.
        std::uint64_t framesShown = 0;
        int drawnCoverStep = 0;
        unsigned int drawnPalette = 0;
    };

    Impl (std::string className, std::string logTagToUse, std::string displayName)
        : logTag (logTagToUse),
          host ({ std::move (className), logTagToUse, std::move (displayName) },
                firstFrameMarkerPath (logTagToUse))
    {
    }

    ~Impl() override { stopTimer(); }

    float coverDim() const
    {
        const float own = callbacks.coverDim ? std::clamp (callbacks.coverDim(), 0.0f, 1.0f) : 0.0f;
        return takesPanelCover() ? std::max (own, PanelCover::darkestOver (openedStamp)) : own;
    }

    // Whether the windows covering every panel cover this one: not when it covers them
    // too, nor when its view draws that cover itself.
    bool takesPanelCover() const
    {
        return ! coversPanels && (view == nullptr || ! view->drawsCover());
    }

    bool coveringPanels() const noexcept
    {
        return coversPanels && host.isOpen() && host.isShown();
    }

    void coverPanels (float dim)
    {
        coversPanels = std::min (dim, 1.0f);
        if (panelCover != nullptr)
            return;
        panelCover = std::make_unique<PanelCover> ([this] { return coveringPanels() ? coversPanels : std::nullopt; },
                                                   [this]
                                                   {
                                                       // A copy: the answer may close this window.
                                                       const auto dismissed = callbacks.dismissed;
                                                       if (dismissed) callOutOfFrame (dismissed);
                                                   });
    }

    void stopCoveringPanels() noexcept
    {
        if (coveringPanels() && panelCover != nullptr)
        {
            const auto until = std::chrono::steady_clock::now() + PanelCover::kLatePress;
            for (auto* window : liveWindows())
                if (window->isOpen() && window->impl->takesPanelCover()
                    && panelCover->isOver (window->impl->openedStamp))
                    window->impl->latePressUntil = until;
        }
        coversPanels.reset();
        panelCover.reset();
    }

    bool usesLightPalette() const
    {
        return lightAppearance() && view != nullptr && view->followsAppearance();
    }

    unsigned int paletteKey() const
    {
        return usesLightPalette() ? consolePalette (true).stripFill : 0u;
    }

    void startGeometryPolling() { startTimer (paced ? kActivePumpMs : kIdlePumpMs); }
    void stopGeometryPolling() { stopTimer(); }

    void pace (bool active)
    {
        if (active == paced)
            return;
        paced = active;
        const int interval = active ? kActivePumpMs : kIdlePumpMs;
        host.setPumpIntervalMs (interval);
        if (isTimerRunning())
            startTimer (interval);
    }

    void timerCallback() override { refreshGeometry(); }

    void noteSizeAskedFor (const Geometry& wanted)
    {
        const auto size = std::pair { wanted.width, wanted.height };
        if (std::exchange (sizeAskedFor, size) != size) resizeAskedAt = std::chrono::steady_clock::now();
    }

    // A child follows a resized shell at the next poll, and X11 confirms its size later
    // still. Until it has drawn there, a control is not where the last frame shows it.
    bool drawnInPlaceForScenario() const
    {
        static constexpr auto kLongestResize = std::chrono::seconds (1);
        if (resizeAskedAt && std::chrono::steady_clock::now() - *resizeAskedAt < kLongestResize) return false;
        return panelWidget != nullptr && panelWidget->drawnAtPresentSizeForScenario()
            && ! (callbacks.geometry && callbacks.geometry() != lastGeometry);
    }

    void refreshGeometry (std::uint32_t x11ExposedBackgroundArgb = 0)
    {
        if (! callbacks.geometry || ! host.isOpen())
            return;
        const auto wanted = callbacks.geometry();
        if (wanted != lastGeometry)
        {
            const bool shrinkingFromTop = wanted.y > lastGeometry.y && wanted.height < lastGeometry.height
                                       && wanted.width == lastGeometry.width;
            noteSizeAskedFor (wanted);
            lastGeometry = wanted;
            // A move resizes nothing, and a scale change on a surface that keeps its
            // size reports no resize either. Before the call, which can close the window.
            if (panelWidget != nullptr)
                panelWidget->noteActivity ("a geometry change");
            host.setGeometry ({ wanted.x, wanted.y, wanted.width, wanted.height,
                                wanted.scaleFactor, shrinkingFromTop ? x11ExposedBackgroundArgb : 0 });
        }
    }

    // Frame 30 rather than the first: the meter ballistics and any smoother have
    // settled by then, so two runs of the same panel produce the same picture.
    void captureFrameIfAsked (int frameWidth, int frameHeight)
    {
        if (capturePath.empty() || frameWidth < 1 || frameHeight < 1)
            return;
        if (++framesDrawn < (captureRegion ? 1 : 30))
            return;

        // GL counts rows from the bottom.
        int x = 0, y = 0, width = frameWidth, height = frameHeight;
        if (captureRegion)
        {
            x = std::clamp (captureRegion->x, 0, frameWidth);
            const int top = std::clamp (captureRegion->y, 0, frameHeight);
            width = std::clamp (captureRegion->x + captureRegion->width, x, frameWidth) - x;
            height = std::clamp (captureRegion->y + captureRegion->height, top, frameHeight) - top;
            y = frameHeight - top - height;
            captureRegion.reset();
            if (width < 1 || height < 1)
            {
                host.log ("the capture rectangle lies outside the frame; nothing written to %s", capturePath.c_str());
                capturePath.clear();
                return;
            }
        }

        std::vector<unsigned char> rgb (static_cast<std::size_t> (width)
                                        * static_cast<std::size_t> (height) * 3u);

        // The rows below are read back tightly packed. GL pads them to four bytes by
        // default, which skews every row whose width is not a multiple of four - the
        // plates happen to be today, but a scale factor decides that, not the layout.
        GLint previousAlignment = 4;
        glGetIntegerv (GL_PACK_ALIGNMENT, &previousAlignment);
        glPixelStorei (GL_PACK_ALIGNMENT, 1);
        glReadPixels (x, y, width, height, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
        glPixelStorei (GL_PACK_ALIGNMENT, previousAlignment);

        // GL reads bottom-up.
        std::vector<unsigned char> flipped (rgb.size());
        const std::size_t stride = static_cast<std::size_t> (width) * 3;
        for (int row = 0; row < height; ++row)
            std::copy (rgb.begin() + static_cast<std::ptrdiff_t> (stride * static_cast<std::size_t> (height - 1 - row)),
                       rgb.begin() + static_cast<std::ptrdiff_t> (stride * static_cast<std::size_t> (height - row)),
                       flipped.begin() + static_cast<std::ptrdiff_t> (stride * static_cast<std::size_t> (row)));

        if (! writePpm (capturePath, width, height, flipped))
            host.log ("could not write the capture to %s", capturePath.c_str());
        capturePath.clear();
    }

    void buildFonts (float scale, bool includeImages = true)
    {
       #ifndef DGL_NO_SHARED_RESOURCES
        auto& io = ImGui::GetIO();
        io.Fonts->Clear();
        const bool bold = view != nullptr && view->drawsBoldCaptions();
        fonts = buildPanelFonts (*io.Fonts, daf_resources::dejavusans_ttf,
                                 static_cast<int> (daf_resources::dejavusans_ttf_size), scale,
                                 view != nullptr && view->marksMissingGlyphs(),
                                 bold ? daf_resources::dejavusans_bold_ttf : nullptr,
                                 bold ? static_cast<int> (daf_resources::dejavusans_bold_ttf_size) : 0,
                                 view != nullptr ? view->panelFontSizes() : dw::FontSizes {});
        fontFallback.reserve (*io.Fonts);
        // Reserved before the pack and filled in after, so a knob costs three quads
        // rather than the thousand vertices a drawn dome does.
        knobAtlas.reserve (*io.Fonts, static_cast<int> (128.0f * std::max (1.0f, scale)));
        const int baseWidth = io.Fonts->TexDesiredWidth;
        const int baseRects = io.Fonts->CustomRects.Size;
        if (includeImages && view != nullptr)
            view->reserveAtlasImages (*io.Fonts);
        const bool hasImages = io.Fonts->CustomRects.Size > baseRects;
        io.FontDefault = fonts.band;
        io.Fonts->Build();
        if (hasImages)
        {
            // Filmstrips can fit individually but push the packed glyphs past the GPU limit.
            GLint limit = 0;
            glGetIntegerv (GL_MAX_TEXTURE_SIZE, &limit);
            if (limit > 0 && (io.Fonts->TexWidth > limit || io.Fonts->TexHeight > limit))
            {
                io.Fonts->TexDesiredWidth = baseWidth;
                buildFonts (scale, false);
                return;
            }
        }
        if (fonts.textEntry != nullptr) fontFallback.rasterise (*io.Fonts, *fonts.textEntry);
        knobAtlas.rasterise (*io.Fonts);
        if (includeImages && view != nullptr)
            view->rasteriseAtlasImages (*io.Fonts);
       #endif
        fontScale = scale;
    }

    void draw (float width, float height, float scale)
    {
        if (view == nullptr)
            return;

        ImGui::SetNextWindowPos (ImVec2 (0.0f, 0.0f));
        ImGui::SetNextWindowSize (ImVec2 (width, height));
        ImGui::PushStyleVar (ImGuiStyleVar_WindowPadding, ImVec2 (0.0f, 0.0f));
        ImGui::PushStyleVar (ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor (ImGuiCol_WindowBg, ImVec4 (0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::Begin ("##panel", nullptr,
                      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                      | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar
                      | ImGuiWindowFlags_NoScrollWithMouse
                      | ImGuiWindowFlags_NoBringToFrontOnFocus
                      | ImGuiWindowFlags_NoSavedSettings);

        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        const bool light = usesLightPalette();
        ctx.theme = &consolePalette (light).widgets;
        ctx.fonts = &fonts;
        ctx.knobAtlas = &knobAtlas;
        ctx.drag = &drag;
        ctx.scale = scale;

        // The child is the plate: the frame runs along its own edges and the body
        // sits inside the margin. The shadow the JUCE backdrop cast has nowhere to
        // fall here - it would land on the plate itself - so the frame carries the
        // panel on its own. An inline view takes no plate and gets the whole child.
        const float margin = view->wantsPlate() ? kPlateMargin * scale : 0.0f;
        if (view->wantsPlate())
        {
            const float rounding = kPlateRounding * scale;
            ctx.dl->AddRectFilled (ImVec2 (0.0f, 0.0f), ImVec2 (width, height),
                                   light ? ctx.theme->panelFill : rgba (kPlateFill), rounding);
            ctx.dl->AddRect (ImVec2 (0.5f, 0.5f), ImVec2 (width - 0.5f, height - 0.5f),
                             light ? ctx.theme->panelBorder : rgba (kPlateBorder), rounding, 0, scale);
        }

        const ImVec2 bodyTl (margin, margin);
        const ImVec2 body (std::max (1.0f, width - margin * 2.0f),
                           std::max (1.0f, height - margin * 2.0f));

        const ScopedPanelFontFallback fallback (view->marksMissingGlyphs() ? &fontFallback : nullptr);
        const auto cpuBefore = threadCpuTime();
        view->draw (ctx, bodyTl, body);
        viewCpu += threadCpuTime() - cpuBefore;
        dw::drawDragBubble (ctx);
        if (const float dim = coverDim(); dim > 0.0f)
            ImGui::GetForegroundDrawList()->AddRectFilled (ImVec2 (0.0f, 0.0f), ImVec2 (width, height),
                                                           ImGui::GetColorU32 (ImVec4 (0.0f, 0.0f, 0.0f, dim)));

        // A field or menu that opens asks for the keyboard, which a child the click
        // did not focus (Windows) might then get and keep for itself. Asked even when
        // the child believes it has it: on X11 a focus event the pointer caused marks
        // it focused while the keys still go to the parent.
        const bool capturing = view->capturesKeyboard();
        if (capturing && ! wasCapturing && panelWidget != nullptr)
            if (auto* window = host.window())
            {
                callOutOfFrame ([window] { window->focus(); });
                ++keyboardRequests;
            }
        wasCapturing = capturing;

        // A click outside the panel lands on the host's dim overlay rather than
        // here, because the child is exactly the plate.
        if (view->takeDismissRequest())
            requestDismiss();
        else if (view->escapeDismisses() && dw::shortcutsAvailable (ctx)
                 && ImGui::IsKeyPressed (ImGuiKey_Escape, false))
            requestDismiss();

        forwardShortcuts (ctx);

        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar (2);
    }

    void forwardShortcuts (const dw::Context& ctx)
    {
        if (! callbacks.shortcut || ! dw::shortcutsAvailable (ctx)
            || (view != nullptr && view->capturesKeyboard()))
            return;

        const auto& io = ImGui::GetIO();
        const auto forward = [&] (ImGuiKey key)
        {
            if (! ImGui::IsKeyPressed (key, false))
                return;
            // Dear ImGui reports Cmd as Ctrl on macOS (ConfigMacOSXBehaviors), and
            // the chord keeps the platform's own names.
           #if defined (__APPLE__)
            const auto shortcut = shellShortcutFor ({ key, io.KeySuper, io.KeyCtrl, io.KeyShift, io.KeyAlt });
           #else
            const auto shortcut = shellShortcutFor ({ key, io.KeyCtrl, io.KeySuper, io.KeyShift, io.KeyAlt });
           #endif
            if (shortcut && (view == nullptr || ! view->claimsShortcut (*shortcut)))
                callOutOfFrame ([&] { callbacks.shortcut (*shortcut); });
        };
        for (const auto& binding : shortcutBindings())
            forward (binding.key);
        for (const auto key : kSessionKeys)
            forward (key);

        if (view == nullptr || view->wantsPlate() || shellKeys != PanelShellKeys::all
            || ! io.KeyCtrl || io.KeySuper || io.KeyShift || io.KeyAlt)
            return;
        static constexpr std::array<ShortcutBinding, 4> stages { {
            { ImGuiKey_1, ShellShortcut::recordingStage },
            { ImGuiKey_2, ShellShortcut::mixingStage },
            { ImGuiKey_3, ShellShortcut::masteringStage },
            { ImGuiKey_4, ShellShortcut::auxStage }
        } };
        for (const auto& binding : stages)
            if (ImGui::IsKeyPressed (binding.key, false) && ! view->claimsShortcut (binding.shortcut))
                callOutOfFrame ([&] { callbacks.shortcut (binding.shortcut); });
    }

    void requestDismiss()
    {
        if (auto callback = callbacks.dismissed)
            callOutOfFrame (callback);
    }

    // Windows delivers focus and size messages before the call that caused them
    // returns, so a call from the frame to the shell or the window system can run
    // another window's handlers first, and a Dear ImGui widget's handler makes its
    // own context current. The rest of the frame, End() and the framework's
    // Render() with it, has to go on in this panel's.
    template <typename Call>
    static void callOutOfFrame (Call&& call)
    {
        ImGuiContext* const frame = ImGui::GetCurrentContext();
        call();
        ImGui::SetCurrentContext (frame);
    }

    // Declared last so the host - whose teardown reaches back through the callbacks
    // below - is destroyed before the state those callbacks touch.
    Callbacks callbacks;
    std::unique_ptr<a11y::AccessibilityBridge> accessibility;
    bool accessibilityAttachTried = false;

    void pumpAccessibility (DGL::Window& window)
    {
        if (accessibility == nullptr)
            return;
        // The native handle is first certain once the window pumps.
        if (! accessibilityAttachTried)
        {
            accessibilityAttachTried = true;
            a11y::NativeWindow native;
            native.handle = window.getNativeWindowHandle();
           #if defined(_WIN32)
            native.system = a11y::NativeWindow::System::win32;
           #elif defined(__APPLE__)
            native.system = a11y::NativeWindow::System::cocoa;
           #else
            native.system = window.getApp().getWindowSystem() == DGL::Application::kWindowSystemWayland
                                ? a11y::NativeWindow::System::wayland
                                : a11y::NativeWindow::System::x11;
           #endif
            accessibility->attach (native);
            accessibility->setHidden (! shown);
        }
        accessibility->pump();
    }

    void releaseAccessibility()
    {
        accessibilityAttachTried = false;
        if (accessibility != nullptr)
            accessibility->detach();
    }

    std::unique_ptr<DuskPanelView> view;
    PanelWidget* panelWidget = nullptr;
    bool wasCapturing = false;
    int keyboardRequests = 0;
    dw::Fonts fonts;
    float fontScale = 0.0f;
    PanelFontFallback fontFallback;
    dw::KnobAtlas knobAtlas;
    dw::DragState drag;
    Geometry lastGeometry;
    std::pair<std::uint32_t, std::uint32_t> sizeAskedFor { 0, 0 };
    std::optional<std::chrono::steady_clock::time_point> resizeAskedAt;   // until the child has it
    PanelShellKeys shellKeys = PanelShellKeys::all;
    std::string capturePath;
    struct CaptureRegion { int x, y, width, height; };
    std::optional<CaptureRegion> captureRegion;
    int framesDrawn = 0;
    bool shown = true;
    std::optional<float> coversPanels;
    std::unique_ptr<PanelCover> panelCover;
    std::uint64_t openedStamp = 0;
    std::chrono::steady_clock::time_point latePressUntil {};

    std::chrono::milliseconds frameFloor() const
    {
        return view != nullptr ? std::max (kFrameFloor, view->frameFloor()) : kFrameFloor;
    }
    std::uint64_t completedFrames = 0;
    std::chrono::nanoseconds frameCpu {}, viewCpu {};
    bool framesPausedForScenario = false;
    bool paced = true;
    std::string logTag;
    DuskImGuiHost host;
};

void DuskPanelWindow::setCoversPanels (std::optional<float> dim)
{
    if (dim)
        impl->coverPanels (*dim);
    else
        impl->stopCoveringPanels();
}

DuskPanelWindow::DuskPanelWindow (std::string className, std::string logTag,
                                  std::string displayName)
    : impl (new Impl (std::move (className), std::move (logTag), std::move (displayName)))
{
    liveWindows().push_back (this);
    DuskImGuiHost::Callbacks callbacks;
    callbacks.createWidget = [this] (DGL::Window& window) -> std::unique_ptr<DGL::TopLevelWidget>
    {
        // X11 delivers a held key's auto-repeat as release/press pairs, and Dear ImGui
        // applies one transition per key per frame, so on slow frames the pairs queue
        // up and a released key keeps reading down: a held virtual keyboard key sounds
        // its note again after release. Dear ImGui repeats held keys itself. The
        // notepad keeps the system repeat, which is what repeats a held letter there.
        window.setIgnoringKeyRepeat (true);
        auto widget = std::unique_ptr<Impl::PanelWidget> (new Impl::PanelWidget (window, *impl));
        impl->panelWidget = widget.get();
        impl->buildFonts (static_cast<float> (window.getScaleFactor()));
        return std::unique_ptr<DGL::TopLevelWidget> (widget.release());
    };
    callbacks.checkGraphics = [] (const char*, const char*) { return std::string(); };
    callbacks.widgetReleased = [this]
    {
        impl->panelWidget = nullptr;
        impl->wasCapturing = false;
        // The fonts and the baked dome live in the atlas the widget owned.
        impl->fonts = {};
        impl->fontScale = 0.0f;
        impl->fontFallback = PanelFontFallback {};
        impl->knobAtlas = {};
        impl->drag = {};
    };
    callbacks.closed = [this]
    {
        impl->stopGeometryPolling();
        impl->view.reset();
        if (auto callback = impl->callbacks.closed)
            callback();
    };
    impl->host.setCallbacks (std::move (callbacks));
}

DuskPanelWindow::~DuskPanelWindow()
{
    impl->stopCoveringPanels();
    auto& windows = liveWindows();
    windows.erase (std::remove (windows.begin(), windows.end(), this), windows.end());
}

void DuskPanelWindow::setCallbacks (Callbacks callbacks)
{
    impl->callbacks = std::move (callbacks);
}

void DuskPanelWindow::setShellKeys (PanelShellKeys keys) noexcept
{
    impl->shellKeys = keys;
}

void DuskPanelWindow::setTakesKeyboardOnOpen (bool takes) noexcept
{
    impl->host.setTakesKeyboardOnOpen (takes);
}

PanelShellKeys DuskPanelWindow::openShellKeys() noexcept
{
    auto strictest = PanelShellKeys::all;
    for (const auto* window : liveWindows())
        if (window->isOpen())
            strictest = std::max (strictest, window->impl->shellKeys);
    return strictest;
}

bool DuskPanelWindow::hasOpenModal() noexcept
{
    for (const auto* window : liveWindows())
        if (window->isOpen() && window->impl->view != nullptr && window->impl->view->wantsPlate())
            return true;
    return false;
}

void DuskPanelWindow::setView (std::unique_ptr<DuskPanelView> view)
{
    impl->view = std::move (view);
}

DuskPanelWindow::PlateSize DuskPanelWindow::plateSize() const
{
    if (impl->view == nullptr)
        return {};
    const auto body = impl->view->preferredSize();
    const auto frame = impl->view->wantsPlate() ? static_cast<int> (kPlateMargin) * 2 : 0;
    return { static_cast<int> (body.x) + frame, static_cast<int> (body.y) + frame };
}

float DuskPanelWindow::dimAlpha() const
{
    return impl->view != nullptr ? impl->view->dimAlpha() : 0.55f;
}

void DuskPanelWindow::captureNextFrameTo (std::string path)
{
    impl->capturePath = std::move (path);
    impl->captureRegion.reset();
    impl->framesDrawn = 0;
}

void DuskPanelWindow::captureNextFrameRegionTo (std::string path, int x, int y, int width, int height)
{
    impl->capturePath = std::move (path);
    impl->captureRegion = Impl::CaptureRegion { x, y, width, height };
    impl->framesDrawn = 0;
    wake();
}

void DuskPanelWindow::setKeepAtBottom (bool keep) noexcept
{
    impl->host.setKeepAtBottom (keep);
}

void DuskPanelWindow::setKeepOnTop (bool keep)
{
    impl->host.setKeepOnTop (keep);
}

bool DuskPanelWindow::open (std::uintptr_t nativeParent, Geometry geometry)
{
    impl->openedStamp = PanelCover::stamp();
    impl->lastGeometry = geometry;
    impl->sizeAskedFor = { geometry.width, geometry.height };
    impl->framesDrawn = 0;
    impl->shown = true;
    // A panel's action can open another panel from inside its own frame, and the new
    // panel's widget makes its own Dear ImGui context current.
    ImGuiContext* const caller = ImGui::GetCurrentContext();
    const bool opened = impl->host.open (nativeParent, { geometry.x, geometry.y, geometry.width,
                                                         geometry.height, geometry.scaleFactor });
    ImGui::SetCurrentContext (caller);
    if (! opened)
        return false;

    impl->startGeometryPolling();
    return true;
}

const std::string& DuskPanelWindow::lastOpenFailure() const noexcept
{
    return impl->host.lastOpenFailure();
}

void DuskPanelWindow::setGeometry (Geometry geometry)
{
    impl->noteSizeAskedFor (geometry);
    impl->host.setGeometry ({ geometry.x, geometry.y, geometry.width, geometry.height,
                              geometry.scaleFactor });
}

void DuskPanelWindow::refreshGeometry (std::uint32_t x11ExposedBackgroundArgb)
{
    impl->refreshGeometry (x11ExposedBackgroundArgb);
}

void DuskPanelWindow::close()
{
    impl->stopCoveringPanels();
    // The host may finish closing later; nothing asked of the old child acts.
    if (impl->accessibility != nullptr)
        impl->accessibility->invalidate();
    impl->host.close();
}

a11y::AccessibilityBridge& DuskPanelWindow::accessibility()
{
    if (impl->accessibility == nullptr)
        impl->accessibility = std::make_unique<a11y::AccessibilityBridge>();
    return *impl->accessibility;
}

bool DuskPanelWindow::copyText (const std::string& text)
{
    auto* window = impl->host.window();
    return window != nullptr && window->setClipboard (nullptr, text.c_str(), text.size() + 1);
}

bool DuskPanelWindow::isOpen() const noexcept
{
    return impl->host.isOpen();
}

void DuskPanelWindow::retire (std::unique_ptr<DuskPanelWindow> window)
{
    if (window == nullptr || ! window->isOpen())
        return;
    auto* closing = window.release();
    Callbacks callbacks;
    callbacks.closed = [closing] { dusk::callAsync ([closing] { delete closing; }); };
    closing->setCallbacks (std::move (callbacks));
    closing->setShellKeys (PanelShellKeys::all);
    closing->close();
}

bool DuskPanelWindow::setShown (bool shown)
{
    if (! impl->host.setShown (shown))
        return false;
    impl->shown = shown;
    if (impl->accessibility != nullptr)
        impl->accessibility->setHidden (! shown);
    impl->pace (shown);
    if (shown) wake();
    else if (impl->panelWidget != nullptr)
    {
        impl->panelWidget->dropWaitingKeys();
        impl->panelWidget->forgetScenarioInput();
    }
    return true;
}

bool DuskPanelWindow::isShown() const noexcept
{
    return impl->host.isShown();
}

bool DuskPanelWindow::offerShellKey (const std::string& description, std::uint32_t character)
{
    if (! capturesKeyboard())
        return false;
   #if ! defined (__APPLE__)
    if (impl->panelWidget->hasKeyboard()) return true;
   #endif
    impl->panelWidget->replayShellKey (description, character);
    return true;
}

bool DuskPanelWindow::takeKeptKey (const std::string& description, std::uint32_t character)
{
    if (! isOpen() || impl->view == nullptr || impl->panelWidget == nullptr)
        return false;
    const auto chord = parseKeyDescription (description);
    if (! chord || ! impl->view->keepsKey (*chord))
        return false;
    if (chord->command() || ! impl->panelWidget->hasKeyboard())
        impl->panelWidget->replayShellKey (description, character);
    return true;
}

bool DuskPanelWindow::claimsShellKey (const std::string& description) const
{
    if (! isOpen() || impl->view == nullptr)
        return false;
    const auto chord = parseKeyDescription (description);
    const auto shortcut = chord.has_value() ? shellShortcutFor (*chord) : std::nullopt;
    return shortcut.has_value() && impl->view->claimsShortcut (*shortcut);
}

// Input queued now lands in the next frame, so two drawn frames put it in the third.
bool DuskPanelWindow::takesPointerForScenario() const noexcept
{
    return isOpen() && impl->panelWidget != nullptr && impl->panelWidget->framesShown >= 2;
}
bool DuskPanelWindow::clickControlForScenario (const std::string& control)
{
    ImVec2 point;
    if (! isOpen() || impl->view == nullptr || impl->panelWidget == nullptr
        || ! impl->view->controlPointForScenario (control, point)) return false;
    if (auto* window = impl->host.window()) window->focus();
    impl->panelWidget->sendOnceTakenForScenario ([widget = impl->panelWidget, point]
    { widget->clickForScenario (point); });
    return true;
}
bool DuskPanelWindow::clickControlOnceDrawnForScenario (const std::string& control)
{
    if (! isShown() || impl->panelWidget == nullptr || takesPointerForScenario())
        return clickControlForScenario (control);
    if (auto* window = impl->host.window()) window->focus();
    impl->panelWidget->clickOnceDrawnForScenario (control);
    return true;
}
std::optional<ImVec4> DuskPanelWindow::controlRectForScenario (const std::string& control) const
{
    ImVec2 min, max;
    if (! isOpen() || impl->view == nullptr || ! impl->view->controlRectForScenario (control, min, max))
        return std::nullopt;
    return ImVec4 (min.x, min.y, max.x, max.y);
}

std::optional<ImVec2> DuskPanelWindow::controlAtForScenario (const std::string& control, float position) const
{
    ImVec2 point;
    if (! isOpen() || impl->view == nullptr || ! impl->view->controlPointForScenario (control, point, position))
        return std::nullopt;
    return point;
}
bool DuskPanelWindow::doubleClickControlForScenario (const std::string& control)
{
    ImVec2 point;
    if (! isOpen() || impl->view == nullptr || impl->panelWidget == nullptr
        || ! impl->view->controlPointForScenario (control, point)) return false;
    if (auto* window = impl->host.window()) window->focus();
    impl->panelWidget->sendOnceTakenForScenario ([widget = impl->panelWidget, point]
    { widget->doubleClickForScenario (point); });
    return true;
}
bool DuskPanelWindow::dragControlForScenario (const std::string& control, int pixelsUp)
{
    if (! isShown() || ! takesPointerForScenario()) return false;
    const auto point = controlAtForScenario (control);
    return point && impl->panelWidget->dragForScenario (*point, pixelsUp);
}
bool DuskPanelWindow::inputForScenario (const std::string& input)
{
    if (! isOpen() || impl->panelWidget == nullptr) return false;
    return impl->panelWidget->inputForScenario (input);
}
bool DuskPanelWindow::typeForScenario (const std::string& text)
{
    if (! isOpen() || impl->panelWidget == nullptr) return false;
    impl->panelWidget->typeForScenario (text);
    return true;
}
std::optional<std::string> DuskPanelWindow::activeInputTextForScenario() const
{
    if (! isOpen() || impl->panelWidget == nullptr) return std::nullopt;
    return impl->panelWidget->activeInputTextForScenario();
}
const ImDrawData* DuskPanelWindow::drawDataForScenario() const noexcept
{
    if (! isShown() || drawingForScenario() || impl->panelWidget == nullptr) return nullptr;
    return impl->panelWidget->drawDataForScenario();
}
bool DuskPanelWindow::scrollForScenario (float wheel)
{
    if (! isOpen() || impl->panelWidget == nullptr) return false;
    impl->panelWidget->scrollForScenario (wheel);
    return true;
}
bool DuskPanelWindow::hoverControlForScenario (const std::string& control)
{
    ImVec2 point;
    if (! isOpen() || impl->view == nullptr || impl->panelWidget == nullptr
        || ! impl->view->controlPointForScenario (control, point)) return false;
    impl->panelWidget->hoverForScenario (point);
    return true;
}
bool DuskPanelWindow::pointerControlForScenario (const std::string& control, float position, bool pressed,
                                                 int modifiers)
{
    ImVec2 point;
    if (! isOpen() || impl->view == nullptr || impl->panelWidget == nullptr
        || ! impl->view->controlPointForScenario (control, point, position)) return false;
    impl->panelWidget->sendOnceTakenForScenario ([widget = impl->panelWidget, point, pressed, modifiers]
    { widget->pointerForScenario (point, pressed, modifiers); });
    return true;
}
bool DuskPanelWindow::keyboardFocusForScenario (bool focused)
{
    if (! isOpen() || impl->panelWidget == nullptr) return false;
    impl->panelWidget->focusForScenario (focused);
    return true;
}
bool DuskPanelWindow::focusForScenario()
{
    if (! isOpen() || impl->panelWidget == nullptr || impl->host.window() == nullptr) return false;
    impl->host.window()->focus();
    impl->panelWidget->focusForScenario (true);
    impl->panelWidget->noteScenarioInput();
    return true;
}
bool DuskPanelWindow::hasKeyboardForScenario() const noexcept
{
    return isOpen() && impl->panelWidget != nullptr && impl->panelWidget->hasKeyboard();
}
std::uint64_t DuskPanelWindow::completedFramesForScenario() const noexcept
{
    return impl->completedFrames;
}
DuskPanelWindow::FrameCpu DuskPanelWindow::frameCpuForScenario() const noexcept
{
    return { impl->frameCpu, impl->viewCpu };
}
std::uint64_t DuskPanelWindow::observeFramesForScenario() noexcept
{
    if (auto* widget = impl->panelWidget)
    {
        widget->firstFrameCause = nullptr;
        widget->latestFrameCause = nullptr;
        widget->systemRepaints = 0;
    }
    return impl->completedFrames;
}
std::uint64_t DuskPanelWindow::systemRepaintsForScenario() const noexcept
{
    const auto* widget = impl->panelWidget;
    return widget != nullptr ? widget->systemRepaints : 0;
}
std::string DuskPanelWindow::frameCausesForScenario() const
{
    const auto* widget = impl->panelWidget;
    if (! isOpen() || widget == nullptr || widget->firstFrameCause == nullptr)
        return {};
    return std::string ("first for ") + widget->firstFrameCause
           + ", latest for " + widget->latestFrameCause
           + ", system repaints " + std::to_string (widget->systemRepaints);
}
void DuskPanelWindow::pauseFramesForScenario (bool paused) noexcept
{
    impl->framesPausedForScenario = paused;
}
bool DuskPanelWindow::capturesKeyboard() const noexcept
{
    return isOpen() && impl->view != nullptr && impl->panelWidget != nullptr && impl->view->capturesKeyboard();
}
bool DuskPanelWindow::capturesKeyboardForScenario() const noexcept
{
    return isOpen() && impl->view != nullptr && impl->view->capturesKeyboard();
}
float DuskPanelWindow::coverDimDrawnForScenario() const noexcept
{
    return impl->panelWidget != nullptr ? static_cast<float> (impl->panelWidget->drawnCoverStep) / 64.0f : 0.0f;
}

int DuskPanelWindow::keyboardRequestsForScenario() const noexcept
{
    return impl->keyboardRequests;
}
bool DuskPanelWindow::ignoresKeyRepeatForScenario() const noexcept
{
    const auto* window = impl->host.window();
    return window != nullptr && window->isIgnoringKeyRepeat();
}
std::uintptr_t DuskPanelWindow::nativeWindowHandleForScenario() const noexcept
{
    const auto* window = impl->host.window();
    return window != nullptr ? window->getNativeWindowHandle() : 0;
}
bool DuskPanelWindow::usesWaylandForScenario() const noexcept
{
    const auto* window = impl->host.window();
    return window != nullptr && window->getApp().getWindowSystem() == DGL::Application::kWindowSystemWayland;
}
std::optional<GlyphTally> DuskPanelWindow::nameGlyphsForScenario() const
{
    if (impl->view == nullptr) return std::nullopt;
    return impl->view->nameGlyphsForScenario();
}
void DuskPanelWindow::expectInputForScenario()
{
    if (isOpen() && impl->panelWidget != nullptr)
    {
        impl->panelWidget->noteScenarioInput();
        impl->panelWidget->noteActivity ("scenario input");
    }
}
void DuskPanelWindow::wake()
{
    if (isOpen() && impl->panelWidget != nullptr)
        impl->panelWidget->noteActivity ("a wake from its owner");
}
void DuskPanelWindow::closeLists()
{
    if (! isOpen() || impl->view == nullptr) return;
    // A list left open keeps the panel drawing (frameWanted) and the next of those
    // frames closes it; a wake here would draw a panel with none open for kInputHold.
    impl->view->closeLists();
}
void DuskPanelWindow::sessionReplaced()
{
    if (! isOpen() || impl->view == nullptr) return;
    impl->view->sessionReplaced();
    wake();
}
void DuskPanelWindow::holdInputForScenario (int count) noexcept
{
    scenarioInputHeldBack = std::max (0, scenarioInputHeldBack + count);
}
bool DuskPanelWindow::inputSeenForScenario() noexcept
{
    return panelsWithUnseenScenarioInput == 0 && scenarioInputHeldBack == 0;
}
bool DuskPanelWindow::drawnSinceForScenario (std::chrono::steady_clock::time_point since) noexcept
{
    const auto& windows = liveWindows();
    return std::all_of (windows.begin(), windows.end(), [since] (const auto* window)
    {
        const auto* widget = window->impl->panelWidget;
        if (! window->isOpen() || ! window->isShown() || window->impl->framesPausedForScenario || widget == nullptr)
            return true;
        return window->impl->drawnInPlaceForScenario()
            && (widget->frameBegunForScenario() >= since || widget->drawnCurrentForScenario());
    });
}
bool DuskPanelWindow::drawingForScenario() noexcept
{
    return panelFramesDrawing > 0;
}
std::optional<float> DuskPanelWindow::takeClockAfterRestForScenario()
{
    if (! isOpen() || impl->panelWidget == nullptr)
        return std::nullopt;
    return std::exchange (impl->panelWidget->clockAfterGap, std::nullopt);
}
void DuskPanelWindow::framesOnDemandForScenario (bool onDemand, bool floor) noexcept
{
    scenarioFramesOnDemand = onDemand;
    scenarioFrameFloor = floor;
}
DuskPanelWindow* DuskPanelWindow::openForScenario (const std::string& logTag) noexcept
{
    // One still being torn down counts as open, but a newer one with its tag comes first.
    DuskPanelWindow* closing = nullptr;
    for (auto* window : liveWindows())
    {
        if (! window->isOpen() || window->impl->logTag != logTag) continue;
        if (! window->impl->host.isClosing()) return window;
        closing = window;
    }
    return closing;
}
bool DuskPanelWindow::takesTextForScenario()
{
    const auto& windows = liveWindows();
    return std::any_of (windows.begin(), windows.end(),
                        [] (const auto* window) { return window->activeInputTextForScenario().has_value(); });
}
std::vector<std::string> DuskPanelWindow::closingForScenario()
{
    std::vector<std::string> tags;
    for (const auto* window : liveWindows())
        if (window->impl->host.isClosing())
            tags.push_back (window->impl->logTag);
    return tags;
}
std::vector<std::string> DuskPanelWindow::behindForScenario()
{
    std::vector<std::string> tags;
    for (const auto* window : liveWindows())
    {
        const auto* widget = window->impl->panelWidget;
        if (window->isOpen() && window->isShown() && ! window->impl->framesPausedForScenario
            && widget != nullptr
            && ! (window->impl->drawnInPlaceForScenario() && widget->drawnCurrentForScenario()))
            tags.push_back (window->impl->logTag);
    }
    return tags;
}
} // namespace duskstudio::imgui
