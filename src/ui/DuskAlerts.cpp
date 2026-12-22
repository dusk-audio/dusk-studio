#include "DuskAlerts.h"
#include "AlertLayout.h"
#include "EmbeddedModal.h"
#include "ModalColours.h"
#include "../foundation/MessageThread.h"
#include "../foundation/Text.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "NativeEditorEmbedScale.h"
 #include "imgui/AlertView.h"
 #include "imgui/PanelMeasure.h"
#endif

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio
{
namespace
{
namespace al = alerts;

// Each helper owns its own static modal so an alert can stack OVER a
// confirm (e.g. picker's scan-complete inside a destructive-action
// prompt - admittedly rare). Pattern mirrors sharedPickerModal vs
// sharedAlertModal in PluginPickerHelpers.cpp.
EmbeddedModal& alertModal()    { static EmbeddedModal m; return m; }
EmbeddedModal& confirmModal()  { static EmbeddedModal m; return m; }
EmbeddedModal& decisionModal() { static EmbeddedModal m; return m; }
EmbeddedModal& textModal()     { static EmbeddedModal m; return m; }

constexpr float kAlertDim = 0.55f;

// The button pressed, by its index in the spec, and the field's text for a text input's OK.
using Answer = std::function<void (int button, const std::string& text)>;

al::Measure measure()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return imgui::measuredTextWidth;
   #else
    return [] (const std::string& text, float size)
    { return juce::Font (juce::FontOptions (size)).getStringWidthFloat (juce::String (text)); };
   #endif
}

// The alert's stand-in in the modal stack. Under the native UI a native child over it
// draws the alert and takes its input, while the stand-in keeps everything the modal
// stack gives it - the dim, Escape and outside presses by the alert's rule, focus, the
// editors it covers. It draws the alert itself while that child is hidden under a later
// modal, and takes the input too where no child could be opened.
class AlertPanel final : public juce::Component,
                         public ModalKeyClaimant
{
public:
    AlertPanel (al::Spec shownSpec, Answer onAnswer)
        : spec (std::move (shownSpec)), answer (std::move (onAnswer))
    {
        laid = al::layout (spec, measure());
        setTitle (spec.title);
        setDescription (spec.message);
        setOpaque (true);
        setWantsKeyboardFocus (true);
       #if DUSKSTUDIO_HAS_NATIVE_UI
        // Tagged as a native surface, so a modal opened over the alert takes its child
        // down with the editors and puts it back when it goes.
        proxy.onVisibilityChanged = [this]
        {
            if (window != nullptr)
                window->setShown (proxy.isVisible());
            repaint();
        };
        addAndMakeVisible (proxy);
       #endif
        setSize (laid.width, laid.height);
    }

    ~AlertPanel() override
    {
        *alive = false;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        imgui::DuskPanelWindow::retire (std::move (window));
       #endif
    }

    // The modal takes the panel out of the window when it closes and destroys it a
    // tick later; the native child goes with the first.
    void parentHierarchyChanged() override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (getParentComponent() == nullptr && window != nullptr)
        {
            *alive = false;
            native = false;
            imgui::DuskPanelWindow::retire (std::move (window));
        }
       #endif
    }

    // Opens the native child over this panel once the modal has put it in place, or
    // makes the panel the alert where it cannot.
    void present (bool forwardShortcuts)
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        juce::Component* top = getTopLevelComponent();
        const auto parent = top != nullptr ? embedscale::nativeParentHandle (*top) : 0;
        if (parent != 0)
        {
            window = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-alert", "alert", "Alert");
            window->setShellKeys (forwardShortcuts ? imgui::PanelShellKeys::dialog : imgui::PanelShellKeys::none);
            const auto alivePanel = alive;
            imgui::DuskPanelWindow::Callbacks callbacks;
            callbacks.closed = [this, alivePanel]
            {
                dusk::callAsync ([this, alivePanel]
                {
                    if (! *alivePanel || ! native)
                        return;
                    native = false;
                    takeInput();
                });
            };
            callbacks.shortcut = [] (imgui::ShellShortcut shortcut) { dispatchShellShortcut (shortcut); };
            callbacks.geometry = [this] { return geometry(); };
            window->setCallbacks (std::move (callbacks));

            imgui::AlertContent content;
            content.spec = spec;
            content.pressed = [this, alivePanel] (int button, const std::string& text)
            {
                dusk::callAsync ([this, alivePanel, button, text] { if (*alivePanel) press (button, text); });
            };
            window->setView (imgui::makeAlertView (std::move (content)));
            if (window->open (parent, geometry()))
            {
                native = true;
                // The scenario step after the one that raised the alert waits for its first frames.
                window->expectInputForScenario();
                repaint();
                return;
            }
            window.reset();
        }
       #else
        (void) forwardShortcuts;
       #endif
        takeInput();
    }

    void resized() override
    {
        laid = al::layout (spec, measure(), getWidth(), getHeight());
       #if DUSKSTUDIO_HAS_NATIVE_UI
        proxy.setBounds (getLocalBounds());
       #endif
        if (editor != nullptr)
            editor->setBounds (toBounds (laid.field));
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (modalcolours::argb (modalcolours::panel, 0xff1a1a22)));
        if (nativeShown())
            return;

        g.setColour (juce::Colour (modalcolours::argb (modalcolours::text, 0xffffffff)));
        g.setFont (juce::Font (juce::FontOptions (al::kTitleSize, juce::Font::bold)));
        g.drawText (spec.title, toBounds (laid.title), juce::Justification::topLeft, true);

        const auto ink = modalcolours::argb (modalcolours::text, 0xffd0d0d4);
        g.setColour (juce::Colour (ink));
        g.setFont (juce::Font (juce::FontOptions (al::kBodySize)));
        for (std::size_t i = 0; i < laid.lines.size(); ++i)
        {
            const int top = laid.body.y + static_cast<int> (i) * al::kLineHeight;
            if (top + al::kLineHeight > laid.body.y + laid.body.height)
                break;
            g.drawText (laid.lines[i], laid.body.x, top, laid.body.width, al::kLineHeight,
                        juce::Justification::centredLeft, false);
        }

        g.setFont (juce::Font (juce::FontOptions (al::kButtonTextSize)));
        for (std::size_t i = 0; i < spec.buttons.size(); ++i)
        {
            const juce::Rectangle<float> area = toBounds (laid.buttons[i]).toFloat();
            const bool down = static_cast<int> (i) == armed, destructive = spec.buttons[i].destructive;
            g.setColour (juce::Colour (down ? 0xff5a4880u : destructive ? 0xff7a3030u
                                            : modalcolours::argb (modalcolours::button, 0xff262630)));
            g.fillRoundedRectangle (area, 4.0f);
            g.setColour (juce::Colour (modalcolours::argb (modalcolours::border, 0xff3a3a44)));
            g.drawRoundedRectangle (area.reduced (0.5f), 4.0f, 1.0f);
            g.setColour (juce::Colour (down || destructive ? 0xffd0d0d4u : ink));
            g.drawText (spec.buttons[i].label, area, juce::Justification::centred, true);
        }
    }

    // Over a native child the press is the child's: X11 hands JUCE a copy of it.
    void mouseDown (const juce::MouseEvent& e) override
    {
        if (drawnNatively())
            return;
        armed = al::buttonAt (laid, e.x, e.y);
        repaint();
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (drawnNatively())
            return;
        const int released = std::exchange (armed, -1);
        repaint();
        if (released >= 0 && released == al::buttonAt (laid, e.x, e.y))
            press (released, editorText());
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (drawnNatively())
        {
            const auto description = key.getTextDescription().toStdString();
            const auto character = static_cast<std::uint32_t> (key.getTextCharacter());
            return al::offerKey (description, character);
        }
       #endif
        if (key == juce::KeyPress::returnKey && al::defaultButton (spec) >= 0)
        {
            press (al::defaultButton (spec), editorText());
            return true;
        }
        return false;
    }

    // While the native field takes the typing, a bare transport key is a character in it.
    bool claimsKeyCode (int) const override
    {
        return drawnNatively() && spec.kind == al::Kind::text;
    }

    void press (int button, const std::string& text)
    {
        if (answered || button < 0 || button >= static_cast<int> (spec.buttons.size()))
            return;
        answered = true;
        const auto onAnswer = answer;
        if (onAnswer)
            onAnswer (button, text);
    }

    const al::Spec& shownSpec() const noexcept { return spec; }
    const al::Layout& laidOut() const noexcept { return laid; }

    bool drawnNatively() const noexcept
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return native && window != nullptr;
       #else
        return false;
       #endif
    }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::DuskPanelWindow* nativeWindow() const noexcept { return drawnNatively() ? window.get() : nullptr; }
   #endif

private:
    bool nativeShown() const noexcept
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return drawnNatively() && proxy.isVisible();
       #else
        return false;
       #endif
    }

    static juce::Rectangle<int> toBounds (const al::Rect& r) { return { r.x, r.y, r.width, r.height }; }

    std::string editorText() const
    {
        return editor != nullptr ? editor->getText().toStdString() : std::string {};
    }

    // The panel is the alert: its buttons take presses, and a text input gets a field.
    void takeInput()
    {
        if (spec.kind == al::Kind::text && editor == nullptr)
        {
            editor = std::make_unique<juce::TextEditor>();
            editor->setText (spec.initialText, false);
            editor->setPopupMenuEnabled (false);
            editor->setColour (juce::TextEditor::backgroundColourId, juce::Colour (modalcolours::argb (modalcolours::field, 0xff14141a)));
            editor->setColour (juce::TextEditor::textColourId, juce::Colour (modalcolours::argb (modalcolours::text, 0xffe0e0e4)));
            editor->setColour (juce::TextEditor::outlineColourId, juce::Colour (modalcolours::argb (modalcolours::border, 0xff34343c)));
            editor->setColour (juce::TextEditor::focusedOutlineColourId, juce::Colour (0xff6a5aa0));
            editor->setSelectAllWhenFocused (true);
            editor->onReturnKey = [this] { press (al::defaultButton (spec), editorText()); };
            editor->setBounds (toBounds (laid.field));
            addAndMakeVisible (*editor);
            if (isShowing())
                editor->grabKeyboardFocus();
        }
        repaint();
    }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::DuskPanelWindow::Geometry geometry() const
    {
        juce::Component* top = getTopLevelComponent();
        if (top == nullptr || ! isShowing())
            return {};
        const auto child = embedscale::childGeometryFor (*top, top->getLocalArea (this, getLocalBounds()));
        return { child.x, child.y, child.width, child.height, child.scale };
    }

    NativePanelProxy proxy;
    std::unique_ptr<imgui::DuskPanelWindow> window;
    bool native = false;
   #endif

    al::Spec spec;
    Answer answer;
    al::Layout laid;
    std::unique_ptr<juce::TextEditor> editor;
    int armed = -1;
    bool answered = false;
    std::shared_ptr<bool> alive = std::make_shared<bool> (true);
};

AlertPanel* topAlert()
{
    const auto& stack = EmbeddedModal::activeModalStack();
    return stack.empty() ? nullptr : dynamic_cast<AlertPanel*> (stack.back()->getBody());
}

void present (juce::Component& parent, EmbeddedModal& modal, al::Spec spec, Answer answer,
              float dimAlpha, bool forwardShortcuts)
{
    const int cancel = al::cancelButton (spec);
    auto panel = std::make_unique<AlertPanel> (std::move (spec), std::move (answer));
    auto* shown = panel.get();
    std::function<void()> onDismiss;
    if (cancel >= 0)
        onDismiss = [shown, cancel] { shown->press (cancel, {}); };
    modal.show (parent, std::move (panel), std::move (onDismiss),
                /*dismissOnClickOutside*/ cancel >= 0, /*dismissOnEscape*/ cancel >= 0,
                dimAlpha, /*hidePluginEditors*/ true, /*useOverlay*/ true, forwardShortcuts);
    shown->present (forwardShortcuts);
    modal.themeBackdrop();
}

struct WaitingInfo
{
    std::string title, message;
    std::function<void()> onDismiss;
    bool forwardShortcuts = true;
};

// Info alerts raised while one was up, oldest first.
std::deque<WaitingInfo>& waitingInfos()
{
    static std::deque<WaitingInfo> waiting;
    return waiting;
}

// Whether the same words are up or waiting. A key held down can be refused for the
// same reason many times over.
bool alreadyTold (const std::string& title, const std::string& message)
{
    const auto* up = dynamic_cast<const AlertPanel*> (alertModal().getBody());
    if (up != nullptr && up->shownSpec().title == title && up->shownSpec().message == message)
        return true;
    return std::any_of (waitingInfos().begin(), waitingInfos().end(), [&] (const WaitingInfo& waiting)
                        { return waiting.title == title && waiting.message == message; });
}

// An alert the last answer raised goes first, and this runs again when that one is answered.
void showNextInfo()
{
    if (waitingInfos().empty() || alertModal().isOpen())
        return;
    auto next = std::move (waitingInfos().front());
    waitingInfos().pop_front();
    al::info (std::move (next.title), std::move (next.message), std::move (next.onDismiss),
              { nullptr, next.forwardShortcuts });
}

void presentInfo (juce::Component& parent, std::string title, std::string message,
                  std::function<void()> onDismiss, DuskModalPlacement placement)
{
    const bool shared = placement.modal == nullptr;
    auto* modal = shared ? &alertModal() : placement.modal;
    if (shared && modal->isOpen())
    {
        if (onDismiss || ! alreadyTold (title, message))
            waitingInfos().push_back ({ std::move (title), std::move (message), std::move (onDismiss),
                                        placement.forwardShortcuts });
        return;
    }
    present (parent, *modal, al::infoSpec (std::move (title), std::move (message)),
             [modal, shared, onDismiss] (int, const std::string&)
             {
                 modal->close();
                 if (onDismiss) onDismiss();
                 if (shared) showNextInfo();
             },
             kAlertDim, placement.forwardShortcuts);
}

void presentConfirm (juce::Component& parent, std::string title, std::string message,
                     std::string primaryLabel, std::function<void()> onPrimary,
                     std::string secondaryLabel, std::function<void()> onSecondary, bool destructive)
{
    present (parent, confirmModal(),
             al::confirmSpec (std::move (title), std::move (message), std::move (primaryLabel),
                              std::move (secondaryLabel), destructive),
             [onPrimary, onSecondary] (int button, const std::string&)
             {
                 confirmModal().close();
                 const auto& chosen = button == 1 ? onPrimary : onSecondary;
                 if (chosen) chosen();
             },
             kEditorDimAlpha, true);
}

void presentDecision (juce::Component& parent, std::string title, std::string message,
                      std::vector<al::Action> actions, DuskModalPlacement placement)
{
    auto* modal = placement.modal != nullptr ? placement.modal : &decisionModal();
    std::vector<al::Button> buttons;
    std::vector<std::function<void()>> clicks;
    for (auto& action : actions)
    {
        buttons.push_back ({ std::move (action.label), action.destructive });
        clicks.push_back (std::move (action.onClick));
    }
    // The modal closes before the action runs, so an action that opens another
    // modal replaces this one rather than stacking on it.
    present (parent, *modal, al::decisionSpec (std::move (title), std::move (message), std::move (buttons)),
             [modal, clicks] (int button, const std::string&)
             {
                 modal->close();
                 if (const auto& click = clicks[static_cast<std::size_t> (button)]) click();
             },
             kAlertDim, placement.forwardShortcuts);
}

void presentTextInput (juce::Component& parent, std::string title, std::string prompt, std::string initial,
                       std::function<void (const std::string&)> onAccept)
{
    present (parent, textModal(), al::textSpec (std::move (title), std::move (prompt), std::move (initial)),
             [onAccept] (int button, const std::string& text)
             {
                 textModal().close();
                 if (button == 1 && onAccept) onAccept (dusk::text::trim (text));
             },
             kEditorDimAlpha, true);
}

juce::Component* mainWindow()
{
    return EmbeddedModal::focusRestoreTarget().getComponent();
}
} // namespace

namespace alerts
{
#if DUSKSTUDIO_HAS_NATIVE_UI
bool offerKey (const std::string& description, std::uint32_t character)
{
    AlertPanel* panel = topAlert();
    auto* window = panel != nullptr ? panel->nativeWindow() : nullptr;
    if (window == nullptr || ! window->isShown())
        return false;
    if (! window->offerShellKey (description, character) && ! window->takeKeptKey (description, character))
        return false;
    window->expectInputForScenario();
    return true;
}
#endif

bool info (std::string title, std::string message, std::function<void()> onDismiss, DuskModalPlacement placement)
{
    juce::Component* host = mainWindow();
    if (host == nullptr)
        return false;
    presentInfo (*host, std::move (title), std::move (message), std::move (onDismiss), placement);
    return true;
}

bool confirm (std::string title, std::string message, std::string primaryLabel, std::function<void()> onPrimary,
              std::string secondaryLabel, std::function<void()> onSecondary, bool destructive)
{
    juce::Component* host = mainWindow();
    if (host == nullptr)
        return false;
    presentConfirm (*host, std::move (title), std::move (message), std::move (primaryLabel), std::move (onPrimary),
                    std::move (secondaryLabel), std::move (onSecondary), destructive);
    return true;
}

bool decision (std::string title, std::string message, std::vector<Action> actions, DuskModalPlacement placement)
{
    juce::Component* host = mainWindow();
    if (host == nullptr)
        return false;
    presentDecision (*host, std::move (title), std::move (message), std::move (actions), placement);
    return true;
}

bool textInput (std::string title, std::string prompt, std::string initial,
                std::function<void (const std::string&)> onAccept)
{
    juce::Component* host = mainWindow();
    if (host == nullptr)
        return false;
    presentTextInput (*host, std::move (title), std::move (prompt), std::move (initial), std::move (onAccept));
    return true;
}
} // namespace alerts

void showDuskAlert (juce::Component& parent,
                     juce::String title,
                     juce::String message,
                     std::function<void()> onDismiss,
                     DuskModalPlacement placement)
{
    presentInfo (parent, title.toStdString(), message.toStdString(), std::move (onDismiss), placement);
}

void showDuskConfirm (juce::Component& parent,
                       juce::String title,
                       juce::String message,
                       juce::String primaryLabel,
                       std::function<void()> onPrimary,
                       juce::String secondaryLabel,
                       std::function<void()> onSecondary,
                       bool destructive)
{
    presentConfirm (parent, title.toStdString(), message.toStdString(), primaryLabel.toStdString(),
                    std::move (onPrimary), secondaryLabel.toStdString(), std::move (onSecondary), destructive);
}

void showDuskDecision (juce::Component& parent,
                        juce::String title,
                        juce::String message,
                        std::vector<DuskDecisionAction> actions,
                        DuskModalPlacement placement)
{
    std::vector<al::Action> converted;
    for (auto& action : actions)
        converted.push_back ({ action.label.toStdString(), std::move (action.onClick), action.destructive });
    presentDecision (parent, title.toStdString(), message.toStdString(), std::move (converted), placement);
}

void showDuskTextInput (juce::Component& parent,
                         juce::String title,
                         juce::String prompt,
                         juce::String initial,
                         std::function<void (const juce::String&)> onAccept)
{
    presentTextInput (parent, title.toStdString(), prompt.toStdString(), initial.toStdString(),
                      [onAccept] (const std::string& text)
                      {
                          if (onAccept) onAccept (juce::String::fromUTF8 (text.c_str()));
                      });
}

void showWaitingAlertForScenario() { showNextInfo(); }

std::vector<std::string> confirmationTextForScenario()
{
    if (! confirmModal().isOpen()) return {};
    const auto* panel = dynamic_cast<const AlertPanel*> (confirmModal().getBody());
    if (panel == nullptr) return {};
    return { panel->shownSpec().title, panel->shownSpec().message };
}

bool clickAlertButtonForScenario (const std::string& label)
{
    auto* panel = topAlert();
    if (panel == nullptr || ! panel->isShowing())
        return false;
    const auto& buttons = panel->shownSpec().buttons;
    const auto found = std::find_if (buttons.begin(), buttons.end(),
                                     [&label] (const al::Button& button) { return button.label == label; });
    if (found == buttons.end())
        return false;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (auto* window = panel->nativeWindow())
        if (window->clickControlForScenario (label))
            return true;
   #endif
    panel->press (static_cast<int> (found - buttons.begin()), {});
    return true;
}

bool focusAlertTextInputForScenario()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* panel = topAlert();
    if (panel == nullptr || panel->shownSpec().kind != al::Kind::text)
        return false;
    if (auto* window = panel->nativeWindow())
        return window->clickControlForScenario ("##field");
   #endif
    return false;
}

bool alertKeyForScenario (const std::string& description, char text)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* panel = topAlert();
    auto* window = panel != nullptr ? panel->nativeWindow() : nullptr;
    if (window == nullptr || ! window->hasKeyboardForScenario())
        return false;
    const bool pressed = window->inputForScenario (description);
    const bool chord = description.find (" + ") != std::string::npos && description.rfind ("shift + ", 0) != 0;
    const auto character = static_cast<unsigned char> (text);
    if (character >= 0x20 && character != 0x7f && ! chord)
        return window->typeForScenario (std::string (1, text)) || pressed;
    return pressed;
   #else
    (void) description;
    (void) text;
    return false;
   #endif
}

bool alertControlPointForScenario (const std::string& control, int& x, int& y)
{
    const auto* panel = topAlert();
    if (panel == nullptr || ! panel->isShowing())
        return false;
    const auto& laid = panel->laidOut();
    const al::Rect* target = control == "##field" && panel->shownSpec().kind == al::Kind::text ? &laid.field : nullptr;
    const auto& buttons = panel->shownSpec().buttons;
    for (std::size_t i = 0; target == nullptr && i < buttons.size(); ++i)
        if (buttons[i].label == control)
            target = &laid.buttons[i];
    if (target == nullptr)
        return false;
    x = target->x + target->width / 2;
    y = target->y + target->height / 2;
    return true;
}

bool alertNativeForScenario()
{
    const auto* panel = topAlert();
    return panel != nullptr && panel->drawnNatively();
}
} // namespace duskstudio
