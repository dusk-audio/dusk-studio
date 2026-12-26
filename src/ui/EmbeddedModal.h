#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "DimOverlay.h"
#include "MiniTimelineStrip.h"
#include "NativeEmbeddedParent.h"
#include "PlatformWindowing.h"
#include "RenderInProgress.h"
#include "imgui/ShellShortcut.h"
#include "../foundation/MessageThread.h"
#include <array>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>
#include <algorithm>

namespace dusk { class MenuModel; }

namespace duskstudio
{
namespace imgui { class DuskPanelView; class DuskPanelWindow; }
namespace a11y { class AccessibilityBridge; }

// Global shortcuts that stay live while a modal / popup holds keyboard
// focus, forwarded to the registered MainComponent. Deliberately limited to
// transport + loop/punch + playhead navigation + window fullscreen: edit /
// clipboard / destructive keys (Delete, split, nudge, marker, ...) never reach
// the app while a modal is up, because they would act on the arrangement hidden
// behind it - e.g. Delete silently removing a region the user can't even see.
// The only other keys the app takes then are isModalSessionShortcut's.
// The loop/punch keys ARE forwarded so the engineer can set a loop and audition
// it while a comp / EQ / plugin editor is open (none of L / P / [ / ] has a
// Cmd-binding, so forwarding can't trip a destructive op). A focused child
// that wants one of these keys (TextEditor caret nav) consumes it first, so
// it never reaches the modal's listener and typing is unaffected.
inline bool isModalForwardableShortcut (const juce::KeyPress& k) noexcept
{
    // Bare transport keys only - a Cmd/Ctrl/Alt chord (e.g. Ctrl+R, Cmd+.)
    // must NOT be mistaken for the unmodified transport key, otherwise a
    // host shortcut would silently trigger record / loop / etc. The full
    // KeyPress comparisons below (spaceKey/homeKey/F11Key) already reject
    // modifiers; this guards the character-code checks the same way.
    const auto mods = k.getModifiers();
    if (mods.isCommandDown() || mods.isCtrlDown() || mods.isAltDown())
        return false;
    const int kc = k.getKeyCode();
    return k == juce::KeyPress::spaceKey                  // play / stop
        || kc == 'R' || kc == 'r'                         // record
        || k == juce::KeyPress::homeKey                   // playhead -> 0
        || k.getTextCharacter() == '.'                    // stop + rewind
        || kc == 'L' || kc == 'l'                         // loop on/off
        || kc == 'P' || kc == 'p'                         // punch on/off
        || kc == '[' || kc == ']'                         // set loop in/out at playhead
        || kc == '{' || kc == '}'                         // Shift+bracket (X11 shifted glyph) = punch in/out
        || k == juce::KeyPress::F11Key;
}

// Undo, Redo, Save, Save As and Quit act on the session as a whole, so they
// still work from behind any modal that forwards shortcuts. keyCode is
// upper-cased; command is Cmd on macOS and Ctrl elsewhere.
inline bool isModalSessionShortcut (int keyCode, bool command, bool shift, bool alt) noexcept
{
    if (! command || alt)
        return false;
    return keyCode == 'Z' || keyCode == 'S' || (! shift && (keyCode == 'Y' || keyCode == 'Q'));
}

// Implemented by a modal body that binds bare typing keys to its own input -
// the virtual keyboard's note letters. EmbeddedModal asks before forwarding a
// shortcut, so a claimed key plays its note instead of toggling record / punch
// on the arrangement behind the modal. keyCode is JUCE's key code; modifier
// chords never reach here (isModalForwardableShortcut rejects them first).
struct ModalKeyClaimant
{
    virtual ~ModalKeyClaimant() = default;
    virtual bool claimsKeyCode (int keyCode) const = 0;
};

// Component-properties tag marking a plugin-editor component (JUCE editor, OOP
// embed, native CLAP/LV2 editor). EmbeddedModal hides tagged components while a
// modal is up - native editor windows otherwise paint above the modal regardless
// of JUCE z-order, burying dialogs. Every editor wrapper must carry this tag.
inline constexpr const char* kPluginEditorTag = "dusk_pluginEditor";

// Also on the native console's proxy, which stays up under the console's own
// module editors: the console dims itself beneath them and takes a press on it
// as a press outside the editor.
inline constexpr const char* kConsoleSurfaceTag = "dusk_consoleSurface";

// Hides the plugin editors under a component tree for as long as a covering
// surface needs the window to itself, then puts them back. Used by
// EmbeddedModal and by the session notepad's native child - both sit above
// JUCE's z-order but below the native editor windows, which paint over
// anything regardless of toFront().
//
// Covering surfaces overlap (a combo over an alert over an editor), so each
// holds one hide token per editor (dusk_modalHideCount) and an editor only
// returns when the last of them restores - otherwise closing them out of
// order would re-show an editor still buried under another surface.
class PluginEditorHider final
{
public:
    PluginEditorHider() = default;
    PluginEditorHider (const PluginEditorHider&) = delete;
    PluginEditorHider& operator= (const PluginEditorHider&) = delete;
    ~PluginEditorHider() { restore(); }

    static bool hasActiveSurface() noexcept { return activeSurfaces != 0; }
    bool isOnlyActiveSurface() const noexcept { return registered && activeSurfaces == 1; }

    // The default filter below: a covering surface is in every editor's way.
    struct EveryEditor
    {
        template <typename Editor>
        bool operator() (const Editor&) const noexcept { return true; }
    };

    // The filter for the console's own module editors.
    struct EveryEditorButConsole
    {
        bool operator() (const juce::Component& editor) const
        {
            return ! (bool) editor.getProperties().getWithDefault (kConsoleSurfaceTag, false);
        }
    };

    // skip: components belonging to the covering surface itself. A borrowed
    // plugin-editor body carries the tag and must stay visible.
    //
    // shouldHide answers, per tagged editor, whether this surface is really in
    // its way. One that covers the whole window keeps the default; one that
    // covers a rectangle (a dropdown) passes its own test, because hiding an
    // editor it cannot bury is not free - a framework child leaves the screen
    // by being closed and reopened, which reads as that panel vanishing for as
    // long as the surface is up.
    template <typename ShouldHide = EveryEditor>
    void hideUnder (juce::Component& root,
                    std::initializer_list<juce::Component*> skip,
                    ShouldHide shouldHide = {})
    {
        restore();   // defensive: idempotent
        ++activeSurfaces;
        registered = true;
        walk (root, skip, shouldHide);
    }

    // Whether hideUnder with this filter would take any shown editor down.
    template <typename Node, typename Skip, typename ShouldHide>
    static bool wouldHideAny (Node& c, const Skip& skip, const ShouldHide& shouldHide)
    {
        for (auto* child : c.getChildren())
        {
            if (child == nullptr || ! child->isVisible()
                || std::find (skip.begin(), skip.end(), child) != skip.end())
                continue;
            if ((bool) child->getProperties().getWithDefault (kPluginEditorTag, false))
            {
                if (shouldHide (*child)) return true;
                continue;
            }
            if (wouldHideAny (*child, skip, shouldHide)) return true;
        }
        return false;
    }

    void restore()
    {
        for (auto& safe : hidden_)
        {
            if (auto* c = safe.getComponent())
            {
                const int count = (int) c->getProperties()
                                          .getWithDefault ("dusk_modalHideCount", 0);
                if (count <= 1)
                {
                    c->getProperties().remove ("dusk_modalHideCount");
                    c->setVisible (true);   // last covering surface gone -> editor returns
                }
                else
                {
                    c->getProperties().set ("dusk_modalHideCount", count - 1);
                }
            }
        }
        hidden_.clear();
        if (registered)
        {
            registered = false;
            --activeSurfaces;
        }
    }

private:
    inline static unsigned activeSurfaces = 0;
    bool registered = false;

    template <typename ShouldHide>
    void walk (juce::Component& c, const std::initializer_list<juce::Component*>& skip,
               const ShouldHide& shouldHide)
    {
        for (auto* child : c.getChildren())
        {
            if (child == nullptr) continue;
            if (std::find (skip.begin(), skip.end(), child) != skip.end())
                continue;
            const bool isPluginEditor =
                (bool) child->getProperties()
                            .getWithDefault (kPluginEditorTag, false);
            if (isPluginEditor)
            {
                if (! shouldHide (*child))
                    continue;
                // Only manage editors that were on-screen when the first
                // covering surface arrived (count == 0 && visible) or that an
                // outer surface is already managing (count > 0). A genuinely
                // app-hidden editor is left alone so we never wrongly re-show it.
                const int count = (int) child->getProperties()
                                            .getWithDefault ("dusk_modalHideCount", 0);
                if (count > 0 || child->isVisible())
                {
                    child->getProperties().set ("dusk_modalHideCount", count + 1);
                    if (count == 0)
                        child->setVisible (false);
                    hidden_.emplace_back (child);
                }
                // Tagged editor: its whole subtree hides with it, so don't
                // recurse - a nested tagged editor would collect a redundant
                // hide token and unbalance the reference count.
                continue;
            }
            walk (*child, skip, shouldHide);
        }
    }

    std::vector<juce::Component::SafePointer<juce::Component>> hidden_;
};

// A JUCE stand-in for a native panel embedded in a JUCE layout. Its bounds are where
// the framework child goes, and its visibility is the one thing the covering-surface
// machinery already toggles: the tag is what makes an EmbeddedModal take a native
// surface down and put it back. The owner follows the proxy's visibility.
class NativePanelProxy final : public juce::Component
{
public:
    NativePanelProxy()
    {
        getProperties().set (kPluginEditorTag, true);
        setInterceptsMouseClicks (false, false);
    }

    std::function<void()> onVisibilityChanged;

private:
    void visibilityChanged() override
    {
        if (onVisibilityChanged)
            onVisibilityChanged();
    }
};

#if DUSKSTUDIO_HAS_NATIVE_UI
// The stand-in an EmbeddedModal holds for a native dialog. A native child over it draws
// the dialog and takes its input, while the stand-in keeps what the modal stack gives
// it: the dim, Escape and outside presses, focus, and the editors it covers. Its proxy
// carries the plug-in editor tag, so a modal opened over the dialog hides the child
// until it goes, and the modal's backdrop shows meanwhile.
class NativeDialogBody final : public NativeChildHost,
                               public ModalKeyClaimant
{
public:
    struct Spec
    {
        std::string className, logTag, title;
        // Escape in the child, or the child closing under the dialog.
        std::function<void()> dismissed;
        // A panel laid inline in a page rather than over it: it leaves the shell's
        // shortcuts alone and takes the keyboard only for a field that wants it.
        bool inlinePanel = false;
        // A render the dialog runs. It goes with the dialog, and the paths that must
        // stop a render first find it through EmbeddedModal::render.
        std::shared_ptr<RenderInProgress> render;
    };

    NativeDialogBody (Spec shown, std::unique_ptr<imgui::DuskPanelView> view);
    ~NativeDialogBody() override;

    // The modal takes the body out of the window when it closes and destroys it a tick
    // later; the native child goes with the first.
    void parentHierarchyChanged() override;
    void resized() override;

    // Opens the child over the body once the modal has put it in place. False, with
    // openFailure() saying why, where no child can open.
    bool present();
    // present() on a later tick, for a host laid out from inside a teardown, which is
    // no place to build a graphics context. Does nothing once the body has gone, or
    // while it is not showing.
    void presentSoon();
    std::string openFailure() const;

    // Takes the size the view asks for. True when it changed.
    bool followView();

    imgui::DuskPanelWindow* nativeWindow() const noexcept;
    a11y::AccessibilityBridge& accessibility();
    RenderInProgress* render() const noexcept { return spec.render.get(); }
    bool followsAppearance() const noexcept { return followsAppearance_; }
    static bool lightBackdropColours (std::uint32_t& fillArgb, std::uint32_t& borderArgb) noexcept;

    // A list dropped from a box in the body, below it or, where it does not fit,
    // above it; the body stays up and undimmed behind it.
    void dropList (dusk::MenuModel menu, int x, int boxTop, int boxBottom, std::function<void (int)> onResult);

    // While a field in the child types, every key is the field's: Escape only leaves
    // it, and a transport letter is a character. Otherwise a shell shortcut the open
    // view claims, Space on a focused button say, stays with the dialog rather than
    // being forwarded to the shell. Claim implies consume.
    bool claimsKeyCode (int keyCode) const override;

    bool offerKey (const std::string& description, std::uint32_t character, int keyCode)
    {
        return takeKey (description, character) || claimsKeyCode (keyCode);
    }

private:
    bool takeKey (const std::string& description, std::uint32_t character);

    Spec spec;
    NativePanelProxy proxy;
    std::unique_ptr<imgui::DuskPanelWindow> window;
    std::shared_ptr<bool> alive = std::make_shared<bool> (true);
    bool followsAppearance_ = false;
};
#endif

// Wraps the "DimOverlay + centred panel" pattern used by piano roll,
// tuner, audio settings, mixdown, bounce, plugin editor.
//
// show() takes ownership, sizes the body to its current getWidth/Height,
// centres it, wires Esc / click-outside dismiss. close() tears down.
// Body can call host.closeModal() via onDismiss if it has its own
// Cancel button.
//
// Paints its own opaque rounded backdrop behind the body so panels
// without solid background don't bleed channel strips through.
class EmbeddedModal final : private juce::KeyListener,
                            private juce::ComponentListener,
                            private juce::MouseListener
{
public:
    // Singleton focus-restore target. MainComponent registers itself here
    // in its ctor; close() grabs focus on it after teardown. Bypasses
    // JUCE's default-focus-traverser on DocumentWindow (which on the
    // hybrid X11/Wayland setup doesn't reliably land focus on the
    // content component, so spacebar / R die after every popup pick).
    static juce::Component::SafePointer<juce::Component>& focusRestoreTarget()
    {
        static juce::Component::SafePointer<juce::Component> target;
        return target;
    }

    // App-wide monotonic modal-lifecycle token, bumped by every show() /
    // showBorrowed() across ALL modal instances. Its sole job is to invalidate
    // a stale deferred focus grab: close() snapshots the token and its async
    // re-grab bails if a newer show() has bumped it since, so the grab can't
    // yank focus off a modal that opened during the async window. WHICH
    // component regains focus is decided by activeModalStack(), not this token
    // (see close()).
    static unsigned long long& modalGeneration()
    {
        static unsigned long long gen = 0;
        return gen;
    }

    // App-wide stack of currently-open modals, in open order (back() = newest).
    // Modals stack (a combo opens over an alert / plugin editor); close() pops
    // itself and hands focus to the newest that remains, falling back to
    // MainComponent only when the stack empties. Every teardown path
    // (close / closeAndDeleteBodyNow / ~EmbeddedModal) removes its entry, so a
    // pointer here is always a live, open modal.
    static std::vector<EmbeddedModal*>& activeModalStack()
    {
        // Heap-allocated and deliberately never freed. The function-local-static
        // shared modals (DuskAlerts / DuskComboBox / ...) run their destructor ->
        // close() -> removeFromModalStack() during static teardown. A plain
        // function-local static vector constructs on the first show() - AFTER
        // those modals - so it would destruct BEFORE them and turn that teardown
        // access into a use-after-free. Leaking it keeps the registry valid for
        // every teardown path.
        static auto* stack = new std::vector<EmbeddedModal*>();
        return *stack;
    }

    // Invoked at the top of every show() / showBorrowed(), before any modal
    // component exists. MainComponent registers a hook that closes the session
    // notepad: it is an embedded native child window, so a modal centred over
    // it lands INSIDE the child - invisible, unclickable, holding X11 focus,
    // and the forwarder below still feeds transport keys to the arrangement
    // behind it. Cleared in ~MainComponent. Call sites copy it before
    // invoking - a hook is allowed to clear its own slot while it runs.
    static std::function<void()>& beforeModalShown()
    {
        static std::function<void()> hook;
        return hook;
    }

    // A modal no track move can leave acting on the wrong track: an editor the
    // move closes along with its strip, or one that belongs to a bus or the
    // master. Every other open modal may hold a track by its row, so a move's
    // undo and redo wait for it.
    struct SafeAcrossTrackMove {};
    struct BodyDrawsFrame {};

    EmbeddedModal()  = default;
    explicit EmbeddedModal (SafeAcrossTrackMove) : safeAcrossTrackMove_ (true) {}
    explicit EmbeddedModal (BodyDrawsFrame) : bodyDrawsFrame_ (true) {}
    ~EmbeddedModal() override { close(); }

    void themeBackdrop()
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (backdrop_ != nullptr)
            backdrop_->lightColours = &NativeDialogBody::lightBackdropColours;
       #endif
    }

    static bool trackMoveMustWait()
    {
        for (const auto* modal : activeModalStack())
            if (! modal->safeAcrossTrackMove_)
                return true;
        return false;
    }

    // Modal takes ownership of body; close destructs it.
    //
    // dismissOnClickOutside=false : dim is a no-op (decision modals
    //   need explicit button).
    // dismissOnEscape=false : Esc swallowed (focus-locked decision
    //   modals like save-before-quit).
    // hidePluginEditors=false : keep tagged plugin editors visible. This is
    //   intended for lightweight controls (such as combo popups) opened from
    //   inside an editor; hiding the editor would also hide the control that
    //   owns the popup and leave only its empty backdrop visible.
    // useOverlay=false : don't place a full-parent JUCE component over the
    //   host. Some embedded/native editor surfaces render black whenever any
    //   sibling covers them, even when that sibling paints fully transparent.
    //   Outside clicks are captured with a global mouse listener instead.
    // forwardShortcuts=false : no app shortcut acts while this modal is up
    //   (see shortcutsWithheld), transport hotkeys included. Required for a
    //   body that captures typing itself (e.g. the combo popup's type-to-filter),
    //   where a typed letter would fire the app shortcut behind the modal, and
    //   for a prompt deciding what happens to the session.
    // onDismissOutside : invoked instead of onDismiss on a click-outside
    //   dismissal (falls back to onDismiss when empty). Lets a caller close
    //   WITHOUT restoring focus so a control clicked outside keeps it (see
    //   close(bool)); Esc keeps using onDismiss.
    // Defaults preserve "Esc + click-outside both dismiss".
    void show (juce::Component& requestedParent,
               std::unique_ptr<juce::Component> body,
               std::function<void()> onDismiss = {},
               bool dismissOnClickOutside = true,
               bool dismissOnEscape = true,
               float dimAlpha = kEditorDimAlpha,
               bool hidePluginEditors = true,
               bool useOverlay = true,
               bool forwardShortcuts = true,
               std::function<void()> onDismissOutside = {})
    {
        if (auto hook = beforeModalShown()) hook();
        close();

        // Stacked above every modal already up. One of those may live in a component
        // above the one asked for - a file browser covers the whole window - and a
        // body added beneath it would be hidden and unclickable.
        auto* stacked = &requestedParent;
        for (auto* open : activeModalStack())
            if (auto* below = open->host.getComponent(); below != nullptr && below->isParentOf (stacked))
                stacked = below;
        auto& parent = *stacked;
        const auto origin = parent.getLocalPoint (&requestedParent, requestedParent.getLocalBounds().getTopLeft());
        requestedOffsetX_ = origin.x;
        requestedOffsetY_ = origin.y;

        showGeneration_ = ++modalGeneration();
        host = &parent;
        body_ = std::move (body);
        userOnDismiss = std::move (onDismiss);
        userOnDismissOutside = std::move (onDismissOutside);
        escapeDismisses = dismissOnEscape;
        forwardShortcuts_ = forwardShortcuts;
        if (useOverlay)
        {
            dim_ = std::make_unique<DimOverlay> (dimAlpha);
            dim_->setBounds (parent.getLocalBounds());
            if (dismissOnClickOutside)
                dim_->onClick = [this]
                {
                    // An overlay-less popup (DuskComboBox) may be stacked above
                    // this modal; its global listener dismisses it from the same
                    // click. Only the topmost modal may act on a dim click, or
                    // one click tears down both layers.
                    if (activeModalStack().empty() || activeModalStack().back() != this)
                        return;
                    consumedOutsideClickTime() = juce::Desktop::getInstance()
                                                     .getMainMouseSource().getLastMouseDownTime();
                    // Local copy BEFORE invoking - the user's callback may
                    // close() this modal, which resets the dismiss callbacks
                    // and destroys the closure (with captures) mid-call.
                    // SIGABRT on Linux/XWayland without this. Prefer the
                    // outside-click callback so a clicked control keeps focus.
                    auto cb = userOnDismissOutside ? userOnDismissOutside : userOnDismiss;
                    if (cb) cb();
                    else    close();
                };
            parent.addAndMakeVisible (dim_.get());
        }
        else if (dismissOnClickOutside)
        {
            juce::Desktop::getInstance().addGlobalMouseListener (this);
            listeningForOutsideClicks = true;
        }

        const auto bounds = parent.getLocalBounds();
        const int w = std::max (1, body_->getWidth());
        const int h = std::max (1, body_->getHeight());
        const auto bodyBounds = bounds.withSizeKeepingCentre (
            std::min (w, bounds.getWidth()  - 16),
            std::min (h, bounds.getHeight() - 16));

        if (! bodyDrawsFrame_)
        {
            backdrop_ = std::make_unique<Backdrop>();
           #if DUSKSTUDIO_HAS_NATIVE_UI
            if (const auto* native = dynamic_cast<const NativeDialogBody*> (body_.get()))
                if (native->followsAppearance())
                    themeBackdrop();
           #endif
            backdrop_->setBounds (bodyBounds.expanded (kBackdropMargin));
            parent.addAndMakeVisible (backdrop_.get());
        }

        body_->setBounds (bodyBounds);
        parent.addAndMakeVisible (body_.get());
        // Force topmost - a stage swap that re-adds a fullscreen view
        // (AuxView, MasteringView) after the modal opens can demote it.
        // addAndMakeVisible alone is only topmost-at-add-time.
        if (dim_ != nullptr)
            dim_->toFront (false);
        if (backdrop_ != nullptr)
            backdrop_->toFront (false);
        body_    ->toFront (true);
        body_->setWantsKeyboardFocus (true);
        body_->grabKeyboardFocus();
        body_->addKeyListener (this);

        if (hidePluginEditors)
            editorHider_.hideUnder (parent, { dim_.get(), backdrop_.get(),
                                              body_.get(), borrowedBody_ });

        activeModalStack().push_back (this);
    }

    enum class BorrowedPresentation { embedded, foreignPlugin };

    // The caller owns the body across show/close cycles. Separate X11 parents
    // survive close too: cached plug-in editors can retain their native parent.
    // False when a foreign editor needs an X11 display that is unavailable.
    bool showBorrowed (juce::Component& parent,
                       juce::Component& body,
                       std::function<void()> onDismiss = {},
                       std::function<void (unsigned long long, bool)> onHostResized = {},
                       BorrowedPresentation presentation = BorrowedPresentation::embedded)
    {
        bool separate = false;
       #if defined (__linux__)
        if (presentation == BorrowedPresentation::foreignPlugin)
            if (auto* peer = parent.getPeer())
                separate = platform::describeEmbeddedParent (
                    reinterpret_cast<std::uintptr_t> (peer->getNativeHandle())).backend
                    == platform::NativeEmbeddedParent::Backend::wayland;
        if (separate && ! platform::hasUsableX11Display()) return false;
       #else
        (void) presentation;
       #endif
        if (auto hook = beforeModalShown()) hook();
        close();
        showGeneration_ = ++modalGeneration();
        host = &parent;
        requestedOffsetX_ = 0;
        requestedOffsetY_ = 0;
        borrowedBody_ = &body;
        // Borrowed modals are plugin editors: always forward transport shortcuts
        // so the engineer can play / loop / audition while the editor is open.
        // Reset explicitly - a prior show(..., forwardShortcuts=false) on this
        // instance leaves it disabled (close() doesn't reset it).
        forwardShortcuts_ = true;
        dim_ = std::make_unique<DimOverlay>();
        dim_->setBounds (parent.getLocalBounds());
        userOnDismiss = std::move (onDismiss);
        borrowedHostResized = std::move (onHostResized);
        dim_->onClick = [this]
        {
            // See owning show()'s onClick - topmost-only guard + local copy
            // survives close().
            if (activeModalStack().empty() || activeModalStack().back() != this)
                return;
            consumedOutsideClickTime() = juce::Desktop::getInstance()
                                             .getMainMouseSource().getLastMouseDownTime();
            if (auto cb = userOnDismiss) cb();
            else                          close();
        };
        parent.addAndMakeVisible (dim_.get());

        const auto bounds = parent.getLocalBounds();
        const int w = std::max (1, body.getWidth());
        const int h = std::max (1, body.getHeight());
        const auto bodyBounds = bounds.withSizeKeepingCentre (
            std::min (w, bounds.getWidth()  - 16),
            std::min (h, bounds.getHeight() - 16));

        // Install before attachment: native/custom editors can synchronously
        // announce their real size while addAndMakeVisible creates the peer.
        // Missing that first resize leaves the new extent anchored at the old
        // centred top-left until the editor is closed and shown again.
        body.addComponentListener (this);
        if (separate)
        {
            if (foreignWindow_ == nullptr)
            {
                foreignWindow_ = std::make_unique<Backdrop>();
                foreignWindow_->setName ("Plug-in editor");
                foreignWindow_->setOpaque (true);
                foreignWindow_->setInterceptsMouseClicks (true, true);
                platform::withX11PeerCreation ([this]
                {
                    foreignWindow_->addToDesktop (juce::ComponentPeer::windowHasTitleBar
                                                  | juce::ComponentPeer::windowHasCloseButton);
                });
                foreignWindow_->onClose = [this]
                {
                    if (auto callback = userOnDismiss) callback();
                    else close();
                };
                foreignProxy_.onVisibilityChanged = [this]
                {
                    foreignWindow_->setVisible (foreignProxy_.isShowing());
                };
            }
            for (int i = foreignWindow_->getNumChildComponents(); --i >= 0;)
                if (auto* child = foreignWindow_->getChildComponent (i); child != &body)
                {
                    child->setVisible (false);
                    foreignWindow_->removeChildComponent (child);
                }
            foreignWindow_->centreWithSize (w + 2 * kBackdropMargin, h + 2 * kBackdropMargin);
            body.setTopLeftPosition (kBackdropMargin, kBackdropMargin);
            foreignWindow_->addAndMakeVisible (&body);
            foreignProxy_.setBounds (parent.getLocalBounds());
            parent.addAndMakeVisible (&foreignProxy_);
            foreignWindow_->setVisible (true);
            if (auto* peer = foreignWindow_->getPeer()) platform::bringWindowToFront (*peer);
        }
        else
        {
            backdrop_ = std::make_unique<Backdrop>();
            backdrop_->setBounds (bodyBounds.expanded (kBackdropMargin));
            parent.addAndMakeVisible (backdrop_.get());
            body.setBounds (bodyBounds);
            parent.addAndMakeVisible (&body);
        }
        dim_     ->toFront (false);
        if (backdrop_ != nullptr) backdrop_->toFront (false);
        body.toFront (true);
        body.setWantsKeyboardFocus (true);
        body.grabKeyboardFocus();
        body.addKeyListener (this);
        // Plugin editors announce their real size only once the native
        // window embeds (after this show) and can rescale live from
        // their own UI - track it, or the body grows down-right from
        // the stale centre and the backdrop stays at the old size.
        // Track the host too: resizing the main window with an editor
        // open otherwise leaves the modal at the old centre, clipped at
        // the new edges. Borrowed-only - owned bodies include anchored
        // popups (DuskContextMenu / DuskComboBox) that must NOT recentre.
        parent.addComponentListener (this);

        editorHider_.hideUnder (parent, { dim_.get(), backdrop_.get(),
                                          body_.get(), borrowedBody_, &foreignProxy_ });

        activeModalStack().push_back (this);
        return true;
    }

    // Idempotent. Owned bodies are destroyed; borrowed bodies remain alive.
    //
    // CONTRACT: close() does NOT invoke userOnDismiss. Dismissal gestures
    // do. Helpers (DuskAlerts' OK button) rely on this -
    // they wire their action button to close() AND their follow-up,
    // trusting close() won't double-fire. Audit every caller before
    // changing this contract.
    //
    // restoreFocus=false : skip the immediate MainComponent focus grab. For a
    // click-outside dismissal the clicked control has already taken focus;
    // grabbing it back to MainComponent would steal it (see show()'s
    // onDismissOutside). A deferred grab still fires if nothing took focus.
    // Esc / pick / button closes keep the default.
    //
    // Safe from inside a body's callback (button onClick): synchronous
    // path detaches body/backdrop/dim from parent so the modal
    // disappears immediately, then defers destruction to the next
    // message-loop tick via callAsync. Without that, body_.reset()
    // would run ~Button -> ~std::function while the button's onClick
    // lambda is still on the stack - observed to corrupt JUCE's
    // message-thread state and crash compositors on next X11 round.
    void close (bool restoreFocus = true)
    {
        hideForeignWindow();
        // Registry / listener / editor cleanup runs even when the host died
        // with the modal open (host is a SafePointer that nulls): bailing
        // out first left a dangling entry in activeModalStack() - which the
        // next close() dereferences - plus a leaked Desktop mouse listener
        // and plugin editors stuck hidden behind orphaned hide tokens.
        removeFromModalStack();
        stopListeningForOutsideClicks();

        // Restore any plugin editors we hid in show() before tearing
        // down the modal body. Done first so their setVisible(true)
        // doesn't fight with the message-loop teardown path below.
        editorHider_.restore();

        if (host == nullptr)
        {
            // The host's children went down with it, so only the owned
            // objects and callbacks need dropping - and no body callback of
            // ours can be on the stack, so in-place destruction is safe.
            // No focus to restore: the hierarchy that owned it is gone.
            if (borrowedBody_ != nullptr)
            {
                borrowedBody_->removeKeyListener (this);
                borrowedBody_->removeComponentListener (this);
                borrowedBody_ = nullptr;
            }
            body_.reset();
            backdrop_.reset();
            dim_.reset();
            userOnDismiss = {};
            userOnDismissOutside = {};
            borrowedHostResized = {};
            return;
        }

        host->removeComponentListener (this);
        if (body_         != nullptr) host->removeChildComponent (body_.get());
        if (borrowedBody_ != nullptr)
        {
            borrowedBody_->removeKeyListener (this);
            borrowedBody_->removeComponentListener (this);
            host->removeChildComponent (borrowedBody_);
        }
        if (backdrop_ != nullptr) host->removeChildComponent (backdrop_.get());
        if (dim_      != nullptr) host->removeChildComponent (dim_.get());

        if (body_ != nullptr)
        {
            // Hand to a callAsync lambda - destructs on the next tick
            // after the current button-callback stack unwinds. Don't
            // capture `this` - EmbeddedModal itself may be destructed
            // by then (app shutdown). shared_ptr (not unique) so the
            // capture is copyable - std::function needs copyable
            // callables on libc++ (macOS).
            std::shared_ptr<juce::Component> trash (body_.release());
            dusk::callAsync (
                [trash]() mutable { (void) trash; });
        }
        borrowedBody_ = nullptr;

        // Defer dim + backdrop the same way. close() can be invoked
        // from inside dim->onClick (DuskComboBox); synchronously
        // destroying the dim while its handler is on the stack is a
        // UAF that SIGABRTs on Linux/XWayland.
        if (backdrop_ != nullptr)
        {
            std::shared_ptr<juce::Component> trash (backdrop_.release());
            dusk::callAsync (
                [trash]() mutable { (void) trash; });
        }
        if (dim_ != nullptr)
        {
            std::shared_ptr<juce::Component> trash (dim_.release());
            dusk::callAsync (
                [trash]() mutable { (void) trash; });
        }
        // Restore keyboard focus to whatever should own it now this modal is
        // gone. With modals stacked (a combo opened over an alert / plugin
        // editor), focus must return to the newest modal STILL open, not all
        // the way back to MainComponent - the latter would yank focus off a
        // modal the user can still see. Fall back to MainComponent (registered
        // in its ctor via focusRestoreTarget()) only when the stack empties.
        //
        // Grab both synchronously (so the very next key event already lands
        // there) AND deferred (JUCE's own modal-teardown / focus-traverser can
        // steal focus once the trash lambdas run and this modal's children are
        // gone; the default traverser does NOT reliably drill into the content
        // component on this hybrid X11/Wayland setup, so spacebar / R silently
        // die without the re-grab). The epoch snapshot invalidates the deferred
        // grab if a show()/showBorrowed() during the async window opened a newer
        // modal that now owns focus - don't steal it back.
        {
            juce::Component::SafePointer<juce::Component> target;
            const auto& stack = activeModalStack();
            if (! stack.empty())
                target = stack.back()->getBody();
            if (target == nullptr)
                target = focusRestoreTarget();

            if (restoreFocus)
                if (auto* c = target.getComponent())
                    c->grabKeyboardFocus();

            // restoreFocus=false still needs the deferred pass: the dismissing
            // click may have landed on a component that takes no keyboard focus
            // (setMouseClickGrabsKeyboardFocus(false)), leaving focus orphaned
            // once the body is destroyed. Grab only when nothing else took it.
            const auto genAtClose = modalGeneration();
            dusk::callAsync ([target, genAtClose, restoreFocus]() mutable
            {
                if (genAtClose != modalGeneration()) return;
                if (! restoreFocus
                    && juce::Component::getCurrentlyFocusedComponent() != nullptr)
                    return;   // the clicked control owns focus - keep it there
                if (auto* c = target.getComponent())
                    c->grabKeyboardFocus();
            });
        }
        host = nullptr;
        userOnDismiss = {};
        userOnDismissOutside = {};
        borrowedHostResized = {};
    }

    // Shutdown-only teardown. close() defers body destruction to the
    // next message-loop tick; on the quit path the dispatch loop has
    // already exited, so the deferred lambda runs after AudioEngine is
    // destroyed and a body whose destructor talks to the engine
    // (SelfTestPanel, PluginScanModal, BounceDialog) frees memory
    // it then dereferences. This variant destroys the body in place.
    // Only call when no body callback is on the stack - i.e. from
    // ~MainComponent / beginSafeShutdown.
    void closeAndDeleteBodyNow()
    {
        hideForeignWindow();
        removeFromModalStack();
        stopListeningForOutsideClicks();
        editorHider_.restore();

        // A borrowed body outlives this modal (the strip owns the plugin editor),
        // so its listeners must come off even when the host SafePointer nulled -
        // otherwise they dangle. Only the child removals need a live host.
        if (borrowedBody_ != nullptr)
        {
            borrowedBody_->removeKeyListener (this);
            borrowedBody_->removeComponentListener (this);
        }

        if (host != nullptr)
        {
            host->removeComponentListener (this);
            if (body_         != nullptr) host->removeChildComponent (body_.get());
            if (borrowedBody_ != nullptr) host->removeChildComponent (borrowedBody_);
            if (backdrop_ != nullptr) host->removeChildComponent (backdrop_.get());
            if (dim_      != nullptr) host->removeChildComponent (dim_.get());
        }

        body_.reset();
        backdrop_.reset();
        dim_.reset();
        borrowedBody_ = nullptr;
        host = nullptr;
        userOnDismiss = {};
        userOnDismissOutside = {};
        borrowedHostResized = {};
    }

    bool isOpen() const noexcept { return body_ != nullptr || borrowedBody_ != nullptr; }

    // A press on the dim inside this area, in the parent's coordinates, is one on a
    // native child kept over it, which handles it.
    void leaveNativeChildArea (int x, int y, int width, int height)
    {
        if (dim_ != nullptr) dim_->setNativeChildArea ({ x, y, width, height });
    }

    bool hasSeparatePeer() const noexcept
    {
        return foreignWindow_ != nullptr && foreignWindow_->getPeer() != nullptr
            && foreignWindow_->getNumChildComponents() != 0;
    }
    bool dimmedForScenario() const noexcept { return dim_ != nullptr && dim_->isVisible(); }

    // Escape for the topmost open modal, by the rule its own key handler
    // applies. For the focus-restore target, which takes the keyboard when a
    // modal's body loses it. False when no modal is open.
   #if DUSKSTUDIO_HAS_NATIVE_UI
    static NativeDialogBody* topNativeDialog()
    {
        const auto& stack = activeModalStack();
        return stack.empty() ? nullptr : dynamic_cast<NativeDialogBody*> (stack.back()->getBody());
    }
   #endif

    static bool escapeTopModal()
    {
        auto& stack = activeModalStack();
        if (stack.empty()) return false;
        stack.back()->dismissOnEscape();
        return true;
    }

    // Puts every open modal back above the views its host has added since it
    // opened, lowest first. A session load rebuilds the console over whatever
    // alert is up, which leaves the alert hidden and its dim taking the next click.
    static void raiseOpenModals()
    {
        for (auto* modal : activeModalStack())
        {
            if (modal->dim_ != nullptr) modal->dim_->toFront (false);
            if (modal->backdrop_ != nullptr) modal->backdrop_->toFront (false);
            if (auto* body = modal->getBody()) body->toFront (false);
        }
    }

    // True while any open modal was shown with forwardShortcuts=false. The
    // app's shortcut handler asks this instead of relying on the forwarder: a
    // key the body declines still travels up to the host, and a click on the
    // dim gives the host the keyboard outright, so neither passes through here.
    static bool shortcutsWithheld()
    {
        for (const auto* modal : activeModalStack())
            if (! modal->forwardShortcuts_)
                return true;
        return false;
    }

    // For a Tab or Shift+Tab nothing inside the modals took. JUCE would carry the
    // keyboard on through the whole window, out of the modal to whatever control
    // sits behind it, so the keyboard goes round the top modal's body instead.
    //
    // A borrowed body is a plug-in's editor. With nothing in the window holding the
    // keyboard, its own view has it - macOS makes a plug-in's view first responder -
    // and a Tab that view passed up is left alone rather than taken from it.
    static bool moveFocusWithinTopModal (bool forward)
    {
        const auto& stack = activeModalStack();
        auto* top = stack.empty() ? nullptr : stack.back();
        auto* body = top != nullptr ? top->getBody() : nullptr;
        if (body == nullptr) return false;
        if (top->borrowedBody_ != nullptr && ! body->getTopLevelComponent()->hasKeyboardFocus (true))
            return false;
        if (const auto traverser = body->createKeyboardFocusTraverser())
        {
            const auto order = traverser->getAllComponents (body);
            if (! order.empty())
            {
                // The deepest entry holding the keyboard: a text box inside a combo
                // box or a label is not in the order itself.
                const auto held = std::find_if (order.rbegin(), order.rend(),
                                                [] (auto* c) { return c->hasKeyboardFocus (true); });
                const auto at = held == order.rend() ? order.end() : std::prev (held.base());
                auto* next = at == order.end() ? (forward ? order.front() : order.back())
                           : forward           ? (std::next (at) == order.end() ? order.front() : *std::next (at))
                                               : (at == order.begin() ? order.back() : *std::prev (at));
                next->grabKeyboardFocus();
                return true;
            }
        }
        body->grabKeyboardFocus();
        return true;
    }

    unsigned long long showGeneration() const noexcept { return showGeneration_; }

    juce::Component* getBody() const noexcept
    {
        return body_ != nullptr ? body_.get() : borrowedBody_;
    }

    // The render the body runs, whether the body is one or hosts a native dialog that does.
    RenderInProgress* render() const
    {
        if (auto* own = dynamic_cast<RenderInProgress*> (getBody()))
            return own;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (auto* native = dynamic_cast<NativeDialogBody*> (getBody()))
            return native->render();
       #endif
        return nullptr;
    }

    // Take down only the plugin editors this modal's surface actually covers.
    // A popup shown with hidePluginEditors=false and positioned by its caller
    // (DuskComboBox slams the body to its anchor after show) asks for the hide
    // from here, once its rectangle is the one the user will see. Native editor
    // windows paint above every JUCE component, so the ones under the popup
    // still have to go; the rest of the window keeps its editors.
    void hideEditorsUnderBody()
    {
        auto* const shown = getBody();
        if (host == nullptr || shown == nullptr) return;
        const auto cover = backdrop_ != nullptr ? backdrop_->getScreenBounds()
                                                : shown->getScreenBounds();
        editorHider_.hideUnder (*host, { dim_.get(), backdrop_.get(),
                                         body_.get(), borrowedBody_ },
                                [cover] (const auto& editor)
                                { return editor.getScreenBounds().intersects (cover); });
    }

    // Whether hideEditorsUnderBody would take an editor down with the body where it
    // sits now, so a caller can look for a place that leaves every editor drawn.
    bool bodyCoversEditor() const
    {
        auto* const shown = getBody();
        if (host == nullptr || shown == nullptr) return false;
        const auto cover = backdrop_ != nullptr ? backdrop_->getScreenBounds()
                                                : shown->getScreenBounds();
        const std::array<decltype (getBody()), 4> skip { dim_.get(), backdrop_.get(), body_.get(), borrowedBody_ };
        return PluginEditorHider::wouldHideAny (*host, skip, [cover] (const auto& editor)
                                                { return editor.getScreenBounds().intersects (cover); });
    }

    // DuskContextMenu / DuskComboBox call this AFTER show() to anchor
    // to a click/control. Backdrop moves with the body so it doesn't
    // render as a stray blank panel where the body used to be. dim_
    // intentionally stays full-window for click-outside coverage.
    void repositionBody (juce::Point<int> topLeftInParent)
    {
        auto* body = getBody();
        if (body == nullptr) return;
        const auto topLeft = topLeftInParent.translated (requestedOffsetX_, requestedOffsetY_);
        body->setTopLeftPosition (topLeft);
        if (backdrop_ != nullptr)
            backdrop_->setTopLeftPosition (topLeft.x - kBackdropMargin,
                                              topLeft.y - kBackdropMargin);
    }

    // Re-centre the body (and its backdrop) on the host after the caller has
    // resized it while the modal is open. show() centres once at open time; a
    // body that grows/shrinks in place (e.g. the I/O popup gaining MIDI rows)
    // must call this or it stays anchored at its old top-left, off-centre.
    void recenterBody()
    {
        auto* body = getBody();
        if (body == nullptr || host == nullptr) return;
        const auto bounds = host->getLocalBounds();
        const auto bodyBounds = bounds.withSizeKeepingCentre (
            std::min (std::max (1, body->getWidth()),  bounds.getWidth()  - 16),
            std::min (std::max (1, body->getHeight()), bounds.getHeight() - 16));
        body->setTopLeftPosition (bodyBounds.getTopLeft());
        // Re-fit the backdrop to the body's REAL bounds (not the clamped
        // rect) - a body that outgrew its open-time size otherwise keeps
        // the old, smaller frame behind it.
        if (backdrop_ != nullptr)
            backdrop_->setBounds (body->getBounds().expanded (kBackdropMargin));
    }

private:
    void removeFromModalStack()
    {
        auto& stack = activeModalStack();
        stack.erase (std::remove (stack.begin(), stack.end(), this), stack.end());
    }

    // Timestamp of the outside click already spent on dismissing a layer, shared
    // by the dim overlays and the global mouse listeners. JUCE dispatches a
    // component's mouseDown (the dim) BEFORE the global listener pass, so a dim
    // dismissal pops its modal off the stack and the same event then reaches a
    // lower listening modal (DuskComboBox's popup) as topmost - two layers, one
    // click. Whoever consumes the click stamps it here; the rest skip it.
    static juce::Time& consumedOutsideClickTime()
    {
        static juce::Time t;
        return t;
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (! listeningForOutsideClicks) return;

        // Only the topmost open modal may act on an outside click - with a
        // modal stacked above this one, that layer owns the click, and
        // dismissing from underneath would tear down both layers at once.
        if (activeModalStack().empty() || activeModalStack().back() != this)
            return;

        // Test against the backdrop frame, not just the body - the visible
        // popup includes the kBackdropMargin ring, and a click on it must not
        // count as "outside".
        juce::Component* hit = backdrop_ != nullptr ? backdrop_.get() : getBody();
        if (hit != nullptr && hit->getScreenBounds().contains (e.getScreenPosition()))
            return;

        // One click may only dismiss one layer - see consumedOutsideClickTime().
        if (e.eventTime == consumedOutsideClickTime()) return;
        consumedOutsideClickTime() = e.eventTime;

        // Keep the callback alive across close(), which clears the dismiss
        // callbacks. Prefer the outside-click callback so the clicked control
        // keeps focus.
        auto cb = userOnDismissOutside ? userOnDismissOutside : userOnDismiss;
        if (cb) cb();
        else    close();
    }

    void dismissOnEscape()
    {
        if (! escapeDismisses) return;  // swallow on focus-locked modals
        // Local copy keeps the closure alive across close().
        if (auto cb = userOnDismiss) cb();
        else                          close();
    }

    void stopListeningForOutsideClicks()
    {
        if (! listeningForOutsideClicks) return;
        juce::Desktop::getInstance().removeGlobalMouseListener (this);
        listeningForOutsideClicks = false;
    }

    bool keyPressed (const juce::KeyPress& k, juce::Component*) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const bool nativeBody = dynamic_cast<NativeDialogBody*> (getBody()) != nullptr;
       #else
        const bool nativeBody = false;
       #endif
        if (! nativeBody && k == juce::KeyPress::escapeKey)
        {
            // Returning false hands Escape to the claiming body, which consumes it.
            if (auto* claimant = dynamic_cast<ModalKeyClaimant*> (getBody());
                claimant != nullptr && claimant->claimsKeyCode (k.getKeyCode()))
                return false;
            dismissOnEscape();
            return true;
        }
        // Forward global transport / navigation shortcuts (Space, R, Home,
        // '.', F11) to MainComponent (registered as the focus-restore target
        // on app startup). The modal body has keyboard focus, so without this
        // hop the keys die at the body. Forwarding to MainComponent::keyPressed
        // directly reaches the handler - forwarding to the top-level
        // DocumentWindow does NOT, because DocumentWindow's own keyPressed only
        // handles its title-bar shortcuts. Edit/destructive keys are excluded
        // (see isModalForwardableShortcut). TextEditor children consume their
        // keys before this fires, so typing isn't affected.
        // Native dialogs take shell keys before the shell acts on them.
        if (nativeBody || (forwardShortcuts_ && isModalForwardableShortcut (k)))
        {
            // Returning false hands the key to the body's own keyPressed - and,
            // if the body declines it, on up every ancestor to MainComponent,
            // which is exactly the handler this forwarder targets. So a claimed
            // key stays suppressed ONLY because the body consumes every code it
            // claims: claim implies consume.
            auto* claimant = dynamic_cast<ModalKeyClaimant*> (getBody());
            if (! nativeBody && claimant != nullptr && claimant->claimsKeyCode (k.getKeyCode()))
                return false;

            if (auto* mc = focusRestoreTarget().getComponent())
                return mc->keyPressed (k);
        }
        return false;
    }

    // Borrowed plugin-editor bodies resize themselves when the native
    // window embeds or the plugin rescales its UI; the host moves or resizes
    // when its containing window changes. Re-centre and re-fit the backdrop
    // either way. Direct body moves are handled by the body itself; after an
    // ancestor-only move, resized() refreshes any embedded native child.
    void componentMovedOrResized (juce::Component& c, bool wasMoved, bool wasResized) override
    {
        if (borrowedBody_ == nullptr) return;
        const bool bodyResized = &c == borrowedBody_ && wasResized;
        const bool hostChanged = &c == host.getComponent() && (wasMoved || wasResized);
        if (! bodyResized && ! hostChanged) return;
        if (dim_ != nullptr && host != nullptr)
            dim_->setBounds (host->getLocalBounds());

        if (foreignWindow_ != nullptr && borrowedBody_->getParentComponent() == foreignWindow_.get())
        {
            if (bodyResized)
                foreignWindow_->setSize (borrowedBody_->getWidth() + 2 * kBackdropMargin,
                                         borrowedBody_->getHeight() + 2 * kBackdropMargin);
            if (hostChanged) foreignProxy_.setBounds (host->getLocalBounds());
            return;
        }

        recenterBody();
        if (hostChanged && wasMoved)
            borrowedBody_->resized();
        if (hostChanged && wasResized)
            if (auto callback = borrowedHostResized)
                callback (showGeneration_, ! activeModalStack().empty()
                                               && activeModalStack().back() == this);
    }

    class Backdrop final : public juce::Component
    {
    public:
        Backdrop() { setOpaque (false); setInterceptsMouseClicks (false, false); }
        void userTriedToCloseWindow() override { if (auto callback = onClose) callback(); }
        std::function<void()> onClose;
        bool (*lightColours) (std::uint32_t&, std::uint32_t&) noexcept = nullptr;
        void paint (juce::Graphics& g) override
        {
            std::uint32_t fill = 0xff202024u;
            std::uint32_t border = 0xff3a3a42u;
            if (lightColours != nullptr)
                lightColours (fill, border);
            const auto r = getLocalBounds().toFloat();
            g.setColour (juce::Colour (0xff141418).withAlpha (0.55f));
            g.fillRoundedRectangle (r.translated (0.0f, 4.0f), 8.0f);
            g.setColour (juce::Colour (fill));
            if (isOnDesktop()) g.fillAll();
            else g.fillRoundedRectangle (r, 8.0f);
            g.setColour (juce::Colour (border));
            g.drawRoundedRectangle (r.reduced (0.5f), 8.0f, 1.0f);
        }
    };

    static constexpr int kBackdropMargin = 6;

    void hideForeignWindow()
    {
        if (foreignWindow_ != nullptr) foreignWindow_->setVisible (false);
        if (auto* parent = foreignProxy_.getParentComponent())
            parent->removeChildComponent (&foreignProxy_);
    }

    // SafePointer, not raw: the function-local-static shared modals
    // (DuskAlerts, DuskContextMenu, DuskComboBox, file browser, plugin
    // picker) outlive MainComponent. If one is still open at quit, its
    // static destructor runs close() after the host was destroyed - a
    // raw pointer would dereference freed memory in removeChildComponent.
    juce::Component::SafePointer<juce::Component> host;
    std::unique_ptr<DimOverlay> dim_;
    std::unique_ptr<Backdrop> backdrop_;
    // The X11 parent outlives cached foreign editors, including while closed.
    std::unique_ptr<Backdrop> foreignWindow_;
    NativePanelProxy foreignProxy_;
    std::unique_ptr<juce::Component> body_;
    juce::Component* borrowedBody_ = nullptr;
    std::function<void()> userOnDismiss;
    std::function<void()> userOnDismissOutside;
    std::function<void (unsigned long long, bool)> borrowedHostResized;
    unsigned long long showGeneration_ = 0;
    // Where the parent show() was asked for sits in the host the modal stacked into:
    // repositionBody takes the caller's position in that parent's coordinates.
    int requestedOffsetX_ = 0;
    int requestedOffsetY_ = 0;
    bool escapeDismisses = true;
    bool forwardShortcuts_ = true;
    bool listeningForOutsideClicks = false;
    const bool safeAcrossTrackMove_ = false;
    const bool bodyDrawsFrame_ = false;

    // Plugin editors (OOP / XEmbed / GL-rendering hosts especially) paint
    // above the modal in the native window's z-order regardless of toFront(),
    // so they are hidden for the modal's lifetime.
    PluginEditorHider editorHider_;
};

// A native panel window holds keyboard focus at the platform level, so the keys a
// dialog lets through die inside it exactly as they would at a JUCE modal body. The
// panel reports which shortcut the user asked for and this turns it back into the key
// press MainComponent binds - the same hop keyPressed above makes, from the other side
// of the framework boundary.
//
// The press is posted, never made in place: the panel reports from inside its own
// frame, and what the shortcut does can destroy that panel - an undo of a track move
// rebuilds the strip a compressor editor belongs to.
inline void dispatchShellShortcut (imgui::ShellShortcut shortcut)
{
    // Key codes, not KeyPress objects: isModalForwardableShortcut reads these same
    // codes, so the two forwarders cannot drift on what counts as a shortcut.
    //
    // The punch pair carries Shift. keyPressed accepts either bracket glyph so the
    // shifted X11 form still reaches it, but it picks punch over loop by reading the
    // modifier, not the glyph - so a shifted binding sent bare would quietly set the
    // loop boundary the user was not asking for.
    struct Binding { int code; int character; int mods; };
    constexpr int shift = juce::ModifierKeys::shiftModifier;
    constexpr int command = juce::ModifierKeys::commandModifier;
    static const Binding bindings[] = {
        { juce::KeyPress::spaceKey, ' ', 0 },
        { 'R', 'r', 0 },
        { juce::KeyPress::homeKey, 0, 0 },
        { '.', '.', 0 },
        { 'L', 'l', 0 },
        { 'P', 'p', 0 },
        { '[', '[', 0 },
        { ']', ']', 0 },
        { '{', '{', shift },
        { '}', '}', shift },
        { juce::KeyPress::F11Key, 0, 0 },
        { 'Z', 'z', command },
        { 'Z', 'z', command | shift },
        { 'S', 's', command },
        { 'S', 's', command | shift },
        { 'Q', 'q', command },
        { '1', '1', command },
        { '2', '2', command },
        { '3', '3', command },
        { '4', '4', command }
    };
    static_assert (std::size (bindings)
                       == static_cast<std::size_t> (imgui::ShellShortcut::count),
                   "every ShellShortcut needs the key press the shell binds it to");

    const auto index = static_cast<std::size_t> (shortcut);
    if (index >= std::size (bindings))
        return;
    dusk::callAsync ([target = EmbeddedModal::focusRestoreTarget(), binding = bindings[index]]
    {
        if (auto* const component = target.getComponent())
            component->keyPressed (juce::KeyPress (binding.code, binding.mods, binding.character));
    });
}

// Global KeyListener that forwards transport / navigation hotkeys (Space, R,
// Home, '.', F11 - see isModalForwardableShortcut) to the registered
// MainComponent regardless of where focus currently sits.
// Attach to modal surfaces that bypass EmbeddedModal (e.g. the TapeMachine
// gear modal's raw DimOverlay host) so the user can play / stop / record /
// return-to-zero while those modals are open. EmbeddedModal-based popups
// already forward in their own keyPressed.
class TransportKeyForwarder final : public juce::KeyListener
{
public:
    static TransportKeyForwarder& instance()
    {
        static TransportKeyForwarder t;
        return t;
    }

    bool keyPressed (const juce::KeyPress& k, juce::Component* target) override
    {
        if (! isModalForwardableShortcut (k)) return false;
        // Same claim contract as EmbeddedModal's forwarder: a body that binds
        // this key to its own input keeps it (and must consume it).
        if (auto* claimant = dynamic_cast<ModalKeyClaimant*> (target))
            if (claimant->claimsKeyCode (k.getKeyCode()))
                return false;
        if (auto* mc = EmbeddedModal::focusRestoreTarget().getComponent())
            return mc->keyPressed (k);
        return false;
    }
};

// Convenience - installs the singleton transport-key forwarder on c.
// No removal step needed: the singleton outlives every component, and
// JUCE auto-clears the listener list when c is destructed.
inline void attachTransportKeyForwarder (juce::Component& c)
{
    c.addKeyListener (&TransportKeyForwarder::instance());
}
} // namespace duskstudio
