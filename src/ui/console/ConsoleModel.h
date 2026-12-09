#pragma once

#include "../BankMapping.h"
#include "../CompressorNeedle.h"
#include "../LevelMeterDraw.h"
#include "VuNeedle.h"
#include "../../session/Session.h"

#include <array>
#include <chrono>
#include <functional>
#include <optional>
#include <utility>

// What the console shows, held apart from any toolkit: the page and focus the
// user is on, the console's modes, and every strip's display state as the
// controller last sampled it from the session. Message thread only.
namespace duskstudio::console
{
using Clock = std::chrono::steady_clock;

// The gain-reduction column beside a strip's meter, with the JUCE column's
// ballistics: a deeper reduction shows at once and a lighter one eases back. It
// reads 0 while the compressor is out, or once its input has gone quiet, since the
// plug-in holds its last reduction when no samples come.
struct GrColumn
{
    float inputDb = -100.0f;
    float grDb = 0.0f;

    void step (float input, float reduction, bool engaged) noexcept;
};

struct ChannelDisplay
{
    LevelBallistics meterL, meterR;
    bool meterStereo = false;
    bool meterShowsInput = false;
    bool clipLit = false;
    Clock::time_point clipUntil {};
    PeakReadout peakReadout;

    bool midiActivity = false;

    CompressorFace compFace = CompressorFace::opto;
    bool compBypassed = true;
    float grDb = 0.0f;
    int grTenths = 0;
    int needleStep = 0;
    GrColumn grColumn;
    // The VCA face's BELOW and ABOVE jewels: whether its input is over the
    // threshold, while the plug-in reports one and the compressor is in.
    std::optional<bool> vcaAboveThreshold;

    // The values the audio thread runs, which automation, MIDI and a control
    // surface move as well as the user.
    float faderDb = 0.0f;
    float pan = 0.0f;
    std::array<float, ChannelStripParams::kNumAuxSends> auxSendDb {};
    bool mute = false;
    bool solo = false;
};

// A bus or the master.
struct OutputDisplay
{
    LevelBallistics meterL, meterR;
    PeakReadout peakReadout;
    VuNeedle vuL, vuR;
    float vuDbL = kVuMinDb, vuDbR = kVuMinDb;
    // The VU face's PEAK lamp: lit for a hold time after either side reads +4 VU.
    bool vuPeakLit = false;
    Clock::time_point vuPeakUntil {};

    bool compBypassed = true;
    float grDb = 0.0f;
    int grTenths = 0;
    int needleStep = 0;
    GrColumn grColumn;

    float faderDb = 0.0f;
    float pan = 0.0f;
    bool mute = false;
};

// A compressor plug-in's own needle reading, where one is running; empty to
// fall back on the session's gain reduction.
struct NeedleReadings
{
    std::function<std::optional<float> (int track, CompressorFace face)> channel;
    std::function<std::optional<float> (int bus)> bus;
    std::function<std::optional<float>()> master;
    // A strip's VCA input level in dB, while its plug-in runs.
    std::function<std::optional<float> (int track)> vcaInput;
    // The master tape's record levels after its input gain, linear.
    std::function<std::array<float, 2>()> tapeRecord;
};

// The master tape's record VUs. Their needles rest while the tape is out.
struct TapeDisplay
{
    VuNeedle recordL, recordR;
};

class ConsoleModel
{
public:
    // A console VU reads 0 VU at this level of RMS, in dBFS.
    static constexpr float kVuReferenceDbFs = -18.0f;
    // Tape Machine 2 meters a rectified envelope: a -12 dBFS sine reads 0 VU.
    static constexpr float kTapeVuReferenceDbFs = -15.92f;

    // The width the console lays its strips out across, in interface units.
    void setWidth (int componentWidth) noexcept { width = componentWidth; }
    int getWidth() const noexcept { return width; }
    int pageCount() const noexcept;
    int pageStride() const noexcept;
    bool showsAllTracks() const noexcept;
    int page() const noexcept { return bank.screenBank; }
    ConsoleBankState& bankState() noexcept { return bank; }
    const ConsoleBankState& bankState() const noexcept { return bank; }

    int focusedStrip() const noexcept { return focused; }
    void setFocusedStrip (int track) noexcept { focused = track; }

    bool userCompact = false;
    bool autoCompact = false;
    bool timelineOrAutoCompact() const noexcept { return userCompact || autoCompact; }
    bool compact() const noexcept { return timelineOrAutoCompact() || forcedCompact; }
    bool forceCompactForScenario (bool compact) noexcept { return std::exchange (forcedCompact, compact); }
    bool mixing = false;
    bool timelineShown = false;

    // One controller tick: steps every strip's ballistics `dtSeconds` on from the
    // session's meters and live values. MIDI activity is not sampled here; the
    // controller clears it on read.
    void sample (const Session& session, Clock::time_point now, float dtSeconds,
                 const NeedleReadings& readings = {});

    ChannelDisplay& channel (int track) noexcept { return channels[(size_t) track]; }
    const ChannelDisplay& channel (int track) const noexcept { return channels[(size_t) track]; }
    const OutputDisplay& bus (int index) const noexcept { return buses[(size_t) index]; }
    const OutputDisplay& master() const noexcept { return masterDisplay; }
    const TapeDisplay& tape() const noexcept { return tapeDisplay; }

private:
    void sampleChannel (int track, const Track& source, Clock::time_point now, const NeedleReadings& readings);

    int width = 0;
    ConsoleBankState bank;
    int focused = -1;
    bool forcedCompact = false;

    std::array<ChannelDisplay, SessionLayout::kNumTracks> channels;
    std::array<OutputDisplay, SessionLayout::kNumBuses> buses;
    OutputDisplay masterDisplay;
    TapeDisplay tapeDisplay;
};
} // namespace duskstudio::console
