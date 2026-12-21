#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../audiofile/FileReader.h"
#include "../../../session/Session.h"
#include "../../../dsp/ChannelStrip.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// A take recorded with PRINT holds the channel's insert, gate, EQ and
// compressor in its audio. Playing it back through the settings it was printed
// with would apply them twice, so it has to leave the track at the level it was
// recorded at.
namespace duskstudio::scenario
{
namespace
{
constexpr int kTrack = 2;
constexpr int kFrames = ScenarioContext::kBlockSize;
constexpr double kRate = ScenarioContext::kSampleRate;
constexpr double kTwoPi = 6.283185307179586;
constexpr float kAmp = 0.25f;

double db (double ratio) { return 20.0 * std::log10 (std::max (ratio, 1.0e-9)); }

double rms (const std::vector<float>& x)
{
    double sum = 0.0;
    for (const float s : x) sum += (double) s * s;
    return x.empty() ? 0.0 : std::sqrt (sum / (double) x.size());
}

// Records a second of a tone on input 1 onto the emptied track.
const AudioTake* recordTone (ScenarioContext& ctx, double hz)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (kTrack);
    track.regions.clear();
    track.takes.clear();
    session.setTrackArmed (kTrack, true);
    engine.getPlaybackEngine().preparePlayback();

    std::array<float, kFrames> in {}, silent {}, outL {}, outR {};
    const float* inputs[] = { in.data(), silent.data() };
    float* outputs[] = { outL.data(), outR.data() };
    engine.getTransport().setPlayhead (0);
    engine.record();
    if (! ctx.expect (engine.getTransport().isRecording(), "Record did not start with the track armed"))
        return nullptr;
    double phase = 0.0;
    for (int block = 0; block < (int) (kRate / kFrames); ++block)
    {
        for (auto& s : in)
        {
            s = kAmp * (float) std::sin (phase);
            phase = std::fmod (phase + kTwoPi * hz / kRate, kTwoPi);
        }
        engine.audioDeviceIOCallback (inputs, 2, outputs, 2, kFrames, {});
    }
    engine.stop();
    return ctx.expect (track.takes.size() == 1, "the recording made no take") ? &track.takes.front() : nullptr;
}

double takeRms (const AudioTake& take, std::int64_t from, std::int64_t frames)
{
    auto reader = dusk::audio::FileReader::open (take.filePath());
    std::vector<float> x ((std::size_t) frames, 0.0f);
    float* dest[] = { x.data() };
    if (reader == nullptr || reader->read (dest, 1, take.sourceOffset + from, frames) != frames)
        return 0.0;
    return rms (x);
}

// Plays the song from bar 1 with nothing on the inputs.
double playedRms (ScenarioContext& ctx, std::int64_t from, std::int64_t frames)
{
    auto& engine = ctx.engine();
    engine.getTransport().setPlayhead (0);
    engine.play();
    std::vector<float> heard;
    for (std::int64_t at = 0; at < from + frames; at += kFrames)
    {
        ctx.pump (1);
        if (at >= from) heard.insert (heard.end(), ctx.lastBlock (0).begin(), ctx.lastBlock (0).begin() + kFrames);
    }
    engine.stop();
    return rms (heard);
}

ScenarioResult printedTakePlaysOnce (ScenarioContext& ctx)
{
    static constexpr std::int64_t kFrom = 24000, kSpan = 12000;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (kTrack);
    auto& strip = track.strip;
    auto& channel = engine.getChannelStrip (kTrack);
    ctx.cleanup ([&engine, stage = engine.getStage()] { engine.setStage (stage); });
    ctx.cleanup ([&strip, values = strip.comp.values()] { strip.comp.setValues (values); });
    for (auto* value : { &track.printEffects, &strip.eqEnabled, &strip.eqDigitalMode, &strip.hpfEnabled,
                         &strip.compEnabled, &strip.insertBypassed })
        ctx.keep (*value);
    ctx.keep (strip.hpfFreq);
    ctx.keep (strip.compMode);
    track.mode.store ((int) Track::Mode::Mono);
    track.inputSource.store (0);
    engine.setStage (AudioEngine::Stage::Recording);

    // The pan law and the master's path. The Digital EQ colours nothing while it
    // is flat; the console EQ would, and a printed take has that colour already.
    track.printEffects.store (false);
    strip.eqDigitalMode.store (true);
    const auto* dry = recordTone (ctx, 1000.0);
    if (dry == nullptr) return ctx.verdict();
    const double path = playedRms (ctx, kFrom, kSpan) / takeRms (*dry, kFrom, kSpan);
    ctx.note ("a dry take leaves an uncoloured strip at " + std::to_string (db (path)) + " dB of its file");
    strip.eqDigitalMode.store (false);

    std::string error;
    if (! ctx.expect (channel.loadBuiltin ("dusk.builtin.utility", error), "could not load the Utility insert: " + error))
        return ctx.verdict();
    ctx.cleanup ([&channel] { channel.unloadBuiltin(); });
    auto& slot = channel.getBuiltinSlot();
    for (int index = 0; index < slot.paramCount(); ++index)
        if (const auto* info = slot.paramInfo (index);
            info != nullptr && info->id != nullptr && std::string_view (info->id) == "gain_db")
            slot.setParamValue (index, -6.0f);

    struct Effect
    {
        const char* name;
        double hz;
        std::function<void (bool)> engage;
    };
    const Effect effects[] = {
        { "the EQ's highpass", 60.0, [&strip] (bool on)
            {
                strip.setEqFreq (ChannelStripParams::EqFreq::Hpf, 300.0f);
                strip.hpfEnabled.store (on);
                strip.eqEnabled.store (on);
            } },
        { "the compressor", 1000.0, [&strip] (bool on)
            {
                strip.compMode.store (1);
                strip.comp.set (CompParamId::FetInput, 20.0f);
                strip.compEnabled.store (on);
            } },
        { "the insert", 1000.0, [&channel, &strip] (bool on)
            {
                channel.insertMode.store (on ? ChannelStrip::kInsertPlugin : ChannelStrip::kInsertEmpty);
                strip.insertBypassed.store (! on);
            } },
    };

    for (const auto& effect : effects)
    {
        const std::string name = effect.name;
        engine.setStage (AudioEngine::Stage::Recording);
        track.printEffects.store (true);
        effect.engage (true);
        const auto* take = recordTone (ctx, effect.hz);
        if (take == nullptr) return ctx.verdict();
        const double file = takeRms (*take, kFrom, kSpan);
        ctx.expect (std::abs (db (file / (kAmp / std::sqrt (2.0)))) > 3.0,
                    name + " left no mark on the printed take, so this proves nothing");

        const auto expectAsPrinted = [&] (const std::string& where)
        {
            const double heard = db (playedRms (ctx, kFrom, kSpan) / file / path);
            ctx.note (name + ", " + where + ": the printed take is "
                      + std::to_string (db (file / (kAmp / std::sqrt (2.0)))) + " dB of its input and plays "
                      + std::to_string (heard) + " dB off the file");
            ctx.expect (std::abs (heard) < 0.1, where + ", " + name + " acts a second time on a take printed through it");
        };
        expectAsPrinted ("still armed in RECORDING");
        session.setTrackArmed (kTrack, false);
        expectAsPrinted ("disarmed in RECORDING");
        engine.setStage (AudioEngine::Stage::Mixing);
        expectAsPrinted ("in MIXING");
        effect.engage (false);
    }
    return ctx.verdict();
}

const ScenarioRegistrar playsOnceRegistrar { Scenario {
    "strip.printed_take_plays_once", { "strip", "record", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return printedTakePlaysOnce (ctx); } } };
} // namespace
} // namespace duskstudio::scenario
