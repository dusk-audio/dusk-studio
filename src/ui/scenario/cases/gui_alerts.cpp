#include "../GuiScenarioSupport.h"
#include "../../Alerts.h"

#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
// What the last alert a case raised answered; empty until it does.
struct Answers
{
    std::string last;
};

void raiseConfirm (const std::shared_ptr<Answers>& answers, bool destructive)
{
    answers->last.clear();
    alerts::confirm ("Alert check", "Apply the change?", destructive ? "Delete" : "Apply",
                     [answers] { answers->last = "primary"; }, "Cancel",
                     [answers] { answers->last = "secondary"; }, destructive);
}

void raiseDecision (const std::shared_ptr<Answers>& answers)
{
    answers->last.clear();
    alerts::decision ("Unsaved changes", "Save the session first?",
                      { { "Cancel", [answers] { answers->last = "Cancel"; }, false },
                        { "Discard", [answers] { answers->last = "Discard"; }, true },
                        { "Save", [answers] { answers->last = "Save"; }, false } });
}

void raiseTextInput (const std::shared_ptr<Answers>& answers, const std::string& initial)
{
    answers->last.clear();
    alerts::textInput ("Name it", "Name:", initial,
                       [answers] (const std::string& text) { answers->last = "text:" + text; });
}

// Every alert kind raised through the JUCE-free API and answered from the keyboard and
// the pointer: Return presses the default and a decision has none, Tab moves it, Escape
// and a press outside mean the cancel button where there is one and nothing on a
// decision or a destructive confirm. The text input opens with its text selected, takes
// typing (Space included) and the clipboard, and trims what it hands back. An alert's
// placement decides whether a transport key reaches the window, and an alert raised
// over a decision leaves the decision working when it goes.
std::optional<ScenarioResult> runAlertKeys (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    auto& transport = ctx.engine().getTransport();
    if (! host.modalStackEmpty() || transport.isPlaying())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const bool loopWas = transport.isLoopEnabled();
    ctx.cleanup ([&host, &transport, loopWas]
    {
        drainModals (host);
        transport.setLoopEnabled (loopWas);
    });

    auto answers = std::make_shared<Answers>();
    auto steps = std::make_shared<std::vector<Step>>();
    // One key a step: a key's release reaches the view a frame after its press.
    const auto key = [&host, &ctx, steps] (std::string description, char text = 0)
    {
        steps->push_back ({ 200, [&host, &ctx, description, text]
        { ctx.expect (host.pressPeerKey (description, text), "the alert did not take " + description); } });
    };
    const auto raise = [&host, &ctx, steps] (std::function<void()> show, std::string what)
    {
        steps->push_back ({ 200, std::move (show) });
        steps->push_back ({ 300, [&host, &ctx, what]
        { ctx.expect (host.alertNative(), "the native view does not draw " + what); },
                            [&host] { return ! host.modalStackEmpty(); }, what + " did not open" });
    };
    const auto answered = [&host, &ctx, steps, answers] (std::string expected, std::string how)
    {
        steps->push_back ({ 300, [&host, &ctx, answers, expected, how]
        {
            ctx.expect (answers->last == expected, how + " answered '" + answers->last + "', not '" + expected + "'");
            ctx.expect (host.modalStackEmpty(), how + " left '" + host.modalText() + "' up");
        } });
    };
    const auto stillUp = [&host, &ctx, steps, answers] (std::string how)
    {
        steps->push_back ({ 300, [&host, &ctx, answers, how]
        {
            ctx.expect (answers->last.empty(), how + " answered '" + answers->last + "'");
            ctx.expect (host.modalCount() == 1 && host.alertNative(), how + " closed the alert");
        } });
    };
    const auto act = [&ctx, steps] (std::function<bool()> action, std::string what)
    {
        steps->push_back ({ 200, [&ctx, action, what] { ctx.expect (action(), what + " was not possible"); } });
    };

    raise ([answers] { raiseConfirm (answers, false); }, "a confirm");
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.confirmationText() == std::vector<std::string> { "Alert check", "Apply the change?" },
                    "the confirm reads '" + joinedLines (host.confirmationText()) + "'");
        const auto layout = host.modalLayout();
        ctx.expect (layout.size() == 7 && layout[6] == 1, "the window behind the confirm is not dimmed");
    } });
    steps->push_back ({ 0, [] {}, [&host] { return host.modalHasKeyboardFocus(); },
                        "the confirm did not take the keyboard", {}, kSettleBoundMs });
    key ("return");
    answered ("primary", "Return on a confirm");
    raise ([answers] { raiseConfirm (answers, false); }, "a confirm");
    key ("escape");
    answered ("secondary", "Escape on a confirm");
    raise ([answers] { raiseConfirm (answers, false); }, "a confirm");
    act ([&host] { return host.clickModalBackdrop(); }, "a click beside the confirm");
    answered ("secondary", "a click beside a confirm");

    raise ([answers] { raiseConfirm (answers, true); }, "a destructive confirm");
    key ("escape");
    stillUp ("Escape on a destructive confirm");
    act ([&host] { return host.clickModalBackdrop(); }, "a click beside the destructive confirm");
    stillUp ("a click beside a destructive confirm");
    act ([&host] { return host.clickModalButton ("Delete"); }, "a click on Delete");
    answered ("primary", "Delete");

    raise ([answers] { raiseDecision (answers); }, "a decision");
    key ("return");
    stillUp ("Return on a decision");
    key ("escape");
    stillUp ("Escape on a decision");
    act ([&host] { return host.clickModalBackdrop(); }, "a click beside the decision");
    stillUp ("a click beside a decision");
    steps->push_back ({ 200, [&host, &ctx]
    {
        ctx.expect (host.panelInput ("alert", "focus-out"), "the decision could not yield the keyboard");
        ctx.expect (host.pressKey ("tab"), "the window did not route Tab to the decision");
    } });
    key ("tab");
    key ("return");
    answered ("Discard", "Tab, Tab and Return on a decision");

    steps->push_back ({ 200, [answers]
    {
        answers->last.clear();
        alerts::info ("Alert check", "Nothing to do.", [answers] { answers->last = "dismissed"; });
    } });
    steps->push_back ({ 300, [&host, &ctx, &transport, loopWas]
    {
        ctx.expect (host.alertNative(), "the native view does not draw the alert");
        ctx.expect (transport.isLoopEnabled() == loopWas, "the loop changed before L");
    }, [&host] { return ! host.modalStackEmpty(); }, "the alert did not open" });
    key ("L", 'l');
    steps->push_back ({ 300, [&host, &ctx, &transport, loopWas]
    {
        ctx.expect (transport.isLoopEnabled() != loopWas, "L under an alert that forwards shortcuts did not reach the loop");
        ctx.expect (host.clickModalButton ("OK"), "the alert has no OK");
    } });
    answered ("dismissed", "OK on the alert");

    steps->push_back ({ 200, [answers]
    {
        answers->last.clear();
        alerts::info ("Alert check", "Keys stay here.", [answers] { answers->last = "dismissed"; }, DuskModalPlacement { nullptr, false });
    } });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.alertNative(), "the native view does not draw the alert"); },
                        [&host] { return ! host.modalStackEmpty(); }, "the alert did not open" });
    steps->push_back ({ 200, [&host] { host.pressPeerKey ("L", 'l'); } });
    steps->push_back ({ 300, [&ctx, &transport, loopWas]
    { ctx.expect (transport.isLoopEnabled() != loopWas, "L under an alert that withholds shortcuts reached the loop"); } });
    key ("return");
    answered ("dismissed", "Return on the alert");

    raise ([answers] { raiseTextInput (answers, "Take 1"); }, "a text input");
    steps->push_back ({ 200, [&host, &ctx]
    {
        for (const char character : std::string ("verse"))
            ctx.expect (host.pressPeerKey (std::string (1, character), character), "the field rejected a character");
        ctx.expect (host.pressPeerKey ("Space", ' '), "the field rejected Space");
        ctx.expect (host.pressPeerKey ("2", '2'), "the field rejected a character");
    } });
    key ("return");
    steps->push_back ({ 300, [&ctx, &transport]
    { ctx.expect (! transport.isPlaying(), "Space in the field started the transport"); } });
    answered ("text:verse 2", "typing over the selected text and Return");

    raise ([answers] { raiseTextInput (answers, "Take 1"); }, "a text input");
    key (commandChord ('C'));
    key ("end");
    key (commandChord ('V'));
    key ("return");
    answered ("text:Take 1Take 1", "a copy and a paste in the field");

    raise ([answers] { raiseTextInput (answers, "Take 1"); }, "a text input");
    act ([&host] { return host.focusModalTextInput(); }, "a click in the field");
    key (commandChord ('A'));
    steps->push_back ({ 200, [&host, &ctx]
    {
        for (const char character : std::string (" x "))
            ctx.expect (host.pressPeerKey (character == ' ' ? "Space" : std::string (1, character), character),
                        "the field rejected a character");
    } });
    act ([&host] { return host.clickModalButton ("OK"); }, "a click on OK");
    answered ("text:x", "OK with spaces round the text");

    raise ([answers] { raiseTextInput (answers, "Take 1"); }, "a text input");
    key ("escape");
    answered ("", "Escape in the text input");
    raise ([answers] { raiseTextInput (answers, "Take 1"); }, "a text input");
    act ([&host] { return host.clickModalBackdrop(); }, "a click beside the text input");
    answered ("", "a click beside the text input");

    raise ([answers] { raiseDecision (answers); }, "a decision");
    steps->push_back ({ 200, [answers] { alerts::info ("Alert check", "Over the decision.", [answers] { answers->last = "over"; }); } });
    steps->push_back ({ 300, [&host, &ctx]
    {
        ctx.expect (host.alertNative() && host.modalText() == "Alert check\nOver the decision.",
                    "the native view does not draw the alert over the decision");
        ctx.expect (host.clickModalButton ("OK"), "the alert over the decision has no OK");
    }, [&host] { return host.modalCount() == 2; }, "the alert over the decision did not open" });
    steps->push_back ({ 300, [&host, &ctx, answers]
    {
        ctx.expect (answers->last == "over" && host.modalCount() == 1 && host.alertNative()
                        && host.modalText() == "Unsaved changes\nSave the session first?",
                    "closing the alert did not leave the decision drawn natively");
        ctx.expect (host.clickModalButton ("Save"), "the decision has no Save");
    } });
    answered ("Save", "Save on the decision under the alert");

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar alertKeys { Scenario {
    "gui.alert_keys", { "gui", "alerts", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runAlertKeys (host, ctx); }
} };

// Info alerts raised together are each read: the next opens when the one before it is
// answered, whichever way that is, what an answer raises goes before the ones that waited,
// and one that repeats what is already up or waiting is dropped.
std::optional<ScenarioResult> runAlertsWaitTheirTurn (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty()) return ScenarioResult::skip ("requires no modal");
    ctx.cleanup ([&host] { drainModals (host); });

    auto answers = std::make_shared<Answers>();
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [answers]
    {
        alerts::info ("Alert check", "First.", [answers]
        {
            answers->last += "first ";
            alerts::info ("Alert check", "Follow-up.", [answers] { answers->last += "follow-up "; });
        });
        alerts::info ("Alert check", "Second.", [answers] { answers->last += "second "; });
        for (int i = 0; i < 3; ++i) alerts::info ("Alert check", "Third.");
    } });
    const auto answer = [&host, &ctx, steps] (std::string message, std::string how, std::function<bool()> act)
    {
        steps->push_back ({ 300, [&host, &ctx, message, how, act]
        {
            ctx.expect (host.modalCount() == 1, "\"" + message + "\" is not the only alert up");
            ctx.expect (act(), how + " on \"" + message + "\" was not possible");
        }, [&host, message] { return host.modalText() == "Alert check\n" + message && host.alertNative(); },
           "\"" + message + "\" did not come up in its turn" });
    };
    answer ("First.", "OK", [&host] { return host.clickModalButton ("OK"); });
    answer ("Follow-up.", "Return", [&host] { return host.pressPeerKey ("return"); });
    answer ("Second.", "Escape", [&host] { return host.pressPeerKey ("escape"); });
    answer ("Third.", "a click beside it", [&host] { return host.clickModalBackdrop(); });
    steps->push_back ({ 300, [&host, &ctx, answers]
    {
        ctx.expect (host.modalStackEmpty(), "a repeated alert came up: '" + host.modalText() + "'");
        ctx.expect (answers->last == "first follow-up second ", "the alerts answered '" + answers->last + "'");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar alertsWaitTheirTurn { Scenario {
    "gui.alerts_wait_their_turn", { "gui", "alerts", "messages" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runAlertsWaitTheirTurn (host, ctx); }
} };

// A confirm, a decision and a text input answered with real pointer and keyboard
// input, which reaches the native alert the way the user's does rather than straight
// into its widget: a click on a button, Escape, a click beside a decision that must
// not close it, typing with Space, and Ctrl+V pasting what another program put on the
// clipboard. Runs only with a driver sending the input, which
// DUSKSTUDIO_REAL_INPUT_DRIVER names: "x11" or "wayland".
std::optional<ScenarioResult> runAlertRealPicks (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    auto& transport = ctx.engine().getTransport();
    if (! host.modalStackEmpty() || transport.isPlaying())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");
    ctx.cleanup ([&host, size]
    {
        drainModals (host);
        if (host.fullScreen()) host.pressKey ("F11");
        host.resizeMainWindow (size[0], size[1]);
    });
    goFullScreen (host);

    static constexpr int kBoundMs = 30000;
    auto answers = std::make_shared<Answers>();
    auto steps = std::make_shared<std::vector<Step>>();
    const auto input = [&ctx, steps] (std::string kind, std::function<std::vector<int>()> where,
                                      std::string what, std::function<bool()> done)
    { pushRealInput (ctx, *steps, kind, std::move (where), what, std::move (done), kBoundMs); };
    const auto send = [steps] (std::string kind, std::string what)
    { steps->push_back ({ 300, [kind, what] { requestRealInput (kind, {}, what); } }); };
    const auto button = [&host] (std::string label) { return [&host, label] { return host.alertControlPoint (label); }; };
    const auto beside = [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { 40, bounds[3] - 40 } : std::vector<int> {};
    };
    const auto closedWith = [&host, answers] (std::string expected)
    { return [&host, answers, expected] { return host.modalStackEmpty() && answers->last == expected; }; };
    const auto raise = [&host, steps] (std::function<void()> show, std::string what)
    {
        steps->push_back ({ 200, std::move (show) });
        steps->push_back ({ 0, [] {}, [&host] { return host.alertNative(); }, "the native view did not draw " + what,
                            {}, kBoundMs });
    };

    steps->push_back ({ 0, [] {}, [&host] { return goFullScreen (host); }, "the window did not go full screen", {}, kBoundMs });
    // Under native Wayland the shell window never sees the pointer over the console's
    // child, which fills the middle of the window, so the driver lines up on the
    // transport row.
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);

    raise ([answers] { raiseConfirm (answers, false); }, "the confirm");
    input ("click", button ("Apply"), "press Apply", closedWith ("primary"));
    raise ([answers] { raiseConfirm (answers, false); }, "the confirm");
    input ("key", {}, "Escape", closedWith ("secondary"));

    raise ([answers] { raiseDecision (answers); }, "the decision");
    input ("click", beside, "press beside the decision", [&host, answers]
    { return answers->last.empty() && host.alertNative(); });
    input ("key", {}, "Return", [&host, answers] { return answers->last.empty() && host.alertNative(); });
    input ("click", button ("Save"), "press Save", closedWith ("Save"));

    raise ([answers] { raiseTextInput (answers, "Take 1"); }, "the text input");
    input ("type", {}, "verse", [] { return true; });
    send ("key", "space");
    send ("clip", "chorus");
    send ("key", "ctrl+v");
    input ("key", {}, "Return", closedWith ("text:verse chorus"));
    steps->push_back ({ 300, [&ctx, &transport]
    { ctx.expect (! transport.isPlaying(), "Space in the field started the transport"); } });

    raise ([answers] { raiseTextInput (answers, "Take 1"); }, "the text input");
    input ("click", button ("##field"), "press in the field", [&host] { return host.alertNative(); });
    input ("key", {}, "Escape", closedWith (""));
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar alertRealPicks { Scenario {
    "gui.alert_real_picks", { "gui", "alerts", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runAlertRealPicks (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
