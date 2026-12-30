#include "OopStubHarness.h"
#include "../RecordingMidiBackend.h"
#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../BounceEngine.h"
#include "../../MasteringPlayer.h"
#include "../../builtin/BuiltinRegistry.h"
#include "../../audiofile/FileReader.h"
#include "../../audiofile/FileWriter.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../dsp/OutputPairRouting.h"
#include "../../../foundation/AutoResetEvent.h"
#include "../../../foundation/Decibels.h"
#include "../../../foundation/Fs.h"
#include "../../../session/Session.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#if defined (_WIN32)
 #include <aclapi.h>
 #include <sddl.h>
#else
 #include <sys/resource.h>
#endif
#if defined (__linux__)
 #include <sys/xattr.h>
 #include <unistd.h>
#endif

namespace duskstudio::scenario
{
namespace
{
constexpr double kRate = ScenarioContext::kSampleRate;
constexpr int kRenderTimeoutMs = 90000;
constexpr float kPi = 3.14159265358979f;

using SessionFile = std::decay_t<decltype (std::declval<const Session&>().getSessionDirectory())>;

SessionFile sessionFile (const std::filesystem::path& path)
{
    return SessionFile (path.u8string().c_str());
}

bool writeMono (const std::filesystem::path& path, const std::vector<float>& samples)
{
    dusk::audio::WriteSpec spec;
    spec.sampleRate = kRate;
    spec.numChannels = 1;
    spec.bitsPerSample = 32;
    auto writer = dusk::audio::FileWriter::create (path, spec);
    const float* channels[] = { samples.data() };
    return writer != nullptr && writer->write (channels, 1, (std::int64_t) samples.size())
        && writer->flush();
}

#if ! DUSKSTUDIO_HAS_LAME
// Every release build ships the encoder, so a packaged run sets
// DUSKSTUDIO_EXPECT_MP3=1 and a build that lost it fails instead of skipping.
ScenarioResult noMp3Encoder()
{
    const char* expect = std::getenv ("DUSKSTUDIO_EXPECT_MP3");
    if (expect != nullptr && std::string (expect) == "1")
        return ScenarioResult::fail ("built without the MP3 encoder, and DUSKSTUDIO_EXPECT_MP3=1 requires it");
    return ScenarioResult::skip ("built without the MP3 encoder");
}
#endif

std::vector<float> sine (float hz, float amplitude, int frames)
{
    std::vector<float> samples ((std::size_t) frames);
    for (int i = 0; i < frames; ++i)
        samples[(std::size_t) i] = amplitude * std::sin (2.0f * kPi * hz * (float) i / (float) kRate);
    return samples;
}

struct Rendered
{
    dusk::audio::FileInfo info;
    std::vector<float> left, right;

    std::pair<float, float> channelPeaks() const
    {
        const auto peakOf = [] (const std::vector<float>& samples)
        {
            float peak = 0.0f;
            for (const float sample : samples)
                peak = std::max (peak, std::abs (sample));
            return peak;
        };
        return { peakOf (left), peakOf (right) };
    }

    float peak() const
    {
        const auto [leftPeak, rightPeak] = channelPeaks();
        return std::max (leftPeak, rightPeak);
    }
};

std::optional<Rendered> readBack (const std::filesystem::path& path)
{
    auto reader = dusk::audio::FileReader::open (path);
    if (reader == nullptr) return std::nullopt;
    Rendered out;
    out.info = reader->info();
    const auto frames = (std::size_t) out.info.numFrames;
    out.left.assign (frames, 0.0f);
    out.right.assign (frames, 0.0f);
    float* dest[] = { out.left.data(), out.right.data() };
    reader->read (dest, std::min (2, out.info.numChannels), 0, out.info.numFrames);
    if (out.info.numChannels == 1) out.right = out.left;
    return out;
}

std::int64_t argmaxAbs (const std::vector<float>& samples)
{
    std::size_t at = 0;
    for (std::size_t i = 1; i < samples.size(); ++i)
        if (std::abs (samples[i]) > std::abs (samples[at])) at = i;
    return (std::int64_t) at;
}

std::vector<float> impulse (int frames, int at)
{
    std::vector<float> samples ((std::size_t) frames, 0.0f);
    samples[(std::size_t) at] = 0.5f;
    return samples;
}

// A 4x oversampler's latency is 26.5 samples, so each one an integer trim
// rounds can leave an impulse's peak a sample either side of where it was
// placed.
constexpr std::int64_t kFractionalSlack = 1;

// A mono region on a mono track, reading `file` from its first sample.
void placeRegion (ScenarioContext& ctx, int track, const std::filesystem::path& file,
                  std::int64_t start, std::int64_t length)
{
    AudioRegion region;
    region.file = sessionFile (file);
    region.timelineStart = start;
    region.lengthInSamples = length;
    region.numChannels = 1;
    ctx.session().track (track).mode.store ((int) Track::Mode::Mono, std::memory_order_relaxed);
    ctx.session().track (track).regions.push_back (region);
}

struct Render
{
    BounceEngine::Mode mode = BounceEngine::Mode::MasterMix;
    BounceEngine::Format format = BounceEngine::Format::Wav;
    double sampleRate = kRate;
    double tailSeconds = 5.0;
    int wavBitDepth = 24;
    OfflineRenderQuality quality = OfflineRenderQuality::High;
    bool realtime = false;             // clocked by the blocks the scenario pumps
    std::int64_t freezeSamples = 0;    // FreezeTrack: how much of track 1 to print
    std::function<void()> onAccepted {};
    std::optional<std::vector<BounceEngine::StemDestination>> stems {};   // Stems: chosen before now
};

// One bounce in flight. The worker hands its device detach and reattach back to
// the message thread, so a scenario waits on it rather than blocking.
struct BounceRun
{
    std::unique_ptr<BounceEngine> bounce;
    std::atomic<bool> finished { false };
    bool ok = false;
    std::string error;
};

std::shared_ptr<BounceRun> startRender (ScenarioContext& ctx, const RenderDestination& out,
                                        const Render& render,
                                        std::function<void()> onWorkerStarted = {},
                                        std::function<void (BounceEngine&, float)> onProgress = {})
{
    auto run = std::make_shared<BounceRun>();
    run->bounce = std::make_unique<BounceEngine> (ctx.engine(), ctx.session(), render.quality);
    run->bounce->onAccepted = render.onAccepted;
    run->bounce->onStarted = std::move (onWorkerStarted);
    if (onProgress)
        run->bounce->onProgressUpdated = [bounce = run->bounce.get(), update = std::move (onProgress)] (float progress)
        {
            update (*bounce, progress);
        };
    // Joins the worker before the world resets, even when a wait times out.
    ctx.cleanup ([run] { run->bounce.reset(); });
    run->bounce->onFinished = [raw = run.get()] (bool ok, std::string error)
    {
        raw->ok = ok;
        raw->error = std::move (error);
        raw->finished.store (true, std::memory_order_release);
    };
    const bool started = render.mode == BounceEngine::Mode::MasteringChain
        ? run->bounce->startMasterExport (out, render.sampleRate, 1024, render.tailSeconds,
                                         render.format, 320, render.wavBitDepth)
        : render.mode == BounceEngine::Mode::FreezeTrack
        ? run->bounce->startFreeze (0, out.file, render.freezeSamples, render.sampleRate)
        : run->bounce->start (out, render.sampleRate, 1024, render.tailSeconds,
                              render.mode, render.format, 320, render.wavBitDepth, render.realtime,
                              render.stems);
    if (! started)
    {
        ctx.complete (ScenarioResult::fail ("the bounce refused to start: "
                                            + run->bounce->getLastError()));
        return nullptr;
    }
    return run;
}

void renderThen (ScenarioContext& ctx, const RenderDestination& out, const Render& render,
                 std::function<void (bool ok, const std::string& error)> then)
{
    auto run = startRender (ctx, out, render);
    if (run == nullptr) return;
    ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire)
                                  && ! run->bounce->isRendering(); },
                   kRenderTimeoutMs,
                   [run, then] { then (run->ok, run->error); },
                   "the bounce never finished");
}

// -------------------------------------------------------- the master mix file

// The default bounce: stereo 24-bit WAV at the session rate, as long as the
// last region plus a fixed 5 s tail, with the timeline in place from sample 0.
std::optional<ScenarioResult> masterMixFile (ScenarioContext& ctx)
{
    ctx.keep (ctx.session().master().outputPair);
    ctx.session().master().outputPair.store (outputpair::encodePair (2, 3));
    static constexpr std::int64_t kStart = 12000;
    static constexpr int kLength = 24000;
    const auto source = ctx.tempDir() / "tone.wav";
    if (! writeMono (source, sine (440.0f, 0.25f, kLength)))
        return ScenarioResult::fail ("could not write the source take");
    placeRegion (ctx, 0, source, kStart, kLength);

    const auto out = ctx.sessionDir() / "bounce.wav";
    renderThen (ctx, out, Render {}, [&ctx, out] (bool ok, const std::string& error)
    {
        if (! ctx.expect (ok, "the bounce failed: " + error))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        const auto mix = readBack (out);
        if (! ctx.expect (mix.has_value(), "the bounce wrote no readable file"))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        const auto& info = mix->info;
        ctx.expect (ctx.session().master().outputPair.load() == outputpair::encodePair (2, 3),
                    "the bounce changed the hardware output");
        ctx.note ("rate " + std::to_string (info.sampleRate) + ", channels "
                  + std::to_string (info.numChannels) + ", bits " + std::to_string (info.bitsPerSample)
                  + ", frames " + std::to_string (info.numFrames));
        ctx.expect (std::abs (info.sampleRate - kRate) < 0.5, "the bounce is not at the session rate");
        ctx.expect (info.numChannels == 2, "the bounce is not stereo");
        ctx.expect (info.bitsPerSample == 24 && ! info.isFloat, "the bounce is not 24-bit PCM");
        ctx.expect (info.numFrames == kStart + kLength + (std::int64_t) (5.0 * kRate),
                    "the bounce is not the last region's end plus a 5 s tail");

        float before = 0.0f, during = 0.0f, tail = 0.0f;
        for (std::int64_t i = 0; i < info.numFrames; ++i)
        {
            const float s = std::abs (mix->left[(std::size_t) i]);
            if (i < kStart - 256) before = std::max (before, s);
            else if (i >= kStart + 256 && i < kStart + kLength - 256) during = std::max (during, s);
            else if (i >= kStart + kLength + 4800) tail = std::max (tail, s);
        }
        ctx.note ("peaks: before " + std::to_string (before) + ", during " + std::to_string (during)
                  + ", tail " + std::to_string (tail));
        ctx.expect (before < 1.0e-4f, "audio printed before the region starts");
        ctx.expect (during > 0.05f, "the region did not print");
        ctx.expect (tail < 1.0e-4f, "the tail is not silent after a dry tone");
        ctx.complete (ctx.verdict());
    });
    return std::nullopt;
}

// The first sound of a render, and one after a silence, prints at the level
// its strip, bus, aux lane and the master are set to: nothing fades it in, and
// no gain is still on its way to its setting.
std::optional<ScenarioResult> firstSoundsPrintAtTheirLevel (ScenarioContext& ctx)
{
    static constexpr int kPeriod = 48;
    static constexpr int kLength = 250 * kPeriod;
    static constexpr std::int64_t kLater = 2 * kLength;
    const auto source = ctx.tempDir() / "tone.wav";
    if (! writeMono (source, sine ((float) kRate / (float) kPeriod, 0.5f, kLength)))
        return ScenarioResult::fail ("could not write the source take");
    auto& session = ctx.session();
    auto& busFader = session.bus (0).strip.faderDb;
    auto& auxReturn = session.auxLane (0).params.returnLevelDb;
    ctx.keep (busFader);
    ctx.keep (auxReturn);
    busFader.store (-12.0f, std::memory_order_relaxed);
    auxReturn.store (-12.0f, std::memory_order_relaxed);
    session.master().faderDb.store (-6.0f, std::memory_order_relaxed);
    placeRegion (ctx, 0, source, 0, kLength);
    placeRegion (ctx, 1, source, kLater, kLength);
    session.track (0).strip.busAssign[0].store (true, std::memory_order_relaxed);
    session.track (0).strip.faderDb.store (-3.0f, std::memory_order_relaxed);
    session.track (1).strip.auxSendDb[0].store (0.0f, std::memory_order_relaxed);
    for (const int track : { 0, 1 })
        ctx.engine().getChannelStrip (track).insertMode.store (ChannelStrip::kInsertEmpty, std::memory_order_release);

    Render render;
    render.tailSeconds = 0.2;
    const auto out = ctx.sessionDir() / "bounce.wav";
    renderThen (ctx, out, render, [&ctx, out] (bool ok, const std::string& error)
    {
        const auto mix = readBack (out);
        if (! ctx.expect (ok && mix.has_value(), "the bounce failed: " + error))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        const auto peakAt = [&mix] (std::int64_t from)
        {
            float peak = 0.0f;
            for (int i = 0; i < kPeriod; ++i)
                peak = std::max (peak, std::abs (mix->left[(std::size_t) (from + i)]));
            return peak;
        };
        for (const std::int64_t start : { std::int64_t (0), kLater })
        {
            const float settled = peakAt (start + kLength / 2);
            float lowest = settled, highest = settled;
            for (int period = 0; period < 25; ++period)
            {
                const float peak = peakAt (start + period * kPeriod);
                lowest = std::min (lowest, peak);
                highest = std::max (highest, peak);
            }
            const auto label = "the sound at " + std::to_string (start);
            ctx.note (label + ": settled " + std::to_string (settled) + ", first 25 ms between "
                      + std::to_string (lowest) + " and " + std::to_string (highest));
            ctx.expect (settled > 0.02f, label + " did not print");
            ctx.expect (lowest > 0.95f * settled && highest < 1.05f * settled,
                        label + " did not start at its level");
        }
        ctx.complete (ctx.verdict());
    });
    return std::nullopt;
}

// Naming the bounce .mp3 picks the MP3 container.
std::optional<ScenarioResult> mp3Bounce (ScenarioContext& ctx)
{
   #if DUSKSTUDIO_HAS_LAME
    const auto source = ctx.tempDir() / "tone.wav";
    if (! writeMono (source, sine (440.0f, 0.25f, 24000)))
        return ScenarioResult::fail ("could not write the source take");
    placeRegion (ctx, 0, source, 0, 24000);

    const auto out = ctx.sessionDir() / "bounce.mp3";
    Render render;
    render.format = BounceEngine::Format::Mp3;
    render.tailSeconds = 0.5;
    renderThen (ctx, out, render, [&ctx, out] (bool ok, const std::string& error)
    {
        ctx.expect (ok, "the MP3 bounce failed: " + error);
        std::FILE* file = std::fopen (out.u8string().c_str(), "rb");
        unsigned char head[3] {};
        const auto got = file != nullptr ? std::fread (head, 1, 3, file) : 0;
        if (file != nullptr) std::fclose (file);
        const bool id3 = got == 3 && head[0] == 'I' && head[1] == 'D' && head[2] == '3';
        const bool frameSync = got >= 2 && head[0] == 0xFF && (head[1] & 0xE0) == 0xE0;
        ctx.expect (id3 || frameSync, "the .mp3 bounce does not start like an MP3 stream");
        std::error_code fsError;
        const auto size = std::filesystem::file_size (out, fsError);
        ctx.expect (! fsError && size > 4096, "the MP3 bounce is missing or nearly empty");
        ctx.complete (ctx.verdict());
    });
    return std::nullopt;
   #else
    (void) ctx;
    return noMp3Encoder();
   #endif
}

// ------------------------------------------------------------- the metronome

// The click is audible while rolling, and absent from every render.
std::optional<ScenarioResult> metronomeNeverPrints (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    const bool wasEnabled = session.metronomeEnabled.load (std::memory_order_relaxed);
    const bool wasWhilePlaying = session.metronomeClickWhilePlaying.load (std::memory_order_relaxed);
    ctx.cleanup ([&session, wasEnabled, wasWhilePlaying]
    {
        session.metronomeEnabled.store (wasEnabled, std::memory_order_relaxed);
        session.metronomeClickWhilePlaying.store (wasWhilePlaying, std::memory_order_relaxed);
    });
    // Playback clicks only with "click while playing" on, and a bounce plays.
    session.metronomeEnabled.store (true, std::memory_order_relaxed);
    session.metronomeClickWhilePlaying.store (true, std::memory_order_relaxed);

    engine.play();
    const float live = ctx.pump ((int) (kRate / ScenarioContext::kBlockSize) + 2);
    engine.stop();
    ctx.note ("live peak with the click on: " + std::to_string (live));
    if (! ctx.expect (live > 0.01f, "the click did not sound while rolling, so there is nothing to keep out"))
        return ctx.verdict();

    const auto out = ctx.sessionDir() / "click.wav";
    Render render;
    render.tailSeconds = 1.0;
    renderThen (ctx, out, render, [&ctx, out] (bool ok, const std::string& error)
    {
        ctx.expect (ok, "the bounce failed: " + error);
        const auto mix = readBack (out);
        if (ctx.expect (mix.has_value() && mix->info.numFrames > 0, "the bounce wrote nothing"))
            ctx.expect (mix->peak() <= 0.0f,
                        "the click printed into the bounce (peak " + std::to_string (mix->peak()) + ")");
        ctx.complete (ctx.verdict());
    });
    return std::nullopt;
}

// The bounce is taken after the master fader: 6 dB down on the master halves
// the file.
std::optional<ScenarioResult> capturesPostMasterFader (ScenarioContext& ctx)
{
    const auto source = ctx.tempDir() / "tone.wav";
    if (! writeMono (source, sine (440.0f, 0.25f, 24000)))
        return ScenarioResult::fail ("could not write the source take");
    placeRegion (ctx, 0, source, 4800, 24000);

    auto& fader = ctx.session().master().faderDb;
    const float savedFader = fader.load (std::memory_order_relaxed);
    ctx.cleanup ([&fader, savedFader] { fader.store (savedFader, std::memory_order_relaxed); });

    Render render;
    render.tailSeconds = 0.2;
    const auto unity = ctx.sessionDir() / "unity.wav";
    const auto quiet = ctx.sessionDir() / "minus6.wav";
    renderThen (ctx, unity, render, [&ctx, &fader, render, unity, quiet] (bool ok, const std::string& error)
    {
        const auto full = readBack (unity);
        if (! ctx.expect (ok && full.has_value(), "the unity bounce failed: " + error))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        const float fullPeak = full->peak();
        fader.store (-6.0206f, std::memory_order_relaxed);
        renderThen (ctx, quiet, render, [&ctx, quiet, fullPeak] (bool quietOk, const std::string& quietError)
        {
            const auto down = readBack (quiet);
            if (ctx.expect (quietOk && down.has_value(), "the -6 dB bounce failed: " + quietError))
            {
                ctx.note ("peak at 0 dB " + std::to_string (fullPeak) + ", at -6 dB "
                          + std::to_string (down->peak()));
                ctx.expect (fullPeak > 0.05f, "the unity bounce is silent");
                ctx.expect (std::abs (down->peak() - 0.5f * fullPeak) < 1.0e-3f,
                            "the bounce did not follow the master fader, so it is not taken after it");
            }
            ctx.complete (ctx.verdict());
        });
    });
    return std::nullopt;
}

// ---------------------------------------------------------------- cancel

int filesIn (const std::filesystem::path& folder)
{
    std::error_code ignored;
    return (int) std::distance (std::filesystem::directory_iterator (folder, ignored),
                                std::filesystem::directory_iterator());
}

// Cancel ends the render and leaves neither a truncated file nor a temporary one.
std::optional<ScenarioResult> cancelLeavesNoFile (ScenarioContext& ctx)
{
    const auto source = ctx.tempDir() / "tone.wav";
    if (! writeMono (source, sine (440.0f, 0.25f, 48000)))
        return ScenarioResult::fail ("could not write the source take");
    placeRegion (ctx, 0, source, (std::int64_t) (120.0 * kRate), 48000);

    const auto out = ctx.sessionDir() / "cancelled.wav";
    const int before = filesIn (ctx.sessionDir());
    auto run = startRender (ctx, out, Render {});
    if (run == nullptr) return std::nullopt;
    run->bounce->cancel();
    ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire)
                                  && ! run->bounce->isRendering(); },
                   kRenderTimeoutMs,
                   [&ctx, run, out, before]
                   {
                       ctx.expect (! run->ok, "a cancelled bounce reported success");
                       ctx.expect (run->error == BounceEngine::kCancelledError,
                                   "a cancelled bounce reported '" + run->error + "'");
                       std::error_code fsError;
                       ctx.expect (! std::filesystem::exists (out, fsError),
                                   "a cancelled bounce left its file behind");
                       ctx.expect (filesIn (ctx.sessionDir()) == before,
                                   "a cancelled bounce left something else behind");
                       ctx.complete (ctx.verdict());
                   },
                   "the cancelled bounce never finished");
    return std::nullopt;
}

std::optional<ScenarioResult> wholeSongIgnoresPlaybackLoop (ScenarioContext& ctx)
{
    static constexpr int length = 32000;
    static constexpr std::int64_t loopStart = 8000, loopEnd = 16000, savedPlayhead = 777;
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    const bool loopWas = transport.isLoopEnabled();
    const auto startWas = transport.getLoopStart(), endWas = transport.getLoopEnd();
    const auto playheadWas = transport.getPlayhead();
    ctx.cleanup ([&transport, loopWas, startWas, endWas, playheadWas]
    {
        transport.setLoopEnabled (false);
        transport.setLoopRange (startWas, endWas);
        transport.setPlayhead (playheadWas);
        transport.setLoopEnabled (loopWas);
    });
    ctx.keep (ctx.session().oversamplingFactor);
    ctx.session().oversamplingFactor.store (1, std::memory_order_relaxed);

    std::vector<float> samples (length, 0.0f);
    samples[4096] = 0.125f;
    samples[12288] = -0.25f;
    samples[24576] = 0.5f;
    const auto source = ctx.tempDir() / "linear-song.wav";
    if (! writeMono (source, samples))
        return ScenarioResult::fail ("could not write the three-impulse song");
    placeRegion (ctx, 0, source, 0, length);

    struct Observed
    {
        int blocks = 0;
        bool looped = false;
        bool wentBackwards = false;
        bool restoredAtFinish = false;
        std::int64_t previousPosition = -1;
    };
    auto reference = std::make_shared<std::array<std::optional<Rendered>, 3>>();
    auto next = std::make_shared<std::function<void (int)>>();
    std::weak_ptr<std::function<void (int)>> weakNext = next;
    *next = [&ctx, &engine, &transport, reference, weakNext] (int pass)
    {
        if (pass == 12) { ctx.complete (ctx.verdict()); return; }
        const int kind = pass / 4, leg = pass % 4;
        const bool loopEnabled = leg != 0;
        const auto mode = kind == 0 ? BounceEngine::Mode::MasterMix
                        : kind == 1 ? BounceEngine::Mode::Stems : BounceEngine::Mode::FreezeTrack;
        const auto label = std::string (kind == 0 ? "mix" : kind == 1 ? "stems" : "freeze")
                         + (leg == 0 ? ", loop off" : leg == 1 ? ", loop on"
                                                 : leg == 2 ? ", cancelled" : ", refused target");
        transport.setLoopRange (loopStart, loopEnd);
        transport.setLoopEnabled (loopEnabled);
        transport.setPlayhead (savedPlayhead);
        const auto out = ctx.sessionDir() / ("linear-" + std::to_string (pass) + ".wav");
        auto output = out;
        if (mode == BounceEngine::Mode::Stems)
        {
            const auto targets = BounceEngine::collectStemTargets (ctx.session(), out);
            if (! ctx.expect (targets.size() == 1, "the loop fixture did not name one track stem"))
            { ctx.complete (ctx.verdict()); return; }
            output = targets.front().file;
        }
        if (leg == 3)
        {
            std::error_code error;
            if (! std::filesystem::create_directory (output, error))
            { ctx.complete (ScenarioResult::fail ("could not block the render target")); return; }
        }

        auto observed = std::make_shared<Observed>();
        auto run = std::make_shared<BounceRun>();
        run->bounce = std::make_unique<BounceEngine> (engine, ctx.session(), OfflineRenderQuality::MatchPlayback);
        ctx.cleanup ([run] { run->bounce.reset(); });
        run->bounce->onProgressUpdated = [&transport, observed, raw = run->bounce.get(), leg] (float)
        {
            ++observed->blocks;
            observed->looped |= transport.isLoopEnabled();
            const auto position = transport.getCommittedPlayhead();
            observed->wentBackwards |= position < observed->previousPosition;
            observed->previousPosition = position;
            if (leg == 2) raw->cancel();
        };
        run->bounce->onFinished = [raw = run.get(), observed, &transport, loopEnabled] (bool ok, std::string error)
        {
            observed->restoredAtFinish = transport.isLoopEnabled() == loopEnabled
                && transport.getLoopStart() == loopStart && transport.getLoopEnd() == loopEnd;
            raw->ok = ok;
            raw->error = std::move (error);
            raw->finished.store (true, std::memory_order_release);
        };
        const bool started = mode == BounceEngine::Mode::FreezeTrack
            ? run->bounce->startFreeze (0, out, length, kRate, 1024)
            : run->bounce->start (out, kRate, 1024, 0.0, mode);
        if (! ctx.expect (started, label + ": the render did not start"))
        { ctx.complete (ctx.verdict()); return; }
        auto self = weakNext.lock();
        ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire)
                                      && ! run->bounce->isRendering(); }, kRenderTimeoutMs,
            [&ctx, &transport, reference, self, run, observed, pass, kind, leg, loopEnabled, output, label]
            {
                ctx.expect (observed->restoredAtFinish, label + ": loop state/range was not restored before completion");
                ctx.expect (transport.isLoopEnabled() == loopEnabled
                            && transport.getLoopStart() == loopStart && transport.getLoopEnd() == loopEnd,
                            label + ": the render changed the loop state/range");
                ctx.expect (transport.getPlayhead() == savedPlayhead, label + ": the render changed the playhead");
                if (leg < 2)
                {
                    const auto audio = readBack (output);
                    if (! ctx.expect (run->ok && audio.has_value(), label + ": render failed: " + run->error))
                    { ctx.complete (ctx.verdict()); return; }
                    ctx.expect (audio->info.numFrames == length, label + ": the whole song was not rendered");
                    for (const int at : { 4096, 12288, 24576 })
                    {
                        float peak = 0.0f;
                        for (int i = at - 256; i < at + 256 && i < (int) audio->left.size(); ++i)
                            peak = std::max (peak, std::abs (audio->left[(std::size_t) i]));
                        ctx.expect (peak > 0.01f, label + ": impulse missing near sample " + std::to_string (at));
                    }
                    if (leg == 0) (*reference)[(std::size_t) kind] = *audio;
                    else
                    {
                        const auto& expected = *(*reference)[(std::size_t) kind];
                        float difference = 0.0f;
                        for (std::size_t i = 0; i < std::min (audio->left.size(), expected.left.size()); ++i)
                            difference = std::max ({ difference, std::abs (audio->left[i] - expected.left[i]),
                                                                  std::abs (audio->right[i] - expected.right[i]) });
                        ctx.note (label + ": max sample difference " + std::to_string (difference));
                        ctx.expect (difference < 1.0e-5f, label + ": enabling the playback loop changed the rendered samples");
                    }
                }
                else
                {
                    ctx.expect (! run->ok, label + ": an incomplete render reported success");
                    ctx.expect (leg == 2 ? run->error == BounceEngine::kCancelledError : ! run->error.empty(),
                                label + ": the render returned the wrong error");
                }
                if (leg != 3)
                {
                    ctx.expect (observed->blocks > 0, label + ": no block reached the render path");
                    ctx.expect (! observed->looped, label + ": the render exposed the playback loop to the engine");
                    ctx.expect (! observed->wentBackwards, label + ": committed plugin/timeline position wrapped");
                }
                if (self != nullptr) (*self) (pass + 1);
            }, "the loop-isolation render never finished");
    };
    (*next) (0);
    return std::nullopt;
}

std::optional<ScenarioResult> offlineMidiIsolation (ScenarioContext& ctx)
{
    static constexpr int length = 32000;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& transport = engine.getTransport();
    auto& strip = session.track (0).strip;
    // The virtual keyboard sits after every hardware source, so a hot-plug
    // rebuild that adds or drops one renumbers it: read its index when used.
    const auto keyboard = [&engine] { return engine.getVirtualKeyboardInputIndex(); };
    if (keyboard() < 0) return ScenarioResult::fail ("the virtual MIDI input is missing");
    const bool hardware = engine.setHardwareMidiInputsEnabledForScenario (false);
    const bool takeover = engine.getMidiSoftTakeover();
    engine.setMidiSoftTakeover (false);
    ctx.cleanup ([&engine, hardware, takeover]
    {
        engine.setOfflineRenderActive (false);
        engine.setHardwareMidiInputsEnabledForScenario (hardware);
        engine.setMidiSoftTakeover (takeover);
    });
    ctx.keep (session.oversamplingFactor); ctx.keep (session.tempoBpm);
    ctx.keep (strip.faderDb); ctx.keep (strip.pan);
    ctx.keep (session.syncSourceInputIdx); ctx.keep (session.syncOutputIdx);
    ctx.keep (session.externalSyncFollowsTempo); ctx.keep (session.externalSyncChasesTransport);
    ctx.keep (session.externalTimeCodeChasesTransport);
    ctx.keep (session.syncOutputEmitClock); ctx.keep (session.syncOutputEmitTimeCode);
    ctx.keep (session.mcu.resolvedInputIdx); ctx.keep (session.mcu.resolvedOutputIdx);
    ctx.keep (session.mcu.bank);
    ctx.keep (session.pendingTransportAction); ctx.keep (session.pendingTransportPlayhead);
    ctx.keep (session.externalBpm); ctx.keep (session.externalSyncRolling);
    ctx.keep (session.externalTimeCodeFrames); ctx.keep (session.externalTimeCodeRolling);
    ctx.keep (session.externalTimeCodeReversed); ctx.keep (session.externalTimeCodeFrameRate);
    ctx.keep (session.track (1).midiOutputIndex);
    ctx.keep (session.heldMidiNotes[60]);
    // Wired by identifier, as a session is: each hot-plug rebuild resolves the
    // sync and control-surface indices again from these.
    const auto syncSource = session.syncSourceInputIdentifier, syncOutput = session.syncOutputIdentifier;
    const auto surfaceIn = session.mcu.inputIdentifier, surfaceOut = session.mcu.outputIdentifier;
    ctx.cleanup ([&session, syncSource, syncOutput, surfaceIn, surfaceOut]
    {
        session.syncSourceInputIdentifier = syncSource;
        session.syncOutputIdentifier = syncOutput;
        session.mcu.inputIdentifier = surfaceIn;
        session.mcu.outputIdentifier = surfaceOut;
    });
    session.syncSourceInputIdentifier = midi::MidiInputClient::kVirtualKeyboardIdentifier;
    session.mcu.inputIdentifier = midi::MidiInputClient::kVirtualKeyboardIdentifier;
    session.mcu.outputIdentifier = {};
    session.oversamplingFactor.store (1);
    session.syncSourceInputIdx.store (keyboard());
    session.externalSyncFollowsTempo.store (true);
    session.externalSyncChasesTransport.store (true);
    session.externalTimeCodeChasesTransport.store (true);
    session.syncOutputIdx.store (1);
    session.syncOutputEmitClock.store (true);
    session.syncOutputEmitTimeCode.store (true);
    session.mcu.resolvedInputIdx.store (keyboard());
    session.mcu.resolvedOutputIdx.store (-1);
    session.mcu.bank.store (0);
    session.track (1).mode.store ((int) Track::Mode::Midi);
    session.track (1).midiOutputIndex.store (0);
    MidiRegion region;
    region.timelineStart = 0;
    region.lengthInSamples = length;
    region.lengthInTicks = kMidiTicksPerQuarter;
    region.notes.push_back ({ 1, 64, 100, 0, kMidiTicksPerQuarter / 4 });
    session.track (1).midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (1, region));
    std::vector<MidiBinding> bindings;
    if (const auto* current = session.midiBindings.read()) bindings = *current;
    ctx.cleanup ([&session, bindings]
    { session.midiBindings.publish (std::make_unique<std::vector<MidiBinding>> (bindings)); });
    MidiBinding binding;
    binding.trigger = MidiBindingTrigger::CC;
    binding.channel = 1;
    binding.dataNumber = 23;
    binding.target = MidiBindingTarget::TrackPan;
    binding.targetIndex = 0;
    session.midiBindings.publish (std::make_unique<std::vector<MidiBinding>> (1, binding));
    const auto source = ctx.tempDir() / "isolated-midi.wav";
    if (! writeMono (source, sine (440.0f, 0.1f, length)))
        return ScenarioResult::fail ("could not write the MIDI isolation source");
    placeRegion (ctx, 0, source, 0, length);
    auto owned = std::make_unique<RecordingMidiBackend> (2, 32768);
    auto* recorder = owned.get();
    session.syncOutputIdentifier = recorder->enumerate()[1].identifier;
    engine.installMidiOutputBackend (std::move (owned));
    if (! engine.ensureMidiOutputOpen (0) || ! engine.ensureMidiOutputOpen (1))
        return ScenarioResult::fail ("the MIDI isolation outputs would not open");
    const auto traffic = []
    {
        dusk::MidiBuffer events;
        const std::uint8_t start = 0xFA, clock = 0xF8;
        const std::uint8_t fader[] { 0xE0, 0, 0 }, pan[] { 0xB0, 23, 127 }, note[] { 0x90, 60, 100 };
        events.addEvent (&start, 1, 0);
        events.addEvent (fader, 3, 0); events.addEvent (pan, 3, 0); events.addEvent (note, 3, 72);
        for (int n = 0; n < 8; ++n)
        {
            const std::uint8_t qf[] { 0xF1, (std::uint8_t) ((n << 4) | (n == 7 ? 6 : 0)) };
            events.addEvent (qf, 2, n * 8);
        }
        events.addEvent (&clock, 1, 64); events.addEvent (&clock, 1, 192);
        return events;
    };
    auto settle = std::make_shared<std::function<void (std::function<void()>)>>();
    *settle = [&ctx, recorder] (std::function<void()> done)
    {
        auto last = std::make_shared<std::pair<std::size_t, int>> (recorder->count(), 0);
        ctx.waitUntil ([last, recorder]
        {
            const auto count = recorder->count();
            last->second = count == last->first ? last->second + 1 : 0;
            last->first = count;
            return last->second >= 3;
        }, 5000, std::move (done), "the MIDI isolation outputs did not settle");
    };
    auto reference = std::make_shared<std::array<std::vector<Rendered>, 3>>();
    auto next = std::make_shared<std::function<void (int)>>();
    std::weak_ptr<std::function<void (int)>> weakNext = next;
    *next = [&ctx, &engine, &session, &transport, &strip, keyboard, recorder, traffic, settle, reference, weakNext] (int pass)
    {
        if (pass == 6)
        {
            (*settle) ([&ctx, &engine, &session, &transport, &strip, keyboard, recorder, traffic, settle]
            {
                ctx.expect (recorder->count() == 0, "offline renders sent physical MIDI notes or sync bytes");
                session.tempoBpm.store (120.0f); strip.faderDb.store (0.0f); strip.pan.store (0.0f);
                session.pendingTransportAction.store ((int) PendingTransportAction::None);
                session.pendingTransportPlayhead.store (-1);
                // A hot-plug rebuild armed during the renders runs only if its
                // timer meets a gap between them. Forced here, the live step
                // always runs behind one.
                engine.refreshMidiInputs();
                ctx.pump (1);
                transport.setPlayhead (0);
                engine.play();
                ctx.pumpWithMidi (keyboard(), traffic());
                ctx.expect (session.tempoBpm.load() > 200.0f, "realtime MIDI Clock did not follow tempo");
                ctx.expect (strip.faderDb.load() < -40.0f, "realtime MCU fader input was suppressed");
                ctx.expect (strip.pan.load() > 0.9f, "realtime controller binding was suppressed");
                ctx.expect (session.externalTimeCodeRolling.load(), "realtime MTC input was suppressed");
                ctx.pump (4);
                (*settle) ([&ctx, &engine, &session, &transport, &strip, keyboard, recorder, traffic, settle]
                {
                    bool notes = false, clock = false, timecode = false;
                    for (const auto& message : recorder->captured())
                    {
                        notes |= message.port == 0 && (message.bytes[0] & 0xF0) == 0x90;
                        clock |= message.port == 1 && message.bytes[0] == 0xF8;
                        timecode |= message.port == 1 && (message.bytes[0] == 0xF1 || message.bytes[0] == 0xF0);
                    }
                    ctx.expect (notes && clock && timecode, "realtime physical MIDI/sync output was suppressed");
                    const auto sent = recorder->count();
                    engine.setOfflineRenderActive (true);
                    session.tempoBpm.store (120.0f); strip.faderDb.store (0.0f); strip.pan.store (0.0f);
                    session.pendingTransportAction.store ((int) PendingTransportAction::None);
                    session.pendingTransportPlayhead.store (-1);
                    const auto frames = session.externalTimeCodeFrames.load();
                    ctx.pumpWithMidi (keyboard(), traffic());
                    ctx.pump (200);
                    ctx.expect (session.externalTimeCodeRolling.load() && session.externalTimeCodeFrames.load() == frames,
                                "offline blocks advanced the external MTC receiver/watchdog");
                    ctx.expect (session.pendingTransportAction.load() == (int) PendingTransportAction::None,
                                "offline blocks queued an external transport action");
                    ctx.expect (session.tempoBpm.load() == 120.0f && strip.faderDb.load() == 0.0f && strip.pan.load() == 0.0f,
                                "offline ownership admitted live control changes");
                    (*settle) ([&ctx, &engine, &session, &transport, &strip, recorder, sent]
                    {
                        ctx.expect (recorder->count() == sent, "offline ownership sent physical MIDI/sync output");
                        session.syncOutputEmitClock.store (false); session.syncOutputEmitTimeCode.store (false);
                        session.track (1).midiOutputIndex.store (-1);
                        const auto position = transport.getPlayhead();
                        session.pendingTransportAction.store ((int) PendingTransportAction::SyncStop);
                        session.pendingTransportPlayhead.store (45000);
                        engine.setOfflineRenderActive (false);
                        const auto serviced = engine.serviceTransportRequests();
                        ctx.expect (! serviced.stopped && transport.isPlaying() && transport.getPlayhead() == position,
                                    "a live transport request escaped the end of offline ownership");
                        ctx.expect (session.pendingTransportAction.load() == (int) PendingTransportAction::None
                                    && session.pendingTransportPlayhead.load() == -1,
                                    "the offline ownership boundary retained a stale transport request");
                        ctx.pump (1);
                        ctx.expect (strip.faderDb.load() == 0.0f && strip.pan.load() == 0.0f,
                                    "discarded MIDI controls burst after offline rendering");
                        ctx.expect (! recorder->hasDropped(), "the MIDI isolation recorder overflowed");
                        ctx.complete (ctx.verdict());
                    });
                });
            });
            return;
        }
        const int kind = pass / 2;
        const bool inject = (pass % 2) != 0;
        const auto label = std::string (kind == 0 ? "mix" : kind == 1 ? "stems" : "freeze")
                         + (inject ? ", live traffic" : ", reference");
        session.tempoBpm.store (120.0f); strip.faderDb.store (0.0f); strip.pan.store (0.0f);
        session.heldMidiNotes[60].store (false);
        session.pendingTransportAction.store ((int) PendingTransportAction::None);
        session.pendingTransportPlayhead.store (-1);
        transport.setPlayhead (777);
        const auto out = ctx.sessionDir() / ("midi-" + std::to_string (pass) + ".wav");
        std::vector<std::filesystem::path> outputs { out };
        const auto mode = kind == 0 ? BounceEngine::Mode::MasterMix
                        : kind == 1 ? BounceEngine::Mode::Stems : BounceEngine::Mode::FreezeTrack;
        if (kind == 1)
        {
            outputs.clear();
            for (const auto& target : BounceEngine::collectStemTargets (session, out))
                outputs.push_back (target.file);
        }
        struct Progress
        {
            std::atomic<bool> reached { false };
            dusk::AutoResetEvent gate;
            bool changed = false;
        };
        auto observed = std::make_shared<Progress>();
        auto run = std::make_shared<BounceRun>();
        run->bounce = std::make_unique<BounceEngine> (engine, session, OfflineRenderQuality::MatchPlayback);
        ctx.cleanup ([run, observed] { observed->gate.signal(); run->bounce.reset(); });
        // The render thread stages with this copy: the index belongs to the
        // message thread, which is where the input bank is rebuilt.
        const int input = keyboard();
        run->bounce->onProgressUpdated = [&engine, &session, &strip, observed, inject, input, traffic] (float progress)
        {
            observed->changed |= session.tempoBpm.load() != 120.0f || strip.faderDb.load() != 0.0f
                || strip.pan.load() != 0.0f || session.heldMidiNotes[60].load();
            if (inject && ! observed->reached.exchange (true, std::memory_order_acq_rel))
                observed->gate.wait (5000);
            if (inject && progress < 1.0f) engine.stageTestMidiInjection (input, traffic());
        };
        run->bounce->onFinished = [raw = run.get()] (bool ok, std::string error)
        { raw->ok = ok; raw->error = std::move (error); raw->finished.store (true, std::memory_order_release); };
        const auto missesBefore = engine.getTestMidiInjectionMisses();
        if (inject) engine.stageTestMidiInjection (input, traffic());
        const bool started = kind == 2 ? run->bounce->startFreeze (0, out, length, kRate, 1024)
            : run->bounce->start (out, kRate, 1024, 0.0, mode);
        if (! ctx.expect (started, label + ": render did not start")) { ctx.complete (ctx.verdict()); return; }
        auto self = weakNext.lock();
        const auto waitForFinish = [&ctx, &engine, &transport, observed, run, reference, self, outputs, kind, inject, pass, label, missesBefore]
        {
            ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering(); },
                kRenderTimeoutMs, [&ctx, &engine, &transport, observed, run, reference, self, outputs, kind, inject, pass, label, missesBefore]
                {
                    ctx.expect (run->ok, label + ": render failed: " + run->error);
                    ctx.expect (! observed->changed, label + ": live MIDI changed the render controls");
                    // Traffic that never reached an input leaves the render equal to
                    // the reference without testing anything.
                    if (inject)
                    {
                        const auto misses = engine.getTestMidiInjectionMisses();
                        ctx.expect (misses.dropped == missesBefore.dropped,
                                    label + ": live MIDI was dropped before a render block took it");
                        ctx.expect (misses.unrouted == missesBefore.unrouted,
                                    label + ": live MIDI reached no input, so the render never saw it");
                    }
                    ctx.expect (transport.getPlayhead() == 777 && transport.isStopped(), label + ": transport was not restored");
                    for (std::size_t file = 0; file < outputs.size(); ++file)
                    {
                        const auto audio = readBack (outputs[file]);
                        if (! ctx.expect (audio.has_value(), label + ": output could not be read")) continue;
                        if (! inject) (*reference)[(std::size_t) kind].push_back (*audio);
                        else if (file < (*reference)[(std::size_t) kind].size())
                        {
                            const auto& expected = (*reference)[(std::size_t) kind][file];
                            float difference = 0.0f;
                            for (std::size_t n = 0; n < std::min (audio->left.size(), expected.left.size()); ++n)
                                difference = std::max ({ difference, std::abs (audio->left[n] - expected.left[n]),
                                                                      std::abs (audio->right[n] - expected.right[n]) });
                            ctx.expect (audio->info.numFrames == expected.info.numFrames && difference < 1.0e-5f,
                                        label + ": live input changed the rendered samples");
                        }
                    }
                    if (self) (*self) (pass + 1);
                }, "the MIDI isolation render did not finish");
        };
        if (! inject) { waitForFinish(); return; }
        ctx.waitUntil ([observed] { return observed->reached.load (std::memory_order_acquire); }, kRenderTimeoutMs,
            [&ctx, &engine, &session, &transport, observed, waitForFinish, label]
            {
                const auto position = transport.getPlayhead();
                session.pendingTransportAction.store ((int) PendingTransportAction::SyncStop);
                session.pendingTransportPlayhead.store (45000);
                const auto result = engine.serviceTransportRequests();
                ctx.expect (! result.stopped && ! result.recordRequested && transport.isPlaying()
                            && transport.getPlayhead() == position, label + ": message-thread transport service interrupted the render");
                ctx.expect (session.pendingTransportAction.load() == (int) PendingTransportAction::None
                            && session.pendingTransportPlayhead.load() == -1,
                            label + ": suppressed transport requests were left queued");
                observed->gate.signal();
                waitForFinish();
            }, "the MIDI isolation render did not reach its first block");
    };
    (*next) (0);
    return std::nullopt;
}

ScenarioResult hardwareOfflineCallbackProbe (ScenarioContext& ctx)
{
    constexpr int frames = 256;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& transport = engine.getTransport();
    auto& trackHardware = session.track (0).hardwareInsert;
    auto& auxHardware = session.auxLane (0).hardwareInserts[0];
    std::array<std::array<float, frames>, 2> input {};
    std::array<std::array<float, frames>, 8> output {};
    std::array<const float*, 2> inputs {};
    std::array<float*, 8> outputs {};
    std::array<std::array<float, frames>, 4> taps {};
    for (int channel = 0; channel < 2; ++channel)
    {
        for (int sample = 0; sample < frames; ++sample)
            input[(std::size_t) channel][(std::size_t) sample] = (channel == 0 ? 0.125f : -0.0625f)
                * std::sin (2.0f * kPi * (float) sample / 32.0f);
        inputs[(std::size_t) channel] = input[(std::size_t) channel].data();
    }
    for (int channel = 0; channel < 8; ++channel)
        outputs[(std::size_t) channel] = output[(std::size_t) channel].data();
    auto& strip = engine.getChannelStrip (0);
    strip.setStemCapture (taps[0].data(), taps[1].data());
    engine.setAuxStemCapture (0, taps[2].data(), taps[3].data());
    ctx.cleanup ([&engine, &strip]
    {
        strip.setStemCapture (nullptr, nullptr);
        engine.setAuxStemCapture (0, nullptr, nullptr);
        engine.setOfflineRenderActive (false);
        engine.stop();
    });
    engine.setOfflineRenderActive (true);
    engine.prepareForSelfTest (kRate, frames);
    transport.setPlayhead (0);
    transport.setState (Transport::State::Playing);
    engine.getPlaybackEngine().preparePlayback();
    trackHardware.pingPending.store (true); auxHardware.pingPending.store (true);
    trackHardware.pingResult.store (731); auxHardware.pingResult.store (731);
    device::CallbackContext offline;
    offline.offlineRender = true;
    float sendPeak = 0.0f, dryPeak = 0.0f;
    for (int block = 0; block < 256; ++block)
    {
        for (auto& channel : taps) channel.fill (0.0f);
        engine.getPlaybackEngine().primeAt (transport.getPlayhead());
        engine.audioDeviceIOCallback (inputs.data(), 2, outputs.data(), 8, frames, offline);
        for (int channel = 2; channel < 6; ++channel)
            for (const float sample : output[(std::size_t) channel]) sendPeak = std::max (sendPeak, std::abs (sample));
        for (const auto& channel : taps)
            for (const float sample : channel) dryPeak = std::max (dryPeak, std::abs (sample));
    }
    ctx.expect (sendPeak < 1.0e-8f, "offline callbacks emitted a hardware send or ping");
    ctx.expect (dryPeak > 0.01f, "offline callbacks did not process dry audio");
    ctx.expect (trackHardware.pingPending.load() && auxHardware.pingPending.load()
                && trackHardware.pingResult.load() == 731 && auxHardware.pingResult.load() == 731,
                "offline callbacks advanced the hardware ping state");
    engine.stop();
    engine.setOfflineRenderActive (false);
    trackHardware.pingPending.store (false); auxHardware.pingPending.store (false);
    engine.prepareForSelfTest (kRate, frames);
    transport.setPlayhead (0);
    engine.play();
    std::array<float, 2> liveSendPeaks {};
    float wetPeak = 0.0f;
    for (int block = 0; block < 16; ++block)
    {
        for (auto& channel : taps) channel.fill (0.0f);
        engine.getPlaybackEngine().primeAt (transport.getPlayhead());
        engine.audioDeviceIOCallback (inputs.data(), 2, outputs.data(), 8, frames, {});
        for (int channel = 2; channel < 6; ++channel)
            for (const float sample : output[(std::size_t) channel])
                liveSendPeaks[(std::size_t) (channel - 2) / 2] = std::max (liveSendPeaks[(std::size_t) (channel - 2) / 2], std::abs (sample));
        if (block > 8)
            for (const auto& channel : taps)
                for (const float sample : channel) wetPeak = std::max (wetPeak, std::abs (sample));
    }
    ctx.expect (liveSendPeaks[0] > 0.01f && liveSendPeaks[1] > 0.01f && wetPeak > 0.01f,
                "realtime hardware sends or returns were bypassed");
    trackHardware.pingPending.store (true); auxHardware.pingPending.store (true);
    float pingPeak = 0.0f;
    for (int block = 0; block < 8; ++block)
    {
        engine.getPlaybackEngine().primeAt (transport.getPlayhead());
        engine.audioDeviceIOCallback (inputs.data(), 2, outputs.data(), 8, frames, {});
        for (int channel = 2; channel < 6; ++channel)
            for (const float sample : output[(std::size_t) channel]) pingPeak = std::max (pingPeak, std::abs (sample));
    }
    ctx.expect (pingPeak > 0.1f, "hardware pings did not resume in realtime");
    strip.setStemCapture (nullptr, nullptr);
    engine.setAuxStemCapture (0, nullptr, nullptr);
    engine.stop();
    return ctx.verdict();
}

std::optional<ScenarioResult> offlineHardwareIsDry (ScenarioContext& ctx)
{
    static constexpr int length = 65536;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& strip = engine.getChannelStrip (0);
    auto& aux = engine.getAuxLaneStrip (0);
    auto& transport = engine.getTransport();
    const bool loopWas = transport.isLoopEnabled();
    const auto playheadWas = transport.getPlayhead();
    ctx.cleanup ([&engine, &transport, loopWas, playheadWas]
    {
        engine.stop();
        transport.setLoopEnabled (loopWas);
        transport.setPlayhead (playheadWas);
    });
    transport.setLoopEnabled (false);
    ctx.keep (session.oversamplingFactor);
    ctx.keep (session.track (0).strip.auxSendDb[0]);
    ctx.keep (session.auxLane (0).params.returnLevelDb);
    ctx.keep (session.auxLane (0).params.outputPair);
    ctx.keep (strip.insertMode); ctx.keep (aux.insertMode[0]);
    session.oversamplingFactor.store (1);
    session.track (0).strip.auxSendDb[0].store (0.0f);
    session.auxLane (0).params.returnLevelDb.store (0.0f);
    session.auxLane (0).params.outputPair.store (-1);
    std::array<HardwareInsertParams*, 2> hardware { &session.track (0).hardwareInsert,
                                                 &session.auxLane (0).hardwareInserts[0] };
    for (std::size_t index = 0; index < hardware.size(); ++index)
    {
        auto& params = *hardware[index];
        const auto saved = params.routing.current();
        ctx.cleanup ([&params, saved]
        { params.routing.publish (std::make_unique<HardwareInsertRouting> (saved)); });
        ctx.keep (params.enabled); ctx.keep (params.dryWet);
        ctx.keep (params.outputGainDb); ctx.keep (params.inputGainDb);
        ctx.keep (params.pingPending); ctx.keep (params.pingResult);
        HardwareInsertRouting routing;
        routing.outputChL = 2 + 2 * (int) index; routing.outputChR = 3 + 2 * (int) index;
        routing.inputChL = 0; routing.inputChR = 1;
        routing.latencySamples = index == 0 ? 577 : 911;
        params.routing.publish (std::make_unique<HardwareInsertRouting> (routing));
        params.outputGainDb.store (6.0f); params.inputGainDb.store (-6.0f);
        params.dryWet.store (1.0f);
    }
    const auto source = ctx.tempDir() / "hardware-dry-source.wav";
    std::vector<float> samples (length, 0.0f);
    samples[128] = 0.125f; samples[24576] = -0.25f; samples[length - 128] = 0.5f;
    if (! writeMono (source, samples)) return ScenarioResult::fail ("could not write the dry hardware source");
    placeRegion (ctx, 0, source, 0, length);
    auto reference = std::make_shared<std::array<std::vector<Rendered>, 3>>();
    auto next = std::make_shared<std::function<void (int)>>();
    std::weak_ptr<std::function<void (int)>> weakNext = next;
    *next = [&ctx, &engine, &session, &strip, &aux, hardware, reference, weakNext] (int pass)
    {
        if (pass == 9) { ctx.complete (hardwareOfflineCallbackProbe (ctx)); return; }
        const int kind = pass / 3, leg = pass % 3;
        const bool enabled = leg != 0;
        strip.insertMode.store (enabled ? ChannelStrip::kInsertHardware : ChannelStrip::kInsertEmpty);
        aux.insertMode[0].store (enabled ? AuxLaneStrip::kInsertHardware : AuxLaneStrip::kInsertEmpty);
        for (auto* params : hardware)
        {
            params->enabled.store (enabled);
            params->dryWet.store (leg == 2 ? 1.0f : 0.0f);
            params->pingPending.store (enabled);
            params->pingResult.store (731);
        }
        const auto out = ctx.sessionDir() / ("hardware-dry-" + std::to_string (pass) + ".wav");
        const auto mode = kind == 0 ? BounceEngine::Mode::MasterMix
                        : kind == 1 ? BounceEngine::Mode::Stems : BounceEngine::Mode::FreezeTrack;
        std::vector<std::filesystem::path> outputs { out };
        if (kind == 1)
        {
            outputs.clear();
            for (const auto& target : BounceEngine::collectStemTargets (session, out))
                outputs.push_back (target.file);
        }
        auto run = std::make_shared<BounceRun>();
        run->bounce = std::make_unique<BounceEngine> (engine, session, OfflineRenderQuality::MatchPlayback);
        ctx.cleanup ([run] { run->bounce.reset(); });
        run->bounce->onFinished = [raw = run.get()] (bool ok, std::string error)
        { raw->ok = ok; raw->error = std::move (error); raw->finished.store (true, std::memory_order_release); };
        const bool started = kind == 2 ? run->bounce->startFreeze (0, out, length, kRate, 1024)
            : run->bounce->start (out, kRate, 1024, 0.0, mode);
        if (! started) { ctx.complete (ScenarioResult::fail ("the dry hardware render did not start")); return; }
        auto self = weakNext.lock();
        ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering(); },
            kRenderTimeoutMs, [&ctx, reference, self, run, outputs, hardware, enabled, kind, leg, pass]
            {
                const auto label = std::string (kind == 0 ? "mix" : kind == 1 ? "stems" : "freeze")
                    + (leg == 0 ? ", no insert" : leg == 1 ? ", delayed dry" : ", offline full wet");
                ctx.expect (run->ok, label + ": dry hardware render failed: " + run->error);
                for (std::size_t file = 0; file < outputs.size(); ++file)
                {
                    const auto audio = readBack (outputs[file]);
                    if (! ctx.expect (audio.has_value(), label + ": rendered file is missing")) continue;
                    ctx.expect (audio->info.numFrames == length, label + ": hardware changed the render length");
                    for (const int at : { 128, 24576, length - 128 })
                    {
                        float peak = 0.0f;
                        int peakAt = -1;
                        for (int n = at - 64; n < at + 64 && n < (int) audio->left.size(); ++n)
                            if (const float magnitude = std::abs (audio->left[(std::size_t) n]); magnitude > peak)
                            { peak = magnitude; peakAt = n; }
                        ctx.expect (peak > (leg == 0 ? 0.0001f : 0.01f), label + ": hardware lost a dry head/tail impulse");
                        ctx.expect (peakAt == at, label + ": dry impulse landed at " + std::to_string (peakAt)
                                                + " instead of " + std::to_string (at));
                    }
                    if (leg == 1) (*reference)[(std::size_t) kind].push_back (*audio);
                    else if (leg == 2 && ctx.expect (file < (*reference)[(std::size_t) kind].size(), "missing dry reference"))
                    {
                        const auto& expected = (*reference)[(std::size_t) kind][file];
                        float difference = 0.0f;
                        for (std::size_t n = 0; n < std::min (audio->left.size(), expected.left.size()); ++n)
                            difference = std::max ({ difference, std::abs (audio->left[n] - expected.left[n]),
                                                                  std::abs (audio->right[n] - expected.right[n]) });
                        ctx.expect (difference < 1.0e-5f, label + ": positive hardware latency changed aligned dry samples");
                    }
                }
                if (enabled)
                    for (auto* params : hardware)
                        ctx.expect (params->pingPending.load() && params->pingResult.load() == 731,
                                    label + ": offline rendering advanced a hardware ping");
                if (self) (*self) (pass + 1);
            }, "the dry hardware render did not finish");
    };
    (*next) (0);
    return std::nullopt;
}

std::optional<ScenarioResult> offlineCueDoesNotPrint (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& aux = session.auxLane (0).params;
    ctx.keep (session.oversamplingFactor);
    ctx.keep (session.track (0).strip.auxSendDb[0]);
    ctx.keep (aux.returnLevelDb);
    ctx.keep (aux.mute);
    ctx.keep (aux.outputPair);
    session.oversamplingFactor.store (1);
    session.track (0).strip.auxSendDb[0].store (0.0f);
    aux.returnLevelDb.store (-6.0f);
    const auto source = ctx.tempDir() / "cue-source.wav";
    if (! writeMono (source, sine (440.0f, 0.125f, 32768)))
        return ScenarioResult::fail ("could not write the cue source");
    placeRegion (ctx, 0, source, 0, 32768);
    auto references = std::make_shared<std::array<std::optional<Rendered>, 2>>();
    auto next = std::make_shared<std::function<void (int)>>();
    std::weak_ptr<std::function<void (int)>> weakNext = next;
    *next = [&ctx, &aux, references, weakNext] (int pass)
    {
        if (pass == 4) { ctx.complete (ctx.verdict()); return; }
        const bool muted = pass >= 2;
        const bool routed = (pass % 2) != 0;
        aux.mute.store (muted);
        aux.outputPair.store (routed ? 2 : -1);
        Render render;
        render.tailSeconds = 0.0;
        render.wavBitDepth = 32;
        render.quality = OfflineRenderQuality::MatchPlayback;
        const auto out = ctx.sessionDir() / ("cue-" + std::to_string (pass) + ".wav");
        auto self = weakNext.lock();
        renderThen (ctx, out, render, [&ctx, references, self, out, pass, muted, routed]
            (bool ok, const std::string& error)
        {
            if (! ctx.expect (ok, "cue comparison render failed: " + error))
            { ctx.complete (ctx.verdict()); return; }
            auto rendered = readBack (out);
            if (! ctx.expect (rendered.has_value(), "cue comparison file was unreadable"))
            { ctx.complete (ctx.verdict()); return; }
            auto& reference = (*references)[muted ? 1 : 0];
            if (! routed)
            {
                ctx.expect (rendered->peak() > 0.01f, "cue reference was silent");
                reference = std::move (*rendered);
            }
            else if (ctx.expect (reference && reference->left.size() == rendered->left.size(),
                                  "cue routing changed the render length"))
            {
                float difference = 0.0f;
                for (std::size_t i = 0; i < rendered->left.size(); ++i)
                {
                    difference = std::max (difference, std::abs (rendered->left[i] - reference->left[i]));
                    difference = std::max (difference, std::abs (rendered->right[i] - reference->right[i]));
                }
                ctx.expect (difference < 1.0e-6f, muted
                    ? "a muted aux's physical cue printed into the offline mix"
                    : "an aux's physical cue printed into the offline mix");
            }
            (*self) (pass + 1);
        });
    };
    (*next) (0);
    return std::nullopt;
}

std::optional<ScenarioResult> freezeIgnoresMixGate (ScenarioContext& ctx)
{
    static constexpr int length = 32768, blockSize = 1024;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& params = session.track (0).strip;
    auto& strip = engine.getChannelStrip (0);
    ctx.cleanup ([&engine, &session, &strip]
    {
        strip.setStemCapture (nullptr, nullptr);
        engine.setBusStemCapture (1, nullptr, nullptr);
        engine.setAuxStemCapture (0, nullptr, nullptr);
        session.recomputeRtCounters();
    });
    ctx.keep (session.oversamplingFactor); ctx.keep (params.mute);
    ctx.keep (params.auxSendDb[0]);
    for (int bus = 0; bus < Session::kNumBuses; ++bus)
    {
        ctx.keep (params.busAssign[(std::size_t) bus]);
        ctx.keep (session.bus (bus).strip.solo);
        params.busAssign[(std::size_t) bus].store (false);
        session.bus (bus).strip.solo.store (false);
    }
    session.oversamplingFactor.store (1);
    params.busAssign[1].store (true);
    params.auxSendDb[0].store (0.0f);
    const auto source = ctx.tempDir() / "freeze-gate-source.wav";
    std::vector<float> samples (length, 0.0f);
    samples[512] = 0.125f; samples[24576] = -0.25f; samples[length - 512] = 0.5f;
    if (! writeMono (source, samples)) return ScenarioResult::fail ("could not write the gated freeze source");
    placeRegion (ctx, 0, source, 0, length);
    auto reference = std::make_shared<std::optional<Rendered>>();
    auto next = std::make_shared<std::function<void (int)>>();
    std::weak_ptr<std::function<void (int)>> weakNext = next;
    *next = [&ctx, &engine, &session, &params, &strip, reference, weakNext] (int pass)
    {
        if (pass == 3) { ctx.complete (ctx.verdict()); return; }
        params.mute.store (pass == 1);
        session.bus (0).strip.solo.store (pass == 2);
        session.recomputeRtCounters();
        struct Taps
        {
            std::array<std::array<float, blockSize>, 6> audio {};
            std::array<float, 3> peaks {};
        };
        auto taps = std::make_shared<Taps>();
        strip.setStemCapture (taps->audio[0].data(), taps->audio[1].data());
        engine.setBusStemCapture (1, taps->audio[2].data(), taps->audio[3].data());
        engine.setAuxStemCapture (0, taps->audio[4].data(), taps->audio[5].data());
        auto run = std::make_shared<BounceRun>();
        run->bounce = std::make_unique<BounceEngine> (engine, session, OfflineRenderQuality::MatchPlayback);
        ctx.cleanup ([run, taps] { run->bounce.reset(); });
        run->bounce->onProgressUpdated = [taps] (float)
        {
            for (std::size_t channel = 0; channel < taps->audio.size(); ++channel)
                for (auto& sample : taps->audio[channel])
                {
                    taps->peaks[channel / 2] = std::max (taps->peaks[channel / 2], std::abs (sample));
                    sample = 0.0f;
                }
        };
        run->bounce->onFinished = [raw = run.get()] (bool ok, std::string error)
        { raw->ok = ok; raw->error = std::move (error); raw->finished.store (true, std::memory_order_release); };
        const auto out = ctx.sessionDir() / ("freeze-gate-" + std::to_string (pass) + ".wav");
        if (! run->bounce->startFreeze (0, out, length, kRate, blockSize))
        { ctx.complete (ScenarioResult::fail ("the gated freeze did not start")); return; }
        auto self = weakNext.lock();
        ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering(); },
            kRenderTimeoutMs, [&ctx, &engine, &session, &params, &strip, reference, self, run, taps, out, pass]
            {
                strip.setStemCapture (nullptr, nullptr);
                engine.setBusStemCapture (1, nullptr, nullptr);
                engine.setAuxStemCapture (0, nullptr, nullptr);
                const auto label = std::string (pass == 0 ? "reference" : pass == 1 ? "muted" : "bus-solo excluded");
                const auto audio = readBack (out);
                if (! ctx.expect (run->ok && audio.has_value(), label + ": freeze failed: " + run->error))
                { ctx.complete (ctx.verdict()); return; }
                ctx.expect (audio->info.numFrames == length && audio->peak() > 0.01f,
                            label + ": the freeze tap did not capture the complete source");
                ctx.expect (params.mute.load() == (pass == 1) && session.bus (0).strip.solo.load() == (pass == 2),
                            label + ": the render changed the mix gate");
                if (pass == 0)
                {
                    *reference = *audio;
                    ctx.expect (taps->peaks[0] > 0.01f && taps->peaks[1] > 0.01f && taps->peaks[2] > 0.01f,
                                "the reference did not exercise track, bus and aux accumulation");
                }
                else
                {
                    float difference = 0.0f;
                    const auto& expected = **reference;
                    for (std::size_t n = 0; n < std::min (audio->left.size(), expected.left.size()); ++n)
                        difference = std::max ({ difference, std::abs (audio->left[n] - expected.left[n]),
                                                              std::abs (audio->right[n] - expected.right[n]) });
                    ctx.expect (difference < 1.0e-5f, label + ": the mix gate changed pre-fader freeze samples");
                    ctx.expect (*std::max_element (taps->peaks.begin(), taps->peaks.end()) < 1.0e-8f,
                                label + ": the freeze tap leaked through the mix/bus/aux gate");
                }
                if (self) (*self) (pass + 1);
            }, "the gated freeze did not finish");
    };
    (*next) (0);
    return std::nullopt;
}

std::optional<ScenarioResult> defaultRenderRateWithoutDevice (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    const auto savedRate = session.sessionSampleRate;
    const auto lastDeviceRate = engine.getLastDeviceSampleRate();
    const bool registered = engine.isAudioCallbackRegistered();
    ctx.cleanup ([&engine, &session, savedRate, lastDeviceRate, registered]
    {
        engine.observeAudioRegistrationForScenario ({});
        session.sessionSampleRate = savedRate;
        engine.setLastDeviceSampleRateForScenario (lastDeviceRate);
        if (registered) engine.reattachAudioCallback();
        else engine.detachAudioCallback();
    });
    ctx.keep (session.oversamplingFactor);
    session.oversamplingFactor.store (2);
    auto next = std::make_shared<std::function<void (int)>>();
    std::weak_ptr<std::function<void (int)>> weakNext = next;
    *next = [&ctx, &engine, &session, weakNext] (int pass)
    {
        if (pass == 12) { ctx.complete (ctx.verdict()); return; }
        const int setting = pass / 3, kind = pass % 3;
        const double expectedRate = setting == 0 || setting == 3 ? 44100.0 : 96000.0;
        const double requestedRate = setting == 3 ? expectedRate : 0.0;
        const double savedRate = setting == 1 || setting == 3 ? 96000.0 : 44100.0;
        const double cachedRate = setting >= 2 ? 96000.0 : 0.0;
        const auto length = (std::int64_t) expectedRate;
        const auto label = std::string (kind == 0 ? "mix" : kind == 1 ? "stems" : "freeze")
                         + ", rate setting " + std::to_string (setting);
        const auto source = ctx.tempDir() / ("rate-source-" + std::to_string (pass) + ".wav");
        std::vector<float> samples ((std::size_t) length);
        for (std::int64_t n = 0; n < length; ++n)
            samples[(std::size_t) n] = 0.1f * std::sin (2.0f * kPi * 1000.0f * (float) n / (float) expectedRate);
        dusk::audio::WriteSpec spec;
        spec.sampleRate = expectedRate; spec.numChannels = 1; spec.bitsPerSample = 32;
        auto writer = dusk::audio::FileWriter::create (source, spec);
        const float* channels[] { samples.data() };
        if (writer == nullptr || ! writer->write (channels, 1, length) || ! writer->flush())
        { ctx.complete (ScenarioResult::fail ("could not write the rate fixture")); return; }
        writer.reset();
        session.track (0).regions.clear();
        placeRegion (ctx, 0, source, 0, length);
        session.sessionSampleRate = savedRate;
        engine.prepareForSelfTest (expectedRate, 1024);
        const int liveLatency = engine.getChannelStrip (0).getOversamplingLatencySamples();
        engine.setLastDeviceSampleRateForScenario (cachedRate);
        engine.reattachAudioCallback();
        engine.detachAudioCallback();
        engine.audioDeviceStopped();
        engine.reattachAudioCallback();
        if (! ctx.expect (engine.getCurrentSampleRate() <= 0.0 && engine.isAudioCallbackRegistered(),
                          label + ": the fixture still has a running device rate"))
        { ctx.complete (ctx.verdict()); return; }
        auto registration = std::make_shared<std::vector<bool>>();
        engine.observeAudioRegistrationForScenario ([registration] (bool attached) { registration->push_back (attached); });
        struct Observed
        {
            bool stayedDetached = true;
            int renderLatency = -1;
        };
        auto observed = std::make_shared<Observed>();
        auto run = std::make_shared<BounceRun>();
        const auto quality = setting == 3 ? OfflineRenderQuality::High : OfflineRenderQuality::MatchPlayback;
        run->bounce = std::make_unique<BounceEngine> (engine, session, quality);
        ctx.cleanup ([run] { run->bounce.reset(); });
        run->bounce->onProgressUpdated = [&engine, observed] (float)
        {
            observed->stayedDetached &= ! engine.isAudioCallbackRegistered();
            observed->renderLatency = engine.getChannelStrip (0).getOversamplingLatencySamples();
        };
        run->bounce->onFinished = [raw = run.get()] (bool ok, std::string error)
        { raw->ok = ok; raw->error = std::move (error); raw->finished.store (true, std::memory_order_release); };
        const auto out = ctx.sessionDir() / ("device-less-rate-" + std::to_string (pass) + ".wav");
        auto output = out;
        const auto mode = kind == 0 ? BounceEngine::Mode::MasterMix : BounceEngine::Mode::Stems;
        if (kind == 1)
        {
            const auto targets = BounceEngine::collectStemTargets (session, out);
            if (! ctx.expect (targets.size() == 1, "the rate fixture did not name one stem"))
            { ctx.complete (ctx.verdict()); return; }
            output = targets.front().file;
        }
        const bool started = kind == 2 ? run->bounce->startFreeze (0, out, length, requestedRate, 1024)
            : run->bounce->start (out, requestedRate, 1024, 0.0, mode);
        if (! ctx.expect (started, label + ": render did not start")) { ctx.complete (ctx.verdict()); return; }
        auto self = weakNext.lock();
        ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering(); },
            kRenderTimeoutMs, [&ctx, &engine, &session, registration, observed, run, self, output, pass, setting,
                               expectedRate, savedRate, cachedRate, length, liveLatency, label]
            {
                engine.observeAudioRegistrationForScenario ({});
                ctx.expect (run->ok, label + ": render failed: " + run->error);
                ctx.expect (observed->stayedDetached && engine.isAudioCallbackRegistered()
                            && *registration == std::vector<bool> { false, true },
                            label + ": callback registration was not restored");
                ctx.expect (session.sessionSampleRate == savedRate && engine.getLastDeviceSampleRate() == cachedRate,
                            label + ": the render changed the session/device rate fallback");
                ctx.expect (setting == 3 ? observed->renderLatency > liveLatency : observed->renderLatency == liveLatency,
                            label + ": the render used the wrong quality");
                engine.prepareForSelfTest (expectedRate, ScenarioContext::kBlockSize);
                ctx.expect (session.oversamplingFactor.load() == 2
                            && engine.getChannelStrip (0).getOversamplingLatencySamples() == liveLatency,
                            label + ": render quality was not restored");
                const auto audio = readBack (output);
                if (ctx.expect (audio.has_value(), label + ": output is unreadable"))
                {
                    ctx.expect (std::abs (audio->info.sampleRate - expectedRate) < 0.5,
                                label + ": default render ignored the timeline rate");
                    ctx.expect (audio->info.numFrames == length, label + ": timeline frame length changed");
                    const auto begin = (std::size_t) length / 4, end = 3 * (std::size_t) length / 4;
                    int crossings = 0;
                    for (auto n = begin + 1; n < end && n < audio->left.size(); ++n)
                        if (audio->left[n - 1] <= 0.0f && audio->left[n] > 0.0f) ++crossings;
                    const double frequency = (double) crossings * expectedRate / (double) (end - begin);
                    ctx.note (label + ": tone " + std::to_string (frequency) + " Hz, header "
                              + std::to_string (audio->info.sampleRate));
                    ctx.expect (audio->peak() > 0.01f && std::abs (frequency - 1000.0) < 5.0,
                                label + ": the rendered tone/timeline duration changed");
                }
                if (self) (*self) (pass + 1);
            }, "the device-less rate render did not finish");
    };
    (*next) (0);
    return std::nullopt;
}

// A channel armed with PRINT in RECORDING has the settings it records with on
// it. A render is of the mix, so it goes through the ones the channel is mixed
// with, and the channel gets the others back after it.
std::optional<ScenarioResult> armedToPrintRendersTheMix (ScenarioContext& ctx)
{
    static constexpr int kLength = 24000;
    static constexpr float kLevel = 0.125f;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (0);
    auto& strip = track.strip;
    ctx.cleanup ([&engine, stage = engine.getStage()] { engine.setStage (stage); });
    ctx.cleanup ([&strip, was = StripSettings (strip)] { was.putOn (strip); });
    ctx.keep (track.printEffects);
    ctx.keep (session.deviceCaptureChannels);
    const auto source = ctx.tempDir() / "printed-source.wav";
    if (! writeMono (source, sine (1000.0f, kLevel, kLength)))
        return ScenarioResult::fail ("could not write the printed take");
    placeRegion (ctx, 0, source, 0, kLength);
    track.stripSettingsId = newStripSettingsId();
    track.regions.front().provenance.printed = true;
    track.regions.front().provenance.stripSettings = track.stripSettingsId;

    engine.setStage (AudioEngine::Stage::Recording);
    track.printEffects.store (true);
    strip.phaseInvert.store (true);
    engine.settleStripSettings();
    if (! ctx.expect (track.settingsAside.has_value() && ! strip.phaseInvert.load(),
                      "the channel of a printed take did not come up clean"))
        return ctx.verdict();
    strip.setEqFreq (ChannelStripParams::EqFreq::Lm, 1000.0f);
    strip.lmGainDb.store (9.0f);
    strip.eqEnabled.store (true);

    // Session refuses to arm a track past the capture width, and the engine
    // disarms one when a render hands the device back. The default device may
    // have no input at all.
    const auto arm = [&engine, &session] (bool on)
    {
        session.deviceCaptureChannels.store (1);
        session.setTrackArmed (0, on);
        engine.settleStripSettings();
    };

    auto disarmed = std::make_shared<Rendered>();
    auto next = std::make_shared<std::function<void (int)>>();
    std::weak_ptr<std::function<void (int)>> weakNext = next;
    *next = [&ctx, &engine, &session, &track, &strip, disarmed, weakNext, arm] (int pass)
    {
        if (pass == 6) { ctx.complete (ctx.verdict()); return; }
        const int kind = pass / 2;
        const bool armed = pass % 2 != 0;
        const auto label = std::string (kind == 0 ? "mix" : kind == 1 ? "stem" : "freeze")
                         + (armed ? ", armed" : ", disarmed");
        arm (armed);
        ctx.expect (strip.phaseInvert.load() == armed, label + ": the channel has the wrong settings before the render");
        const auto out = ctx.sessionDir() / ("armed-render-" + std::to_string (pass) + ".wav");
        auto output = out;
        if (kind == 1)
        {
            const auto targets = BounceEngine::collectStemTargets (session, out);
            if (! ctx.expect (targets.size() == 1, "the fixture did not name one stem"))
            { ctx.complete (ctx.verdict()); return; }
            output = targets.front().file;
        }
        auto run = std::make_shared<BounceRun>();
        run->bounce = std::make_unique<BounceEngine> (engine, session, OfflineRenderQuality::MatchPlayback);
        ctx.cleanup ([run] { run->bounce.reset(); });
        run->bounce->onFinished = [raw = run.get()] (bool ok, std::string error)
        { raw->ok = ok; raw->error = std::move (error); raw->finished.store (true, std::memory_order_release); };
        const bool started = kind == 2 ? run->bounce->startFreeze (0, out, kLength, kRate, 1024)
            : run->bounce->start (out, kRate, 1024, 0.0, kind == 0 ? BounceEngine::Mode::MasterMix : BounceEngine::Mode::Stems);
        if (! ctx.expect (started, label + ": the render did not start")) { ctx.complete (ctx.verdict()); return; }
        auto self = weakNext.lock();
        ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering(); },
            kRenderTimeoutMs, [&ctx, &track, &strip, disarmed, run, self, output, armed, label, pass, arm]
            {
                ctx.expect (run->ok, label + ": the render failed: " + run->error);
                ctx.expect (! track.recordingSettingsOnStrip, label + ": the render ran on the recording settings");
                arm (armed);
                ctx.expect (strip.phaseInvert.load() == armed, label + ": the channel did not get its settings back");
                const auto audio = readBack (output);
                if (ctx.expect (audio.has_value(), label + ": the file is missing"))
                {
                    // A mix has the pan law's 3 dB off it.
                    const float lift = audio->peak() / (pass / 2 == 2 ? kLevel : kLevel * 0.70710678f);
                    ctx.note (label + ": the take is up by " + std::to_string (lift));
                    ctx.expect (lift > 2.0f, label + ": the mixing EQ is not in the file");
                    if (! armed) *disarmed = *audio;
                    float difference = audio->left.size() == disarmed->left.size() ? 0.0f : 1.0f;
                    for (std::size_t n = 0; n < std::min (audio->left.size(), disarmed->left.size()); ++n)
                        difference = std::max (difference, std::abs (audio->left[n] - disarmed->left[n]));
                    ctx.expect (difference < 1.0e-6f, label + ": the file is not the one a disarmed channel gives");
                }
                if (self) (*self) (pass + 1);
            }, "a render of a channel armed to print never finished");
    };
    (*next) (0);
    return std::nullopt;
}

// ------------------------------------------------------ a refused target

std::optional<std::string> fileBytes (const std::filesystem::path& path)
{
    std::FILE* file = std::fopen (path.u8string().c_str(), "rb");
    if (file == nullptr) return std::nullopt;
    std::string bytes;
    char chunk[4096];
    for (std::size_t got; (got = std::fread (chunk, 1, sizeof (chunk), file)) > 0;)
        bytes.append (chunk, got);
    std::fclose (file);
    return bytes;
}

bool writeBytes (const std::filesystem::path& path, const std::string& bytes)
{
    std::FILE* file = std::fopen (path.u8string().c_str(), "wb");
    if (file == nullptr) return false;
    const bool wrote = std::fwrite (bytes.data(), 1, bytes.size(), file) == bytes.size();
    return std::fclose (file) == 0 && wrote;
}

// Renames a file as long and as old as `file` over it, as a copy put back from a
// backup or a second render of the same second is. Returns what is there now.
std::optional<std::string> putAnotherInPlaceOf (const std::filesystem::path& file)
{
    namespace fs = std::filesystem;
    std::error_code error;
    const auto written = fs::last_write_time (file, error);
    if (error) return std::nullopt;
    const std::string bytes (static_cast<std::size_t> (fs::file_size (file, error)), '#');
    const auto other = fs::path (file).concat (".other");
    if (error || ! writeBytes (other, bytes)) return std::nullopt;
    fs::last_write_time (other, written, error);
    if (! error) fs::rename (other, file, error);
    return error ? std::nullopt : std::optional<std::string> (bytes);
}

// An existing file in a writable folder that this user cannot open for
// writing. False when the file modes are not enforced (root), so there is
// nothing to refuse.
bool makeRefusedTarget (ScenarioContext& ctx, const std::filesystem::path& path, const std::string& bytes)
{
    if (! writeBytes (path, bytes)) return false;
    namespace fs = std::filesystem;
    std::error_code fsError;
    fs::permissions (path, fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read,
                     fs::perm_options::replace, fsError);
    ctx.cleanup ([path]
    {
        std::error_code ignored;
        fs::permissions (path, fs::perms::owner_write, fs::perm_options::add, ignored);
    });
    std::FILE* probe = std::fopen (path.u8string().c_str(), "r+b");
    if (probe == nullptr) return true;
    std::fclose (probe);
    return false;
}

// The reason a refused open reports, as the platform words it.
bool namesRefusal (const std::string& error, const std::filesystem::path& target)
{
    const auto prefix = "Could not write " + target.filename().u8string() + ": ";
   #ifdef _WIN32
    return error.rfind (prefix, 0) == 0 && error.size() > prefix.size();
   #else
    return error == prefix + std::generic_category().message (EACCES);
   #endif
}

// A render whose target exists but cannot be opened leaves it byte for byte and
// says why: a Mixdown, an MP3 bounce, a master export, a stem set refused at its
// third stem, which leaves the other stems as they were too, and a freeze.
std::optional<ScenarioResult> refusedTargetLeftAsItWas (ScenarioContext& ctx)
{
    static constexpr int kLength = 4800;
    const auto source = ctx.tempDir() / "tone.wav";
    if (! writeMono (source, sine (440.0f, 0.25f, kLength)))
        return ScenarioResult::fail ("could not write the source take");
    for (int t = 0; t < 4; ++t)
        placeRegion (ctx, t, source, 0, kLength);

    const std::string previous = "the previous render, kept byte for byte";
    const auto mixdown = ctx.sessionDir() / "mixdown.wav";
    if (! makeRefusedTarget (ctx, mixdown, previous))
        return ScenarioResult::skip ("file modes are not enforced for this user, so no open is refused");

    const auto stemDir = ctx.sessionDir() / "stems";
    std::error_code fsError;
    std::filesystem::create_directories (stemDir, fsError);
    const auto base = stemDir / "song.wav";
    std::vector<std::filesystem::path> stems;
    for (const auto& target : BounceEngine::collectStemTargets (ctx.session(), base))
        stems.push_back (target.file);
    if (stems.size() != 4)
        return ScenarioResult::fail ("expected four track stems, got " + std::to_string (stems.size()));
    // Stem 1 is new, stem 2 has an earlier file, stem 3 refuses, stem 4 is never reached.
    if (! writeBytes (stems[1], previous) || ! makeRefusedTarget (ctx, stems[2], previous)
        || ! writeBytes (stems[3], previous))
        return ScenarioResult::fail ("could not lay out the previous stems");

    const auto freezeTarget = ctx.tempDir() / "freeze_track01.wav";
    if (! makeRefusedTarget (ctx, freezeTarget, previous))
        return ScenarioResult::fail ("could not lay out the previous freeze file");

    auto keptAsItWas = [&ctx, previous] (const std::filesystem::path& path, const std::string& what)
    {
        const auto bytes = fileBytes (path);
        ctx.expect (bytes.has_value(), what + " was deleted");
        ctx.expect (! bytes.has_value() || *bytes == previous, what + " was changed");
    };

    auto freezeLeg = [&ctx, freezeTarget, keptAsItWas]
    {
        auto run = std::make_shared<BounceRun>();
        run->bounce = std::make_unique<BounceEngine> (ctx.engine(), ctx.session());
        ctx.cleanup ([run] { run->bounce.reset(); });
        run->bounce->onFinished = [raw = run.get()] (bool ok, std::string error)
        {
            raw->ok = ok;
            raw->error = std::move (error);
            raw->finished.store (true, std::memory_order_release);
        };
        if (! ctx.expect (run->bounce->startFreeze (0, freezeTarget, kLength, kRate),
                          "the freeze render did not start"))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire)
                                      && ! run->bounce->isRendering(); },
                       kRenderTimeoutMs,
                       [&ctx, run, freezeTarget, keptAsItWas]
                       {
                           ctx.note ("freeze: " + run->error);
                           ctx.expect (! run->ok, "a freeze onto a refused file reported success");
                           ctx.expect (namesRefusal (run->error, freezeTarget),
                                       "the freeze error does not say why: " + run->error);
                           keptAsItWas (freezeTarget, "the refused freeze file");
                           ctx.complete (ctx.verdict());
                       },
                       "the freeze render never finished");
    };

    Render stemRender;
    stemRender.mode = BounceEngine::Mode::Stems;
    stemRender.tailSeconds = 0.1;
    auto stemsLeg = [&ctx, base, stems, stemRender, keptAsItWas, freezeLeg]
    {
        renderThen (ctx, base, stemRender, [&ctx, stems, keptAsItWas, freezeLeg] (bool ok, const std::string& error)
        {
            ctx.note ("stems: " + error);
            ctx.expect (! ok, "a stem bounce with a refused stem reported success");
            ctx.expect (namesRefusal (error, stems[2]), "the stem error does not say why: " + error);
            std::error_code existsError;
            ctx.expect (! std::filesystem::exists (stems[0], existsError),
                        "a stem of the refused set was left behind");
            keptAsItWas (stems[1], "the stem before the refused one");
            keptAsItWas (stems[2], "the refused stem");
            keptAsItWas (stems[3], "the stem after the refused one");
            freezeLeg();
        });
    };

    auto masterLeg = [&ctx, source, previous, keptAsItWas, stemsLeg]
    {
        auto& player = ctx.engine().getMasteringPlayer();
        const auto master = ctx.sessionDir() / "master.wav";
        if (! player.loadFile (source) || ! makeRefusedTarget (ctx, master, previous))
        {
            ctx.complete (ScenarioResult::fail ("could not load the mix or lay out the previous master"));
            return;
        }
        ctx.cleanup ([&player] { player.unloadFile(); });
        Render render;
        render.mode = BounceEngine::Mode::MasteringChain;
        render.tailSeconds = 0.1;
        renderThen (ctx, master, render, [&ctx, &player, master, keptAsItWas, stemsLeg] (bool ok, const std::string& error)
        {
            ctx.note ("master export: " + error);
            ctx.expect (! ok, "a master export onto a refused file reported success");
            ctx.expect (namesRefusal (error, master), "the master export error does not say why: " + error);
            keptAsItWas (master, "the refused master");
            player.unloadFile();
            stemsLeg();
        });
    };

    auto mp3Leg = [&ctx, previous, keptAsItWas, masterLeg]
    {
       #if DUSKSTUDIO_HAS_LAME
        const auto mp3 = ctx.sessionDir() / "mix.mp3";
        if (! makeRefusedTarget (ctx, mp3, previous))
        {
            ctx.complete (ScenarioResult::fail ("could not lay out the previous MP3"));
            return;
        }
        Render render;
        render.format = BounceEngine::Format::Mp3;
        render.tailSeconds = 0.1;
        renderThen (ctx, mp3, render, [&ctx, mp3, keptAsItWas, masterLeg] (bool ok, const std::string& error)
        {
            ctx.note ("mp3: " + error);
            ctx.expect (! ok, "an MP3 bounce onto a refused file reported success");
            ctx.expect (namesRefusal (error, mp3), "the MP3 error does not say why: " + error);
            keptAsItWas (mp3, "the refused MP3");
            masterLeg();
        });
       #else
        (void) previous;
        (void) keptAsItWas;
        ctx.note ("mp3: built without the MP3 encoder, leg not run");
        masterLeg();
       #endif
    };

    Render mixRender;
    mixRender.tailSeconds = 0.1;
    renderThen (ctx, mixdown, mixRender, [&ctx, mixdown, keptAsItWas, mp3Leg] (bool ok, const std::string& error)
    {
        ctx.note ("mixdown: " + error);
        ctx.expect (! ok, "a Mixdown onto a refused file reported success");
        ctx.expect (namesRefusal (error, mixdown), "the Mixdown error does not say why: " + error);
        keptAsItWas (mixdown, "the refused mixdown.wav");
        mp3Leg();
    });
    return std::nullopt;
}

// ------------------------------------------- a render over an earlier file

// Makes every file write in the process fail from fill() until clear(), as a
// full disk does.
class FullDisk
{
public:
    ~FullDisk() { clear(); }

    void fill() noexcept
    {
       #if ! defined (_WIN32)
        if (full.load() || ::getrlimit (RLIMIT_FSIZE, &before) != 0) return;
        handler = std::signal (SIGXFSZ, SIG_IGN);
        auto none = before;
        none.rlim_cur = 0;
        full.store (::setrlimit (RLIMIT_FSIZE, &none) == 0);
       #endif
    }

    void clear() noexcept
    {
       #if ! defined (_WIN32)
        if (! full.exchange (false)) return;
        ::setrlimit (RLIMIT_FSIZE, &before);
        std::signal (SIGXFSZ, handler);
       #endif
    }

    bool isFull() const noexcept { return full.load(); }

private:
    std::atomic<bool> full { false };
   #if ! defined (_WIN32)
    struct rlimit before {};
    void (*handler) (int) = SIG_DFL;
   #endif
};

enum class Ending { Finished, Cancelled, DiskFull, DiskFullAtTheEnd, StemTaken, TakenAtTheStart, Redirected,
                    LinkDeleted, TargetDeleted, Deleted, LinkedAway, Swapped };

struct OverwriteLeg
{
    std::string label;
    Render render;
    Ending ending;
};

std::vector<OverwriteLeg> overwriteLegs (std::int64_t length)
{
    using Mode = BounceEngine::Mode;
    using Format = BounceEngine::Format;
    std::vector<std::pair<std::string, Render>> kinds;
    const auto addKind = [&kinds, length] (const char* name, Mode mode, Format format, bool realtime)
    {
        Render render;
        render.mode = mode;
        render.format = format;
        render.tailSeconds = 0.1;
        render.quality = OfflineRenderQuality::MatchPlayback;
        render.realtime = realtime;
        render.freezeSamples = length;
        kinds.emplace_back (name, render);
    };
    addKind ("WAV mix", Mode::MasterMix, Format::Wav, false);
   #if DUSKSTUDIO_HAS_LAME
    addKind ("MP3 mix", Mode::MasterMix, Format::Mp3, false);
   #endif
    addKind ("stems", Mode::Stems, Format::Wav, false);
    addKind ("freeze", Mode::FreezeTrack, Format::Wav, false);
    addKind ("realtime mix", Mode::MasterMix, Format::Wav, true);
    addKind ("realtime stems", Mode::Stems, Format::Wav, true);

    std::vector<OverwriteLeg> legs;
    for (const auto& [name, render] : kinds)
    {
        legs.push_back ({ name + ", cancelled", render, Ending::Cancelled });
       #if ! defined (_WIN32)
        legs.push_back ({ name + ", disk full part way", render, Ending::DiskFull });
        legs.push_back ({ name + ", disk full at the end", render, Ending::DiskFullAtTheEnd });
        if (render.mode == Mode::MasterMix && render.format == Format::Wav && ! render.realtime)
        {
            legs.push_back ({ name + ", link redirected during render", render, Ending::Redirected });
            legs.push_back ({ name + ", link and its file deleted meanwhile", render, Ending::LinkDeleted });
            legs.push_back ({ name + ", the file a link leads to deleted meanwhile", render, Ending::TargetDeleted });
            legs.push_back ({ name + ", the earlier file made a link to nothing", render, Ending::LinkedAway });
        }
       #endif
        if (render.mode == Mode::Stems)
            legs.push_back ({ name + ", a stem's name taken meanwhile", render, Ending::StemTaken });
        if (render.mode != Mode::FreezeTrack)
            legs.push_back ({ name + ", a name taken before the worker ran", render, Ending::TakenAtTheStart });
        if (! render.realtime && render.mode != Mode::FreezeTrack)
        {
            legs.push_back ({ name + ", the earlier file deleted meanwhile", render, Ending::Deleted });
            legs.push_back ({ name + ", another as long and as old put in its place", render, Ending::Swapped });
        }
        legs.push_back ({ name + ", finished", render, Ending::Finished });
    }
    return legs;
}

// A render over an earlier file takes its place only once it is complete, and a
// stem set only when every stem can. Cancelled, out of disk space part way or as
// the file is finished, or kept from placing one stem, it leaves every earlier
// file byte for byte and nothing of its own. A file that was not there when it
// was started, which nobody was asked about, stops it, and so do one as long and as
// old as the file it was started over and a link in that one's place. One deleted
// while the render ran frees its name. A freeze writes to a new name, so an
// unfinished one leaves no file.
std::optional<ScenarioResult> unfinishedRenderKeepsPrevious (ScenarioContext& ctx)
{
    static constexpr int kLength = 24000;
    const auto source = ctx.tempDir() / "tone.wav";
    if (! writeMono (source, sine (440.0f, 0.25f, kLength)))
        return ScenarioResult::fail ("could not write the source take");
    placeRegion (ctx, 0, source, 0, kLength);
    placeRegion (ctx, 1, source, 0, kLength);

    const auto legs = std::make_shared<const std::vector<OverwriteLeg>> (overwriteLegs (kLength));
    const auto disk = std::make_shared<FullDisk>();
    ctx.cleanup ([disk] { disk->clear(); });

    auto next = std::make_shared<std::function<void (std::size_t)>>();
    std::weak_ptr<std::function<void (std::size_t)>> weakNext = next;
    *next = [&ctx, legs, disk, weakNext] (std::size_t index)
    {
        if (index == legs->size()) { ctx.complete (ctx.verdict()); return; }
        const auto& leg = (*legs)[index];
        const auto ending = leg.ending;
        const auto label = leg.label;
        const bool freeze = leg.render.mode == BounceEngine::Mode::FreezeTrack;
        const bool realtime = leg.render.realtime;
        const bool mp3 = leg.render.format == BounceEngine::Format::Mp3;

        const std::string earlier = "an earlier render, kept byte for byte";
        const auto folder = ctx.sessionDir() / ("render-" + std::to_string (index));
        std::error_code folderError;
        std::filesystem::create_directories (folder, folderError);
        const auto out = folder / (mp3 ? "song.mp3" : "song.wav");
        std::vector<std::filesystem::path> outputs { out };
        const bool linked = ending == Ending::Redirected || ending == Ending::LinkDeleted || ending == Ending::TargetDeleted;
        if (linked)
        {
            outputs.front() = folder / "original.wav";
            std::filesystem::create_symlink (outputs.front(), out, folderError);
            if (! ctx.expect (! folderError, label + ": " + folderError.message()))
            {
                ctx.complete (ctx.verdict());
                return;
            }
        }
        if (leg.render.mode == BounceEngine::Mode::Stems)
        {
            outputs.clear();
            for (const auto& target : BounceEngine::collectStemTargets (ctx.session(), out))
                outputs.push_back (target.file);
        }
        const auto taken = outputs.back();
        const bool takesName = ending == Ending::StemTaken || ending == Ending::TakenAtTheStart;
        for (const auto& output : outputs)
            if (! freeze && ! (takesName && output == taken)
                && ! ctx.expect (writeBytes (output, earlier), label + ": could not lay out the earlier file"))
            {
                ctx.complete (ctx.verdict());
                return;
            }

        auto run = startRender (ctx, out, leg.render, [ending, taken, earlier]
        {
            if (ending == Ending::TakenAtTheStart) writeBytes (taken, earlier);
        },
        [ending, disk, taken, earlier, out] (BounceEngine& bounce, float progress)
        {
            if (progress <= 0.0f) return;
            std::error_code ignored;
            if (ending == Ending::Cancelled) bounce.cancel();
            if (ending == Ending::DiskFull || (ending == Ending::DiskFullAtTheEnd && progress >= 1.0f)) disk->fill();
            if (ending == Ending::StemTaken && ! std::filesystem::exists (taken, ignored)) writeBytes (taken, earlier);
            if ((ending == Ending::Deleted || ending == Ending::TargetDeleted) && fileBytes (taken) == earlier)
                std::filesystem::remove (taken, ignored);
            if (ending == Ending::LinkedAway && fileBytes (taken) == earlier)
            {
                std::filesystem::remove (taken, ignored);
                std::filesystem::create_symlink (taken.parent_path() / "nowhere.wav", taken, ignored);
            }
            if (ending == Ending::Swapped && fileBytes (taken) == earlier) putAnotherInPlaceOf (taken);
            if (ending == Ending::LinkDeleted && fileBytes (out) == earlier)
            {
                std::filesystem::remove (out, ignored);
                std::filesystem::remove (taken, ignored);
            }
            if (ending == Ending::Redirected && std::filesystem::equivalent (out, taken, ignored))
            {
                const auto other = out.parent_path() / "other.wav";
                writeBytes (other, "other mix");
                std::filesystem::remove (out, ignored);
                std::filesystem::create_symlink (other, out, ignored);
            }
        });
        if (run == nullptr) return;

        auto self = weakNext.lock();
        ctx.waitUntil ([&ctx, run, realtime]
        {
            if (realtime) ctx.pump (8);
            return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering();
        }, kRenderTimeoutMs,
        [&ctx, self, run, disk, index, ending, label, freeze, mp3, earlier, folder, outputs, taken]
        {
            const bool wasFull = disk->isFull();
            disk->clear();
            ctx.note (label + ": " + (run->ok ? "finished" : run->error));

            const bool finished = ending == Ending::Finished || ending == Ending::Deleted
                               || ending == Ending::LinkDeleted || ending == Ending::TargetDeleted;
            ctx.expect (run->ok == finished, label + ": reported " + (run->ok ? "success" : "'" + run->error + "'"));
            if (ending == Ending::Cancelled)
                ctx.expect (run->error == BounceEngine::kCancelledError && run->bounce->getRenderedSamples() > 0,
                            label + ": did not cancel after writing samples: '" + run->error + "'");
            if (ending == Ending::DiskFull || ending == Ending::DiskFullAtTheEnd)
                ctx.expect (wasFull && ! run->error.empty() && run->error != BounceEngine::kCancelledError,
                            label + ": did not report the full disk: '" + run->error + "'");
            if (ending == Ending::StemTaken || ending == Ending::Swapped || ending == Ending::LinkedAway)
                ctx.expect (run->error.rfind ("Could not replace " + taken.filename().u8string() + ": ", 0) == 0,
                            label + ": did not name the file it kept: '" + run->error + "'");
            if (ending == Ending::TakenAtTheStart)
                ctx.expect (run->error.rfind ("Could not write " + taken.filename().u8string() + ": ", 0) == 0,
                            label + ": did not name the file: '" + run->error + "'");

            if (ending == Ending::Redirected)
                ctx.expect (fileBytes (folder / "song.wav") == "other mix", label + ": the new target changed");
            const int expectedFiles = ending == Ending::Redirected ? 3 : ending == Ending::TargetDeleted ? 2
                                    : freeze && ! finished ? 0 : (int) outputs.size();
            ctx.expect (filesIn (folder) == expectedFiles,
                        label + ": left " + std::to_string (filesIn (folder)) + " files in the folder");
            for (const auto& written : outputs)
            {
                // The name that was asked for, with nothing left of where the link led.
                const auto output = ending == Ending::LinkDeleted ? folder / "song.wav" : written;
                const auto name = output.filename().u8string();
                const auto bytes = fileBytes (output);
                if (! finished)
                {
                    const auto kept = ending == Ending::Swapped && output == taken ? std::string (earlier.size(), '#') : earlier;
                    ctx.expect (freeze || ending == Ending::LinkedAway ? ! bytes : bytes == kept, label + ": did not leave " + name + " as it was");
                    continue;
                }
                if (mp3)
                {
                    ctx.expect (bytes && bytes->size() > 1000 && bytes->find ("Info") != std::string::npos,
                                label + ": the MP3 header was not finalized");
                    continue;
                }
                const auto audio = readBack (output);
                ctx.expect (audio && audio->info.numFrames >= kLength && audio->peak() > 0.01f,
                            label + ": " + name + " lost its duration or samples");
            }
            if (self) (*self) (index + 1);
        }, label + ": the render never finished");
    };
    (*next) (0);
    return std::nullopt;
}

// A render replaces the file it was started over and nothing else. One another
// program changed or put there since the name was chosen stops it, and so does a
// link that has come to lead to the loaded mix, that leads nowhere, or that
// leads two stems to one file. No render replaces a take a track plays. Every
// file stays as it was.
std::optional<ScenarioResult> replacesOnlyTheFileItWasStartedOver (ScenarioContext& ctx)
{
    namespace fs = std::filesystem;
    static constexpr int kLength = 4800;
    const auto mix = ctx.tempDir() / "loaded-mix.wav";
    auto& player = ctx.engine().getMasteringPlayer();
    if (! writeMono (mix, sine (220.0f, 0.2f, kLength)) || ! player.loadFile (mix))
        return ScenarioResult::fail ("could not lay out the mix");
    ctx.cleanup ([&player] { player.unloadFile(); });
    const auto take = ctx.sessionDir() / "takes" / "take.wav";
    std::error_code error;
    fs::create_directories (take.parent_path(), error);
    if (! writeMono (take, sine (330.0f, 0.2f, kLength)))
        return ScenarioResult::fail ("could not lay out the take");
    for (int t = 0; t < 3; ++t)
        placeRegion (ctx, t, t == 2 ? take : mix, 0, kLength);
    const auto mixBytes = *fileBytes (mix);
    const auto takeBytes = *fileBytes (take);

    const std::string earlier = "an earlier render, kept byte for byte";
    const std::string foreign = "what another program wrote there";
    struct Leg
    {
        std::string label;
        BounceEngine::Mode mode;
        RenderDestination out;
        std::string refusal;
        std::vector<std::pair<fs::path, std::string>> kept;
        std::optional<std::vector<BounceEngine::StemDestination>> stems {};   // as they were chosen
    };
    auto legs = std::make_shared<std::vector<Leg>>();
    const auto folderFor = [&ctx, &error] (const char* name)
    {
        const auto folder = ctx.sessionDir() / name;
        fs::create_directories (folder, error);
        return folder;
    };
    using Mode = BounceEngine::Mode;

    const auto changed = folderFor ("changed") / "bounce.wav";
    writeBytes (changed, earlier);
    legs->push_back ({ "a file changed since it was chosen", Mode::MasterMix, changed,
                       "Could not write bounce.wav: the file there has changed since you chose it",
                       { { changed, foreign } } });
    writeBytes (changed, foreign);

    for (const auto mode : { Mode::MasterMix, Mode::MasteringChain, Mode::Stems })
    {
        const auto swapped = folderFor (("swapped-" + std::to_string ((int) mode)).c_str()) / "song.wav";
        const auto stems = mode == Mode::Stems ? BounceEngine::collectStemTargets (ctx.session(), swapped)
                                               : std::vector<BounceEngine::StemDestination> {};
        const auto file = stems.empty() ? swapped : stems.back().file;
        writeBytes (file, earlier);
        Leg leg { "another file as long and as old as the one chosen, mode " + std::to_string ((int) mode), mode, swapped,
                  "Could not write " + file.filename().u8string() + ": the file there has changed since you chose it", {} };
        if (mode == Mode::Stems) leg.stems = BounceEngine::collectStemTargets (ctx.session(), swapped);
        const auto other = putAnotherInPlaceOf (file);
        if (! ctx.expect (other && *other != earlier, leg.label + ": could not put it there")) return ctx.verdict();
        leg.kept = { { file, *other } };
        legs->push_back (std::move (leg));
    }

    const auto appeared = folderFor ("appeared") / "bounce.wav";
    legs->push_back ({ "a file put there since the name was chosen", Mode::MasterMix, appeared,
                       "Could not write bounce.wav: " + std::make_error_code (std::errc::file_exists).message(),
                       { { appeared, foreign } } });
    writeBytes (appeared, foreign);

    for (const auto mode : { Mode::MasterMix, Mode::MasteringChain })
        legs->push_back ({ mode == Mode::MasterMix ? "a mix over a take it plays" : "a master over a track's take",
                           mode, take, "Could not write take.wav: a track of this session plays it",
                           { { take, takeBytes } } });

    const auto links = folderFor ("links");
    fs::create_symlink (mix, links / "probe", error);
    if (error)
        ctx.note ("this account cannot make symbolic links, so the legs that need them are not run");
    else
    {
        const auto redirected = folderFor ("redirected") / "master.wav";
        writeBytes (redirected, earlier);
        const RenderDestination master (redirected);
        fs::remove (redirected, error);
        fs::create_symlink (mix, redirected, error);
        legs->push_back ({ "a master whose name has become a link to the mix", Mode::MasteringChain, master,
                           "Could not write master.wav: the file there has changed since you chose it",
                           { { mix, mixBytes }, { redirected, mixBytes } } });

        const auto ontoMix = folderFor ("onto-mix") / "master.wav";
        fs::create_symlink (mix, ontoMix, error);
        legs->push_back ({ "a master over the mix it is rendered from", Mode::MasteringChain, ontoMix,
                           "Could not write master.wav: it is the mix the master is rendered from",
                           { { mix, mixBytes }, { ontoMix, mixBytes } } });

        const auto ontoTake = folderFor ("onto-take") / "bounce.wav";
        fs::create_symlink (take, ontoTake, error);
        legs->push_back ({ "a mix over a link to a take", Mode::MasterMix, ontoTake,
                           "Could not write bounce.wav: a track of this session plays it",
                           { { take, takeBytes }, { ontoTake, takeBytes } } });

        const auto dangling = folderFor ("dangling") / "bounce.wav";
        fs::create_symlink (dangling.parent_path() / "gone.wav", dangling, error);
        legs->push_back ({ "a link that leads nowhere", Mode::MasterMix, dangling,
                           "Could not write bounce.wav: it is a link to a file that is not there", {} });

        const auto base = folderFor ("shared-stem") / "song.wav";
        const auto stems = BounceEngine::collectStemTargets (ctx.session(), base);
        if (stems.size() != 3)
            return ScenarioResult::fail ("expected three track stems, got " + std::to_string (stems.size()));
        writeBytes (stems[0].file, earlier);
        fs::create_symlink (stems[0].file, stems[1].file, error);
        writeBytes (stems[2].file, foreign);
        legs->push_back ({ "two stems that lead to one file", Mode::Stems, base,
                           "Could not write " + stems[1].file.filename().u8string() + ": it leads to the same file as "
                               + stems[0].file.filename().u8string(),
                           { { stems[0].file, earlier }, { stems[1].file, earlier }, { stems[2].file, foreign } } });
    }

    auto next = std::make_shared<std::function<void (std::size_t)>>();
    std::weak_ptr<std::function<void (std::size_t)>> weakNext = next;
    ctx.cleanup ([next] {});
    *next = [&ctx, legs, weakNext] (std::size_t index)
    {
        if (index == legs->size()) { ctx.complete (ctx.verdict()); return; }
        const auto& leg = (*legs)[index];
        Render render;
        render.mode = leg.mode;
        render.tailSeconds = 0.1;
        render.stems = leg.stems;
        const auto folder = leg.out.file.parent_path();
        const int before = filesIn (folder);
        renderThen (ctx, leg.out, render,
            [&ctx, legs, index, folder, before, advance = weakNext.lock()] (bool ok, const std::string& reason)
            {
                const auto& ended = (*legs)[index];
                ctx.expect (! ok, ended.label + ": reported success");
                ctx.expect (reason == ended.refusal, ended.label + ": reported '" + reason + "'");
                ctx.expect (filesIn (folder) == before, ended.label + ": left a file of its own");
                for (const auto& [file, bytes] : ended.kept)
                    ctx.expect (fileBytes (file) == bytes, ended.label + ": changed " + file.filename().u8string());
                (*advance) (index + 1);
            });
    };
    (*next) (0);
    return std::nullopt;
}

// A render stops over a take whose file is gone or stops reading part way, and
// the earlier file stays. One that does not play the take finishes.
std::optional<ScenarioResult> stopsOverATakeItCannotRead (ScenarioContext& ctx)
{
    namespace fs = std::filesystem;
    // Longer than a reader's window, so that a render has to go back to the file.
    static constexpr int kLength = 3 * dusk::audio::BufferedFileReader::kDefaultWindowFrames;
    const auto kept = ctx.tempDir() / "kept.wav";
    const auto lost = ctx.tempDir() / "lost.wav";
    const auto samples = sine (440.0f, 0.25f, kLength);
    if (! writeMono (kept, samples) || ! writeMono (lost, samples))
        return ScenarioResult::fail ("could not write the takes");
    placeRegion (ctx, 0, lost, 0, kLength);
    placeRegion (ctx, 1, kept, 0, kLength);
    auto& track = ctx.session().track (0);
    ctx.keep (track.strip.mute);

    using Mode = BounceEngine::Mode;
    struct Leg
    {
        std::string label;
        Mode mode = Mode::MasterMix;
        bool realtime = false;
        bool stops = true;
        bool cutPartWay = false;
        std::function<void()> prepare = [] {};
    };
    const auto legs = std::make_shared<const std::vector<Leg>> (std::vector<Leg> {
        { "a mix whose take stops reading part way", Mode::MasterMix, false, true, true },
        { "a mix whose take is gone", Mode::MasterMix, false, true, false,
          [lost] { std::error_code ignored; fs::remove (lost, ignored); } },
        { "stems with one take gone", Mode::Stems },
        { "a freeze of a track whose take is gone", Mode::FreezeTrack },
        { "a realtime mix whose take is gone", Mode::MasterMix, true },
        { "a realtime mix with the track muted", Mode::MasterMix, true, false, false,
          [&track] { track.strip.mute.store (true); } },
        { "a mix with the track muted", Mode::MasterMix, false, false, false },
        { "a mix with the region muted", Mode::MasterMix, false, false, false,
          [&track] { track.strip.mute.store (false); track.regions.front().muted = true; } },
        { "a mix with the track switched to MIDI", Mode::MasterMix, false, false, false,
          [&track] { track.regions.front().muted = false; track.mode.store ((int) Track::Mode::Midi); } },
    });

    auto next = std::make_shared<std::function<void (std::size_t)>>();
    std::weak_ptr<std::function<void (std::size_t)>> weakNext = next;
    ctx.cleanup ([next] {});
    *next = [&ctx, legs, lost, weakNext] (std::size_t index)
    {
        if (index == legs->size()) { ctx.complete (ctx.verdict()); return; }
        const auto& leg = (*legs)[index];
        leg.prepare();
        const std::string earlier = "an earlier render, kept byte for byte";
        const auto folder = ctx.sessionDir() / ("render-" + std::to_string (index));
        std::error_code folderError;
        fs::create_directories (folder, folderError);
        const auto out = folder / "song.wav";
        const bool freeze = leg.mode == Mode::FreezeTrack;
        std::vector<fs::path> outputs { out };
        if (leg.mode == Mode::Stems)
        {
            outputs.clear();
            for (const auto& target : BounceEngine::collectStemTargets (ctx.session(), out))
                outputs.push_back (target.file);
        }
        for (const auto& output : outputs)
            if (! freeze && ! ctx.expect (writeBytes (output, earlier), leg.label + ": could not lay out the earlier file"))
            { ctx.complete (ctx.verdict()); return; }

        Render render;
        render.mode = leg.mode;
        render.tailSeconds = 0.1;
        render.quality = OfflineRenderQuality::MatchPlayback;
        render.realtime = leg.realtime;
        render.freezeSamples = kLength;
        auto run = startRender (ctx, out, render, {}, [cut = leg.cutPartWay, lost] (BounceEngine&, float progress)
        {
            // What the reader has open ends early, as on a drive that is pulled.
            std::error_code ignored;
            if (cut && progress > 0.0f && fs::file_size (lost, ignored) > 4096) fs::resize_file (lost, 4096, ignored);
        });
        if (run == nullptr) return;
        ctx.waitUntil ([&ctx, run, realtime = leg.realtime]
        {
            if (realtime) ctx.pump (8);
            return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering();
        }, kRenderTimeoutMs,
        [&ctx, legs, index, run, earlier, folder, outputs, freeze, self = weakNext.lock()]
        {
            const auto& ended = (*legs)[index];
            ctx.note (ended.label + ": " + (run->ok ? "finished" : run->error));
            ctx.expect (run->ok == ! ended.stops, ended.label + (run->ok ? ": reported success"
                                                                         : ": reported '" + run->error + "'"));
            if (ended.stops)
            {
                ctx.expect (run->error == "An audio file on track 1 could not be read. Check that the drive holding "
                                          "its files is connected, then render again.",
                            ended.label + ": reported '" + run->error + "'");
                ctx.expect (filesIn (folder) == (freeze ? 0 : (int) outputs.size()),
                            ended.label + ": left a file of its own");
                for (const auto& output : outputs)
                    ctx.expect (freeze || fileBytes (output) == earlier,
                                ended.label + ": changed " + output.filename().u8string());
            }
            if (self) (*self) (index + 1);
        }, leg.label + ": the render never finished");
    };
    (*next) (0);
    return std::nullopt;
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP || DUSKSTUDIO_HAS_NATIVE_LV2
// One render through a plug-in, over an earlier file, of a region of kLegLength.
constexpr int kLegLength = 24000;
struct RenderLeg
{
    std::string label;
    BounceEngine::Mode mode;
    std::string error;   // what stops the render, which leaves the earlier file; empty where it finishes
    std::function<bool()> prepare;
    std::optional<bool> sounds {};   // whether a mix that finished has the track in it
    bool realtime = false;
    std::function<void()> drop {};   // called once the render is past dropAt
    float dropAt = 0.0f;
    double tailSeconds = 0.1;
};

// Runs the legs one after the other and completes the scenario after the last.
void renderLegs (ScenarioContext& ctx, std::vector<RenderLeg> legsInTurn)
{
    namespace fs = std::filesystem;
    auto next = std::make_shared<std::function<void (std::size_t)>>();
    std::weak_ptr<std::function<void (std::size_t)>> weakNext = next;
    ctx.cleanup ([next] {});
    *next = [&ctx, legs = std::make_shared<const std::vector<RenderLeg>> (std::move (legsInTurn)), weakNext] (std::size_t index)
    {
        if (index == legs->size()) { ctx.complete (ctx.verdict()); return; }
        const auto& leg = (*legs)[index];
        const std::string earlier = "an earlier render, kept byte for byte";
        const auto folder = ctx.sessionDir() / ("render-" + std::to_string (index));
        std::error_code folderError;
        fs::create_directories (folder, folderError);
        const auto out = folder / "song.wav";
        const bool freeze = leg.mode == BounceEngine::Mode::FreezeTrack;
        const auto printed = leg.mode == BounceEngine::Mode::Stems
            ? BounceEngine::collectStemTargets (ctx.session(), out).front().file : out;
        if (! leg.prepare() || ! (freeze || writeBytes (printed, earlier))) { ctx.complete (ctx.verdict()); return; }

        Render render;
        render.mode = leg.mode;
        render.tailSeconds = leg.tailSeconds;
        render.quality = OfflineRenderQuality::MatchPlayback;
        render.realtime = leg.realtime;
        render.freezeSamples = kLegLength;
        const auto dropped = std::make_shared<std::atomic<bool>> (false);
        auto run = startRender (ctx, out, render, {},
                                [drop = leg.drop, at = leg.dropAt, dropped] (BounceEngine&, float progress)
        {
            if (! drop || progress <= at) return;
            drop();
            dropped->store (true);
        });
        if (run == nullptr) return;
        // The blocks go by faster than the worker looks, every 50 ms. For a plug-in to drop
        // out part way, the render waits half way for that look, then plays the plug-in's
        // loss and waits for the next one.
        static constexpr int kBatch = 8;
        ctx.waitUntil ([&ctx, run, realtime = leg.realtime, waits = leg.drop != nullptr, dropped,
                        before = kLegLength / ScenarioContext::kBlockSize / 2, after = kBatch]() mutable
        {
            int& left = dropped->load() ? after : before;
            if (realtime && (! waits || left > 0))
            {
                ctx.pump (kBatch);
                left -= kBatch;
            }
            return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering();
        }, kRenderTimeoutMs,
        [&ctx, legs, index, run, earlier, folder, printed, freeze, self = weakNext.lock()]
        {
            const auto& ended = (*legs)[index];
            ctx.note (ended.label + ": " + (run->ok ? "finished" : run->error));
            ctx.expect (run->ok == ended.error.empty() && run->error == ended.error,
                        ended.label + (run->ok ? ": reported success" : ": reported '" + run->error + "'"));
            if (! ended.error.empty())
                ctx.expect (freeze ? filesIn (folder) == 0 : fileBytes (printed) == earlier,
                            ended.label + ": did not leave the folder as it was");
            else if (ended.sounds)
            {
                const auto mix = readBack (printed);
                ctx.expect (mix && (mix->peak() > 0.05f) == *ended.sounds,
                            ended.label + (*ended.sounds ? ": printed silence" : ": printed the track"));
            }
            if (self) (*self) (index + 1);
        }, leg.label + ": the render never finished");
    };
    (*next) (0);
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_CLAP
constexpr const char* kLatencyFixtureId = "studio.dusk.test.latency";

// A render stops when a plug-in it plays through drops out, as it prepares or
// part way, and the earlier file stays. One that was offline before the render,
// is bypassed, plays for nobody or fails only blocks with nothing in them stops
// nothing.
std::optional<ScenarioResult> stopsOverAPlugInThatDropsOut (ScenarioContext& ctx)
{
    namespace fs = std::filesystem;
    const auto source = ctx.tempDir() / "tone.wav";
    if (! writeMono (source, sine (440.0f, 0.25f, kLegLength)))
        return ScenarioResult::fail ("could not write the source take");
    placeRegion (ctx, 0, source, 0, kLegLength);
    auto& track = ctx.session().track (0);
    auto& strip = track.strip;
    ctx.keep (track.mode);
    ctx.keep (strip.mute);
    ctx.keep (strip.insertBypassed);
    ctx.keep (strip.auxSendDb[0]);
    auto& dsp = ctx.engine().getChannelStrip (0);
    auto& lane = ctx.engine().getAuxLaneStrip (0);
    auto& onTrack = dsp.getNativeClapSlot();
    auto& onAux = lane.getNativeClapSlot (0);
    ctx.cleanup ([&track, &dsp, &lane, &onAux]
    {
        track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>>());
        dsp.unloadNativeClap();
        onAux.unload();
        lane.insertMode[0].store (AuxLaneStrip::kInsertEmpty);
    });

    const auto fixture = ctx.fixture ("latency.clap");
    // A fresh plug-in, playing, with these of the fixture's switches set.
    using Switches = std::vector<std::pair<std::string, double>>;
    const Switches refuses { { "Refuse activation", 1.0 } };
    const auto fails = [] (double which) { return Switches { { "Fail blocks", which } }; };
    const auto load = [&ctx, fixture] (clap::NativeClapSlot& slot, const Switches& switches = {})
    {
        std::string error;
        if (! ctx.expect (fixture.has_value()
                              && slot.load (*fixture, kRate, ScenarioContext::kBlockSize, error, kLatencyFixtureId),
                          "the latency fixture did not load: " + error))
            return false;
        for (int i = 0; i < slot.paramCount(); ++i)
            for (const auto& [name, value] : switches)
                if (const auto* info = slot.paramInfo (i); info != nullptr && info->name == name)
                    slot.setParamValue (info->id, value);
        return ctx.expect (slot.flushPendingWrites() && slot.plays(), "the plug-in does not play before the render");
    };

    const auto losesInstrument = [&ctx, &dsp]
    {
        dsp.unloadNativeClap();
        dsp.setPendingNativeClap (ctx.tempDir() / "gone.clap", {}, kLatencyFixtureId);
        return true;
    };

    const auto lostOn = [] (const std::string& where)
    {
        return "The plug-in on " + where + " stopped during the render. Load it again, or bypass or remove it "
               "to render without it.";
    };
    const auto takeOffline = [] (clap::NativeClapSlot& slot) { return [&slot] { slot.quarantineAfterFailedReactivation(); }; };

    using Mode = BounceEngine::Mode;
    renderLegs (ctx, {
        { "a mix through a plug-in that plays", Mode::MasterMix, "", [=, &onTrack] { return load (onTrack); } },
        { "a mix whose plug-in refuses the render", Mode::MasterMix, lostOn ("track 1"),
          [=, &onTrack] { return load (onTrack, refuses); } },
        { "a mix whose plug-in was offline before it", Mode::MasterMix, "",
          [&ctx, &onTrack] { return ctx.expect (! onTrack.plays(), "the plug-in that refused is not offline"); } },
        { "a mix whose plug-in fails the blocks it has to play", Mode::MasterMix, lostOn ("track 1"),
          [=, &onTrack] { return load (onTrack, fails (1.0)); } },
        { "a mix whose plug-in fails the blocks with nothing in them", Mode::MasterMix, "",
          [=, &onTrack] { return load (onTrack, fails (2.0)); } },
        { "a mix with the plug-in bypassed", Mode::MasterMix, "",
          [=, &onTrack, &strip] { strip.insertBypassed.store (true); return load (onTrack, refuses); } },
        { "a mix with the track muted", Mode::MasterMix, "",
          [=, &onTrack, &strip]
          { strip.insertBypassed.store (false); strip.mute.store (true); return load (onTrack, refuses); } },
        { "stems through a plug-in that refuses the render", Mode::Stems, lostOn ("track 1"),
          [=, &onTrack, &strip] { strip.mute.store (false); return load (onTrack, refuses); } },
        { "a freeze through a plug-in that refuses the render", Mode::FreezeTrack, lostOn ("track 1"),
          [=, &onTrack] { return load (onTrack, refuses); } },
        { "a realtime mix through a plug-in that plays", Mode::MasterMix, "",
          [=, &onTrack] { return load (onTrack); }, {}, true },
        { "a realtime mix whose plug-in goes offline part way", Mode::MasterMix, lostOn ("track 1"),
          [=, &onTrack] { return load (onTrack); }, {}, true, takeOffline (onTrack) },
        { "a mix with nothing sent to an aux whose plug-in refuses the render", Mode::MasterMix, "",
          [=, &onTrack, &onAux, &lane]
          { onTrack.unload(); lane.insertMode[0].store (AuxLaneStrip::kInsertPlugin); return load (onAux, refuses); } },
        { "a mix whose aux plug-in sounds with nothing sent to it, until it goes offline", Mode::MasterMix, lostOn ("aux 1"),
          [=, &onAux] { return load (onAux, { { "Ring on", 2.0 } }); }, {}, false, takeOffline (onAux), 0.5f },
        { "a mix with the track sent to that aux", Mode::MasterMix, lostOn ("aux 1"),
          [=, &onAux, &strip] { strip.auxSendDb[0].store (0.0f); return load (onAux, refuses); } },
        { "a freeze of the track sent to that aux", Mode::FreezeTrack, "",
          [=, &onAux] { return load (onAux, refuses); } },
        // Past the end of the take, where a reverb there would still sound.
        { "a mix whose aux plug-in goes offline in the tail", Mode::MasterMix, lostOn ("aux 1"),
          [=, &onAux] { return load (onAux); }, {}, false, takeOffline (onAux), 0.9f },
        { "a mix whose aux plug-in fails its tail alone", Mode::MasterMix, lostOn ("aux 1"),
          [=, &onAux] { return load (onAux, { { "Ring on", 1.0 }, { "Fail blocks", 3.0 } }); },
          {}, false, nullptr, 0.0f, 0.5 },
        { "a mix whose plug-in cannot be restored for it", Mode::MasterMix, lostOn ("track 1"),
          [=, &ctx, &onAux, &dsp]
          {
              onAux.unload();
              dsp.setPendingNativeClap (ctx.tempDir() / "gone.clap", {}, kLatencyFixtureId);
              return true;
          } },
        { "a mix whose instrument fails the blocks its note sounds in", Mode::MasterMix, lostOn ("track 1"),
          [=, &track, &onTrack]
          {
              // The take would keep the strip running once its instrument has gone.
              track.regions.clear();
              MidiRegion region;
              region.lengthInSamples = kLegLength;
              region.lengthInTicks = 960;
              region.notes.push_back ({ 1, 60, 100, 0, 480 });
              track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (1, region));
              track.mode.store ((int) Track::Mode::Midi);
              return load (onTrack, fails (1.0));
          } },
        { "a mix whose instrument fails once its note sounds", Mode::MasterMix, lostOn ("track 1"),
          [=, &onTrack] { return load (onTrack, fails (3.0)); } },
        { "a mix whose instrument cannot be restored for it", Mode::MasterMix, lostOn ("track 1"), losesInstrument },
        { "a freeze whose instrument cannot be restored for it", Mode::FreezeTrack, lostOn ("track 1"), losesInstrument },
        { "a mix of the track once its instrument is gone", Mode::MasterMix, "", [] { return true; } },
    });

    return std::nullopt;
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_LV2
// An offline render starts an LV2 plug-in afresh, which then reads its files again. One
// that has gone since it last did stops the render, and the earlier file stays. The next
// render goes without it, as the user has been told by then.
std::optional<ScenarioResult> stopsOverAPlugInFileThatHasGone (ScenarioContext& ctx)
{
    namespace fs = std::filesystem;
    static constexpr const char* kFixtureId = "urn:duskstudio:test:file-state";
    const auto source = ctx.tempDir() / "tone.wav";
    if (! writeMono (source, sine (440.0f, 0.25f, kLegLength)))
        return ScenarioResult::fail ("could not write the source take");
    placeRegion (ctx, 0, source, 0, kLegLength);
    auto& send = ctx.session().track (0).strip.auxSendDb[0];
    ctx.keep (send);
    auto& dsp = ctx.engine().getChannelStrip (0);
    auto& lane = ctx.engine().getAuxLaneStrip (0);
    auto& onTrack = dsp.getNativeLv2Slot();
    auto& onAux = lane.getNativeLv2Slot (0);
    ctx.cleanup ([&dsp, &lane]
    {
        dsp.unloadNativeLv2();
        lane.unloadNativeLv2 (0);
        lane.insertMode[0].store (AuxLaneStrip::kInsertEmpty);
    });

    // The fixture passes audio while it has read its file, here one of the user's
    // own on a drive, that the session holds a link to.
    const auto drive = ctx.tempDir() / "drive";
    const auto hall = drive / "hall.wav";
    const auto fixture = ctx.fixture ("file_state.lv2");
    const auto trackFolder = ctx.sessionDir() / "state" / "lv2" / "track01";
    const auto auxFolder = ctx.sessionDir() / "state" / "lv2" / "aux1_slot1";
    const auto state = std::make_shared<std::vector<std::uint8_t>>();
    const auto load = [&ctx, drive, hall, fixture, state] (lv2::NativeLv2Slot& slot, const fs::path& folder,
                                                          bool twoBanks = false)
    {
        std::string error;
        if (! ctx.expect (fixture.has_value()
                              && slot.load (*fixture, kRate, ScenarioContext::kBlockSize, error, kFixtureId),
                          "the file fixture did not load: " + error))
            return false;
        slot.setStateDirectory (folder);
        const bool saved = slot.saveState (*state);
        std::error_code linkError;
        if (twoBanks)
        {
            const auto cur = folder / "cur";
            fs::create_directories (cur / "B", linkError);
            return ctx.expect (saved && ! linkError && writeBytes (cur / "payload.txt", "dusk-lv2-two-banks")
                                   && writeBytes (cur / "B" / "sample.wav", "bank B")
                                   && slot.loadState (*state) && slot.missingStateFiles().size() == 1 && slot.plays(),
                               "the plug-in did not load with only bank A missing");
        }
        fs::create_directories (drive, linkError);
        fs::create_directories (folder / "link", linkError);
        for (const auto& link : { folder / "link" / "hall.wav", folder / "cur" / "payload.txt" })
            fs::remove (link, linkError);
        if (! linkError) fs::create_symlink (hall, folder / "link" / "hall.wav", linkError);
        if (! linkError) fs::create_symlink ("../link/hall.wav", folder / "cur" / "payload.txt", linkError);
        return ctx.expect (saved && ! linkError && writeBytes (hall, "dusk-lv2-file-state-v1")
                               && slot.loadState (*state) && slot.missingStateFiles().empty() && slot.plays(),
                           "the plug-in does not play its file before the render: " + linkError.message());
    };
    const auto loseSecondBank = [&ctx] (const fs::path& folder)
    {
        std::error_code error;
        return ctx.expect (fs::remove (folder / "cur" / "B" / "sample.wav", error),
                           "could not take bank B away");
    };
    const auto unplug = [&ctx, drive]
    {
        std::error_code error;
        fs::remove_all (drive, error);
        return ctx.expect (! error, "the drive could not be taken away: " + error.message());
    };
    const auto lacksFiles = [] (const std::string& where)
    {
        return "The plug-in on " + where + " could not find every file it uses. Put the files back and open the "
               "session again, or render again to go without them.";
    };
    const auto namesTheFile = [&ctx] (const std::string& where, const fs::path& file)
    {
        const auto& failures = ctx.engine().getLastPluginLoadFailures();
        return ctx.expect (! failures.empty() && failures.back().loaded && failures.back().location == where
                               && failures.back().reason == file.u8string() + " not found",
                           "the alert does not name the file " + where + " lost: "
                               + (failures.empty() ? "nothing" : failures.back().location + " " + failures.back().reason));
    };

    using Mode = BounceEngine::Mode;
    renderLegs (ctx, {
        { "a mix whose plug-in has its file", Mode::MasterMix, "",
          [=, &onTrack] { return load (onTrack, trackFolder); }, true },
        { "a mix after the file has gone", Mode::MasterMix, lacksFiles ("track 1"), unplug },
        { "the mix after that one", Mode::MasterMix, "", [=] { return namesTheFile ("Track 1", hall); }, false },
        { "a mix with the file back and the plug-in loaded again", Mode::MasterMix, "",
          [=, &onTrack] { return load (onTrack, trackFolder); }, true },
        { "a freeze after the file has gone", Mode::FreezeTrack, lacksFiles ("track 1"), unplug },
        { "a mix whose plug-in is restored for it without its file", Mode::MasterMix, lacksFiles ("track 1"),
          [=, &dsp]
          {
              dsp.unloadNativeLv2();
              dsp.setPendingNativeLv2 (*fixture, *state, kFixtureId, trackFolder);
              return true;
          } },
        { "a mix with nothing sent to an aux whose plug-in's file has gone", Mode::MasterMix, "",
          [=, &dsp, &lane, &onAux]
          {
              dsp.unloadNativeLv2();
              lane.insertMode[0].store (AuxLaneStrip::kInsertPlugin);
              return load (onAux, auxFolder) && unplug();
          }, true },
        { "a mix with the track sent to that aux", Mode::MasterMix, lacksFiles ("aux 1"),
          [=, &send, &onAux]
          {
              send.store (0.0f);
              return namesTheFile ("Aux 1 slot 1", hall) && load (onAux, auxFolder) && unplug();
          } },
        { "an aux loses a second sample of the same name", Mode::MasterMix, lacksFiles ("aux 1"),
          [=, &onAux] { return load (onAux, auxFolder, true) && loseSecondBank (auxFolder); } },
        { "a track plays bank B while bank A is already missing", Mode::MasterMix, "",
          [=, &lane, &onTrack]
          {
              lane.unloadNativeLv2 (0);
              lane.insertMode[0].store (AuxLaneStrip::kInsertEmpty);
              return namesTheFile ("Aux 1 slot 1", "B/sample.wav") && load (onTrack, trackFolder, true);
          }, true },
        { "the track loses bank B too", Mode::MasterMix, lacksFiles ("track 1"),
          [=] { return loseSecondBank (trackFolder); } },
        { "a mix after both banks are known to be missing", Mode::MasterMix, "",
          [=] { return namesTheFile ("Track 1", "B/sample.wav"); }, false },
    });
    return std::nullopt;
}
#endif

// --------------------------------------------------------------- alignment

// Track 1 plays to the master and sends to aux 1, track 2 plays through bus 1,
// and track 3 is muted. The stems come out aligned with each other and with
// the mix, and together rebuild it; the muted track's stem is silent.
std::optional<ScenarioResult> stemsRebuildTheMix (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    static constexpr int kLength = 24000;
    const auto a = ctx.tempDir() / "a.wav";
    const auto b = ctx.tempDir() / "b.wav";
    if (! writeMono (a, sine (220.0f, 0.2f, kLength)) || ! writeMono (b, sine (330.0f, 0.2f, kLength)))
        return ScenarioResult::fail ("could not write the source takes");
    placeRegion (ctx, 0, a, 4800, kLength);
    placeRegion (ctx, 1, b, 9600, kLength);
    placeRegion (ctx, 2, a, 0, kLength);

    auto& sendDb = session.track (0).strip.auxSendDb[0];
    const float savedSend = sendDb.load (std::memory_order_relaxed);
    ctx.cleanup ([&sendDb, savedSend] { sendDb.store (savedSend, std::memory_order_relaxed); });
    sendDb.store (-6.0f, std::memory_order_relaxed);
    session.track (1).strip.busAssign[0].store (true, std::memory_order_relaxed);
    session.track (2).strip.mute.store (true, std::memory_order_relaxed);
    session.recomputeRtCounters();

    const auto stemDir = ctx.sessionDir() / "stems";
    std::error_code fsError;
    std::filesystem::create_directories (stemDir, fsError);
    const auto base = stemDir / "mix.wav";
    const auto targets = BounceEngine::collectStemTargets (session, base);
    const auto mixPath = ctx.sessionDir() / "mix.wav";

    Render stemRender;
    stemRender.mode = BounceEngine::Mode::Stems;
    stemRender.tailSeconds = 0.5;
    Render mixRender;
    mixRender.tailSeconds = 0.5;

    renderThen (ctx, base, stemRender, [&ctx, targets, mixPath, mixRender] (bool ok, const std::string& error)
    {
        if (! ctx.expect (ok, "the stem bounce failed: " + error))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        renderThen (ctx, mixPath, mixRender, [&ctx, targets, mixPath] (bool mixOk, const std::string& mixError)
        {
            const auto mix = readBack (mixPath);
            if (! ctx.expect (mixOk && mix.has_value(), "the mix bounce failed: " + mixError))
            {
                ctx.complete (ctx.verdict());
                return;
            }

            int trackStems = 0, busStems = 0, auxStems = 0;
            std::vector<float> rebuiltL (mix->left.size(), 0.0f), rebuiltR (mix->right.size(), 0.0f);
            for (const auto& target : targets)
            {
                const auto name = target.file.filename().u8string();
                const auto stem = readBack (target.file);
                if (! ctx.expect (stem.has_value(), "a stem is missing: " + name))
                    continue;
                ctx.expect (stem->info.numFrames == mix->info.numFrames,
                            "a stem is not the same length as the mix: " + name);
                switch (target.kind)
                {
                    case BounceEngine::StemTarget::Kind::Track: ++trackStems; break;
                    case BounceEngine::StemTarget::Kind::Bus:   ++busStems;   break;
                    case BounceEngine::StemTarget::Kind::Aux:   ++auxStems;   break;
                    case BounceEngine::StemTarget::Kind::Mix:   break;
                }
                if (target.kind == BounceEngine::StemTarget::Kind::Track && target.index == 2)
                    ctx.expect (stem->peak() <= 0.0f, "the muted track's stem is not silent");
                // A bus-routed track is inside its bus stem, so the rebuild
                // takes the direct track stems plus every bus and aux stem.
                if (target.kind == BounceEngine::StemTarget::Kind::Track && target.index == 1)
                    continue;
                for (std::size_t s = 0; s < rebuiltL.size() && s < stem->left.size(); ++s)
                {
                    rebuiltL[s] += stem->left[s];
                    rebuiltR[s] += stem->right[s];
                }
            }
            ctx.expect (trackStems == 3 && busStems == 1 && auxStems == 1,
                        "expected three track stems, one bus stem and one aux stem, got "
                            + std::to_string (trackStems) + "/" + std::to_string (busStems)
                            + "/" + std::to_string (auxStems));

            float worst = 0.0f;
            std::size_t worstAt = 0;
            for (std::size_t s = 0; s < rebuiltL.size(); ++s)
            {
                const float d = std::max (std::abs (rebuiltL[s] - mix->left[s]),
                                          std::abs (rebuiltR[s] - mix->right[s]));
                if (d > worst) { worst = d; worstAt = s; }
            }
            ctx.note ("largest stem-sum error " + std::to_string (worst) + " at sample "
                      + std::to_string (worstAt) + "; mix peak " + std::to_string (mix->peak()));
            ctx.expect (mix->peak() > 0.05f, "the mix is silent");
            ctx.expect (worst < 1.0e-4f, "the stems do not add back up to the mix");
            ctx.complete (ctx.verdict());
        });
    });
    return std::nullopt;
}

// A stems bounce renders the stems it named when it started. Its worker used
// to name them again on its own thread, reading regions, names and automation
// lanes the message thread replaces as it edits. The worker is held at its
// start while track 6 gains a region; the render still writes the one stem
// start() counted.
std::optional<ScenarioResult> stemsRenderWhatStartNamed (ScenarioContext& ctx)
{
    static constexpr int kLength = 4800;
    static constexpr int kLateTrack = 5;
    const auto source = ctx.tempDir() / "take.wav";
    if (! writeMono (source, sine (220.0f, 0.2f, kLength)))
        return ScenarioResult::fail ("could not write the source take");
    placeRegion (ctx, 0, source, 0, kLength);

    const auto stemDir = ctx.sessionDir() / "stems-named";
    std::error_code fsError;
    std::filesystem::create_directories (stemDir, fsError);
    const auto base = stemDir / "mix.wav";
    Render stemRender;
    stemRender.mode = BounceEngine::Mode::Stems;
    stemRender.tailSeconds = 0.1;

    auto held = std::make_shared<dusk::AutoResetEvent>();
    auto run = startRender (ctx, base, stemRender, [held] { held->wait(); });
    if (run == nullptr) return std::nullopt;
    // Runs ahead of the join startRender queued, so a failed wait still lets
    // the worker go.
    ctx.cleanup ([held] { held->signal(); });

    const int named = run->bounce->getTotalStemsToRender();
    ctx.expect (named == 1, "start() named " + std::to_string (named) + " stems, not one");
    placeRegion (ctx, kLateTrack, source, 0, kLength);
    const auto lateStem = BounceEngine::stemOutputFile (base, kLateTrack, ctx.session().track (kLateTrack).name);
    held->signal();

    ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire)
                                  && ! run->bounce->isRendering(); },
                   kRenderTimeoutMs,
                   [&ctx, run, named, lateStem]
                   {
                       ctx.expect (run->ok, "the stem bounce failed: " + run->error);
                       const int rendered = run->bounce->getTotalStemsToRender();
                       ctx.note ("named at start " + std::to_string (named) + ", rendered "
                                 + std::to_string (rendered));
                       ctx.expect (rendered == named, "the render counted stems start() never named");
                       std::error_code existsError;
                       ctx.expect (! std::filesystem::exists (lateStem, existsError),
                                   "the render wrote a stem for a track that had no content when it started");
                       ctx.complete (ctx.verdict());
                   },
                   "the bounce never finished");
    return std::nullopt;
}

// An impulse on a direct track and one on a bus-routed track, rendered as a
// mix and as stems at both render qualities, all land where they sit on the timeline.
std::optional<ScenarioResult> rendersLandOnTheTimeline (ScenarioContext& ctx)
{
    static constexpr std::int64_t kAt = 24000;
    const auto source = ctx.tempDir() / "impulse.wav";
    if (! writeMono (source, impulse (4800, 0)))
        return ScenarioResult::fail ("could not write the impulse");
    placeRegion (ctx, 0, source, kAt, 4800);
    placeRegion (ctx, 1, source, kAt + 12000, 4800);
    ctx.session().track (1).strip.busAssign[0].store (true, std::memory_order_relaxed);
    ctx.session().recomputeRtCounters();

    const auto stemDir = ctx.sessionDir() / "stems";
    std::error_code fsError;
    std::filesystem::create_directories (stemDir, fsError);
    const auto base = stemDir / "at.wav";
    const auto targets = BounceEngine::collectStemTargets (ctx.session(), base);
    const auto mixPath = ctx.sessionDir() / "at-mix.wav";

    const auto landed = [&ctx] (const std::vector<float>& samples, std::int64_t from, std::int64_t to,
                                std::int64_t want, const std::string& label)
    {
        from = std::clamp (from, std::int64_t { 0 }, (std::int64_t) samples.size());
        to = std::clamp (to, from, (std::int64_t) samples.size());
        if (! ctx.expect (from < to, label + ": the impulse search range is empty"))
            return;
        const std::vector<float> window (samples.begin() + from, samples.begin() + to);
        const auto at = from + argmaxAbs (window);
        ctx.note (label + ": impulse at " + std::to_string (at));
        ctx.expect (std::abs (at - want) <= kFractionalSlack,
                    label + ": the impulse moved by " + std::to_string (at - want) + " samples");
    };

    auto& session = ctx.session();
    auto& engine = ctx.engine();
    const int savedFactor = session.oversamplingFactor.load (std::memory_order_relaxed);
    ctx.cleanup ([&session, &engine, savedFactor]
    {
        session.oversamplingFactor.store (savedFactor, std::memory_order_relaxed);
        engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize);
    });
    session.oversamplingFactor.store (4, std::memory_order_relaxed);
    engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize);
    const int highLatency = engine.getChannelStrip (0).getOversamplingLatencySamples();
    session.oversamplingFactor.store (1, std::memory_order_relaxed);
    engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize);
    const int liveLatency = engine.getChannelStrip (0).getOversamplingLatencySamples();

    auto next = std::make_shared<std::function<void (int)>>();
    std::weak_ptr<std::function<void (int)>> weakNext = next;
    *next = [&ctx, &session, &engine, weakNext, mixPath, base, targets, landed, highLatency, liveLatency] (int pass)
    {
        if (pass >= 4)
        {
            ctx.complete (ctx.verdict());
            return;
        }
        const bool stems = pass % 2 != 0;
        Render render;
        render.tailSeconds = 0.2;
        render.mode = stems ? BounceEngine::Mode::Stems : BounceEngine::Mode::MasterMix;
        render.quality = pass < 2 ? OfflineRenderQuality::High : OfflineRenderQuality::MatchPlayback;
        const auto label = std::string (pass < 2 ? "high quality, " : "match playback, ") + (stems ? "stems" : "mix");
        const int expectedLatency = pass < 2 ? highLatency : liveLatency;
        auto renderLatency = std::make_shared<std::atomic<int>> (-1);
        auto run = startRender (ctx, stems ? base : mixPath, render, {}, [&engine, renderLatency] (BounceEngine&, float)
        { renderLatency->store (engine.getChannelStrip (0).getOversamplingLatencySamples(), std::memory_order_relaxed); });
        if (run == nullptr) return;
        auto self = weakNext.lock();
        ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering(); },
            kRenderTimeoutMs,
            [&ctx, &session, &engine, run, self, pass, stems, label, expectedLatency, renderLatency,
             mixPath, targets, landed, liveLatency]
            {
                if (! ctx.expect (run->ok, label + ": bounce failed: " + run->error))
                { ctx.complete (ctx.verdict()); return; }
                ctx.expect (renderLatency->load (std::memory_order_relaxed) == expectedLatency,
                            label + ": the render did not use the selected oversampling quality");
                ctx.expect (session.oversamplingFactor.load (std::memory_order_relaxed) == 1,
                            label + ": the render changed the live oversampling setting");
                engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize);
                ctx.expect (engine.getChannelStrip (0).getOversamplingLatencySamples() == liveLatency,
                            label + ": the render's oversampling override was not cleared");
                if (! stems)
                {
                    const auto mix = readBack (mixPath);
                    if (ctx.expect (mix.has_value(), label + ": the mix bounce wrote no readable file"))
                    {
                        landed (mix->left, 0, kAt + 6000, kAt, label + ", direct track");
                        landed (mix->left, kAt + 6000, (std::int64_t) mix->left.size(), kAt + 12000, label + ", bus-routed track");
                    }
                }
                else for (const auto& target : targets)
                {
                    const auto stem = readBack (target.file);
                    if (ctx.expect (stem.has_value(), label + ": a stem file was not readable"))
                    {
                        const bool routed = target.kind == BounceEngine::StemTarget::Kind::Bus
                                         || (target.kind == BounceEngine::StemTarget::Kind::Track
                                             && target.index == 1);
                        landed (stem->left, 0, (std::int64_t) stem->left.size(),
                                routed ? kAt + 12000 : kAt,
                                label + ", " + target.file.filename().u8string());
                    }
                }
                (*self) (pass + 1);
            }, "the alignment bounce never finished");
    };
    (*next) (0);
    return std::nullopt;
}

#if DUSKSTUDIO_HAS_NATIVE_VST3
// An insert's latency delays every other track to match; the render drops
// that compensation too, so an impulse on a plug-in-free track stays put.
std::optional<ScenarioResult> pdcTrimmedFromRender (ScenarioContext& ctx)
{
    static constexpr std::int64_t kAt = 24000;
    const auto source = ctx.tempDir() / "impulse.wav";
    if (! writeMono (source, impulse (4800, 0)))
        return ScenarioResult::fail ("could not write the impulse");
    placeRegion (ctx, 0, source, kAt, 4800);

    auto& engine = ctx.engine();
    auto& slot = engine.getChannelStrip (3).getNativeVst3Slot();
    std::string error;
    if (! slot.load (*ctx.fixture ("relayout.vst3"), kRate, ScenarioContext::kBlockSize, error))
        return ScenarioResult::fail ("the latency fixture did not load: " + error);
    for (int i = 0; i < slot.paramCount(); ++i)
        if (const auto* info = slot.paramInfo (i); info != nullptr && info->name == "Latency Mode")
            slot.setParamValue (info->id, 1.0);
    if (! slot.reactivate (kRate, ScenarioContext::kBlockSize, error))
        return ScenarioResult::fail ("the latency fixture did not re-activate: " + error);
    engine.recomputePdc();
    ctx.note ("aggregate PDC " + std::to_string (engine.getAggregatePdcLatencySamples()));
    if (! ctx.expect (engine.getAggregatePdcLatencySamples() > 0,
                      "the fixture added no delay compensation to trim"))
        return ctx.verdict();

    const auto out = ctx.sessionDir() / "pdc.wav";
    Render render;
    render.tailSeconds = 0.2;
    renderThen (ctx, out, render, [&ctx, out] (bool ok, const std::string& renderError)
    {
        const auto mix = readBack (out);
        if (ctx.expect (ok && mix.has_value(), "the bounce failed: " + renderError))
        {
            const auto at = argmaxAbs (mix->left);
            ctx.note ("impulse at sample " + std::to_string (at));
            ctx.expect (std::abs (at - kAt) <= kFractionalSlack,
                        "the impulse moved by " + std::to_string (at - kAt)
                            + " samples, so the compensation delay is in the file");
        }
        ctx.complete (ctx.verdict());
    });
    return std::nullopt;
}
#endif

// Export master drops the mastering chain's own latency from the file, with the
// multiband comp in or out. The chain's EQ and limiter each oversample 4x, so it
// can land two samples out.
std::optional<ScenarioResult> exportMasterInPlace (ScenarioContext& ctx, bool compIn)
{
    ctx.keep (ctx.session().master().outputPair);
    ctx.session().master().outputPair.store (outputpair::encodePair (2, 3));
    static constexpr int kAt = 24000;
    auto& player = ctx.engine().getMasteringPlayer();
    auto& mastering = ctx.session().mastering();
    const auto source = ctx.tempDir() / "impulse-mix.wav";
    if (! writeMono (source, impulse (48000, kAt)))
        return ScenarioResult::fail ("could not write the source mix");
    if (! player.loadFile (source))
        return ScenarioResult::fail ("the mastering player would not load the mix");
    const bool compWas = mastering.compEnabled.load (std::memory_order_relaxed);
    ctx.cleanup ([&player, &mastering, compWas]
    {
        player.unloadFile();
        mastering.compEnabled.store (compWas, std::memory_order_relaxed);
    });
    mastering.compEnabled.store (compIn, std::memory_order_relaxed);

    const auto out = ctx.sessionDir() / "master.wav";
    Render render;
    render.mode = BounceEngine::Mode::MasteringChain;
    render.tailSeconds = 0.2;
    renderThen (ctx, out, render, [&ctx, out] (bool ok, const std::string& error)
    {
        const auto master = readBack (out);
        if (ctx.expect (ok && master.has_value(), "the export failed: " + error))
        {
            ctx.expect (master->peak() > 0.01f, "the master was silent with hardware outputs 3-4 selected");
            const auto at = argmaxAbs (master->left);
            ctx.note ("impulse at sample " + std::to_string (at));
            ctx.expect (std::abs (at - kAt) <= 2 * kFractionalSlack,
                        "the export moved the mix by " + std::to_string (at - kAt) + " samples");
        }
        ctx.complete (ctx.verdict());
    });
    return std::nullopt;
}

// Live, with Effect Oversampling at 2x and 4x, a bus-routed track plays at the
// same moment as a direct one.
ScenarioResult busRoutedLandsWithDirect (ScenarioContext& ctx)
{
    static constexpr std::int64_t kAt = 24000;
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    const auto source = ctx.tempDir() / "impulse.wav";
    if (! writeMono (source, impulse (4800, 0)))
        return ScenarioResult::fail ("could not write the impulse");
    placeRegion (ctx, 0, source, kAt, 4800);
    placeRegion (ctx, 1, source, kAt, 4800);
    session.track (1).strip.busAssign[0].store (true, std::memory_order_relaxed);

    const int savedFactor = session.oversamplingFactor.load (std::memory_order_relaxed);
    ctx.cleanup ([&session, &engine, savedFactor]
    {
        session.oversamplingFactor.store (savedFactor, std::memory_order_relaxed);
        engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize);
    });

    const auto landsAt = [&] (int audibleTrack)
    {
        for (int t = 0; t < 2; ++t)
            session.track (t).strip.mute.store (t != audibleTrack, std::memory_order_relaxed);
        session.recomputeRtCounters();
        engine.getTransport().setPlayhead (0);
        engine.play();
        std::int64_t at = -1;
        float best = 0.0f;
        for (int block = 0; block < (int) (kAt / ScenarioContext::kBlockSize) + 8; ++block)
        {
            ctx.pump (1);
            const auto& out = ctx.lastBlock (0);
            for (std::size_t i = 0; i < out.size(); ++i)
                if (std::abs (out[i]) > best)
                {
                    best = std::abs (out[i]);
                    at = (std::int64_t) block * ScenarioContext::kBlockSize + (std::int64_t) i;
                }
        }
        engine.stop();
        return at;
    };

    for (const int factor : { 2, 4 })
    {
        session.oversamplingFactor.store (factor, std::memory_order_relaxed);
        engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize);
        const auto direct = landsAt (0);
        const auto routed = landsAt (1);
        ctx.note (std::to_string (factor) + "x: direct at " + std::to_string (direct)
                  + ", via bus at " + std::to_string (routed));
        ctx.expect (std::abs (direct - routed) <= kFractionalSlack,
                    std::to_string (factor) + "x: the bus-routed track played "
                        + std::to_string (routed - direct) + " samples after the direct one");
    }
    return ctx.verdict();
}

// The lag, within +/-maxLag, at which `signal` best matches `reference` over
// `length` samples from `from`; positive when `signal` plays later.
std::int64_t bestLag (const std::vector<float>& reference, const std::vector<float>& signal,
                      std::int64_t from, int length, int maxLag)
{
    std::int64_t best = 0;
    double bestSum = 0.0;
    for (int lag = -maxLag; lag <= maxLag; ++lag)
    {
        double sum = 0.0;
        for (int i = 0; i < length; ++i)
        {
            const auto r = from + i, s = r + lag;
            if (r >= 0 && s >= 0 && r < (std::int64_t) reference.size()
                && s < (std::int64_t) signal.size())
                sum += (double) reference[(std::size_t) r] * (double) signal[(std::size_t) s];
        }
        if (lag == -maxLag || sum > bestSum)
        {
            bestSum = sum;
            best = lag;
        }
    }
    return best;
}

// What Sunset reports at every Oversampling setting.
constexpr int kSunsetLatency = 13;

std::vector<float> firstDifference (const std::vector<float>& signal)
{
    std::vector<float> steps (signal.size(), 0.0f);
    for (std::size_t i = 1; i < signal.size(); ++i)
        steps[i] = signal[i] - signal[i - 1];
    return steps;
}

// Where Sunset's Oversampling switch sits among the slot's parameters, or -1.
int oversamplingParam (const builtin::NativeBuiltinSlot& slot)
{
    for (int i = 0; i < slot.paramCount(); ++i)
        if (const auto* info = slot.paramInfo (i);
            info != nullptr && std::string (info->id) == "oversampling")
            return i;
    return -1;
}

// The bank hands blocks to its pump thread, so a recorder's count settles a
// little after the last block rather than inside it. Once it has, `check` is
// handed everything recorded and the scenario completes with the verdict.
void whenRecorderSettles (ScenarioContext& ctx, const RecordingMidiBackend* recorder,
                          std::function<void (const std::vector<RecordingMidiBackend::Message>&)> check)
{
    struct Drain
    {
        std::size_t lastCount = 0;
        int stablePolls = 0;
    };
    auto drain = std::make_shared<Drain>();
    ctx.waitUntil ([drain, recorder]
                   {
                       const auto count = recorder->count();
                       if (count == drain->lastCount) ++drain->stablePolls;
                       else { drain->lastCount = count; drain->stablePolls = 0; }
                       return drain->stablePolls >= 3;
                   },
                   5000,
                   [&ctx, recorder, check = std::move (check)]
                   {
                       check (recorder->captured());
                       ctx.expect (! recorder->hasDropped(), "the MIDI recorder ran out of room");
                       ctx.complete (ctx.verdict());
                   },
                   "the MIDI output recorder never stopped receiving events");
}

// Every note listed, by name and key, was handed exactly one note-on and one
// note-off.
void expectEachNoteOnce (ScenarioContext& ctx, const std::vector<RecordingMidiBackend::Message>& messages,
                         std::initializer_list<std::pair<const char*, int>> notes)
{
    std::array<int, 128> ons {}, offs {};
    for (const auto& m : messages)
    {
        const int kind = m.bytes[0] & 0xF0;
        if (m.numBytes != 3 || (kind != 0x80 && kind != 0x90))
            continue;
        auto& tally = (kind == 0x90 && m.bytes[2] > 0) ? ons : offs;
        ++tally[(std::size_t) (m.bytes[1] & 0x7F)];
    }
    for (const auto& [name, key] : notes)
    {
        const int on = ons[(std::size_t) key], off = offs[(std::size_t) key];
        ctx.note (std::string (name) + ": " + std::to_string (on) + " note-on, "
                  + std::to_string (off) + " note-off");
        ctx.expect (on == 1, std::string (name) + " was handed " + std::to_string (on) + " note-ons, not one");
        ctx.expect (off == 1, std::string (name) + " was handed " + std::to_string (off) + " note-offs, not one");
    }
}

// Live, a Sunset note plays where it sits on the timeline, level with an
// impulse an audio track holds at the same sample, at every setting of
// Sunset's own Oversampling switch - straight through, and on the pass after
// a loop wraps, where the note's scheduling wraps that latency ahead of the
// audio.
ScenarioResult sunsetLandsWithAudio (ScenarioContext& ctx)
{
    static constexpr const char* kSunset = "dusk.builtin.synth";
    if (builtin::findUnit (kSunset) == nullptr)
        return ScenarioResult::skip ("this build has no Sunset");

    static constexpr std::int64_t kAt = 24000;
    // The loop ends 16 samples into a block, so the note, clear of the audio
    // seam's declick 128 samples past the loop start, is scheduled in the span
    // after the seam of the very block that wraps.
    static constexpr std::int64_t kLoopStart = kAt - 128;
    static constexpr std::int64_t kLoopEnd = kLoopStart + 93 * ScenarioContext::kBlockSize + 16;
    static constexpr int kAudioTrack = 0, kSynthTrack = 1;
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    const auto source = ctx.tempDir() / "impulse.wav";
    if (! writeMono (source, impulse (4800, 0)))
        return ScenarioResult::fail ("could not write the impulse");
    placeRegion (ctx, kAudioTrack, source, kAt, 4800);

    auto& strip = engine.getChannelStrip (kSynthTrack);
    ctx.cleanup ([&strip, &transport]
    {
        transport.setLoopEnabled (false);
        strip.unloadBuiltin();
    });
    session.track (kSynthTrack).mode.store ((int) Track::Mode::Midi, std::memory_order_relaxed);
    std::string error;
    if (! ctx.expect (strip.loadBuiltin (kSunset, error), "could not load Sunset: " + error))
        return ctx.verdict();
    auto& slot = strip.getBuiltinSlot();
    const int oversampling = oversamplingParam (slot);
    if (! ctx.expect (oversampling >= 0, "Sunset has no Oversampling parameter"))
        return ctx.verdict();

    // Short enough that its release has died away before the loop wraps.
    MidiRegion region;
    region.timelineStart = kAt;
    region.lengthInTicks = kMidiTicksPerQuarter;
    region.lengthInSamples = ticksToSamples (region.lengthInTicks, kRate,
                                             session.tempoBpm.load (std::memory_order_relaxed));
    region.notes.push_back ({ 1, 60, 127, 0, kMidiTicksPerQuarter / 4 });
    session.track (kSynthTrack).midiRegions.publish (
        std::make_unique<std::vector<MidiRegion>> (1, region));

    // Plays with one of the two tracks audible and returns the left master
    // output, then lets the note's release die away. Straight through it plays
    // from the top; looped, from the loop start through one wrap.
    const auto play = [&] (int audibleTrack, bool looped)
    {
        for (const int t : { kAudioTrack, kSynthTrack })
            session.track (t).strip.mute.store (t != audibleTrack, std::memory_order_relaxed);
        session.recomputeRtCounters();
        transport.setLoopRange (kLoopStart, kLoopEnd);
        transport.setLoopEnabled (looped);
        transport.setPlayhead (looped ? kLoopStart : 0);
        engine.play();
        std::vector<float> out;
        const auto frames = looped ? kLoopEnd - kLoopStart : kAt;
        for (int block = 0; block < (int) (frames / ScenarioContext::kBlockSize) + 24; ++block)
        {
            ctx.pump (1);
            const auto& o = ctx.lastBlock (0);
            out.insert (out.end(), o.begin(), o.end());
        }
        engine.stop();
        transport.setLoopEnabled (false);
        ctx.pump (400);
        return out;
    };

    // Sunset reports the same latency at every setting. At 1x its attack, sent
    // that far ahead, starts on the impulse's sample; that render is the
    // reference the other two must line up with.
    for (const bool looped : { false, true })
    {
        const std::string leg = looped ? "after the loop wraps" : "straight through";
        // Where the note plays in the render; looped, on the second pass.
        const std::int64_t noteAt = looped ? (kLoopEnd - kLoopStart) + (kAt - kLoopStart) : kAt;
        std::vector<float> atUnity;
        std::int64_t audioAtUnity = 0;
        for (const int setting : { 0, 1, 2 })
        {
            slot.setParamValue (oversampling, (float) setting);
            ctx.pump (1);
            const int latency = slot.getLatencySamples();
            const auto audio = play (kAudioTrack, looped);
            const auto synth = play (kSynthTrack, looped);
            const auto audioAt = noteAt - 512
                + argmaxAbs (std::vector<float> (audio.begin() + (noteAt - 512), audio.end()));
            const std::string factor = std::to_string (1 << setting) + "x";
            ctx.expect (latency == kSunsetLatency,
                        "at " + factor + " Sunset reports " + std::to_string (latency)
                            + " samples of latency, not " + std::to_string (kSunsetLatency));
            if (setting == 0)
            {
                // The first sample to rise clear of the floor ahead of the note.
                // How hard the attack starts depends on the voice's history, so
                // the floor sets the bar, not the note.
                float noiseFloor = 0.0f;
                for (std::int64_t i = noteAt - 512; i < noteAt - 64; ++i)
                    noiseFloor = std::max (noiseFloor, std::abs (synth[(std::size_t) i]));
                // With no note the strip rests behind Sunset and plays exact
                // silence, then wakes a few samples ahead of the note on
                // Sunset's idle floor: the note starts where it clears the
                // level the strip rests under, not the first sample that is
                // not zero.
                static constexpr float kRestFloor = 1.0e-5f;
                std::int64_t onset = -1;
                for (std::int64_t i = noteAt - 64; i < (std::int64_t) synth.size() && onset < 0; ++i)
                    if (std::abs (synth[(std::size_t) i]) > 3.0f * std::max (noiseFloor, kRestFloor))
                        onset = i;
                ctx.note (leg + ", 1x: Sunset reports " + std::to_string (latency) + " samples, impulse at "
                          + std::to_string (audioAt) + ", note starts at " + std::to_string (onset));
                ctx.expect (onset == audioAt, leg + ", at 1x the note started "
                                                  + std::to_string (onset - audioAt)
                                                  + " samples from the impulse");
                atUnity = synth;
                audioAtUnity = audioAt;
                continue;
            }
            // Matched over the attack alone and by its sample-to-sample steps:
            // past the attack the waveform differs from factor to factor, and
            // after a wrap the attack rises gradually, which a correlation of
            // the levels themselves would slide along.
            const auto lag = bestLag (firstDifference (atUnity), firstDifference (synth),
                                      audioAtUnity - 8, 128, 32)
                           - (audioAt - audioAtUnity);
            ctx.note (leg + ", " + factor + ": Sunset reports " + std::to_string (latency)
                      + " samples, the note plays " + std::to_string (lag) + " from the 1x note");
            ctx.expect (std::abs (lag) <= kFractionalSlack,
                        leg + ", at " + factor + " the note played " + std::to_string (lag)
                            + " samples after where it sits on the timeline");
        }
    }
    return ctx.verdict();
}

// Sunset's Oversampling switch leaves its latency where it is, so flipping it
// while the transport rolls must leave alone the schedule a MIDI track's notes
// are sent ahead by, and drop or double no note. Note A ends 5 samples into
// the first block at 2x, and note B starts 5 samples into the first back at
// 1x, after a stretch at 4x. The track's MIDI out carries exactly what the
// instrument is handed, so a recorder there counts every note-on and
// note-off, and each note has to sound and then die away once it ends.
std::optional<ScenarioResult> sunsetOversamplingFlipsMidRoll (ScenarioContext& ctx)
{
    static constexpr const char* kSunset = "dusk.builtin.synth";
    if (builtin::findUnit (kSunset) == nullptr)
        return ScenarioResult::skip ("this build has no Sunset");

    static constexpr int kTrack = 0;
    static constexpr int kBlock = ScenarioContext::kBlockSize;
    // A switch lands inside the block it is pumped with, so it holds from the
    // next one: 2x from kUpBlock, 4x from kFourBlock, 1x again from kDownBlock.
    static constexpr std::int64_t kUpBlock = 40;
    static constexpr std::int64_t kFourBlock = 500;
    static constexpr std::int64_t kDownBlock = 1000;
    static constexpr int kIntoBlock = 5;
    static constexpr int kNoteA = 60, kNoteB = 64;
    static constexpr float kQuietDb = -60.0f;

    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    auto& track = session.track (kTrack);

    auto owned = std::make_unique<RecordingMidiBackend>();
    auto* const recorder = owned.get();
    engine.installMidiOutputBackend (std::move (owned));
    if (engine.getMidiOutputDevices().empty() || ! engine.ensureMidiOutputOpen (0))
        return ScenarioResult::fail ("the recording MIDI output would not open");

    auto& strip = engine.getChannelStrip (kTrack);
    ctx.cleanup ([&engine, &strip, &track]
    {
        engine.stop();
        track.midiOutputIndex.store (-1, std::memory_order_relaxed);
        strip.unloadBuiltin();
    });
    track.mode.store ((int) Track::Mode::Midi, std::memory_order_relaxed);
    std::string error;
    if (! ctx.expect (strip.loadBuiltin (kSunset, error), "could not load Sunset: " + error))
        return ctx.verdict();
    auto& slot = strip.getBuiltinSlot();
    const int oversampling = oversamplingParam (slot);
    if (! ctx.expect (oversampling >= 0, "Sunset has no Oversampling parameter"))
        return ctx.verdict();
    slot.setParamValue (oversampling, 0.0f);
    ctx.pump (1);
    if (! ctx.expect (slot.getLatencySamples() == kSunsetLatency,
                      "at 1x Sunset reports " + std::to_string (slot.getLatencySamples())
                          + " samples of latency, not " + std::to_string (kSunsetLatency)))
        return ctx.verdict();

    const float bpm = session.tempoBpm.load (std::memory_order_relaxed);
    static constexpr std::int64_t kNoteTicks = kMidiTicksPerQuarter / 4;
    const auto noteSamples = ticksToSamples (kNoteTicks, kRate, bpm);
    const auto noteRegion = [&] (int pitch, std::int64_t onAt)
    {
        MidiRegion region;
        region.timelineStart = onAt;
        region.lengthInTicks = 2 * kNoteTicks;
        region.lengthInSamples = ticksToSamples (region.lengthInTicks, kRate, bpm);
        region.notes.push_back ({ 1, pitch, 100, 0, kNoteTicks });
        return region;
    };
    const std::int64_t offA = kUpBlock * kBlock + kIntoBlock;
    const std::int64_t onB = kDownBlock * kBlock + kIntoBlock;
    auto regions = std::make_unique<std::vector<MidiRegion>>();
    regions->push_back (noteRegion (kNoteA, offA - noteSamples));
    regions->push_back (noteRegion (kNoteB, onB));
    track.midiRegions.publish (std::move (regions));
    track.midiOutputIndex.store (0, std::memory_order_relaxed);

    std::int64_t block = 0;
    float loudestDb = -100.0f;
    const auto pumpTo = [&] (std::int64_t end)
    {
        for (; block < end; ++block)
        {
            ctx.pump (1);
            loudestDb = std::max (loudestDb, strip.getOutLDb());
        }
    };
    // The block the track's output first reads quiet, or -1 if it is still
    // sounding at `limit`.
    const auto quietBy = [&] (std::int64_t limit)
    {
        for (; block < limit; pumpTo (block + 1))
            if (strip.getOutLDb() <= kQuietDb)
                return block;
        return std::int64_t { -1 };
    };
    const auto switchTo = [&] (int setting, std::int64_t firstBlock)
    {
        pumpTo (firstBlock - 1);
        slot.setParamValue (oversampling, (float) setting);
        pumpTo (firstBlock);
        const int latency = slot.getLatencySamples();
        const auto factor = std::to_string (1 << setting) + "x";
        ctx.note ("switched to " + factor + " mid-roll, Sunset reports " + std::to_string (latency) + " samples");
        ctx.expect (latency == kSunsetLatency, "switching to " + factor + " mid-roll moved Sunset's latency to "
                                                   + std::to_string (latency) + " samples");
    };

    transport.setLoopEnabled (false);
    transport.setPlayhead (0);
    engine.play();

    switchTo (1, kUpBlock);
    pumpTo (kUpBlock + 1);
    ctx.note ("note A peaked at " + std::to_string (loudestDb) + " dB");
    ctx.expect (loudestDb > kQuietDb + 20.0f, "note A never sounded");
    const auto quietA = quietBy (kFourBlock - 8);
    ctx.note ("note A was quiet by block " + std::to_string (quietA));
    ctx.expect (quietA >= 0, "note A is still sounding: its note-off, due just after the switch "
                             "to 2x, never reached Sunset");

    switchTo (2, kFourBlock);
    switchTo (0, kDownBlock);
    loudestDb = -100.0f;
    pumpTo ((onB + noteSamples) / kBlock + 1);
    ctx.note ("note B peaked at " + std::to_string (loudestDb) + " dB");
    ctx.expect (loudestDb > kQuietDb + 20.0f, "note B never sounded");
    const auto quietB = quietBy (kDownBlock + 600);
    ctx.note ("note B was quiet by block " + std::to_string (quietB));
    ctx.expect (quietB >= 0, "note B is still sounding after its note-off");
    engine.stop();
    ctx.pump (4);

    whenRecorderSettles (ctx, recorder, [&ctx] (const std::vector<RecordingMidiBackend::Message>& messages)
    {
        expectEachNoteOnce (ctx, messages, { { "note A", kNoteA }, { "note B", kNoteB } });
    });
    return std::nullopt;
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP
// A latency rise while the transport rolls is bridged: the next block's window
// starts where the last one ended and stretches to the new lead, and what it
// holds before the block's first sample lands on that sample. A note that
// starts and ends inside that stretch went out note-off first, then note-on,
// and hung. The latency fixture's look-ahead goes from 0 to 512 between two
// blocks, and a 9-tick note sits in the 512 samples the next block bridges.
std::optional<ScenarioResult> latencyRiseDropsBridgedNote (ScenarioContext& ctx)
{
    static constexpr int kTrack = 0;
    static constexpr int kLookAhead = 512;
    static constexpr int kKey = 61;
    static constexpr std::int64_t kNoteTicks = 9;
    static constexpr std::int64_t kIntoBridge = 32;

    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    auto& track = session.track (kTrack);
    auto& strip = engine.getChannelStrip (kTrack);
    auto& slot = strip.getNativeClapSlot();

    ctx.pump (1);
    auto owned = std::make_unique<RecordingMidiBackend>();
    auto* const recorder = owned.get();
    engine.installMidiOutputBackend (std::move (owned));
    if (engine.getMidiOutputDevices().empty() || ! engine.ensureMidiOutputOpen (0))
        return ScenarioResult::fail ("the recording MIDI output would not open");

    ctx.keep (track.mode);
    ctx.cleanup ([&engine, &track, &slot]
    {
        engine.stop();
        track.midiOutputIndex.store (-1, std::memory_order_relaxed);
        track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>>());
        slot.unload();
    });
    track.mode.store ((int) Track::Mode::Midi, std::memory_order_relaxed);
    const auto fixture = ctx.fixture ("latency.clap");
    std::string error;
    if (! ctx.expect (fixture.has_value()
                          && slot.load (*fixture, kRate, ScenarioContext::kBlockSize, error,
                                        kLatencyFixtureId),
                      "the latency fixture did not load: " + error))
        return ctx.verdict();
    const clap::ClapInstance::ParamInfo* lookAhead = nullptr;
    for (int i = 0; i < slot.paramCount() && lookAhead == nullptr; ++i)
        if (const auto* info = slot.paramInfo (i); info != nullptr && info->name == "Look-ahead")
            lookAhead = info;
    if (! ctx.expect (lookAhead != nullptr, "the latency fixture has no Look-ahead"))
        return ctx.verdict();
    track.midiOutputIndex.store (0, std::memory_order_relaxed);

    transport.setLoopEnabled (false);
    transport.setPlayhead (0);
    engine.play();
    ctx.pump (8);
    slot.setParamValue (lookAhead->id, kLookAhead);
    ctx.pump (1);   // the fixture asks for its restart from process()

    ctx.waitUntil ([&strip] { return strip.getInsertPluginLatencySamples() == kLookAhead; }, 2000,
                   [&ctx, &engine, &transport, &session, &track, recorder]
    {
        // The next block plays from here, and so does its window.
        const auto from = transport.getPlayhead();
        const float bpm = session.tempoBpm.load (std::memory_order_relaxed);
        const auto noteSamples = ticksToSamples (kNoteTicks, kRate, bpm);
        ctx.expect (kIntoBridge + noteSamples < kLookAhead, "the note does not fit the bridged stretch");
        auto regions = std::make_unique<std::vector<MidiRegion>>();
        MidiRegion region;
        region.timelineStart = from + kIntoBridge;
        region.lengthInTicks = 4 * kNoteTicks;
        region.lengthInSamples = ticksToSamples (region.lengthInTicks, kRate, bpm);
        region.notes.push_back ({ 1, kKey, 100, 0, kNoteTicks });
        regions->push_back (region);
        track.midiRegions.publish (std::move (regions));

        ctx.pump (16);
        engine.stop();
        ctx.pump (4);
        whenRecorderSettles (ctx, recorder, [&ctx] (const std::vector<RecordingMidiBackend::Message>& messages)
        {
            int ons = 0, offs = 0;
            bool sounding = false;
            for (const auto& m : messages)
            {
                const int kind = m.bytes[0] & 0xF0;
                if (m.numBytes != 3 || m.bytes[1] != kKey || (kind != 0x80 && kind != 0x90))
                    continue;
                sounding = kind == 0x90 && m.bytes[2] > 0;
                ++(sounding ? ons : offs);
            }
            ctx.note ("the bridged note: " + std::to_string (ons) + " note-on, "
                      + std::to_string (offs) + " note-off");
            ctx.expect (! sounding, "the note inside the bridged stretch was left sounding: its "
                                    "note-off went out ahead of its note-on");
            // Dropped, not missed: the window read the note, held its note-on
            // back and let its note-off go.
            ctx.expect (ons == 0 && offs == 1, "the note inside the bridged stretch was not dropped: "
                                               "expected its note-off alone, got " + std::to_string (ons)
                                               + " note-on, " + std::to_string (offs) + " note-off");
        });
    }, "the fixture's look-ahead never became the track's latency");
    return std::nullopt;
}

// The latency fixture as the instrument on tracks 0, 1, ..., numTracks - 1,
// each playing `notes` - a key and the timeline sample it starts on, noteTicks
// long in a region twice that. Each track's MIDI out carries exactly what its
// fixture is handed, into a recorder port of its own. Null, with the reason
// recorded, when any of that cannot be set up.
RecordingMidiBackend* latencyFixturesIntoRecorders (ScenarioContext& ctx, int numTracks, std::int64_t noteTicks,
                                                    const std::vector<std::pair<int, std::int64_t>>& notes)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();

    // The engine remembers each track's live MIDI route from the last block it
    // ran, which may have been the previous scenario's. One block with these
    // tracks still audio settles that, so a reset it owes is not recorded here.
    ctx.pump (1);

    auto owned = std::make_unique<RecordingMidiBackend> (numTracks);
    auto* const recorder = owned.get();
    engine.installMidiOutputBackend (std::move (owned));
    bool opened = engine.getMidiOutputDevices().size() >= (std::size_t) numTracks;
    for (int t = 0; t < numTracks && opened; ++t)
        opened = engine.ensureMidiOutputOpen (t);
    if (! ctx.expect (opened, "the recording MIDI outputs would not open"))
        return nullptr;

    for (int t = 0; t < numTracks; ++t)
        ctx.keep (session.track (t).mode);
    ctx.cleanup ([&engine, &session, &transport, numTracks]
    {
        engine.stop();
        transport.setLoopEnabled (false);
        for (int t = 0; t < numTracks; ++t)
        {
            auto& track = session.track (t);
            track.midiOutputIndex.store (-1, std::memory_order_relaxed);
            track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>>());
            engine.getChannelStrip (t).getNativeClapSlot().unload();
        }
    });

    const auto fixture = ctx.fixture ("latency.clap");
    if (! ctx.expect (fixture.has_value(), "the latency fixture is missing"))
        return nullptr;
    const float bpm = session.tempoBpm.load (std::memory_order_relaxed);
    for (int t = 0; t < numTracks; ++t)
    {
        auto& track = session.track (t);
        track.mode.store ((int) Track::Mode::Midi, std::memory_order_relaxed);
        std::string error;
        if (! ctx.expect (engine.getChannelStrip (t).getNativeClapSlot().load (
                              *fixture, kRate, ScenarioContext::kBlockSize, error, kLatencyFixtureId),
                          "the latency fixture did not load on track " + std::to_string (t + 1) + ": " + error))
            return nullptr;
        auto regions = std::make_unique<std::vector<MidiRegion>>();
        for (const auto& [pitch, onAt] : notes)
        {
            MidiRegion region;
            region.timelineStart = onAt;
            region.lengthInTicks = 2 * noteTicks;
            region.lengthInSamples = ticksToSamples (region.lengthInTicks, kRate, bpm);
            region.notes.push_back ({ 1, pitch, 100, 0, noteTicks });
            regions->push_back (region);
        }
        track.midiRegions.publish (std::move (regions));
        track.midiOutputIndex.store (t, std::memory_order_relaxed);
    }
    ctx.pump (1);
    return recorder;
}

// Hands the fixture on `track` a new look-ahead. It becomes the fixture's
// latency only once the engine has restarted it, which the next block pumped
// asks for.
bool setLookAhead (ScenarioContext& ctx, int track, int samples)
{
    auto& slot = ctx.engine().getChannelStrip (track).getNativeClapSlot();
    for (int i = 0; i < slot.paramCount(); ++i)
        if (const auto* info = slot.paramInfo (i); info != nullptr && info->name == "Look-ahead")
        {
            slot.setParamValue (info->id, samples);
            return true;
        }
    return ctx.expect (false, "the latency fixture has no Look-ahead");
}

// Runs `then` once each listed track's latency is the one given. Nothing pumps
// a block while the engine restarts the fixture, so a change falls between the
// block that asked for it and the next one.
void whenLatenciesAre (ScenarioContext& ctx, std::vector<std::pair<int, int>> latencies,
                       std::function<void()> then)
{
    // The engine spaces one plug-in's restarts half a second apart.
    static constexpr int kRestartWaitMs = 3000;
    auto& engine = ctx.engine();
    ctx.waitUntil ([&engine, latencies]
                   {
                       for (const auto& [track, samples] : latencies)
                           if (engine.getChannelStrip (track).getInsertPluginLatencySamples() != samples)
                               return false;
                       return true;
                   },
                   kRestartWaitMs, std::move (then),
                   "the fixture's look-ahead never became its track's latency");
}

// What one recorder port was handed: its resets, each counted by the All Sound
// Off on channel 1 and listed at its block offset, and its note-ons and
// note-offs by key.
struct PortTally
{
    int resets = 0;
    std::string resetOffsets;
    std::array<int, 128> noteOns {};
    std::array<int, 128> noteOffs {};
};

PortTally tallyPort (const std::vector<RecordingMidiBackend::Message>& messages, int port)
{
    PortTally tally;
    for (const auto& m : messages)
    {
        if (m.port != port || m.numBytes != 3)
            continue;
        if ((m.bytes[0] & 0xF0) == 0x90 && m.bytes[2] > 0)
            ++tally.noteOns[(std::size_t) (m.bytes[1] & 0x7F)];
        else if ((m.bytes[0] & 0xF0) == 0x80 || (m.bytes[0] & 0xF0) == 0x90)
            ++tally.noteOffs[(std::size_t) (m.bytes[1] & 0x7F)];
        else if (m.bytes[0] == 0xB0 && m.bytes[1] == 120)
        {
            ++tally.resets;
            tally.resetOffsets += " " + std::to_string (m.sampleOffset);
        }
    }
    return tally;
}

// How many times a note on a recorder port should have been attacked.
struct Attacks
{
    const char* note;
    int key;
    int expected;
};

// With `endsEachOnce`, every attack of a listed note has to end by exactly one
// note-off of its own, a seam's release included, so a release the seam missed
// or sent twice shows.
void expectHanded (ScenarioContext& ctx, const std::string& track, const PortTally& tally,
                   int expectedResets, std::initializer_list<Attacks> attacks, bool endsEachOnce = false)
{
    std::string line = track + ": " + std::to_string (tally.resets) + " resets, at block offsets"
                     + tally.resetOffsets;
    for (const auto& a : attacks)
        line += "; " + std::string (a.note) + " attacked "
              + std::to_string (tally.noteOns[(std::size_t) a.key]) + " times, ended "
              + std::to_string (tally.noteOffs[(std::size_t) a.key]);
    ctx.note (line);
    ctx.expect (tally.resets == expectedResets,
                track + ", the instrument was reset " + std::to_string (tally.resets) + " times, not "
                    + std::to_string (expectedResets));
    for (const auto& a : attacks)
    {
        const int attacked = tally.noteOns[(std::size_t) a.key];
        ctx.expect (attacked == a.expected,
                    track + ", " + a.note + " was attacked " + std::to_string (attacked) + " times, not "
                        + std::to_string (a.expected));
        const int ended = tally.noteOffs[(std::size_t) a.key];
        ctx.expect (! endsEachOnce || ended == attacked,
                    track + ", " + a.note + " was attacked " + std::to_string (attacked) + " times and ended "
                        + std::to_string (ended));
    }
}

// An instrument's latency is how far ahead a MIDI track's notes are sent, and
// a change while the transport rolls must not move that schedule over any
// event. Up, a window that jumped would pass over a note-off due in the gap
// and leave the note hanging; back down it would go over samples already sent
// and play a note-on twice. The latency fixture's look-ahead goes from 0 to
// kRaised and back, each time between two blocks: note A ends 5 samples into
// the first block at kRaised, and note B starts 5 samples into the first back
// at 0. The track's MIDI out carries exactly what the fixture is handed, so a
// recorder there counts every note-on and note-off, and the fixture sounds
// while a key is held, so each note has to go quiet once it ends.
std::optional<ScenarioResult> instrumentLatencyMidRoll (ScenarioContext& ctx)
{
    static constexpr int kTrack = 0;
    static constexpr int kBlock = ScenarioContext::kBlockSize;
    static constexpr std::int64_t kUpBlock = 40;
    static constexpr std::int64_t kDownBlock = 1000;
    static constexpr int kIntoBlock = 5;
    static constexpr int kRaised = 12;
    static constexpr int kNoteA = 60, kNoteB = 64;
    static constexpr std::int64_t kNoteTicks = kMidiTicksPerQuarter / 4;
    static constexpr float kQuietDb = -60.0f;

    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    auto& strip = engine.getChannelStrip (kTrack);
    const auto noteSamples = ticksToSamples (kNoteTicks, kRate,
                                             ctx.session().tempoBpm.load (std::memory_order_relaxed));
    const std::int64_t offA = kUpBlock * kBlock + kIntoBlock;
    const std::int64_t onB = kDownBlock * kBlock + kIntoBlock;
    auto* const recorder = latencyFixturesIntoRecorders (ctx, 1, kNoteTicks,
                                                         { { kNoteA, offA - noteSamples }, { kNoteB, onB } });
    if (recorder == nullptr)
        return ctx.verdict();

    struct Roll
    {
        std::int64_t block = 0;
        float loudestDb = -100.0f;
    };
    const auto roll = std::make_shared<Roll>();
    const auto pumpTo = [&ctx, &strip, roll] (std::int64_t end)
    {
        for (; roll->block < end; ++roll->block)
        {
            ctx.pump (1);
            roll->loudestDb = std::max (roll->loudestDb, strip.getOutLDb());
        }
    };
    // The block the track's output first reads quiet, or -1 if it is still
    // sounding at `limit`.
    const auto quietBy = [&strip, roll, pumpTo] (std::int64_t limit)
    {
        for (; roll->block < limit; pumpTo (roll->block + 1))
            if (strip.getOutLDb() <= kQuietDb)
                return roll->block;
        return std::int64_t { -1 };
    };

    transport.setLoopEnabled (false);
    transport.setPlayhead (0);
    engine.play();

    pumpTo (kUpBlock - 1);
    if (! setLookAhead (ctx, kTrack, kRaised))
        return ctx.verdict();
    pumpTo (kUpBlock);
    whenLatenciesAre (ctx, { { kTrack, kRaised } },
                      [&ctx, &engine, recorder, roll, pumpTo, quietBy, onB, noteSamples]
    {
        pumpTo (kUpBlock + 1);
        ctx.note ("note A peaked at " + std::to_string (roll->loudestDb) + " dB");
        ctx.expect (roll->loudestDb > kQuietDb + 20.0f, "note A never sounded");
        const auto quietA = quietBy (kDownBlock - 8);
        ctx.note ("note A was quiet by block " + std::to_string (quietA));
        ctx.expect (quietA >= 0, "note A is still sounding: its note-off, due in the gap the "
                                 "latency rise opened, never reached the instrument");

        pumpTo (kDownBlock - 1);
        setLookAhead (ctx, kTrack, 0);
        pumpTo (kDownBlock);
        whenLatenciesAre (ctx, { { kTrack, 0 } },
                          [&ctx, &engine, recorder, roll, pumpTo, quietBy, onB, noteSamples]
        {
            roll->loudestDb = -100.0f;
            pumpTo ((onB + noteSamples) / kBlock + 1);
            ctx.note ("note B peaked at " + std::to_string (roll->loudestDb) + " dB");
            ctx.expect (roll->loudestDb > kQuietDb + 20.0f, "note B never sounded");
            const auto quietB = quietBy (kDownBlock + 600);
            ctx.note ("note B was quiet by block " + std::to_string (quietB));
            ctx.expect (quietB >= 0, "note B is still sounding after its note-off");
            engine.stop();
            ctx.pump (4);

            whenRecorderSettles (ctx, recorder,
                                 [&ctx] (const std::vector<RecordingMidiBackend::Message>& messages)
            {
                expectEachNoteOnce (ctx, messages, { { "note A", kNoteA }, { "note B", kNoteB } });
            });
        });
    });
    return std::nullopt;
}

// A MIDI track's window runs its instrument's latency ahead of the block, so
// it crosses the loop end a block before the transport does whenever the end
// falls just past a block boundary. The next window starts past the end but
// carries on from the last one, so the seam's release, and the chase that
// re-attacks what the loop start holds, must not go out again. Each track's
// MIDI out carries exactly what its fixture is handed, into a recorder port of
// its own; a second track with no latency is the control. Every pass hands
// each instrument one note-on for each of two notes, one held into the loop
// start and one on it, and no reset: only Stop resets it. A third note runs
// over the loop end, so every seam has to end it once; each attack of every
// note ends by exactly one note-off. The loop coming on, and its end moving
// in, while the latent window is already past the end are jumps that do need
// their release; the latency also rises and falls across a seam.
std::optional<ScenarioResult> instrumentLatencyLoopSeamReleasesOnce (ScenarioContext& ctx)
{
    static constexpr int kBlock = ScenarioContext::kBlockSize;
    static constexpr int kLatentTrack = 0, kPlainTrack = 1, kNumTracks = 2;
    static constexpr int kLatency = 12, kRaised = 24;
    // Whole blocks long and rolled from a block boundary, so the end lands
    // this far into a block on every pass.
    static constexpr int kSeamIntoBlock = 5;
    static constexpr std::int64_t kLoopEnd = 40 * kBlock + kSeamIntoBlock;
    static constexpr std::int64_t kLoopStart = kLoopEnd - 32 * kBlock;
    // The block whose latent window starts past the loop end, and the one
    // before it, whose window crosses the end.
    static constexpr std::int64_t kSeamBlock = kLoopEnd - kSeamIntoBlock;
    static constexpr std::int64_t kCrossingBlock = kSeamBlock - kBlock;
    // Mid-pass the loop end moves in to just past the block about to roll,
    // which keeps the loop whole blocks long.
    static constexpr std::int64_t kEditBlock = kLoopStart + (kBlock - kSeamIntoBlock) + 24 * kBlock;
    static constexpr int kHeld = 60, kOnStart = 64, kOverEnd = 67;
    static_assert (kLatency > kSeamIntoBlock, "the latent window must reach the loop end a block early");

    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    auto* const recorder = latencyFixturesIntoRecorders (ctx, kNumTracks, kMidiTicksPerQuarter / 8,
                                                         { { kHeld, kLoopStart - 1000 }, { kOnStart, kLoopStart },
                                                           { kOverEnd, kLoopEnd - 2000 } });
    if (recorder == nullptr || ! setLookAhead (ctx, kLatentTrack, kLatency))
        return ctx.verdict();
    ctx.pump (1);

    struct Roll
    {
        int wraps = 0;
        bool onPlan = true;
    };
    const auto roll = std::make_shared<Roll>();
    const auto pumpBlock = [&ctx, &transport, roll]
    {
        const auto at = transport.getPlayhead();
        ctx.pump (1);
        if (transport.getPlayhead() < at)
            ++roll->wraps;
    };
    // Rolls on until the next block starts at `at`.
    const auto rollOnTo = [&transport, roll, pumpBlock] (std::int64_t at)
    {
        for (int guard = 0; transport.getPlayhead() != at && guard < 64; ++guard)
            pumpBlock();
        roll->onPlan = roll->onPlan && transport.getPlayhead() == at;
    };
    // Rolls one block, then on until the next block starts at `at`.
    const auto rollTo = [pumpBlock, rollOnTo] (std::int64_t at)
    {
        pumpBlock();
        rollOnTo (at);
    };

    whenLatenciesAre (ctx, { { kLatentTrack, kLatency }, { kPlainTrack, 0 } },
                      [&ctx, &engine, &transport, recorder, roll, pumpBlock, rollOnTo, rollTo]
    {
        transport.setLoopRange (kLoopStart, kLoopEnd);
        transport.setLoopEnabled (false);
        transport.setPlayhead (0);
        engine.play();

        rollTo (kSeamBlock);
        transport.setLoopEnabled (true);
        rollTo (kSeamBlock);
        rollTo (kCrossingBlock);
        // The crossing block takes the raise at the old latency, so the window
        // that starts past the end is the first at kRaised, stretched; a pass
        // on, the first back at kLatency, shortened.
        setLookAhead (ctx, kLatentTrack, kRaised);
        pumpBlock();
        whenLatenciesAre (ctx, { { kLatentTrack, kRaised } },
                          [&ctx, &engine, &transport, recorder, roll, pumpBlock, rollOnTo, rollTo]
        {
            rollOnTo (kCrossingBlock);
            setLookAhead (ctx, kLatentTrack, kLatency);
            pumpBlock();
            whenLatenciesAre (ctx, { { kLatentTrack, kLatency } },
                              [&ctx, &engine, &transport, recorder, roll, pumpBlock, rollOnTo, rollTo]
            {
                rollOnTo (kSeamBlock);
                rollTo (kSeamBlock);
                rollTo (kEditBlock);
                transport.setLoopRange (kLoopStart, kEditBlock + kSeamIntoBlock);
                rollTo (kEditBlock);
                for (int i = 0; i < 8; ++i)
                    pumpBlock();
                engine.stop();
                ctx.pump (4);
                ctx.expect (roll->onPlan, "a block did not start where the passes were planned");

                whenRecorderSettles (ctx, recorder,
                                     [&ctx, roll] (const std::vector<RecordingMidiBackend::Message>& messages)
                {
                    for (int t = 0; t < kNumTracks; ++t)
                        expectHanded (ctx, t == kLatentTrack ? "latent" : "no latency", tallyPort (messages, t), 1,
                                      { { "the note held into the loop start", kHeld, roll->wraps + 1 },
                                        { "the note on the loop start", kOnStart, roll->wraps + 1 },
                                        { "the note over the loop end", kOverEnd, roll->wraps } }, true);
                });
            });
        });
    });
    return std::nullopt;
}

// At no latency a MIDI track's window is its block, so a loop end on a block
// boundary never falls inside one: the block before the seam ends on it, and
// the transport has wrapped before the next. The seam still ends what the
// timeline holds and chases what the loop start holds, once, at the head of
// the block after it, so a note sounding into the loop end stops there instead
// of hanging until Stop. A latent track, whose window crosses the same seam
// inside a block, is the control. On every pass, once the notes in the loop's
// first half have ended and before the one over the loop end comes round
// again, both tracks are silent.
std::optional<ScenarioResult> instrumentLoopSeamOnBlockBoundary (ScenarioContext& ctx)
{
    static constexpr int kBlock = ScenarioContext::kBlockSize;
    static constexpr int kPlainTrack = 0, kLatentTrack = 1, kNumTracks = 2;
    static constexpr int kLatency = 12;
    static constexpr std::int64_t kLoopStart = 16 * kBlock;
    static constexpr std::int64_t kLoopEnd = kLoopStart + 128 * kBlock;
    static constexpr int kSeams = 3;
    static constexpr int kHeld = 60, kOnStart = 64, kOverEnd = 67;
    // Every note but the one over the loop end, which is still to come, ended
    // over half a second before.
    static constexpr std::int64_t kQuietAt = kLoopEnd - 8 * kBlock;
    static constexpr float kQuietDb = -60.0f;

    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    auto* const recorder = latencyFixturesIntoRecorders (
        ctx, kNumTracks, kMidiTicksPerQuarter / 8,
        { { kHeld, kLoopStart - 1000 }, { kOnStart, kLoopStart }, { kOverEnd, kLoopEnd - 2000 } });
    if (recorder == nullptr || ! setLookAhead (ctx, kLatentTrack, kLatency))
        return ctx.verdict();
    ctx.pump (1);

    whenLatenciesAre (ctx, { { kPlainTrack, 0 }, { kLatentTrack, kLatency } },
                      [&ctx, &engine, &transport, recorder]
    {
        transport.setLoopRange (kLoopStart, kLoopEnd);
        transport.setLoopEnabled (true);
        transport.setPlayhead (kLoopStart);
        engine.play();

        const auto name = [] (int t) { return std::string (t == kLatentTrack ? "latent" : "no latency"); };
        int wraps = 0, passes = 0;
        std::array<float, kNumTracks> loudestDb { -100.0f, -100.0f };
        for (int guard = 0; passes <= kSeams && guard < (kSeams + 2) * 128; ++guard)
        {
            const auto at = transport.getPlayhead();
            ctx.pump (1);
            if (transport.getPlayhead() < at)
                ++wraps;
            for (int t = 0; t < kNumTracks; ++t)
                loudestDb[(std::size_t) t] = std::max (loudestDb[(std::size_t) t],
                                                       engine.getChannelStrip (t).getOutLDb());
            if (transport.getPlayhead() != kQuietAt)
                continue;
            ++passes;
            for (int t = 0; t < kNumTracks; ++t)
            {
                const float level = engine.getChannelStrip (t).getOutLDb();
                const auto where = name (t) + ", pass " + std::to_string (passes);
                ctx.note (where + ": " + std::to_string (level) + " dB before the note over the loop end");
                ctx.expect (level <= kQuietDb, where + ": the instrument still sounds at " + std::to_string (level)
                                                   + " dB after every note in the pass has ended");
            }
        }
        engine.stop();
        ctx.pump (4);
        ctx.expect (wraps == kSeams, "the transport wrapped " + std::to_string (wraps) + " times, not "
                                         + std::to_string (kSeams));
        for (int t = 0; t < kNumTracks; ++t)
            ctx.expect (loudestDb[(std::size_t) t] > kQuietDb + 20.0f, name (t) + ", the instrument never sounded");

        // Only Stop resets the instrument, and the run stops short of the note
        // over the loop end on the last pass.
        whenRecorderSettles (ctx, recorder,
                             [&ctx, name, wraps] (const std::vector<RecordingMidiBackend::Message>& messages)
        {
            for (int t = 0; t < kNumTracks; ++t)
                expectHanded (ctx, name (t), tallyPort (messages, t), 1,
                              { { "the note held into the loop start", kHeld, wraps + 1 },
                                { "the note on the loop start", kOnStart, wraps + 1 },
                                { "the note over the loop end", kOverEnd, wraps } });
        });
    });
    return std::nullopt;
}

// A latent track is scheduled its latency ahead, so with the loop end just
// past a block boundary its window crosses the seam a block before the
// transport does: it ends what the instrument holds there and starts what the
// loop start holds. Switched off before that next block, the loop never wraps
// the transport, which runs straight on through the loop end. What the
// instrument was started from the loop start must not hang there, and the note
// sounding over the loop end must come back: the next block ends what the loop
// start started and chases that note, which then ends on its own. With no
// latency the window had not reached the seam, and the instrument plays
// straight through.
std::optional<ScenarioResult> instrumentLoopOffPastTheSeam (ScenarioContext& ctx)
{
    static constexpr int kBlock = ScenarioContext::kBlockSize;
    static constexpr int kPlainTrack = 0, kLatentTrack = 1, kNumTracks = 2;
    static constexpr int kLatency = 12;
    static constexpr int kSeamIntoBlock = 5;
    static constexpr std::int64_t kLoopStart = 16 * kBlock;
    static constexpr std::int64_t kLoopEnd = kLoopStart + 32 * kBlock + kSeamIntoBlock;
    // The block whose latent window starts past the loop end.
    static constexpr std::int64_t kSeamBlock = kLoopEnd - kSeamIntoBlock;
    // A third of a second after the note over the loop end has ended.
    static constexpr std::int64_t kQuietAt = kSeamBlock + 64 * kBlock;
    static constexpr int kHeld = 60, kOnStart = 64, kOverEnd = 67;
    static constexpr float kQuietDb = -60.0f;
    static_assert (kLatency > kSeamIntoBlock, "the latent window must reach the loop end a block early");

    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    auto* const recorder = latencyFixturesIntoRecorders (
        ctx, kNumTracks, kMidiTicksPerQuarter / 8,
        { { kHeld, kLoopStart - 1000 }, { kOnStart, kLoopStart }, { kOverEnd, kLoopEnd - 2000 } });
    if (recorder == nullptr || ! setLookAhead (ctx, kLatentTrack, kLatency))
        return ctx.verdict();
    ctx.pump (1);

    whenLatenciesAre (ctx, { { kPlainTrack, 0 }, { kLatentTrack, kLatency } },
                      [&ctx, &engine, &transport, recorder]
    {
        const auto name = [] (int t) { return std::string (t == kLatentTrack ? "latent" : "no latency"); };
        std::array<float, kNumTracks> loudestDb { -100.0f, -100.0f };
        bool onPlan = true;
        const auto rollTo = [&] (std::int64_t at)
        {
            for (int guard = 0; transport.getPlayhead() != at && guard < 128; ++guard)
            {
                ctx.pump (1);
                for (int t = 0; t < kNumTracks; ++t)
                    loudestDb[(std::size_t) t] = std::max (loudestDb[(std::size_t) t],
                                                           engine.getChannelStrip (t).getOutLDb());
            }
            onPlan = onPlan && transport.getPlayhead() == at;
        };

        transport.setLoopRange (kLoopStart, kLoopEnd);
        transport.setLoopEnabled (true);
        transport.setPlayhead (kLoopStart);
        engine.play();
        rollTo (kSeamBlock);
        transport.setLoopEnabled (false);
        rollTo (kQuietAt);
        for (int t = 0; t < kNumTracks; ++t)
        {
            const float level = engine.getChannelStrip (t).getOutLDb();
            ctx.note (name (t) + ": " + std::to_string (level) + " dB after the last note");
            ctx.expect (level <= kQuietDb, name (t) + ": the instrument still sounds at " + std::to_string (level)
                                               + " dB a third of a second after the last note ended");
            ctx.expect (loudestDb[(std::size_t) t] > kQuietDb + 20.0f, name (t) + ", the instrument never sounded");
        }
        engine.stop();
        ctx.pump (4);
        ctx.expect (onPlan, "a block did not start where the roll was planned");

        // Only Stop resets the instrument; the seam and the return to the
        // timeline past the loop end end what the timeline holds instead.
        whenRecorderSettles (ctx, recorder, [&ctx] (const std::vector<RecordingMidiBackend::Message>& messages)
        {
            expectHanded (ctx, "latent", tallyPort (messages, kLatentTrack), 1,
                          { { "the note held into the loop start", kHeld, 2 },
                            { "the note on the loop start", kOnStart, 2 },
                            { "the note over the loop end", kOverEnd, 2 } });
            expectHanded (ctx, "no latency", tallyPort (messages, kPlainTrack), 1,
                          { { "the note held into the loop start", kHeld, 1 },
                            { "the note on the loop start", kOnStart, 1 },
                            { "the note over the loop end", kOverEnd, 1 } });
        });
    });
    return std::nullopt;
}
#endif

// ---------------------------------------------------------- Export master

#if defined (_WIN32)
std::optional<std::wstring> readFileAccess (const std::filesystem::path& path)
{
    static constexpr SECURITY_INFORMATION fields = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION
                                                 | DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const auto result = GetNamedSecurityInfoW (path.c_str(), SE_FILE_OBJECT, fields,
                                              nullptr, nullptr, nullptr, nullptr, &descriptor);
    const std::unique_ptr<void, decltype (&LocalFree)> security (descriptor, &LocalFree);
    if (result != ERROR_SUCCESS) return std::nullopt;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (! GetSecurityDescriptorControl (descriptor, &control, &revision)) return std::nullopt;
    // A protected DACL can retain the auto-inheritance marker from before
    // protection. The marker cannot propagate ACEs from a regular file.
    if ((control & SE_DACL_PROTECTED) != 0
        && ! SetSecurityDescriptorControl (descriptor, SE_DACL_AUTO_INHERITED, 0))
        return std::nullopt;
    LPWSTR sddl = nullptr;
    if (! ConvertSecurityDescriptorToStringSecurityDescriptorW (descriptor, SDDL_REVISION_1,
                                                                fields | SACL_SECURITY_INFORMATION, &sddl, nullptr))
        return std::nullopt;
    const std::unique_ptr<wchar_t, decltype (&LocalFree)> text (sddl, &LocalFree);
    return std::wstring (text.get());
}

// A folder whose own permissions carry no inheritance marker hands a new file
// plain entries, which must neither double nor stop the file being replaced.
std::optional<ScenarioResult> exportOverPlainAccess (ScenarioContext& ctx)
{
    static constexpr int frames = 8192;
    const auto source = ctx.tempDir() / "master-source.wav";
    const auto out = ctx.tempDir() / "plain-access.wav";
    if (! writeMono (source, sine (440.0f, 0.2f, frames))
        || ! writeMono (out, sine (121.0f, 0.1f, 1024)))
        return ScenarioResult::fail ("could not write the export fixture");

    PSECURITY_DESCRIPTOR fixture = nullptr;
    if (! ConvertStringSecurityDescriptorToSecurityDescriptorW (L"D:(A;;FA;;;OW)(A;;FA;;;SY)(A;;FR;;;BU)",
                                                                SDDL_REVISION_1, &fixture, nullptr))
        return ScenarioResult::fail ("could not construct the plain access entries");
    const std::unique_ptr<void, decltype (&LocalFree)> owner (fixture, &LocalFree);
    if (! SetFileSecurityW (out.c_str(), DACL_SECURITY_INFORMATION, fixture))
        return ScenarioResult::fail ("could not set the plain access entries");
    const auto before = readFileAccess (out);
    if (! before) return ScenarioResult::fail ("could not read the previous master's access");

    auto& player = ctx.engine().getMasteringPlayer();
    if (! player.loadFile (source)) return ScenarioResult::fail ("could not load the source mix");
    ctx.cleanup ([&player] { player.unloadFile(); });
    Render render;
    render.mode = BounceEngine::Mode::MasteringChain;
    render.tailSeconds = 0.0;
    renderThen (ctx, out, render, [&ctx, out, before] (bool ok, const std::string& error)
    {
        ctx.expect (ok, "the replacement export failed: " + error);
        const auto master = readBack (out);
        ctx.expect (master && master->info.numFrames == frames, "the export kept the previous master");
        ctx.expect (readFileAccess (out) == before, "the replacement export changed the previous master's access");
        ctx.complete (ctx.verdict());
    });
    return std::nullopt;
}
#endif

std::optional<ScenarioResult> exportMasterReplacesOnlyOnSuccess (ScenarioContext& ctx, bool failFinalization)
{
   #if defined (_WIN32)
    if (failFinalization)
        return ScenarioResult::skip ("filling the disk takes a POSIX file size limit");
   #endif

    static constexpr int frames = 8192;
    const auto source = ctx.tempDir() / "master-source.wav";
    const auto out = ctx.tempDir() / "previous-master.wav";
    if (! writeMono (source, sine (440.0f, 0.2f, frames))
        || ! writeMono (out, sine (121.0f, 0.1f, 1024)))
        return ScenarioResult::fail ("could not write the export fixture");
    const auto original = dusk::fs::loadFileAsString (out);
    if (original.empty()) return ScenarioResult::fail ("could not read the previous master");

   #if defined (_WIN32)
    PSECURITY_DESCRIPTOR aclFixture = nullptr;
    if (! ConvertStringSecurityDescriptorToSecurityDescriptorW (L"D:P(A;;FA;;;OW)(A;;FA;;;SY)S:(ML;;NW;;;LW)", SDDL_REVISION_1,
                                                                &aclFixture, nullptr))
        return ScenarioResult::fail ("could not construct the previous master's protected ACL");
    const std::unique_ptr<void, decltype (&LocalFree)> aclOwner (aclFixture, &LocalFree);
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    if (! GetSecurityDescriptorDacl (aclFixture, &present, &dacl, &defaulted) || ! present || dacl == nullptr)
        return ScenarioResult::fail ("the ACL fixture has no DACL");
    auto name = out.native();
    const auto setAcl = SetNamedSecurityInfoW (name.data(), SE_FILE_OBJECT,
                                              DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                              nullptr, nullptr, dacl, nullptr);
    if (setAcl != ERROR_SUCCESS && setAcl != ERROR_NOT_SUPPORTED && setAcl != ERROR_INVALID_FUNCTION)
        return ScenarioResult::fail ("could not set the previous master's protected ACL");
    if (setAcl == ERROR_SUCCESS)
    {
        PACL label = nullptr;
        if (! GetSecurityDescriptorSacl (aclFixture, &present, &label, &defaulted) || ! present || label == nullptr)
            return ScenarioResult::fail ("the ACL fixture has no integrity label");
        const auto setLabel = SetNamedSecurityInfoW (name.data(), SE_FILE_OBJECT, LABEL_SECURITY_INFORMATION,
                                                    nullptr, nullptr, nullptr, label);
        if (setLabel != ERROR_SUCCESS && setLabel != ERROR_ACCESS_DENIED && setLabel != ERROR_PRIVILEGE_NOT_HELD
            && setLabel != ERROR_NOT_SUPPORTED && setLabel != ERROR_INVALID_FUNCTION)
            return ScenarioResult::fail ("could not set the previous master's integrity label");
    }
    const auto originalAccess = readFileAccess (out);
    if (setAcl == ERROR_SUCCESS && ! originalAccess)
        return ScenarioResult::fail ("could not read the previous master's owner and protected ACL");
    const auto accessPreserved = [out, originalAccess]
    { return ! originalAccess || readFileAccess (out) == originalAccess; };
   #elif defined (__linux__)
    static constexpr const char* aclName = "system.posix_acl_access";
    // Use a mapped UID so the named ACL also works inside developer sandboxes.
    std::array<std::uint8_t, 44> originalAcl {{
        2, 0, 0, 0,
        1, 0, 6, 0, 255, 255, 255, 255,
        2, 0, 0, 0, 0, 0, 0, 0,
        4, 0, 4, 0, 255, 255, 255, 255,
        16, 0, 4, 0, 255, 255, 255, 255,
        32, 0, 4, 0, 255, 255, 255, 255
    }};
    const auto uid = static_cast<std::uint32_t> (::geteuid());
    for (auto byte = 0u; byte < 4u; ++byte)
        originalAcl[16u + byte] = static_cast<std::uint8_t> (uid >> (byte * 8u));
    const bool aclSupported = ::setxattr (out.c_str(), aclName, originalAcl.data(), originalAcl.size(), 0) == 0;
    if (! aclSupported && errno != EOPNOTSUPP)
        return ScenarioResult::fail ("could not set the previous master's access ACL");
    const auto accessPreserved = [out, aclSupported, originalAcl]
    {
        if (! aclSupported) return true;
        auto actual = originalAcl;
        return ::getxattr (out.c_str(), aclName, actual.data(), actual.size()) == static_cast<ssize_t> (actual.size())
            && actual == originalAcl;
    };
   #else
    const auto accessPreserved = [] { return true; };
   #endif

    auto& player = ctx.engine().getMasteringPlayer();
    if (! player.loadFile (source)) return ScenarioResult::fail ("could not load the source mix");
    ctx.cleanup ([&player] { player.unloadFile(); });
    const auto disk = std::make_shared<FullDisk>();
    ctx.cleanup ([disk] { disk->clear(); });
    Render render;
    render.mode = BounceEngine::Mode::MasteringChain;
    render.tailSeconds = 0.0;
    auto run = startRender (ctx, out, render, {},
        [failFinalization, disk] (BounceEngine& bounce, float progress)
        {
            if (failFinalization && progress >= 1.0f) disk->fill();
            if (! failFinalization && progress > 0.0f) bounce.cancel();
        });
    if (run == nullptr) return std::nullopt;

    ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering(); },
        kRenderTimeoutMs, [&ctx, run, render, out, original, accessPreserved, failFinalization, disk]
        {
            if (failFinalization)
            {
                ctx.expect (disk->isFull() && ! run->ok && run->error.find ("Writer flush failed") == 0,
                            "the export did not report the disk filling up as it finished");
                disk->clear();
            }
            else
                ctx.expect (! run->ok && run->error == BounceEngine::kCancelledError
                                && run->bounce->getRenderedSamples() > 0,
                            "the export did not cancel after writing samples");
            ctx.expect (dusk::fs::loadFileAsString (out) == original, "the unfinished export changed the previous master");
            ctx.expect (accessPreserved(), "the unfinished export changed the previous master's access ACL");
            renderThen (ctx, out, render, [&ctx, out, original, accessPreserved] (bool ok, const std::string& error)
            {
                ctx.expect (ok, "the replacement export failed: " + error);
                const auto master = readBack (out);
                ctx.expect (master && master->info.numFrames == frames && master->peak() > 0.01f,
                            "the replacement export did not contain the rendered audio");
                ctx.expect (dusk::fs::loadFileAsString (out) != original, "the export kept the previous master");
                ctx.expect (accessPreserved(), "the replacement export changed the previous master's access ACL");
                ctx.complete (ctx.verdict());
            });
        }, "the interrupted export never finished");
    return std::nullopt;
}

float setExportTestLimiter (ScenarioContext& ctx)
{
    auto& mastering = ctx.session().mastering();
    ctx.keep (mastering.eqEnabled);
    ctx.keep (mastering.compEnabled);
    ctx.keep (mastering.limiterEnabled);
    ctx.keep (mastering.limiterDriveDb);
    ctx.keep (mastering.limiterCeilingDb);
    mastering.eqEnabled.store (false);
    mastering.compEnabled.store (false);
    mastering.limiterEnabled.store (true);
    mastering.limiterDriveDb.store (6.0f);
    static constexpr float kCeilingDb = -3.0f;
    mastering.limiterCeilingDb.store (kCeilingDb);
    return dusk::audio::decibelsToGain (kCeilingDb);
}

// Export master renders the mastering chain on the loaded mix: the file is
// captured after the limiter, and the CD preset is 16-bit at 44.1 kHz.
std::optional<ScenarioResult> exportMasterPostLimiter (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    const auto source = ctx.tempDir() / "loud.wav";
    if (! writeMono (source, sine (1000.0f, 0.9f, 48000)))
        return ScenarioResult::fail ("could not write the source mix");

    auto& player = engine.getMasteringPlayer();
    if (! player.loadFile (source))
        return ScenarioResult::fail ("the mastering player would not load the mix");
    const float ceiling = setExportTestLimiter (ctx);
    ctx.cleanup ([&player] { player.unloadFile(); });

    const auto out = ctx.sessionDir() / "master-cd.wav";
    Render render;
    render.mode = BounceEngine::Mode::MasteringChain;
    render.sampleRate = 44100.0;
    render.wavBitDepth = 16;
    render.tailSeconds = 0.5;
    renderThen (ctx, out, render, [&ctx, out, ceiling] (bool ok, const std::string& error)
    {
        const auto master = readBack (out);
        if (ctx.expect (ok && master.has_value(), "the export failed: " + error))
        {
            const auto [leftPeak, rightPeak] = master->channelPeaks();
            ctx.note ("rate " + std::to_string (master->info.sampleRate) + ", bits "
                      + std::to_string (master->info.bitsPerSample) + ", left peak "
                      + std::to_string (leftPeak) + ", right peak " + std::to_string (rightPeak)
                      + ", ceiling " + std::to_string (ceiling));
            ctx.expect (std::abs (master->info.sampleRate - 44100.0) < 0.5, "the CD preset is not at 44.1 kHz");
            ctx.expect (master->info.bitsPerSample == 16 && ! master->info.isFloat, "the CD preset is not 16-bit PCM");
            ctx.expect (master->info.numChannels == 2, "the CD export is not stereo");
            ctx.expect (std::min (leftPeak, rightPeak) > 0.5f, "a CD WAV channel is nearly silent");
            ctx.expect (std::max (leftPeak, rightPeak) <= ceiling + 2.0f / 32768.0f,
                        "a decoded CD WAV sample exceeded the ceiling plus dither and rounding tolerance");
        }
        ctx.complete (ctx.verdict());
    });
    return std::nullopt;
}

std::optional<ScenarioResult> masteringMonoMonitor (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& player = engine.getMasteringPlayer();
    auto& feed = engine.getMasteringChain().getPhaseFeed();
    const auto oldStage = engine.getStage();
    const bool oldMono = engine.getMasteringMonoMonitor();
    ctx.cleanup ([&engine, &player, &feed, oldStage, oldMono]
    {
        player.stop();
        player.unloadFile();
        feed.discardPending();
        engine.setMasteringMonoMonitor (oldMono);
        engine.setStage (oldStage);
    });
    auto& params = ctx.session().mastering();
    ctx.keep (params.eqEnabled);
    ctx.keep (params.compEnabled);
    ctx.keep (params.limiterEnabled);
    params.eqEnabled.store (false);
    params.compEnabled.store (false);
    params.limiterEnabled.store (false);
    const auto left = sine (440.0f, 0.25f, 96000);
    const auto right = sine (997.0f, 0.08f, 96000);
    const auto source = ctx.tempDir() / "stereo-monitor.wav";
    dusk::audio::WriteSpec spec;
    spec.sampleRate = kRate;
    spec.numChannels = 2;
    spec.bitsPerSample = 32;
    {
        auto writer = dusk::audio::FileWriter::create (source, spec);
        const float* channels[] = { left.data(), right.data() };
        if (writer == nullptr || ! writer->write (channels, 2, (std::int64_t) left.size())
            || ! writer->flush())
            return ScenarioResult::fail ("could not write the asymmetric stereo mix");
    }
    engine.setStage (AudioEngine::Stage::Mastering);
    engine.setMasteringMonoMonitor (false);
    if (! player.loadFile (source))
        return ScenarioResult::fail ("could not load the asymmetric stereo mix");
    player.play();
    feed.discardPending();
    std::array<float, ScenarioContext::kBlockSize> feedL {}, feedR {};
    for (const bool mono : { false, true, false })
    {
        engine.setMasteringMonoMonitor (mono);
        float maxError = 0.0f, stereoDifference = 0.0f, outputPeak = 0.0f;
        for (int block = 0; block < 24; ++block)
        {
            if (! player.primeOfflineBlock (ScenarioContext::kBlockSize))
                return ScenarioResult::fail ("could not prime the live monitor block");
            ctx.pump (1);
            const auto chunk = feed.read (feedL.data(), feedR.data(), ScenarioContext::kBlockSize);
            if (! ctx.expect (chunk.samples == ScenarioContext::kBlockSize, "missing live stereo analysis block"))
                return ctx.verdict();
            if (block < 12) continue;
            for (std::size_t i = 0; i < feedL.size(); ++i)
            {
                ctx.expect (std::isfinite (feedL[i]) && std::isfinite (feedR[i])
                            && std::isfinite (ctx.lastBlock (0)[i]) && std::isfinite (ctx.lastBlock (1)[i]),
                            "the monitor or phase feed contains a non-finite sample");
                const float mid = 0.5f * feedL[i] + 0.5f * feedR[i];
                maxError = std::max ({ maxError,
                    std::abs (ctx.lastBlock (0)[i] - (mono ? mid : feedL[i])),
                    std::abs (ctx.lastBlock (1)[i] - (mono ? mid : feedR[i])) });
                stereoDifference = std::max (stereoDifference, std::abs (feedL[i] - feedR[i]));
                outputPeak = std::max (outputPeak, std::abs (ctx.lastBlock (0)[i]));
            }
        }
        ctx.expect (maxError < 1.0e-6f, mono ? "Mono did not fold only the live monitor"
                                             : "stereo monitoring differs from the analysis tap");
        ctx.expect (stereoDifference > 0.01f, "the analysis feed lost its stereo difference");
        ctx.expect (outputPeak > 0.01f, "the live monitor is silent");
    }
    player.stop();
    const auto baselinePath = ctx.sessionDir() / "master-stereo.wav";
    const auto monoPath = ctx.sessionDir() / "master-with-monitor-mono.wav";
    Render render;
    render.mode = BounceEngine::Mode::MasteringChain;
    render.sampleRate = 0.0;
    render.tailSeconds = 0.2;
    renderThen (ctx, baselinePath, render, [&ctx, baselinePath, monoPath, render] (bool ok, const std::string& error)
    {
        const auto baseline = readBack (baselinePath);
        if (! ctx.expect (ok && baseline.has_value(), "the stereo export failed: " + error))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        ctx.expect (ctx.engine().getMasteringChain().getPhaseFeed().pendingSamples() == 0,
                    "offline export entered the live analysis feed");
        ctx.engine().setMasteringMonoMonitor (true);
        renderThen (ctx, monoPath, render, [&ctx, baseline, monoPath] (bool monoOk, const std::string& monoError)
        {
            const auto monitored = readBack (monoPath);
            if (ctx.expect (monoOk && monitored.has_value(), "the Mono-monitor export failed: " + monoError)
                && ctx.expect (monitored->info.numChannels == 2 && baseline->info.numChannels == 2
                               && monitored->left.size() == baseline->left.size(), "export channel or frame count changed"))
            {
                float maxError = 0.0f, stereoDifference = 0.0f;
                for (std::size_t i = 0; i < baseline->left.size(); ++i)
                {
                    ctx.expect (std::isfinite (baseline->left[i]) && std::isfinite (baseline->right[i])
                                && std::isfinite (monitored->left[i]) && std::isfinite (monitored->right[i]),
                                "the export contains a non-finite sample");
                    maxError = std::max ({ maxError, std::abs (baseline->left[i] - monitored->left[i]),
                                          std::abs (baseline->right[i] - monitored->right[i]) });
                    stereoDifference = std::max (stereoDifference, std::abs (baseline->left[i] - baseline->right[i]));
                }
                ctx.expect (baseline->peak() > 0.01f && stereoDifference > 0.01f, "the reference export is silent or mono");
                ctx.expect (maxError <= 1.0e-6f, "Mono monitoring changed the exported stereo samples");
                ctx.expect (ctx.engine().getMasteringMonoMonitor(), "the export changed the monitor switch");
                ctx.expect (ctx.engine().getMasteringChain().getPhaseFeed().pendingSamples() == 0,
                            "Mono export entered the live analysis feed");
            }
            ctx.complete (ctx.verdict());
        });
    });
    return std::nullopt;
}

// A realtime Mixdown or stem bounce started in the MASTERING stage prints the mix, as
// one from MIXING does, and leaves the stage and its player ready to play again.
std::optional<ScenarioResult> realtimeRenderFromMastering (ScenarioContext& ctx)
{
    static constexpr int kLength = 24000;
    using Stage = AudioEngine::Stage;
    auto& engine = ctx.engine();
    auto& player = engine.getMasteringPlayer();
    ctx.cleanup ([&engine, &player, stage = engine.getStage()]
    {
        player.stop();
        player.unloadFile();
        engine.setStage (stage);
    });
    const auto take = ctx.tempDir() / "take.wav";
    const auto master = ctx.tempDir() / "earlier-mix.wav";
    if (! writeMono (take, sine (440.0f, 0.25f, kLength)) || ! writeMono (master, sine (997.0f, 0.5f, 10 * kLength)))
        return ScenarioResult::fail ("could not write the take and the mix");
    placeRegion (ctx, 0, take, 0, kLength);
    placeRegion (ctx, 1, take, 0, kLength);
    if (! player.loadFile (master)) return ScenarioResult::fail ("could not load the mix");

    struct Leg { Stage stage; BounceEngine::Mode mode; std::filesystem::path out; };
    using Mode = BounceEngine::Mode;
    const auto legs = std::make_shared<const std::vector<Leg>> (std::vector<Leg> {
        { Stage::Mixing,    Mode::MasterMix, ctx.sessionDir() / "mixing" / "song.wav" },
        { Stage::Mastering, Mode::MasterMix, ctx.sessionDir() / "mastering" / "song.wav" },
        { Stage::Mixing,    Mode::Stems,     ctx.sessionDir() / "mixing" / "song.wav" },
        { Stage::Mastering, Mode::Stems,     ctx.sessionDir() / "mastering" / "song.wav" },
    });

    auto next = std::make_shared<std::function<void (std::size_t)>>();
    std::weak_ptr<std::function<void (std::size_t)>> weakNext = next;
    ctx.cleanup ([next] {});
    *next = [&ctx, &engine, &player, legs, weakNext] (std::size_t index)
    {
        if (index == legs->size()) { ctx.complete (ctx.verdict()); return; }
        const auto& leg = (*legs)[index];
        std::error_code error;
        std::filesystem::create_directories (leg.out.parent_path(), error);
        engine.setStage (leg.stage);
        if (leg.stage == Stage::Mastering)
        {
            player.setPlayhead (0);
            player.play();
            float peak = 0.0f;
            for (int i = 0; i < 12; ++i)
            {
                ctx.expect (player.primeOfflineBlock (ScenarioContext::kBlockSize), "could not prime the mix");
                peak = ctx.pump (1);
            }
            ctx.expect (peak > 0.01f, "the mix was silent before the bounce");
            engine.beginRealtimeBounce();
            ctx.pump (1);
            player.stop();
            engine.endRealtimeBounce();
            ctx.expect (ctx.pump (4) < 1.0e-5f, "the stopped player replayed audio held across the bounce");
            player.play();
        }
        ctx.pump (4);
        Render render;
        render.mode = leg.mode;
        render.realtime = true;
        render.tailSeconds = 0.1;
        auto run = startRender (ctx, leg.out, render);
        if (run == nullptr) return;
        ctx.waitUntil ([&ctx, run]
        {
            ctx.pump (8);
            return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering();
        }, kRenderTimeoutMs,
        [&ctx, &engine, &player, legs, index, run, self = weakNext.lock()]
        {
            const auto& ended = (*legs)[index];
            const auto label = std::string (ended.stage == Stage::Mastering ? "from MASTERING" : "from MIXING")
                             + (ended.mode == Mode::Stems ? ", stems" : ", mix");
            ctx.expect (run->ok, label + ": failed with '" + run->error + "'");
            ctx.expect (engine.getStage() == ended.stage, label + ": left the stage it was started in");
            ctx.expect (engine.getTransport().isStopped(), label + ": left the transport running");
            if (ended.stage == Stage::Mastering && run->ok)
            {
                std::vector<std::filesystem::path> files { ended.out };
                if (ended.mode == Mode::Stems)
                {
                    files.clear();
                    for (const auto& stem : BounceEngine::collectStemTargets (ctx.session(), ended.out))
                        files.push_back (stem.file);
                    ctx.expect (files.size() >= 2, label + ": no stems to compare");
                }
                for (const auto& file : files)
                {
                    const auto name = file.filename().u8string();
                    const auto printed = readBack (file);
                    const auto expected = readBack (ended.out.parent_path().parent_path() / "mixing" / file.filename());
                    if (! ctx.expect (printed && expected && printed->left.size() == expected->left.size(),
                                      label + ": " + name + " is not as long as the one from MIXING"))
                        continue;
                    float difference = 0.0f;
                    for (std::size_t i = 0; i < expected->left.size(); ++i)
                        difference = std::max (difference, std::abs (printed->left[i] - expected->left[i]));
                    ctx.note (label + ": " + name + " peaks at " + std::to_string (printed->peak()) + ", differs by "
                              + std::to_string (difference));
                    ctx.expect (printed->peak() > 0.01f, label + ": " + name + " is silent");
                    ctx.expect (difference < 1.0e-4f, label + ": " + name + " is not the mix");
                }
                ctx.expect (! player.isPlaying(), label + ": the player goes on by itself afterwards");
                player.setPlayhead (0);
                player.play();
                float heard = 0.0f;
                for (int block = 0; block < 24; ++block)
                {
                    ctx.expect (player.primeOfflineBlock (ScenarioContext::kBlockSize), label + ": could not prime the player");
                    ctx.pump (1);
                    for (size_t i = 0; i < (size_t) ScenarioContext::kBlockSize; ++i)
                        heard = std::max (heard, std::abs (ctx.lastBlock (0)[i]));
                }
                player.stop();
                ctx.expect (heard > 0.1f, label + ": the player is silent afterwards");
            }
            if (self) (*self) (index + 1);
        }, "the realtime render never finished");
    };
    (*next) (0);
    return std::nullopt;
}

std::optional<ScenarioResult> realtimeRateChangeAtAcceptance (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    ctx.cleanup ([&engine] { engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize); });
    static constexpr int kLength = 24000;
    const auto take = ctx.tempDir() / "take.wav";
    if (! writeMono (take, sine (440.0f, 0.25f, kLength))) return ScenarioResult::fail ("could not write the take");
    placeRegion (ctx, 0, take, 0, kLength);
    const auto out = ctx.sessionDir() / "rate.wav";
    const std::string previous = "the previous mix";
    if (! writeBytes (out, previous)) return ScenarioResult::fail ("could not write the previous mix");

    Render render;
    render.realtime = true;
    render.tailSeconds = 0.1;
    render.onAccepted = [&engine] { engine.prepareForSelfTest (44100.0, ScenarioContext::kBlockSize); };
    auto run = startRender (ctx, out, render);
    if (run == nullptr) return std::nullopt;
    ctx.waitUntil ([&ctx, run]
    {
        ctx.pump (1);
        return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering();
    }, kRenderTimeoutMs, [&ctx, &engine, out, previous, run]
    {
        ctx.expect (! run->ok && run->error == BounceEngine::kDeviceChangedError,
                    "a rate change at acceptance ended with '" + run->error + "'");
        ctx.expect (fileBytes (out) == previous, "the previous mix changed");
        ctx.expect (engine.getTransport().isStopped(), "the transport started on the new device");
        ctx.complete (ctx.verdict());
    }, "the realtime render never finished");
    return std::nullopt;
}

// The captures of a realtime bounce are as long as the device's blocks when it begins.
// A device prepared anew with longer ones ends the bounce, also between the mixer's
// rest and the arming of the captures, which no block may then write.
std::optional<ScenarioResult> realtimeStopsWhenTheDeviceChanges (ScenarioContext& ctx)
{
    static constexpr int kLength = 24000;
    static constexpr int kLongBlock = 8192;
    auto& engine = ctx.engine();
    ctx.cleanup ([&engine]
    {
        engine.disarmRealtimeBounce();
        engine.endRealtimeBounce();
        engine.getStrip (0).setStemCapture (nullptr, nullptr);
        engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize);
    });

    AudioEngine::RtBounceSink sink;
    std::vector<float> left ((size_t) ScenarioContext::kBlockSize), right (left.size());
    int tapped = 0;
    const auto arm = [&]
    {
        return engine.armRealtimeBounce (&sink, 1, [&]
        {
            ++tapped;
            engine.getStrip (0).setStemCapture (left.data(), right.data());
        });
    };
    ctx.expect (engine.beginRealtimeBounce() == ScenarioContext::kBlockSize, "the captures were asked for another block size");
    ctx.expect (arm() && tapped == 1, "a bounce on an unchanged device was not armed");
    engine.prepareForSelfTest (kRate, kLongBlock);
    ctx.expect (engine.wasRealtimeBounceAborted(), "the armed bounce outlived the device change");
    ctx.expect (! arm() && tapped == 1, "the aborted bounce was armed again");
    ctx.expect (engine.beginRealtimeBounce() == kLongBlock, "the next bounce was not told of the longer blocks");
    ctx.expect (arm() && tapped == 2, "the next bounce was not armed");
    engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize);
    engine.disarmRealtimeBounce();
    engine.endRealtimeBounce();

    const auto take = ctx.tempDir() / "take.wav";
    if (! writeMono (take, sine (440.0f, 0.25f, kLength))) return ScenarioResult::fail ("could not write the take");
    placeRegion (ctx, 0, take, 0, kLength);
    placeRegion (ctx, 1, take, 0, kLength);

    auto next = std::make_shared<std::function<void (bool)>>();
    std::weak_ptr<std::function<void (bool)>> weakNext = next;
    ctx.cleanup ([next] {});
    *next = [&ctx, &engine, weakNext] (bool rolling)
    {
        const std::string label = rolling ? "changed while it printed" : "changed before it printed";
        const auto out = ctx.sessionDir() / (rolling ? "rolling" : "resting") / "song.wav";
        std::error_code ec;
        std::filesystem::create_directories (out.parent_path(), ec);
        Render render;
        render.mode = BounceEngine::Mode::Stems;
        render.realtime = true;
        render.tailSeconds = 0.1;
        auto run = startRender (ctx, out, render);
        if (run == nullptr) return;
        auto changed = std::make_shared<bool> (false);
        ctx.waitUntil ([&ctx, &engine, run, rolling, changed]
        {
            if (! *changed && (rolling ? engine.hasRealtimeBounceRolled() : engine.realtimeBounceRestedSamples() > 0))
            {
                engine.prepareForSelfTest (kRate, kLongBlock);
                *changed = true;
            }
            ctx.pump (1);
            return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering();
        }, kRenderTimeoutMs, [&ctx, &engine, run, rolling, changed, label, out, self = weakNext.lock()]
        {
            ctx.expect (*changed, label + ": the device never changed");
            ctx.expect (! run->ok && run->error == BounceEngine::kDeviceChangedError, label + ": ended with '" + run->error + "'");
            std::error_code listing;
            ctx.expect (std::filesystem::is_empty (out.parent_path(), listing) && ! listing, label + ": left a file behind");
            ctx.expect (engine.getTransport().isStopped(), label + ": left the transport running");
            engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize);
            if (rolling) ctx.complete (ctx.verdict());
            else if (self) (*self) (true);
        }, label + ": the realtime render never finished");
    };
    (*next) (false);
    return std::nullopt;
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP
// The mixer does not run on MASTERING, so what changes there, a compressor put in or
// an audio device prepared anew, has it settle its delays before the bounce prints.
// One stopped there lets go of the notes it was playing, on gear outside too.
std::optional<ScenarioResult> realtimeFromMasteringSettlesTheMixer (ScenarioContext& ctx)
{
    static constexpr int kLength = 24000;
    static constexpr int kLookAhead = 512;
    static constexpr int kKey = 61;
    using Stage = AudioEngine::Stage;
    auto& engine = ctx.engine();
    auto& strip = ctx.session().track (1).strip;
    auto& lane = engine.getAuxLaneStrip (0);
    auto& onAux = lane.getNativeClapSlot (0);
    ctx.keep (strip.compEnabled);
    ctx.keep (strip.auxSendDb[0]);
    ctx.cleanup ([&engine, &lane, &onAux, stage = engine.getStage()]
    {
        engine.setStage (stage);
        onAux.unload();
        lane.insertMode[0].store (AuxLaneStrip::kInsertEmpty);
    });
    const auto take = ctx.tempDir() / "take.wav";
    if (! writeMono (take, impulse (kLength, 4800))) return ScenarioResult::fail ("could not write the take");
    placeRegion (ctx, 1, take, 0, kLength);

    std::string error;
    lane.insertMode[0].store (AuxLaneStrip::kInsertPlugin);
    if (! ctx.expect (onAux.load (*ctx.fixture ("latency.clap"), kRate, ScenarioContext::kBlockSize, error, kLatencyFixtureId),
                      "the latency fixture did not load: " + error))
        return ctx.verdict();
    for (int i = 0; i < onAux.paramCount(); ++i)
        if (const auto* info = onAux.paramInfo (i); info != nullptr && info->name == "Look-ahead")
            onAux.setParamValue (info->id, kLookAhead);
    if (! ctx.expect (onAux.flushPendingWrites() && onAux.reactivate (kRate, ScenarioContext::kBlockSize, error)
                          && onAux.getLatencySamples() == kLookAhead,
                      "the latency fixture did not take its look-ahead: " + error))
        return ctx.verdict();
    strip.auxSendDb[0].store (0.0f);

    const auto fromMixing = ctx.sessionDir() / "mixing.wav", fromMastering = ctx.sessionDir() / "mastering.wav";
    Render realtime;
    realtime.realtime = true;
    realtime.tailSeconds = 0.1;
    const auto renderTo = [&ctx, realtime] (const std::filesystem::path& out, std::function<void()> then)
    {
        auto run = startRender (ctx, out, realtime);
        if (run == nullptr) return;
        auto rested = std::make_shared<std::optional<std::int64_t>>();
        ctx.waitUntil ([&ctx, run, rested]
        {
            auto& engine = ctx.engine();
            if (! *rested && ! engine.getTransport().isStopped()) *rested = engine.realtimeBounceRestedSamples();
            // One block at a time, or the mixer rests by chance before the transport rolls.
            ctx.pump (1);
            return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering();
        }, kRenderTimeoutMs, [&ctx, run, rested, out, then]
        {
            ctx.expect (rested->value_or (0) >= (std::int64_t) (0.05 * kRate),
                        out.filename().u8string() + " rolled before the mixer had rested");
            ctx.expect (run->ok, out.filename().u8string() + " failed with '" + run->error + "'");
            then();
        }, "the realtime render never finished");
    };

    // The two renders are the same, the delays of the aux and the compressor included.
    const auto compare = [&ctx, fromMixing, fromMastering]
    {
        const auto expected = readBack (fromMixing), printed = readBack (fromMastering);
        if (! ctx.expect (expected && printed && expected->left.size() == printed->left.size() && expected->peak() > 0.01f,
                          "the renders cannot be compared"))
            return;
        float difference = 0.0f;
        for (std::size_t i = 0; i < expected->left.size(); ++i)
            difference = std::max (difference, std::abs (printed->left[i] - expected->left[i]));
        ctx.note ("from MASTERING it differs by " + std::to_string (difference) + ", with the impulse at sample "
                  + std::to_string (argmaxAbs (printed->left)) + " rather than " + std::to_string (argmaxAbs (expected->left)));
        ctx.expect (difference < 1.0e-4f, "the bounce started before the mixer had settled");
    };

    const auto cancelWhileANoteSounds = [&ctx, &engine, realtime]
    {
        engine.setStage (Stage::Mixing);
        auto* const recorder = latencyFixturesIntoRecorders (ctx, 1, 16 * 480, { { kKey, 0 } });
        if (recorder == nullptr) { ctx.complete (ctx.verdict()); return; }
        engine.setStage (Stage::Mastering);
        auto run = startRender (ctx, ctx.sessionDir() / "cancelled.wav", realtime, {}, [] (BounceEngine& bounce, float progress)
        {
            if (progress > 0.05f) bounce.cancel();
        });
        if (run == nullptr) return;
        struct Roll
        {
            bool started = false;
            std::optional<std::chrono::steady_clock::time_point> stopped;
        };
        auto roll = std::make_shared<Roll>();
        ctx.waitUntil ([&ctx, &engine, run, roll]
        {
            const auto now = std::chrono::steady_clock::now();
            if (! engine.getTransport().isStopped()) roll->started = true;
            else if (roll->started && ! roll->stopped) roll->stopped = now;
            // The block behind the stop comes late, as from a device with long ones.
            if (roll->stopped && now - *roll->stopped < std::chrono::milliseconds (40)) return false;
            ctx.pump (1);
            return run->finished.load (std::memory_order_acquire) && ! run->bounce->isRendering();
        }, kRenderTimeoutMs, [&ctx, &engine, run, recorder]
        {
            ctx.expect (run->error == BounceEngine::kCancelledError, "the render was not cancelled: '" + run->error + "'");
            ctx.expect (engine.getStage() == Stage::Mastering, "the render left MASTERING");
            whenRecorderSettles (ctx, recorder, [&ctx] (const std::vector<RecordingMidiBackend::Message>& messages)
            {
                bool played = false, sounding = false;
                for (const auto& m : messages)
                {
                    const int kind = m.bytes[0] & 0xF0;
                    if (m.numBytes != 3 || m.bytes[1] != kKey || (kind != 0x80 && kind != 0x90)) continue;
                    sounding = kind == 0x90 && m.bytes[2] > 0;
                    played = played || sounding;
                }
                ctx.expect (played, "the note never went out");
                ctx.expect (! sounding, "the note was left sounding outside when the render was cancelled");
            });
        }, "the cancelled render never finished");
    };

    engine.setStage (Stage::Mixing);
    strip.compEnabled.store (true);
    ctx.pump (40);
    renderTo (fromMixing, [&ctx, &engine, &strip, renderTo, fromMastering, compare, cancelWhileANoteSounds]
    {
        strip.compEnabled.store (false);
        ctx.pump (40);
        engine.setStage (Stage::Mastering);
        engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize);
        strip.compEnabled.store (true);
        ctx.pump (4);
        renderTo (fromMastering, [compare, cancelWhileANoteSounds]
        {
            compare();
            cancelWhileANoteSounds();
        });
    });
    return std::nullopt;
}
#endif

std::optional<ScenarioResult> masteringPhaseContinuity (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& player = engine.getMasteringPlayer();
    auto& feed = engine.getMasteringChain().getPhaseFeed();
    const auto oldStage = engine.getStage();
    ctx.cleanup ([&engine, &player, &feed, oldStage]
    {
        player.stop();
        player.unloadFile();
        feed.discardPending();
        engine.setStage (oldStage);
    });
    constexpr int kFrames = 3 * dusk::audio::BufferedFileReader::kDefaultWindowFrames;
    const auto source = ctx.tempDir() / "phase-continuity.wav";
    if (! writeMono (source, sine (440.0f, 0.1f, kFrames)))
        return ScenarioResult::fail ("could not write the continuity mix");
    engine.setStage (AudioEngine::Stage::Mastering);
    if (! player.loadFile (source))
        return ScenarioResult::fail ("could not load the continuity mix");
    feed.discardPending();
    std::array<float, ScenarioContext::kBlockSize> left {}, right {};
    const auto block = [&] (bool prime = true)
    {
        if (prime) ctx.expect (player.primeOfflineBlock (ScenarioContext::kBlockSize), "could not prime a continuity block");
        ctx.pump (1);
        const auto chunk = feed.read (left.data(), right.data(), ScenarioContext::kBlockSize);
        if (prime) ctx.expect (chunk.samples == ScenarioContext::kBlockSize, "missing primed continuity block");
        return chunk;
    };
    player.play();
    const auto first = block();
    const auto adjacent = block();
    ctx.expect (first.samples == ScenarioContext::kBlockSize && adjacent.samples == ScenarioContext::kBlockSize,
                "normal playback did not enter the phase feed");
    ctx.expect (first.generation == adjacent.generation
                && adjacent.sequence == first.sequence + first.samples, "adjacent playback lost continuity");
    player.setPlayhead (player.getPlayhead());
    const auto seek = block();
    ctx.expect (seek.generation != adjacent.generation, "a same-position seek retained the FFT window");
    player.stop();
    const auto stopped = block();
    const auto tail = block();
    ctx.expect (stopped.samples == ScenarioContext::kBlockSize && tail.samples == ScenarioContext::kBlockSize,
                "stopped-chain tails were excluded from analysis");
    ctx.expect (stopped.generation != seek.generation && tail.generation == stopped.generation,
                "Stop did not start one continuous tail generation");

    player.play();
    const auto resumed = block();
    ctx.expect (resumed.generation != tail.generation, "Play did not reset continuity");
    engine.suspendProcessing();
    ctx.pump (1);
    engine.resumeProcessing();
    const auto gated = block();
    ctx.expect (gated.generation != resumed.generation, "a process-gate interval retained old analysis");

    player.setPlayhead (kFrames - 4096);
    const auto missing = block (false);
    ctx.expect (missing.samples == 0, "an unavailable reader block entered phase analysis");
    const auto recovered = block();
    ctx.expect (recovered.samples == ScenarioContext::kBlockSize && recovered.generation != gated.generation,
                "a recovered reader block reused the pre-gap generation");
    player.setPlayhead (kFrames - 128);
    const auto final = block();
    const auto eofTail = block();
    ctx.expect (! player.isPlaying(), "the player did not reach EOF");
    ctx.expect (final.samples == ScenarioContext::kBlockSize && eofTail.samples == ScenarioContext::kBlockSize
                && final.generation == eofTail.generation, "EOF split the limiter tail from its final block");
    engine.prepareForSelfTest (96000.0, ScenarioContext::kBlockSize);
    ctx.cleanup ([&engine] { engine.prepareForSelfTest (kRate, ScenarioContext::kBlockSize); });
    const auto prepared = block();
    ctx.expect (prepared.generation != eofTail.generation && std::abs (prepared.sampleRate - 96000.0) < 0.5,
                "a device-rate change retained old phase metadata");
    engine.setStage (AudioEngine::Stage::Mixing);
    ctx.pump (1);
    engine.setStage (AudioEngine::Stage::Mastering);
    const auto returned = block();
    ctx.expect (returned.generation != prepared.generation, "leaving and returning to Mastering retained old analysis");
    return ctx.verdict();
}

// The export presets that do not leave the session rate. Every export plays the
// loaded mix through the mastering chain; `check` inspects the file.
std::optional<ScenarioResult> exportMaster (ScenarioContext& ctx, const std::vector<float>& mix,
                                            const Render& render, const char* name,
                                            std::function<void (const std::filesystem::path&)> check)
{
    auto& player = ctx.engine().getMasteringPlayer();
    const auto source = ctx.tempDir() / "mix.wav";
    if (! writeMono (source, mix))
        return ScenarioResult::fail ("could not write the source mix");
    if (! player.loadFile (source))
        return ScenarioResult::fail ("the mastering player would not load the mix");
    ctx.cleanup ([&player] { player.unloadFile(); });

    const auto out = ctx.sessionDir() / name;
    renderThen (ctx, out, render, [&ctx, out, check] (bool ok, const std::string& error)
    {
        if (ctx.expect (ok, "the export failed: " + error))
            check (out);
        ctx.complete (ctx.verdict());
    });
    return std::nullopt;
}

// WAV 24-bit keeps the session rate: the preset passes no rate of its own.
std::optional<ScenarioResult> exportMasterWav24 (ScenarioContext& ctx)
{
    static constexpr double kExportRate = 96000.0;
    auto& engine = ctx.engine();
    const auto previousRate = engine.getTimelineSampleRate();
    ctx.cleanup ([&engine, previousRate] { engine.prepareForSelfTest (previousRate, ScenarioContext::kBlockSize); });
    engine.prepareForSelfTest (kExportRate, ScenarioContext::kBlockSize);
    const float ceiling = setExportTestLimiter (ctx);
    Render render;
    render.mode = BounceEngine::Mode::MasteringChain;
    render.sampleRate = 0.0;
    render.tailSeconds = 0.5;
    return exportMaster (ctx, sine (1000.0f, 0.9f, 48000), render, "master.wav",
                         [&ctx, ceiling] (const std::filesystem::path& out)
    {
        const auto master = readBack (out);
        if (! ctx.expect (master.has_value(), "the export wrote no readable file"))
            return;
        const auto& info = master->info;
        const auto [leftPeak, rightPeak] = master->channelPeaks();
        ctx.note ("rate " + std::to_string (info.sampleRate) + ", bits " + std::to_string (info.bitsPerSample)
                  + ", channels " + std::to_string (info.numChannels) + ", left peak " + std::to_string (leftPeak)
                  + ", right peak " + std::to_string (rightPeak) + ", ceiling " + std::to_string (ceiling));
        ctx.expect (std::abs (info.sampleRate - kExportRate) < 0.5, "the 24-bit preset is not at the session rate");
        ctx.expect (info.bitsPerSample == 24 && ! info.isFloat, "the 24-bit preset is not 24-bit PCM");
        ctx.expect (info.numChannels == 2, "the export is not stereo");
        ctx.expect (std::min (leftPeak, rightPeak) > 0.5f, "a 24-bit WAV channel is nearly silent");
        ctx.expect (std::max (leftPeak, rightPeak) <= ceiling + 1.0f / 8388608.0f,
                    "a decoded 24-bit WAV sample exceeded the ceiling plus rounding tolerance");
    });
}

// MP3 320 kbps: every frame header carries MPEG-1 Layer III at 320 kbps and the
// session's 48 kHz.
std::optional<ScenarioResult> exportMasterMp3 (ScenarioContext& ctx)
{
   #if DUSKSTUDIO_HAS_LAME
    Render render;
    render.mode = BounceEngine::Mode::MasteringChain;
    render.format = BounceEngine::Format::Mp3;
    render.sampleRate = 0.0;
    render.tailSeconds = 0.5;
    const auto mix = sine (1000.0f, 0.25f, (int) kRate);
    // An MPEG-1 Layer III frame holds 1152 samples, so the mix and its tail
    // need at least this many.
    const auto minFrames = (int) std::ceil (((double) mix.size() + render.tailSeconds * kRate) / 1152.0);
    return exportMaster (ctx, mix, render, "master.mp3",
                         [&ctx, minFrames] (const std::filesystem::path& out)
    {
        std::vector<unsigned char> bytes;
        if (std::FILE* file = std::fopen (out.u8string().c_str(), "rb"))
        {
            unsigned char chunk[4096];
            std::size_t got = 0;
            while ((got = std::fread (chunk, 1, sizeof (chunk), file)) > 0)
                bytes.insert (bytes.end(), chunk, chunk + got);
            std::fclose (file);
        }
        std::size_t at = 0;
        if (bytes.size() >= 10 && bytes[0] == 'I' && bytes[1] == 'D' && bytes[2] == '3')
            at = 10 + (((std::size_t) bytes[6] & 0x7F) << 21 | ((std::size_t) bytes[7] & 0x7F) << 14
                       | ((std::size_t) bytes[8] & 0x7F) << 7 | ((std::size_t) bytes[9] & 0x7F));
        // At 320 kbps and 48 kHz an MPEG-1 Layer III frame is 144 * 320000 / 48000
        // = 960 bytes, plus one when the padding bit is set.
        int frames = 0, wrong = 0;
        while (at + 4 <= bytes.size() && bytes[at] == 0xFF && (bytes[at + 1] & 0xE0) == 0xE0)
        {
            const int version = (bytes[at + 1] >> 3) & 3;
            const int layer   = (bytes[at + 1] >> 1) & 3;
            const int rate    = (bytes[at + 2] >> 4) & 0xF;
            const int srIndex = (bytes[at + 2] >> 2) & 3;
            const int padding = (bytes[at + 2] >> 1) & 1;
            const auto length = (std::size_t) (960 + padding);
            if (length > bytes.size() - at)
                break;
            if (version != 3 || layer != 1 || rate != 14 || srIndex != 1)
                ++wrong;
            ++frames;
            at += length;
        }
        ctx.note (std::to_string (frames) + " frames, " + std::to_string (wrong) + " not 320 kbps MPEG-1 Layer III at 48 kHz, "
                  + std::to_string (bytes.size() - std::min (at, bytes.size())) + " trailing bytes");
        ctx.expect (frames >= minFrames, "the MP3 export has " + std::to_string (frames) + " frames, short of the "
                                             + std::to_string (minFrames) + " the mix and its tail need");
        ctx.expect (wrong == 0, "an MP3 frame is not 320 kbps MPEG-1 Layer III at 48 kHz");
    });
   #else
    (void) ctx;
    return noMp3Encoder();
   #endif
}

// The CD preset's dither is TPDF at +/-1 LSB and not noise-shaped. On a silent
// mix the file holds the dither alone: a triangular +/-1 LSB draw rounds to +1
// or -1 LSB one time in eight each and to 0 the rest, and an unshaped (white)
// dither leaves neighbouring samples uncorrelated, where a shaped one would
// correlate them.
std::optional<ScenarioResult> exportMasterDither (ScenarioContext& ctx)
{
    Render render;
    render.mode = BounceEngine::Mode::MasteringChain;
    render.sampleRate = 44100.0;
    render.wavBitDepth = 16;
    render.tailSeconds = 0.5;
    return exportMaster (ctx, std::vector<float> (48000, 0.0f), render, "master-cd.wav",
                         [&ctx] (const std::filesystem::path& out)
    {
        const auto master = readBack (out);
        if (! ctx.expect (master.has_value(), "the export wrote no readable file"))
            return;
        ctx.expect (master->info.bitsPerSample == 16, "the CD preset is not 16-bit");
        std::int64_t total = 0, up = 0, down = 0, wide = 0;
        double lag0 = 0.0, lag1 = 0.0;
        for (const auto* channel : { &master->left, &master->right })
        {
            long previous = 0;
            for (const float s : *channel)
            {
                const long lsb = std::lround (s * 32768.0f);
                if (lsb > 1 || lsb < -1) ++wide;
                if (lsb == 1) ++up;
                if (lsb == -1) ++down;
                lag0 += (double) (lsb * lsb);
                lag1 += (double) (lsb * previous);
                previous = lsb;
                ++total;
            }
        }
        const double pUp = (double) up / (double) std::max<std::int64_t> (1, total);
        const double pDown = (double) down / (double) std::max<std::int64_t> (1, total);
        const double r1 = lag0 > 0.0 ? lag1 / lag0 : 1.0;
        ctx.note ("samples " + std::to_string (total) + ", +1 LSB " + std::to_string (pUp) + ", -1 LSB "
                  + std::to_string (pDown) + ", wider " + std::to_string (wide) + ", lag-1 correlation "
                  + std::to_string (r1));
        ctx.expect (total > 44100, "the export is too short to measure the dither");
        ctx.expect (wide == 0, "the dither on silence reaches past 1 LSB");
        ctx.expect (pUp > 0.1 && pUp < 0.15 && pDown > 0.1 && pDown < 0.15,
                    "the dither does not round like a +/-1 LSB triangular draw");
        ctx.expect (std::abs (r1) < 0.05, "neighbouring dither samples correlate, so the dither is shaped");
    });
}

// Asks for a render of every kind while something the engine would play is still
// loading. Each is refused with `reason` and leaves the earlier file as it was.
// False when one started, which ends the case once that render has stopped.
bool everyRenderIsRefused (ScenarioContext& ctx, const std::string& reason)
{
    auto bounce = std::make_shared<BounceEngine> (ctx.engine(), ctx.session());
    ctx.cleanup ([bounce] { bounce->cancel(); });
    auto accepted = std::make_shared<int> (0);
    bounce->onAccepted = [accepted] { ++*accepted; };
    const auto output = ctx.tempDir() / "render.wav";
    const std::string sentinel = "existing output must survive refusal";
    if (! ctx.expect (dusk::fs::writeStringToFile (output, sentinel), "could not seed the existing output"))
    { ctx.complete (ctx.verdict()); return false; }
    for (int attempt = 0; attempt < 6; ++attempt)
    {
        const bool started = attempt == 5
            ? bounce->startFreeze (0, output, 48000, kRate, 256)
            : bounce->start (output, kRate, 256, 0.0,
                attempt == 2 ? BounceEngine::Mode::MasteringChain
                    : attempt == 1 || attempt == 4 ? BounceEngine::Mode::Stems : BounceEngine::Mode::MasterMix,
                BounceEngine::Format::Wav, 320, 24, attempt == 3 || attempt == 4);
        ctx.expect (! started, "a render started over something still loading, at attempt " + std::to_string (attempt));
        if (started)
        {
            bounce->cancel();
            ctx.waitUntil ([bounce] { return ! bounce->isRendering(); }, kRenderTimeoutMs,
                [&ctx] { ctx.complete (ctx.verdict()); }, "the wrongly accepted render did not stop");
            return false;
        }
        ctx.expect (bounce->getLastError() == reason, "the refusal said '" + bounce->getLastError() + "'");
        ctx.expect (! bounce->isRendering() && *accepted == 0, "refusal changed render state or accepted the target");
        ctx.expect (dusk::fs::loadFileAsString (output) == sentinel, "refusal changed the existing output");
    }
    return true;
}

// A plug-in still on its way into a slot would be missing from the file, or come
// in part way. One whose file is not there fails, but only once its load is back.
std::optional<ScenarioResult> pendingPlugInRefusesRender (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& slot = engine.getChannelStrip (0).getPluginSlot();
    if (slot.holdsPlugin()) return ScenarioResult::skip ("requires an empty plug-in slot");
    ctx.cleanup ([&slot] { slot.unload(); });
    oopstub::allowStandardVst3 (ctx, engine.getPluginManager());
    PluginDescriptor missing;
    missing.name = "Missing";
    missing.formatName = "VST3";
    missing.location = (ctx.tempDir() / "Missing.vst3").string();
    slot.loadFromDescriptorAsync (missing, [] (bool, auto) {});
    if (! ctx.expect (slot.isAsyncLoadPending(), "the load came back before a render could be asked for"))
        return ctx.verdict();
    if (! everyRenderIsRefused (ctx, "Wait for plug-in loading to finish, then render again.")) return std::nullopt;
    ctx.waitUntil ([&engine] { return ! engine.hasPendingPluginLoads(); }, 10000, [&ctx]
    {
        Render render;
        render.tailSeconds = 0.1;
        renderThen (ctx, ctx.tempDir() / "after.wav", render, [&ctx] (bool ok, const std::string& error)
        {
            ctx.expect (ok, "the render after the load failed: " + error);
            ctx.complete (ctx.verdict());
        });
    }, "the missing plug-in's load never came back");
    return std::nullopt;
}

std::optional<ScenarioResult> pendingInstrumentRefusesRender (ScenarioContext& ctx, bool restoring)
{
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    auto& engine = ctx.engine();
    auto& track = ctx.session().track (0);
    const auto path = ctx.tempDir() / "pending.sfz";
    if (! dusk::fs::writeStringToFile (path, "<region> sample=*sine key=60"))
        return ScenarioResult::fail ("could not write the pending instrument");
    ctx.keep (engine.getChannelStrip (0).insertMode);
    ctx.keep (track.mode);
    ctx.keep (track.frozen);
    ctx.cleanup ([&engine, &track, regions = track.midiRegions.current(),
                  savedPath = track.nativeMultisamplePath, locator = track.nativeMultisampleLocator,
                  state = track.nativeMultisampleStateBase64]
    {
        engine.cancelNativeMultisampleLoad (0);
        engine.suspendProcessing();
        engine.getChannelStrip (0).unloadNativeMultisample();
        engine.resumeProcessing();
        track.nativeMultisamplePath = savedPath;
        track.nativeMultisampleLocator = locator;
        track.nativeMultisampleStateBase64 = state;
        track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (regions));
    });
    track.mode.store ((int) Track::Mode::Midi);
    track.frozen.store (false);
    MidiRegion region;
    region.lengthInSamples = 48000;
    region.lengthInTicks = 1920;
    region.notes.push_back ({ 1, 60, 100, 0, 960 });
    track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (1, region));
    auto held = std::make_shared<bool> (true);
    engine.setAssetRenderActive (true);
    ctx.cleanup ([&engine, held] { if (*held) engine.setAssetRenderActive (false); });
    if (! engine.requestNativeMultisampleLoad (0, path, {}, {}, -1, restoring))
        return ScenarioResult::fail ("could not queue the pending instrument");
    ctx.expect (engine.hasPendingMultisampleLoads(), "the instrument was not pending");
    if (! everyRenderIsRefused (ctx, "Wait for soundfont loading to finish, then render again.")) return std::nullopt;
    engine.setAssetRenderActive (false);
    *held = false;
    ctx.waitUntil ([&engine] { engine.serviceMultisampleLoads(); return ! engine.hasPendingMultisampleLoads(); },
        10000, [&ctx, &engine]
        {
            if (! ctx.expect (engine.getChannelStrip (0).getNativeMultisampleSlot().getInstance() != nullptr,
                              "the instrument did not load after refusal"))
            { ctx.complete (ctx.verdict()); return; }
            const auto rendered = ctx.tempDir() / "loaded.wav";
            Render render;
            render.tailSeconds = 0.0;
            renderThen (ctx, rendered, render, [&ctx, rendered] (bool ok, const std::string& error)
            {
                ctx.expect (ok, "the loaded instrument could not render: " + error);
                const auto audio = readBack (rendered);
                ctx.expect (audio && audio->peak() > 0.001f, "the loaded instrument rendered silently");
                ctx.complete (ctx.verdict());
            });
        }, "the pending instrument did not settle");
    return std::nullopt;
   #else
    (void) ctx; (void) restoring;
    return ScenarioResult::skip ("built without native multisample instruments");
   #endif
}

std::optional<ScenarioResult> refuseRenderDuringTake (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (0);
    ctx.keep (session.deviceCaptureChannels);
    ctx.keep (session.countInEnabled);
    ctx.keep (track.inputSource);
    ctx.keep (track.recordArmed);
    ctx.keep (track.mode);
    session.deviceCaptureChannels.store (2);
    session.countInEnabled.store (false);
    track.mode.store ((int) Track::Mode::Mono);
    track.inputSource.store (0);
    session.setTrackArmed (0, true);
    engine.record();
    if (! engine.getTransport().isRecording()) return ScenarioResult::fail ("could not start the take");
    ctx.pump (8);
    const auto target = ctx.sessionDir() / "during-take.wav";
    auto bounce = std::make_shared<BounceEngine> (engine, session);
    ctx.cleanup ([bounce] { bounce->cancel(); });
    const bool started = bounce->start (target, kRate, 1024, 5.0, BounceEngine::Mode::MasterMix);
    if (started) bounce->cancel();
    ctx.expect (! started && bounce->getLastError() == "Stop recording before rendering.",
                "the bounce was not refused during a take");
    ctx.expect (! engine.isRenderClaimed() && engine.getTransport().isRecording(),
                "the refused render interfered with the take");
    ctx.pump (8);
    engine.stop();
    ctx.expect (track.regions.size() == 1 && track.regions.front().lengthInSamples == 16 * ScenarioContext::kBlockSize,
                "the take did not reach Stop");
    return ctx.verdict();
}

// One render at a time drives the engine. A second worker is refused in every
// mode while the first runs, before it accepts its target: from there on it may
// close the mix the first one is reading.
std::optional<ScenarioResult> oneRenderAtATime (ScenarioContext& ctx)
{
    static constexpr int kLength = 48000;
    auto& engine = ctx.engine();
    auto& player = engine.getMasteringPlayer();
    const auto source = ctx.tempDir() / "tone.wav";
    if (! writeMono (source, sine (440.0f, 0.25f, kLength)) || ! player.loadFile (source))
        return ScenarioResult::fail ("could not lay out the mix");
    ctx.cleanup ([&player] { player.unloadFile(); });
    placeRegion (ctx, 0, source, 0, kLength);

    // The first worker detaches the device on this thread, so it cannot get
    // past its start until the refusals below are done.
    Render exportMix;
    exportMix.mode = BounceEngine::Mode::MasteringChain;
    exportMix.tailSeconds = 0.1;
    const auto master = ctx.sessionDir() / "master.wav";
    auto first = startRender (ctx, master, exportMix);
    if (first == nullptr) return std::nullopt;

    auto second = std::make_shared<BounceEngine> (engine, ctx.session());
    ctx.cleanup ([second] { second->cancel(); });
    auto accepted = std::make_shared<int> (0);
    second->onAccepted = [accepted] { ++*accepted; };
    const auto target = ctx.sessionDir() / "second.wav";
    const std::string kept = "existing output must survive refusal";
    if (! dusk::fs::writeStringToFile (target, kept))
        return ScenarioResult::fail ("could not seed the second target");
    const auto refused = [&ctx, second, accepted, target, kept] (bool started, const std::string& what)
    {
        ctx.expect (! started && ! second->isRendering(), what + " started during a master export");
        ctx.expect (second->getLastError() == "Another render is running. Finish or cancel it first.",
                    what + " was refused with '" + second->getLastError() + "'");
        ctx.expect (*accepted == 0, what + " accepted its target before it was refused");
        ctx.expect (dusk::fs::loadFileAsString (target) == kept, what + " changed its target");
    };
    using Mode = BounceEngine::Mode;
    const auto start = [second, target] (Mode mode, bool realtime)
    {
        return second->start (target, kRate, 1024, 0.1, mode, BounceEngine::Format::Wav, 320, 24, realtime);
    };
    refused (start (Mode::MasterMix, false), "a mixdown");
    refused (start (Mode::MasterMix, true), "a realtime mixdown");
    refused (start (Mode::Stems, false), "a stem bounce");
    refused (start (Mode::MasteringChain, false), "a second master export");
    refused (second->startFreeze (0, target, kLength, kRate), "a freeze");
    refused (second->renderFreezeTrack (0, target, kLength, kRate), "a direct freeze");
    second->cancel();

    // The live engine is still up here, as it is all through a realtime bounce.
    auto& transport = engine.getTransport();
    const auto stood = transport.getPlayhead();
    transport.locate (stood + 4800);
    ctx.expect (transport.getPlayhead() == stood, "a locate moved the playhead under a render");
    ctx.session().pendingTransportPlayhead.store (stood + 4800);
    ctx.session().pendingTransportAction.store ((int) PendingTransportAction::Play);
    engine.serviceTransportRequests();
    ctx.expect (transport.isStopped() && transport.getPlayhead() == stood,
                "a control surface moved the transport under a render");

    ctx.waitUntil ([first] { return first->finished.load (std::memory_order_acquire); }, kRenderTimeoutMs,
        [&ctx, &engine, first, second, master, target, accepted]
        {
            ctx.expect (first->ok, "the first render failed: " + first->error);
            const auto audio = readBack (master);
            ctx.expect (audio && audio->info.numFrames == kLength + 4800 && audio->peak() > 0.01f,
                        "the first render's file is not whole");
            if (! ctx.expect (second->start (target, kRate, 1024, 0.1), "the next render was refused: " + second->getLastError()))
            {
                ctx.complete (ctx.verdict());
                return;
            }
            ctx.expect (*accepted == 1, "the next render did not accept its target");
            ctx.waitUntil ([second] { return ! second->isRendering(); }, kRenderTimeoutMs, [&ctx, &engine, second]
            {
                ctx.expect (second->getLastError().empty(), "the next render failed: " + second->getLastError());
                ctx.expect (! engine.isRenderClaimed(), "a finished render still holds the engine");

                // The UI's timer may not run between a press and the render's end.
                auto& stopped = engine.getTransport();
                const auto stands = stopped.getPlayhead();
                ctx.expect (engine.claimRender(), "the engine could not be claimed again");
                ctx.session().pendingTransportPlayhead.store (stands + 4800);
                ctx.session().pendingTransportAction.store ((int) PendingTransportAction::Play);
                engine.releaseRender();
                engine.serviceTransportRequests();
                ctx.expect (stopped.isStopped() && stopped.getPlayhead() == stands,
                            "a press under a render moved the transport after it");
                ctx.complete (ctx.verdict());
            }, "the next render never finished");
        }, "the first render never finished");
    return std::nullopt;
}

// A render whose transport or player something else stops or moves ends with an
// error and leaves the earlier file, instead of finishing one that is silent or
// jumps from there on.
std::optional<ScenarioResult> interruptedRenderKeepsPreviousFile (ScenarioContext& ctx)
{
    static constexpr int kLength = 480000;
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    auto& player = engine.getMasteringPlayer();
    const auto source = ctx.tempDir() / "tone.wav";
    if (! writeMono (source, sine (440.0f, 0.25f, kLength)) || ! player.loadFile (source))
        return ScenarioResult::fail ("could not lay out the mix");
    const bool loopWas = transport.isLoopEnabled();
    const auto startWas = transport.getLoopStart(), endWas = transport.getLoopEnd();
    ctx.cleanup ([&transport, &player, loopWas, startWas, endWas]
    {
        player.unloadFile();
        transport.setLoopRange (startWas, endWas);
        transport.setLoopEnabled (loopWas);
    });
    placeRegion (ctx, 0, source, 0, kLength);

    using Mode = BounceEngine::Mode;
    struct Leg { std::string name; Mode mode; std::function<void()> disturb; };
    const auto stop = [&transport] { transport.setState (Transport::State::Stopped); };
    const auto locate = [&transport] { transport.requestLocate (0); };
    const auto loop = [&transport]
    {
        transport.setLoopRange (0, 24000);
        transport.setLoopEnabled (true);
    };
    auto legs = std::make_shared<std::vector<Leg>> (std::vector<Leg> {
        { "a master export with its player stopped", Mode::MasteringChain, [&player] { player.stop(); } },
        { "a master export with its player moved",   Mode::MasteringChain, [&player] { player.setPlayhead (0); } },
        { "a mixdown with the transport stopped",    Mode::MasterMix,      stop },
        { "a mixdown with the playhead moved",       Mode::MasterMix,      locate },
        { "a mixdown with loop switched on",         Mode::MasterMix,      loop },
        { "stems with the transport stopped",        Mode::Stems,          stop },
        { "a freeze with the playhead moved",        Mode::FreezeTrack,    locate } });

    auto next = std::make_shared<std::function<void (std::size_t)>>();
    std::weak_ptr<std::function<void (std::size_t)>> weakNext = next;
    ctx.cleanup ([next] {});
    *next = [&ctx, legs, weakNext] (std::size_t index)
    {
        if (index == legs->size())
        {
            ctx.complete (ctx.verdict());
            return;
        }
        const auto& leg = (*legs)[index];
        const auto base = ctx.sessionDir() / ("interrupted-" + std::to_string (index) + ".wav");
        auto target = base;
        if (leg.mode == Mode::Stems)
            target = BounceEngine::collectStemTargets (ctx.session(), base).front().file;
        const bool replaces = leg.mode != Mode::FreezeTrack;
        const std::string previous = "an earlier file, kept byte for byte";
        if (replaces && ! dusk::fs::writeStringToFile (target, previous))
        {
            ctx.complete (ScenarioResult::fail ("could not lay out the earlier file"));
            return;
        }
        Render render;
        render.mode = leg.mode;
        render.tailSeconds = 0.1;
        render.freezeSamples = kLength;
        auto disturbed = std::make_shared<std::atomic<bool>> (false);
        auto run = startRender (ctx, base, render, {}, [disturbed, disturb = leg.disturb] (BounceEngine&, float progress)
        {
            if (progress > 0.25f && ! disturbed->exchange (true)) disturb();
        });
        if (run == nullptr) return;
        ctx.waitUntil ([run] { return run->finished.load (std::memory_order_acquire); }, kRenderTimeoutMs,
            [&ctx, run, disturbed, target, replaces, previous, name = leg.name, index, next = weakNext.lock()]
            {
                ctx.expect (disturbed->load(), name + " was never disturbed");
                ctx.expect (! run->ok, name + " reported success");
                ctx.expect (run->error == "Playback was stopped or moved during the render",
                            name + " reported '" + run->error + "'");
                std::error_code ignored;
                ctx.expect (replaces ? dusk::fs::loadFileAsString (target) == previous
                                     : ! std::filesystem::exists (target, ignored),
                            name + (replaces ? " changed the earlier file" : " left its file behind"));
                ctx.expect (! ctx.engine().isRenderClaimed(), name + " still holds the engine");
                ctx.engine().getTransport().setLoopEnabled (false);
                (*next) (index + 1);
            }, leg.name + " never finished");
    };
    (*next) (0);
    return std::nullopt;
}

const ScenarioRegistrar mixRegistrar { Scenario {
    "bounce.master_mix_file", { "bounce" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return masterMixFile (ctx); }, 120000 } };
const ScenarioRegistrar firstSoundRegistrar { Scenario {
    "bounce.first_sounds_print_at_level", { "bounce", "aux", "bus" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return firstSoundsPrintAtTheirLevel (ctx); }, 120000 } };
const ScenarioRegistrar wholeSongLoopRegistrar { Scenario {
    "bounce.whole_song_ignores_playback_loop", { "bounce", "stems", "freeze", "loop" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return wholeSongIgnoresPlaybackLoop (ctx); }, 180000 } };
const ScenarioRegistrar offlineMidiRegistrar { Scenario {
    "bounce.offline_midi_isolation", { "bounce", "stems", "freeze", "midi", "sync" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return offlineMidiIsolation (ctx); }, 180000 } };
const ScenarioRegistrar offlineHardwareRegistrar { Scenario {
    "bounce.offline_hardware_is_dry", { "bounce", "stems", "freeze", "hardware" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return offlineHardwareIsDry (ctx); }, 180000 } };
const ScenarioRegistrar freezeGateRegistrar { Scenario {
    "bounce.freeze_ignores_mix_gate", { "bounce", "freeze", "mute", "solo" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return freezeIgnoresMixGate (ctx); }, 180000 } };
const ScenarioRegistrar offlineCueRegistrar { Scenario {
    "bounce.offline_cue_does_not_print", { "bounce", "aux", "cue" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return offlineCueDoesNotPrint (ctx); }, 180000 } };
const ScenarioRegistrar defaultRateRegistrar { Scenario {
    "bounce.default_rate_without_device", { "bounce", "stems", "freeze", "rate" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return defaultRenderRateWithoutDevice (ctx); }, 180000 } };
const ScenarioRegistrar mp3Registrar { Scenario {
    "bounce.mp3_by_format", { "bounce", "mp3" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return mp3Bounce (ctx); }, 120000 } };
const ScenarioRegistrar clickRegistrar { Scenario {
    "bounce.metronome_never_prints", { "bounce", "metronome" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return metronomeNeverPrints (ctx); }, 120000 } };
const ScenarioRegistrar faderRegistrar { Scenario {
    "bounce.captures_post_master_fader", { "bounce" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return capturesPostMasterFader (ctx); }, 120000 } };
const ScenarioRegistrar stemsRegistrar { Scenario {
    "bounce.stems_rebuild_the_mix", { "bounce", "stems" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return stemsRebuildTheMix (ctx); }, 180000 } };
const ScenarioRegistrar stemsNamedRegistrar { Scenario {
    "bounce.stems_render_what_start_named", { "bounce", "stems" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return stemsRenderWhatStartNamed (ctx); }, 120000 } };
const ScenarioRegistrar timelineRegistrar { Scenario {
    "bounce.renders_land_on_the_timeline", { "bounce", "stems", "pdc" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return rendersLandOnTheTimeline (ctx); }, 180000 } };
const ScenarioRegistrar pdcRegistrar { Scenario {
    "bounce.pdc_trimmed_from_render", { "bounce", "pdc", "vst3" }, Needs::Engine, { "relayout.vst3" },
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
       #if DUSKSTUDIO_HAS_NATIVE_VST3
        return pdcTrimmedFromRender (ctx);
       #else
        (void) ctx;
        return ScenarioResult::skip ("built without the native VST3 host");
       #endif
    }, 120000 } };
const ScenarioRegistrar exportInPlaceRegistrar { Scenario {
    "bounce.export_master_in_place", { "bounce", "mastering", "pdc" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return exportMasterInPlace (ctx, false); }, 120000 } };
const ScenarioRegistrar exportInPlaceCompRegistrar { Scenario {
    "bounce.export_master_in_place_comp_in", { "bounce", "mastering", "pdc" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return exportMasterInPlace (ctx, true); }, 120000 } };
const ScenarioRegistrar busAlignRegistrar { Scenario {
    "mix.bus_routed_lands_with_direct", { "mix", "pdc" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult> { return busRoutedLandsWithDirect (ctx); } } };
const ScenarioRegistrar sunsetAlignRegistrar { Scenario {
    "mix.sunset_lands_with_audio", { "mix", "pdc", "builtin" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult> { return sunsetLandsWithAudio (ctx); } } };
const ScenarioRegistrar sunsetOversamplingRegistrar { Scenario {
    "mix.sunset_oversampling_mid_roll", { "mix", "midi", "builtin" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return sunsetOversamplingFlipsMidRoll (ctx); }, 120000 } };

#if DUSKSTUDIO_HAS_NATIVE_CLAP
#define DUSK_CLAP_CASE(fn) fn
#else
#define DUSK_CLAP_CASE(fn) [] (ScenarioContext&) -> std::optional<ScenarioResult> \
    { return ScenarioResult::skip ("built without the native CLAP host"); }
#endif
const ScenarioRegistrar realtimeSettlesRegistrar { Scenario {
    "bounce.realtime_from_mastering_settles_first", { "bounce", "mastering", "midi", "clap" }, Needs::Engine,
    { "latency.clap" }, DUSK_CLAP_CASE (realtimeFromMasteringSettlesTheMixer), 180000 } };
const ScenarioRegistrar lostPlugInRegistrar { Scenario {
    "bounce.stops_over_a_plug_in_that_drops_out", { "bounce", "stems", "freeze", "clap" }, Needs::Engine,
    { "latency.clap" }, DUSK_CLAP_CASE (stopsOverAPlugInThatDropsOut), 120000 } };
#if DUSKSTUDIO_HAS_NATIVE_LV2
const ScenarioRegistrar goneFileRegistrar { Scenario {
    "bounce.stops_over_a_plug_in_file_that_has_gone", { "bounce", "freeze", "lv2", "state" }, Needs::Engine,
    { "file_state.lv2" }, stopsOverAPlugInFileThatHasGone, 120000 } };
#else
const ScenarioRegistrar goneFileRegistrar { Scenario {
    "bounce.stops_over_a_plug_in_file_that_has_gone", { "bounce", "freeze", "lv2", "state" }, Needs::Engine,
    { "file_state.lv2" }, [] (ScenarioContext&) -> std::optional<ScenarioResult>
    { return ScenarioResult::skip ("built without the native LV2 host"); } } };
#endif
const ScenarioRegistrar latencyBridgeRegistrar { Scenario {
    "mix.latency_rise_drops_bridged_note", { "mix", "midi", "clap" }, Needs::Engine, { "latency.clap" },
    DUSK_CLAP_CASE (latencyRiseDropsBridgedNote), 120000 } };
const ScenarioRegistrar latencyMidRollRegistrar { Scenario {
    "mix.instrument_latency_mid_roll", { "mix", "midi", "clap", "latency" }, Needs::Engine, { "latency.clap" },
    DUSK_CLAP_CASE (instrumentLatencyMidRoll), 120000 } };
const ScenarioRegistrar latencyLoopSeamRegistrar { Scenario {
    "mix.instrument_latency_loop_seam_releases_once", { "mix", "midi", "clap", "latency" }, Needs::Engine,
    { "latency.clap" }, DUSK_CLAP_CASE (instrumentLatencyLoopSeamReleasesOnce), 120000 } };
const ScenarioRegistrar blockBoundarySeamRegistrar { Scenario {
    "mix.instrument_loop_seam_on_block_boundary", { "mix", "midi", "clap" }, Needs::Engine, { "latency.clap" },
    DUSK_CLAP_CASE (instrumentLoopSeamOnBlockBoundary), 120000 } };
const ScenarioRegistrar loopOffRegistrar { Scenario {
    "mix.instrument_loop_off_past_the_seam", { "mix", "midi", "clap" }, Needs::Engine, { "latency.clap" },
    DUSK_CLAP_CASE (instrumentLoopOffPastTheSeam), 120000 } };
#undef DUSK_CLAP_CASE

const ScenarioRegistrar duringTakeRegistrar { Scenario {
    "bounce.refuses_active_recording", { "bounce", "recording" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return refuseRenderDuringTake (ctx); } } };
const ScenarioRegistrar oneAtATimeRegistrar { Scenario {
    "bounce.one_render_at_a_time", { "bounce", "stems", "freeze", "mastering" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return oneRenderAtATime (ctx); }, 120000 } };
const ScenarioRegistrar interruptedRegistrar { Scenario {
    "bounce.interrupted_render_keeps_previous_file", { "bounce", "stems", "freeze", "mastering" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return interruptedRenderKeepsPreviousFile (ctx); }, 180000 } };
const ScenarioRegistrar cancelRegistrar { Scenario {
    "bounce.cancel_leaves_no_file", { "bounce" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return cancelLeavesNoFile (ctx); }, 120000 } };
const ScenarioRegistrar armedToPrintRegistrar { Scenario {
    "bounce.armed_to_print_renders_the_mix", { "bounce", "freeze", "print" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return armedToPrintRendersTheMix (ctx); }, 180000 } };
const ScenarioRegistrar refusedRegistrar { Scenario {
    "bounce.refused_target_left_as_it_was", { "bounce", "stems", "freeze" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return refusedTargetLeftAsItWas (ctx); }, 120000 } };
const ScenarioRegistrar startedOverRegistrar { Scenario {
    "bounce.replaces_only_the_file_it_was_started_over", { "bounce", "stems", "mastering" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return replacesOnlyTheFileItWasStartedOver (ctx); }, 120000 } };
const ScenarioRegistrar unreadableTakeRegistrar { Scenario {
    "bounce.stops_over_a_take_it_cannot_read", { "bounce", "stems", "freeze" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return stopsOverATakeItCannotRead (ctx); }, 120000 } };
const ScenarioRegistrar overwriteRegistrar { Scenario {
    "bounce.unfinished_render_keeps_previous_file", { "bounce", "stems", "freeze", "mp3" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return unfinishedRenderKeepsPrevious (ctx); }, 120000 } };
const ScenarioRegistrar realtimeFromMasteringRegistrar { Scenario {
    "bounce.realtime_from_mastering_prints_the_mix", { "bounce", "stems", "mastering" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return realtimeRenderFromMastering (ctx); }, 180000 } };
const ScenarioRegistrar realtimeRateChangeRegistrar { Scenario {
    "bounce.realtime_rate_change_at_acceptance", { "bounce", "pipeline" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return realtimeRateChangeAtAcceptance (ctx); }, 120000 } };
const ScenarioRegistrar realtimeDeviceChangeRegistrar { Scenario {
    "bounce.realtime_stops_when_the_device_changes", { "bounce", "stems", "pipeline" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return realtimeStopsWhenTheDeviceChanges (ctx); }, 120000 } };
const ScenarioRegistrar exportRegistrar { Scenario {
    "bounce.export_master_post_limiter", { "bounce", "mastering" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return exportMasterPostLimiter (ctx); }, 120000 } };
const ScenarioRegistrar exportReplacementRegistrar { Scenario {
    "bounce.export_master_replaces_only_on_success", { "bounce", "mastering" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return exportMasterReplacesOnlyOnSuccess (ctx, false); }, 120000 } };
#if defined (_WIN32)
const ScenarioRegistrar exportPlainAccessRegistrar { Scenario {
    "bounce.export_master_over_plain_access", { "bounce", "mastering" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return exportOverPlainAccess (ctx); }, 120000 } };
#endif
const ScenarioRegistrar exportFinalizationRegistrar { Scenario {
    "bounce.export_master_finalization_failure_keeps_previous", { "bounce", "mastering" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return exportMasterReplacesOnlyOnSuccess (ctx, true); }, 120000 } };
const ScenarioRegistrar monoMonitorRegistrar { Scenario {
    "mastering.mono_monitor_keeps_export_stereo", { "mastering", "phase", "bounce" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return masteringMonoMonitor (ctx); }, 240000 } };
const ScenarioRegistrar pendingRestoreRegistrar { Scenario {
    "bounce.pending_sfz_restore_refuses_render", { "bounce", "freeze", "sfz", "issue-900" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return pendingInstrumentRefusesRender (ctx, true); }, 120000 } };
const ScenarioRegistrar pendingReplacementRegistrar { Scenario {
    "bounce.pending_sfz_replacement_refuses_render", { "bounce", "freeze", "sfz", "issue-900" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return pendingInstrumentRefusesRender (ctx, false); }, 120000 } };
const ScenarioRegistrar pendingPlugInRegistrar { Scenario {
    "bounce.pending_plug_in_refuses_render", { "bounce", "freeze", "plugin" }, Needs::Engine, {},
    pendingPlugInRefusesRender, 120000 } };
const ScenarioRegistrar phaseContinuityRegistrar { Scenario {
    "mastering.phase_tracks_playback_continuity", { "mastering", "phase" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return masteringPhaseContinuity (ctx); } } };
const ScenarioRegistrar exportWav24Registrar { Scenario {
    "bounce.export_master_wav24_session_rate", { "bounce", "mastering" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return exportMasterWav24 (ctx); }, 120000 } };
const ScenarioRegistrar exportMp3Registrar { Scenario {
    "bounce.export_master_mp3_320", { "bounce", "mastering", "mp3" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return exportMasterMp3 (ctx); }, 120000 } };
const ScenarioRegistrar exportDitherRegistrar { Scenario {
    "bounce.export_master_cd_dither_is_tpdf", { "bounce", "mastering" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return exportMasterDither (ctx); }, 120000 } };
} // namespace
} // namespace duskstudio::scenario
