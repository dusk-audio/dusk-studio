#include "../GuiScenarioSupport.h"
#include "../../console/ShellServices.h"
#include "../../../engine/audiofile/FileWriter.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "../../imgui/DuskPanelWindow.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#if defined (__linux__)
 #include <unistd.h>
#endif

// The native console's rendering cost: the bench scripts/regress/console-budget.sh
// runs and holds to tools/console-budget.tsv. Every track plays a tone whose level
// keeps moving, so the meters move the console's stamp as music would, and the
// console draws on demand as it does outside a scenario run. Each state prints one
// CONSOLE-BENCH line: the frames drawn, and the CPU each thread of the process
// spent, in percent of one core.
namespace duskstudio::scenario::gui
{
namespace
{
constexpr int kSettleMs = 2500;
constexpr int kWindowMs = 6000;
constexpr int kDragGapMs = 16;
constexpr int kFullWidth = 5120;
constexpr int kBankWidth = 1920;
constexpr int kHeight = 1200;
constexpr double kToneSeconds = 40.0;
constexpr double kMovedFps = 2.0;
constexpr float kFaderMovementDb = 0.5f;

using Clock = std::chrono::steady_clock;

struct ThreadCpu
{
    std::string name;
    std::uint64_t ns = 0;
};

// Each thread's time on a CPU so far, by thread id, from the scheduler's own count
// where the kernel keeps one and from the clock-tick count where it does not.
std::map<long, ThreadCpu> threadCpu()
{
    std::map<long, ThreadCpu> threads;
   #if defined (__linux__)
    const long self = static_cast<long> (::getpid());
    static const long ticks = std::max (1L, ::sysconf (_SC_CLK_TCK));
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator ("/proc/self/task", error))
    {
        const auto task = entry.path();
        long tid = 0;
        try { tid = std::stol (task.filename().string()); } catch (...) { continue; }
        ThreadCpu thread;
        std::ifstream comm (task / "comm");
        if (! std::getline (comm, thread.name)) continue;
        if (tid == self) thread.name = "[main]";
        std::ifstream sched (task / "schedstat");
        unsigned long long ran = 0;
        if (sched >> ran)
            thread.ns = ran;
        else
        {
            std::ifstream statFile (task / "stat");
            std::string stat;
            if (! std::getline (statFile, stat)) continue;
            const auto close = stat.rfind (')');
            if (close == std::string::npos) continue;
            std::istringstream fields (stat.substr (close + 2));
            std::string field;
            unsigned long long user = 0, system = 0;
            for (int i = 3; i <= 15 && fields >> field; ++i)
            {
                if (i == 14) user = std::stoull (field);
                if (i == 15) system = std::stoull (field);
            }
            thread.ns = (user + system) * 1000000000ull / static_cast<unsigned long long> (ticks);
        }
        threads[tid] = thread;
    }
   #endif
    return threads;
}

// "llvmpipe-3" counts under "llvmpipe-*", as idle-wakeups.sh groups them.
std::string groupOf (const std::string& name)
{
    auto end = name.size();
    while (end > 0 && name[end - 1] >= '0' && name[end - 1] <= '9') --end;
    if (end == name.size() || end == 0) return name;
    return name.substr (0, end) + "*";
}

struct Sample
{
    Clock::time_point at {};
    std::map<long, ThreadCpu> threads;
    std::uint64_t frames = 0;
    std::chrono::nanoseconds frameCpu {}, viewCpu {};
};

Sample sample (const GuiHost& host)
{
    Sample s;
    s.frames = host.panelFrames ("console").value_or (0);
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (const auto* window = imgui::DuskPanelWindow::openForScenario ("console"))
    {
        const auto cpu = window->frameCpuForScenario();
        s.frameCpu = cpu.frames;
        s.viewCpu = cpu.views;
    }
   #endif
    s.threads = threadCpu();
    s.at = Clock::now();
    return s;
}

std::string percent (double value)
{
    char text[32];
    std::snprintf (text, sizeof text, "%.2f", value);
    return text;
}

// One CONSOLE-BENCH line. frame_ms is the message thread's CPU time in each of the
// console's frames, the view's draw and the GL calls that render it, and view_ms the
// draw alone; frames_cpu is that thread's share spent in frames. render is the
// message thread with Mesa's llvmpipe threads, which rasterise where there is no
// GPU, and process is every thread. A state that draws no more than the safety
// frame was not moved by its meters or its input, and measured nothing.
void report (ScenarioContext& ctx, const std::string& state, int strips, const std::vector<int>& size,
             const Sample& from, const Sample& to)
{
    const double seconds = std::chrono::duration<double> (to.at - from.at).count();
    if (! ctx.expect (seconds > 0.0, state + ": the measurement window had no length")) return;
    std::map<std::string, double> groups;
    for (const auto& [tid, thread] : to.threads)
    {
        const auto before = from.threads.find (tid);
        const auto ran = before != from.threads.end() && thread.ns >= before->second.ns ? thread.ns - before->second.ns
                                                                                       : thread.ns;
        groups[groupOf (thread.name)] += static_cast<double> (ran) / 1.0e9 / seconds * 100.0;
    }
    double process = 0.0;
    for (const auto& [name, share] : groups) process += share;
    const double main = groups["[main]"];
    const double llvmpipe = groups.count ("llvmpipe-*") != 0 ? groups["llvmpipe-*"] : 0.0;
    const auto frames = to.frames >= from.frames ? to.frames - from.frames : 0;
    const double fps = static_cast<double> (frames) / seconds;
    const double drawn = std::chrono::duration<double> (to.frameCpu - from.frameCpu).count();
    const double built = std::chrono::duration<double> (to.viewCpu - from.viewCpu).count();
    const double frameMs = frames > 0 ? drawn * 1000.0 / static_cast<double> (frames) : 0.0;
    const double viewMs = frames > 0 ? built * 1000.0 / static_cast<double> (frames) : 0.0;

    std::vector<std::pair<std::string, double>> sorted (groups.begin(), groups.end());
    std::sort (sorted.begin(), sorted.end(), [] (const auto& a, const auto& b) { return a.second > b.second; });
    std::string threads;
    for (const auto& [name, share] : sorted)
    {
        if (share < 0.005) continue;
        auto shown = name;
        std::replace (shown.begin(), shown.end(), ' ', '_');
        threads += (threads.empty() ? "" : ",") + shown + ":" + percent (share);
    }
    const auto line = "CONSOLE-BENCH state=" + state + " strips=" + std::to_string (strips)
                    + " size=" + (size.size() >= 2 ? std::to_string (size[0]) + "x" + std::to_string (size[1]) : "?")
                    + " seconds=" + percent (seconds) + " frames=" + std::to_string (frames) + " fps=" + percent (fps)
                    + " frame_ms=" + percent (frameMs) + " view_ms=" + percent (viewMs)
                    + " frames_cpu=" + percent (drawn / seconds * 100.0)
                    + " main=" + percent (main) + " llvmpipe=" + percent (llvmpipe)
                    + " render=" + percent (main + llvmpipe) + " process=" + percent (process)
                    + " threads=" + threads;
    std::fprintf (stdout, "%s\n", line.c_str());
    std::fflush (stdout);
    ctx.note (line);
    ctx.expect (fps >= kMovedFps, state + ": the console drew " + percent (fps) + " frames a second, under "
                                      + percent (kMovedFps) + ", so the meters or the input did not move it");
}

// A tone whose level sweeps 30 dB up and down, more than once a second, so a
// meter's bar keeps crossing pixels as it would on programme material.
bool writeMovingTone (ScenarioContext& ctx, double rate, std::int64_t frames, const std::filesystem::path& path)
{
    std::vector<float> samples ((size_t) frames);
    for (std::int64_t i = 0; i < frames; ++i)
    {
        const double t = static_cast<double> (i) / rate;
        const double db = -18.0 + 15.0 * std::sin (6.283185307179586 * 1.3 * t);
        samples[(size_t) i] = static_cast<float> (std::pow (10.0, db / 20.0) * std::sin (6.283185307179586 * 220.0 * t));
    }
    dusk::audio::WriteSpec spec;
    spec.sampleRate = rate;
    spec.numChannels = 1;
    spec.bitsPerSample = 32;
    auto writer = dusk::audio::FileWriter::create (path, spec);
    const float* channels[] = { samples.data() };
    return ctx.expect (writer != nullptr && writer->write (channels, 1, frames) && writer->flush(),
                       "could not write the bench tone");
}

// The window takes `width`, the console shows and draws, and the page count says
// whether every strip or one bank is up.
void pushLayout (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, int width, int pages,
                 const std::string& what)
{
    steps.push_back ({ 0, [&host, &ctx, width, what]
    {
        ctx.expect (host.resizeMainWindow (width, kHeight),
                    "the main window did not take " + std::to_string (width) + " x " + std::to_string (kHeight)
                        + " for " + what);
    } });
    steps.push_back ({ 0, [] {}, [&host, pages]
    {
        return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0
            && host.consolePageCount() == pages && host.consoleBank() == 0;
    }, "the native console never showed " + what });
}

void pushMeasured (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& state,
                   int strips)
{
    auto from = std::make_shared<Sample>();
    steps.push_back ({ kSettleMs, [&host, from] { *from = sample (host); } });
    steps.push_back ({ kWindowMs, [&host, &ctx, from, state, strips]
    {
        report (ctx, state, strips, host.mainWindowSize(), *from, sample (host));
    } });
}

struct Drag
{
    Clock::time_point start {}, lastMove {};
    Sample from;
    float initialDb = 0.0f;
    bool held = false, moved = false;
};

std::optional<ScenarioResult> runConsoleBench (GuiHost& host, ScenarioContext& ctx)
{
   #if ! (DUSKSTUDIO_HAS_NATIVE_UI && defined (__linux__))
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("reads /proc for the native console's threads, so Linux with the native UI only");
   #else
    if (! console::nativeConsoleRequested())
        return ScenarioResult::skip ("runs with DUSKSTUDIO_NATIVE_CONSOLE=1");
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a stopped transport and no modal");
    const double rate = engine.getCurrentSampleRate();
    if (rate <= 0.0) return ScenarioResult::skip ("requires an open audio device");

    keepStage (host, ctx);
    std::vector<std::vector<AudioRegion>> originalRegions;
    for (int t = 0; t < Session::kNumTracks; ++t)
        originalRegions.push_back (session.track (t).regions);
    ctx.cleanup ([&host, &engine, &session, originalRegions, playhead = engine.getTransport().getPlayhead(),
                  size = host.mainWindowSize()]
    {
        engine.stop();
        for (int t = 0; t < Session::kNumTracks; ++t)
            session.track (t).regions = originalRegions[(size_t) t];
        engine.getPlaybackEngine().preparePlayback();
        engine.getTransport().setPlayhead (playhead);
        host.panelFramesOnDemand (false, true);
        if (size.size() >= 2) host.resizeMainWindow (size[0], size[1]);
    });
    ctx.cleanup (host.preserveKeyboardFocus());

    const auto frames = static_cast<std::int64_t> (rate * kToneSeconds);
    const auto tone = ctx.tempDir() / "console-bench-tone.wav";
    if (! writeMovingTone (ctx, rate, frames, tone)) return ctx.verdict();
    const auto fixture = loadMonoFixtureRegion (ctx, tone, frames);
    if (! fixture) return ctx.verdict();
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& track = session.track (t);
        for (auto* flag : { &track.recordArmed, &track.inputMonitor, &track.strip.mute, &track.strip.solo })
        {
            ctx.keep (*flag);
            flag->store (false);
        }
        ctx.keep (track.mode);
        ctx.keep (track.automationMode);
        ctx.keep (track.strip.faderDb);
        track.mode.store ((int) Track::Mode::Mono);
        track.automationMode.store ((int) AutomationMode::Off);
        track.strip.faderDb.store (0.0f);
        // Every bus carries six tracks, so its meters move with theirs.
        for (int b = 0; b < Session::kNumBuses; ++b)
        {
            ctx.keep (track.strip.busAssign[(size_t) b]);
            track.strip.busAssign[(size_t) b].store (b == t % Session::kNumBuses);
        }
        AudioRegion region = *fixture;
        // Each track starts its sweep at another point, so the strips move apart.
        region.sourceOffset = static_cast<std::int64_t> (rate * 0.05 * t);
        region.lengthInSamples = frames - region.sourceOffset;
        track.regions = { region };
    }
    for (int b = 0; b < Session::kNumBuses; ++b)
    {
        ctx.keep (session.bus (b).strip.mute);
        session.bus (b).strip.mute.store (false);
    }
    ctx.keep (session.master().mute);
    session.master().mute.store (false);

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &engine]
    {
        host.switchToStage (GuiHost::Stage::Mixing);
        host.panelFramesOnDemand (true, true);
        engine.getTransport().setPlayhead (0);
        engine.play();
    } });
    pushLayout (host, ctx, *steps, kFullWidth, 1, "every strip at " + std::to_string (kFullWidth) + " wide");
    pushMeasured (host, ctx, *steps, "full", Session::kNumTracks);
    pushLayout (host, ctx, *steps, kBankWidth, 3, "one bank of eight at " + std::to_string (kBankWidth) + " wide");
    pushMeasured (host, ctx, *steps, "bank", SessionLayout::kBankSize);
    pushLayout (host, ctx, *steps, kFullWidth, 1, "every strip again");

    // Track 1's fader dragged up and down for the whole window, a move a frame,
    // with the meters still moving underneath.
    const auto& faderDb = session.track (0).strip.faderDb;
    auto drag = std::make_shared<Drag>();
    steps->push_back ({ kSettleMs, [&host, &ctx, drag]
    {
        drag->held = ctx.expect (host.panelPointer ("console", "track.0.fader", 0.5f, true),
                                 "the console has no fader on track 1");
    } });
    steps->push_back ({ 0, [&host, &ctx, drag]
    {
        report (ctx, "interact", Session::kNumTracks, host.mainWindowSize(), drag->from, sample (host));
        ctx.expect (drag->moved, "the interact drag did not move track 1's fader by at least "
                                + percent (kFaderMovementDb) + " dB");
        drag->held = false;
        ctx.expect (host.panelPointer ("console", "track.0.fader", 0.5f, false), "the fader drag did not let go");
    }, [&host, &faderDb, drag]
    {
        const auto now = Clock::now();
        if (! drag->held) return true;
        if (drag->start == Clock::time_point {})
        {
            drag->start = drag->lastMove = now;
            drag->initialDb = faderDb.load (std::memory_order_relaxed);
            drag->from = sample (host);
        }
        if (! drag->moved)
            drag->moved = std::abs (faderDb.load (std::memory_order_relaxed) - drag->initialDb) >= kFaderMovementDb;
        if (now - drag->lastMove >= std::chrono::milliseconds (kDragGapMs))
        {
            drag->lastMove = now;
            const double t = std::chrono::duration<double> (now - drag->start).count();
            host.panelPointer ("console", "track.0.fader", static_cast<float> (0.5 + 0.4 * std::sin (t * 3.0)), true);
        }
        return now - drag->start >= std::chrono::milliseconds (kWindowMs);
    }, "the fader drag never finished its window", {}, kWindowMs + 5000 });

    runSteps (ctx, steps, [&ctx, &engine]
    {
        engine.stop();
        ctx.complete (ctx.verdict());
    });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar consoleBench { Scenario {
    "gui.native_console_bench", { "helper", "console", "bench" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000, runConsoleBench
} };
} // namespace
} // namespace duskstudio::scenario::gui
