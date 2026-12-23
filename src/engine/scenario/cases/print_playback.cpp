#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../PlaybackEngine.h"
#include "../../audiofile/FileReader.h"
#include "../../../session/RegionEditActions.h"
#include "../../../session/Session.h"
#include "../../../dsp/ChannelStrip.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A take recorded with PRINT holds the channel's insert, gate, EQ and
// compressor in its audio. Playing it back through the settings it was printed
// with would apply them twice, so it has to leave the track at the level it was
// recorded at, and what the channel does to it in the mix comes from settings
// of its own.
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

// Records a second of a tone on input 1 onto the emptied track, once whatever
// the channel's compressor holds from before has let go.
const AudioTake* recordTone (ScenarioContext& ctx, double hz)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (kTrack);
    track.regions.clear();
    track.takes.clear();
    session.setTrackArmed (kTrack, true);
    engine.getPlaybackEngine().preparePlayback();
    ctx.pump ((int) (kRate / kFrames));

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

// Where a second of tone has settled.
constexpr std::int64_t kFrom = 24000, kSpan = 12000;

// A mono channel on input 1 in RECORDING. Whichever of its settings the case
// leaves on it, it has the ones it holds now again when the case ends.
void setUpChannel (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (kTrack);
    ctx.cleanup ([&engine, stage = engine.getStage()] { engine.setStage (stage); });
    ctx.cleanup ([&strip = track.strip, was = StripSettings (track.strip)] { was.putOn (strip); });
    ctx.keep (track.printEffects);
    ctx.keep (track.strip.faderDb);
    // Session refuses to arm a track past the capture width, and the default
    // device may have no input at all.
    ctx.keep (session.deviceCaptureChannels);
    session.deviceCaptureChannels.store (1);
    track.mode.store ((int) Track::Mode::Mono);
    track.inputSource.store (0);
    engine.setStage (AudioEngine::Stage::Recording);
}

void arm (ScenarioContext& ctx, bool on)
{
    ctx.session().setTrackArmed (kTrack, on);
    ctx.engine().settleStripSettings();
}

void enter (ScenarioContext& ctx, AudioEngine::Stage stage)
{
    ctx.engine().setStage (stage);
    ctx.engine().settleStripSettings();
}

// The settings the cases below record with, and the ones they mix with.
void compress (ChannelStripParams& strip)
{
    strip.compMode.store (1);
    strip.comp.set (CompParamId::FetInput, 20.0f);
    strip.compEnabled.store (true);
}
void boost (ChannelStripParams& strip)
{
    strip.setEqFreq (ChannelStripParams::EqFreq::Lm, 1000.0f);
    strip.lmGainDb.store (9.0f);
    strip.eqEnabled.store (true);
}
bool compresses (const ChannelStripParams& strip) { return strip.compEnabled.load() && ! strip.eqEnabled.load(); }
bool boosts (const ChannelStripParams& strip) { return strip.eqEnabled.load() && ! strip.compEnabled.load(); }

ScenarioResult printedTakePlaysOnce (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& track = ctx.session().track (kTrack);
    auto& strip = track.strip;
    auto& channel = engine.getChannelStrip (kTrack);
    setUpChannel (ctx);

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
        track.printEffects.store (true);
        enter (ctx, AudioEngine::Stage::Recording);
        arm (ctx, true);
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
        arm (ctx, false);
        expectAsPrinted ("disarmed in RECORDING");
        enter (ctx, AudioEngine::Stage::Mixing);
        expectAsPrinted ("in MIXING");
        enter (ctx, AudioEngine::Stage::Recording);
        arm (ctx, true);
        effect.engage (false);
    }
    return ctx.verdict();
}

ScenarioResult settingsStayApart (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& track = ctx.session().track (kTrack);
    auto& strip = track.strip;
    setUpChannel (ctx);
    track.printEffects.store (true);
    strip.faderDb.store (-3.0f);
    compress (strip);
    const StripSettings recording (strip);

    const auto* take = recordTone (ctx, 1000.0);
    if (take == nullptr) return ctx.verdict();
    static constexpr std::int64_t kStart = 2400;
    const double printed = takeRms (*take, kFrom, kSpan), printedStart = takeRms (*take, 0, kStart);
    ctx.expect (StripSettings (strip).sameAs (recording), "the recording changed the settings of an armed channel");

    arm (ctx, false);
    ctx.expect (StripSettings (strip).sameAs (StripSettings::clean()),
                "a channel whose take was printed did not come up clean once disarmed");
    ctx.expect (std::abs (strip.faderDb.load() + 3.0f) < 1.0e-6f, "disarming moved the fader");
    const double plain = playedRms (ctx, kFrom, kSpan);

    auto& undo = engine.getUndoManager();
    ctx.cleanup ([&undo] { undo.clearUndoHistory(); });
    ctx.expect (undo.undo() && track.regions.empty(), "could not undo the recording");
    engine.settleStripSettings();
    ctx.expect (StripSettings (strip).sameAs (recording),
                "with the recording undone the channel did not get its settings back");
    ctx.expect (undo.redo() && track.regions.size() == 1, "could not redo the recording");
    engine.settleStripSettings();
    ctx.expect (StripSettings (strip).sameAs (StripSettings::clean()),
                "with the recording redone the channel was not clean again");

    enter (ctx, AudioEngine::Stage::Mixing);
    boost (strip);
    const double mixed = playedRms (ctx, kFrom, kSpan);
    ctx.expect (db (mixed / plain) > 6.0, "the EQ set in MIXING is not heard on the printed take");
    {
        // The same audio as a dry take goes through the EQ once.
        const auto mark = std::exchange (track.regions.front().provenance, TakeProvenance {});
        const double once = playedRms (ctx, kFrom, kSpan);
        track.regions.front().provenance = mark;
        ctx.note ("the mixing EQ leaves the printed take " + std::to_string (db (mixed / plain))
                  + " dB up, a dry one " + std::to_string (db (once / plain)));
        ctx.expect (std::abs (db (mixed / once)) < 0.05, "the mixing EQ acts more than once on the printed take");
    }
    const StripSettings mixing (strip);

    enter (ctx, AudioEngine::Stage::Recording);
    ctx.expect (StripSettings (strip).sameAs (mixing), "a channel that is not armed left its mixing settings");
    arm (ctx, true);
    ctx.expect (StripSettings (strip).sameAs (recording),
                "arming did not bring back the settings the take was recorded with");
    ctx.expect (std::abs (db (playedRms (ctx, kFrom, kSpan) / plain)) < 0.1,
                "the mixing EQ is heard on the take with the channel armed to print");

    const auto expectPrinted = [&] (const std::string& where)
    {
        const auto* retake = recordTone (ctx, 1000.0);
        if (retake == nullptr) return;
        // The first 50 ms too: the settings are on the channel from the start.
        const double level = db (takeRms (*retake, kFrom, kSpan) / printed);
        const double start = db (takeRms (*retake, 0, kStart) / printedStart);
        ctx.note ("a retake " + where + " is " + std::to_string (level) + " dB off the first take, "
                  + std::to_string (start) + " at its start");
        ctx.expect (std::abs (level) < 0.1 && std::abs (start) < 0.1,
                    "a retake " + where + " was not printed through the recording settings");
    };
    expectPrinted ("in RECORDING");

    enter (ctx, AudioEngine::Stage::Mixing);
    ctx.expect (StripSettings (strip).sameAs (mixing), "MIXING did not bring back its own settings on an armed channel");
    expectPrinted ("in MIXING");
    ctx.expect (StripSettings (strip).sameAs (mixing), "a take recorded in MIXING left the recording settings behind");

    enter (ctx, AudioEngine::Stage::Recording);
    engine.setAssetRenderActive (true);
    engine.settleStripSettings();
    ctx.expect (StripSettings (strip).sameAs (mixing), "a render does not get the mixing settings of an armed channel");
    engine.setAssetRenderActive (false);
    engine.settleStripSettings();
    ctx.expect (StripSettings (strip).sameAs (recording), "a render kept the recording settings off an armed channel");
    return ctx.verdict();
}

// The largest sample of x that a tone of hz whose level moves slowly has not.
double largestStep (const std::vector<float>& x, double hz)
{
    const double turn = 2.0 * std::cos (kTwoPi * hz / kRate);
    double largest = 0.0;
    for (std::size_t i = 2; i < x.size(); ++i)
        largest = std::max (largest, std::abs ((double) x[i] - turn * (double) x[i - 1] + (double) x[i - 2]));
    return largest;
}

ScenarioResult settingsChangeWhilePlaying (ScenarioContext& ctx)
{
    static constexpr int kPhaseBlocks = 60;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& playback = engine.getPlaybackEngine();
    auto& track = session.track (kTrack);
    auto& strip = track.strip;
    setUpChannel (ctx);
    track.printEffects.store (true);
    compress (strip);
    if (recordTone (ctx, 1000.0) == nullptr) return ctx.verdict();
    arm (ctx, false);
    boost (strip);

    // Plays three stretches, the channel armed for the one in the middle or
    // never. Serviced as the transport bar and the playback timer do it.
    const auto roll = [&] (bool arms)
    {
        std::vector<float> heard;
        engine.getTransport().setPlayhead (0);
        engine.play();
        for (int stretch = 0; stretch < 3; ++stretch)
        {
            const bool armed = arms && stretch == 1;
            session.setTrackArmed (kTrack, armed);
            for (int block = 0; block < kPhaseBlocks; ++block)
            {
                ctx.pump (1);
                heard.insert (heard.end(), ctx.lastBlock (0).begin(), ctx.lastBlock (0).begin() + kFrames);
                if (block % 2 == 0) engine.servicePlaybackForScenario();
                if (block % 9 != 0) continue;
                const bool compressed = compresses (strip);
                engine.serviceTransportRequests();
                ctx.expect (compressed || ! compresses (strip) || ! playback.feedsChain (kTrack),
                            "the recording settings came onto the strip while a take still went through it");
            }
            ctx.expect (armed ? compresses (strip) : boosts (strip),
                        armed ? "arming while playing did not bring back the recording settings"
                              : "the channel does not play through its mixing settings while it is not armed");
        }
        engine.stop();
        return heard;
    };
    // The level a stretch ends on. The take's own drifts while the compressor
    // it was printed through settles, so each is held against the same stretch.
    const auto level = [] (const std::vector<float>& heard, int stretch)
    {
        const auto end = heard.begin() + (stretch + 1) * kPhaseBlocks * kFrames;
        return rms ({ end - 4800, end });
    };
    const auto mixed = roll (false), heard = roll (true);
    std::array<double, 3> off {};
    for (int stretch = 0; stretch < 3; ++stretch)
        off[(std::size_t) stretch] = db (level (heard, stretch) / level (mixed, stretch));

    ctx.note ("before, armed, disarmed again: " + std::to_string (off[0]) + ", " + std::to_string (off[1]) + ", "
              + std::to_string (off[2]) + " dB off a channel left alone");
    ctx.expect (std::abs (off[0]) < 0.05, "the two runs do not start alike");
    ctx.expect (off[1] < -6.0, "the mixing EQ is heard on the take with the channel armed to print");
    ctx.expect (std::abs (off[2]) < 0.05, "the mixing EQ did not come back as it was");
    // The first tenth of a second is playback starting.
    const double step = largestStep ({ heard.begin() + 4800, heard.end() }, 1000.0);
    ctx.note ("largest step " + std::to_string (step));
    ctx.expect (step < 0.01, "arming or disarming while a printed take plays clicks");
    return ctx.verdict();
}

// A session from before takes said how they were recorded plays a printed one
// through the strip again. Marked by hand on one of its regions, the take, the
// rest of what was cut from it and the channel's settings follow.
ScenarioResult takeMarkedByHand (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (kTrack);
    auto& strip = track.strip;
    auto& undo = engine.getUndoManager();
    setUpChannel (ctx);
    ctx.cleanup ([&undo] { undo.clearUndoHistory(); });
    track.printEffects.store (true);
    compress (strip);
    if (recordTone (ctx, 1000.0) == nullptr) return ctx.verdict();
    arm (ctx, false);
    const double once = playedRms (ctx, kFrom, kSpan);

    track.putSettingsOnStrip (true);
    track.settingsAside.reset();
    track.recordingSettingsOnStrip = false;
    track.stripSettingsId = 0;
    track.takes.front().provenance.printed = false;
    track.takes.front().provenance.stripSettings = 0;
    track.regions.front().provenance = track.takes.front().provenance;
    undo.clearUndoHistory();
    if (! ctx.expect (undo.perform (new SplitRegionAction (session, engine, kTrack, 0, kFrom))
                          && track.regions.size() == 2, "could not split the take"))
        return ctx.verdict();

    const auto expectAll = [&] (bool printed, const std::string& when)
    {
        engine.settleStripSettings();
        const bool marks = track.takes.front().provenance.printed == printed
            && std::all_of (track.regions.begin(), track.regions.end(),
                            [printed] (const AudioRegion& r) { return r.provenance.printed == printed; });
        ctx.expect (marks, when + ", the take and its two regions do not all say so");
        const double off = db (playedRms (ctx, kFrom, kSpan) / once);
        ctx.note (when + ": the take plays " + std::to_string (off) + " dB off a printed one");
        if (printed)
            ctx.expect (std::abs (off) < 0.05 && StripSettings (strip).sameAs (StripSettings::clean()),
                        when + ", the take does not play as a printed one on a clean channel");
        else
            ctx.expect (std::abs (off) > 1.0 && compresses (strip),
                        when + ", the take does not play through the channel it was on");
    };
    const auto mark = [&] (int regionIdx, bool printed)
    {
        undo.beginNewTransaction ("Mark");
        return undo.perform (new MarkPrintedAction (session, engine, kTrack, { regionIdx }, printed));
    };

    expectAll (false, "unmarked");
    ctx.expect (mark (0, true), "could not mark the first region");
    expectAll (true, "marked");
    ctx.expect (undo.undo(), "could not undo the mark");
    expectAll (false, "with the mark undone");
    ctx.expect (undo.redo(), "could not redo the mark");
    expectAll (true, "with the mark redone");
    ctx.expect (mark (1, false), "could not take the mark off by the second region");
    expectAll (false, "with the mark taken off");

    track.frozen.store (true);
    ctx.expect (! mark (0, true), "a frozen track took a mark");
    track.frozen.store (false);
    return ctx.verdict();
}

const ScenarioRegistrar markedByHandRegistrar { Scenario {
    "strip.old_take_marked_as_printed", { "strip", "record", "undo", "print" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return takeMarkedByHand (ctx); } } };
const ScenarioRegistrar playsOnceRegistrar { Scenario {
    "strip.printed_take_plays_once", { "strip", "record", "dsp" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return printedTakePlaysOnce (ctx); } } };
const ScenarioRegistrar staysApartRegistrar { Scenario {
    "strip.print_and_mixing_settings_stay_apart", { "strip", "record", "dsp", "print" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return settingsStayApart (ctx); } } };
const ScenarioRegistrar whilePlayingRegistrar { Scenario {
    "strip.print_settings_change_while_playing", { "strip", "transport", "dsp", "print" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return settingsChangeWhilePlaying (ctx); } } };
} // namespace
} // namespace duskstudio::scenario
