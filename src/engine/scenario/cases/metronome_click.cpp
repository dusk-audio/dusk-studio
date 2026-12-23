#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../../session/Session.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio::scenario
{
namespace
{
constexpr int kTrack = 5;
constexpr int kFrames = ScenarioContext::kBlockSize;
constexpr double kRate = ScenarioContext::kSampleRate;
// A beat at 120 BPM.
constexpr std::int64_t kBeat = 24000;

// `at` counts output samples from the start of the roll.
struct Click
{
    std::int64_t at;
    bool bar;
};

// The click and nothing else: no track holds audio, and the armed one records
// silence. Bars of four, the click at full level.
class ClickRig
{
public:
    ScenarioContext& ctx;
    AudioEngine& engine;
    Session& session;
    Transport& transport;
    int latency = 0;

    explicit ClickRig (ScenarioContext& c)
        : ctx (c), engine (c.engine()), session (c.session()), transport (c.engine().getTransport())
    {
        ctx.cleanup ([&e = engine, &s = session, map = session.tempoMap]
        {
            e.stop();
            s.tempoMap = map;
            e.publishTempoMap();
        });
        for (auto* flag : { &session.metronomeEnabled, &session.metronomeClickWhileRecording,
                            &session.metronomeClickWhilePlaying, &session.metronomeOnlyDuringCountIn,
                            &session.metronomePolyphonic, &session.countInEnabled,
                            &session.preRollEnabled, &session.postRollEnabled })
            ctx.keep (*flag);
        ctx.keep (session.metronomeVolDb);
        ctx.keep (session.preRollSeconds);
        ctx.keep (session.tempoBpm);
        ctx.keep (session.beatsPerBar);
        ctx.keep (session.oversamplingFactor);
        ctx.keep (session.deviceCaptureChannels);
        session.metronomeVolDb.store (0.0f);
        session.metronomePolyphonic.store (false);
        session.beatsPerBar.store (4);
        session.postRollEnabled.store (false);
        session.tempoMap.clear();
        engine.publishTempoMap();
        session.deviceCaptureChannels.store (kTrack + 1);
        session.setTrackArmed (kTrack, true);
        useClick (false);
        useRollIn (false, 0.0f);
        prepare (kRate, 1, 120.0f);
    }

    void useClick (bool on, bool whileRecording = true, bool onlyDuringCountIn = false)
    {
        session.metronomeEnabled.store (on);
        session.metronomeClickWhilePlaying.store (true);
        session.metronomeClickWhileRecording.store (whileRecording);
        session.metronomeOnlyDuringCountIn.store (onlyDuringCountIn);
    }

    void useRollIn (bool countIn, float preRollSeconds)
    {
        session.countInEnabled.store (countIn);
        session.preRollEnabled.store (preRollSeconds > 0.0f);
        session.preRollSeconds.store (preRollSeconds);
    }

    void prepare (double sampleRate, int factor, float bpm)
    {
        engine.stop();
        session.tempoBpm.store (bpm);
        session.oversamplingFactor.store (factor);
        engine.prepareForSelfTest (sampleRate, kFrames);
        engine.applyMasterPdcTargetsNow();
        latency = engine.getMixLatencySamples();
        beatLength = sampleRate * 60.0 / (double) bpm;
        bar = bodyOf (sampleRate, 0);
        beat = bodyOf (sampleRate, 1);
        ctx.note (std::to_string (factor) + "x at " + std::to_string ((int) sampleRate) + " Hz delays the mix by "
                  + std::to_string (latency) + " samples");
    }

    bool record (std::int64_t from)
    {
        transport.setPlayhead (from);
        engine.record();
        return ctx.expect (transport.isRecording(), "Record did not start");
    }

    void pumpInto (std::vector<float>& heard)
    {
        ctx.pump (1);
        const auto& block = ctx.lastBlock (0);
        heard.insert (heard.end(), block.begin(), block.end());
    }

    // The output up to where the click has played `length` samples of the roll.
    std::vector<float> roll (std::int64_t length)
    {
        std::vector<float> heard;
        while ((std::int64_t) heard.size() < length + latency) pumpInto (heard);
        return heard;
    }

    // Leaves the track as empty as it was, so nothing has to be read from disk
    // before a seek lands.
    void stop()
    {
        engine.stop();
        ctx.pump (4);
        session.track (kTrack).regions.clear();
        session.track (kTrack).takes.clear();
    }

    // The beats of a roll from `from` that keep (timeline sample, loop pass)
    // wants clicked. A roll can start a rounding error behind its first beat.
    template <typename Keep>
    std::vector<Click> beats (std::int64_t from, std::size_t length, Keep&& keep) const
    {
        std::vector<Click> wanted;
        const auto loopStart = transport.getLoopStart(), loopEnd = transport.getLoopEnd();
        auto at = (std::int64_t) latency;
        for (int pass = 1; at < (std::int64_t) length; ++pass)
        {
            const auto end = transport.isLoopEnabled() ? loopEnd : from + (std::int64_t) length;
            for (auto index = (std::int64_t) std::ceil ((double) (from - 4) / beatLength); ; ++index)
            {
                const auto start = std::max (from, (std::int64_t) std::ceil ((double) index * beatLength));
                if (start >= end || at + start - from >= (std::int64_t) length) break;
                if (keep (start, pass)) wanted.push_back ({ at + start - from, index % 4 == 0 });
            }
            at += end - from;
            from = loopStart;
        }
        return wanted;
    }

    void expectClicks (const std::string& what, const std::vector<float>& heard, const std::vector<Click>& wanted)
    {
        std::vector<float> expected (heard.size());
        std::string places;
        for (const auto& click : wanted)
        {
            const auto& body = click.bar ? bar : beat;
            for (std::size_t i = 0; i < body.size() && (std::size_t) click.at + i < expected.size(); ++i)
                expected[(std::size_t) click.at + i] = body[i];
            places += " " + std::to_string (click.at);
        }
        float worst = 0.0f;
        for (std::size_t i = 0; i < heard.size(); ++i)
            worst = std::max (worst, std::abs (heard[i] - expected[i]));
        ctx.expect (worst < 1.0e-5f, what + ": clicks at" + startsIn (heard) + ", wanted at"
                                         + (places.empty() ? " none" : places) + " (off by "
                                         + std::to_string (worst) + ")");
    }

private:
    double beatLength = 0.0;
    std::vector<float> bar, beat;

    static std::vector<float> bodyOf (double sampleRate, int index)
    {
        Metronome reference;
        reference.prepare (sampleRate);
        reference.setEnabled (true);
        reference.setBpm (120.0f);
        reference.setVolumeDb (0.0f);
        std::vector<float> left ((std::size_t) (sampleRate * 0.005) + 1), right (left.size());
        reference.process ((std::int64_t) (sampleRate * 0.5) * index - 1, true,
                           left.data(), right.data(), (int) left.size());
        left.erase (left.begin());
        return left;
    }

    // A click's first sample is zero, so it starts one before it is heard.
    static std::string startsIn (const std::vector<float>& heard)
    {
        std::string starts;
        int silence = kFrames;
        for (std::size_t i = 0; i < heard.size(); ++i)
        {
            if (std::abs (heard[i]) < 1.0e-6f) { ++silence; continue; }
            if (silence > 8) starts += " " + std::to_string ((std::int64_t) i - 1);
            silence = 0;
        }
        return starts.empty() ? " none" : starts;
    }
};

// What rolls into a punch clicks while the metronome is on: a pre-roll, or the
// stretch from where Record was pressed. A count-in brings its own bar.
ScenarioResult preRollClickFollowsTheMetronome (ScenarioContext& ctx)
{
    ClickRig rig (ctx);
    static constexpr int kPunchBeat = 8, kNever = kPunchBeat;
    static constexpr std::int64_t kPunchIn = kPunchBeat * kBeat;
    struct Case
    {
        const char* what;
        bool click, whileRecording, onlyCountIn, countIn;
        float preRollSeconds;
        std::int64_t pressedAt;
        int firstBeat;
        bool inTheTake;
    };
    const Case cases[] = {
        { "a pre-roll, metronome off", false, true, false, false, 1.03f, kPunchIn, kNever, false },
        { "a pre-roll, metronome on", true, true, false, false, 1.03f, kPunchIn, 6, true },
        { "a pre-roll, no click while recording", true, false, false, false, 1.03f, kPunchIn, 6, false },
        { "a pre-roll, click only during count-in", true, true, true, false, 1.03f, kPunchIn, 6, false },
        { "Record ahead of the punch-in, metronome off", false, true, false, false, 0.0f, 25000, kNever, false },
        { "Record ahead of the punch-in, metronome on", true, true, false, false, 0.0f, 25000, 2, true },
        { "a count-in inside a pre-roll, metronome off", false, true, false, true, 2.53f, kPunchIn, 4, false },
        { "a count-in inside a pre-roll, metronome on", true, true, false, true, 2.53f, kPunchIn, 3, true },
    };
    rig.transport.setPunchRange (kPunchIn, kPunchIn + 4 * kBeat);
    rig.transport.setPunchEnabled (true);
    for (const auto& c : cases)
    {
        rig.useClick (c.click, c.whileRecording, c.onlyCountIn);
        rig.useRollIn (c.countIn, c.preRollSeconds);
        if (! rig.record (c.pressedAt)) return ctx.verdict();
        const auto from = rig.transport.getPlayhead();
        const auto heard = rig.roll (kPunchIn + 2 * kBeat - kFrames - from);
        rig.stop();
        rig.expectClicks (c.what, heard, rig.beats (from, heard.size(), [&c] (std::int64_t at, int)
        {
            return at < kPunchIn ? at >= c.firstBeat * kBeat : c.inTheTake;
        }));
    }
    return ctx.verdict();
}

// A count-in is the bar before the take, in the tempo it has there: a click on
// each of its beats, and none on the take's own first beat with the metronome off.
ScenarioResult countInClicksOneBar (ScenarioContext& ctx)
{
    ClickRig rig (ctx);
    rig.useRollIn (true, 0.0f);
    for (const auto& [sampleRate, factor] : { std::pair { 48000.0, 1 }, std::pair { 48000.0, 4 },
                                              std::pair { 96000.0, 1 } })
    {
        // A bar at 130 BPM is no whole number of blocks, so one block holds
        // both the end of the count-in and the start of the take.
        rig.prepare (sampleRate, factor, 130.0f);
        const double beatLength = sampleRate * 60.0 / 130.0;
        for (const double takeBeat : { 8.0, 12.5 })
        {
            const auto take = (std::int64_t) std::llround (takeBeat * beatLength);
            if (! rig.record (take)) return ctx.verdict();
            const auto from = rig.transport.getPlayhead();
            const auto heard = rig.roll (take + (std::int64_t) beatLength - from);
            rig.stop();
            const auto wanted = rig.beats (from, heard.size(), [take] (std::int64_t at, int) { return at < take; });
            const auto label = std::to_string (factor) + "x at " + std::to_string ((int) sampleRate)
                             + " Hz, a take on beat " + std::to_string (takeBeat);
            ctx.expect (wanted.size() == 4, label + ": the count-in covers " + std::to_string (wanted.size()) + " beats");
            rig.expectClicks (label, heard, wanted);
        }
    }

    // 120 BPM for a bar, then 90, where a beat is 32000 samples.
    rig.prepare (kRate, 1, 120.0f);
    rig.engine.setTempoPoints ({ { 0, 120.0f }, { 4 * kBeat, 90.0f } });
    struct Mapped { std::int64_t take; std::vector<Click> clicks; };
    const Mapped takes[] = {
        { 224000, { { 96000, true }, { 128000, false }, { 160000, false }, { 192000, false } } },
        { 160000, { { 48000, false }, { 72000, false }, { 96000, true }, { 128000, false } } },
        { 96000, { { 0, true }, { 24000, false }, { 48000, false }, { 72000, false } } },
    };
    for (const auto& mapped : takes)
    {
        const auto label = "a take at " + std::to_string (mapped.take) + " in a map of two tempos";
        if (! rig.record (mapped.take)) return ctx.verdict();
        const auto from = rig.transport.getPlayhead();
        ctx.expect (from == mapped.clicks.front().at,
                    label + ": the count-in starts at " + std::to_string (from));
        const auto heard = rig.roll (mapped.take + kBeat - from);
        rig.stop();
        auto wanted = mapped.clicks;
        for (auto& click : wanted) click.at += rig.latency - from;
        rig.expectClicks (label, heard, wanted);
    }
    return ctx.verdict();
}

// The click trails the playhead by the delay of the mix. It crosses a loop's
// end with it, on the beat once, and a seek takes it to the next beat.
ScenarioResult clickCrossesSeamsAndSeeks (ScenarioContext& ctx)
{
    ClickRig rig (ctx);
    auto& transport = rig.transport;
    const auto every = [] (std::int64_t, int) { return true; };
    // A loop from beat to beat, and one that starts and ends between them.
    static constexpr std::int64_t kStart = 2 * kBeat, kEnd = 4 * kBeat;
    static constexpr std::int64_t kOddStart = kStart + 2000, kOddEnd = kEnd - 4000;

    rig.useClick (true);
    transport.setLoopEnabled (true);
    for (const int factor : { 4, 1 })
    {
        rig.prepare (kRate, factor, 120.0f);
        for (const bool odd : { false, true })
        {
            const auto start = odd ? kOddStart : kStart, end = odd ? kOddEnd : kEnd;
            transport.setLoopRange (start, end);
            transport.setPlayhead (start + 5001);
            rig.engine.play();
            const auto heard = rig.roll (5 * (end - start) / 2);
            rig.stop();
            rig.expectClicks (std::to_string (factor) + "x, a loop from " + std::to_string (start), heard,
                              rig.beats (start + 5001, heard.size(), every));
        }
    }

    // A take over a loop counts in once, and the punch inside it leaves the
    // start of every later pass outside the take.
    transport.setLoopRange (4 * kBeat, 6 * kBeat);
    for (const std::int64_t take : { 4 * kBeat, 5 * kBeat })
        for (const bool on : { false, true })
        {
            transport.setPunchRange (take, take + kBeat / 2);
            transport.setPunchEnabled (take != transport.getLoopStart());
            rig.useClick (on);
            rig.useRollIn (true, 0.0f);
            if (! rig.record (0)) return ctx.verdict();
            const auto from = transport.getPlayhead();
            const auto heard = rig.roll (8 * kBeat);
            rig.stop();
            rig.expectClicks ("a loop take at " + std::to_string (take) + ", metronome " + (on ? "on" : "off"),
                              heard, rig.beats (from, heard.size(), [take, on] (std::int64_t at, int pass)
                              {
                                  return on || (pass == 1 && at < take);
                              }));
        }
    transport.setPunchEnabled (false);

    // The last seek goes back by the length of the loop: only the jump tells it
    // from a wrap.
    rig.useClick (true);
    transport.setLoopRange (kOddStart, kOddEnd);
    struct Seek { const char* what; std::int64_t from, to; bool looping; };
    for (const auto& seek : { Seek { "a seek onto a beat", 5001, 20 * kBeat, false },
                              Seek { "a seek between two beats", 5001, 20 * kBeat + 8000, false },
                              Seek { "a seek back by the loop's length", 3 * kBeat + 5001,
                                     3 * kBeat + 5001 + 4 * kFrames - (kOddEnd - kOddStart), true } })
    {
        transport.setLoopEnabled (seek.looping);
        transport.setPlayhead (seek.from);
        rig.engine.play();
        std::vector<float> heard;
        while (heard.size() < 4 * (std::size_t) kFrames) rig.pumpInto (heard);
        const auto landed = heard.size();
        const auto locates = transport.getLocateCount();
        transport.locate (seek.to);
        const auto behind = rig.roll (3 * kBeat);
        heard.insert (heard.end(), behind.begin(), behind.end());
        const auto lands = transport.getLocateCount() - locates;
        rig.stop();
        if (! ctx.expect (lands == 1, std::string (seek.what) + " landed " + std::to_string (lands) + " times"))
            return ctx.verdict();
        auto wanted = rig.beats (seek.from, landed, every);
        for (auto click : rig.beats (seek.to, behind.size(), every))
            wanted.push_back ({ click.at + (std::int64_t) landed, click.bar });
        rig.expectClicks (seek.what, heard, wanted);
    }
    return ctx.verdict();
}

std::optional<ScenarioResult> run (ScenarioResult (*body) (ScenarioContext&), ScenarioContext& ctx)
{
    return body (ctx);
}

const ScenarioRegistrar preRollRegistrar { Scenario {
    "transport.pre_roll_click_follows_the_metronome", { "transport", "record", "punch", "metronome" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (preRollClickFollowsTheMetronome, ctx); } } };
const ScenarioRegistrar countInRegistrar { Scenario {
    "transport.count_in_clicks_one_bar", { "transport", "record", "metronome", "tempo-map", "pdc" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (countInClicksOneBar, ctx); } } };
const ScenarioRegistrar seamRegistrar { Scenario {
    "transport.click_crosses_seams_and_seeks", { "transport", "loop", "record", "metronome", "pdc" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return run (clickCrossesSeamsAndSeeks, ctx); } } };
} // namespace
} // namespace duskstudio::scenario
