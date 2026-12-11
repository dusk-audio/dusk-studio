#include "ConsoleModel.h"

#include "CompFacePalette.h"
#include "../ConsoleLayout.h"
#include "../TrackMeterSource.h"
#include "../../engine/CompModeMap.h"

#include <algorithm>
#include <cmath>

namespace duskstudio::console
{
namespace
{
constexpr auto kRelaxed = std::memory_order_relaxed;

constexpr std::array<CompressorFace, 3> kChannelFaces { CompressorFace::opto, CompressorFace::fet,
                                                        CompressorFace::vca };
constexpr auto kFaderLane = static_cast<std::size_t> (AutomationParam::FaderDb);

float faderDisplay (int mode, bool held, const AutomationLane& lane,
                    const std::atomic<float>& manual, const std::atomic<float>& live) noexcept
{
    const bool followsLane = mode == static_cast<int> (AutomationMode::Read)
                          || (mode == static_cast<int> (AutomationMode::Touch) && ! held);
    if (followsLane && ! lane.passOpen.load (kRelaxed) && ! lane.pointsConst().empty())
        return live.load (kRelaxed);
    return manual.load (kRelaxed);
}

float vuDb (const std::atomic<float>& rms) noexcept
{
    return 20.0f * std::log10 (std::max (1.0e-6f, rms.load (kRelaxed))) - ConsoleModel::kVuReferenceDbFs;
}

void sampleOutput (OutputDisplay& out, float peakL, float peakR, const std::atomic<float>& rmsL,
                   const std::atomic<float>& rmsR, bool compEnabled, float grDb, Clock::time_point now,
                   float dtSeconds)
{
    static constexpr float kVuPeakTriggerVuDb = 4.0f;
    static constexpr auto kVuPeakHold = std::chrono::milliseconds (600);

    out.meterL.step (peakL);
    out.meterR.step (peakR);
    out.peakReadout.update (std::max (out.meterL.peak, out.meterR.peak));

    out.vuDbL = vuDb (rmsL);
    out.vuDbR = vuDb (rmsR);
    out.vuL.step (vuDbToAngleFrac (out.vuDbL), dtSeconds);
    out.vuR.step (vuDbToAngleFrac (out.vuDbR), dtSeconds);
    if (std::max (out.vuDbL, out.vuDbR) >= kVuPeakTriggerVuDb) out.vuPeakUntil = now + kVuPeakHold;
    out.vuPeakLit = now < out.vuPeakUntil;

    out.compBypassed = ! compEnabled;
    out.reduction.step (std::max (peakL, peakR), grDb, compEnabled);
    out.grTenths = compReductionTenths (out.compBypassed, out.reduction.grDb);
}
} // namespace

float displayedFaderDb (const Track& track) noexcept
{
    const auto& strip = track.strip;
    const bool held = strip.faderTouched.load (kRelaxed) || strip.surfaceFaderTouched.load (kRelaxed);
    return faderDisplay (track.automationMode.load (kRelaxed), held, track.automationLanes[kFaderLane],
                         strip.faderDb, strip.liveFaderDb);
}

float displayedFaderDb (const BusParams& bus) noexcept
{
    return faderDisplay (bus.automationMode.load (kRelaxed), bus.faderTouched.load (kRelaxed),
                         bus.automationLanes[kFaderLane], bus.faderDb, bus.liveFaderDb);
}

float displayedFaderDb (const MasterBusParams& master) noexcept
{
    const bool held = master.faderTouched.load (kRelaxed) || master.surfaceFaderTouched.load (kRelaxed);
    return faderDisplay (master.automationMode.load (kRelaxed), held, master.automationLanes[kFaderLane],
                         master.faderDb, master.liveFaderDb);
}

void ReductionReading::step (float input, float reduction, bool engaged) noexcept
{
    static constexpr float kSilenceDb = -50.0f;
    static constexpr float kInputRelease = 0.15f;
    static constexpr float kReductionRelease = 0.18f;
    static constexpr float kRestDb = -0.05f;

    if (! std::isfinite (input)) input = -100.0f;
    if (input > inputDb) inputDb = input;
    else inputDb += (input - inputDb) * kInputRelease;

    if (! engaged || inputDb < kSilenceDb || ! std::isfinite (reduction))
        grDb = 0.0f;
    else if (reduction < grDb)
        grDb = reduction;
    else
        grDb += (reduction - grDb) * kReductionRelease;
    if (grDb > kRestDb) grDb = 0.0f;
}

int ConsoleModel::pageCount() const noexcept
{
    return consolelayout::screenPageCountForWidth (width);
}

int ConsoleModel::pageStride() const noexcept
{
    return consolelayout::channelsThatFitForWidth (width);
}

bool ConsoleModel::showsAllTracks() const noexcept
{
    return width >= consolelayout::allTracksContentWidth();
}

void ConsoleModel::sampleChannel (int track, const Track& source, Clock::time_point now,
                                  const NeedleReadings& readings)
{
    auto& shown = channels[(size_t) track];
    const auto& strip = source.strip;

    // The same pick, levels and clip hold as the JUCE strip's meter: IN shows the
    // input in every stage, ARM only on an unfrozen audio track in Recording, and
    // a mono output reads its hotter side so a hard pan does not read as silence.
    const int mode = source.mode.load (kRelaxed);
    const bool stereo = mode == (int) Track::Mode::Stereo;
    shown.meterShowsInput = selectTrackMeterSource ({ source.inputMonitor.load (kRelaxed),
                                                      source.recordArmed.load (kRelaxed), ! mixing,
                                                      mode != (int) Track::Mode::Midi,
                                                      source.frozen.load (kRelaxed) })
                            == TrackMeterSource::Input;
    const float outL = source.meterOutLDb.load (kRelaxed);
    const float outR = source.meterOutRDb.load (kRelaxed);
    const float lDb = shown.meterShowsInput ? source.meterInputDb.load (kRelaxed)
                                            : (stereo ? outL : std::max (outL, outR));
    const float rDb = shown.meterShowsInput ? source.meterInputRDb.load (kRelaxed) : outR;
    shown.meterL.step (lDb);
    if (lDb >= 0.0f || (stereo && rDb >= 0.0f))
        shown.clipUntil = now + std::chrono::seconds (1);
    shown.clipLit = now < shown.clipUntil;
    shown.meterStereo = stereo;
    if (stereo)
    {
        shown.meterR.step (rDb);
    }
    else
    {
        shown.meterR.displayed = -100.0f;
        shown.meterR.peak = -100.0f;
    }
    shown.peakReadout.update (shown.meterL.peak);

    shown.compFace = kChannelFaces[(size_t) std::clamp (comp::compModeOf (strip), 0, 2)];
    shown.compBypassed = ! strip.compEnabled.load (kRelaxed);
    shown.reduction.step (source.meterInputDb.load (kRelaxed), source.meterGrDb.load (kRelaxed),
                          ! shown.compBypassed);
    shown.grTenths = compReductionTenths (shown.compBypassed, shown.reduction.grDb);
    shown.vcaAboveThreshold.reset();
    if (! shown.compBypassed && shown.compFace == CompressorFace::vca && readings.vcaInput)
        if (const auto input = readings.vcaInput (track); input && std::isfinite (*input))
            shown.vcaAboveThreshold = *input >= strip.comp.get (CompParamId::VcaThreshold);

    shown.pan = strip.livePan.load (kRelaxed);
    for (size_t i = 0; i < shown.auxSendDb.size(); ++i)
        shown.auxSendDb[i] = strip.liveAuxSendDb[i].load (kRelaxed);
    shown.mute = strip.liveMute.load (kRelaxed);
    shown.solo = strip.liveSolo.load (kRelaxed);
}

void ConsoleModel::updateFaderDisplays (const Session& session) noexcept
{
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        channel (t).faderDb = displayedFaderDb (session.track (t));
    for (int b = 0; b < SessionLayout::kNumBuses; ++b)
        buses[(size_t) b].faderDb = displayedFaderDb (session.bus (b).strip);
    masterDisplay.faderDb = displayedFaderDb (session.master());
}

void ConsoleModel::sample (const Session& session, Clock::time_point now, float dtSeconds,
                           const NeedleReadings& readings)
{
    updateFaderDisplays (session);
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        sampleChannel (t, session.track (t), now, readings);

    for (int b = 0; b < SessionLayout::kNumBuses; ++b)
    {
        const auto& params = session.bus (b).strip;
        auto& shown = buses[(size_t) b];
        sampleOutput (shown, params.meterPostBusLDb.load (kRelaxed), params.meterPostBusRDb.load (kRelaxed),
                      params.meterPostBusRmsL, params.meterPostBusRmsR, params.compEnabled.load (kRelaxed),
                      params.meterGrDb.load (kRelaxed), now, dtSeconds);
        shown.pan = params.livePan.load (kRelaxed);
        shown.mute = params.liveMute.load (kRelaxed);
    }

    const auto& master = session.master();
    sampleOutput (masterDisplay, master.meterPostMasterLDb.load (kRelaxed),
                  master.meterPostMasterRDb.load (kRelaxed), master.meterPostMasterRmsL,
                  master.meterPostMasterRmsR, master.compEnabled.load (kRelaxed), master.meterGrDb.load (kRelaxed),
                  now, dtSeconds);
    masterDisplay.mute = master.mute.load (kRelaxed);

    const auto record = master.tapeEnabled.load (kRelaxed) && readings.tapeRecord ? readings.tapeRecord()
                                                                                  : std::array<float, 2> {};
    const int stepHz = dtSeconds > 0.0f ? std::max (1, (int) std::lround (1.0f / dtSeconds)) : 30;
    const auto tapeVu = [] (float level)
    { return tapeVuDbToAngleFrac (20.0f * std::log10 (std::max (1.0e-4f, level)) - kTapeVuReferenceDbFs); };
    tapeDisplay.recordL.stepTape (tapeVu (record[0]), stepHz);
    tapeDisplay.recordR.stepTape (tapeVu (record[1]), stepHz);
}
} // namespace duskstudio::console
