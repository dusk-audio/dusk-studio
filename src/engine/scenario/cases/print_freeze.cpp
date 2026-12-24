#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../BounceEngine.h"
#include "../../audiofile/FileReader.h"
#include "../../audiofile/FileWriter.h"
#include "../../../session/Session.h"
#include "../../../session/SessionBackups.h"
#include "../../../session/SessionSerializer.h"
#include "../../../session/TrackMove.h"
#include "../../../dsp/ChannelStrip.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace duskstudio::scenario
{
namespace
{
constexpr int kTrack = 0;
constexpr int kFrames = ScenarioContext::kBlockSize;
constexpr double kRate = ScenarioContext::kSampleRate;
constexpr double kTwoPi = 6.283185307179586;
constexpr int kRenderTimeoutMs = 90000;

// The engine's file type, named through Session's own getter so this file stays
// free of the framework header.
using SessionFile = std::decay_t<decltype (std::declval<const Session&>().getSessionDirectory())>;

double db (double level, double reference)
{
    return 20.0 * std::log10 (std::max (level, 1.0e-9) / std::max (reference, 1.0e-9));
}

// RMS of a file's first channel over [from, to).
double fileRms (const std::filesystem::path& path, std::int64_t from, std::int64_t to)
{
    auto reader = dusk::audio::FileReader::open (path);
    if (reader == nullptr) return 0.0;
    const auto frames = reader->info().numFrames;
    to = std::min (to, frames);
    if (to <= from) return 0.0;
    std::vector<float> left ((std::size_t) frames), right ((std::size_t) frames);
    float* dest[] = { left.data(), right.data() };
    reader->read (dest, std::min (2, reader->info().numChannels), 0, frames);
    double sum = 0.0;
    for (auto i = from; i < to; ++i) sum += (double) left[(std::size_t) i] * left[(std::size_t) i];
    return std::sqrt (sum / (double) (to - from));
}

// Everything the cases here change on track 1 is put back as it was when the
// case ends. Registered first, so it runs after the value restores below.
void restoreStrip (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& track = session.track (kTrack);
    auto& strip = track.strip;
    // The takes and the click sit in the scenario's own scratch, which goes with
    // it, so the regions go back as they were and the readers are reopened
    // against them: nothing is left holding a reader on a file about to vanish.
    // Arming goes back through the session so armedTrackCount stays in step.
    auto regionsWere = track.regions;
    const bool armedWas = track.recordArmed.load();
    ctx.cleanup ([&ctx, &session, regionsWere = std::move (regionsWere), armedWas]
    {
        session.track (kTrack).regions = regionsWere;
        session.setTrackArmed (kTrack, armedWas);
        ctx.engine().getPlaybackEngine().preparePlayback();
    });
    for (auto* value : { &track.mode, &track.inputSource, &strip.compMode })
        ctx.keep (*value);
    for (auto* value : { &track.printEffects, &strip.eqEnabled,
                         &strip.hpfEnabled, &strip.compEnabled })
        ctx.keep (*value);
    for (auto* value : { &strip.hpfFreq, &strip.comp.atom (CompParamId::FetInput), &strip.hfGainDb })
        ctx.keep (*value);
}

// ------------------------------------------------------------------ PRINT

// Records `seconds` of a tone arriving on input 1 onto an empty track, and
// returns the take.
const AudioRegion* recordTone (ScenarioContext& ctx, double hz, float amp, double seconds)
{
    auto& engine = ctx.engine();
    auto& track = ctx.session().track (kTrack);
    track.regions.clear();
    engine.getPlaybackEngine().preparePlayback();
    track.mode.store ((int) Track::Mode::Mono);
    track.inputSource.store (-2);
    track.recordArmed.store (true);
    ctx.session().recomputeRtCounters();

    std::array<float, kFrames> inL {}, inR {}, outL {}, outR {};
    const float* inputs[] = { inL.data(), inR.data() };
    float* outputs[] = { outL.data(), outR.data() };
    engine.getTransport().setPlayhead (0);
    engine.record();
    if (! ctx.expect (engine.getTransport().isRecording(), "Record did not start with the track armed"))
        return nullptr;
    double phase = 0.0;
    const double step = kTwoPi * hz / kRate;
    const int blocks = (int) (seconds * kRate / kFrames);
    for (int block = 0; block < blocks; ++block)
    {
        for (auto& s : inL)
        {
            s = amp * (float) std::sin (phase);
            phase = std::fmod (phase + step, kTwoPi);
        }
        engine.audioDeviceIOCallback (inputs, 2, outputs, 2, kFrames, {});
    }
    engine.stop();
    track.recordArmed.store (false);
    ctx.session().recomputeRtCounters();
    return track.regions.empty() ? nullptr : &track.regions.back();
}

// With PRINT off the take is the dry input; with it on the take carries the
// channel's EQ and compressor.
ScenarioResult printCommitsTheStrip (ScenarioContext& ctx)
{
    restoreStrip (ctx);
    auto& track = ctx.session().track (kTrack);
    auto& strip = track.strip;
    track.printEffects.store (false);
    auto& channel = ctx.engine().getChannelStrip (kTrack);
    if (! ctx.expect (! channel.isBuiltinLoaded() && ! channel.isNativeClapLoaded()
                     && ! channel.isNativeLv2Loaded() && ! channel.isNativeVst3Loaded()
                     && ! channel.isNativeAuLoaded() && ! channel.isNativeMultisampleLoaded()
                     && ! channel.getPluginSlot().isLoaded(), "the fixture already has an insert")) return ctx.verdict();
    // A 300 Hz HPF against a 60 Hz tone: a cut the take cannot miss.
    strip.eqEnabled.store (true);
    strip.hpfEnabled.store (true);
    strip.setEqFreq (ChannelStripParams::EqFreq::Hpf, 300.0f);
    constexpr float kAmp = 0.25f;
    const double dryRms = kAmp / std::sqrt (2.0);
    const std::int64_t from = (std::int64_t) (0.25 * kRate), to = (std::int64_t) (0.75 * kRate);

    const auto* dry = recordTone (ctx, 60.0, kAmp, 1.0);
    if (! ctx.expect (dry != nullptr, "recording with PRINT off made no take"))
        return ctx.verdict();
    const double dryTake = db (fileRms (dry->filePath(), from, to), dryRms);

    track.printEffects.store (true);
    const auto* printed = recordTone (ctx, 60.0, kAmp, 1.0);
    if (! ctx.expect (printed != nullptr, "recording with PRINT on made no take"))
        return ctx.verdict();
    const double printedTake = db (fileRms (printed->filePath(), from, to), dryRms);

    ctx.note ("60 Hz take against the input: PRINT off " + std::to_string (dryTake)
              + " dB, PRINT on " + std::to_string (printedTake) + " dB");
    ctx.expect (std::abs (dryTake) < 0.5, "with PRINT off the take is not the dry input");
    ctx.expect (printedTake < -12.0, "with PRINT on the take does not carry the channel's HPF");

    // The compressor prints too: a hot 1 kHz tone into a hard FET setting.
    strip.eqEnabled.store (false);
    strip.compEnabled.store (true);
    strip.compMode.store (1);
    strip.comp.set (CompParamId::FetInput, 20.0f);
    const auto* compressed = recordTone (ctx, 1000.0, 0.5f, 1.0);
    if (ctx.expect (compressed != nullptr, "recording with the compressor on made no take"))
    {
        const double squeezed = db (fileRms (compressed->filePath(), from, to), 0.5 / std::sqrt (2.0));
        ctx.note ("1 kHz take with the compressor printed: " + std::to_string (squeezed) + " dB");
        ctx.expect (squeezed < -3.0, "with PRINT on the take does not carry the compressor");
    }
    ctx.keep (channel.insertMode);
    std::string error;
    if (! ctx.expect (channel.loadBuiltin ("dusk.builtin.utility", error), "could not load the Utility insert: " + error))
        return ctx.verdict();
    ctx.cleanup ([&channel] { channel.unloadBuiltin(); });
    channel.insertMode.store (ChannelStrip::kInsertPlugin);
    auto& slot = channel.getBuiltinSlot();
    int gainIndex = -1;
    for (int index = 0; index < slot.paramCount(); ++index)
        if (const auto* info = slot.paramInfo (index);
            info != nullptr && info->id != nullptr && std::string_view (info->id) == "gain_db") gainIndex = index;
    if (! ctx.expect (gainIndex >= 0, "Utility has no gain parameter")) return ctx.verdict();
    strip.compEnabled.store (false);
    slot.setBypassed (false);
    for (const float gain : { -12.0f, -6.0f })
    {
        slot.setParamValue (gainIndex, gain);
        for (const bool print : { false, true })
        {
            track.printEffects.store (print);
            const auto* take = recordTone (ctx, 1000.0, kAmp, 1.0);
            if (! ctx.expect (take != nullptr, "recording with a Utility insert made no take")) continue;
            const double measured = db (fileRms (take->filePath(), from, to), dryRms);
            const double expected = print ? static_cast<double> (gain) : 0.0;
            ctx.note ("Utility " + std::to_string (gain) + " dB, PRINT " + (print ? "on: " : "off: ")
                      + std::to_string (measured) + " dB in the recorded file");
            ctx.expect (std::abs (measured - expected) < 0.5,
                        print ? "PRINT did not commit the insert gain" : "PRINT off recorded the insert instead of dry input");
        }
    }
    return ctx.verdict();
}

// ------------------------------------------------------------------ FREEZE

// Mono audio in a file called `name`, as a region on the track from `start` on.
bool placeAudio (ScenarioContext& ctx, int trackIndex, const char* name, const std::vector<float>& samples,
                 std::int64_t start)
{
    const auto path = ctx.tempDir() / name;
    const auto length = (std::int64_t) samples.size();
    dusk::audio::WriteSpec spec;
    spec.sampleRate = kRate;
    spec.numChannels = 1;
    spec.bitsPerSample = 32;
    auto writer = dusk::audio::FileWriter::create (path, spec);
    const float* channels[] = { samples.data() };
    if (writer == nullptr || ! writer->write (channels, 1, length) || ! writer->flush())
        return false;
    writer.reset();

    AudioRegion region;
    region.file = SessionFile (path.u8string().c_str());
    region.timelineStart = start;
    region.lengthInSamples = length;
    region.numChannels = 1;
    auto& track = ctx.session().track (trackIndex);
    track.mode.store ((int) Track::Mode::Mono);
    track.regions.push_back (region);
    return true;
}

// A click at `at` in a mono source, placed on track 1 at `start`.
bool placeClick (ScenarioContext& ctx, std::int64_t start, std::int64_t at, std::int64_t length)
{
    std::vector<float> samples ((std::size_t) length, 0.0f);
    samples[(std::size_t) at] = 0.5f;
    if (! placeAudio (ctx, kTrack, "click.wav", samples, start)) return false;
    ctx.engine().getPlaybackEngine().preparePlayback();
    return true;
}

ScenarioResult frozenHardwareInsert (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (kTrack);
    auto& strip = engine.getChannelStrip (kTrack);
    const auto frozenPath = ctx.tempDir() / "frozen.wav";
    std::vector<float> bakedL (9600, 0.0f), bakedR (9600, 0.0f);
    bakedL[4800] = 0.5f;
    bakedR[4800] = 0.25f;
    dusk::audio::WriteSpec spec;
    spec.sampleRate = kRate;
    spec.numChannels = 2;
    spec.bitsPerSample = 32;
    auto writer = dusk::audio::FileWriter::create (frozenPath, spec);
    const float* baked[] = { bakedL.data(), bakedR.data() };
    if (writer == nullptr || ! writer->write (baked, 2, 9600) || ! writer->flush())
        return ScenarioResult::fail ("could not write the baked source");
    writer.reset();
    engine.commitFreeze (kTrack, frozenPath, 9600);
    const auto routingWas = track.hardwareInsert.routing.current();
    const bool hardwareWas = track.hardwareInsert.enabled.load();
    const int insertModeWas = strip.insertMode.load();
    const bool insertBypassedWas = track.strip.insertBypassed.load();
    ctx.cleanup ([&engine, &strip, &track, routingWas, hardwareWas, insertModeWas, insertBypassedWas]
    {
        engine.stop();
        strip.setStemCapture (nullptr, nullptr);
        engine.unfreezeTrack (kTrack);
        strip.insertMode.store (insertModeWas);
        track.strip.insertBypassed.store (insertBypassedWas);
        track.hardwareInsert.enabled.store (hardwareWas);
        track.hardwareInsert.routing.publish (std::make_unique<HardwareInsertRouting> (routingWas));
    });
    ctx.expect (track.frozen.load(), "the source was not frozen");
    HardwareInsertRouting routing;
    routing.outputChL = 2;
    routing.outputChR = 3;
    routing.inputChL = 0;
    routing.inputChR = 1;
    track.hardwareInsert.routing.publish (std::make_unique<HardwareInsertRouting> (routing));
    track.hardwareInsert.enabled.store (true);
    strip.insertMode.store (ChannelStrip::kInsertHardware);
    ctx.keep (track.strip.gateEnabled);
    ctx.keep (track.strip.gateThresholdDb);
    ctx.keep (track.strip.gateReleaseMs);
    track.strip.gateThresholdDb.store (StripGate::kMaxThresholdDb);
    track.strip.gateReleaseMs.store (StripGate::kMinReleaseMs);
    track.strip.gateEnabled.store (true);
    engine.prepareForSelfTest (kRate, kFrames);
    engine.getTransport().setLoopRange (0, 9600);
    engine.getTransport().setLoopEnabled (true);
    engine.getPlaybackEngine().preparePlayback();
    engine.getTransport().setPlayhead (0);
    engine.play();

    std::array<float, kFrames> inL {}, inR {}, outL {}, outR {}, sendL {}, sendR {}, wetL {}, wetR {};
    inL.fill (0.125f);
    inR.fill (-0.0625f);
    const float* inputs[] = { inL.data(), inR.data() };
    float* outputs[] = { outL.data(), outR.data(), sendL.data(), sendR.data() };
    strip.setStemCapture (wetL.data(), wetR.data());
    float sendPeakL = 0.0f, sendPeakR = 0.0f;
    for (int block = 0; block < 40; ++block)
    {
        wetL.fill (0.0f);
        wetR.fill (0.0f);
        engine.audioDeviceIOCallback (inputs, 2, outputs, 4, kFrames, {});
        for (int i = 0; i < kFrames; ++i)
        {
            sendPeakL = std::max (sendPeakL, std::abs (sendL[(size_t) i]));
            sendPeakR = std::max (sendPeakR, std::abs (sendR[(size_t) i]));
        }
    }
    ctx.expect (std::abs (sendPeakL - 0.5f) < 0.001f && std::abs (sendPeakR - 0.25f) < 0.001f,
                "the frozen audio did not reach both hardware sends");
    ctx.expect (wetL.back() > 0.05f && wetR.back() < -0.025f,
                "the frozen track lost its hardware return with the gate engaged");
    ctx.expect (std::abs (wetL.back() + 2.0f * wetR.back()) < 0.001f,
                "the hardware return lost its stereo balance");
    track.strip.insertBypassed.store (true);
    for (int block = 0; block < 12; ++block)
    {
        wetL.fill (0.0f);
        wetR.fill (0.0f);
        engine.audioDeviceIOCallback (inputs, 2, outputs, 4, kFrames, {});
    }
    ctx.expect (std::abs (wetL.back()) < 0.001f && std::abs (wetR.back()) < 0.001f,
                "bypassing the hardware insert retained its return");
    strip.setStemCapture (nullptr, nullptr);
    return ctx.verdict();
}

// A hardware insert keeps running on a frozen track, so one that some of the
// takes were printed through is refused while it is in.
ScenarioResult freezeRefusesPrintedHardware (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& track = ctx.session().track (kTrack);
    auto& strip = engine.getChannelStrip (kTrack);
    restoreStrip (ctx);
    ctx.keep (track.strip.insertBypassed);
    ctx.cleanup ([&strip, &track, mode = strip.insertMode.load(), id = track.stripSettingsId]
    {
        strip.insertMode.store (mode);
        track.stripSettingsId = id;
    });
    track.mode.store ((int) Track::Mode::Mono);
    strip.insertMode.store (ChannelStrip::kInsertHardware);
    AudioRegion dry, printed;
    dry.lengthInSamples = printed.lengthInSamples = 48000;
    printed.timelineStart = 48000;
    printed.provenance.printed = true;
    printed.provenance.stripSettings = track.recordingSettingsId();

    const auto freezes = [&] (std::vector<AudioRegion> regions, bool bypassed)
    {
        track.regions = std::move (regions);
        track.strip.insertBypassed.store (bypassed);
        std::filesystem::path file;
        std::int64_t length = 0;
        return engine.freezePrepare (kTrack, file, length);
    };
    ctx.expect (freezes ({ dry }, false), "a dry take did not freeze: " + engine.getLastFreezeError());
    ctx.expect (! freezes ({ dry, printed }, false), "a take printed through the hardware insert would freeze with it in");
    ctx.expect (engine.getLastFreezeError().find ("hardware insert") != std::string::npos,
                "the refusal does not name the hardware insert: " + engine.getLastFreezeError());
    ctx.expect (freezes ({ dry, printed }, true),
                "a bypassed hardware insert held up the freeze: " + engine.getLastFreezeError());
    return ctx.verdict();
}

struct Click
{
    std::int64_t at = -1;
    float peak = 0.0f;
};

// Plays from bar 1 and reports where on the output the click peaks, and how
// loud.
Click playClick (ScenarioContext& ctx, std::int64_t through)
{
    auto& engine = ctx.engine();
    engine.getTransport().setPlayhead (0);
    engine.getPlaybackEngine().preparePlayback();
    engine.play();
    std::int64_t best = -1;
    float peak = 0.0f;
    for (std::int64_t done = 0; done < through; done += kFrames)
    {
        ctx.pump (1);
        const auto& block = ctx.lastBlock (0);
        for (int i = 0; i < kFrames; ++i)
            if (std::abs (block[(std::size_t) i]) > peak)
            {
                peak = std::abs (block[(std::size_t) i]);
                best = done + i;
            }
    }
    engine.stop();
    return { peak > 0.05f ? best : -1, peak };
}

// FREEZE renders the track and plays the render with the track's DSP out of
// the way, at every oversampling factor and both render qualities: the frozen
// track is heard where it was heard live, and turning an EQ band up does not touch it.
std::optional<ScenarioResult> freezeRendersAndBypasses (ScenarioContext& ctx)
{
    static constexpr std::int64_t kStart = 24000;
    static constexpr std::int64_t kClick = 4800;
    static constexpr std::int64_t kLength = 9600;
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    const int factorWas = session.oversamplingFactor.load();
    auto& strip = session.track (kTrack).strip;
    restoreStrip (ctx);
    ctx.cleanup ([&engine, &session, factorWas]
    {
        engine.unfreezeTrack (kTrack);
        session.oversamplingFactor.store (factorWas);
        engine.prepareForSelfTest (kRate, kFrames);
    });

    if (! placeClick (ctx, kStart, kClick, kLength))
        return ScenarioResult::fail ("could not write the source take");

    session.oversamplingFactor.store (4);
    engine.prepareForSelfTest (kRate, kFrames);
    const int highLatency = engine.getChannelStrip (kTrack).getOversamplingLatencySamples();

    struct Pass
    {
        int factor;
        OfflineRenderQuality quality;
        int liveLatency = 0;
        std::int64_t live = -1;
    };
    auto passes = std::make_shared<std::vector<Pass>>();
    for (const auto quality : { OfflineRenderQuality::High, OfflineRenderQuality::MatchPlayback })
        for (const int factor : { 1, 2, 4 }) passes->push_back ({ factor, quality });
    auto next = std::make_shared<std::function<void (std::size_t)>>();
    std::weak_ptr<std::function<void (std::size_t)>> weakNext = next;

    *next = [&ctx, &engine, &session, &strip, passes, weakNext, highLatency] (std::size_t index)
    {
        if (index >= passes->size())
        {
            ctx.complete (ctx.verdict());
            return;
        }
        auto& pass = (*passes)[index];
        engine.unfreezeTrack (kTrack);
        session.oversamplingFactor.store (pass.factor);
        engine.prepareForSelfTest (kRate, kFrames);
        pass.liveLatency = engine.getChannelStrip (kTrack).getOversamplingLatencySamples();
        const int expectedRenderLatency = pass.quality == OfflineRenderQuality::MatchPlayback
                                             ? pass.liveLatency : highLatency;
        const auto live = playClick (ctx, kStart + kLength);
        pass.live = live.at;
        if (! ctx.expect (pass.live >= 0, std::to_string (pass.factor) + "x: the live track was silent"))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        // The same boost has to move the live click, or the frozen check below
        // proves nothing.
        strip.eqEnabled.store (true);
        strip.hfGainDb.store (15.0f);
        const float liveBoosted = playClick (ctx, kStart + kLength).peak;
        strip.eqEnabled.store (false);
        strip.hfGainDb.store (0.0f);
        ctx.expect (liveBoosted > 1.4f * live.peak,
                    std::to_string (pass.factor) + "x: an HF boost did not move the live click");

        std::filesystem::path out;
        std::int64_t length = 0;
        if (! ctx.expect (engine.freezePrepare (kTrack, out, length),
                          "freeze refused: " + engine.getLastFreezeError()))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        auto bounce = std::make_shared<BounceEngine> (engine, session, pass.quality);
        ctx.cleanup ([bounce] { bounce->cancel(); });
        auto finished = std::make_shared<std::atomic<bool>> (false);
        auto ok = std::make_shared<std::atomic<bool>> (false);
        auto renderLatency = std::make_shared<std::atomic<int>> (-1);
        bounce->onProgressUpdated = [&engine, renderLatency] (float)
        {
            renderLatency->store (engine.getChannelStrip (kTrack).getOversamplingLatencySamples(),
                                  std::memory_order_relaxed);
        };
        bounce->onFinished = [finished, ok] (bool success, std::string)
        {
            ok->store (success);
            finished->store (true, std::memory_order_release);
        };
        if (! ctx.expect (bounce->startFreeze (kTrack, out, length, kRate),
                          "the freeze render did not start"))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        // The pending wait owns the chain from here, so it outlives this call.
        auto self = weakNext.lock();
        ctx.waitUntil ([finished, bounce] { return finished->load (std::memory_order_acquire)
                                                   && ! bounce->isRendering(); },
                       kRenderTimeoutMs,
                       [&ctx, &engine, &session, &strip, passes, index, out, length, ok, self,
                        renderLatency, expectedRenderLatency]
                       {
                           auto& done = (*passes)[index];
                           if (! ctx.expect (ok->load(), std::to_string (done.factor) + "x: the freeze render failed"))
                           {
                               ctx.complete (ctx.verdict());
                               return;
                           }
                           const auto qualityName = done.quality == OfflineRenderQuality::MatchPlayback
                                                        ? "match playback" : "high quality";
                           const auto label = std::string (qualityName) + ", live " + std::to_string (done.factor) + "x: ";
                           ctx.expect (renderLatency->load (std::memory_order_relaxed) == expectedRenderLatency,
                                       label + "the render did not use the selected oversampling quality");
                           ctx.expect (session.oversamplingFactor.load() == done.factor,
                                       label + "the render changed the session's live oversampling setting");
                           engine.commitFreeze (kTrack, out, length);
                           // A render hands the engine back to the device, whose
                           // restart re-prepares it; this world has no device.
                           engine.prepareForSelfTest (kRate, kFrames);
                           ctx.expect (engine.getChannelStrip (kTrack).getOversamplingLatencySamples() == done.liveLatency,
                                       label + "the render's oversampling override was not cleared");
                           ctx.expect (session.track (kTrack).frozen.load(),
                                       std::to_string (done.factor) + "x: the track is not frozen");
                           ctx.expect (std::filesystem::exists (out),
                                       std::to_string (done.factor) + "x: the frozen audio is not on disk");
                           const auto frozen = playClick (ctx, kStart + kLength);
                           strip.eqEnabled.store (true);
                           strip.hfGainDb.store (15.0f);
                           const auto boosted = playClick (ctx, kStart + kLength);
                           strip.eqEnabled.store (false);
                           strip.hfGainDb.store (0.0f);
                           ctx.note (label + "live click at " + std::to_string (done.live) + ", frozen at "
                                     + std::to_string (frozen.at) + " peak " + std::to_string (frozen.peak)
                                     + ", with HF +15 dB peak " + std::to_string (boosted.peak));
                           ctx.expect (frozen.at >= 0 && std::abs (frozen.at - done.live) <= 1,
                                       label + "the frozen track does not sound where it did");
                           ctx.expect (std::abs (boosted.peak - frozen.peak) < 1.0e-4f,
                                       label + "the channel EQ still acts on the frozen track");
                           (*self) (index + 1);
                       },
                       "the freeze render never finished");
    };
    (*next) (0);
    return std::nullopt;
}

// Freezes a track as its button does, with the render run here.
bool freezeNow (ScenarioContext& ctx, int track)
{
    auto& engine = ctx.engine();
    std::filesystem::path out;
    std::int64_t length = 0;
    if (! ctx.expect (engine.freezePrepare (track, out, length), "freeze refused: " + engine.getLastFreezeError()))
        return false;
    BounceEngine bounce (engine, ctx.session(), OfflineRenderQuality::MatchPlayback);
    const bool rendered = bounce.renderFreezeTrack (track, out, length, kRate);
    // The render attached the engine to the device again; this world drives it by hand.
    engine.detachAudioCallback();
    if (! ctx.expect (rendered, "the freeze render failed: " + bounce.getLastError())) return false;
    engine.commitFreeze (track, out, length);
    engine.prepareForSelfTest (kRate, kFrames);
    return true;
}

// A junction on Windows, which any account may create, unlike a symbolic link.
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

// A session saved while a track was frozen names that render. Whatever is
// frozen after it, session.json and a backup open onto the audio they were saved
// with or onto the live track, and unfreezing deletes no file but the track's own.
ScenarioResult savedFreezeOutlivesLaterOnes (ScenarioContext& ctx)
{
    static constexpr std::int64_t kLength = 24000;
    static constexpr std::int64_t kFrom = 4800, kTo = 19200;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    restoreStrip (ctx);
    ctx.keep (session.track (1).mode);
    ctx.cleanup ([&session, regions = session.track (1).regions] { session.track (1).regions = regions; });
    const auto swap = planBlockMove ({ 1 }, 0);
    auto swapped = std::make_shared<bool> (false);
    ctx.cleanup ([&engine, swap, swapped]
    {
        engine.unfreezeTrack (0);
        engine.unfreezeTrack (1);
        if (*swapped) engine.moveTracks (invertTrackMove (swap));
    });

    const auto place = [&] (int track, const char* name, float level)
    {
        session.track (track).regions.clear();
        return placeAudio (ctx, track, name, std::vector<float> ((std::size_t) kLength, level), 0);
    };
    if (! place (0, "loud.wav", 0.5f) || ! place (1, "quiet.wav", 0.02f))
        return ScenarioResult::fail ("could not write the source takes");

    const auto folder = ctx.sessionDir();
    const auto savedSession = folder / "session.json";
    const auto freezeAndSave = [&] (double& level)
    {
        if (! freezeNow (ctx, 0)) return false;
        level = fileRms (session.track (0).frozenRegion.filePath(), kFrom, kTo);
        return ctx.expect (level > 0.1, "the first render holds no audio")
            && ctx.expect (SessionSerializer::save (session, savedSession), "the session did not save");
    };
    const auto opensAsSaved = [&] (const std::filesystem::path& file, double level, const std::string& what)
    {
        auto opened = std::make_unique<Session>();
        applySessionDirectory (*opened, folder);
        if (! ctx.expect (SessionSerializer::load (*opened, file), what + " did not open")) return;
        const auto& track = opened->track (0);
        if (! track.frozen.load())
        {
            ctx.expect (track.regions.size() == 1 && track.regions.front().filePath().filename() == "loud.wav",
                        what + " opened live without its region");
            return;
        }
        const double off = db (fileRms (track.frozenRegion.filePath(), kFrom, kTo), level);
        ctx.expect (std::abs (off) < 0.1,
                    what + " opens frozen onto audio " + std::to_string (off) + " dB from what it was saved with");
    };

    double level = 0.0;
    if (! freezeAndSave (level)) return ctx.verdict();
    const auto kept = sessionbackups::keepCurrent (folder, std::chrono::system_clock::now());
    if (! ctx.expect (kept.written.size() == 1, "the saved session left no backup")) return ctx.verdict();
    const auto first = session.track (0).frozenRegion.filePath();
    engine.unfreezeTrack (0);
    ctx.expect (! std::filesystem::exists (first), "unfreezing left the render behind");
    session.track (0).regions.front().gainDb = -18.0f;
    if (! freezeNow (ctx, 0)) return ctx.verdict();
    opensAsSaved (savedSession, level, "the session saved before an edit and a new freeze");
    opensAsSaved (kept.written.front(), level, "its backup");

    engine.unfreezeTrack (0);
    session.track (0).regions.front().gainDb = 0.0f;
    if (! freezeAndSave (level)) return ctx.verdict();
    engine.unfreezeTrack (0);
    *swapped = engine.moveTracks (swap);
    if (! ctx.expect (*swapped, "the tracks did not swap") || ! freezeNow (ctx, 0)) return ctx.verdict();
    opensAsSaved (savedSession, level, "the session saved before another track was frozen in that row");
    engine.unfreezeTrack (0);

    for (const char* name : { "freeze_track02-0123456789abcdef.wav", "my loop.wav" })
    {
        if (! freezeNow (ctx, 0)) return ctx.verdict();
        const auto other = session.track (0).frozenRegion.filePath().parent_path() / name;
        std::error_code copied;
        std::filesystem::copy_file (ctx.tempDir() / "quiet.wav", other, copied);
        session.track (0).frozenAudioPath = other.u8string().c_str();
        engine.unfreezeTrack (0);
        ctx.expect (std::filesystem::exists (other), std::string ("unfreezing track 1 deleted ") + name);
    }

    // A freeze folder that leads to another session's holds that session's renders.
    if (! freezeNow (ctx, 0)) return ctx.verdict();
    const auto render = session.track (0).frozenRegion.filePath();
    const auto freezeFolder = render.parent_path();
    const auto elsewhere = ctx.tempDir() / "another session's freezes";
    const auto aside = freezeFolder.parent_path() / "freeze-aside";
    std::error_code moved, ignored;
    // Windows does not rename a folder with an open file in it.
    engine.getPlaybackEngine().stopPlayback();
    std::filesystem::copy (freezeFolder, elsewhere, std::filesystem::copy_options::recursive, moved);
    if (! moved) std::filesystem::rename (freezeFolder, aside, moved);
    if (! ctx.expect (! moved, "could not lay out another session's freeze folder")) return ctx.verdict();
    if (ctx.expect (linkFolder (elsewhere, freezeFolder), "could not link the freeze folder to another session's"))
    {
        engine.unfreezeTrack (0);
        ctx.expect (std::filesystem::exists (elsewhere / render.filename()),
                    "unfreezing deleted a render from the folder the freeze folder is a link to");
    }
    if (std::filesystem::is_directory (aside, ignored))
    {
        std::filesystem::remove (freezeFolder, ignored);
        std::filesystem::rename (aside, freezeFolder, ignored);
    }
    return ctx.verdict();
}

std::optional<ScenarioResult> run (ScenarioResult (*body) (ScenarioContext&), ScenarioContext& ctx)
{
    return body (ctx);
}

const ScenarioRegistrar frozenHardwareRegistrar { Scenario {
    "strip.frozen_hardware_insert", { "strip", "freeze", "hardware" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return frozenHardwareInsert (ctx); } } };
const ScenarioRegistrar printedHardwareRegistrar { Scenario {
    "strip.freeze_refuses_printed_hardware", { "strip", "freeze", "hardware", "print" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return freezeRefusesPrintedHardware (ctx); } } };
const ScenarioRegistrar printRegistrar { Scenario {
    "strip.print_commits_the_strip", { "strip", "record", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (printCommitsTheStrip, ctx); } } };
const ScenarioRegistrar savedFreezeRegistrar { Scenario {
    "strip.saved_freeze_outlives_later_ones", { "strip", "freeze", "session" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (savedFreezeOutlivesLaterOnes, ctx); }, 180000 } };
const ScenarioRegistrar freezeRegistrar { Scenario {
    "strip.freeze_renders_and_bypasses", { "strip", "freeze" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return freezeRendersAndBypasses (ctx); }, 180000 } };
} // namespace
} // namespace duskstudio::scenario
