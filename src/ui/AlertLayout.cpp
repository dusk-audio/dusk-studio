#include "AlertLayout.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace duskstudio::alerts
{
namespace
{
constexpr int kInfoWidth = 460;
constexpr int kConfirmWidth = 480;
constexpr int kTextWidth = 460;
constexpr int kDecisionMinButton = 110;

std::size_t characterEnd (const std::string& text, std::size_t at) noexcept
{
    ++at;
    while (at < text.size() && (static_cast<unsigned char> (text[at]) & 0xc0) == 0x80)
        ++at;
    return at;
}

// The longest run of whole characters from `word` that fits, never less than one.
std::size_t fittingPrefix (const std::string& word, float width, float size, const Measure& measure)
{
    std::size_t fits = characterEnd (word, 0);
    for (std::size_t next = fits; next < word.size();)
    {
        next = characterEnd (word, next);
        if (measure (word.substr (0, next), size) > width)
            break;
        fits = next;
    }
    return fits;
}

void wrapParagraph (const std::string& paragraph, float width, float size, const Measure& measure,
                    std::vector<std::string>& lines)
{
    std::size_t at = 0;
    while (at < paragraph.size() && paragraph[at] == ' ')
        ++at;
    std::string line = paragraph.substr (0, at);
    bool lineHasWord = false;

    while (at < paragraph.size())
    {
        const auto wordStart = paragraph.find_first_not_of (' ', at);
        if (wordStart == std::string::npos)
            break;
        const auto spaces = paragraph.substr (at, wordStart - at);
        auto wordEnd = paragraph.find (' ', wordStart);
        if (wordEnd == std::string::npos)
            wordEnd = paragraph.size();
        std::string word = paragraph.substr (wordStart, wordEnd - wordStart);
        at = wordEnd;

        if (lineHasWord)
        {
            if (measure (line + spaces + word, size) <= width)
            {
                line += spaces + word;
                continue;
            }
            lines.push_back (std::move (line));
            line.clear();
        }

        while (measure (line + word, size) > width && ! word.empty())
        {
            if (! line.empty())
            {
                // An indent too deep for the word to start beside it goes.
                const auto cut = fittingPrefix (word, width - measure (line, size), size, measure);
                if (measure (line + word.substr (0, cut), size) > width)
                {
                    line.clear();
                    continue;
                }
                lines.push_back (line + word.substr (0, cut));
                word.erase (0, cut);
                line.clear();
                continue;
            }
            const auto cut = fittingPrefix (word, width, size, measure);
            lines.push_back (word.substr (0, cut));
            word.erase (0, cut);
        }
        line += word;
        lineHasWord = true;
    }
    lines.push_back (std::move (line));
}

int buttonWidth (const Spec& spec, std::size_t index, const Measure& measure)
{
    const auto& button = spec.buttons[index];
    int base = 100;
    switch (spec.kind)
    {
        case Kind::decision: base = kDecisionMinButton; break;
        case Kind::confirm:  base = index + 1 == spec.buttons.size() ? 110 : 100; break;
        case Kind::info:
        case Kind::text:     break;
    }
    const auto label = static_cast<int> (std::ceil (measure (button.label, kButtonTextSize)));
    return std::max (base, label + kButtonTextPad);
}

int preferredWidth (const Spec& spec, const Measure& measure)
{
    switch (spec.kind)
    {
        case Kind::info:    return kInfoWidth;
        case Kind::confirm: return kConfirmWidth;
        case Kind::text:    return kTextWidth;
        case Kind::decision: break;
    }
    int row = 0;
    for (std::size_t i = 0; i < spec.buttons.size(); ++i)
        row += buttonWidth (spec, i, measure) + kButtonGap;
    return std::max ({ kConfirmWidth, 60 + 120 * static_cast<int> (spec.buttons.size()), 2 * kPad + row });
}

std::vector<std::string> bodyLines (const Spec& spec, int width, const Measure& measure)
{
    if (spec.kind == Kind::text)
        return { spec.message };
    return wrap (spec.message.empty() ? std::string (kNoMessage) : spec.message,
                 static_cast<float> (width - 2 * kPad), kBodySize, measure);
}

int bodyTop() noexcept
{
    return kPad + kTitleHeight + kTitleGap;
}
} // namespace

Spec infoSpec (std::string title, std::string message)
{
    Spec spec;
    spec.kind = Kind::info;
    spec.title = std::move (title);
    spec.message = std::move (message);
    spec.buttons = { { "OK", false } };
    return spec;
}

Spec confirmSpec (std::string title, std::string message, std::string primaryLabel,
                  std::string secondaryLabel, bool destructive)
{
    Spec spec;
    spec.kind = Kind::confirm;
    spec.title = std::move (title);
    spec.message = std::move (message);
    spec.buttons = { { std::move (secondaryLabel), false }, { std::move (primaryLabel), destructive } };
    spec.destructive = destructive;
    return spec;
}

Spec decisionSpec (std::string title, std::string message, std::vector<Button> buttons)
{
    Spec spec;
    spec.kind = Kind::decision;
    spec.title = std::move (title);
    spec.message = std::move (message);
    spec.buttons = std::move (buttons);
    return spec;
}

Spec textSpec (std::string title, std::string prompt, std::string initialText)
{
    Spec spec;
    spec.kind = Kind::text;
    spec.title = std::move (title);
    spec.message = std::move (prompt);
    spec.buttons = { { "Cancel", false }, { "OK", false } };
    spec.initialText = std::move (initialText);
    return spec;
}

int defaultButton (const Spec& spec) noexcept
{
    switch (spec.kind)
    {
        case Kind::info:     return spec.buttons.empty() ? -1 : 0;
        case Kind::confirm:
        case Kind::text:     return spec.buttons.size() == 2 ? 1 : -1;
        case Kind::decision: break;
    }
    return -1;
}

int cancelButton (const Spec& spec) noexcept
{
    switch (spec.kind)
    {
        case Kind::info:     return spec.buttons.empty() ? -1 : 0;
        case Kind::confirm:  return spec.destructive || spec.buttons.size() != 2 ? -1 : 0;
        case Kind::text:     return spec.buttons.size() == 2 ? 0 : -1;
        case Kind::decision: break;
    }
    return -1;
}

bool acceptsText (const Spec& spec, int button) noexcept
{
    return spec.kind == Kind::text && button == 1;
}

int stepFocus (const Spec& spec, int from, int direction) noexcept
{
    const int count = static_cast<int> (spec.buttons.size());
    if (count == 0)
        return -1;
    if (from < 0 || from >= count)
        return direction >= 0 ? 0 : count - 1;
    return ((from + (direction >= 0 ? 1 : -1)) % count + count) % count;
}

std::vector<std::string> wrap (const std::string& text, float width, float size, const Measure& measure)
{
    std::vector<std::string> lines;
    std::size_t at = 0;
    for (;;)
    {
        const auto end = text.find ('\n', at);
        auto paragraph = text.substr (at, end == std::string::npos ? std::string::npos : end - at);
        if (! paragraph.empty() && paragraph.back() == '\r')
            paragraph.pop_back();
        wrapParagraph (paragraph, width, size, measure, lines);
        if (end == std::string::npos)
            break;
        at = end + 1;
    }
    return lines;
}

Layout layout (const Spec& spec, const Measure& measure)
{
    const int width = preferredWidth (spec, measure);
    if (spec.kind == Kind::text)
        return layout (spec, measure, width, kMinHeight);
    const auto lines = bodyLines (spec, width, measure);
    const int wanted = bodyTop() + static_cast<int> (lines.size()) * kLineHeight + kBodyGap + kButtonHeight + kPad;
    return layout (spec, measure, width, std::clamp (wanted, kMinHeight, kMaxHeight));
}

Layout layout (const Spec& spec, const Measure& measure, int width, int height)
{
    Layout result;
    result.width = width;
    result.height = height;
    const int inner = std::max (0, width - 2 * kPad);
    result.title = { kPad, kPad, inner, kTitleHeight };
    result.lines = bodyLines (spec, width, measure);

    const int buttonTop = height - kPad - kButtonHeight;
    if (spec.kind == Kind::text)
    {
        result.body = { kPad, bodyTop(), inner, kLineHeight };
        result.field = { kPad, bodyTop() + kLineHeight + kFieldGap, inner, kFieldHeight };
    }
    else
    {
        result.body = { kPad, bodyTop(), inner, std::max (0, buttonTop - kBodyGap - bodyTop()) };
    }

    result.buttons.resize (spec.buttons.size());
    int right = width - kPad;
    for (auto i = spec.buttons.size(); i-- > 0;)
    {
        const int w = buttonWidth (spec, i, measure);
        result.buttons[i] = { right - w, buttonTop, w, kButtonHeight };
        right -= w + kButtonGap;
    }
    return result;
}

int buttonAt (const Layout& layout, int x, int y) noexcept
{
    for (std::size_t i = 0; i < layout.buttons.size(); ++i)
        if (layout.buttons[i].contains (x, y))
            return static_cast<int> (i);
    return -1;
}
} // namespace duskstudio::alerts
