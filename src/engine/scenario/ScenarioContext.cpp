#include "ScenarioContext.h"
#include "AudioRegionFixture.h"

#include "../AudioEngine.h"
#include "../device/IODeviceCallback.h"
#include "../../foundation/Fs.h"
#include "../../foundation/Json.h"
#include "../../foundation/MessageThread.h"
#include "../../session/Session.h"
#include "../../session/SessionSerializer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <system_error>
#include <utility>

namespace duskstudio::scenario
{
namespace
{
using SessionFile = decltype (std::declval<const Session&>().getSessionDirectory());
} // namespace

void applySessionDirectory (Session& session, const std::filesystem::path& dir)
{
    session.setSessionDirectory (SessionFile (dir.u8string().c_str()));
}

std::filesystem::path currentSessionDirectory (const Session& session)
{
    return std::filesystem::u8path (
        session.getSessionDirectory().getFullPathName().toStdString());
}

std::optional<AudioRegion> loadMonoFixtureRegion (ScenarioContext& ctx,
                                                  const std::filesystem::path& audio,
                                                  std::int64_t frames)
{
    using dusk::json::Json;
    const Json region { { "file", audio.u8string() }, { "length", frames }, { "num_channels", 1 } };
    const Json track { { "regions", Json::array ({ region }) } };
    const Json fixture { { "tracks", Json::array ({ track }) } };
    const auto path = ctx.tempDir() / "audio-region.json";
    if (! ctx.expect (dusk::fs::writeStringToFile (path, fixture.dump()), "could not write the audio region fixture"))
        return std::nullopt;

    auto session = std::make_unique<Session>();
    auto& regions = session->track (0).regions;
    if (! ctx.expect (SessionSerializer::load (*session, path) && regions.size() == 1
                      && regions.front().lengthInSamples == frames && regions.front().filePath() == audio,
                      "could not load the audio region fixture")) return std::nullopt;
    return std::move (regions.front());
}

bool linkFolder (std::filesystem::path target, std::filesystem::path link)
{
   #if defined (_WIN32)
    const auto command = L"mklink /J \"" + link.make_preferred().native() + L"\" \""
                       + target.make_preferred().native() + L"\" >nul";
    return _wsystem (command.c_str()) == 0;
   #else
    std::error_code error;
    std::filesystem::create_directory_symlink (target, link, error);
    return ! error;
   #endif
}

ScenarioContext::ScenarioContext (Session& s, AudioEngine& e,
                                  std::function<void (ScenarioResult)> onComplete)
    : sessionRef (s), engineRef (e), onCompleteFn (std::move (onComplete)),
      aliveToken (std::make_shared<char>())
{}

ScenarioContext::~ScenarioContext()
{
    if (! completed) pendingCleanups = std::move (cleanups);
    while (! pendingCleanups.empty())
    {
        auto next = std::move (pendingCleanups.back());
        pendingCleanups.pop_back();
        if (next.run) next.run();
    }
    // A take the case committed can still be waiting to be written into the
    // scratch folder.
    engineRef.flushMidiRecoveryFiles();
    if (! scratchDir.empty())
    {
        std::error_code error;
        std::filesystem::remove_all (scratchDir, error);
    }
}

void ScenarioContext::ensureBuffers()
{
    if (! inputs.empty()) return;

    inputs.assign ((std::size_t) kNumInputs, std::vector<float> ((std::size_t) kBlockSize, 0.0f));
    outputs.assign ((std::size_t) kNumOutputs, std::vector<float> ((std::size_t) kBlockSize, 0.0f));

    inputPtrs.resize ((std::size_t) kNumInputs);
    for (int c = 0; c < kNumInputs; ++c)
        inputPtrs[(std::size_t) c] = inputs[(std::size_t) c].data();

    outputPtrs.resize ((std::size_t) kNumOutputs);
    for (int c = 0; c < kNumOutputs; ++c)
        outputPtrs[(std::size_t) c] = outputs[(std::size_t) c].data();
}

float ScenarioContext::pump (int numBlocks)
{
    ensureBuffers();

    device::CallbackContext callbackContext {};
    float peak = 0.0f;

    for (int b = 0; b < numBlocks; ++b)
    {
        for (auto& channel : outputs)
            std::fill (channel.begin(), channel.end(), 0.0f);

        engineRef.audioDeviceIOCallback (inputPtrs.data(), kNumInputs,
                                         outputPtrs.data(), kNumOutputs,
                                         kBlockSize, callbackContext);

        for (const auto& channel : outputs)
            for (const float sample : channel)
                peak = std::max (peak, std::abs (sample));
    }

    return peak;
}

float ScenarioContext::pumpWithMidi (int inputIdx, dusk::MidiBuffer events)
{
    const auto before = engineRef.getTestMidiInjectionMisses();
    engineRef.stageTestMidiInjection (inputIdx, std::move (events));
    const float peak = pump (1);
    const auto after = engineRef.getTestMidiInjectionMisses();
    const auto staged = "the MIDI staged for input " + std::to_string (inputIdx);
    expect (after.dropped == before.dropped,
            staged + " was dropped: the injection before it was still pending");
    expect (after.unrouted == before.unrouted,
            staged + " reached no input: the MIDI input bank has "
            + std::to_string (engineRef.getMidiInputDevices().size()) + " inputs");
    return peak;
}

std::optional<std::filesystem::path> ScenarioContext::fixture (const std::string& logical) const
{
    return resolveFixture (logical);
}

const std::filesystem::path& ScenarioContext::tempDir()
{
    if (scratchDir.empty())
        scratchDir = dusk::fs::createUniqueTempDirectory ("duskstudio-scenario-");
    return scratchDir;
}

void ScenarioContext::setSessionDirectory (const std::filesystem::path& dir)
{
    std::error_code error;
    std::filesystem::create_directories (dir, error);
    scenarioSessionDir = dir;
    applySessionDirectory (sessionRef, dir);
}

void ScenarioContext::later (int ms, std::function<void()> fn)
{
    std::weak_ptr<char> guard = aliveToken;
    dusk::Timer::callAfterDelay (ms, [this, guard, fn = std::move (fn)]
    {
        if (guard.expired() || completed) return;
        fn();
    });
}

void ScenarioContext::waitUntil (std::function<bool()> pred, int timeoutMs,
                                 std::function<void()> onReady, std::string timeoutMessage)
{
    // Wall-clock deadline: a loaded host stretches every poll interval, so
    // counting polls would let a wait run well past its timeout.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds (timeoutMs);

    // The pending timer holds the poller; the poller holds itself weakly, so it
    // lives exactly as long as it has another poll to schedule.
    auto poller = std::make_shared<std::function<void()>>();
    std::weak_ptr<std::function<void()>> weakPoller = poller;

    *poller = [this, pred = std::move (pred), deadline, onReady = std::move (onReady),
               timeoutMessage = std::move (timeoutMessage), weakPoller]
    {
        if (completed) return;

        if (pred())
        {
            onReady();
            return;
        }

        if (std::chrono::steady_clock::now() >= deadline)
        {
            complete (ScenarioResult::fail (timeoutMessage));
            return;
        }

        if (auto next = weakPoller.lock())
            later (kPollMs, [next] { (*next)(); });
    };

    (*poller)();
}

void ScenarioContext::complete (ScenarioResult outcome)
{
    if (completed) return;
    completed = true;
    if (beforeCleanupsFn) beforeCleanupsFn();
    result = std::move (outcome);
    pendingCleanups = std::move (cleanups);
    cleanups.clear();
    continueCleanups();
}

void ScenarioContext::cleanup (std::function<void()> fn)
{
    Cleanup entry;
    entry.run = std::move (fn);
    cleanups.push_back (std::move (entry));
}

void ScenarioContext::cleanupOnceSettled (std::function<bool()> settled, int boundMs, std::string unsettled)
{
    Cleanup entry;
    entry.settled = std::move (settled);
    entry.boundMs = boundMs;
    entry.unsettled = std::move (unsettled);
    cleanups.push_back (std::move (entry));
}

void ScenarioContext::continueCleanups()
{
    while (! pendingCleanups.empty())
    {
        auto next = std::move (pendingCleanups.back());
        pendingCleanups.pop_back();
        if (next.run)
        {
            next.run();
            continue;
        }
        if (! next.settled || next.settled()) continue;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds (next.boundMs);
        awaitSettled (std::move (next), deadline);
        return;
    }
    if (! result.has_value()) return;
    auto outcome = std::move (*result);
    result.reset();
    if (onCompleteFn) onCompleteFn (std::move (outcome));
}

void ScenarioContext::awaitSettled (Cleanup wait, std::chrono::steady_clock::time_point deadline)
{
    std::weak_ptr<char> guard = aliveToken;
    dusk::Timer::callAfterDelay (kPollMs, [this, guard, wait, deadline]
    {
        if (guard.expired()) return;
        if (wait.settled())
        {
            continueCleanups();
            return;
        }
        if (std::chrono::steady_clock::now() < deadline)
        {
            awaitSettled (wait, deadline);
            return;
        }
        note (wait.unsettled);
        if (result.has_value() && result->status != ScenarioStatus::Fail)
            result = ScenarioResult::fail (wait.unsettled);
        continueCleanups();
    });
}

bool ScenarioContext::expect (bool condition, std::string message)
{
    if (! condition)
    {
        if (firstFailure.empty()) firstFailure = message;
        note (std::move (message));
    }
    return condition;
}

ScenarioResult ScenarioContext::verdict() const
{
    return firstFailure.empty() ? ScenarioResult::pass()
                                : ScenarioResult::fail (firstFailure);
}

void ScenarioContext::note (std::string line)
{
    log.push_back (std::move (line));
}
} // namespace duskstudio::scenario
