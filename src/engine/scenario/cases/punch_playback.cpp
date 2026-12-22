#include "../Scenario.h"
#include "../RecordingMidiBackend.h"
#include "MidiProbeHarness.h"
#include "../../Transport.h"
#include "../../audiofile/FileReader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Recording over a track that already holds a take. The take plays wherever the
// recording captures nothing: up to the punch-in, where it fades out over 64
// samples, and from the punch-out, where it fades back in. The recording itself
// holds the input alone, and nothing of the input is heard with IN off.
namespace duskstudio::scenario
{
namespace
{
constexpr int kTrack = 2;
constexpr int kKeyed = 5;
constexpr int kFrames = ScenarioContext::kBlockSize;
constexpr double kRate = ScenarioContext::kSampleRate;
constexpr double kPi = 3.14159265358979;
constexpr float kLive = 0.2f;

// Both punch points fall inside a block.
constexpr std::int64_t kFrom = 75 * kFrames;
constexpr std::int64_t kPunchIn = 28900;
constexpr std::int64_t kPunchOut = 38500;
constexpr std::int64_t kTo = kFrom + 112 * kFrames;
// The strip's own fade-in at the start of a run is over by here.
constexpr std::int64_t kSettled = kFrom + 4096;

std::string str (std::int64_t v) { return std::to_string (v); }

float tone (double hz, float amplitude, std::int64_t n)
{
    return amplitude * (float) std::sin (2.0 * kPi * hz * (double) n / kRate);
}

// The master's output over one run of the transport.
struct Heard
{
    std::array<std::vector<float>, 2> sides;
    int latency = 0;

    // What was played for the run's nth sample.
    float at (std::size_t side, std::int64_t n) const
    {
        const auto i = n + latency;
        return i >= 0 && i < (std::int64_t) sides[side].size() ? sides[side][(std::size_t) i] : 0.0f;
    }
};

// Rolls from `from` with a 3 kHz tone on inputs 1 and 2 and Record pressed
// `recordAt` samples in: at 0 from a stopped transport, below 0 never.
Heard roll (ScenarioContext& ctx, std::int64_t from, std::int64_t length, float live, std::int64_t recordAt)
{
    auto& engine = ctx.engine();
    engine.stop();
    engine.prepareForSelfTest (kRate, kFrames);
    engine.getTransport().setPlayhead (from);
    if (recordAt != 0) engine.play();

    Heard heard;
    std::array<float, kFrames> inL {}, inR {}, outL {}, outR {};
    const float* inputs[] = { inL.data(), inR.data() };
    float* outputs[] = { outL.data(), outR.data() };
    for (std::int64_t at = 0; at < length; at += kFrames)
    {
        if (at == recordAt) engine.record();
        for (int i = 0; i < kFrames; ++i)
        {
            inL[(std::size_t) i] = tone (3000.0, live, from + at + i);
            inR[(std::size_t) i] = tone (3000.0, -0.7f * live, from + at + i);
        }
        if (at % (16 * kFrames) == 0) engine.servicePlaybackForScenario();
        engine.audioDeviceIOCallback (inputs, 2, outputs, 2, kFrames, {});
        heard.sides[0].insert (heard.sides[0].end(), outL.begin(), outL.end());
        heard.sides[1].insert (heard.sides[1].end(), outR.begin(), outR.end());
    }
    heard.latency = engine.getMixLatencySamples();
    engine.stop();
    return heard;
}

// How loud the track's own take plays, sample by sample.
struct OwnGain
{
    std::int64_t from, to;
    int open;

    double next (std::int64_t position)
    {
        const bool captured = position >= from && position < to;
        open = std::clamp (open + (captured ? -1 : 1), 0, 64);
        return 0.5 - 0.5 * std::cos (kPi * open / 64.0);
    }
};

struct Difference
{
    double worst = 0.0;
    std::int64_t at = -1;

    void see (double heard, double expected, std::int64_t n)
    {
        if (std::abs (heard - expected) <= worst) return;
        worst = std::abs (heard - expected);
        at = n;
    }
};

struct Material
{
    std::vector<AudioRegion> regions;
    std::vector<AudioTake> takes;
};

// One audio track on inputs 1 and 2 whose strip can turn its input over at
// -6 dB, with a compressor behind that, on a master that leaves it alone.
class PunchedTrack
{
public:
    explicit PunchedTrack (ScenarioContext& c)
        : ctx (c), engine (c.engine()), session (c.session()), track (session.track (kTrack)),
          channel (engine.getChannelStrip (kTrack))
    {}

    bool setUp()
    {
        engine.getPlaybackEngine().setSynchronousReadersForTest (true);
        ctx.cleanup ([&e = engine]
        {
            e.stop();
            e.getPlaybackEngine().setSynchronousReadersForTest (false);
        });
        auto& strip = track.strip;
        auto& keyed = session.track (kKeyed).strip;
        for (auto* flag : { &session.countInEnabled, &session.preRollEnabled, &session.postRollEnabled,
                            &session.master().eqEnabled, &session.master().compEnabled,
                            &session.master().tapeEnabled, &track.printEffects, &strip.phaseInvert,
                            &strip.eqDigitalMode, &strip.compEnabled, &strip.insertBypassed, &keyed.compEnabled })
        {
            ctx.keep (*flag);
            flag->store (false);
        }
        // The click sounds up to the punch-in whether it is on or not.
        ctx.keep (session.metronomeVolDb);
        session.metronomeVolDb.store (-200.0f);
        ctx.keep (strip.compMode);
        ctx.keep (track.inputSourceR);
        ctx.keep (session.deviceCaptureChannels);
        ctx.cleanup ([&strip, values = strip.comp.values()] { strip.comp.setValues (values); });
        // The Digital EQ colours nothing while it is flat.
        strip.eqDigitalMode.store (true);
        strip.compMode.store (1);
        strip.comp.set (CompParamId::FetInput, 20.0f);
        session.deviceCaptureChannels.store (2);
        track.inputSource.store (0);
        track.inputSourceR.store (1);
        session.setTrackArmed (kTrack, true);

        std::string error;
        if (! ctx.expect (channel.loadBuiltin ("dusk.builtin.utility", error),
                          "could not load the Utility insert: " + error))
            return false;
        ctx.cleanup ([&c = channel] { c.unloadBuiltin(); });
        auto& slot = channel.getBuiltinSlot();
        for (int index = 0; index < slot.paramCount(); ++index)
            if (const auto* info = slot.paramInfo (index);
                info != nullptr && info->id != nullptr && std::string_view (info->id) == "gain_db")
                slot.setParamValue (index, -6.0f);
        return true;
    }

    void process (bool on, bool compress)
    {
        track.strip.phaseInvert.store (on);
        track.strip.insertBypassed.store (! on);
        channel.insertMode.store (on ? ChannelStrip::kInsertPlugin : ChannelStrip::kInsertEmpty);
        track.strip.eqDigitalMode.store (true);
        track.strip.compEnabled.store (compress);
    }

    void use (const Material& material)
    {
        track.regions = material.regions;
        track.takes = material.takes;
    }

    // A take of a 1 kHz tone from bar 1 to past every run, on a track with one
    // set of strip settings.
    std::optional<Material> recordTake (bool print)
    {
        use ({});
        track.settingsAside.reset();
        track.recordingSettingsOnStrip = track.takesAroundStrip = false;
        engine.getTransport().setPunchEnabled (false);
        track.printEffects.store (print);
        track.inputMonitor.store (false);
        std::array<float, kFrames> inL {}, inR {}, outL {}, outR {};
        const float* inputs[] = { inL.data(), inR.data() };
        float* outputs[] = { outL.data(), outR.data() };
        engine.prepareForSelfTest (kRate, kFrames);
        engine.getTransport().setPlayhead (0);
        engine.record();
        for (std::int64_t at = 0; at < 60000; at += kFrames)
        {
            for (int i = 0; i < kFrames; ++i)
            {
                inL[(std::size_t) i] = tone (1000.0, 0.25f, at + i);
                inR[(std::size_t) i] = tone (700.0, 0.15f, at + i);
            }
            engine.audioDeviceIOCallback (inputs, 2, outputs, 2, kFrames, {});
        }
        engine.stop();
        if (! ctx.expect (track.takes.size() == 1 && track.takes.front().provenance.printed == print,
                          "recording the first take failed"))
            return std::nullopt;
        return Material { track.regions, track.takes };
    }

    // The take recorded beside `older`.
    std::vector<std::vector<float>> recorded (const Material& older, std::int64_t from, std::int64_t to)
    {
        for (const auto& take : track.takes)
        {
            const bool old = std::any_of (older.takes.begin(), older.takes.end(),
                                          [&take] (const AudioTake& other) { return other.id == take.id; });
            if (old || take.timelineStart > from || take.timelineStart + take.lengthInSamples < to) continue;
            auto reader = dusk::audio::FileReader::open (take.filePath());
            if (reader == nullptr) break;
            const auto frames = to - from;
            std::vector<std::vector<float>> samples ((std::size_t) reader->info().numChannels,
                                                     std::vector<float> ((std::size_t) frames, 0.0f));
            std::vector<float*> dest;
            for (auto& side : samples) dest.push_back (side.data());
            if (reader->read (dest.data(), (int) dest.size(), take.sourceOffset + from - take.timelineStart, frames)
                == frames)
                return samples;
        }
        return {};
    }

    ScenarioContext& ctx;
    AudioEngine& engine;
    Session& session;
    Track& track;
    ChannelStrip& channel;
};

// ------------------------------------------------------------------- audio

// Every way a take, PRINT and IN can stand when the track is punched: what is
// heard is the take as Play plays it, out of the way of the punch, and the
// input as a recording on an empty track passes it. The file is that
// recording's too, compressor and all.
void punchAudio (PunchedTrack& t, bool stereo)
{
    auto& ctx = t.ctx;
    auto& transport = t.engine.getTransport();
    t.track.mode.store ((int) (stereo ? Track::Mode::Stereo : Track::Mode::Mono));
    static constexpr std::int64_t kLength = kTo - kFrom;
    // A strip's delay comes off the end of a printed take, never off this.
    static constexpr std::int64_t kFileEnd = kPunchOut - 1000;

    for (const bool takePrinted : { false, true })
    {
        t.process (true, true);
        const auto own = t.recordTake (takePrinted);
        if (! own) return;
        for (const bool print : { false, true })
        {
            // Printing, the strip works on the input alone, so its compressor
            // can too; the take goes around it as it stands in the file. A
            // printed take on a strip that does not print goes through the
            // settings the track is mixed with.
            t.use (*own);
            t.track.printEffects.store (print);
            t.engine.settleStripSettings();
            t.process (true, false);
            transport.setPunchEnabled (false);
            const auto take = roll (ctx, kFrom, kLength, 0.0f, -1);
            t.process (true, print);
            transport.setPunchRange (kPunchIn, kPunchOut);
            transport.setPunchEnabled (true);

            for (const bool monitor : { false, true })
            {
                const std::string leg = std::string (stereo ? "stereo, " : "mono, ")
                    + (takePrinted ? "a printed take" : "a dry take") + ", PRINT " + (print ? "on" : "off")
                    + ", IN " + (monitor ? "on" : "off");
                t.track.inputMonitor.store (monitor);
                t.use ({});
                const auto live = roll (ctx, kFrom, kLength, kLive, 0);
                const auto liveFile = t.recorded ({}, kPunchIn, kFileEnd);
                t.use (*own);
                const auto punched = roll (ctx, kFrom, kLength, kLive, 0);
                const auto punchedFile = t.recorded (*own, kPunchIn, kFileEnd);

                Difference heard;
                float takePeak = 0.0f, livePeak = 0.0f;
                for (std::size_t side = 0; side < 2; ++side)
                {
                    OwnGain gain { kPunchIn, kPunchOut, 64 };
                    for (std::int64_t n = 0; n < kLength - 512; ++n)
                    {
                        const double level = gain.next (kFrom + n);
                        if (kFrom + n < kSettled) continue;
                        takePeak = std::max (takePeak, std::abs (take.at (side, n)));
                        livePeak = std::max (livePeak, std::abs (live.at (side, n)));
                        heard.see (punched.at (side, n), level * take.at (side, n) + live.at (side, n), n);
                    }
                }
                ctx.note (leg + ": worst difference " + std::to_string (heard.worst) + " at sample "
                          + str (kFrom + heard.at) + ", take " + std::to_string (takePeak) + ", input "
                          + std::to_string (livePeak));
                ctx.expect (takePeak > 0.01f && (livePeak > 0.03f) == monitor,
                            leg + ": the take or the input was not heard as this check needs");
                ctx.expect (heard.worst < 1.0e-4, leg + ": the track did not play its take around the punch, off by "
                                                      + std::to_string (heard.worst) + " at sample "
                                                      + str (kFrom + heard.at));

                Difference file;
                const bool complete = ! liveFile.empty() && liveFile.size() == punchedFile.size();
                for (std::size_t side = 0; complete && side < liveFile.size(); ++side)
                    for (std::size_t n = 0; n < liveFile[side].size(); ++n)
                    {
                        const auto input = tone (3000.0, side == 0 ? kLive : -0.7f * kLive,
                                                 kPunchIn + (std::int64_t) n);
                        file.see (punchedFile[side][n], print ? liveFile[side][n] : input, (std::int64_t) n);
                    }
                ctx.expect (complete, leg + ": the recording could not be read back");
                ctx.expect (file.worst < 1.0e-5, leg + ": the recording holds more than the input, off by "
                                                     + std::to_string (file.worst));
            }
        }
    }
}

ScenarioResult punchPlaysTheTakeAroundIt (ScenarioContext& ctx)
{
    PunchedTrack t (ctx);
    if (! t.setUp()) return ctx.verdict();
    for (const bool stereo : { false, true })
        punchAudio (t, stereo);
    return ctx.verdict();
}

// Record pressed over a playing take with IN off: the take fades out from that
// sample, and the input that now runs through the strip is not heard. Where
// another compressor is keyed from the track the input takes the take's place
// in the chain, so while the one fades into the other the chain's output holds
// both, at a quarter of their level at most.
ScenarioResult recordWhilePlayingLetsNoInputThrough (ScenarioContext& ctx)
{
    PunchedTrack t (ctx);
    if (! t.setUp()) return ctx.verdict();
    static constexpr std::int64_t kLength = 60 * kFrames, kPress = 40 * kFrames;
    const auto own = t.recordTake (false);
    if (! own) return ctx.verdict();

    struct Leg { const char* name; bool print, keysAnother; };
    for (const Leg leg : { Leg { "PRINT off", false, false }, Leg { "PRINT on", true, false },
                           Leg { "PRINT off, another compressor keyed from the track", false, true } })
    {
        t.process (true, false);
        t.track.printEffects.store (leg.print);
        t.session.track (kKeyed).strip.compEnabled.store (leg.keysAnother);
        ctx.expect (t.session.setTrackKeySource (kKeyed, leg.keysAnother ? kTrack : ChannelStripParams::kNoKeySource),
                    "the sidechain source was refused");
        t.use (*own);
        const auto take = roll (ctx, kFrom, kLength, kLive, -1);
        const auto handed = roll (ctx, kFrom, kLength, kLive, kPress);
        ctx.expect (t.track.takes.size() == 2, std::string (leg.name) + ": nothing was recorded");

        Difference heard, crossing;
        OwnGain gain { kFrom + kPress, std::numeric_limits<std::int64_t>::max(), 64 };
        for (std::int64_t n = 0; n < kLength - 512; ++n)
        {
            const double level = gain.next (kFrom + n);
            if (kFrom + n < kSettled) continue;
            auto& difference = leg.keysAnother && n >= kPress && n < kPress + 64 ? crossing : heard;
            difference.see (handed.at (0, n), level * take.at (0, n), n);
        }
        ctx.expect (crossing.worst < 0.25 * (0.25 + kLive), std::string (leg.name) + ": the fade let "
                                                                + std::to_string (crossing.worst) + " through");
        ctx.expect (heard.worst < 1.0e-4, std::string (leg.name) + ": pressing Record over a playing take was heard, off by "
                                              + std::to_string (heard.worst) + " at sample " + str (heard.at)
                                              + ", Record at " + str (kPress));
    }
    t.session.setTrackKeySource (kKeyed, ChannelStripParams::kNoKeySource);
    return ctx.verdict();
}

// Record pressed with count-in on: the take plays the bar before beside the
// click, and gives way on the sample the recording starts on.
ScenarioResult countInPlaysTheTakeBeforeIt (ScenarioContext& ctx)
{
    PunchedTrack t (ctx);
    if (! t.setUp()) return ctx.verdict();
    static constexpr std::int64_t kBar = 48000, kStart = 196 * kFrames, kLength = 208 * kFrames;
    ctx.keep (t.session.tempoBpm);
    ctx.keep (t.session.beatsPerBar);
    t.session.tempoBpm.store (240.0f);
    t.session.beatsPerBar.store (4);
    const auto own = t.recordTake (false);
    if (! own) return ctx.verdict();

    const auto take = roll (ctx, kStart - kBar, kLength, 0.0f, -1);
    t.session.metronomeVolDb.store (-12.0f);
    t.session.countInEnabled.store (true);
    t.use ({});
    const auto click = roll (ctx, kStart, kLength, kLive, 0);
    t.use (*own);
    const auto counted = roll (ctx, kStart, kLength, kLive, 0);

    Difference heard;
    float takePeak = 0.0f;
    OwnGain gain { kStart, std::numeric_limits<std::int64_t>::max(), 64 };
    for (std::int64_t n = 0; n < kLength - 512; ++n)
    {
        const double level = gain.next (kStart - kBar + n);
        if (n < 4096) continue;
        takePeak = std::max (takePeak, std::abs (take.at (0, n)));
        heard.see (counted.at (0, n), level * take.at (0, n) + click.at (0, n), n);
    }
    ctx.expect (takePeak > 0.03f, "the take was not heard as this check needs");
    ctx.expect (heard.worst < 1.0e-4, "the count-in did not play the take up to the start of the recording, off by "
                                          + std::to_string (heard.worst) + " at sample " + str (heard.at)
                                          + ", the recording starts at " + str (kBar));
    return ctx.verdict();
}

// A punch range inside a loop: the take comes back after it and gives way
// before it on every pass.
ScenarioResult loopPunchPlaysTheTakeOnEveryPass (ScenarioContext& ctx)
{
    PunchedTrack t (ctx);
    if (! t.setUp()) return ctx.verdict();
    auto& transport = t.engine.getTransport();
    static constexpr std::int64_t kLoopStart = 20011, kLoopEnd = 40101, kLength = 260 * kFrames;
    for (const bool print : { false, true })
    {
        t.process (print, false);
        const auto own = t.recordTake (print);
        if (! own) return ctx.verdict();
        transport.setLoopRange (kLoopStart, kLoopEnd);
        transport.setLoopEnabled (true);
        transport.setPunchRange (kPunchIn, kPunchOut);
        transport.setPunchEnabled (true);
        // Loop recording starts at the punch-in, so the comparison does too.
        const auto take = roll (ctx, kPunchIn, kLength, kLive, -1);
        const auto punched = roll (ctx, kPunchIn, kLength, kLive, 0);
        transport.setLoopEnabled (false);

        const std::string leg = print ? "PRINT on" : "PRINT off";
        ctx.expect (t.track.takes.size() >= 3, leg + ": the passes made no takes of their own");
        Difference heard;
        double back = 0.0;
        OwnGain gain { kPunchIn, kPunchOut, 0 };
        for (std::int64_t n = 0; n < kLength - 512; ++n)
        {
            const auto past = kPunchIn + n - kLoopStart;
            const double level = gain.next (kLoopStart + past % (kLoopEnd - kLoopStart));
            if (n < 4096) continue;
            back = std::max (back, level * std::abs ((double) take.at (0, n)));
            heard.see (punched.at (0, n), level * take.at (0, n), n);
        }
        ctx.expect (back > 0.03, leg + ": the take was never heard outside the punch");
        ctx.expect (heard.worst < 1.0e-4, leg + ": the passes did not play the take around the punch, off by "
                                              + std::to_string (heard.worst) + " at sample " + str (heard.at));
        transport.setPunchEnabled (false);
    }
    return ctx.verdict();
}

// -------------------------------------------------------------------- MIDI

#if DUSKSTUDIO_HAS_NATIVE_CLAP
constexpr float kBpm = 120.0f;
constexpr int kLiveKey = 72;

std::int64_t tickAt (std::int64_t sample) { return samplesToTicks (sample, kRate, kBpm); }

struct Note { int key; std::int64_t from, to; };

void giveNotes (Track& track, std::int64_t length, const std::vector<Note>& notes)
{
    MidiRegion region;
    region.timelineStart = 0;
    region.lengthInSamples = length;
    region.lengthInTicks = tickAt (length);
    for (const auto& note : notes)
        region.notes.push_back ({ 1, note.key, 100, tickAt (note.from), tickAt (note.to) - tickAt (note.from) });
    auto regions = std::make_unique<std::vector<MidiRegion>>();
    regions->push_back (std::move (region));
    track.midiRegions.publish (std::move (regions));
}

// An armed MIDI track with the probe on its insert and a recorder on its
// output port, listening to the one input a scenario can feed.
struct MidiPunch
{
    explicit MidiPunch (ScenarioContext& c) : ctx (c), track (c.session().track (kTrack)) {}

    bool setUp()
    {
        auto& engine = ctx.engine();
        auto& session = ctx.session();
        input = engine.getVirtualKeyboardInputIndex();
        auto owned = std::make_unique<RecordingMidiBackend>();
        port = owned.get();
        engine.installMidiOutputBackend (std::move (owned));
        ctx.keep (session.tempoBpm);
        ctx.keep (session.midiMergeEnabled);
        for (auto* flag : { &session.countInEnabled, &session.preRollEnabled, &session.postRollEnabled })
        {
            ctx.keep (*flag);
            flag->store (false);
        }
        session.midiMergeEnabled.store (false);
        session.tempoBpm.store (kBpm, std::memory_order_release);
        ctx.keep (track.midiOutputIndex);
        ctx.cleanup ([&engine] { engine.stop(); });
        midiprobe::makeLiveMidiTrack (ctx, kTrack, input);
        session.setTrackArmed (kTrack, true);
        std::string error;
        if (! ctx.expect (midiprobe::loadPanicProbe (ctx, kTrack, error), "the track could not load the probe: " + error)
            || ! ctx.expect (engine.ensureMidiOutputOpen (0), "the MIDI output did not open"))
            return false;
        // The case before may have stopped on held notes, and a fresh input is
        // a reset of its own. Both go by before the port is on the track.
        ctx.pump (3);
        track.midiOutputIndex.store (0);
        return true;
    }

    int count (const char* name) const { return (int) midiprobe::counter (ctx, kTrack, name); }

    // One block, the live key going down or up `offset` samples in.
    void key (bool down, int offset = 0)
    {
        dusk::MidiBuffer events;
        midiprobe::addMessage (events, down ? 0x90 : 0x80, kLiveKey, down ? 100 : 0, offset);
        ctx.pumpWithMidi (input, std::move (events));
    }

    // Ends the case with what the port was sent from the first note up to
    // Stop's own reset, and no note after that, once the pump thread has handed
    // all of it over. What precedes the first note set the track up.
    void finish (std::vector<std::string> expected)
    {
        const auto drained = std::make_shared<std::pair<std::size_t, int>> (0, 0);
        ctx.waitUntil ([recorder = port, drained]
            {
                const auto now = recorder->count();
                drained->second = now == drained->first ? drained->second + 1 : 0;
                drained->first = now;
                return now > 0 && drained->second >= 4;
            }, 4000,
            [&c = ctx, recorder = port, expected = std::move (expected)]
            {
                std::string sent, wanted;
                const auto captured = recorder->captured();
                auto m = std::find_if (captured.begin(), captured.end(),
                                       [] (const auto& message) { return (message.bytes[0] & 0xE0) == 0x80; });
                for (std::size_t i = 0; m != captured.end(); ++i, ++m)
                    if (i < expected.size() || ((m->bytes[0] & 0xF0) == 0x90 && m->bytes[2] > 0))
                        sent += " " + describe (m->bytes[0], m->bytes[1], m->bytes[2], m->sampleOffset);
                for (const auto& message : expected) wanted += " " + message;
                c.note ("the port was sent" + sent);
                c.expect (sent == wanted, "the output port was sent" + sent + ", not" + wanted);
                c.complete (c.verdict());
            }, "the output port received nothing");
    }

    static std::string describe (int status, int key, int value, int offset)
    {
        const int kind = status & 0xF0;
        const std::string what = kind == 0x90 && value > 0 ? "on" : kind == 0x80 || kind == 0x90 ? "off"
                               : "cc" + std::to_string (key) + "=" + std::to_string (value) + " ";
        return what + (kind == 0xB0 ? "" : std::to_string (key)) + "@" + std::to_string (offset);
    }

    ScenarioContext& ctx;
    Track& track;
    RecordingMidiBackend* port = nullptr;
    int input = -1;
};

// The track's own notes play around the punch: one held across it ends at the
// punch-in and sounds again at the punch-out, one inside it never plays. The
// input goes to the recording and the port, and to the instrument with IN on.
std::optional<ScenarioResult> punchedNotes (ScenarioContext& ctx, bool monitor)
{
    MidiPunch p (ctx);
    if (! p.setUp()) return ctx.verdict();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    static constexpr std::int64_t kKeyDown = 31000, kKeyUp = 36000;
    giveNotes (p.track, 96000, { { 60, 19400, 90000 }, { 62, 30000, 33000 }, { 64, 40000, 41000 } });
    p.track.inputMonitor.store (monitor);
    ctx.pump (1);
    transport.setPunchRange (kPunchIn, kPunchOut);
    transport.setPunchEnabled (true);
    transport.setPlayhead (kFrom);
    engine.record();
    if (! ctx.expect (transport.isRecording(), "Record did not start")) return ctx.verdict();

    int before = -1, inside = -1, keyHeld = -1, after = -1;
    for (std::int64_t at = kFrom; at < 42000; at += kFrames)
    {
        const auto falls = [at] (std::int64_t sample) { return sample >= at && sample < at + kFrames; };
        if (falls (kKeyDown))    p.key (true, (int) (kKeyDown - at));
        else if (falls (kKeyUp)) p.key (false, (int) (kKeyUp - at));
        else                     ctx.pump (1);
        if (falls (kPunchIn - kFrames)) before = p.count ("voicesHeld");
        if (falls (kPunchIn + kFrames)) inside = p.count ("voicesHeld");
        if (falls (kKeyDown + kFrames)) keyHeld = p.count ("voicesHeld");
        if (falls (kPunchOut + kFrames)) after = p.count ("voicesHeld");
    }
    ctx.note ("voices held before " + str (before) + ", inside " + str (inside) + ", with the live key down "
              + str (keyHeld) + ", after " + str (after));
    ctx.expect (before == 1 && inside == 0 && after == 1,
                "the track's held note did not end at the punch-in and sound again at the punch-out");
    ctx.expect (keyHeld == (monitor ? 1 : 0),
                monitor ? "the live key did not reach the instrument with IN on"
                        : "the live key reached the instrument with IN off");
    engine.stop();

    int liveNotes = 0;
    for (const auto& region : p.track.midiRegions.current())
        for (const auto& note : region.notes)
        {
            const auto start = tickAt (region.timelineStart) + note.startTick;
            if (note.noteNumber != kLiveKey) continue;
            ++liveNotes;
            ctx.expect (start == tickAt (kKeyDown) && note.lengthInTicks == tickAt (kKeyUp) - tickAt (kKeyDown)
                            && region.notes.size() == 1,
                        "the recording does not hold the live note alone, where it was played");
        }
    ctx.expect (liveNotes == 1, "the recording holds " + str (liveNotes) + " live notes");

    const auto& committed = p.track.midiRegions.current();
    if (ctx.expect (committed.size() == 3, "the punch left " + str ((int) committed.size()) + " regions, not one each side of it"))
    {
        const auto& head = committed[0];
        const auto& tail = committed[1];
        const auto& take = committed[2];
        ctx.expect (head.notes.size() == 1 && head.notes[0].noteNumber == 60
                        && head.notes[0].startTick + head.notes[0].lengthInTicks == tickAt (kPunchIn),
                    "the part before the punch does not end its held note at the punch-in");
        ctx.expect (tail.timelineStart == kPunchOut && tail.notes.size() == 2 && tail.notes[0].noteNumber == 60
                        && tail.notes[0].startTick == 0 && tail.notes[1].noteNumber == 64
                        && tickAt (kPunchOut) + tail.notes[1].startTick == tickAt (40000),
                    "the part after the punch does not play what was heard there while recording");
        ctx.expect (take.previousTakes.size() == 1 && std::any_of (take.previousTakes[0].notes.begin(), take.previousTakes[0].notes.end(),
                        [] (const MidiNote& note) { return note.noteNumber == 62; }),
                    "the note the punch covered is not in the take's history");
    }

    const auto in = [] (std::int64_t sample) { return (int) ((sample - kFrom) % kFrames); };
    p.finish ({ p.describe (0x90, 60, 100, in (19400)), p.describe (0x80, 60, 0, in (kPunchIn)),
                p.describe (0x90, kLiveKey, 100, in (kKeyDown)), p.describe (0x80, kLiveKey, 0, in (kKeyUp)),
                p.describe (0x90, 60, 100, in (kPunchOut)), p.describe (0x90, 64, 100, in (40000)),
                p.describe (0x80, 64, 0, in (41000)) });
    return std::nullopt;
}

// A key held while the instrument stops hearing the input and the port does
// not: Record pressed with IN off on a track with notes of its own, or IN
// switched off during the take. It ends on the instrument, whose own note goes
// on, and stays down on the port until it is let go.
std::optional<ScenarioResult> keyHeldIntoATake (ScenarioContext& ctx)
{
    MidiPunch p (ctx);
    if (! p.setUp()) return ctx.verdict();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    // Far from the punch, so the track's own note sounds throughout.
    giveNotes (p.track, 480000, { { 60, kFrom, 470000 } });
    transport.setPunchRange (400000, 440000);
    transport.setPunchEnabled (true);
    transport.setPlayhead (kFrom);
    p.track.inputMonitor.store (false);
    ctx.pump (1);

    p.key (true);
    ctx.expect (p.count ("voicesHeld") == 1, "stopped, the instrument did not hear the key");
    engine.record();
    ctx.pump (2);
    ctx.expect (p.count ("voicesHeld") == 1, "with Record pressed the instrument holds "
                                                 + str (p.count ("voicesHeld")) + " notes, not its own alone");
    p.key (false);

    p.track.inputMonitor.store (true);
    ctx.pump (1);
    p.key (true);
    ctx.expect (p.count ("voicesHeld") == 2, "with IN on the instrument did not hear the key beside its own note");
    p.track.inputMonitor.store (false);
    ctx.pump (2);
    ctx.expect (p.count ("voicesHeld") == 1, "with IN switched off the instrument holds "
                                                 + str (p.count ("voicesHeld")) + " notes, not its own alone");
    p.key (false);
    ctx.expect (p.count ("noteOnsSeen") == 3 && p.count ("cc120Seen") == 0,
                "the instrument was reset where only the held key had to end");
    engine.stop();

    p.finish ({ p.describe (0x90, kLiveKey, 100, 0), p.describe (0x90, 60, 100, 0), p.describe (0x80, kLiveKey, 0, 0),
                p.describe (0x90, kLiveKey, 100, 0), p.describe (0x80, kLiveKey, 0, 0) });
    return std::nullopt;
}

const std::vector<std::string> kMidiTags { "record", "midi", "punch", "clap" };
const std::vector<std::string> kMidiFixtures { "panic_probe.clap" };
const ScenarioRegistrar notesRegistrar { Scenario {
    "record.midi_punch_plays_the_notes_around_it", kMidiTags, Needs::Engine, kMidiFixtures,
    [] (ScenarioContext& ctx) { return punchedNotes (ctx, false); } } };
const ScenarioRegistrar monitoredNotesRegistrar { Scenario {
    "record.midi_punch_with_in_on_hears_both", kMidiTags, Needs::Engine, kMidiFixtures,
    [] (ScenarioContext& ctx) { return punchedNotes (ctx, true); } } };
const ScenarioRegistrar heldKeyRegistrar { Scenario {
    "record.midi_key_held_into_a_take", kMidiTags, Needs::Engine, kMidiFixtures, keyHeldIntoATake } };
#endif

const std::vector<std::string> kTags { "record", "punch", "print", "playback" };
const ScenarioRegistrar punchRegistrar { Scenario {
    "record.punch_plays_the_take_around_it", kTags, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return std::optional<ScenarioResult> (punchPlaysTheTakeAroundIt (ctx)); } } };
const ScenarioRegistrar pressedRegistrar { Scenario {
    "record.while_playing_lets_no_input_through", kTags, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return std::optional<ScenarioResult> (recordWhilePlayingLetsNoInputThrough (ctx)); } } };
const ScenarioRegistrar countInRegistrar { Scenario {
    "record.count_in_plays_the_take_before_it", { "record", "punch", "playback", "count-in" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return std::optional<ScenarioResult> (countInPlaysTheTakeBeforeIt (ctx)); } } };
const ScenarioRegistrar loopRegistrar { Scenario {
    "record.loop_punch_plays_the_take_on_every_pass", kTags, Needs::Engine, {},
    [] (ScenarioContext& ctx) { return std::optional<ScenarioResult> (loopPunchPlaysTheTakeOnEveryPass (ctx)); } } };
} // namespace
} // namespace duskstudio::scenario
