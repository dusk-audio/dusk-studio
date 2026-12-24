#pragma once

#include "AtlasImage.h"
#include "PanelText.h"
#include "ShellShortcut.h"

#include <DuskWidgets.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace duskstudio::a11y
{
class AccessibilityBridge;
}

namespace duskstudio::imgui
{
// A key and the modifiers held with it.
struct KeyChord
{
    ImGuiKey key = ImGuiKey_None;
    bool ctrl = false;
    bool super = false;
    bool shift = false;
    bool alt = false;

    // Cmd on macOS, Ctrl elsewhere; either one, the way the JUCE editors read it.
    bool command() const noexcept { return ctrl || super; }
};

// Reads a key the way JUCE's KeyPress describes one: "ctrl + E", "shift + cursor left",
// "delete", "]". "command" is Cmd on macOS and Ctrl elsewhere. Empty for a key or a
// modifier it does not know.
std::optional<KeyChord> parseKeyDescription (const std::string& description);

// Shell names differ from ImGui's debug names. Empty for modifiers and unmapped keys.
std::string shellKeyName (ImGuiKey key);

// Every key pressed this frame that has a shell name, described as JUCE's KeyPress
// describes it with the modifiers held. For a view that passes keys on to the shell.
std::vector<std::string> pressedShellKeys();

// The character a chord types on a US layout, which a platform key event carries
// beside its key code. Zero with Ctrl, Cmd or Alt held and for a key that types nothing.
std::uint32_t shellKeyText (const KeyChord& chord);

// The shell shortcut a panel passes on for a key: a bare transport key, Shift with a
// bracket for the punch pair, or the command key with Z, Y, S or Q for Undo, Redo,
// Save, Save As and Quit. Empty for every other key, which the panel keeps.
std::optional<ShellShortcut> shellShortcutFor (const KeyChord& chord);

// What a native panel implements. The view owns its parameters and draws into the
// frame the window gives it; everything around the body - the dim, the panel plate,
// dismissal, the shortcut gate - belongs to the window.
class DuskPanelView
{
public:
    virtual ~DuskPanelView() = default;
    virtual bool controlPointForScenario (const std::string&, ImVec2&, float = 0.5f) const { return false; }
    // Where the last frame drew the control, in the window's pixels.
    virtual bool controlRectForScenario (const std::string&, ImVec2& /*min*/, ImVec2& /*max*/) const { return false; }
    virtual bool inputSettledForScenario() const { return true; }

    // The body's size in design pixels, before the window's scale. Read every frame,
    // so a view whose layout depends on its own state may change it between frames.
    virtual ImVec2 preferredSize() const = 0;

    // Draw the body. `origin` is the body's top-left in window coordinates and
    // `size` is what the window could actually grant, which is the preferred size
    // unless the host window is too small for it.
    virtual void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2 size) = 0;

    // How dark the DAW behind the panel goes. A framework child is opaque, so the
    // dim is the host's to paint behind it; this is what the panel asks for. The
    // processing editors use the lighter 0.28 so the strip meters stay readable
    // while auditioning; decision panels keep the 0.55 default.
    virtual float dimAlpha() const { return 0.55f; }

    // False for a view that is not a modal - an inline editor sitting inside a stage
    // rather than floating over one. The window then draws no plate and hands the view
    // its whole rectangle, which the view fills with its own panel surface.
    virtual bool wantsPlate() const { return true; }
    virtual bool followsAppearance() const { return false; }

    // True for a view that draws the dim over itself and keeps presses under it from
    // its controls, as the console does, reading PanelCover::darkest for the windows
    // covering every panel. The window then leaves that cover to the view.
    virtual bool drawsCover() const { return false; }

    // A view that binds a shell shortcut's key to its own input - the virtual
    // keyboard's note letters, the audio editor's own undo - claims it here, and the
    // window stops forwarding it. Claim implies consume: a claimed key never reaches
    // the shell.
    virtual bool claimsShortcut (ShellShortcut) const { return false; }

    // A key the view keeps wherever it arrives, the shell's own bindings for it
    // included: the virtual keyboard's layout, which plays with or without the
    // command key.
    virtual bool keepsKey (const KeyChord&) const { return false; }

    // False keeps Escape inside the view (a text field being edited, a popup that
    // should close first). The window dismisses on Escape only when this is true.
    virtual bool escapeDismisses() const { return true; }

    // True while a text field is being edited or a menu is open: every key is the
    // view's then, and one the shell received instead is replayed into the child
    // (see DuskPanelWindow::offerShellKey).
    virtual bool capturesKeyboard() const { return false; }

    // A view that closes itself - a Cancel button, or the shortcut that opened it
    // pressed again - raises this and the window dismisses. Cleared by the read,
    // because a framework child has no parent chain for an unhandled key to walk
    // the way a JUCE modal body did.
    virtual bool takeDismissRequest() { return false; }

    // A view that draws a bitmap puts it in the font atlas, the way the knob's baked
    // dome does, so it costs a quad and no draw call of its own. Reserve runs before
    // the atlas is packed and rasterise after it is built and before the texture is
    // uploaded; both are called again whenever the atlas is rebuilt for a new scale.
    virtual void reserveAtlasImages (ImFontAtlas&) {}
    virtual void rasteriseAtlasImages (ImFontAtlas&) {}

    // True for a view that draws names in nameFace, or other text from outside the app
    // such as a repository's pack names in the text entry face. That face then draws a
    // character it lacks as the replacement mark rather than as '?'. Read when the
    // atlas is built.
    virtual bool marksMissingGlyphs() const { return false; }

    // True for a view that sets captions in the bold roles, which then get faces of
    // their own. Read when the atlas is built; any other view's bold roles are its
    // regular faces, so its atlas does not carry five faces it never draws.
    virtual bool drawsBoldCaptions() const { return false; }

    virtual DuskWidgets::FontSizes panelFontSizes() const { return {}; }

    // The names the last whole frame drew: track, region, take and session names.
    virtual GlyphTally nameGlyphsForScenario() const { return {}; }

    // The window lost the keyboard focus. A button held when that happens may
    // never report its release (a Wayland pointer leaving the window sends
    // none), so a view that sounds or edits for as long as a button is held
    // lets go here. Not a sign the user left the panel: an X11 window manager
    // moves the focus between the child and its parent on a press inside it.
    virtual void focusLost() {}

    // The user turned to something outside the panel (see
    // DuskPanelWindow::closeLists): a list or menu left open closes.
    virtual void closeLists() {}

    // The shell opened another session in what the view shows (see
    // DuskPanelWindow::sessionReplaced): a value being typed for the one
    // before is dropped rather than written into the new one.
    virtual void sessionReplaced() {}

    // Everything the body draws from that input does not change, folded into one
    // value, read between frames. The window draws when it changes, on input and
    // on a slow floor, and otherwise leaves the last frame up. Empty asks for a
    // frame whenever the window can draw one: what a view that cannot say gets,
    // and what one in the middle of an animation returns.
    virtual std::optional<std::uint64_t> liveStamp() { return std::nullopt; }

    // The slowest the window draws whatever else happens, so a change the stamp
    // misses is late rather than lost. A view whose stamp folds in everything it
    // draws can rest longer, sparing an idle desktop the wake-ups.
    virtual std::chrono::milliseconds frameFloor() const { return std::chrono::milliseconds (250); }
};

// Folds values into a liveStamp.
struct StampHash
{
    std::uint64_t value = 1469598103934665603ull;

    template <typename T>
    StampHash& add (const T& item) noexcept
    {
        static_assert (std::is_trivially_copyable<T>::value, "hash the bytes of plain values only");
        const auto* bytes = reinterpret_cast<const unsigned char*> (&item);
        for (std::size_t i = 0; i < sizeof (T); ++i)
            value = (value ^ bytes[i]) * 1099511628211ull;
        return *this;
    }

    StampHash& add (const std::string& text) noexcept
    {
        add (text.size());
        for (const char c : text)
            add (c);
        return *this;
    }
};

// A native modal panel over the JUCE shell.
//
// The child covers the panel's plate and nothing more, because a framework child is
// an opaque native surface: one sized to the whole window would paint black over the
// DAW instead of dimming it. The dim and the click-outside test therefore stay on the
// host's side, exactly as the session notepad already arranges them, and the caller
// keeps a dim overlay behind the child sized from plateSize().
class DuskPanelWindow final
{
public:
    // The plate's size in design pixels: the body its view asks for plus the frame
    // drawn around it. What the caller centres in the host window. Zero until a view
    // is set.
    struct PlateSize
    {
        int width = 0;
        int height = 0;
    };

    struct Geometry
    {
        int x = 0;
        int y = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        double scaleFactor = 1.0;
    };

    struct Callbacks
    {
        // Escape, or a click outside the panel plate. The caller decides what that
        // means; close() is not implied.
        std::function<void()> dismissed;

        // The window has finished closing, whether the caller asked for it or a
        // graphics failure forced it.
        std::function<void()> closed;

        // A shell shortcut the view did not claim, reported from inside the panel's
        // frame: whatever it does must not run before that frame is out.
        std::function<void (ShellShortcut)> shortcut;

        // The pointer went down inside the panel. Panels beside it never hear of
        // the press, so the caller tells them (closeLists).
        std::function<void()> pressed;

        // Where the child belongs now. Polled while the window is open so a host
        // resized underneath it follows without every caller having to listen for
        // one; leaving it empty pins the child to the geometry open() was given.
        std::function<Geometry()> geometry;

        // How dark a surface its owner put over the panel makes it, 0 for none. The
        // panel draws that dim over itself and its controls ignore presses and the
        // wheel, as the owner's own do under that surface.
        std::function<float()> coverDim;
    };

    // `logTag` prefixes this window's diagnostics and names its first-frame marker,
    // so one panel that ends a run inside its first frame does not refuse the others.
    DuskPanelWindow (std::string className, std::string logTag, std::string displayName);
    ~DuskPanelWindow();

    void setCallbacks (Callbacks callbacks);

    // What the shell's own shortcuts may do while this window is open; all until set.
    void setShellKeys (PanelShellKeys keys) noexcept;

    // See DuskImGuiHost::setTakesKeyboardOnOpen. An inline panel, which its layout
    // opens and reopens by itself, sets false; a control in it that captures the
    // keyboard still takes it.
    void setTakesKeyboardOnOpen (bool takes) noexcept;

    // The strictest rule of every window open now.
    static PanelShellKeys openShellKeys() noexcept;

    static bool hasOpenModal() noexcept;

    // The view is built before open() and released when the window closes.
    void setView (std::unique_ptr<DuskPanelView> view);

    PlateSize plateSize() const;

    // What the host should paint behind the child, from the current view.
    float dimAlpha() const;

    // Write the next steady frame to `path` as a PPM, once, then forget it. How a
    // native panel reaches the manual's figures: the JUCE screenshot harness cannot
    // snapshot a framework child, so the application reads its own frame back.
    void captureNextFrameTo (std::string path);
    // A rectangle of the very next frame, in the window's pixels from its top-left, to
    // `path` as a PPM, once. Asks for that frame.
    void captureNextFrameRegionTo (std::string path, int x, int y, int width, int height);

    // See DuskImGuiHost::setKeepAtBottom.
    void setKeepAtBottom (bool keep) noexcept;
    // See DuskImGuiHost::setKeepOnTop.
    void setKeepOnTop (bool keep);

    // While this window is open and shown it covers every other panel, as an open menu
    // does: each draws `dim` over itself and takes no press or wheel, and a press on one
    // reports `dismissed` here. A dropdown uses zero for a transparent cover.
    // No value stops covering. Windows that cover do not cover each other. See PanelCover.
    void setCoversPanels (std::optional<float> dim);

    bool open (std::uintptr_t nativeParent, Geometry geometry);

    // Why the last open() returned false, phrased for the user. Empty when it
    // succeeded or was never called.
    const std::string& lastOpenFailure() const noexcept;

    void setGeometry (Geometry geometry);
    void refreshGeometry (std::uint32_t x11ExposedBackgroundArgb);

    // The shell changed what the view shows from outside the window's own events: a
    // key it passed on, a commit, a take swap. The window draws as it does after input.
    void wake();

    // The user turned away from this child: a press in the host window outside it,
    // which the child never hears of, or the host window losing the keyboard. A
    // list or menu the view has open closes on its next frame; a view with none
    // open draws nothing for it.
    void closeLists();

    // Another session replaced the one the view shows. The view drops what it
    // was in the middle of for the old one, and the window draws as after wake().
    void sessionReplaced();

    void close();

    // The window's bridge to assistive technology; the first call turns it on.
    // It attaches to each native child the window opens and lets go of it as
    // the child goes. The caller feeds it a tree and handles its requests.
    a11y::AccessibilityBridge& accessibility();
    bool isOpen() const noexcept;
    // On X11 the window owns the selection, so copy from the page behind
    // a short-lived dialog.
    bool copyText (const std::string& text);

    // Closes a window whose panel is already gone for the user and deletes it once the
    // close completes, which takes a framework child two event-pump ticks. Meanwhile it
    // holds no shell key back.
    static void retire (std::unique_ptr<DuskPanelWindow> window);

    // Hides or shows the open window without closing it, as a stage switch or a JUCE
    // modal over it wants: its graphics, fonts and view keep their state, and showing
    // it draws a frame at once. A hidden window draws nothing.
    bool setShown (bool shown);
    bool isShown() const noexcept;

    // A key the shell received, as JUCE's KeyPress describes it, with the character it
    // types (0 for none). True when the view captures the keyboard (capturesKeyboard),
    // so the shell must not act on the key. macOS offers key equivalents to the parent
    // before the native first responder, so claimed keys always need replay there.
    // Other platforms replay only while the child does not hold the keyboard.
    bool offerShellKey (const std::string& description, std::uint32_t character);
    // The open view takes the keyboard (capturesKeyboard), so offerShellKey keeps every key.
    bool capturesKeyboard() const noexcept;

    // A key the shell received that the view keeps (keepsKey), replayed into the child.
    // True when the shell must not act on it. A command chord is replayed even into a
    // child holding the keyboard: macOS hands those to the shell first.
    bool takeKeptKey (const std::string& description, std::uint32_t character);

    // Whether the view claims the shell shortcut the key is bound to, the key described as
    // for offerShellKey. The shell then leaves the key to the panel.
    bool claimsShellKey (const std::string& description) const;

    // GuiHost's pointer modifier bits.
    enum ScenarioModifier : int
    {
        scenarioShift = 1,
        scenarioCommand = 2,
        scenarioRightButton = 4,
        scenarioAlt = 8
    };

    // Whether pointer input sent now reaches the item under it: Dear ImGui's
    // keyboard navigation starts on a new window in its second frame and holds the
    // mouse's hover off every item for that frame, so a click it takes is lost.
    bool takesPointerForScenario() const noexcept;
    bool clickControlForScenario (const std::string& control);
    // The same for a panel that may not have drawn yet. The caller knows it holds
    // the control: a click still waiting is reported as made.
    bool clickControlOnceDrawnForScenario (const std::string& control);
    // Where the view's last frame put the control, in the window's pixels; empty
    // where the view reports none.
    std::optional<ImVec2> controlAtForScenario (const std::string& control, float position = 0.5f) const;
    // The control's drawn rectangle as min x, min y, max x, max y in the window's
    // pixels; empty where the view reports none.
    std::optional<ImVec4> controlRectForScenario (const std::string& control) const;
    // Two clicks the view reads as a double-click at any frame rate.
    bool doubleClickControlForScenario (const std::string& control);
    // Queues a drag from the control's drawn centre. Positive window pixels move up.
    bool dragControlForScenario (const std::string& control, int pixelsUp);
    // "scroll-down", "focus-out", "hover" or "shift + hover" (the pointer moving over the
    // middle), or a key as parseKeyDescription reads it.
    bool inputForScenario (const std::string& input);
    // Characters typed into whatever field has the keyboard.
    bool typeForScenario (const std::string& text);
    std::optional<std::string> activeInputTextForScenario() const;
    // Borrowed until the next frame or window close.
    const ImDrawData* drawDataForScenario() const noexcept;
    // A vertical wheel at the window centre; negative scrolls down.
    bool scrollForScenario (float wheel);
    bool pointerControlForScenario (const std::string& control, float position, bool pressed,
                                    int modifiers = 0);
    // The pointer moved onto the control's drawn centre with no button held.
    bool hoverControlForScenario (const std::string& control);
    // Tells the child it gained or lost the keyboard, as the platform does when the
    // focus moves.
    bool keyboardFocusForScenario (bool focused);
    bool focusForScenario();
    bool hasKeyboardForScenario() const noexcept;
    std::uint64_t completedFramesForScenario() const noexcept;
    // The message thread's CPU time in the window's frames so far: whole frames, the
    // view's draw and the GL calls that render it, and the view's draw alone. Zero
    // where the platform keeps no thread clock.
    struct FrameCpu
    {
        std::chrono::nanoseconds frames {}, views {};
    };
    FrameCpu frameCpuForScenario() const noexcept;
    std::uint64_t observeFramesForScenario() noexcept;
    std::uint64_t systemRepaintsForScenario() const noexcept;
    std::string frameCausesForScenario() const;
    void pauseFramesForScenario (bool paused) noexcept;
    bool capturesKeyboardForScenario() const noexcept;
    // How often a field or menu opening has asked the system to focus the child.
    int keyboardRequestsForScenario() const noexcept;
    // The cover dim the last frame drew over the panel, 0 for none.
    float coverDimDrawnForScenario() const noexcept;
    std::uintptr_t nativeWindowHandleForScenario() const noexcept;
    bool usesWaylandForScenario() const noexcept;
    // Empty while no view is set.
    std::optional<GlyphTally> nameGlyphsForScenario() const;
    // False while no window is up.
    bool ignoresKeyRepeatForScenario() const noexcept;
    // Counts input that reached the panel by another road, a key the shell passed
    // on, as input still to be drawn.
    void expectInputForScenario();
    // Input an owner keeps back until its panel can take it counts as input still to
    // be drawn: +1 for each queued, -1 for each handed on or dropped.
    static void holdInputForScenario (int count) noexcept;
    // Whether every open panel has drawn the input its ...ForScenario calls queued.
    static bool inputSeenForScenario() noexcept;
    // Whether every panel on screen shows what it should, or has begun and finished a
    // frame since `since`; one with a moving meter is never up to date for long.
    static bool drawnSinceForScenario (std::chrono::steady_clock::time_point since) noexcept;
    // Whether any panel is inside its own frame now.
    static bool drawingForScenario() noexcept;
    // Scenario runs and screenshot captures draw every panel that nothing dims
    // continuously, because they count and wait for frames. On, those draw on demand
    // too, as they do outside a run; `floor` off also drops the periodic safety
    // frame, so an idle panel's count holds exactly.
    static void framesOnDemandForScenario (bool onDemand, bool floor) noexcept;
    // How far the last frame drawn after a rest moved Dear ImGui's clock, in
    // seconds; cleared by the call, and empty when no such frame was drawn since.
    std::optional<float> takeClockAfterRestForScenario();
    // The open panel with this log tag; null when none is open.
    static DuskPanelWindow* openForScenario (const std::string& logTag) noexcept;
    // Whether an open panel has a text field that takes the next character. One a press
    // has just opened drops what is typed until it has drawn a few frames.
    static bool takesTextForScenario();
    // The log tags of the panels still being torn down after a close.
    static std::vector<std::string> closingForScenario();
    // The log tags of the shown panels whose last frame does not show what their view
    // shows now. A control looked up on one of those is where it was drawn, which a
    // change made since, such as a new stage, may have moved.
    static std::vector<std::string> behindForScenario();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace duskstudio::imgui
