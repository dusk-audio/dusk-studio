#pragma once

#include "StripServices.h"
#include "../../session/Session.h"

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

// The hover tooltips of the native console's strips: what each control says, by
// its ConsoleSemantics id, and when the tooltip under the pointer shows and goes.
// Message thread only.
namespace duskstudio::console
{
// How long the pointer rests on a control before its tooltip shows: the hover
// delay of JUCE's TooltipWindow, which the JUCE console's tooltips used.
inline constexpr std::chrono::milliseconds kTooltipDelay { 700 };

// How long a tooltip stays up, as Qt's QToolTip times it: ten seconds, and 40 ms
// more for each character past the hundredth. The console's window is not told
// when the pointer leaves it, so this is what takes down a tooltip it left behind.
inline std::chrono::milliseconds tooltipShowTime (std::size_t characters) noexcept
{
    return std::chrono::milliseconds (10000 + 40 * static_cast<long long> (characters > 100 ? characters - 100 : 0));
}

// What a tooltip reads beside the session: view state the strips keep themselves.
struct TooltipView
{
    bool timelineShown = false;      // the strips' own compact mode
    bool eqGraphShown = false;       // the hovered channel's response graph
    bool eqControlsExpanded = false; // the hovered channel's EQ controls, with the timeline shown
    bool tapeCanExpand = false;      // the master strip has the height for the tape controls
    bool tapeControlsShown = false;
};

// Which of a track's two sets of settings its strip shows, as a sentence to put
// after another. Empty for a track that has one, and where neither can be
// recorded with.
std::string stripSettingsText (const Track& track);

// The tooltip of a strip control by its id, "track.3.mute", "bus.0.fader.value" or
// "master.tape.expand"; a readout says what its control says. Empty for a control
// that has none.
std::string tooltipText (std::string_view id, const Session& session, const StripServices& services,
                         const TooltipView& view);

// Shows the tooltip of the control the pointer rests on once kTooltipDelay has
// passed, and hides it when the pointer leaves the control, while anything covers
// the console, and, until the pointer moves to another control, when a button goes
// down, the wheel turns or its show time runs out.
class TooltipHover
{
public:
    using Clock = std::chrono::steady_clock;

    struct Input
    {
        std::string_view control; // the control under the pointer; empty over none
        float x = 0.0f, y = 0.0f; // the pointer, design pixels from the view's top-left
        bool pressed = false;     // a button is down, or went down since the last frame
        bool scrolled = false;
        bool covered = false;     // an editor, a menu or a dim is over the console
    };

    // One frame. textFor (control) is read once the delay has passed; show (text, x, y)
    // runs whenever what shows changes, with an empty text to hide it.
    template <typename TextFor, typename Show>
    void update (const Input& in, Clock::time_point now, TextFor&& textFor, Show&& show)
    {
        if (in.covered || in.control.empty())
        {
            forget (show);
            return;
        }
        if (in.control != hovered)
        {
            hide (show);
            hovered.assign (in.control.data(), in.control.size());
            since = now;
            dismissed = false;
        }
        if (in.pressed || in.scrolled || expired (now))
        {
            dismissed = true;
            hide (show);
            return;
        }
        if (dismissed || ! shownText.empty() || now - since < kTooltipDelay) return;
        auto text = textFor (std::string_view (hovered));
        if (text.empty())
        {
            dismissed = true;
            return;
        }
        shownText = std::move (text);
        shownAt = now;
        show (shownText, in.x, in.y);
    }

    // The next frame changes what shows: the pointer has rested long enough and
    // nothing shows yet, or what shows has been up its time.
    bool due (Clock::time_point now) const noexcept
    {
        return expired (now)
            || (! hovered.empty() && ! dismissed && shownText.empty() && now - since >= kTooltipDelay);
    }

    // Hides what shows and drops the hover, as when the console's window goes.
    template <typename Show>
    void forget (Show&& show)
    {
        hovered.clear();
        dismissed = false;
        hide (show);
    }

    const std::string& shown() const noexcept { return shownText; }

private:
    bool expired (Clock::time_point now) const noexcept
    {
        return ! shownText.empty() && now - shownAt >= tooltipShowTime (shownText.size());
    }

    template <typename Show>
    void hide (Show& show)
    {
        if (shownText.empty()) return;
        shownText.clear();
        show (shownText, 0.0f, 0.0f);
    }

    std::string hovered, shownText;
    Clock::time_point since {}, shownAt {};
    bool dismissed = false;
};
} // namespace duskstudio::console
