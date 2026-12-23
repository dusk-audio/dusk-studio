#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace duskstudio
{
class EmbeddedModal;

// Where an info alert or a decision puts its panel. By default each uses its own
// shared modal, and app shortcuts reach the window under it. An info alert raised while
// that modal is up waits until it is answered; a decision replaces the one before it. A
// prompt deciding what happens to the session passes a modal of its own and withholds the
// shortcuts.
struct DuskModalPlacement
{
    EmbeddedModal* modal = nullptr;
    bool forwardShortcuts = true;
};

// The app's alerts, over its main window. Each is drawn natively where the window can
// carry a native child; see DuskAlerts.h for the modes and what closes each one. False
// when there is no main window to show it over.
namespace alerts
{
#if DUSKSTUDIO_HAS_NATIVE_UI
bool offerKey (const std::string& description, std::uint32_t character);
#endif

struct Action
{
    std::string label;
    std::function<void()> onClick;
    bool destructive = false;
};

bool info (std::string title, std::string message, std::function<void()> onDismiss = {},
           DuskModalPlacement placement = {});

bool confirm (std::string title, std::string message, std::string primaryLabel, std::function<void()> onPrimary,
              std::string secondaryLabel, std::function<void()> onSecondary, bool destructive = false);

bool decision (std::string title, std::string message, std::vector<Action> actions,
               DuskModalPlacement placement = {});

// onAccept gets the text with the whitespace at either end trimmed.
bool textInput (std::string title, std::string prompt, std::string initial,
                std::function<void (const std::string&)> onAccept);
} // namespace alerts

// Shows the alert that waited for one the harness took down without answering it.
void showWaitingAlertForScenario();

// The open confirm's title and message; empty while none is up.
std::vector<std::string> confirmationTextForScenario();

// These act on the top modal when it is an alert, and return false otherwise.
bool clickAlertButtonForScenario (const std::string& label);
// Puts the pointer in the text input's field, as a click there does.
bool focusAlertTextInputForScenario();
// A key the user pressed while the alert's native child held the keyboard, which the
// shell then never receives. False while the child does not hold it.
bool alertKeyForScenario (const std::string& description, char text);
// The middle of a button by its label, or of the text input's field ("##field"), from
// the top-left of the alert's stand-in.
bool alertControlPointForScenario (const std::string& control, int& x, int& y);
bool alertNativeForScenario();
} // namespace duskstudio
