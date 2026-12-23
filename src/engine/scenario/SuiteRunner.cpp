#include "SuiteRunner.h"

#include "ScenarioContext.h"
#include "ScenarioWorld.h"
#include "../../foundation/MessageThread.h"

#if defined (_WIN32)
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <utility>

namespace duskstudio::scenario
{
namespace
{
long long nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds> (
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::vector<std::string> splitTerms (const std::string& text)
{
    std::vector<std::string> terms;
    std::size_t start = 0;
    while (start <= text.size())
    {
        const auto end = text.find (',', start);
        auto piece = text.substr (start, end == std::string::npos ? std::string::npos
                                                                  : end - start);
        const auto first = piece.find_first_not_of (" \t");
        if (first != std::string::npos)
        {
            const auto last = piece.find_last_not_of (" \t");
            terms.push_back (piece.substr (first, last - first + 1));
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return terms;
}

bool hasTag (const Scenario& scenario, const std::string& tag)
{
    return std::find (scenario.tags.begin(), scenario.tags.end(), tag) != scenario.tags.end();
}

constexpr const char* kLaunchSweep = "launch";

std::string joinTags (const std::vector<std::string>& tags)
{
    std::string joined;
    for (const auto& tag : tags)
    {
        if (! joined.empty()) joined += ",";
        joined += tag;
    }
    return joined;
}
} // namespace

std::function<void (int)>& guiSuiteExit()
{
    static std::function<void (int)> exitFn;
    return exitFn;
}

SuiteRunner::SuiteRunner (std::string selector, std::function<void (int)> onFinished)
    : selectorText (std::move (selector)), onFinishedFn (std::move (onFinished)),
      aliveToken (std::make_shared<char>())
{}

SuiteRunner::SuiteRunner (std::string selector, GuiHost& host,
                          Session& session, AudioEngine& engine,
                          std::function<void (int)> onFinished)
    : selectorText (std::move (selector)), onFinishedFn (std::move (onFinished)),
      guiHost (&host), liveSession (&session), liveEngine (&engine),
      aliveToken (std::make_shared<char>())
{}

SuiteRunner::~SuiteRunner() = default;

void SuiteRunner::start()
{
    if (selectorText == "list")
    {
        for (const auto& scenario : allScenarios())
        {
            const auto tags = joinTags (scenario.tags);
            if (tags.empty())
                std::fprintf (stdout, "%s\n", scenario.name.c_str());
            else
                std::fprintf (stdout, "%s [%s]\n", scenario.name.c_str(), tags.c_str());
        }
        std::fflush (stdout);
        if (onFinishedFn) onFinishedFn (0);
        return;
    }

    if (! select())
    {
        if (onFinishedFn) onFinishedFn (2);
        return;
    }

    if (guiHost == nullptr)
    {
        world = std::make_unique<ScenarioWorld>();
        runNext();
        return;
    }

    awaitWindowStill (guiMainWindowBounds (*guiHost), 0, kWindowPolls);
}

void SuiteRunner::awaitWindowStill (std::vector<int> bounds, int stillPolls, int pollsLeft)
{
    if (stillPolls >= kWindowStillPolls || pollsLeft <= 0)
    {
        guiRememberLaunchWindow (*guiHost);
        // The window is judged against launch state, so prove it is at launch state
        // before anything has had a chance to move it.
        sweepWindow (kLaunchSweep, [this] { runNext(); });
        return;
    }
    std::weak_ptr<char> guard = aliveToken;
    dusk::Timer::callAfterDelay (kWindowPollMs, [this, guard, held = std::move (bounds), stillPolls, pollsLeft]() mutable
    {
        if (guard.expired()) return;
        auto seen = guiMainWindowBounds (*guiHost);
        const bool still = seen == held;
        awaitWindowStill (std::move (seen), still ? stillPolls + 1 : 0, pollsLeft - 1);
    });
}

bool SuiteRunner::select()
{
    const auto& scenarios = allScenarios();
    const bool guiMode = guiHost != nullptr;

    std::string terms = selectorText;
    if (guiMode)
    {
        if (selectorText == "gui") terms = "all";
        else if (selectorText.rfind ("gui:", 0) == 0) terms = selectorText.substr (4);
        else
        {
            std::fprintf (stderr, "not a gui selector: %s\n", selectorText.c_str());
            std::fflush (stderr);
            return false;
        }
        if (terms.empty()) terms = "all";
    }

    for (const auto& term : splitTerms (terms))
    {
        if (term == "all")
        {
            // Helpers exist to set something up for another leg of the suite, so
            // they are not part of a verdict. Naming one, or its tag, still runs
            // it. A GUI scenario is likewise only ever picked up by the runner
            // that can actually drive it.
            for (const auto& scenario : scenarios)
                if (! hasTag (scenario, "helper")
                    && (((scenario.needs & Needs::Gui) != 0) == guiMode))
                    selected.push_back (&scenario);
            continue;
        }

        if (term.rfind ("tag:", 0) == 0)
        {
            const auto tag = term.substr (4);
            for (const auto& scenario : scenarios)
                if (hasTag (scenario, tag))
                    selected.push_back (&scenario);
            continue;
        }

        const auto match = std::find_if (scenarios.begin(), scenarios.end(),
                                         [&term] (const Scenario& s) { return s.name == term; });
        if (match == scenarios.end())
        {
            std::fprintf (stderr, "unknown scenario: %s\n", term.c_str());
            std::fflush (stderr);
            selected.clear();
            return false;
        }
        selected.push_back (&*match);
    }

    // A term list may name the same scenario twice (directly and through a tag).
    std::vector<const Scenario*> unique;
    for (const auto* scenario : selected)
        if (std::find (unique.begin(), unique.end(), scenario) == unique.end())
            unique.push_back (scenario);
    selected.swap (unique);

    return true;
}

void SuiteRunner::runNext()
{
    if (index >= selected.size())
    {
        finishSuite();
        return;
    }

    const auto& scenario = *selected[index];

    // Named before anything runs and flushed, so a crash inside the scenario
    // still says which one it was.
    std::fprintf (stderr, "[RUN] %s\n", scenario.name.c_str());
    std::fflush (stderr);

    const bool guiMode = guiHost != nullptr;
    const bool needsGui = (scenario.needs & Needs::Gui) != 0;

    if (needsGui != guiMode)
    {
        skipCurrent (needsGui ? "needs gui" : "needs the headless runner");
        return;
    }

    if (guiMode ? ! scenario.runGui : ! scenario.run)
    {
        skipCurrent (guiMode ? "no gui entry point" : "no headless entry point");
        return;
    }

    for (const auto& logical : scenario.fixtures)
    {
        if (! resolveFixture (logical).has_value())
        {
            skipCurrent ("missing fixture: " + logical);
            return;
        }
    }

    beginCurrent();
}

void SuiteRunner::beginCurrent()
{
    const auto& scenario = *selected[index];

    scenarioStartMs = nowMs();
    ++generation;

    if (guiHost != nullptr)
    {
        // The window owns the session directory a GUI run acts on, so unlike the
        // headless path this does not repoint it at scratch space.
        context = std::make_unique<ScenarioContext> (
            *liveSession, *liveEngine,
            [this] (ScenarioResult result) { finishCurrent (std::move (result)); });
        // An autosave tick copies whatever units a case has loaded into the
        // session. Landing one on every case, at its worst moment, makes a
        // cleanup that unloads without putting the session back show in this
        // case's sweep rather than in a later case that reopens the session.
        context->beforeCleanups ([this] { guiPublishAsAutosave (*guiHost); });
    }
    else
    {
        context = std::make_unique<ScenarioContext> (
            world->session(), world->engine(),
            [this] (ScenarioResult result) { finishCurrent (std::move (result)); });

        // A scratch session of its own for every scenario: plugin file state,
        // saved sessions and recorded audio all key off this directory, and it
        // goes away with the context.
        context->setSessionDirectory (context->tempDir() / "session");
    }

    const unsigned armed = generation;
    const int timeoutMs = scenario.timeoutMs > 0 ? scenario.timeoutMs : 30000;
    std::weak_ptr<char> guard = aliveToken;
    dusk::Timer::callAfterDelay (timeoutMs, [this, guard, armed, timeoutMs]
    {
        if (guard.expired() || armed != generation || context == nullptr) return;
        context->complete (ScenarioResult::fail ("timed out after " + std::to_string (timeoutMs) + " ms"));
    });

    auto immediate = guiHost != nullptr ? scenario.runGui (*guiHost, *context)
                                        : scenario.run (*context);
    if (immediate)
        context->complete (std::move (*immediate));
}

void SuiteRunner::finishCurrent (ScenarioResult result)
{
    const auto& scenario = *selected[index];
    const auto elapsed = nowMs() - scenarioStartMs;

    report (scenario, result, elapsed);
    passAwaitingSweep = result.status == ScenarioStatus::Pass;
    auto name = scenario.name;

    // Off the completing scenario's stack: run() may have completed inline, and
    // recursing into the next scenario from inside it would grow the stack by
    // the length of the suite.
    ++generation;
    ++index;
    std::weak_ptr<char> guard = aliveToken;
    dusk::callAsync ([this, guard, name = std::move (name)]
    {
        if (guard.expired()) return;
        context.reset();
        if (world != nullptr)
            failPassOnDirt (name, world->reset());
        if (guiHost == nullptr)
        {
            runNext();
            return;
        }

        // A cleanup that cleared the undo history left a change callback on the
        // queue, and the views it wakes would otherwise land mid-sweep.
        dusk::callAsync ([this, guard, name]
        {
            if (guard.expired()) return;
            sweepWindow (name, [this] { runNext(); });
        });
    });
}

void SuiteRunner::failPassOnDirt (const std::string& attribution, const std::vector<std::string>& dirty)
{
    for (const auto& line : dirty)
        std::fprintf (stdout, "[DIRTY] %s: %s\n", attribution.c_str(), line.c_str());
    if (! dirty.empty() && passAwaitingSweep)
    {
        std::fprintf (stdout, "[FAIL] %s: left the engine dirty: %s\n",
                      attribution.c_str(), dirty.front().c_str());
        --summary.pass;
        ++summary.fail;
    }
    passAwaitingSweep = false;
    std::fflush (stdout);
}

void SuiteRunner::sweepWindow (std::string attribution, std::function<void()> next)
{
    if (guiHost == nullptr)
    {
        next();
        return;
    }

    const auto dirty = guiLaunchStateDiff (*guiHost);
    for (const auto& line : dirty)
        std::fprintf (stdout, "[DIRTY] %s: %s\n", attribution.c_str(), line.c_str());

    // A scenario that already failed or skipped keeps its verdict - the dirt is
    // a symptom of the same break, not a second one. A window that is dirty
    // before anything ran has nothing to blame it on, and every later verdict
    // would be measured against the wrong baseline, so that fails outright.
    const bool launch = attribution == kLaunchSweep;
    if (! dirty.empty() && (passAwaitingSweep || launch))
    {
        std::fprintf (stdout, "[FAIL] %s: left the window dirty: %s\n",
                      attribution.c_str(), dirty.front().c_str());
        if (! launch) --summary.pass;
        ++summary.fail;
    }
    passAwaitingSweep = false;
    std::fflush (stdout);

    guiResetForScenario (*guiHost);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds (kPanelCloseMs);
    std::weak_ptr<char> guard = aliveToken;
    dusk::callAsync ([this, guard, deadline, pendingAttribution = std::move (attribution),
                      continuation = std::move (next)]() mutable
    {
        if (guard.expired()) return;
        awaitPanelsClosed (deadline, std::move (pendingAttribution), std::move (continuation));
    });
}

void SuiteRunner::awaitPanelsClosed (std::chrono::steady_clock::time_point deadline,
                                     std::string attribution, std::function<void()> next)
{
    // A closing panel keeps its dim over the window until its pump ticks finish
    // the teardown, and swallows the next case's first click into it. So does a
    // press on a dim for a moment after it, which the console takes for the same
    // press.
    const auto closing = guiNativePanelsClosing (*guiHost);
    const auto* pendingDim = guiPendingDim (*guiHost);
    const bool settling = ! closing.empty() || pendingDim != nullptr;
    if (! settling || std::chrono::steady_clock::now() >= deadline)
    {
        for (const auto& tag : closing)
            std::fprintf (stdout, "[DIRTY] %s: the %s panel was still closing after %d ms\n",
                          attribution.c_str(), tag.c_str(), kPanelCloseMs);
        if (pendingDim != nullptr)
            std::fprintf (stdout, "[DIRTY] %s: the %s was still active after %d ms\n",
                          attribution.c_str(), pendingDim, kPanelCloseMs);
        std::fflush (stdout);
        awaitPanelsDrawn (std::chrono::steady_clock::now() + std::chrono::milliseconds (kPanelDrawMs),
                          std::move (attribution), std::move (next));
        return;
    }
    std::weak_ptr<char> guard = aliveToken;
    dusk::Timer::callAfterDelay (kPanelClosePollMs,
                                 [this, guard, deadline, pendingAttribution = std::move (attribution),
                                  continuation = std::move (next)]() mutable
    {
        if (guard.expired()) return;
        awaitPanelsClosed (deadline, std::move (pendingAttribution), std::move (continuation));
    });
}

// A cleanup that put the stage back has moved the console's controls, and until the
// console draws again the next case would look them up where they were.
void SuiteRunner::awaitPanelsDrawn (std::chrono::steady_clock::time_point deadline,
                                    std::string attribution, std::function<void()> next)
{
    const auto behind = guiNativePanelsBehind (*guiHost);
    if (behind.empty() || std::chrono::steady_clock::now() >= deadline)
    {
        for (const auto& tag : behind)
            std::fprintf (stdout, "[DIRTY] %s: the %s panel had not drawn what it shows after %d ms\n",
                          attribution.c_str(), tag.c_str(), kPanelDrawMs);
        std::fflush (stdout);
        next();
        return;
    }
    std::weak_ptr<char> guard = aliveToken;
    dusk::Timer::callAfterDelay (kPanelClosePollMs,
                                 [this, guard, deadline, pendingAttribution = std::move (attribution),
                                  continuation = std::move (next)]() mutable
    {
        if (guard.expired()) return;
        awaitPanelsDrawn (deadline, std::move (pendingAttribution), std::move (continuation));
    });
}

void SuiteRunner::skipCurrent (std::string reason)
{
    const auto& scenario = *selected[index];
    std::fprintf (stdout, "[SKIP] %s: %s\n", scenario.name.c_str(), reason.c_str());
    std::fflush (stdout);
    ++summary.skip;

    ++index;
    std::weak_ptr<char> guard = aliveToken;
    dusk::callAsync ([this, guard]
    {
        if (guard.expired()) return;
        runNext();
    });
}

void SuiteRunner::report (const Scenario& scenario, const ScenarioResult& result,
                          long long elapsedMs)
{
    switch (result.status)
    {
        case ScenarioStatus::Pass:
            std::fprintf (stdout, "[PASS] %s (%lld ms)\n", scenario.name.c_str(), elapsedMs);
            ++summary.pass;
            break;

        case ScenarioStatus::Fail:
            std::fprintf (stdout, "[FAIL] %s: %s (%lld ms)\n", scenario.name.c_str(),
                          result.message.c_str(), elapsedMs);
            if (context != nullptr)
                for (const auto& line : context->notes())
                    std::fprintf (stdout, "       %s\n", line.c_str());
            ++summary.fail;
            break;

        case ScenarioStatus::Skip:
            std::fprintf (stdout, "[SKIP] %s: %s\n", scenario.name.c_str(),
                          result.message.c_str());
            ++summary.skip;
            break;
    }
    std::fflush (stdout);
}

void SuiteRunner::finishSuite()
{
   #if defined (_WIN32)
    LARGE_INTEGER frequency {}, footerStart {}, footerEnd {};
    const bool frequencyOk = ::QueryPerformanceFrequency (&frequency) != FALSE;
    const bool startOk = ::QueryPerformanceCounter (&footerStart) != FALSE;
   #endif
    const int footerWrite = std::fprintf (stdout, "=== scenarios: %d pass, %d fail, %d skip ===\n",
                                         summary.pass, summary.fail, summary.skip);
    const int footerFlush = std::fflush (stdout);
   #if defined (_WIN32)
    const bool endOk = ::QueryPerformanceCounter (&footerEnd) != FALSE;
    if (guiHost != nullptr)
    {
        // Redirected readers can observe this footer after the window has closed.
        std::fprintf (stderr,
                      "[SCENARIO_END_QPC] freq=%lld start=%lld end=%lld pid=%lu frequency_ok=%d start_ok=%d end_ok=%d write=%d flush=%d\n",
                      static_cast<long long> (frequency.QuadPart),
                      static_cast<long long> (footerStart.QuadPart),
                      static_cast<long long> (footerEnd.QuadPart),
                      static_cast<unsigned long> (::GetCurrentProcessId()),
                      static_cast<int> (frequencyOk), static_cast<int> (startOk),
                      static_cast<int> (endOk), footerWrite, footerFlush);
        std::fflush (stderr);
    }
   #else
    (void) footerWrite;
    (void) footerFlush;
   #endif

    int exitCode = summary.fail == 0 ? 0 : 1;
    if (summary.pass == 0 && summary.fail == 0)
    {
        std::fprintf (stderr, "no scenario passed or failed, so nothing was verified\n");
        std::fflush (stderr);
        exitCode = 3;
    }
    if (onFinishedFn) onFinishedFn (exitCode);
}
} // namespace duskstudio::scenario
