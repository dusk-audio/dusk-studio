#pragma once

#include "DuskPanelWindow.h"
#include "../AlertLayout.h"

#include <functional>
#include <memory>
#include <string>

namespace duskstudio::imgui
{
// An alert's body: title, message and buttons, and for a text input the prompt and a
// field that holds the keyboard from the first frame with its text selected.
//
// A button is pressed by a click on it, by Return (the button Tab moved to, else the
// alert's default), and, where the alert has one, its cancel button by Escape. The
// view keeps Return, Tab and Escape (keepsKey), so the host replays them when the
// shell receives them instead; while the field is being edited every key is the
// field's (capturesKeyboard).
struct AlertContent
{
    alerts::Spec spec;

    // Called from inside the panel's frame with the button's index in spec.buttons and,
    // for a text input, the field's text; the host defers whatever closes the window.
    std::function<void (int button, const std::string& text)> pressed;
};

std::unique_ptr<DuskPanelView> makeAlertView (AlertContent content);

// The alert's layout at the size it asks for, measured in the face it draws in.
alerts::Layout alertLayout (const alerts::Spec& spec);
} // namespace duskstudio::imgui
