#pragma once

#include <functional>
#include <string>
#include <vector>

// What an alert shows, which of its buttons a key or an outside press means, and where
// everything sits, in design pixels. The native view draws and hit-tests from these,
// and so does the panel that stands in for it where no native child could open.
namespace duskstudio::alerts
{
enum class Kind
{
    info,
    confirm,
    decision,
    text
};

struct Button
{
    std::string label;
    bool destructive = false;
};

struct Spec
{
    Kind kind = Kind::info;
    std::string title;
    // The prompt above the field, for a text input.
    std::string message;
    // Left to right as drawn.
    std::vector<Button> buttons;
    std::string initialText;
    // A destructive confirm takes neither Escape nor an outside press.
    bool destructive = false;
};

Spec infoSpec (std::string title, std::string message);
// Drawn secondary then primary, so the primary sits rightmost.
Spec confirmSpec (std::string title, std::string message, std::string primaryLabel,
                  std::string secondaryLabel, bool destructive);
Spec decisionSpec (std::string title, std::string message, std::vector<Button> buttons);
// Cancel then OK.
Spec textSpec (std::string title, std::string prompt, std::string initialText);

// The button Return presses when no button has the keyboard: OK, the primary, or the
// text input's OK. -1 for a decision, which takes an explicit choice.
int defaultButton (const Spec& spec) noexcept;

// The button Escape and a press outside the alert mean: OK, the secondary, or the
// text input's Cancel. -1 where neither closes the alert: a decision, or a
// destructive confirm.
int cancelButton (const Spec& spec) noexcept;

// The OK of a text input, which carries the field's text.
bool acceptsText (const Spec& spec, int button) noexcept;

// Tab and Shift+Tab walk the buttons from the one that has the keyboard, round from
// either end; -1 (none yet) starts at the first or the last.
int stepFocus (const Spec& spec, int from, int direction) noexcept;

inline constexpr int kPad = 20;
inline constexpr float kTitleSize = 16.0f;
inline constexpr int kTitleHeight = 24;
inline constexpr int kTitleGap = 10;
inline constexpr float kBodySize = 13.0f;
inline constexpr int kLineHeight = 18;
inline constexpr int kBodyGap = 16;
inline constexpr float kButtonTextSize = 14.0f;
inline constexpr int kButtonHeight = 32;
inline constexpr int kButtonGap = 8;
inline constexpr int kButtonTextPad = 32;
inline constexpr int kFieldGap = 8;
inline constexpr int kFieldHeight = 28;
inline constexpr int kMinHeight = 220;
inline constexpr int kMaxHeight = 620;
inline constexpr const char* kNoMessage = "(no message)";

// The width of `text` drawn at `size`.
using Measure = std::function<float (const std::string& text, float size)>;

// `text` broken into lines no wider than `width` at `size`: at each newline, then
// between words, then inside a word too long for a line of its own. A paragraph's
// leading spaces stay, so an indented line keeps its indent.
std::vector<std::string> wrap (const std::string& text, float width, float size, const Measure& measure);

struct Rect
{
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool contains (int px, int py) const noexcept
    {
        return px >= x && py >= y && px < x + width && py < y + height;
    }
};

struct Layout
{
    int width = 0;
    int height = 0;
    Rect title;
    // The message's lines, from body's top, kLineHeight apart; a text input's prompt.
    Rect body;
    std::vector<std::string> lines;
    // Zero-sized except on a text input.
    Rect field;
    // One per button, in the spec's order.
    std::vector<Rect> buttons;
};

// The alert at the size it asks for.
Layout layout (const Spec& spec, const Measure& measure);

// The alert laid out in `width` by `height`, which the window may have cut down from
// the size it asked for: the buttons stay on the bottom edge.
Layout layout (const Spec& spec, const Measure& measure, int width, int height);

// The button at a point; -1 for none.
int buttonAt (const Layout& layout, int x, int y) noexcept;
} // namespace duskstudio::alerts
