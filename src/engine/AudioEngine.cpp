#include "AudioEngine.h"
#include "BounceEngine.h"
#include "DuskStudioPlayHead.h"
#include "GeneratedMidiBudget.h"
#include "LoopTimeline.h"
#include "MidiBindingMigration.h"
#include "MidiPanic.h"
#include "PdcMath.h"
#include "PluginStateDiagnostics.h"
#include "RtPriority.h"
#include "StopBehavior.h"
#include "TransportSnapshot.h"
#include "device/DefaultInputChoice.h"
#include "hosting/NativeRestorePolicy.h"
#include "hosting/NativeStateIdentity.h"
#include "hosting/RestartPacer.h"
#include "vst3/Vst3RestartPolicy.h"
#include "../dsp/OutputPairRouting.h"
#include "McuReceiver.h"
#include "McuController.h"
#include "FaderBindingMap.h"
#include "CompModeMap.h"
#include "../session/FreezeFiles.h"
#include "../session/RegionEditActions.h"
#include "../session/MidiMerge.h"
#include "../session/MidiRecovery.h"
#include "../session/MidiBindingState.h"
#include "../session/TakeComp.h"
#include "../session/TrackMove.h"
#include "DeviceFallbackMessage.h"
#include "LegacyStateBase64.h"
#include "sfz/SfzLibraryService.h"
#if DUSKSTUDIO_HAS_MULTISAMPLE
 #include "multisample/MultisampleLoader.h"
#endif
#include "../foundation/AppConfigDir.h"
#include "../foundation/Base64.h"
#include "../foundation/MessageThread.h"
#include "../foundation/Text.h"
#if DUSKSTUDIO_HAS_NATIVE_AU
 #include "au/AuBundle.h"
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
 #include "lv2/Lv2StatePaths.h"
#endif
#if ! defined(__linux__) && ! DUSKSTUDIO_HAS_NATIVE_COREMIDI
 #include "midi/JuceMidiBackend.h"
#endif
#if defined(__linux__)
 #include "RealtimeKit.h"
#endif
#include "../foundation/Decibels.h"
#include "../foundation/Fs.h"
#include "../foundation/Json.h"
#include "../foundation/VectorOps.h"
#include "../foundation/ScopedNoDenormals.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <thread>
#include <type_traits>

namespace duskstudio
{
constexpr std::int64_t kMinLoopRecordSamples = 128;
// A MIDI track whose instrument's latency rises mid-roll schedules a window this
// much longer than its block at most (see midiScheduledAhead); a bigger rise is
// taken as a locate. The cap keeps the room the window's loop seams reserve
// inside the generated-MIDI budget.
constexpr int kMaxMidiLatencyBridge = 1024;
// MIDI-out producer streams: each track queues as its own index, the sync
// output after them.
constexpr int kSyncOutputMidiStream = Session::kNumTracks;

using dusk::audio::findSignedMinMax;

// Log-span of the HPF sweep band, precomputed once. The MIDI-CC HPF map runs
// on the audio thread per controller event; without this it would recompute
// std::log(max/min) on every CC message.
static const float kHpfLogRange = std::log (ChannelStripParams::kHpfMaxHz
                                             / ChannelStripParams::kHpfMinHz);
static const float kBusHpfLogRange = std::log (BusParams::kHpfMaxHz / BusParams::kHpfMinHz);

struct MidiBindingDispatch
{
    MidiBindingTarget target;
    int targetIndex, paramIndex;
    MidiBindingTrigger trigger;
    MidiButtonMode buttonMode;
};

// Soft-takeover read-back: the parameter's CURRENT position as the same 0..1
// fraction the apply switch below maps FROM. Each case is the exact inverse
// of its apply-side mapping - change one, change the other. Returns < 0 for
// targets pickup doesn't cover (discrete toggles, transport, plugin params -
// plugin values have no RT-safe read-back). Audio thread; relaxed loads only.
static float currentFracForTarget (Session& session, const MidiBindingDispatch& b) noexcept
{
    const auto inv = [] (float v, float lo, float hi)
    {
        return std::clamp ((v - lo) / (hi - lo), 0.0f, 1.0f);
    };
    switch (b.target)
    {
        case MidiBindingTarget::TrackFader:
            if (b.targetIndex < 0 || b.targetIndex >= Session::kNumTracks) return -1.0f;
            return faderBindingDbToFrac (
                session.track (b.targetIndex).strip.faderDb.load (std::memory_order_relaxed),
                b.trigger == MidiBindingTrigger::PitchBend);
        case MidiBindingTarget::TrackPan:
            if (b.targetIndex < 0 || b.targetIndex >= Session::kNumTracks) return -1.0f;
            return inv (session.track (b.targetIndex).strip.pan.load (std::memory_order_relaxed),
                        -1.0f, 1.0f);
        case MidiBindingTarget::TrackAuxSend:
        {
            const int trk = unpackTrackAuxTrack (b.targetIndex);
            const int aux = unpackTrackAuxLane  (b.targetIndex);
            if (trk < 0 || trk >= Session::kNumTracks
                || aux < 0 || aux >= ChannelStripParams::kNumAuxSends) return -1.0f;
            const float db = session.track (trk).strip.auxSendDb[(size_t) aux]
                                 .load (std::memory_order_relaxed);
            if (db <= ChannelStripParams::kAuxSendOffDb + 0.01f) return 0.0f;
            return inv (db, ChannelStripParams::kAuxSendMinDb,
                            ChannelStripParams::kAuxSendMaxDb);
        }
        case MidiBindingTarget::TrackHpfFreq:
        {
            if (b.targetIndex < 0 || b.targetIndex >= Session::kNumTracks) return -1.0f;
            const auto& strip = session.track (b.targetIndex).strip;
            if (! strip.hpfEnabled.load (std::memory_order_relaxed)) return 0.0f;
            const float f = strip.hpfFreq.load (std::memory_order_relaxed);
            if (f <= ChannelStripParams::kHpfMinHz) return 0.0f;
            return std::clamp (
                std::log (f / ChannelStripParams::kHpfMinHz) / kHpfLogRange, 0.0f, 1.0f);
        }
        case MidiBindingTarget::TrackEqGain:
        {
            const int trk  = unpackTrackEqTrack (b.targetIndex);
            const int band = unpackTrackEqBand  (b.targetIndex);
            if (trk < 0 || trk >= Session::kNumTracks
                || band < 0 || band >= kPackedEqBands) return -1.0f;
            const auto& s = session.track (trk).strip;
            const float db = band == 0 ? s.lfGainDb.load (std::memory_order_relaxed)
                           : band == 1 ? s.lmGainDb.load (std::memory_order_relaxed)
                           : band == 2 ? s.hmGainDb.load (std::memory_order_relaxed)
                                       : s.hfGainDb.load (std::memory_order_relaxed);
            return inv (db, -15.0f, 15.0f);
        }
        case MidiBindingTarget::TrackEqFreq:
        {
            const int trk  = unpackTrackEqTrack (b.targetIndex);
            const int band = unpackTrackEqBand  (b.targetIndex);
            if (trk < 0 || trk >= Session::kNumTracks
                || band < 0 || band >= kPackedEqBands) return -1.0f;
            const auto& s = session.track (trk).strip;
            const auto logInv = [] (float f, float lo, float hi)
            {
                if (f <= lo) return 0.0f;
                return std::clamp (std::log (f / lo) / std::log (hi / lo), 0.0f, 1.0f);
            };
            switch (band)
            {
                case 0: return logInv (s.lfFreq.load (std::memory_order_relaxed), ChannelStripParams::kLfFreqMin, ChannelStripParams::kLfFreqMax);
                case 1: return logInv (s.lmFreq.load (std::memory_order_relaxed), ChannelStripParams::kLmFreqMin, ChannelStripParams::kLmFreqMax);
                case 2: return logInv (s.hmFreq.load (std::memory_order_relaxed), ChannelStripParams::kHmFreqMin, ChannelStripParams::kHmFreqMax);
                default: return logInv (s.hfFreq.load (std::memory_order_relaxed), ChannelStripParams::kHfFreqMin, ChannelStripParams::kHfFreqMax);
            }
        }
        case MidiBindingTarget::TrackEqQ:
        {
            const int trk  = unpackTrackEqTrack (b.targetIndex);
            const int band = unpackTrackEqBand  (b.targetIndex);
            if (trk < 0 || trk >= Session::kNumTracks) return -1.0f;
            const auto& s = session.track (trk).strip;
            if (band == 1) return inv (s.lmQ.load (std::memory_order_relaxed),
                                       ChannelStripParams::kBandQMin, ChannelStripParams::kBandQMax);
            if (band == 2) return inv (s.hmQ.load (std::memory_order_relaxed),
                                       ChannelStripParams::kBandQMin, ChannelStripParams::kBandQMax);
            return -1.0f;
        }
        case MidiBindingTarget::TrackCompThresh:
        case MidiBindingTarget::TrackCompMakeup:
        {
            if (b.targetIndex < 0 || b.targetIndex >= Session::kNumTracks) return -1.0f;
            return comp::trackRoleFrac (session.track (b.targetIndex).strip,
                                        b.target == MidiBindingTarget::TrackCompMakeup
                                            ? comp::Role::Makeup : comp::Role::Threshold);
        }
        case MidiBindingTarget::BusFader:
            if (b.targetIndex < 0 || b.targetIndex >= Session::kNumBuses) return -1.0f;
            return faderBindingDbToFrac (
                session.bus (b.targetIndex).strip.faderDb.load (std::memory_order_relaxed),
                b.trigger == MidiBindingTrigger::PitchBend);
        case MidiBindingTarget::BusPan:
            if (b.targetIndex < 0 || b.targetIndex >= Session::kNumBuses) return -1.0f;
            return inv (session.bus (b.targetIndex).strip.pan.load (std::memory_order_relaxed),
                        -1.0f, 1.0f);
        case MidiBindingTarget::BusHpfFreq:
        {
            if (b.targetIndex < 0 || b.targetIndex >= Session::kNumBuses) return -1.0f;
            const auto& strip = session.bus (b.targetIndex).strip;
            if (! strip.hpfEnabled.load (std::memory_order_relaxed)) return 0.0f;
            const float f = strip.hpfFreq.load (std::memory_order_relaxed);
            if (f <= BusParams::kHpfMinHz) return 0.0f;
            return std::clamp (std::log (f / BusParams::kHpfMinHz) / kBusHpfLogRange, 0.0f, 1.0f);
        }
        case MidiBindingTarget::BusEqGain:
        {
            const int bus  = unpackBusEqBus  (b.targetIndex);
            const int band = unpackBusEqBand (b.targetIndex);
            if (bus < 0 || bus >= Session::kNumBuses) return -1.0f;
            const auto& s = session.bus (bus).strip;
            const float db = band == 0 ? s.eqLfGainDb .load (std::memory_order_relaxed)
                           : band == 1 ? s.eqMidGainDb.load (std::memory_order_relaxed)
                                       : s.eqHfGainDb .load (std::memory_order_relaxed);
            return inv (db, -9.0f, 9.0f);
        }
        case MidiBindingTarget::AuxLaneFader:
            if (b.targetIndex < 0 || b.targetIndex >= Session::kNumAuxLanes) return -1.0f;
            return faderBindingDbToFrac (
                session.auxLane (b.targetIndex).params.returnLevelDb.load (std::memory_order_relaxed),
                b.trigger == MidiBindingTrigger::PitchBend);
        case MidiBindingTarget::MasterFader:
            return faderBindingDbToFrac (
                session.master().faderDb.load (std::memory_order_relaxed),
                b.trigger == MidiBindingTrigger::PitchBend);
        case MidiBindingTarget::MasterEqLfBoost:
            return inv (session.master().eqLfBoost.load (std::memory_order_relaxed), 0.0f, 10.0f);
        case MidiBindingTarget::MasterEqHfBoost:
            return inv (session.master().eqHfBoost.load (std::memory_order_relaxed), 0.0f, 10.0f);
        case MidiBindingTarget::MasterCompThresh:
            return comp::roleFrac (session.master().comp, comp::kBusMode, comp::Role::Threshold);
        case MidiBindingTarget::MasterCompMakeup:
            return comp::roleFrac (session.master().comp, comp::kBusMode, comp::Role::Makeup);
        case MidiBindingTarget::MasterCompRatio:
            return comp::roleFrac (session.master().comp, comp::kBusMode, comp::Role::Ratio);
        default:
            return -1.0f;
    }
}

// Per-machine audio device setup, alongside app-config.properties /
// window-state.txt (one concern per file). Restored at construction,
// persisted on every device change broadcast.
static juce::File audioDeviceStateFile()
{
    const auto dir = dusk::fs::appConfigDir();
    if (dir.empty()) return {};
    const juce::File cfgDir (dir.u8string());
    if (! cfgDir.exists()) cfgDir.createDirectory();
    return cfgDir.getChildFile ("audio-device.xml");
}

static void saveAudioDeviceState (const std::string& blob)
{
    if (const auto file = audioDeviceStateFile(); file != juce::File())
        file.replaceWithText (juce::String (blob));
}

#if DUSKSTUDIO_HAS_NATIVE_LV2
static std::filesystem::path lv2SessionRoot (const Session& session)
{
    return std::filesystem::u8path (session.getSessionDirectory().getFullPathName().toStdString());
}

static std::string lv2AuxStateTag (int lane, int slot)
{
    return "aux" + std::to_string (lane + 1) + "_slot" + std::to_string (slot + 1);
}

static std::filesystem::path lv2StateDirFor (const std::filesystem::path& root,
                                            const std::string& slotTag)
{
    if (root.empty()) return {};
    return root / "state" / "lv2" / slotTag;
}
#endif

static DecodedStateBlob decodeBase64Blob (const std::string& s, const char* slotKind)
{
    auto decoded = decodeStoredStateBase64 (s);
    if (decoded.unreadable)
    {
        std::fprintf (stderr,
                      "[Dusk Studio/session] %s state is unreadable (%zu bytes); "
                      "leaving the slot offline to preserve it\n",
                      slotKind, s.size());
        std::fflush (stderr);
    }
    return decoded;
}

template <typename SlotType>
static PluginStateToken pluginStateTokenOf (const SlotType& slot) noexcept
{
    return { static_cast<std::uint64_t> (slot.generation()), slot.stateRevision(), slot.isLoaded() };
}

// A hosted slot can own a plug-in the audio path no longer reaches - a sandbox
// child cut off by a block size or a failed prepare, a crashed child - and its
// edits still count.
static PluginStateToken pluginStateTokenOf (const PluginSlot& slot) noexcept
{
    return { static_cast<std::uint64_t> (slot.generation()), slot.stateRevision(), slot.holdsPlugin() };
}

// Snapshot a loaded native slot's state into its session string, false when it
// could not be read. A plugin that hands back nothing leaves an identity-matched
// stored copy alone; a replacement has already cleared the predecessor's copy in
// bindNativeStateToLoadedIdentity.
template <typename SlotType>
static bool captureNativeState (SlotType& slot, std::string& stateOut,
                                 const char* slotKind, int index)
{
    std::vector<uint8_t> blob;
    const bool read = slot.saveState (blob);
    if (read && ! blob.empty())
    {
        stateOut = dusk::base64::encode (blob.data(), blob.size());
        return true;
    }
    std::fprintf (stderr, "[Dusk Studio/session] %s %d saved no state; %s\n",
                  slotKind, index + 1,
                  stateOut.empty() ? "no matching stored copy retained"
                                   : "keeping the matching stored copy");
    std::fflush (stderr);
    return read;
}

template <typename SlotType>
static std::string pluginNameOf (const SlotType& slot)
{
    return hosting::nativePluginName (slot.getPath(), slot.getPluginId());
}

#if DUSKSTUDIO_HAS_NATIVE_AU
// Loaded by its identifier, not from a file that names it.
static std::string pluginNameOf (const au::NativeAuSlot& slot)
{
    const auto name = slot.displayName();
    return name.empty() ? slot.getPluginId() : name;
}
#endif

static std::string trackSlotName (int track) { return "Track " + std::to_string (track + 1); }

static std::string auxSlotName (int lane, int slot)
{
    return "Aux " + std::to_string (lane + 1) + " slot " + std::to_string (slot + 1);
}

static void bindBuiltinStateToLoadedIdentity (std::string& carriedId,
                                              std::string& carriedState,
                                              const std::string& liveId)
{
    hosting::retainStateForLiveIdentity ({ "builtin", carriedId, {} },
                                         { "builtin", liveId, {} }, carriedState);
    carriedId = liveId;
}

// Publish a live native identity and first invalidate any carried fallback that
// belongs to a different plug-in. Keeping this next to captureNativeState makes
// the required ordering explicit: owner check, identity publish, state capture.
#if DUSKSTUDIO_HAS_NATIVE_CLAP || DUSKSTUDIO_HAS_NATIVE_LV2 || DUSKSTUDIO_HAS_NATIVE_VST3
static void bindNativeStateToLoadedIdentity (
    const char* format, std::string& carriedLocation, std::string& carriedPluginId,
    std::string& carriedState, const std::string& liveLocation, const std::string& livePluginId)
{
    hosting::retainStateForLiveIdentity (
        { format, carriedLocation, carriedPluginId }, { format, liveLocation, livePluginId }, carriedState);
    carriedLocation = liveLocation;
    carriedPluginId = livePluginId;
}
#endif

template <typename StringType>
static void bindNativeStateToLoadedIdentity (
    const char* format,
    StringType& carriedLocation,
    StringType& carriedPluginId,
    std::string& carriedState,
    const std::string& liveLocation,
    const std::string& livePluginId)
{
    hosting::retainStateForLiveIdentity (
        { format, carriedLocation.toStdString(), carriedPluginId.toStdString() },
        { format, liveLocation, livePluginId },
        carriedState);
    carriedLocation = StringType::fromUTF8 (liveLocation.c_str());
    carriedPluginId = StringType::fromUTF8 (livePluginId.c_str());
}

template <typename StringType>
static void bindNativeStateToLoadedIdentity (
    const char* format,
    StringType& carriedLocation,
    std::string& carriedState,
    const std::string& liveLocation)
{
    StringType noPluginId;
    bindNativeStateToLoadedIdentity (format, carriedLocation, noPluginId,
                                     carriedState, liveLocation, {});
}

// The blob decoded, the plugin loaded, and the plugin then refused the bytes.
// Without this the slot silently comes up at its defaults.
static void noteStateRejected (const char* slotKind, int index, std::size_t bytes,
                               int auxLane = -1)
{
    const auto message = pluginstate::stateRejectedMessage (slotKind, index, bytes, auxLane);
    std::fputs (message.c_str(), stderr);
    std::fputc ('\n', stderr);
    std::fflush (stderr);
}

#if DUSKSTUDIO_HAS_NATIVE_AU
// JUCE's AU descriptor already carries the platform-stable component triple.
// Move it and the carried property-list state onto the native keys once; a
// subsequent save emits only the native form.
static void migrateLegacyAuSlot (
    std::optional<PluginDescriptor>& descriptor,
    juce::String& legacyXml,
    juce::String& legacyState,
    juce::String& nativeIdentifier,
    std::string& nativeState,
    PluginManager& manager)
{
    if (nativeIdentifier.isNotEmpty()) return;

    auto candidate = descriptor;
    if (! candidate.has_value() && legacyXml.isNotEmpty())
    {
        PluginDescriptor converted;
        if (manager.descriptorFromLegacyXml (legacyXml, converted))
            candidate = std::move (converted);
    }
    if (! candidate.has_value() || candidate->formatName != "AudioUnit") return;

    au::ComponentId id;
    if (! au::ComponentId::parse (candidate->location, id)) return;

    // Writes nativeState only on success, so a legacy blob that cannot be read
    // leaves the slot exactly as it was.
    std::string transcoded;
    if (! transcodeLegacyStateBase64 (legacyState.toStdString(), transcoded)) return;
    nativeState = transcoded;

    nativeIdentifier = id.toString();
    descriptor.reset();
    legacyXml.clear();
    legacyState.clear();
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_VST3
template <typename Binding>
static auto legacyVst3BindingAt (Binding& binding, MidiBindingTarget target, int owner) noexcept
    -> decltype (&binding.vst3Parameter)
{
    if (binding.target == target && binding.targetIndex == owner)
        return &binding.vst3Parameter;
    if (target == MidiBindingTarget::TrackPluginParam
        && binding.target == MidiBindingTarget::TrackPluginParamBank
        && owner >= 0 && owner < Session::kNumTracks
        && binding.targetIndex == owner % Session::kBankSize)
        return &binding.vst3BankParameters[(size_t) (owner / Session::kBankSize)];
    return nullptr;
}

static void resolveLegacyVst3Bindings (Session& session, MidiBindingTarget target, int owner,
                                      const vst3::NativeVst3Slot& slot,
                                      std::vector<std::pair<MidiBinding, MidiBinding>>* receipts = nullptr)
{
    const auto unresolved = [target, owner] (const MidiBinding& binding)
    {
        const auto* value = legacyVst3BindingAt (binding, target, owner);
        return value != nullptr && *value && ! (*value)->id;
    };
    const auto& bindings = session.midiBindings.current();
    if (! std::any_of (bindings.begin(), bindings.end(), unresolved)) return;
    const auto order = slot.legacyParameterOrder();
    session.midiBindings.mutate ([&] (std::vector<MidiBinding>& updated)
    {
        for (auto& binding : updated)
        {
            auto* value = legacyVst3BindingAt (binding, target, owner);
            if (value == nullptr || ! *value || (*value)->id) continue;
            auto& parameter = **value;
            const auto ordinal = static_cast<std::size_t> (binding.paramIndex);
            if (ordinal < order.size() && order[ordinal]
                && slot.matchesLegacyBinding (parameter.classReference, parameter.legacyVersion))
            {
                if (receipts != nullptr) receipts->emplace_back (binding, MidiBinding {});
                parameter.id = order[ordinal];
                parameter.classReference = slot.getPluginId();
                parameter.legacyVersion.clear();
                if (receipts != nullptr) receipts->back().second = binding;
            }
            else
                std::fprintf (stderr, "[Dusk Studio/MIDI] %s %d VST3 parameter index %d could not be resolved. "
                              "The binding is inactive until MIDI Learn assigns a control.\n",
                              target == MidiBindingTarget::TrackPluginParam ? "Track" : "Aux lane",
                              owner + 1, binding.paramIndex);
        }
    });
}
#endif

#if DUSKSTUDIO_HAS_MULTISAMPLE
// Sessions written while the multisample instrument was hosted as a JUCE plugin
// carry a "DuskMultisample" descriptor whose location is the
// soundfont path, plus the same ValueTree state blob the native rung reads. Move
// those onto the native keys once; the next save writes only the native form.
static void migrateLegacyMultisampleTrack (Track& track, PluginManager& manager)
{
    if (track.nativeMultisamplePath.isNotEmpty())
        return;

    auto descriptor = track.pluginDescriptor;
    if (! descriptor.has_value() && track.pluginLegacyDescriptionXml.isNotEmpty())
    {
        PluginDescriptor converted;
        if (manager.descriptorFromLegacyXml (track.pluginLegacyDescriptionXml, converted))
            descriptor = std::move (converted);
    }
    if (! descriptor.has_value() || descriptor->formatName != "DuskMultisample")
        return;
    // No soundfont named: leave the legacy pair alone rather than clearing it -
    // wiping it here would destroy the blob on the next save and restore nothing.
    if (descriptor->location.empty()) return;

    // See migrateLegacyAuSlot: an unreadable blob aborts the migration with the
    // legacy pair untouched rather than moving a slot whose state is lost.
    std::string transcoded;
    if (! transcodeLegacyStateBase64 (track.pluginStateBase64.toStdString(),
                                      transcoded)) return;
    track.nativeMultisampleStateBase64 = transcoded;

    track.nativeMultisamplePath = descriptor->location;
    track.pluginDescriptor.reset();
    track.pluginLegacyDescriptionXml.clear();
    track.pluginStateBase64.clear();
}
#endif

class AudioEngine::PerfReporter final : public dusk::Timer
{
public:
    explicit PerfReporter (AudioEngine& e) : engine (e) { startTimer (2000); }
    ~PerfReporter() override { stopTimer(); }

private:
    void timerCallback() override { engine.printPerfTable(); }
    AudioEngine& engine;
};

void AudioEngine::printPerfTable()
{
    // The per-counter exchanges aren't a consistent snapshot - a block
    // can land between them, skewing the averages by ~1 block out of
    // the hundreds in a reporting window. Fine for a diagnostic.
    const auto blocks = perf.blocks.exchange (0, std::memory_order_relaxed);
    if (blocks <= 0) return;

    static const char* const names[PerfSections::kNumSections] = {
        "pre (midi/sync/bindings/automation/pdc/playback prep)",
        "strip DSP (24 tracks: playback read + chain + accumulate)",
        "meter + record tail",
        "bus loop",
        "aux loop",
        "master + metronome + output",
    };

    const double tps      = (double) juce::Time::getHighResolutionTicksPerSecond();
    const double sr       = currentSampleRate.load (std::memory_order_relaxed);
    const int    bs       = currentBlockSize.load (std::memory_order_relaxed);
    const double budgetUs = (sr > 0.0 && bs > 0) ? 1.0e6 * (double) bs / sr : 0.0;

    std::fprintf (stderr,
                  "[Dusk Studio/perf] %lld blocks @ %.0f Hz / %d samples (budget %.0f us)\n",
                  (long long) blocks, sr, bs, budgetUs);

    for (int s = 0; s < PerfSections::kNumSections; ++s)
    {
        const auto t = perf.ticks[(size_t) s].exchange (0, std::memory_order_relaxed);
        const double us = 1.0e6 * (double) t / tps / (double) blocks;
        std::fprintf (stderr, "  %-58s %8.1f us/block  %5.1f%%\n",
                      names[s], us, budgetUs > 0.0 ? 100.0 * us / budgetUs : 0.0);
    }

    const auto tot = perf.totalTicks.exchange (0, std::memory_order_relaxed);
    const double totUs = 1.0e6 * (double) tot / tps / (double) blocks;
    std::fprintf (stderr, "  %-58s %8.1f us/block  %5.1f%%\n",
                  "TOTAL callback", totUs,
                  budgetUs > 0.0 ? 100.0 * totUs / budgetUs : 0.0);
    std::fflush (stderr);
}

// Message-thread drain for the native and built-in slots' MIDI-binding rings (the
// audio thread's binding apply can't touch the instances' single-producer param
// rings directly). Built-in slots exist in every build, so the drain does too; each
// native format's calls stay behind its own flag. 30 Hz matches PluginSlot's own
// drain cadence; a tick over empty rings is a few atomic operations per slot. A CLAP
// insert no block is running also gets its plug-in's flush requests and queued writes
// here. An LV2 or VST3 one that runs again gets what its ring had no room for, and a
// VST3's edit controller what its processor reported.
void AudioEngine::serviceNativeParamQueues()
{
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    const auto now = std::chrono::steady_clock::now();
#endif
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& strip = getChannelStrip (t);
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        strip.getNativeClapSlot().drainQueuedParamBindings();
        strip.getNativeClapSlot().serviceIdleParams (now);
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        strip.getNativeLv2Slot().drainQueuedParamBindings();
        if (auto* inst = strip.getNativeLv2Slot().getInstance())
            inst->drainPatchFeedback();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        strip.getNativeVst3Slot().drainQueuedParamBindings();
        strip.getNativeVst3Slot().moveWaitingChanges();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        strip.getNativeAuSlot().drainQueuedParamBindings();
#endif
        strip.getBuiltinSlot().drainQueuedParamBindings();
    }
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
    {
        auto& lane = getAuxLaneStrip (a);
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
        {
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            lane.getNativeClapSlot (s).drainQueuedParamBindings();
            lane.getNativeClapSlot (s).serviceIdleParams (now);
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
            lane.getNativeLv2Slot (s).drainQueuedParamBindings();
            if (auto* inst = lane.getNativeLv2Slot (s).getInstance())
                inst->drainPatchFeedback();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
            lane.getNativeVst3Slot (s).drainQueuedParamBindings();
            lane.getNativeVst3Slot (s).moveWaitingChanges();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
            lane.getNativeAuSlot (s).drainQueuedParamBindings();
#endif
            lane.getBuiltinSlot (s).drainQueuedParamBindings();
        }
    }
}

class AudioEngine::NativeParamDrain final : public dusk::Timer
{
public:
    explicit NativeParamDrain (AudioEngine& e) : engine (e) { startTimerHz (30); }
    ~NativeParamDrain() override { stopTimer(); }
    void timerCallback() override
    {
        engine.serviceNativeParamQueues();

#if DUSKSTUDIO_HAS_NATIVE_VST3 || DUSKSTUDIO_HAS_NATIVE_CLAP
        // A VST3 latency or bus-layout change, and a CLAP restart request (how
        // an active CLAP plug-in announces a new latency), all need a
        // deactivate / activate cycle. Keep every flagged instance under one
        // engine fence while it rebuilds its process arrays and the slot
        // rebuilds its adapter. Each slot's pacer decides when: a latency
        // change is held through a take and spaced out for a plug-in that
        // keeps asking, and a VST3 bus-layout change runs at once.
        bool fenced = false;
        const double sr    = engine.getCurrentSampleRate();
        const int    block = engine.getCurrentBlockSize();
        const bool holdForTake = engine.transport.isRecording()
                                 || engine.recordManager.isActive();
        std::vector<PluginLoadFailure> takenOffline;
        // Deferred while an offline bounce drives the callback: the
        // suspendProcessing below would gate the render into silent blocks.
        // The flags stay set, so the cycle runs on the first tick after the
        // render ends.
        if (sr > 0.0 && block > 0
            && ! engine.offlineRenderActive.load (std::memory_order_acquire))
        {
            auto fence = [&]
            {
                if (! fenced) engine.suspendProcessing();
                fenced = true;
            };
            // discardRaisedMeanwhile runs under the same fence, right after the
            // cycle: a latency the plug-in announced from inside its own
            // activation (or while it was being brought back) is the one that
            // activation has just read, and honouring it would restart the
            // plug-in again on every tick.
            auto restart = [&] (auto& slot, auto&& discardRaisedMeanwhile)
            {
                fence();
                std::string err;
                if (! slot.reactivate (sr, block, err))
                    slot.quarantineAfterFailedReactivation();
                discardRaisedMeanwhile();
            };
            auto logHoldingBack = [] (const char* where, int index, const std::string& path)
            {
                std::fprintf (stderr,
                              "[Dusk Studio/AudioEngine] %s %d: plug-in \"%s\" keeps "
                              "asking to be restarted; holding its restarts until "
                              "it stops asking.\n",
                              where, index + 1, path.c_str());
            };
#if DUSKSTUDIO_HAS_NATIVE_VST3
            using Vst3Action = vst3::Vst3RestartPolicy::Action;
            auto cycleVst3 = [&] (auto& slot, vst3::Vst3RestartPolicy& policy,
                                  const char* where, int index, int slotIndex)
            {
                auto* inst = slot.getInstance();
                if (inst == nullptr) return;
                inst->refreshParamInfoIfChanged();
                const bool latencyChanged = slot.consumeLatencyChanged();
                switch (policy.tick (latencyChanged, inst->ioChangePending(),
                                     slot.isProcessingOnline(), holdForTake, slot.generation()))
                {
                    case Vst3Action::None:
                        return;
                    case Vst3Action::LatencyGaveUp:
                        logHoldingBack (where, index, slot.getPath());
                        return;
                    case Vst3Action::Restart:
                        // The pending I/O change holds processBlock off, so it is
                        // only cleared once the fence is up. One the plug-in raises
                        // during the cycle outlives it only if its buses then differ
                        // from the ones the cycle read (Vst3Instance::activate).
                        fence();
                        (void) inst->consumeIoChanged();
                        restart (slot, [&slot] { (void) slot.consumeLatencyChanged(); });
                        return;
                    case Vst3Action::DropIoChange:
                        // The slot was quarantined behind a fence that has since
                        // been passed, so no block reaches processBlock to read it.
                        (void) inst->consumeIoChanged();
                        return;
                    case Vst3Action::TakeOffline:
                        break;
                }
                fence();
                slot.quarantineAfterFailedReactivation();
                (void) inst->consumeIoChanged();
                std::fprintf (stderr,
                              "[Dusk Studio/AudioEngine] %s %d: plug-in \"%s\" keeps "
                              "changing its inputs and outputs as soon as it is "
                              "restarted; taken offline.\n",
                              where, index + 1, slot.getPath().c_str());
                if (policy.timesTakenOffline() != 1) return;
                std::string location = slotIndex < 0 ? "Track " + std::to_string (index + 1)
                                                     : "Aux " + std::to_string (index + 1)
                                                           + " slot " + std::to_string (slotIndex + 1);
                takenOffline.push_back ({
                    std::move (location),
                    hosting::nativePluginName (slot.getPath(), slot.getPluginId()),
                    "VST3",
                    "plug-in kept changing its inputs and outputs as soon as it was "
                    "restarted, so it was taken offline" });
            };
            for (int t = 0; t < Session::kNumTracks; ++t)
                cycleVst3 (engine.getChannelStrip (t).getNativeVst3Slot(),
                           vst3TrackPolicies[(size_t) t], "track", t, -1);
            for (int a = 0; a < Session::kNumAuxLanes; ++a)
                for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
                    cycleVst3 (engine.getAuxLaneStrip (a).getNativeVst3Slot (s),
                               vst3AuxPolicies[(size_t) a][(size_t) s], "aux lane", a, s);
#endif
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            auto cycleClap = [&] (auto& slot, hosting::RestartPacer& pacer,
                                  const char* where, int index)
            {
                switch (pacer.tick (slot.consumeRestartRequest(), holdForTake, slot.generation()))
                {
                    case hosting::RestartPacer::Action::None:
                        return;
                    case hosting::RestartPacer::Action::GaveUp:
                        logHoldingBack (where, index, slot.getPath());
                        return;
                    case hosting::RestartPacer::Action::Restart:
                        restart (slot, [&slot] { (void) slot.consumeRestartRequest(); });
                        return;
                }
            };
            for (int t = 0; t < Session::kNumTracks; ++t)
                cycleClap (engine.getChannelStrip (t).getNativeClapSlot(),
                           clapTrackPacers[(size_t) t], "track", t);
            for (int a = 0; a < Session::kNumAuxLanes; ++a)
                for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
                    cycleClap (engine.getAuxLaneStrip (a).getNativeClapSlot (s),
                               clapAuxPacers[(size_t) a][(size_t) s], "aux lane", a);
#endif
            if (fenced)
            {
                engine.resumeProcessing();
                engine.recomputePdc();
            }
        }
        if (! takenOffline.empty() && engine.onPluginRestoreAlert_)
            engine.onPluginRestoreAlert_ (std::move (takenOffline));
#endif

#if DUSKSTUDIO_HAS_NATIVE_AU
        bool auLatencyChanged = false;
        for (int t = 0; t < Session::kNumTracks; ++t)
            auLatencyChanged |= engine.getChannelStrip (t)
                                    .getNativeAuSlot().refreshLatencyIfChanged();
        for (int a = 0; a < Session::kNumAuxLanes; ++a)
            for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
                auLatencyChanged |= engine.getAuxLaneStrip (a)
                                        .getNativeAuSlot (s).refreshLatencyIfChanged();
        if (auLatencyChanged)
            engine.recomputePdc();
#endif
    }

    // A pacer keys its state on the slot's load generation, which another
    // strip can share, so it goes where its strip goes.
    void followTrackMove (const TrackMovePlan& plan)
    {
        const auto follow = [&plan] (auto& perTrack)
        {
            const auto was = perTrack;
            for (size_t t = 0; t < perTrack.size(); ++t)
                perTrack[t] = was[(size_t) plan.newToOld[t]];
        };
#if DUSKSTUDIO_HAS_NATIVE_VST3
        follow (vst3TrackPolicies);
#endif
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        follow (clapTrackPacers);
#endif
        (void) follow;
    }
private:
    AudioEngine& engine;

    template <typename Pacer>
    using AuxPacers = std::array<std::array<Pacer, AuxLaneParams::kMaxLanePlugins>,
                                 Session::kNumAuxLanes>;
#if DUSKSTUDIO_HAS_NATIVE_VST3
    std::array<vst3::Vst3RestartPolicy, Session::kNumTracks> vst3TrackPolicies;
    AuxPacers<vst3::Vst3RestartPolicy> vst3AuxPolicies;
#endif
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    std::array<hosting::RestartPacer, Session::kNumTracks> clapTrackPacers;
    AuxPacers<hosting::RestartPacer> clapAuxPacers;
#endif
};

#if DUSKSTUDIO_HAS_MULTISAMPLE
struct AudioEngine::MultisampleLoadState
{
    struct RestoreFailure
    {
        std::size_t trackIndex;
        std::uint64_t requestGeneration, slotGeneration;
        PluginLoadFailure failure;
    };
    // A locator restore resolves the saved reference to this machine's file.
    // Until the instrument changes, the session keeps persisting what it saved.
    struct PortableRestore
    {
        std::uint64_t slotGeneration = 0;
        sfz::ManagedSfzLocator locator;
        std::string resolvedPath;
        std::vector<std::uint8_t> restoredState;
        decltype (Track::nativeMultisamplePath) savedPath;
        std::string savedState;
    };
    MultisampleLoader worker;
    std::uint64_t sessionGeneration = 1;
    std::array<std::uint64_t, Session::kNumTracks> generations {};
    std::array<bool, Session::kNumTracks> pending {};
    std::array<std::optional<MultisampleLoader::Request>, Session::kNumTracks> deferred;
    std::vector<RestoreFailure> restoreFailures;
    // Indexed by strip owner, so a track move keeps its receipt.
    std::array<std::optional<PortableRestore>, Session::kNumTracks> portableRestores;
};
#endif

AudioEngine::AudioEngine (Session& sessionToBindTo, int initialWorkers)
    : session (sessionToBindTo), desiredWorkers (std::max (0, initialWorkers))
   #if ! defined(__linux__) && ! DUSKSTUDIO_HAS_NATIVE_COREMIDI
    // The JUCE MIDI fallback drives its input enable/callback lifecycle through
    // a device manager, and it has to be this engine's own. Native MIDI backends
    // own their connections.
    , midiIn (midi::makeJuceMidiInputBackend (&deviceManager.juceManager()))
   #endif
{
    sfzLibrary = std::make_unique<sfz::LibraryService>();
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleLoads = std::make_unique<MultisampleLoadState>();
#endif
    if (const char* p = std::getenv ("DUSKSTUDIO_PERF"); p != nullptr && p[0] == '1')
    {
        perf.enabled.store (true, std::memory_order_relaxed);
        perfReporter = std::make_unique<PerfReporter> (*this);
    }

    nativeParamDrain = std::make_unique<NativeParamDrain> (*this);

    // Held by unique_ptr so AudioEngine.h stays free of McuReceiver /
    // McuController definitions.
    mcuReceiver   = std::make_unique<McuReceiver>   (session);
    mcuController = std::make_unique<McuController> (session);
    mcuController->setSink ([this] (const dusk::MidiBuffer& buf)
    {
        // Message thread (30 Hz MCU tick); the bank's direct send blocks here,
        // not on the audio thread.
        const int outIdx = session.mcu.resolvedOutputIdx.load (std::memory_order_acquire);
        if (outIdx >= 0) midiOut.send (outIdx, buf);
    });
    mcuController->setTransportProvider ([this] { return &transport; });
    // The controller ticks on the message thread, which the timeline rate is read on.
    mcuController->setSampleRateProvider ([this] { return getTimelineSampleRate(); });
    playbackEngine.bindTransport (transport);
    transport.onLocate = [this] (std::int64_t position)
    {
        if (offlineRenderActive.load (std::memory_order_acquire) || isRenderClaimed()
            || recordManager.isLoopCaptureActive()) return;
        if (transport.isStopped()) transport.commitLocate (position);
        else transport.requestLocate (position);
    };
    // 500 units covers thousands of edits while bounding memory under
    // multi-hour sessions; without this the stack grows unbounded.
    // 50 minimum kept even when total exceeds the cap.
    undoManager.setMaxNumberOfStoredUnits (500, 50);

    // Drain silent-output diagnostics on the message thread (1 Hz) so the audio
    // callback never touches stdio. Cheap when nothing has stalled.
    diagTimer.startTimer (1000);

    playHead = std::make_unique<DuskStudioPlayHead> (hostedTransport);

    midiScheduledAhead.fill (-1);

    publishTempoMap();   // seed the snapshot (empty -> constant tempoBpm)
    seedStoppedHostedTransport();

    // High priority so a loaded message thread can't starve clock /
    // note delivery; still below the audio thread.
    midiOut.startPump();

    for (int i = 0; i < Session::kNumTracks; ++i)
    {
        strips[(size_t) i]->bind (session.track (i).strip);
        strips[(size_t) i]->bindPluginManager (pluginManager);
        strips[(size_t) i]->bindHardwareInsert (session.track (i).hardwareInsert);
    }
    // One block per stage, which every strip shares wherever a move puts it.
    for (auto& s : stripStorage)
        s.setCompStage (&stripCompStage.block());
    for (int i = 0; i < Session::kNumBuses; ++i)
    {
        busStrips[(size_t) i].bind (session.bus (i).strip);
        busStrips[(size_t) i].setCompStage (&busCompStage.block());
    }
    for (int i = 0; i < Session::kNumAuxLanes; ++i)
    {
        auxLaneStrips[(size_t) i].bind (session.auxLane (i).params);
        auxLaneStrips[(size_t) i].bindPluginManager (pluginManager);
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
            auxLaneStrips[(size_t) i].bindHardwareInsert (
                s, session.auxLane (i).hardwareInserts[(size_t) s]);
    }
    master.bind (session.master());
    master.setCompStage (&masterCompStage.block());
    masteringChain.bind (session.mastering());

    // The device manager registers the platform backends (native PipeWire/ALSA
    // on Linux in preference order, WASAPI/ASIO/DirectSound on Windows) and does
    // the initial pick. Restore the persisted per-machine setup so that pick only
    // decides the FIRST launch - otherwise every start re-runs the default pick,
    // which on Windows re-selects the first ASIO entry and re-instantiates app-shim
    // drivers the user switched away from. An empty blob (fresh machine, unreadable
    // file) makes initialise behave like a plain default-device open.
    std::string savedDeviceState;
    if (const auto stateFile = audioDeviceStateFile(); stateFile.existsAsFile())
        savedDeviceState = stateFile.loadFileAsString().toStdString();

    // The order the backends were registered in IS the preference order, so the
    // first one is what the app uses when it has the choice. Captured before
    // initialise because a failed open moves the current type off it.
    std::string preferredBackend;
    if (const auto types = deviceManager.getAvailableDeviceTypes(); ! types.empty())
        if (types.front() != nullptr)
            preferredBackend = types.front()->getTypeName();

    // macOS asks before an app may capture audio, and until the prompt is
    // answered CoreAudio holds any open that includes an input, then fails it,
    // output and all, if nobody answers for a few minutes. A first launch has
    // no saved setup to honour, so until access is granted it opens outputs
    // alone and asks for access separately; the input follows a yes.
    const bool firstLaunch = savedDeviceState.empty();
    const bool openInputs = ! firstLaunch
                            || device::microphoneAccess() == device::MicrophoneAccess::Granted;

    std::string deviceInitError;
    if (const auto err = deviceManager.initialise (openInputs ? kDeviceInputChannels : 0, 2,
                                                   savedDeviceState,
                                                   /*selectDefaultOnFailure*/ true);
        ! err.empty())
    {
        deviceInitError = err;
        std::fprintf (stderr,
                      "[Dusk Studio/AudioEngine] device-manager init reported: %s\n",
                      err.c_str());
    }

    // The saved setup can pin a device another app holds exclusively - an ALSA
    // hw: handle taken by PipeWire/JACK/another DAW, an ASIO driver taken by
    // whatever the user opened before us. The device manager's
    // selectDefaultDeviceOnFailure only re-picks another device NAME on the same
    // type, which is the same conflict, so recover across backends explicitly.
    // Nothing else in the app works without an open device: the channel strips
    // are prepared from the device callback, and every plugin and soundfont load
    // is refused until they are. This runs BEFORE addCallback /
    // addChangeListener: the audio thread isn't attached and no change handler is
    // wired yet, so the setup-switch broadcasts reach no one (no re-entrancy, no
    // fallback loop).
    {
        auto working = [this] { return device::hasWorkingOutput (deviceManager); };

        // The user's INTENDED backend + output device (from the saved blob), not
        // whatever initialise() landed on. Windows shared and exclusive modes
        // can expose the same endpoint name, so both fields identify a fallback.
        const auto savedDevice = deviceManager.deviceIdentityFromState (savedDeviceState);

        if (! working())
        {
            // The fallback devices below are opened with treatAsChosen (needed
            // so setAudioDeviceSetup actually starts them), which would let the
            // next change broadcast persist the fallback over the user's saved
            // (merely busy) device. Hold persistence until an explicit pick.
            deviceFallbackHold_ = true;

            std::vector<std::string> attemptedTypes;
            std::vector<std::string> outputOnlyTypes;
            const auto listed = [] (const std::vector<std::string>& types, const std::string& typeName)
            {
                return std::find (types.begin(), types.end(), typeName) != types.end();
            };
            auto attempted = [&attemptedTypes, &listed] (const std::string& typeName)
            {
                return listed (attemptedTypes, typeName);
            };

            // Clear the pinned (busy) device name + use default channels, else
            // setSetup can short-circuit to a non-started, sr-0 setup.
            auto openDefaultOnType = [this, &attemptedTypes, &outputOnlyTypes, &attempted]
                                     (const std::string& typeName, const std::string& devName)
            {
                if (! attempted (typeName)) attemptedTypes.push_back (typeName);
                outputOnlyTypes.push_back (typeName);
                deviceManager.setCurrentDeviceType (typeName, /*treatAsChosen*/ true);
                auto s = deviceManager.getSetup();
                s.inputDeviceName.clear();
                s.outputDeviceName         = devName;   // empty = the type's default device
                s.useDefaultInputChannels  = true;
                s.useDefaultOutputChannels = true;
                // Drop the failed device's rate/buffer so each fallback device
                // picks its own defaults instead of carrying over unsupported values.
                s.sampleRate = 0;
                s.bufferSize = 0;
                deviceManager.setSetup (s, /*treatAsChosen*/ true);
            };

            // 1) Native PipeWire default (the graph reaches the interface even
            //    while another app holds the raw ALSA hw handle).
           #if defined(DUSKSTUDIO_HAS_PIPEWIRE)
            openDefaultOnType ("PipeWire", {});
           #endif

            // 2) Walk ALSA device names; the busy one fails, the next (Built-in
            //    / HDMI / other interface) opens.
           #if defined(DUSKSTUDIO_HAS_ALSA)
            if (! working())
                for (auto* t : deviceManager.getAvailableDeviceTypes())
                {
                    if (t == nullptr || t->getTypeName() != "ALSA") continue;
                    t->scanForDevices();
                    for (const auto& name : t->getDeviceNames (/*wantInputNames*/ false))
                    {
                        openDefaultOnType ("ALSA", name);
                        if (working()) break;
                    }
                    break;
                }
           #endif

            // 3) Any backend not tried above. On Windows this is what carries the
            //    session off a busy or powered-down ASIO driver onto the shared
            //    Windows Audio path. A backend that already failed is skipped: a
            //    second open only repeats the failure, and on an exclusive driver
            //    it re-enters that driver (and, for ASIO, its control panel).
            if (! working())
            {
                if (auto* failedType = deviceManager.getCurrentDeviceType())
                    if (! attempted (failedType->getTypeName()))
                        attemptedTypes.push_back (failedType->getTypeName());
                for (auto* t : deviceManager.getAvailableDeviceTypes())
                {
                    if (t == nullptr || attempted (t->getTypeName())) continue;
                    openDefaultOnType (t->getTypeName(), {});
                    if (working()) break;
                }
            }

            // 4) The backend still current, with its default output alone, unless
            //    a step above already opened it that way. The open that failed
            //    paired that output with an input and failed whole with it. On
            //    macOS this is the only fallback there is: CoreAudio is the one
            //    backend, so steps 1-3 never run.
            if (! working())
                if (auto* type = deviceManager.getCurrentDeviceType();
                    type != nullptr && ! listed (outputOnlyTypes, type->getTypeName()))
                    device::openOutputAlone (deviceManager);
        }

        // Resolve the outcome unconditionally: this also catches the case where
        // the default-on-failure pick SILENTLY moved us onto a different working
        // device than the one saved - the user should still be told their
        // interface wasn't available. startupDeviceMessage() returns empty when
        // the saved device opened, so the normal path stays silent.
        auto* dev = deviceManager.getCurrentDevice();
        const bool opened = working();
        device::DeviceIdentity liveDevice;
        if (opened)
        {
            liveDevice.outputName = dev->getName();
            if (auto* liveType = deviceManager.getCurrentDeviceType())
                liveDevice.backendName = liveType->getTypeName();
        }
        startupDeviceMessage_ = duskstudio::startupDeviceMessage (
            opened, savedDevice, liveDevice);

        // Falling back across backends is invisible otherwise: the session works,
        // so nothing alerts, and the only record is a line on stderr the user
        // never sees. The bar carries it until they pick a device.
        backendFallbackNotice_ = duskstudio::backendFallbackNotice (
            ! savedDeviceState.empty(), preferredBackend, liveDevice.backendName);
        if (! backendFallbackNotice_.empty())
            std::fprintf (stderr, "[Dusk Studio/AudioEngine] %s\n",
                          backendFallbackNotice_.c_str());
    }

    // First launch only. The default pick, and the cross-backend fallback above
    // (which clears the input name so a busy device cannot block the reopen),
    // can both settle on an output with no input selected. Recording then rolls
    // and captures nothing. An existing configuration is never touched: a user
    // who chose no input keeps it.
    const auto microphone = device::microphoneAccess();
    if (firstLaunch && device::hasWorkingOutput (deviceManager))
    {
        if (openInputs)
        {
            // The alert and notice computed above still describe the device that
            // was open before a failed reopen closed it.
            if (! openFirstLaunchInput())
            {
                startupDeviceMessage_ = duskstudio::startupDeviceMessage (false, {}, {});
                backendFallbackNotice_.clear();
            }
        }
        else
        {
            std::fprintf (stderr,
                          "[Dusk Studio/AudioEngine] first launch: microphone access is %s; "
                          "opened the output alone.\n",
                          microphone == device::MicrophoneAccess::Denied ? "denied"
                                                                         : "not decided yet");
        }
    }
    // Asked whenever access is still undecided, so the transport bar follows the
    // answer; only a first launch that left its input out adds one on a yes.
    if (microphone == device::MicrophoneAccess::Undecided)
    {
        const bool addInput = firstLaunch && ! openInputs;
        device::requestMicrophoneAccess ([this, alive = deviceCallbacksAlive, addInput] (bool granted)
        {
            dusk::callAsync ([this, alive, granted, addInput]
            {
                if (alive->load (std::memory_order_acquire))
                    applyMicrophoneAnswer (granted, addInput);
            });
        });
    }
    microphoneNotice_ = device::microphoneAccessNotice (microphone);

    // Defer hot-plug handling to a fresh message-thread turn so a backend
    // notification never re-enters its own stop/rebuild lifecycle.
    midiIn.setDeviceChangeHandler ([this, alive = midiHotplugAlive]
    {
        dusk::callAsync ([this, alive]
        {
            if (alive->load (std::memory_order_acquire))
                noteMidiDeviceChange();
        });
    });

    // Build both MIDI banks before ANY callback is registered - the audio
    // callback iterates perInputMidi, so it must not be attachable while
    // rebuildMidiBanks sizes the vector.
    rebuildMidiBanks();
    midiIn.attachCallback();

    deviceManager.addCallback (this);

    // Detect hot-unplug (current device becomes null while we had one). Fires on
    // the message thread when the device manager's device list / current device
    // changes.
    deviceManager.addChangeListener (this, [this] { onDeviceManagerChanged(); });
}

// Long enough to swallow one device's announce burst, short enough that a
// controller shows up while the user is still reaching for the mouse. It is
// also the re-check period while a take holds the refresh off.
static constexpr int kMidiHotplugDelayMs = 400;

void AudioEngine::noteMidiDeviceChange()
{
    ++midiHotplugNotices;
    // A single plug raises a client arrival plus one port arrival per port, and
    // a hub raises several devices' worth. The armed timer IS the pending flag,
    // so re-arming while it runs is what collapses the burst into one rebuild.
    if (! midiHotplugTimer.isTimerRunning())
        midiHotplugTimer.startTimer (kMidiHotplugDelayMs);
}

void AudioEngine::serviceMidiHotplug()
{
    // Keep the pending refresh out of a take, render or another engine fence.
    if (! transport.isStopped() || offlineRenderActive.load (std::memory_order_acquire)
        || isProcessingSuspended()) return;

    midiHotplugTimer.stopTimer();
    refreshMidiInputs();
}

void AudioEngine::refreshMidiInputs()
{
    if (! transport.isStopped() || offlineRenderActive.load (std::memory_order_acquire) || isProcessingSuspended())
    {
        noteMidiDeviceChange();
        return;
    }

    // Reattaching audio re-prepares all DSP, clears meters and defeats a
    // caller's deliberate detachment. The process gate drains audio without
    // changing callback registration or the timeline's sample rate.
    suspendProcessing();
    workerPool.quiesce();
    struct ResumeGuard
    {
        AudioEngine& engine;
        ~ResumeGuard() { engine.resumeProcessing(); }
    };
    const ResumeGuard resumeGuard { *this };
    midiIn.detachCallback();

    // Disable currently-enabled inputs before rebuilding so the device
    // manager's own bookkeeping releases the OS handles. The new pass
    // re-enables whichever devices are still present.
    midiIn.disableAllDevices();

    rebuildMidiBanks();

    // The track-side index atoms may now point at moved or removed
    // devices. Re-resolve each track's saved identifier so a refresh
    // doesn't silently break existing routing. Tracks with no saved
    // identifier (very old sessions) keep their raw index, clamped.
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& track = session.track (t);
        if (! track.midiInputIdentifier.empty())
        {
            track.midiInputIndex.store (
                midiIn.resolveIndex (track.midiInputIdentifier),
                std::memory_order_relaxed);
        }
        else
        {
            const int cur = track.midiInputIndex.load (std::memory_order_relaxed);
            if (cur >= (int) midiIn.getDevices().size())
                track.midiInputIndex.store (-1, std::memory_order_relaxed);
        }
        if (! track.midiOutputIdentifier.empty())
        {
            track.midiOutputIndex.store (
                midiOut.resolveIndex (track.midiOutputIdentifier),
                std::memory_order_relaxed);
        }
        else
        {
            const int cur = track.midiOutputIndex.load (std::memory_order_relaxed);
            if (cur >= (int) midiOut.getDevices().size())
                track.midiOutputIndex.store (-1, std::memory_order_relaxed);
        }
    }

    // Open outputs while audio is gated: ensureOpen mutates the output bank.
    openConfiguredMidiOutputs();

    midiIn.attachCallback();

    midiHotplugNoticesRefreshed = midiHotplugNotices;
    broadcastChange();
}

void AudioEngine::addChangeCallback (void* token, std::function<void()> fn)
{
    if (token != nullptr) changeListeners[token] = std::move (fn);
}

void AudioEngine::removeChangeCallback (void* token) { changeListeners.erase (token); }

void AudioEngine::broadcastChange()
{
    jassert (juce::MessageManager::existsAndIsCurrentThread());

    if (changeBroadcastPending.exchange (true, std::memory_order_acq_rel)) return;
    auto keepAlive = changeListenersAlive;
    const bool queued = dusk::callAsync ([this, keepAlive]
    {
        if (! keepAlive->load (std::memory_order_acquire)) return;
        changeBroadcastPending.store (false, std::memory_order_release);
        fireChangeListeners();
    });
    if (! queued) changeBroadcastPending.store (false, std::memory_order_release);
}

void AudioEngine::fireChangeListeners()
{
    // Snapshot the owner keys, not the closures: a callback may add or remove
    // subscribers. Re-check each owner against the live map and copy its
    // callback before calling, so an owner removing itself mid-call is safe.
    std::vector<void*> owners;
    owners.reserve (changeListeners.size());
    for (auto& entry : changeListeners)
        owners.push_back (entry.first);
    for (auto* owner : owners)
    {
        auto it = changeListeners.find (owner);
        if (it == changeListeners.end()) continue;
        auto cb = it->second;
        if (cb) cb();
    }
    midiHotplugNoticesSettled = midiHotplugNoticesRefreshed;
}

void AudioEngine::publishTempoMap()
{
    rtTempoMap.publish (std::make_unique<TempoMap> (session.tempoMap));
}

dusk::TransportPosition AudioEngine::captureHostedTransport (
    Transport::State state, std::int64_t samples, bool loopEnabled,
    std::int64_t loopStart, std::int64_t loopEnd) const noexcept
{
    const double sampleRate = currentSampleRate.load (std::memory_order_relaxed);
    auto position = snapshotTransport (state, samples,
        (double) session.tempoBpm.load (std::memory_order_acquire), sampleRate,
        session.beatsPerBar.load (std::memory_order_relaxed),
        session.beatUnit.load (std::memory_order_relaxed), loopEnabled, loopStart, loopEnd);
    applyTransportTempoMap (position, rtTempoMap.read(), sampleRate, kMidiTicksPerQuarter);
    return position;
}

void AudioEngine::seedStoppedHostedTransport() noexcept
{
    // Device-stop callbacks defer publication to the owner's parked stop path.
    if (std::this_thread::get_id() != ownerThread) return;
    const SnapshotReadScope snapshotReads;
    auto position = captureHostedTransport (Transport::State::Stopped,
        transport.getCommittedPlayhead(), transport.isLoopEnabled(),
        transport.getLoopStart(), transport.getLoopEnd());
    const double sampleRate = currentSampleRate.load (std::memory_order_relaxed);
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0)
        position.timeInSeconds = position.ppqPosition = position.ppqLoopStart = position.ppqLoopEnd
            = std::numeric_limits<double>::quiet_NaN();
    hostedTransport.publish (&position);
}

void AudioEngine::setTempoPoints (std::vector<TempoPoint> pts)
{
    session.tempoMap.setPoints (std::move (pts));
    // Keep the constant tempoBpm mirroring the bar-1 tempo so the transport
    // readout and the empty-map fallback show the right number while a map is
    // active. release pairs with the audio thread's acquire.
    if (! session.tempoMap.empty())
        session.tempoBpm.store (session.tempoMap.points().front().bpm,
                                 std::memory_order_release);
    publishTempoMap();
}

void AudioEngine::recomputePdc() noexcept
{
    int latency[Session::kNumTracks];
    int keySource[Session::kNumTracks];
    bool frozenTrack[Session::kNumTracks];
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& strip = *strips[(size_t) t];
        int lat = 0;
        // MIDI tracks report 0: the instrument's latency is already absorbed by
        // the MIDI scheduling pre-shift (audioDeviceIOCallback), so
        // their output is timeline-aligned as if zero-latency.
        const bool midi = session.track (t).mode.load (std::memory_order_relaxed)
                              == (int) Track::Mode::Midi;
        // A frozen track plays its baked WAV with the baked plugin bypassed, so
        // PLUGIN latency must not count toward PDC - it's a zero-latency disk
        // source (the bake was captured pre-PDC; see ChannelStrip freeze tap).
        // A HARDWARE insert is different: the frozen strip path still runs it
        // on the WAV audio, so its measured loop latency counts.
        const bool frozen = session.track (t).frozen.load (std::memory_order_relaxed);
        const int  mode   = strip.insertMode.load (std::memory_order_relaxed);
        if (mode == ChannelStrip::kInsertHardware && (frozen || ! midi))
        {
            lat = strip.getHardwareInsertSlot().getLatencySamples();
        }
        else if (! midi && ! frozen)
        {
            if (mode == ChannelStrip::kInsertPlugin)
                lat = strip.getInsertPluginLatencySamples();
        }
        latency[t] = std::clamp (lat, 0, ChannelStrip::kMaxPdcSamples);
        keySource[t] = session.track (t).strip.compKeySource.load (std::memory_order_relaxed);
        frozenTrack[t] = frozen;
    }
    int busKeySource[Session::kNumBuses];
    for (int b = 0; b < Session::kNumBuses; ++b)
        busKeySource[b] = session.bus (b).strip.compKeySource.load (std::memory_order_relaxed);

    // A compressor keyed from another strip waits for the key, which that
    // strip's compressor has delayed, and every strip waits with it.
    keyrouting::Routing keys;
    keyrouting::resolve (keySource, frozenTrack, busKeySource, keys);
    const int keyLatency = stripKeyLatency.load (std::memory_order_relaxed);

    int comp[Session::kNumTracks];
    const int deepest = pdc::computeCompensations (latency, comp, Session::kNumTracks);
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        strips[(size_t) t]->setPdcCompensationSamples (comp[t], latency[t]);
        const auto delays = keyrouting::delaysFor (keys, t, keyLatency);
        strips[(size_t) t]->setKeyDelays (delays.compensation, delays.pre, delays.post);
    }
    aggregatePdcLatencySamples.store (deepest + keyrouting::extraLatency (keys, keyLatency),
                                      std::memory_order_relaxed);

    // Aux-lane (send-effect) latency delays only the wet return. Master-stage
    // targets: dry mix waits for the deepest lane, each return for
    // (deepest - own). Buses host no plugins, so delaying the mix after the
    // bus pass covers them too. Slots on a lane run in series - their
    // latencies sum.
    int auxLat[Session::kNumAuxLanes];
    int deepestAux = 0;
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
    {
        auto& lane = auxLaneStrips[(size_t) a];
        int laneLat = 0;
        for (int p = 0; p < AuxLaneStrip::kMaxPlugins; ++p)
        {
            const int mode = lane.insertMode[(size_t) p].load (std::memory_order_relaxed);
            if (mode == AuxLaneStrip::kInsertPlugin)
            {
                int slotLat = lane.getPluginSlot (p).getLatencySamples();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
                if (lane.isNativeClapLoaded (p))
                    slotLat = lane.getNativeClapSlot (p).getLatencySamples();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
                if (lane.isNativeLv2Loaded (p))
                    slotLat = lane.getNativeLv2Slot (p).getLatencySamples();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
                if (lane.isNativeVst3Loaded (p))
                    slotLat = lane.getNativeVst3Slot (p).getLatencySamples();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
                if (lane.isNativeAuLoaded (p))
                    slotLat = lane.getNativeAuSlot (p).getLatencySamples();
#endif
                if (lane.isBuiltinLoaded (p))
                    slotLat = lane.getBuiltinSlot (p).getLatencySamples();
                laneLat += std::max (0, slotLat);
            }
            else if (mode == AuxLaneStrip::kInsertHardware)
                laneLat += std::max (0, lane.getHardwareInsertSlot (p).getLatencySamples());
        }
        auxLat[a]  = std::clamp (laneLat, 0, ChannelStrip::kMaxPdcSamples);
        deepestAux = std::max (deepestAux, auxLat[a]);
    }
    masterDryPdcTarget.store (deepestAux, std::memory_order_relaxed);
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
        auxReturnPdcTarget[(size_t) a].store (deepestAux - auxLat[a], std::memory_order_relaxed);
}

int AudioEngine::getTrackOutputLatencySamples() const noexcept
{
    return getAggregatePdcLatencySamples() + strips[0]->getOversamplingLatencySamples()
         + getStripCompLatencySamples();
}

int AudioEngine::getBusOutputLatencySamples() const noexcept
{
    return getTrackOutputLatencySamples() + getBusCompLatencySamples();
}

int AudioEngine::getAuxReturnLatencySamples() const noexcept
{
    return getTrackOutputLatencySamples() + getMasterDryPdcTargetSamples()
         + getBusCompLatencySamples();
}

int AudioEngine::getMixLatencySamples() const noexcept
{
    return getTrackOutputLatencySamples() + getBusCompLatencySamples()
         + getMasterDryPdcTargetSamples() + master.getOversamplingLatencySamples()
         + getMasterCompLatencySamples() + getMasterTapeLatencySamples();
}

std::string AudioEngine::compValueText (CompStage kind, CompParamId id, float value)
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    const auto& textStage = kind == CompStage::Strip ? stripStorage[0].getCompressor (true)
                                                     : busStrips[0].getCompressor();
    return textStage.valueText (id, value);
#else
    (void) kind; (void) id; (void) value;
    return {};
#endif
}

bool AudioEngine::compValueFromText (CompStage kind, CompParamId id, const std::string& text, float& value)
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    const auto& textStage = kind == CompStage::Strip ? stripStorage[0].getCompressor (true)
                                                     : busStrips[0].getCompressor();
    return textStage.valueFromText (id, text, value);
#else
    (void) kind; (void) id; (void) text; (void) value;
    return false;
#endif
}

std::string AudioEngine::compStepsText (CompStage kind, CompParamId id, const char* separator)
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    const auto& textStage = kind == CompStage::Strip ? stripStorage[0].getCompressor (true)
                                                     : busStrips[0].getCompressor();
    return textStage.stepsText (id, separator);
#else
    (void) kind; (void) id; (void) separator;
    return {};
#endif
}

void AudioEngine::snapCompStagesFromSession() noexcept
{
    bool strip = false, bus = false;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& track = session.track (t);
        strip = strip || (track.strip.compEnabled.load (std::memory_order_relaxed)
                          && ! track.frozen.load (std::memory_order_relaxed));
    }
    for (int b = 0; b < Session::kNumBuses; ++b)
        bus = bus || session.bus (b).strip.compEnabled.load (std::memory_order_relaxed);
    stripCompStage.snap (strip);
    busCompStage.snap (bus);
    masterCompStage.snap (session.master().compEnabled.load (std::memory_order_relaxed));
}

void AudioEngine::snapCompStages() noexcept
{
    // Release: the block that takes the request reads the switches stored
    // before it.
    compStageSnapRequests.fetch_add (1, std::memory_order_release);
}

void AudioEngine::advanceCompStages (bool transportStopped, int numSamples) noexcept
{
    if (const auto pauses = compStagePauseRequests.load (std::memory_order_relaxed);
        pauses != compStagePausesSeen)
    {
        compStagePausesSeen = pauses;
        stripCompStage.markPause();
        busCompStage.markPause();
        masterCompStage.markPause();
    }
    if (const auto snaps = compStageSnapRequests.load (std::memory_order_acquire);
        snaps != compStageSnapsSeen)
    {
        compStageSnapsSeen = snaps;
        snapCompStagesFromSession();
    }

    // A frozen track's compressor is in its file, so it does not hold the
    // strips' latency on.
    bool strip = false, bus = false;
    for (int t = 0; t < Session::kNumTracks && ! strip; ++t)
    {
        const auto& track = session.track (t);
        strip = track.strip.compEnabled.load (std::memory_order_relaxed)
             && ! track.frozen.load (std::memory_order_relaxed);
    }
    for (int b = 0; b < Session::kNumBuses && ! bus; ++b)
        bus = session.bus (b).strip.compEnabled.load (std::memory_order_relaxed);
    stripCompStage.advance (strip, transportStopped, numSamples);
    busCompStage.advance (bus, transportStopped, numSamples);
    masterCompStage.advance (session.master().compEnabled.load (std::memory_order_relaxed),
                             transportStopped, numSamples);
}

void AudioEngine::capturePrinted (int track, const float* left, const float* right,
                                  const PrintCapture& print, int numSamples, bool loop) noexcept
{
    // This block's strip output is its input from print.delay samples ago.
    const auto outputFrom = captureClock - print.delay;
    captureSchedule.forEachIn (std::max (outputFrom, print.from), outputFrom + numSamples,
        [&] (const CaptureSchedule::Span& kept) noexcept
        {
            const int offset = (int) (kept.inputStart - outputFrom);
            const float* writeL = left + offset;
            const float* writeR = right != nullptr ? right + offset : nullptr;
            if (! loop)
            {
                recordManager.writeInputBlock (track, writeL, writeR, kept.length);
                return;
            }
            RecordManager::LoopCaptureSpan span;
            span.passOrdinal = kept.passOrdinal;
            span.timelineStart = kept.timelineStart;
            span.callbackBaseOffset = offset;
            span.inputOffset = offset;
            span.numSamples = kept.length;
            span.startsPass = kept.startsPass;
            span.endsPass = kept.endsPass;
            recordManager.writeInputBlock (track, writeL, writeR, kept.length, &span);
        });
}

void AudioEngine::applyMasterPdcTargetsNow() noexcept
{
    recomputePdc();

    masterDryPdcApplied = masterDryPdcTarget.load (std::memory_order_relaxed);
    masterDryPdcL.reset();
    masterDryPdcR.reset();
    masterDryPdcL.setDelay (masterDryPdcApplied);
    masterDryPdcR.setDelay (masterDryPdcApplied);
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
    {
        const int t = auxReturnPdcTarget[(size_t) a].load (std::memory_order_relaxed);
        auxReturnPdcApplied[(size_t) a] = t;
        auxReturnPdcL[(size_t) a].reset();
        auxReturnPdcR[(size_t) a].reset();
        auxReturnPdcL[(size_t) a].setDelay (t);
        auxReturnPdcR[(size_t) a].setDelay (t);
    }
}

bool AudioEngine::freezePrepare (int trackIndex, std::filesystem::path& outFile, std::int64_t& lenSamples)
{
    lastFreezeError.clear();
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks)
        { lastFreezeError = "Invalid track"; return false; }

    auto& track = session.track (trackIndex);
    if (track.frozen.load (std::memory_order_relaxed))
        { lastFreezeError = "Track is already frozen"; return false; }

    // Render length: the track's content end + a tail so the instrument's
    // release / FX ringout decays before the WAV cuts. MIDI tracks freeze the
    // instrument + EQ/comp; audio tracks freeze the recorded audio through its
    // insert + EQ/comp (a big win at high oversampling).
    const bool isMidi = track.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi;
    std::int64_t contentEnd = 0;
    if (isMidi)
        for (const auto& mr : track.midiRegions.current())
            contentEnd = std::max (contentEnd, mr.timelineStart + mr.lengthInSamples);
    else
        for (const auto& r : track.regions)
            contentEnd = std::max (contentEnd, r.timelineStart + r.lengthInSamples);
    if (contentEnd <= 0)
        { lastFreezeError = "Track has no content to freeze"; return false; }

    // A hardware insert goes on running on a frozen track.
    if (! isMidi && ! track.strip.insertBypassed.load (std::memory_order_relaxed)
        && strips[(size_t) trackIndex]->insertMode.load (std::memory_order_acquire) == ChannelStrip::kInsertHardware
        && std::any_of (track.regions.begin(), track.regions.end(),
                        [&track] (const AudioRegion& r) { return track.printedThroughStrip (r.provenance); }))
    {
        lastFreezeError = "Takes recorded with PRINT already hold this track's hardware insert, and the insert keeps "
                          "working on a frozen track, so they would go through it twice. Bypass the insert first.";
        return false;
    }

    const double sr = getCurrentSampleRate();
    if (sr <= 0.0)
        { lastFreezeError = "Audio device not running"; return false; }
    constexpr double kFreezeTailSeconds = 5.0;
    lenSamples = contentEnd + (std::int64_t) (sr * kFreezeTailSeconds);

    const auto audioDir = std::filesystem::u8path (session.getAudioDirectory().getFullPathName().toStdString());
    std::error_code made;
    std::filesystem::create_directories (audioDir, made);
    if (! std::filesystem::is_directory (audioDir, made))
        { lastFreezeError = "Could not create audio directory"; return false; }
    const auto freezeDir = audioDir / freezefiles::kFolder;
    std::filesystem::create_directories (freezeDir, made);
    if (! std::filesystem::is_directory (freezeDir, made))
        { lastFreezeError = "Could not create freeze directory"; return false; }
    outFile = freezeDir / freezefiles::newName (trackIndex);
    return true;
}

void AudioEngine::commitFreeze (int trackIndex, const std::filesystem::path& outFile, std::int64_t lenSamples)
{
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks)
        return;
    auto& track = session.track (trackIndex);

    // Point frozenRegion at the baked WAV: one stereo region spanning the song
    // from timeline 0 at unity, no fades.
    auto& fr = track.frozenRegion;
    fr = AudioRegion {};
    fr.file            = juce::File (juce::String::fromUTF8 (outFile.u8string().c_str()));
    fr.timelineStart   = 0;
    fr.lengthInSamples = lenSamples;
    fr.sourceOffset    = 0;
    fr.numChannels     = 2;
    fr.gainDb          = 0.0f;
    track.frozenAudioPath = fr.file.getFullPathName();

    // A frozen track can't record (playback is the baked WAV), so it must not stay
    // record-armed - disarm via setTrackArmed so armedTrackCount stays consistent
    // (done before frozen is set; setTrackArmed only refuses to ARM a frozen track).
    session.setTrackArmed (trackIndex, false);

    // Capture the user's current bypass before forcing it on, so unfreeze can
    // restore it (freeze always bypasses to free CPU). Then bypass the
    // instrument (defensive - the frozen strip path already skips it) and
    // publish frozen with release so the audio thread sees the flag only after
    // frozenRegion + the path are fully written.
    auto& slot = strips[(size_t) trackIndex]->getPluginSlot();
    track.frozenPluginBypass.store (slot.isBypassed(), std::memory_order_relaxed);
    slot.setBypassed (true);
    track.frozen.store (true, std::memory_order_release);

    // Open the frozen WAV reader (and rebuild every track's readers).
    playbackEngine.preparePlayback (PlaybackEngine::Audition::Honour);
}

void AudioEngine::unfreezeTrack (int trackIndex)
{
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks)
        return;
    auto& track = session.track (trackIndex);
    if (! track.frozen.load (std::memory_order_relaxed))
        return;

    // Restore the pre-freeze bypass (not a blanket false) before clearing the
    // flag so a block observed between the two reads still routes through a
    // plugin in the user's intended bypass state.
    strips[(size_t) trackIndex]->getPluginSlot().setBypassed (
        track.frozenPluginBypass.load (std::memory_order_relaxed));
    if (track.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi)
    {
        track.hardwareInsert.savedSelection = HardwareInsertParams::Selection::Automatic;
        track.hardwareInsert.enabled.store (false, std::memory_order_relaxed);
        strips[(size_t) trackIndex]->insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    }
    track.frozen.store (false, std::memory_order_release);

    // Rebuild readers without the frozen stream (closes the frozen WAV handle)
    // BEFORE deleting the file.
    playbackEngine.preparePlayback (PlaybackEngine::Audition::Honour);

    // Delete the baked WAV - but only one we created: inside the session's audio
    // dir and named like our freeze output. A corrupt session could otherwise
    // point frozenAudioPath at an unrelated user file, and a deleted file is
    // gone.
    const auto sessionDir = std::filesystem::u8path (session.getSessionDirectory().getFullPathName().toStdString());
    const auto wav = std::filesystem::u8path (track.frozenAudioPath.toStdString());
    const auto audioDir = sessionDir / "audio";
    const auto folder = wav.parent_path();
    // Current freezes live in <audio>/freeze/; older sessions wrote straight into
    // <audio>/. The name has to be one of this track's, so a corrupt path can't
    // delete another track's render.
    // A folder that is a link may be another session's, whose render has the
    // same kind of name.
    std::error_code error;
    const bool engineOwned = (folder == audioDir / freezefiles::kFolder || folder == audioDir)
                          && freezefiles::isRenderOf (wav.filename().u8string(), trackIndex)
                          && dusk::fs::linkedFolderBelow (sessionDir, folder, error).empty();
    if (engineOwned && std::filesystem::is_regular_file (dusk::fs::nativeIOPath (wav), error))
        std::filesystem::remove (dusk::fs::nativeIOPath (wav), error);
    track.frozenAudioPath.clear();
    track.frozenRegion = AudioRegion {};
}

void AudioEngine::reapplyFreezeState() noexcept
{
    for (int t = 0; t < Session::kNumTracks; ++t)
        if (session.track (t).frozen.load (std::memory_order_relaxed))
            strips[(size_t) t]->getPluginSlot().setBypassed (true);
}

bool AudioEngine::canMoveTracks() const noexcept
{
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (std::any_of (multisampleLoads->pending.begin(), multisampleLoads->pending.end(),
                     [] (bool pending) { return pending; })) return false;
#endif
    // Suspended means another fence is up on this thread: the gate does not
    // nest, so the resume at the end of a move would let the callback back in
    // under its owner.
    return transport.isStopped() && ! offlineRenderActive.load (std::memory_order_acquire)
        && ! isProcessingSuspended();
}

bool AudioEngine::moveTracks (const TrackMovePlan& requested, const TrackSlotMask& refollow)
{
    // A mapping that is not one to one would hand one strip to two slots, which
    // the worker lanes would then process at once. A frozen track's baked audio
    // and its freeze file are named by its slot.
    const auto checked = trackMoveFromNewToOld (requested.newToOld);
    if (! canMoveTracks() || ! checked) return false;
    const auto& plan = *checked;
    for (int from = 0; from < Session::kNumTracks; ++from)
        if (plan.oldToNew[(size_t) from] != from
            && session.track (from).frozen.load (std::memory_order_acquire))
            return false;
    if (plan.isIdentity()) return true;

    if (onBeforeTracksMove) onBeforeTracksMove (plan);

    // The copies are made here, with the audio running, MIDI timelines and
    // their index included. What is left for the window below is swapping
    // them in, publishing snapshots, storing atomics and repointing the
    // strips: everything the callback reads that a move changes, changed with
    // no callback in flight. Nothing in the window loads or frees a plug-in,
    // or frees anything else: what the move replaces goes once the callback
    // runs again. Nothing suspends again.
    auto staged = session.stageTrackMove (plan, refollow);
    if (! staged) return false;

    suspendProcessing();
    session.landTrackMove (*staged);
    const auto follow = [&plan] (std::atomic<int>& slot)
    {
        const int was = slot.load (std::memory_order_relaxed);
        if (was >= 0 && was < Session::kNumTracks)
            slot.store (plan.oldToNew[(size_t) was], std::memory_order_relaxed);
    };
    follow (session.mcu.selectedChannel);
    follow (session.tuneTrackIndex);
    session.midiLearnPending.store (-1, std::memory_order_relaxed);

    const auto stripsWere = strips;
    const auto liveMidiWas = lastLiveMidiRoute;
    const auto chaseAfterDropWas = midiChaseAfterDrop;
    const auto midiAheadWas = midiScheduledAhead;
    const auto midiUpToWas = midiScheduledUpTo;
    const auto midiSilencedWas = midiTimelineSilenced;
    const auto timelineSeenWas = midiTimelineSeen;
    const auto deferredPedalsWere = midiDeferredPedals;
    const auto timelineSoundingWas = std::make_unique<decltype (midiTimelineSounding)> (midiTimelineSounding);
    const auto timelineControlsWas = std::make_unique<decltype (midiTimelineControls)> (midiTimelineControls);
    const auto liveMidiHeldWas = std::make_unique<decltype (liveMidiHeld)> (liveMidiHeld);
    const auto instrumentPlayedWas = instrumentPlayed;
    const auto auditionGatesWere = auditionGates;
    auditionQueue.renumberTracks ([&plan] (int was) { return plan.oldToNew[(size_t) was]; });
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto from = (size_t) plan.newToOld[(size_t) t];
        auto* strip = stripsWere[from];
        strips[(size_t) t] = strip;
        auditionGates[(size_t) t] = auditionGatesWere[from];
        lastLiveMidiRoute[(size_t) t] = liveMidiWas[from];
        midiChaseAfterDrop[(size_t) t] = chaseAfterDropWas[from];
        midiScheduledAhead[(size_t) t] = midiAheadWas[from];
        midiScheduledUpTo[(size_t) t] = midiUpToWas[from];
        midiTimelineSilenced[(size_t) t] = midiSilencedWas[from];
        midiTimelineSeen[(size_t) t] = timelineSeenWas[from];
        midiDeferredPedals[(size_t) t] = deferredPedalsWere[from];
        midiTimelineSounding[(size_t) t] = (*timelineSoundingWas)[from];
        midiTimelineControls[(size_t) t] = (*timelineControlsWas)[from];
        liveMidiHeld[(size_t) t] = (*liveMidiHeldWas)[from];
        instrumentPlayed[(size_t) t] = instrumentPlayedWas[from];
        strip->bind (session.track (t).strip);
        strip->bindHardwareInsert (session.track (t).hardwareInsert);
    }
    // A slot's MIDI bindings now drive another track's controls, so every
    // soft-takeover pickup re-arms, as after a bindings edit.
    pickupSnapshotKey = nullptr;
    session.recomputeRtCounters();
    resumeProcessing();
    staged.reset();
    session.reclaimTrackSnapshots();

    if (regionClipboard.sourceTrack >= 0 && regionClipboard.sourceTrack < Session::kNumTracks)
        regionClipboard.sourceTrack = plan.oldToNew[(size_t) regionClipboard.sourceTrack];
    nativeParamDrain->followTrackMove (plan);
    recomputePdc();
    playbackEngine.preparePlayback (PlaybackEngine::Audition::Honour);

    if (onTracksMoved) onTracksMoved (plan);
    return true;
}

void AudioEngine::reresolveTrackMidiFromSession()
{
    // Session load reuses existing banks rather than gating processing to
    // re-enumerate unchanged MIDI devices.
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& track = session.track (t);
        if (! track.midiInputIdentifier.empty())
            track.midiInputIndex.store (
                midiIn.resolveIndex (track.midiInputIdentifier),
                std::memory_order_relaxed);
        else if (track.midiInputIndex.load (std::memory_order_relaxed) >= (int) midiIn.getDevices().size())
            track.midiInputIndex.store (-1, std::memory_order_relaxed);

        if (! track.midiOutputIdentifier.empty())
            track.midiOutputIndex.store (
                midiOut.resolveIndex (track.midiOutputIdentifier),
                std::memory_order_relaxed);
        else if (track.midiOutputIndex.load (std::memory_order_relaxed) >= (int) midiOut.getDevices().size())
            track.midiOutputIndex.store (-1, std::memory_order_relaxed);
    }

    // Re-resolve the session-level MIDI wiring the same way: the sync
    // source/output and the MCU control surface each store a saved identifier,
    // so a session load must remap them to current bank indices too - else the
    // engine's sync + MCU consumers read stale indices until the user reopens
    // Audio Settings. release-ordered to match their setters in AudioSettingsView.
    session.syncSourceInputIdx   .store (midiIn .resolveIndex (session.syncSourceInputIdentifier.toStdString()), std::memory_order_release);
    session.syncOutputIdx        .store (midiOut.resolveIndex (session.syncOutputIdentifier     .toStdString()), std::memory_order_release);
    session.mcu.resolvedInputIdx .store (midiIn .resolveIndex (session.mcu.inputIdentifier      .toStdString()), std::memory_order_release);
    session.mcu.resolvedOutputIdx.store (midiOut.resolveIndex (session.mcu.outputIdentifier     .toStdString()), std::memory_order_release);

    // A session load may have replaced the tempo map - republish the audio
    // thread's snapshot so the MIDI scheduler + metronome see the loaded points.
    publishTempoMap();

    // NB: this function stays atomic-stores-only so it's safe to run without
    // detaching the audio callback. The actual output-port opening for sync +
    // MCU happens in openConfiguredMidiOutputs(), called right after this on
    // load (same place the per-track outputs open).
}

void AudioEngine::rebuildMidiBanks()
{
    // MIDI input must be detached and audio absent or gated. The constructor
    // runs before registration; refreshMidiInputs holds the process gate.
    const double sr = currentSampleRate.load (std::memory_order_relaxed);
    midiIn.rebuild (sr);
    midiOut.rebuild();

    // One drained-block buffer per input, reserved off the RT path so the
    // per-block drain + test-inject merge never allocate on the audio thread.
    // Sized to the collector ring: anything smaller turns a backlog that fits
    // the ring into an empty block under the drain's whole-block contract.
    perInputMidi.assign ((size_t) midiIn.getNumInputs(), dusk::MidiBuffer{});
    midiButtonEdges.assign (perInputMidi.size(), MidiButtonEdges{});
    controllerBanks.resize (perInputMidi.size());
    controllerPassthrough.reserveBytes (dusk::kMidiBlockBytes);
    pickupSnapshotKey = nullptr;
    for (auto& m : perInputMidi) m.reserveBytes (dusk::kMidiBlockBytes);

    // Re-resolve the session's sync + MCU wiring against the fresh banks so a
    // hot-plug doesn't strand an index at a stale slot (STAYS in the engine -
    // the banks don't know session identifiers). Empty / no match = -1. release
    // pairs with the audio-thread acquires and the AudioSettingsView setters.
    session.syncSourceInputIdx   .store (midiIn .resolveIndex (session.syncSourceInputIdentifier.toStdString()), std::memory_order_release);
    session.mcu.resolvedInputIdx .store (midiIn .resolveIndex (session.mcu.inputIdentifier      .toStdString()), std::memory_order_release);
    session.syncOutputIdx        .store (midiOut.resolveIndex (session.syncOutputIdentifier     .toStdString()), std::memory_order_release);
    session.mcu.resolvedOutputIdx.store (midiOut.resolveIndex (session.mcu.outputIdentifier     .toStdString()), std::memory_order_release);

    // Eager-open the sync + MCU output ports so the first clock byte / MCU tick
    // doesn't wait on a synchronous ALSA snd_seq_connect. Per-track outputs open
    // lazily via openConfiguredMidiOutputs.
    if (const int i = session.syncOutputIdx.load (std::memory_order_acquire); i >= 0)
        midiOut.ensureOpen (i);
    if (const int i = session.mcu.resolvedOutputIdx.load (std::memory_order_acquire); i >= 0)
        midiOut.ensureOpen (i);

    midiSyncReceiver.reset();
    midiTimeCodeReceiver.reset();
    midiClockEmitter.reset();
}

void AudioEngine::openConfiguredMidiOutputs()
{
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const int idx = session.track (t).midiOutputIndex.load (std::memory_order_relaxed);
        if (idx >= 0)
            midiOut.ensureOpen (idx);
    }

    // Sync clock + MCU feedback ports the loaded session resolved (see
    // reresolveTrackMidiFromSession). Opened here so clock / MCU feedback flow
    // without the user reopening Audio Settings, alongside the per-track opens.
    if (const int i = session.syncOutputIdx.load (std::memory_order_acquire); i >= 0)
        midiOut.ensureOpen (i);
    if (const int i = session.mcu.resolvedOutputIdx.load (std::memory_order_acquire); i >= 0)
        midiOut.ensureOpen (i);
}

void AudioEngine::detachAudioCallback()
{
    deviceManager.removeCallback (this);
    // The offline worker waits for this owner-thread handoff before touching
    // playback streams, even though it has already raised the render flag.
    if (std::this_thread::get_id() == ownerThread && ! isProcessingSuspended()
        && (pendingDeviceStopSample.load (std::memory_order_acquire) >= 0 || recordManager.isActive()))
        stop();
    if (audioRegistrationObserver) audioRegistrationObserver (isAudioCallbackRegistered());
}
void AudioEngine::reattachAudioCallback()
{
    deviceManager.addCallback (this);
    if (audioRegistrationObserver) audioRegistrationObserver (isAudioCallbackRegistered());
}

int AudioEngine::getBackendXRunCount() const noexcept
{
    // const_cast: getCurrentDevice is non-const (it repoints the adapter view).
    // Benign - getXRunCount is noexcept and returns a counter.
    if (auto* dev = const_cast<device::DeviceManager&> (deviceManager).getCurrentDevice())
        return std::max (0, dev->getXRunCount()
                                  - backendXrunBaseline.load (std::memory_order_relaxed));
    return 0;
}

int AudioEngine::getRealtimeDemotionCount() const noexcept
{
   #if defined(__linux__)
    const auto demotions = rt::realtimeDemotions();
    return std::max (0, demotions.count + demotions.unattributed
                            - realtimeDemotionBaseline.load (std::memory_order_relaxed));
   #else
    return 0;
   #endif
}

int AudioEngine::getStallCount() const noexcept
{
    return std::max (0, workerPool.joinStallCount() + stuckCallbacks.load (std::memory_order_relaxed)
                            - stallBaseline.load (std::memory_order_relaxed));
}

void AudioEngine::resetXRunCounts() noexcept
{
    xrunCount.store (0, std::memory_order_relaxed);
   #if defined(__linux__)
    const auto demotions = rt::realtimeDemotions();
    realtimeDemotionBaseline.store (demotions.count + demotions.unattributed, std::memory_order_relaxed);
   #endif
    stallBaseline.store (workerPool.joinStallCount() + stuckCallbacks.load (std::memory_order_relaxed),
                         std::memory_order_relaxed);
    int devCount = 0;
    if (auto* dev = deviceManager.getCurrentDevice())
        devCount = dev->getXRunCount();
    backendXrunBaseline.store (devCount, std::memory_order_relaxed);
}

#if DUSKSTUDIO_HAS_NATIVE_LV2
std::filesystem::path AudioEngine::lv2TrackStateDirectory (int track) const
{
    return lv2StateDirFor (lv2SessionRoot (session), session.lv2StateTagFor (track));
}
#endif

void AudioEngine::setStage (Stage s) noexcept
{
    const auto current = stage.load (std::memory_order_relaxed);
    if (current == s) return;

    // Recording/Mixing/Aux share live track-to-master flow - only UI
    // changes across those swaps. Mastering = wholly separate path
    // (stereo file -> MasteringChain -> output) so transport must be
    // force-stopped when crossing into or out of it.
    const bool crossesMastering = (current == Stage::Mastering)
                                 || (s == Stage::Mastering);
    if (crossesMastering)
    {
        stop();
        masteringPlayer.stop();
    }

    // Gates two different signal flows on the audio thread - release/acquire
    // so the stop sequencing above is visible before the path switches.
    stage.store (s, std::memory_order_release);
    if (crossesMastering)
        performPendingDspRestartIfIdle();
}

AudioEngine::~AudioEngine()
{
    finishPendingDeviceStop();
    // Before anything else: a hop posted by the poll thread can already be
    // sitting in the message queue, and joining that thread below will not
    // remove it. Clearing the flag makes it land on a no-op.
    midiHotplugAlive->store (false, std::memory_order_release);
    changeListenersAlive->store (false, std::memory_order_release);
    deviceCallbacksAlive->store (false, std::memory_order_release);
    playbackServiceAlive->store (false, std::memory_order_release);
    changeListeners.clear();
    midiHotplugTimer.stopTimer();
    diagTimer.stopTimer();
    if (transport.isRecording() || recordManager.isActive()) stop();
    deviceManager.removeChangeListener (this);
    deviceManager.removeCallback (this);
    midiIn.detachCallback();
    deviceManager.closeDevice();
    // A take committed while processing was held out is still waiting. Writing
    // here rather than when the writer member goes puts every file on disk
    // before the members that host plug-ins are torn down, and a plug-in
    // destructor has aborted at shutdown before.
    flushMidiRecoveryFiles();
    // After the callback is gone - nothing pushes to the out-queue, the
    // pump drains or drops what's left, then the output bank can destruct.
    midiOut.stopPump();
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleLoads.reset();
#endif
    sfzLibrary.reset();
}

void AudioEngine::updateAssetWorkPause() noexcept
{
    const std::lock_guard<std::mutex> lock (assetPauseMutex);
    const bool paused = recordManager.isActive()
        || offlineRenderActive.load (std::memory_order_acquire)
        || assetRenderHolds.load (std::memory_order_acquire) != 0;
    if (sfzLibrary) sfzLibrary->setHeavyWork (paused);
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (multisampleLoads) multisampleLoads->worker.setPaused (paused);
#endif
}

void AudioEngine::discardTransportRequests() noexcept
{
    session.pendingTransportAction.exchange ((int) PendingTransportAction::None, std::memory_order_acquire);
    session.pendingTransportPlayhead.exchange ((std::int64_t) -1, std::memory_order_relaxed);
}

void AudioEngine::releaseRender() noexcept
{
    // What came in since the last service was meant for the render's transport,
    // and would move the live one. It goes first: once the claim is gone, a
    // service on the message thread could act on it.
    discardTransportRequests();
    renderClaimed.store (false, std::memory_order_release);
}

void AudioEngine::setOfflineRenderActive (bool active) noexcept
{
    if (! active && offlineRenderActive.load (std::memory_order_acquire))
        discardTransportRequests();
    offlineRenderActive.store (active, std::memory_order_release);
    updateAssetWorkPause();
}

void AudioEngine::setAssetRenderActive (bool active) noexcept
{
    if (active) assetRenderHolds.fetch_add (1, std::memory_order_acq_rel);
    else assetRenderHolds.fetch_sub (1, std::memory_order_acq_rel);
    updateAssetWorkPause();
}

bool AudioEngine::changeSfzLibraryLocation (std::filesystem::path destination, bool moveExisting, std::string& error)
{
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    if (moveExisting && (! managedSfzInUse().empty() || hasPendingMultisampleLoads()))
    {
        error = "Unload managed SFZ instruments before moving their files, or choose the new folder for future downloads only.";
        return false;
    }
   #endif
    if (! sfzLibrary->changeLocation (std::move (destination), moveExisting))
    {
        error = "Wait for the current SFZ library operation to finish, or resume or cancel it before changing folders.";
        return false;
    }
    return true;
}

std::vector<sfz::ManagedSfzLocator> AudioEngine::managedSfzInUse() const
{
    std::vector<sfz::ManagedSfzLocator> result;
#if DUSKSTUDIO_HAS_MULTISAMPLE
    const auto installed = sfzLibrary->snapshot().installed;
#endif
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        if (session.track (t).nativeMultisampleLocator)
            result.push_back (*session.track (t).nativeMultisampleLocator);
#if DUSKSTUDIO_HAS_MULTISAMPLE
        if (multisampleLoads->deferred[(std::size_t) t]
            && multisampleLoads->deferred[(std::size_t) t]->locator)
            result.push_back (*multisampleLoads->deferred[(std::size_t) t]->locator);
        else if (const auto& pending = multisampleLoads->deferred[(std::size_t) t]; pending)
        {
            std::error_code error;
            for (const auto& pack : installed)
                for (const auto& instrument : pack.instruments)
                {
                    const auto file = pack.directory / std::filesystem::u8path (instrument.relativePath);
                    if (file.lexically_normal() == pending->path.lexically_normal()
                        || std::filesystem::equivalent (dusk::fs::nativeIOPath (file),
                                                       dusk::fs::nativeIOPath (pending->path), error))
                        result.push_back (pack.locatorFor (instrument));
                }
        }
#endif
    }
    return result;
}

#if DUSKSTUDIO_HAS_MULTISAMPLE
bool AudioEngine::requestNativeMultisampleLoad (
    int trackIndex, std::filesystem::path path, std::optional<sfz::ManagedSfzLocator> locator,
    std::function<void (bool, std::string)> onDone, int presetIndex,
    bool restoring, std::vector<std::uint8_t> state, std::function<void()> beforeCommit,
    bool preserveSavedState)
{
    if (std::this_thread::get_id() != ownerThread || ! sfzLibrary->canLoadInstrument (path, locator)) return false;
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks
        || (! restoring && session.track (trackIndex).frozen.load (std::memory_order_acquire))) return false;
    auto& loads = *multisampleLoads;
    MultisampleLoader::Request request;
    request.trackIndex = trackIndex;
    request.requestGeneration = ++loads.generations[(std::size_t) trackIndex];
    request.sessionGeneration = loads.sessionGeneration;
    request.slotGeneration = getStrip (trackIndex).getNativeMultisampleSlot().generation();
    request.sampleRate = getCurrentSampleRate();
    request.maxBlock = getCurrentBlockSize();
    if (request.maxBlock <= 0) request.sampleRate = 0.0;
    request.path = std::move (path);
    request.locator = std::move (locator);
    request.state = std::move (state);
    request.presetIndex = presetIndex;
    request.restoring = restoring;
    request.preserveSavedState = preserveSavedState;
    if (onDone)
    {
        const auto active = std::make_shared<std::atomic<bool>> (true);
        request.onDone = [active, completion = std::move (onDone)] (bool success, std::string error)
        {
            if (! active->exchange (false, std::memory_order_acq_rel)) return;
            if (! success && error == "Soundfont load cancelled") return;
            completion (success, std::move (error));
        };
    }
    request.beforeCommit = std::move (beforeCommit);
    loads.pending[(std::size_t) trackIndex] = true;
    loads.deferred[(std::size_t) trackIndex] = request;
    if (request.sampleRate > 0.0 && request.maxBlock > 0)
        loads.worker.submit (std::move (request));
    schedulePlaybackService();
    return true;
}

bool AudioEngine::replaceNativeMultisample (int trackIndex, std::filesystem::path path, int presetIndex,
                                             std::function<void (bool, std::string)> onDone)
{
    if (std::this_thread::get_id() != ownerThread || trackIndex < 0 || trackIndex >= Session::kNumTracks
        || hasPendingMultisampleLoad (trackIndex)) return false;
    auto& slot = getStrip (trackIndex).getNativeMultisampleSlot();
    if (! slot.isLoaded()) return false;
    std::vector<std::uint8_t> state;
    slot.saveState (state);
    auto locator = path.u8string() == slot.getLoadedSoundfontPath()
        ? session.track (trackIndex).nativeMultisampleLocator : std::nullopt;
    return requestNativeMultisampleLoad (trackIndex, std::move (path), std::move (locator),
                                        std::move (onDone), presetIndex, false, std::move (state));
}

bool AudioEngine::requestManagedSfzRelink (int trackIndex, sfz::ManagedSfzLocator replacement,
    std::function<void (bool, std::string)> onDone, std::function<void()> beforeCommit)
{
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks) return false;
    const auto& track = session.track (trackIndex);
    const auto& original = track.nativeMultisampleLocator;
    auto& slot = getStrip (trackIndex).getNativeMultisampleSlot();
    if (! original || original->sourceId != replacement.sourceId || original->packId != replacement.packId
        || track.frozen.load (std::memory_order_acquire)
        || (slot.getInstance() && slot.getInstance()->hasLoadedRuntime())) return false;
    auto saved = decodeStoredStateBase64 (track.nativeMultisampleStateBase64);
    if (saved.unreadable) return false;
    if (saved.bytes.empty()) slot.saveState (saved.bytes);
    return requestNativeMultisampleLoad (trackIndex, {}, std::move (replacement), std::move (onDone), -1,
                                        false, std::move (saved.bytes), std::move (beforeCommit), true);
}

void AudioEngine::cancelNativeMultisampleLoad (int trackIndex)
{
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks) return;
    auto& loads = *multisampleLoads;
    const auto index = static_cast<std::size_t> (trackIndex);
    ++loads.generations[index];
    if (loads.deferred[index] && loads.deferred[index]->onDone)
        loads.deferred[index]->onDone (false, "Soundfont load cancelled");
    loads.pending[index] = false;
    loads.deferred[index].reset();
    if (auto* instance = getStrip (trackIndex).getNativeMultisampleSlot().getInstance())
        instance->cancelPendingLoads();
    schedulePlaybackService();
}

bool AudioEngine::hasPendingMultisampleLoads() const
{
    return multisampleLoads->worker.hasPendingWork()
        || std::any_of (multisampleLoads->pending.begin(), multisampleLoads->pending.end(),
                        [] (bool pending) { return pending; });
}

bool AudioEngine::hasPendingMultisampleLoad (int trackIndex) const
{
    return trackIndex >= 0 && trackIndex < Session::kNumTracks
        && multisampleLoads->pending[static_cast<std::size_t> (trackIndex)];
}

std::string AudioEngine::pendingMultisampleName (int trackIndex) const
{
    if (! hasPendingMultisampleLoad (trackIndex)) return {};
    const auto& request = multisampleLoads->deferred[static_cast<std::size_t> (trackIndex)];
    if (! request) return {};
    if (! request->path.empty()) return request->path.stem().u8string();
    return request->locator ? std::filesystem::u8path (request->locator->relativePath).stem().u8string() : std::string {};
}

// Deferred loads are submitted only once a device gives them a rate and block
// size, so with none open they cannot finish however long a render waits.
bool AudioEngine::multisampleLoadsAwaitDevice() const
{
    return hasPendingMultisampleLoads() && (getCurrentSampleRate() <= 0.0 || getCurrentBlockSize() <= 0);
}

void AudioEngine::serviceMultisampleLoads()
{
    if (recordManager.isActive() || offlineRenderActive.load (std::memory_order_acquire)
        || assetRenderHolds.load (std::memory_order_acquire) != 0) return;
    auto& loads = *multisampleLoads;
    const double sr = getCurrentSampleRate();
    const int blockSize = getCurrentBlockSize();
    for (auto& deferred : loads.deferred)
        if (deferred && deferred->sampleRate <= 0.0 && sr > 0.0 && blockSize > 0)
        {
            deferred->sampleRate = sr;
            deferred->maxBlock = blockSize;
            loads.worker.submit (*deferred);
        }
    for (auto& result : loads.worker.takeCompleted())
    {
        auto& request = result.request;
        const auto index = (std::size_t) request.trackIndex;
        auto& strip = getStrip (request.trackIndex);
        const auto superseded = [&]
        {
            const bool current = request.sessionGeneration == loads.sessionGeneration
                && request.requestGeneration == loads.generations[index];
            if (current && request.slotGeneration == strip.getNativeMultisampleSlot().generation()
                && (request.restoring || ! session.track (request.trackIndex).frozen.load (std::memory_order_acquire)))
                return false;
            if (current) { loads.pending[index] = false; loads.deferred[index].reset(); }
            if (request.onDone) request.onDone (false, "Soundfont load was superseded");
            return true;
        };
        if (superseded()) continue;
        if (sr > 0.0 && blockSize > 0
            && (std::abs (request.sampleRate - sr) > 0.0 || request.maxBlock != blockSize))
        {
            request.sampleRate = sr;
            request.maxBlock = blockSize;
            loads.deferred[index] = request;
            loads.worker.submit (std::move (request));
            continue;
        }
        if (sr <= 0.0 || blockSize <= 0)
        {
            request.sampleRate = 0.0;
            loads.deferred[index] = std::move (request);
            continue;
        }
        bool loaded = result.primed && ! result.primed.stateRestoreFailed;
        if (loaded)
        {
            if (request.beforeCommit) request.beforeCommit();
            if (superseded()) continue;
            strip.getNativeMultisampleSlot().prepareReplacement();
            suspendProcessing();
            loaded = strip.commitNativeMultisample (result.primed);
            if (loaded && ! request.restoring)
                strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
            resumeProcessing();
        }
        loads.pending[index] = false;
        loads.deferred[index].reset();
        auto& track = session.track (request.trackIndex);
        if (loaded)
        {
            if (! request.restoring || ! request.locator)
                track.nativeMultisamplePath = request.path.u8string();
            track.nativeMultisampleLocator = request.locator;
            if (! request.restoring && ! request.preserveSavedState) track.nativeMultisampleStateBase64.clear();
            track.nativeClapPath.clear(); track.nativeClapPluginId.clear(); track.nativeClapStateBase64.clear();
            track.nativeLv2Path.clear(); track.nativeLv2PluginId.clear(); track.nativeLv2StateBase64.clear();
            track.nativeVst3Path.clear(); track.nativeVst3PluginId.clear(); track.nativeVst3StateBase64.clear();
            track.nativeAuIdentifier.clear(); track.nativeAuStateBase64.clear();
            track.pluginDescriptor.reset(); track.pluginLegacyDescriptionXml.clear(); track.pluginStateBase64.clear();
            track.builtinUnitId.clear(); track.builtinStateBase64.clear();
            auto& portable = loads.portableRestores[(std::size_t) pluginNormalizationTrackOwner (request.trackIndex)];
            portable.reset();
            std::vector<std::uint8_t> restoredState;
            auto& committedSlot = strip.getNativeMultisampleSlot();
            if (request.restoring && request.locator && committedSlot.saveState (restoredState))
                portable = MultisampleLoadState::PortableRestore { committedSlot.generation(), *request.locator,
                    committedSlot.getLoadedSoundfontPath(), std::move (restoredState),
                    track.nativeMultisamplePath, track.nativeMultisampleStateBase64 };
            auto* instance = strip.getNativeMultisampleSlot().getInstance();
            const auto alive = playbackServiceAlive;
            instance->setReplacementLoader ([this, alive, instance] (std::filesystem::path path, int preset,
                                                               std::function<void (bool, std::string)> done)
            {
                if (! alive->load (std::memory_order_acquire)) return;
                int t = -1;
                for (int candidate = 0; candidate < Session::kNumTracks; ++candidate)
                    if (getStrip (candidate).getNativeMultisampleSlot().getInstance() == instance)
                    { t = candidate; break; }
                if (t < 0) { done (false, "The soundfont is no longer attached to a track"); return; }
                if (! replaceNativeMultisample (t, std::move (path), preset, done))
                    done (false, "The track cannot load a soundfont now");
            });
            recomputePdc();
            broadcastChange();
        }
        else if (request.restoring)
        {
            strip.markNativeMultisampleRestoreFailed();
            PluginLoadFailure failure { dusk::text::format ("Track %d", request.trackIndex + 1),
                request.path.stem().u8string(), "multisample", result.error };
            lastPluginLoadFailures.push_back (failure);
            loads.restoreFailures.push_back ({ index, request.requestGeneration, request.slotGeneration, std::move (failure) });
            broadcastChange();
        }
        if (request.onDone) request.onDone (loaded, result.error);
    }
    if (! loads.restoreFailures.empty()
        && std::none_of (loads.deferred.begin(), loads.deferred.end(),
                        [] (const auto& request) { return request && request->restoring; }))
    {
        auto completed = std::exchange (loads.restoreFailures, {});
        std::vector<PluginLoadFailure> failures;
        for (auto& entry : completed)
            if (entry.requestGeneration == loads.generations[entry.trackIndex]
                && entry.slotGeneration == getStrip (static_cast<int> (entry.trackIndex)).getNativeMultisampleSlot().generation())
                failures.push_back (std::move (entry.failure));
        if (! failures.empty() && onPluginRestoreAlert_) onPluginRestoreAlert_ (std::move (failures));
    }
}
#endif

void AudioEngine::drainCallbackDiagnostics()
{
   #if defined(__linux__)
    // PipeWire's module-rt sets the soft RLIMIT_RTTIME back to the hard one
    // each time it takes realtime for a data thread, which leaves a stalled
    // realtime thread a kill with no warning until the guard is put back.
    rt::guardRealtimeCpuTime();
    const auto demotions = rt::realtimeDemotions();
    if (demotions.count != lastReportedRealtimeDemotions)
    {
        std::fprintf (stderr, "[Dusk Studio/AudioEngine] realtime thread %lld computed past the "
                              "RLIMIT_RTTIME warning without blocking and now runs at normal "
                              "priority (%d moved so far): a plug-in stalled in its block\n",
                      (long long) demotions.lastThreadId, demotions.count);
        lastReportedRealtimeDemotions = demotions.count;
    }
    if (demotions.unattributed != lastReportedUnattributedOverruns)
    {
        std::fprintf (stderr, "[Dusk Studio/AudioEngine] the RLIMIT_RTTIME warning reached a thread "
                              "that was not realtime, so nothing was moved (%d so far)\n",
                      demotions.unattributed);
        lastReportedUnattributedOverruns = demotions.unattributed;
    }
    restoreRealtimeLanes();
   #endif

    const auto gated = earlyOutBlocks.load (std::memory_order_relaxed);
    if (gated != lastReportedGated)
    {
        std::fprintf (stderr, "[Dusk Studio/AudioEngine] callback GATED (processingSuspended=true) - "
                              "%lld silent block(s) since last report; if persistent, the gate is stuck\n",
                      (long long) (gated - lastReportedGated));
        lastReportedGated = gated;
    }

    const auto silent = silentBlocks.load (std::memory_order_relaxed);
    if (silent != lastReportedSilent)
    {
        const auto dims = silentDims.load (std::memory_order_relaxed);
        std::fprintf (stderr, "[Dusk Studio/AudioEngine] callback SILENT: engine buffers sized %d but device "
                              "delivered %d samples - re-prepare missed the block size (%lld block(s))\n",
                      (int) (dims >> 32),
                      (int) (dims & 0xffffffffu),
                      (long long) (silent - lastReportedSilent));
        lastReportedSilent = silent;
    }

    const int stalls = workerPool.joinStallCount();
    if (stalls != lastReportedLaneStalls)
    {
        std::fprintf (stderr, "[Dusk Studio/AudioEngine] DSP lane STALLED - a block waited over 2 s for a "
                              "Multicore DSP lane %d time(s) since last report; a plug-in on that lane's "
                              "strips is likely hung in its processing\n",
                      stalls - lastReportedLaneStalls);
        lastReportedLaneStalls = stalls;
    }

    // A block that has not returned: the same callback in flight at every
    // tick since the watch began. One waiting on a lane in the pool's join is
    // the lane stall above, so it is left to that count.
    const auto now = std::chrono::steady_clock::now();
    const auto entered = callbacksEntered.load (std::memory_order_relaxed);
    if (callbacksInFlight.load (std::memory_order_seq_cst) == 0 || entered != stuckWatch.entered)
    {
        stuckWatch.entered = entered;
        stuckWatch.since = now;
        stuckWatch.counted = false;
    }
    else if (! stuckWatch.counted && ! workerPool.isJoinBlocked()
             && now - stuckWatch.since >= std::chrono::milliseconds (stuckWatch.limitMs))
    {
        stuckWatch.counted = true;
        stuckCallbacks.fetch_add (1, std::memory_order_relaxed);
        std::fprintf (stderr, "[Dusk Studio/AudioEngine] callback STUCK - the audio callback has not returned "
                              "for %lld s; a plug-in in a block the audio thread runs alone is likely hung "
                              "in its processing\n",
                      (long long) std::chrono::duration_cast<std::chrono::seconds> (now - stuckWatch.since).count());
    }
}

#if defined(__linux__)
void AudioEngine::restoreRealtimeLanes()
{
    // The lanes go back on realtime parked behind the gate, which is safe for
    // a thread only while it is blocked (RealtimeKit.h). The gate silences a
    // few blocks, so it waits for the transport to stop: a take, playback or a
    // render loses nothing to it. One try per new move off realtime, so a
    // lane that cannot be put back costs no gap a second. The device's own
    // thread is not put back: it is the backend's, PipeWire's data thread for
    // one, and nothing here can hold it blocked, so it waits for the device to
    // be opened again, which gives it a new thread.
    const int demoted = rt::realtimeDemotions().count;
    if (demoted == realtimeRestoreTriedAt) return;
    if (! workerPool.anyLaneLostRealtime())
    {
        realtimeRestoreTriedAt = demoted;
        return;
    }
    const auto busy = [this]
    {
        return ! transport.isStopped() || recordManager.isActive() || masteringPlayer.isPlaying()
            || offlineRenderActive.load (std::memory_order_acquire) || isProcessingSuspended();
    };
    if (busy()) return;

    // Connecting to RTKit waits on the system bus for as long as the bus
    // takes, so it is done with the audio still running, and a render the
    // bounce worker started meanwhile is looked for again.
    rt::RealtimeRestorer restorer;
    if (busy()) return;

    // A block still stuck in a plug-in would hold the gate shut; it is left
    // for the next tick.
    processingSuspended.store (true, std::memory_order_seq_cst);
    constexpr int kDrainWaitMs = 50;
    for (int waited = 0; callbacksInFlight.load (std::memory_order_seq_cst) > 0; ++waited)
    {
        if (waited == kDrainWaitMs)
        {
            resumeProcessing();
            return;
        }
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
    }
    const int restored = workerPool.restoreRealtime (restorer);
    resumeProcessing();
    realtimeRestoreTriedAt = demoted;
    std::fprintf (stderr, "[Dusk Studio/AudioEngine] %d DSP lane(s) back at realtime priority\n", restored);
}
#endif

void AudioEngine::setTakeAudition (int trackIndex, TakeId takeId)
{
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks
        || findTake (session.track (trackIndex), takeId) == nullptr)
    {
        clearTakeAudition();
        return;
    }
    TrackSlotMask tracks {};
    if (const int was = session.takeAudition.trackIdx; was >= 0 && was < Session::kNumTracks)
        tracks[(size_t) was] = true;
    tracks[(size_t) trackIndex] = true;
    session.takeAudition = { trackIndex, takeId };
    refreshPlayback (tracks);
}

void AudioEngine::clearTakeAudition()
{
    TrackSlotMask tracks {};
    if (const int was = session.takeAudition.trackIdx; was >= 0 && was < Session::kNumTracks)
        tracks[(size_t) was] = true;
    session.takeAudition = {};
    refreshPlayback (tracks);
}

void AudioEngine::refreshPlayback (const TrackSlotMask& tracks)
{
    // A render's worker owns the streams from its first preparePlayback to its
    // last stopPlayback, and Play builds them afresh after it.
    if (offlineRenderActive.load (std::memory_order_acquire))
        return;
    if (transport.isStopped())
    {
        playbackEngine.preparePlayback (PlaybackEngine::Audition::Honour);
        return;
    }
    bool rebuilt = false;
    for (int t = 0; t < Session::kNumTracks; ++t)
        if (tracks[(size_t) t])
        {
            playbackEngine.refreshTrackPlayback (t, PlaybackEngine::Audition::Honour);
            rebuilt = true;
        }
    playbackEngine.refreshLiveRegionParams();
    if (rebuilt)
        schedulePlaybackService();
}

// Posted rather than run here: an edit of several actions refreshes once per
// action, and only the last rebuild of the track may reach the audio thread.
void AudioEngine::schedulePlaybackService()
{
    playbackIdleTicks = 0;
    if (! playbackServiceTimer.isTimerRunning())
        playbackServiceTimer.startTimer (10);
    if (std::exchange (playbackServicePosted, true)) return;
    auto alive = playbackServiceAlive;
    const bool queued = dusk::callAsync ([this, alive]
    {
        if (! alive->load (std::memory_order_acquire)) return;
        playbackServicePosted = false;
        servicePlayback();
    });
    if (! queued) playbackServicePosted = false;
}

void AudioEngine::servicePlayback()
{
    finishPendingDeviceStop();
    // Leaves the streams to a render's worker. The worker raises the flag before
    // the hop to this thread that starts its render and lowers it after its last
    // stopPlayback, so a pass that finds it lowered runs wholly before the
    // worker's first touch of the streams or after its last.
    if (offlineRenderActive.load (std::memory_order_acquire))
        return;
    performPendingDspRestartIfIdle();
    serviceMidiRecording();
#if DUSKSTUDIO_HAS_MULTISAMPLE
    serviceMultisampleLoads();
#endif
    playbackEngine.service();
    // A swap the audio thread has taken is still fading for a few milliseconds
    // before it hands the old streams back, so the timer outlasts the last work.
    bool workPending = ! transport.isStopped() || recordManager.isActive() || playbackEngine.hasPendingWork()
                    || deviceManager.getMovedDeviceClock().isSet();
#if DUSKSTUDIO_HAS_MULTISAMPLE
    workPending = workPending || hasPendingMultisampleLoads();
#endif
    if (workPending)
        playbackIdleTicks = 0;
    else if (++playbackIdleTicks >= 50)
        playbackServiceTimer.stopTimer();
}

void AudioEngine::serviceMidiRecording()
{
    finishPendingDeviceStop();
    recordManager.serviceMidiCapture();
    if (! recordManager.isMidiMergeCapture()) return;
    const double sr = getTimelineSampleRate();
    const float bpm = session.tempoBpm.load (std::memory_order_relaxed);
    if (sr <= 0.0 || bpm <= 0.0f) return;
    for (auto& group : recordManager.takeMidiPassGroups())
    {
        std::uint32_t changedMask = 0;
        for (const auto& captured : group.tracks)
            if (! captured.pass.notes.empty() || ! captured.pass.ccs.empty())
                changedMask |= std::uint32_t { 1 } << captured.trackIndex;
        if (changedMask == 0) continue;
        if (onBeforeRecordCommit) onBeforeRecordCommit (changedMask);
        std::vector<MidiMergePassAction::TrackDiff> diffs;
        std::vector<std::pair<int, int>> committed;
        std::vector<RecordManager::RecordedMidiPass> played;
        for (const auto& captured : group.tracks)
        {
            if (captured.pass.notes.empty() && captured.pass.ccs.empty()) continue;
            auto& track = session.track (captured.trackIndex);
            auto before = track.midiRegions.current();
            auto after = before;
            const auto passEnd = group.timelineStart + captured.pass.lengthInSamples;
            int targetIndex = midischedule::findMergeTarget (after, group.timelineStart, passEnd,
                                                            &session.tempoMap, sr, bpm);
            if (targetIndex < 0)
            {
                targetIndex = (int) after.size();
                MidiRegion fresh;
                fresh.timelineStart = group.timelineStart;
                fresh.recordedAtBPM = bpm;
                after.push_back (std::move (fresh));
            }
            auto& target = after[(std::size_t) targetIndex];
            auto pass = group.regionOf (captured);
            const midischedule::RegionClock clock (session.tempoMap.empty() ? nullptr : &session.tempoMap,
                                                   sr, bpm, target.timelineStart);
            const auto merged = mergeMidiPassAt (target, pass, group.timelineStart, clock);
            if (! merged.changed) continue;
            diffs.push_back ({ captured.trackIndex, std::move (before), std::move (after),
                              { group.gestureId, group.passOrdinal } });
            committed.emplace_back (captured.trackIndex, targetIndex);
            played.push_back ({ captured.trackIndex, std::move (pass), captured.journalId, group.passOrdinal });
        }
        if (diffs.empty()) continue;
        undoManager.beginNewTransaction ("MIDI Merge pass");
        if (undoManager.perform (new MidiMergePassAction (session, *this, std::move (diffs))))
        {
            for (const auto& target : committed)
                if (onMidiPassCommitted) onMidiPassCommitted (target.first, target.second);
            const auto committedAt = std::chrono::system_clock::now();
            for (auto& recorded : played)
                pendingMidiTakeFiles.push_back ({ std::move (recorded), committedAt });
        }
        undoManager.beginNewTransaction();
    }
    queuePendingMidiTakeFiles();
}

void AudioEngine::queuePendingMidiTakeFiles()
{
    if (! isProcessingSuspended()) queuePendingMidiTakeFilesNow();
}

void AudioEngine::queuePendingMidiTakeFilesNow()
{
    if (pendingMidiTakeFiles.empty()) return;
    const auto sessionDir = recoveryFolderForMidi ? recoveryFolderForMidi()
        : std::filesystem::u8path (session.getSessionDirectory().getFullPathName().toStdString());
    const double sampleRate = getTimelineSampleRate();
    for (const auto& pending : std::exchange (pendingMidiTakeFiles, {}))
        if (auto file = midirecovery::pendingTakeFile (sessionDir, pending.committed, session, sampleRate,
                                                       pending.recorded.trackIndex, pending.recorded.pass))
        {
            if (pending.recorded.journalId == 0
                || ! midiRecoveryJournal.commit (*file, pending.recorded.journalId, pending.recorded.passOrdinal))
                midiRecoveryWriter.queue (std::move (*file));
        }
}

void AudioEngine::queueMidiTrackFiles()
{
    queuePendingMidiTakeFiles();
    const auto sessionDir = recoveryFolderForMidi ? recoveryFolderForMidi()
        : std::filesystem::u8path (session.getSessionDirectory().getFullPathName().toStdString());
    for (auto& file : midirecovery::pendingTrackFiles (sessionDir, std::chrono::system_clock::now(), session,
                                                       getTimelineSampleRate()))
        midiRecoveryWriter.queue (std::move (file));
}

bool AudioEngine::flushMidiRecoveryFiles (const std::filesystem::path& copiedFolder,
                                           const std::filesystem::path& copiedJournalFolder)
{
    queuePendingMidiTakeFilesNow();
    midiRecoveryWriter.flush();
    const bool ready = midiRecoveryJournal.flush (copiedFolder);
    if (! copiedJournalFolder.empty() && copiedJournalFolder != copiedFolder)
        return midiRecoveryJournal.flush (copiedJournalFolder) && ready;
    return ready;
}

void AudioEngine::setMidiRecoveryFailureSink (MidiRecoveryFailureSink sink)
{
    const std::lock_guard<std::mutex> lock (midiRecoveryFailureLock);
    midiRecoveryFailureSink = std::move (sink);
}

void AudioEngine::reportMidiRecoveryWrite (const midirecovery::PendingFile& file,
                                           const midirecovery::WriteResult& result)
{
    const char* const what = file.folder == midirecovery::Folder::Takes ? "take" : "track";
    for (const auto& failure : result.failures)
        std::fprintf (stderr, "[Dusk Studio/AudioEngine] track %d: a MIDI %s file was not written (\"%s\": %s).\n",
                      file.trackNumber, what, failure.path.u8string().c_str(), failure.error.message().c_str());
    const auto* missing = midirecovery::missingFileFailure (file, result);
    if (missing == nullptr) return;
    MidiRecoveryFailureSink sink;
    {
        const std::lock_guard<std::mutex> lock (midiRecoveryFailureLock);
        sink = midiRecoveryFailureSink;
    }
    if (! sink) return;
    dusk::callAsync ([sink = std::move (sink), track = file.trackNumber, path = missing->path, error = missing->error]
                     { sink (track, path, error); });
}

void AudioEngine::play (PlaybackEngine::Audition audition)
{
    finishPendingDeviceStop();
    if (transport.isPlaying() || transport.isRecording()) return;
    performPendingDspRestartIfIdle();

    // The audio callback already wraps playhead >= loopEnd back, but
    // has no symmetric guard for before-loop - linear playback would
    // audibly run through the pre-loop area. Snap at Play-press so
    // "loop engaged" actually means "play inside the loop".
    if (transport.isLoopEnabled())
    {
        const auto lStart = transport.getLoopStart();
        const auto lEnd   = transport.getLoopEnd();
        if (lEnd > lStart)
        {
            const auto ph = transport.getPlayhead();
            if (ph < lStart || ph >= lEnd)
                transport.setPlayhead (lStart);
        }
    }

    const auto rollStart = transport.getPlayhead();
    transport.setPlayhead (rollStart);
    transport.setRollStart (rollStart);
    settleStripSettings();
    playbackEngine.preparePlayback (audition);
    transport.setState (Transport::State::Playing);
    schedulePlaybackService();
}

void AudioEngine::stop()
{
    const auto deviceStopSample = std::this_thread::get_id() == ownerThread
        ? pendingDeviceStopSample.exchange (-1, std::memory_order_acq_rel) : std::int64_t { -1 };
    if (transport.isStopped() && ! recordManager.isActive() && deviceStopSample < 0)
    {
        updateAssetWorkPause();
        performPendingDspRestartIfIdle();
        return;
    }

    suspendProcessing();
    {
        struct ResumeGuard
        {
            AudioEngine& engine;
            ~ResumeGuard() { engine.resumeProcessing(); }
        } resumeGuard { *this };

        const auto endSample = deviceStopSample >= 0 ? deviceStopSample : transport.getCommittedPlayhead();
        transport.setPlayhead (endSample);
        const bool wasRecording = transport.isRecording() || recordManager.isActive();
        transport.setState (Transport::State::Stopped);

        if (wasRecording)
        {
            if (onBeforeRecordCommit)
                onBeforeRecordCommit (recordManager.getActiveCaptureTrackMask());
            recordManager.stopRecording (endSample);
            const auto committedAt = std::chrono::system_clock::now();
            for (auto& recorded : recordManager.takeRecordedMidiPasses())
                pendingMidiTakeFiles.push_back ({ std::move (recorded), committedAt });
            updateAssetWorkPause();
            serviceMidiRecording();
            activeRecordStart.store (std::numeric_limits<std::int64_t>::min(),
                                      std::memory_order_relaxed);
            activeLoopRecordPassOrdinal.store (0, std::memory_order_relaxed);
            lastBlockWasLoopRecording = false;

            const auto& diff = recordManager.getLastCommitDiff();
            if (! diff.empty())
            {
                std::vector<RecordCommitAction::TrackDiff> wrapped;
                wrapped.reserve (diff.size());
                for (const auto& d : diff)
                    wrapped.push_back ({ d.trackIndex,
                                          d.audioBefore, d.audioAfter,
                                          d.midiBefore,  d.midiAfter,
                                          d.takesBefore, d.takesAfter });
                undoManager.beginNewTransaction ("Record");
                undoManager.perform (new RecordCommitAction (
                    session, *this, std::move (wrapped)));
                recordManager.clearLastCommitDiff();
            }
        }

        playbackEngine.stopPlayback();
        settleStripSettings();
    }

    queuePendingMidiTakeFiles();
    performPendingDspRestartIfIdle();
}

void AudioEngine::settleStripSettings (bool takeStarting)
{
    if (std::this_thread::get_id() != ownerThread) return;
    const bool rendering = offlineRenderActive.load (std::memory_order_acquire)
                        || assetRenderHolds.load (std::memory_order_acquire) != 0;
    const bool canPrint = ! rendering && (takeStarting || getStage() == Stage::Recording);
    // A stopped transport, a render and Record build the streams afresh before
    // anything plays.
    const bool playing = ! rendering && ! takeStarting && ! transport.isStopped();
    const auto capturing = recordManager.getActiveCaptureTrackMask();
    const auto printing  = recordManager.getActivePrintCaptureTrackMask();

    TrackSlotMask rerouted {};
    bool anyRerouted = false, compressorStarts = false;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& track = session.track (t);
        const auto bit = std::uint32_t { 1 } << t;
        const bool captured = (capturing & bit) != 0;
        const bool prints = captured ? (printing & bit) != 0 : canPrint && track.armedToPrint();

        // Which sets a track has waits for the take in progress on it.
        bool changed = ! captured && track.sortSettings();
        bool reroute = changed;
        if (prints)
        {
            reroute = ! std::exchange (track.takesAroundStrip, true) || reroute;
            if (! playing || ! (reroute || playbackEngine.feedsChain (t)))
                changed = track.putSettingsOnStrip (true) || changed;
        }
        else
        {
            changed = track.putSettingsOnStrip (false) || changed;
            reroute = std::exchange (track.takesAroundStrip, false) || changed;
        }
        rerouted[(size_t) t] = reroute;
        anyRerouted = anyRerouted || reroute;
        if (takeStarting && changed)
        {
            strips[(size_t) t]->restartChain();
            compressorStarts = compressorStarts || track.strip.compEnabled.load (std::memory_order_relaxed);
        }
    }
    if (compressorStarts && ! stripCompStage.block().settledOn())
        stripCompStage.snap (true);
    if (playing && anyRerouted)
        refreshPlayback (rerouted);
}

void AudioEngine::pressStop()
{
    const bool stoppedSomething = ! transport.isStopped() || recordManager.isActive();
    stop();
    const auto target = playheadAfterStop (
        stoppedSomething,
        static_cast<StopBehavior> (session.stopBehavior.load (std::memory_order_relaxed)),
        transport.getRollStart(),
        session.lastClickedTimelineSample.load (std::memory_order_relaxed));
    if (target.has_value())
        transport.setPlayhead (*target);
}

AudioEngine::TransportService AudioEngine::serviceTransportRequests()
{
    TransportService done;
    const bool offline = offlineRenderActive.load (std::memory_order_acquire);
    if (offline || isRenderClaimed())
    {
        discardTransportRequests();
        // A realtime bounce plays the live engine, which still settles its strips.
        if (! offline) settleStripSettings();
        return done;
    }

    // Auto-punch post-roll: stop once the playhead passes punch-out plus the
    // post-roll. A post-roll of 0 keeps rolling, and so does loop recording.
    if (transport.isRecording() && transport.isPunchEnabled() && ! isLoopRecordingActive())
    {
        const auto pIn  = transport.getPunchIn();
        const auto pOut = transport.getPunchOut();
        const float postRoll = session.postRollEnabled.load (std::memory_order_relaxed)
                                 ? session.postRollSeconds.load (std::memory_order_relaxed)
                                 : 0.0f;
        const double sr = getCurrentSampleRate();
        if (pOut > pIn && postRoll > 0.0f && sr > 0.0
            && transport.getCommittedPlayhead() >= pOut + (std::int64_t) ((double) postRoll * sr))
        {
            pressStop();
            done.stopped = true;
        }
    }

    // Acquire the action before reading its published playhead, then locate
    // before dispatch so a chase's locate-and-play lands first.
    const auto pending = (PendingTransportAction) session.pendingTransportAction.exchange (
        (int) PendingTransportAction::None, std::memory_order_acquire);
    if (const auto target = session.pendingTransportPlayhead.exchange (
            (std::int64_t) -1, std::memory_order_relaxed); target >= 0)
        transport.locate (target);

    switch (pending)
    {
        case PendingTransportAction::Play:   play(); break;
        case PendingTransportAction::Stop:   pressStop(); done.stopped = true; break;
        // The master decides where the song is, so a chase stop leaves the
        // playhead where the master stopped it.
        case PendingTransportAction::SyncStop: stop(); done.stopped = true; break;
        case PendingTransportAction::Record: record(); done.recordRequested = true; break;
        case PendingTransportAction::Toggle:
            if (transport.isStopped()) play();
            else                       { pressStop(); done.stopped = true; }
            break;
        case PendingTransportAction::LoopToggle:
            transport.setLoopEnabled (! transport.isLoopEnabled());
            session.savedLoopEnabled = transport.isLoopEnabled();
            break;
        case PendingTransportAction::None:   break;
    }
    settleStripSettings();
    return done;
}

void AudioEngine::restartDspWhenIdle()
{
    dspRestartPending_ = true;
    performPendingDspRestartIfIdle();
}

void AudioEngine::performPendingDspRestartIfIdle()
{
    if (std::this_thread::get_id() != ownerThread
        || deviceLifecycleDepth.load (std::memory_order_acquire) != 0
        || isProcessingSuspended() || offlineRenderActive.load (std::memory_order_acquire)
        || ! isAudioCallbackRegistered()) return;
    followMovedDeviceClock();
    if (! transport.isStopped() || ! dspRestartPending_) return;
    dspRestartPending_ = false;
    performDspRestart();
}

namespace
{
// What the rate-change sink receives for a device that moved from `from` to
// `to` Hz under a session made at `sessionRate` (0: not known yet).
std::string deviceRateChangedMessage (double from, double to, double sessionRate)
{
    const auto hz = [] (double rate) { return std::to_string (std::llround (rate)) + " Hz"; };
    std::string message = "Another application or a system audio setting changed the audio device's "
                          "sample rate from " + hz (from) + " to " + hz (to) + ", so Dusk Studio now "
                          "runs at " + hz (to) + ". A change of rate stops the transport; a take in "
                          "progress is kept up to where it stopped.";
    if (sessionRate > 0.0 && std::abs (sessionRate - to) > 0.5)
        message += " This session's audio was made at " + hz (sessionRate) + ": recorded tracks play at "
                   "the wrong speed and pitch until the device runs at " + hz (sessionRate) + " again.";
    return message;
}
} // namespace

void AudioEngine::followMovedDeviceClock()
{
    const auto moved = deviceManager.getMovedDeviceClock();
    if (! moved.isSet()) return;
    if (std::this_thread::get_id() != ownerThread
        || deviceLifecycleDepth.load (std::memory_order_acquire) != 0
        || isProcessingSuspended() || offlineRenderActive.load (std::memory_order_acquire)
        || ! isAudioCallbackRegistered()) return;

    // A take that runs across a change of rate is wrong, so that one cannot
    // wait. Restarting the stream stops the transport through
    // audioDeviceStopped, which commits a take in progress.
    const double before = currentSampleRate.load (std::memory_order_relaxed);
    const bool rateMoved = before > 0.0 && std::abs (moved.sampleRate - before) > 0.5;
    // A new block size alone waits for whatever is playing or recording, the
    // mastering player included: the restart would cut it off.
    if (! rateMoved
        && (! transport.isStopped() || recordManager.isActive() || masteringPlayer.isPlaying()))
        return;
    if (! deviceManager.followDeviceClock (moved)) return;

    const double after = currentSampleRate.load (std::memory_order_relaxed);
    std::fprintf (stderr, "[Dusk Studio/AudioEngine] followed the device clock: now %d samples at %d Hz\n",
                  currentBlockSize.load (std::memory_order_relaxed), (int) std::llround (after));
    if (before > 0.0 && after > 0.0 && std::abs (after - before) > 0.5 && onDeviceRateChanged_)
        onDeviceRateChanged_ (deviceRateChangedMessage (before, after, session.sessionSampleRate));
}

// Detach + reattach rather than close the device: removeCallback fires
// audioDeviceStopped, addCallback fires audioDeviceAboutToStart ->
// prepareForSelfTest, rebuilding every strip/bus/master oversampler at the
// current factor without touching the device or the window peer (a full
// close/restart disturbs it on Linux - mouse-offset regression). The worker
// pool is reconfigured in the same detached window so the audio thread can
// never race it. Brief silence gap only.
void AudioEngine::performDspRestart()
{
    deviceManager.removeCallback (this);
    applyDesiredWorkers();
    deviceManager.addCallback (this);
}

void AudioEngine::clearDeviceFallbackHold()
{
    if (! deviceFallbackHold_) return;
    deviceFallbackHold_ = false;
    if (deviceManager.getCurrentDevice() != nullptr)
        if (const auto blob = deviceManager.getStateBlob(); ! blob.empty())
            saveAudioDeviceState (blob);
}

bool AudioEngine::openFirstLaunchInput()
{
    const auto setup = deviceManager.getSetup();
    auto* type = deviceManager.getCurrentDeviceType();
    if (! setup.inputDeviceName.empty() || type == nullptr)
        return true;

    const auto chosen = device::chooseDefaultInputDevice (
        setup.outputDeviceName, type->getDeviceNames (/*wantInputNames*/ true));
    if (chosen.empty())
    {
        std::fprintf (stderr,
                      "[Dusk Studio/AudioEngine] first launch: backend offers no "
                      "capture devices; recording is unavailable until one is "
                      "chosen in Settings.\n");
        return true;
    }

    const auto result = device::openWithFirstLaunchInput (deviceManager, chosen, kDeviceInputChannels);
    if (result.error.empty())
    {
        std::fprintf (stderr,
                      "[Dusk Studio/AudioEngine] first launch: selected input "
                      "device \"%s\" alongside output \"%s\".\n",
                      chosen.c_str(), setup.outputDeviceName.c_str());
        return true;
    }
    std::fprintf (stderr,
                  "[Dusk Studio/AudioEngine] first launch: input device "
                  "\"%s\" would not open alongside output \"%s\" (%s); "
                  "%s.\n",
                  chosen.c_str(), setup.outputDeviceName.c_str(),
                  result.error.c_str(),
                  result.outputRestored ? "reopened the output on its own"
                                        : "the output did not reopen either");
    return result.outputRestored;
}

void AudioEngine::applyMicrophoneAnswer (bool granted, bool addFirstLaunchInput)
{
    microphoneNotice_ = device::microphoneAccessNotice (
        granted ? device::MicrophoneAccess::Granted : device::MicrophoneAccess::Denied);
    std::fprintf (stderr, "[Dusk Studio/AudioEngine] microphone access %s.\n",
                  granted ? "allowed" : "refused");
    if (! granted || ! addFirstLaunchInput) return;

    // A device the user chose while the prompt was up is theirs, input or no
    // input; the startup fallback's own pick does not count as one.
    if (! deviceFallbackHold_ && ! deviceManager.getStateBlob().empty())
        return;

    // Reopening the device mid-take, mid-playback (the mixer's or the
    // mastering player's) or under a render would cut it off; the user can
    // still pick the input in Settings > Audio then.
    if (! transport.isStopped() || recordManager.isActive() || masteringPlayer.isPlaying()
        || offlineRenderActive.load (std::memory_order_acquire)
        || ! isAudioCallbackRegistered() || ! device::hasWorkingOutput (deviceManager))
        return;
    openFirstLaunchInput();
}

void AudioEngine::record()
{
    if (isRenderClaimed()) return;
    finishPendingDeviceStop();
    if (transport.isRecording())
    {
        std::fprintf (stderr, "[Dusk Studio/AudioEngine] record(): already recording, ignored.\n");
        return;
    }
    recordManager.clearSetupFailures();

    performPendingDspRestartIfIdle();

    // Defensive resync - some paths (RegionEditActions clone/restore)
    // write recordArmed directly and leave the counter stale, making
    // anyTrackArmed() incorrectly false. Cheap (24-track scan).
    session.recomputeRtCounters();
    if (! session.anyTrackArmed())
    {
        std::fprintf (stderr, "[Dusk Studio/AudioEngine] record(): no track is armed; "
                              "click ARM on the strip you want to record into.\n");
        if (onRecordBlocked_)
            onRecordBlocked_ ("No track is armed.\n\nClick ARM on the strip you want "
                              "to record into, then press Record again.");
        return;
    }

    const double sr = currentSampleRate.load (std::memory_order_relaxed);
    if (sr <= 0.0)
    {
        std::fprintf (stderr, "[Dusk Studio/AudioEngine] record(): no audio device open "
                              "(sample rate is 0); recording cannot start.\n");
        if (onRecordBlocked_)
            // Wide, so the arrow survives the conversion to the sink's string.
            onRecordBlocked_ (L"No audio device is open.\n\nOpen Settings \u2192 Audio "
                              L"and select a device before recording.");
        return;
    }

    RecordManager::LoopCapturePlan loopPlan;
    if (transport.isLoopEnabled())
    {
        const auto loopStart = transport.getLoopStart();
        const auto loopEnd   = transport.getLoopEnd();
        if (loopEnd > loopStart)
        {
            // Match Play: engaging a loop means the gesture begins inside it.
            // These bounds are snapshotted for the whole gesture; UI changes
            // while rolling affect the next record press, not an in-flight take.
            loopPlan.enabled = true;
            loopPlan.loopStartSample = loopStart;
            loopPlan.loopEndSample = loopEnd;
            loopPlan.captureStartSample = loopStart;
            loopPlan.captureEndSample = loopEnd;

            if (loopEnd - loopStart < kMinLoopRecordSamples)
            {
                std::fprintf (stderr,
                              "[Dusk Studio/AudioEngine] record(): loop is shorter than "
                              "%lld samples; recording blocked.\n",
                              (long long) kMinLoopRecordSamples);
                if (onRecordBlocked_)
                {
                    const auto message = std::string (
                        "Loop recording could not start.\n\nThe loop must be at least ")
                        + std::to_string (kMinLoopRecordSamples) + " samples long.";
                    onRecordBlocked_ (message.c_str());
                }
                return;
            }

            if (transport.isPunchEnabled())
            {
                const auto punchIn  = transport.getPunchIn();
                const auto punchOut = transport.getPunchOut();
                loopPlan.captureStartSample = std::max (loopStart, punchIn);
                loopPlan.captureEndSample   = std::min (loopEnd, punchOut);
                if (punchOut <= punchIn
                    || loopPlan.captureEndSample <= loopPlan.captureStartSample)
                {
                    std::fprintf (stderr,
                                  "[Dusk Studio/AudioEngine] record(): loop and punch "
                                  "ranges do not overlap; recording blocked.\n");
                    if (onRecordBlocked_)
                        onRecordBlocked_ ("Loop recording could not start.\n\nThe punch "
                                          "range must overlap the active loop.");
                    return;
                }
            }
        }
    }

    auto preparedMidi = recordManager.prepareMidiCapture (loopPlan.enabled);
    const auto journalFolder = ! preparedMidi.hasTracks() ? std::filesystem::path {}
        : journalFolderForMidi ? journalFolderForMidi()
        : std::filesystem::u8path (session.getSessionDirectory().getFullPathName().toStdString());
    suspendProcessing();
    struct ResumeGuard
    {
        AudioEngine& engine;
        bool held = true;
        void resume() { if (std::exchange (held, false)) engine.resumeProcessing(); }
        ~ResumeGuard() { resume(); }
    } resumeGuard { *this };

    if (pendingDeviceStopSample.load (std::memory_order_acquire) >= 0
        || currentSampleRate.load (std::memory_order_relaxed) != sr)
    {
        if (onRecordBlocked_)
            onRecordBlocked_ ("Recording could not start because the audio device changed.\n\n"
                              "Check Audio Settings, then press Record again.");
        return;
    }

    // Preparation can span rolling callbacks. Latch the take's position only
    // after they drain, then apply the immutable loop/punch capture boundary.
    // A chase re-locate still waiting starts the take where the master has got to.
    const auto playhead = pendingPlayheadWhileSuspended();
    std::int64_t startSample = playhead;
    if (loopPlan.enabled)
        startSample = loopPlan.captureStartSample;
    else if (transport.isPunchEnabled()
        && transport.getPunchOut() > transport.getPunchIn()
        && startSample < transport.getPunchIn())
    {
        startSample = transport.getPunchIn();
    }

    lastBlockWasLoopRecording = false;
    printCaptures = {};
    captureSchedule.reset();
    captureClock = 0;
    anyPrintCapture = false;
    longestPrintDelay = 0;

    settleStripSettings (true);

    std::optional<std::int64_t> linearMidiEndSample;
    if (! loopPlan.enabled && transport.isPunchEnabled())
        linearMidiEndSample = transport.getPunchOut() > transport.getPunchIn()
            ? transport.getPunchOut() : startSample;
    if (! recordManager.startRecording (sr, startSample,
                                         recordingLatencyOffsetSamples_, loopPlan,
                                         std::move (preparedMidi), linearMidiEndSample))
    {
        std::fprintf (stderr, "[Dusk Studio/AudioEngine] record(): startRecording failed; "
                              "no armed track could be set up (e.g. all frozen, or the take "
                              "file could not be created).\n");
        // The window names the tracks the manager lists, so this is for the rest.
        if (onRecordBlocked_ && recordManager.getLastSetupFailures().empty())
            onRecordBlocked_ ("Recording could not start.\n\nThe armed track(s) could not be "
                              "set up - a frozen track can't record (unfreeze it first), or "
                              "the take file could not be created.");
        return;
    }

    // Rolling on from anywhere but the heard position is a locate, so an
    // automation pass ends there instead of writing over the stretch it skips.
    // A pending seek already moved the roll start; a loop take leaves it alone.
    const auto rollFrom = loopPlan.enabled ? startSample : playhead;
    if (rollFrom == transport.getCommittedPlayhead())
    {
        transport.setPlayhead (rollFrom);
    }
    else
    {
        const auto rollStart = transport.getRollStart();
        transport.commitLocate (rollFrom);
        transport.setRollStart (rollStart);
    }

    activeRecordStart.store (startSample, std::memory_order_relaxed);
    updateAssetWorkPause();
    activeLoopRecordPassOrdinal.store (loopPlan.enabled ? 1 : 0,
                                        std::memory_order_release);

    // STOP+FFWD jumps the user back to their last take start. Persisted.
    session.lastRecordPointSamples.store (startSample, std::memory_order_relaxed);

    // Roll playhead back one bar; audio between pre-roll start and
    // startSample is gated out of the recorder so WAV time-zero still
    // maps to startSample.
    auto countInStart = startSample;
    if (session.countInEnabled.load (std::memory_order_relaxed))
        countInStart = session.quarterNotesBefore (
            startSample, (double) session.beatsPerBar.load (std::memory_order_relaxed), sr);
    if (countInStart < startSample)
        transport.setPlayhead (countInStart);
    activeCountInStart.store (countInStart, std::memory_order_relaxed);

    // Hear existing material BEFORE punch-in. Same gating as count-in.
    // Stacks with count-in (whichever rolls back further wins).
    if (transport.isPunchEnabled())
    {
        const float pre = session.preRollEnabled.load (std::memory_order_relaxed)
                            ? session.preRollSeconds.load (std::memory_order_relaxed)
                            : 0.0f;
        if (pre > 0.0f)
        {
            const auto preSamples = (std::int64_t) ((double) pre * sr);
            const auto candidate = std::max ((std::int64_t) 0, startSample - preSamples);
            if (candidate < transport.getPlayhead())
                transport.setPlayhead (candidate);
        }
    }

    // Where the take starts, not where count-in or pre-roll rolled back to,
    // so the next Record press after Stop lines up the same take. Record
    // pressed during playback keeps the start playback already has.
    if (transport.isStopped())
        transport.setRollStart (startSample);

    playbackEngine.preparePlayback (PlaybackEngine::Audition::Honour);  // un-armed tracks still play through
    transport.setState (Transport::State::Recording);
    schedulePlaybackService();
    resumeGuard.resume();
    recordManager.beginMidiJournals (midiRecoveryJournal, journalFolder);
}

void AudioEngine::jumpToPrevMarker()
{
    const auto& markers = session.getMarkers();
    if (markers.empty()) { transport.locate (0); return; }
    const auto cur = transport.getPlayhead();
    // Walk in reverse for the largest marker strictly before the playhead.
    // "Strictly before" so a press while sitting ON a marker steps to the
    // previous one rather than restating the current position.
    std::int64_t target = 0;
    bool found = false;
    for (auto it = markers.rbegin(); it != markers.rend(); ++it)
    {
        if (it->timelineSamples < cur) { target = it->timelineSamples; found = true; break; }
    }
    transport.locate (found ? target : 0);
}

void AudioEngine::jumpToNextMarker()
{
    const auto& markers = session.getMarkers();
    if (markers.empty()) return;   // no overshoot beyond known points
    const auto cur = transport.getPlayhead();
    for (const auto& m : markers)
    {
        if (m.timelineSamples > cur) { transport.locate (m.timelineSamples); return; }
    }
    // Past the last marker: stay where we are. Tascam-style "stops at end".
}

void AudioEngine::jumpToZero()
{
    transport.locate (0);
}

void AudioEngine::jumpToLastRecordPoint()
{
    transport.locate (session.lastRecordPointSamples.load (std::memory_order_relaxed));
}

bool AudioEngine::PreparedPluginState::keepsNative (std::size_t index) const noexcept
{
    return std::any_of (nativeKept.begin(), nativeKept.end(),
                        [index] (const NativeSlot& kept) { return kept.index == index; });
}

std::string AudioEngine::PreparedPluginState::failures() const
{
    std::string lines;
    const auto add = [&lines] (const std::string& failure)
    {
        if (! lines.empty()) lines += '\n';
        lines += failure;
    };
    for (const auto& saved : tracks)
        if (saved.keptLastKnown) add (saved.failure);
    for (const auto& lane : aux)
        for (const auto& saved : lane)
            if (saved.keptLastKnown) add (saved.failure);
    for (const auto& kept : nativeKept) add (kept.failure);
    return lines;
}

bool AudioEngine::preparePluginStateForSave (PreparedPluginState& prepared,
                                             std::string& error,
                                             const PreparedPluginState* keepFrom,
                                             [[maybe_unused]] const std::filesystem::path& lv2StateRoot)
{
    error.clear();
    PreparedPluginState pending;
    if (keepFrom != nullptr) pending.nativeKept = keepFrom->nativeKept;
    suspendProcessing();
    workerPool.quiesce();
    struct ResumeGuard
    {
        AudioEngine& engine;
        ~ResumeGuard() { engine.resumeProcessing(); }
    };
    const ResumeGuard resume { *this };
    bool latencyMoved = false;
    bool failed = false;
    const auto keptFrom = [keepFrom] (int owner) -> const PreparedPluginState::Slot*
    {
        if (keepFrom == nullptr) return nullptr;
        for (const auto& kept : keepFrom->tracks)
            if (kept.owner == owner && kept.keptLastKnown) return &kept;
        for (const auto& lane : keepFrom->aux)
            for (const auto& kept : lane)
                if (kept.owner == owner && kept.keptLastKnown) return &kept;
        return nullptr;
    };
    const auto capture = [&] (PluginSlot& slot, PreparedPluginState::Slot& saved,
                              const std::string& location, int owner)
    {
        // What the user was shown and chose is what gets saved: a slot already
        // listed is not read again, even if it would capture now.
        if (const auto* kept = keptFrom (owner))
        {
            saved = *kept;
            return;
        }
        saved.owner = owner;
        saved.descriptor = slot.getDescriptorForSave (0);
        saved.legacyDescriptionXml = slot.getLegacyDescriptionXmlForSave().toStdString();
        const int before = slot.getLatencySamples();
        std::string captureError;
        std::uint64_t capturedRevision = 0;
        const auto state = slot.getStateBase64ForSave (0, &captureError, &capturedRevision);
        latencyMoved = latencyMoved || slot.getLatencySamples() != before;
        // A slot whose sandbox child has crashed, kept or dropped, hands back
        // the state last read from it, which is stale once it has changed since.
        if (captureError.empty() && ! slot.isLoaded() && slot.holdsPlugin()
            && capturedRevision != slot.stateRevision())
            captureError = "it has stopped processing, so its latest changes could not be read";
        // On failure the slot hands back the state it last captured.
        saved.stateBase64 = state.toStdString();
        if (captureError.empty())
        {
            saved.token = { slot.generation(), capturedRevision, slot.holdsPlugin() };
            return;
        }
        saved.keptLastKnown = true;
        saved.failure = location + " - " + slot.getLoadedName().toStdString() + ": " + captureError;
        failed = true;
    };
    for (int track = 0; track < Session::kNumTracks; ++track)
        capture (strips[(size_t) track]->getPluginSlot(), pending.tracks[(size_t) track],
                 trackSlotName (track), pluginNormalizationTrackOwner (track));
    for (int lane = 0; lane < Session::kNumAuxLanes; ++lane)
        for (int slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
            capture (auxLaneStrips[(size_t) lane].getPluginSlot (slot),
                     pending.aux[(size_t) lane][(size_t) slot],
                     auxSlotName (lane, slot), pluginNormalizationAuxOwner (lane, slot));
    // State capture may re-prepare an insert and move its latency, even on failure.
    if (latencyMoved) recomputePdc();
#if DUSKSTUDIO_HAS_NATIVE_LV2
    const auto checkStateFolder = [&] (const lv2::NativeLv2Slot& slot, const std::string& tag,
                                       const std::string& location, int owner)
    {
        const auto index = pluginStateIndex (owner, PluginStateKind::Lv2);
        if (pending.keepsNative (index)) return;
        const auto other = lv2::statepaths::otherSessionHolding (lv2StateDirFor (lv2StateRoot, tag));
        if (other.empty()) return;
        failed = true;
        pending.nativeKept.push_back ({ index,
            location + " - " + pluginNameOf (slot)
                + ": a link puts its files in the folder of another session, " + other.u8string()
                + ". Save As gives this session a folder of its own" });
    };
    if (! lv2StateRoot.empty())
    {
        for (int track = 0; track < Session::kNumTracks; ++track)
            if (strips[(size_t) track]->isNativeLv2Loaded())
                checkStateFolder (strips[(size_t) track]->getNativeLv2Slot(), session.lv2StateTagFor (track),
                                  trackSlotName (track), pluginNormalizationTrackOwner (track));
        for (int lane = 0; lane < Session::kNumAuxLanes; ++lane)
            for (int slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
                if (auxLaneStrips[(size_t) lane].isNativeLv2Loaded (slot))
                    checkStateFolder (auxLaneStrips[(size_t) lane].getNativeLv2Slot (slot), lv2AuxStateTag (lane, slot),
                                      auxSlotName (lane, slot), pluginNormalizationAuxOwner (lane, slot));
    }
#endif
    if (failed) error = pending.failures();
    prepared = std::move (pending);
    return ! failed;
}

void AudioEngine::setLv2StateSessionDirectory ([[maybe_unused]] const std::filesystem::path& sessionRoot)
{
#if DUSKSTUDIO_HAS_NATIVE_LV2
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& strip = *strips[(size_t) t];
        const bool loaded = strip.isNativeLv2Loaded();
        const bool pending = strip.hasPendingNativeLv2Restore();
        if (! loaded && ! pending) continue;
        const auto directory = lv2StateDirFor (sessionRoot, session.lv2StateTagFor (t));
        if (loaded) strip.getNativeLv2Slot().setStateDirectory (directory);
        if (pending) strip.setPendingLv2StateDirectory (directory);
    }
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
    {
        auto& strip = auxLaneStrips[(size_t) a];
        for (int slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
        {
            const bool loaded = strip.isNativeLv2Loaded (slot);
            const bool pending = strip.hasPendingNativeLv2Restore (slot);
            if (! loaded && ! pending) continue;
            const auto directory = lv2StateDirFor (sessionRoot, lv2AuxStateTag (a, slot));
            if (loaded) strip.getNativeLv2Slot (slot).setStateDirectory (directory);
            if (pending) strip.setPendingLv2StateDirectory (slot, directory);
        }
    }
#endif
}

static void captureInsertSelections (AudioEngine& engine)
{
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& hw = engine.getSession().track (t).hardwareInsert;
        const int mode = engine.getStrip (t).insertMode.load (std::memory_order_acquire);
        hw.savedSelection = hw.selectionForSave (mode == ChannelStrip::kInsertHardware,
                                                 mode == ChannelStrip::kInsertEmpty);
    }
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
        {
            auto& hw = engine.getSession().auxLane (a).hardwareInserts[(size_t) s];
            const int mode = engine.getAuxLaneStrip (a).insertMode[(size_t) s].load (std::memory_order_acquire);
            hw.savedSelection = hw.selectionForSave (mode == AuxLaneStrip::kInsertHardware,
                                                     mode == AuxLaneStrip::kInsertEmpty);
        }
}

bool AudioEngine::publishPluginStateForSave (bool capturePluginState,
                                             PreparedPluginState* prepared,
                                             std::string* error,
                                             [[maybe_unused]] const std::filesystem::path& lv2StagingRoot)
{
    if (error != nullptr) error->clear();
    std::filesystem::path inPlaceRoot;
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (lv2StagingRoot.empty()) inPlaceRoot = lv2SessionRoot (session);
#endif
    std::optional<PreparedPluginState> captured;
    if (capturePluginState && prepared == nullptr)
    {
        captured.emplace();
        std::string captureError;
        if (! preparePluginStateForSave (*captured, captureError, nullptr, inPlaceRoot))
        {
            if (error != nullptr) *error = std::move (captureError);
            return false;
        }
        prepared = &*captured;
    }
#if DUSKSTUDIO_HAS_NATIVE_LV2
    const auto lv2CaptureRoot = capturePluginState && lv2StagingRoot.empty() ? inPlaceRoot : lv2StagingRoot;
#endif
    captureInsertSelections (*this);
    // Built-ins and multisample snapshot controls without pausing DSP. Here as below,
    // a plug-in that is offline because it could not be restarted is still read: one
    // that refused its saved state is not loaded.
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& track = session.track (t);
        auto& strip = *strips[(size_t) t];
        if (strip.isBuiltinLoaded())
        {
            auto& builtinSlot = strip.getBuiltinSlot();
            bindBuiltinStateToLoadedIdentity (
                track.builtinUnitId, track.builtinStateBase64, builtinSlot.getPluginId());
            captureNativeState (builtinSlot, track.builtinStateBase64, "track built-in", t);
        }
        else if (! strip.hasPendingBuiltinRestore() && ! strip.builtinReloadFailed())
        {
            track.builtinUnitId.clear();
            track.builtinStateBase64.clear();
        }
#if DUSKSTUDIO_HAS_MULTISAMPLE
        // The editor can swap or CLEAR the soundfont in place, so the retained
        // reference off the instance - not the slot's original bundle path - is
        // what the session persists. It deliberately survives a failed load.
        const auto persistedSoundfont = strip.isNativeMultisampleLoaded()
            ? juce::String::fromUTF8 (
                  strip.getNativeMultisampleSlot().getLoadedSoundfontPath().c_str())
            : juce::String();
        auto& multisampleSlot = strip.getNativeMultisampleSlot();
        const auto& portable = multisampleLoads->portableRestores[(size_t) pluginNormalizationTrackOwner (t)];
        std::vector<std::uint8_t> liveState;
        if (persistedSoundfont.isNotEmpty() && portable
            && portable->slotGeneration == multisampleSlot.generation()
            && track.nativeMultisampleLocator == portable->locator
            && portable->resolvedPath == multisampleSlot.getLoadedSoundfontPath()
            && multisampleSlot.saveState (liveState) && liveState == portable->restoredState)
        {
            track.nativeMultisamplePath = portable->savedPath;
            track.nativeMultisampleStateBase64 = portable->savedState;
        }
        else if (persistedSoundfont.isNotEmpty())
        {
            bindNativeStateToLoadedIdentity (
                "multisample", track.nativeMultisamplePath,
                track.nativeMultisampleStateBase64,
                persistedSoundfont.toStdString());
            captureNativeState (multisampleSlot, track.nativeMultisampleStateBase64, "track multisample", t);
        }
        else if (! strip.nativeMultisampleReloadFailed())
        {
            track.nativeMultisamplePath.clear();
            track.nativeMultisampleStateBase64.clear();
            track.nativeMultisampleLocator.reset();
        }
#endif
    }
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
    {
        auto& lane = session.auxLane (a);
        auto& strip = auxLaneStrips[(size_t) a];
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
        {
            if (strip.isBuiltinLoaded (s))
            {
                auto& builtinSlot = strip.getBuiltinSlot (s);
                bindBuiltinStateToLoadedIdentity (
                    lane.builtinUnitId[(size_t) s],
                    lane.builtinStateBase64[(size_t) s],
                    builtinSlot.getPluginId());
                captureNativeState (builtinSlot, lane.builtinStateBase64[(size_t) s], "aux built-in", s);
            }
            else if (! strip.hasPendingBuiltinRestore ((std::size_t) s) && ! strip.builtinReloadFailed (s))
            {
                lane.builtinUnitId[(size_t) s].clear();
                lane.builtinStateBase64[(size_t) s].clear();
            }
        }
    }

    const auto publishIdentity = [] (PluginSlot& slot, auto& carriedDescriptor,
                                      auto& carriedLegacyXml, auto& carriedState)
    {
        auto descriptor = slot.getDescriptorForSave (0);
        auto legacyXml = slot.getLegacyDescriptionXmlForSave();
        const bool sameDescriptor = descriptor.has_value() && carriedDescriptor.has_value()
            && descriptor->backend == carriedDescriptor->backend
            && descriptor->formatName == carriedDescriptor->formatName
            && descriptor->location == carriedDescriptor->location
            && descriptor->pluginId == carriedDescriptor->pluginId
            && descriptor->uniqueId == carriedDescriptor->uniqueId
            && descriptor->deprecatedUid == carriedDescriptor->deprecatedUid;
        const bool sameLegacyXml = ! descriptor.has_value() && ! carriedDescriptor.has_value()
            && legacyXml.isNotEmpty() && legacyXml == carriedLegacyXml;
        if (! sameDescriptor && ! sameLegacyXml) carriedState.clear();
        carriedDescriptor = std::move (descriptor);
        carriedLegacyXml = std::move (legacyXml);
    };

    // Hold the audio thread out with the process gate, as a re-prepare does,
    // rather than detaching from the device: reattaching fires
    // audioDeviceAboutToStart, which re-prepares the whole engine and so
    // resets every meter, envelope, delay line and plug-in on each Save.
    // Callbacks during the capture emit silence; the quiesce catches a lane
    // orphaned by a force-killed dispatcher.
    if (capturePluginState)
    {
        suspendProcessing();
        workerPool.quiesce();
    }
    struct ResumeGuard
    {
        AudioEngine& e;
        bool active;
        ~ResumeGuard() { if (active) e.resumeProcessing(); }
    };
    const ResumeGuard resumeGuard { *this, capturePluginState };
    PluginStateTokens stateTokens {};
    std::array<bool, kPluginStateSlots> uncaptured {};
    if (capturePluginState) stateTokens = livePluginStates();
    const auto notePreparedPluginState = [&stateTokens, &uncaptured] (const PreparedPluginState::Slot& saved,
                                                                      std::size_t index)
    {
        if (saved.keptLastKnown) uncaptured[index] = true;
        else stateTokens[index] = saved.token;
    };
    bool nativeFailed = false, changesTaken = true;
    // Whether a native slot is to be read rather than keep the state the session
    // holds. The token is sampled after the flush and before the read, so a change
    // landing during the read stays unsaved.
    [[maybe_unused]] const auto beginNativeCapture = [&] (auto& slot, int owner, PluginStateKind kind)
    {
        const auto index = pluginStateIndex (owner, kind);
        uncaptured[index] = prepared->keepsNative (index);
        if (uncaptured[index]) return false;
        changesTaken = slot.flushPendingWrites();
        stateTokens[index] = pluginStateTokenOf (slot);
        return true;
    };
    // The state of a plug-in that refused the changes queued for it lacks those alone,
    // so it is kept, but does not count as saved.
    [[maybe_unused]] const auto endNativeCapture = [&] (const auto& slot, const std::string& location,
                                                        int owner, PluginStateKind kind, bool read)
    {
        if (read && changesTaken) return;
        const auto index = pluginStateIndex (owner, kind);
        uncaptured[index] = true;
        nativeFailed = true;
        prepared->nativeKept.push_back ({ index,
            location + " - " + pluginNameOf (slot)
                + (read ? ": it did not take its latest changes"
                   : kind == PluginStateKind::Lv2 ? ": its state, or a file it uses, could not be saved"
                                                  : ": it did not return its state") });
    };

    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& track = session.track (t);
        [[maybe_unused]] auto& strip = *strips[(size_t) t];
        const int owner = pluginNormalizationTrackOwner (t);
        if (capturePluginState)
        {
            const auto& saved = prepared->tracks[(size_t) t];
            track.pluginDescriptor = saved.descriptor;
            track.pluginLegacyDescriptionXml = saved.legacyDescriptionXml;
            track.pluginStateBase64 = saved.stateBase64;
            notePreparedPluginState (saved, pluginStateIndex (owner, PluginStateKind::Hosted));
        }
        else
            publishIdentity (strip.getPluginSlot(), track.pluginDescriptor,
                              track.pluginLegacyDescriptionXml, track.pluginStateBase64);

        // Native CLAP insert (parallel to the JUCE plugin; at most one is loaded).
        // Linux-only; on other platforms the saved path/state are preserved untouched
        // so a session authored on Linux round-trips through a non-Linux build.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        if (strip.isNativeClapLoaded())
        {
            auto& nativeSlot = strip.getNativeClapSlot();
            bindNativeStateToLoadedIdentity (
                "CLAP", track.nativeClapPath, track.nativeClapPluginId,
                track.nativeClapStateBase64,
                nativeSlot.getPath(), nativeSlot.getPluginId());
            if (capturePluginState && beginNativeCapture (nativeSlot, owner, PluginStateKind::Clap))
                endNativeCapture (nativeSlot, trackSlotName (t), owner, PluginStateKind::Clap,
                                  captureNativeState (nativeSlot, track.nativeClapStateBase64, "track CLAP", t));
        }
        else if (! strip.hasPendingNativeClapRestore()
                 && ! strip.nativeClapReloadFailed())
        {
            // Slot genuinely empty (user removed it, or never had one) - drop the
            // persisted refs. When a restore FAILED (e.g. the .clap was missing this
            // launch) the slot is also empty, but we keep the path/state so the
            // reference survives to reconnect on a future launch - mirrors how an
            // offline JUCE plugin preserves its descXml.
            track.nativeClapPath.clear();
            track.nativeClapPluginId.clear();
            track.nativeClapStateBase64.clear();
        }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        if (strip.isNativeLv2Loaded())
        {
            auto& nativeSlot = strip.getNativeLv2Slot();
            bindNativeStateToLoadedIdentity (
                "LV2", track.nativeLv2Path, track.nativeLv2PluginId,
                track.nativeLv2StateBase64,
                nativeSlot.getPath(), nativeSlot.getPluginId());
            if (capturePluginState)
                nativeSlot.setStateDirectory (lv2StateDirFor (lv2CaptureRoot, session.lv2StateTagFor (t)));
            // Preserve the carried blob when a plugin can't serialize (no state
            // extension / save failure) - don't wipe it on a save round-trip.
            if (capturePluginState && beginNativeCapture (nativeSlot, owner, PluginStateKind::Lv2))
                endNativeCapture (nativeSlot, trackSlotName (t), owner, PluginStateKind::Lv2,
                                  captureNativeState (nativeSlot, track.nativeLv2StateBase64, "track LV2", t));
        }
        else if (! strip.hasPendingNativeLv2Restore()
                 && ! strip.nativeLv2ReloadFailed())
        {
            track.nativeLv2Path.clear();
            track.nativeLv2PluginId.clear();
            track.nativeLv2StateBase64.clear();
        }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        if (strip.isNativeVst3Loaded())
        {
            auto& nativeSlot = strip.getNativeVst3Slot();
            bindNativeStateToLoadedIdentity (
                "VST3", track.nativeVst3Path, track.nativeVst3PluginId,
                track.nativeVst3StateBase64,
                nativeSlot.getPath(), nativeSlot.getPluginId());
            // See the LV2 block above: preserve the carried blob when the plugin
            // can't serialize.
            if (capturePluginState && beginNativeCapture (nativeSlot, owner, PluginStateKind::Vst3))
                endNativeCapture (nativeSlot, trackSlotName (t), owner, PluginStateKind::Vst3,
                                  captureNativeState (nativeSlot, track.nativeVst3StateBase64, "track VST3", t));
        }
        else if (! strip.hasPendingNativeVst3Restore()
                 && ! strip.nativeVst3ReloadFailed())
        {
            track.nativeVst3Path.clear();
            track.nativeVst3PluginId.clear();
            track.nativeVst3StateBase64.clear();
        }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        if (strip.isNativeAuLoaded())
        {
            auto& nativeSlot = strip.getNativeAuSlot();
            bindNativeStateToLoadedIdentity (
                "AU", track.nativeAuIdentifier, track.nativeAuStateBase64,
                nativeSlot.getPluginId());
            if (capturePluginState && beginNativeCapture (nativeSlot, owner, PluginStateKind::Au))
                endNativeCapture (nativeSlot, trackSlotName (t), owner, PluginStateKind::Au,
                                  captureNativeState (nativeSlot, track.nativeAuStateBase64, "track AU", t));
        }
        else if (! strip.hasPendingNativeAuRestore()
                 && ! strip.nativeAuReloadFailed())
        {
            track.nativeAuIdentifier.clear();
            track.nativeAuStateBase64.clear();
        }
#endif
    }
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
    {
        auto& lane = session.auxLane (a);
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
        {
            [[maybe_unused]] auto& strip = auxLaneStrips[(size_t) a];
            const int owner = pluginNormalizationAuxOwner (a, s);
            if (capturePluginState)
            {
                const auto& saved = prepared->aux[(size_t) a][(size_t) s];
                lane.pluginDescriptor[(size_t) s] = saved.descriptor;
                lane.pluginLegacyDescriptionXml[(size_t) s] = saved.legacyDescriptionXml;
                lane.pluginStateBase64[(size_t) s] = saved.stateBase64;
                notePreparedPluginState (saved, pluginStateIndex (owner, PluginStateKind::Hosted));
            }
            else
                publishIdentity (strip.getPluginSlot (s), lane.pluginDescriptor[(size_t) s],
                                  lane.pluginLegacyDescriptionXml[(size_t) s], lane.pluginStateBase64[(size_t) s]);

            // Native CLAP slot (parallel to the JUCE plugin; at most one is loaded).
            // Linux-only; preserved untouched elsewhere (see the track block above).
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            if (strip.isNativeClapLoaded (s))
            {
                auto& nativeSlot = strip.getNativeClapSlot (s);
                bindNativeStateToLoadedIdentity (
                    "CLAP", lane.nativeClapPath[(size_t) s],
                    lane.nativeClapPluginId[(size_t) s],
                    lane.nativeClapStateBase64[(size_t) s],
                    nativeSlot.getPath(), nativeSlot.getPluginId());
                if (capturePluginState && beginNativeCapture (nativeSlot, owner, PluginStateKind::Clap))
                    endNativeCapture (nativeSlot, auxSlotName (a, s), owner, PluginStateKind::Clap,
                                      captureNativeState (nativeSlot, lane.nativeClapStateBase64[(size_t) s], "aux CLAP", s));
            }
            else if (! strip.hasPendingNativeClapRestore (s)
                     && ! strip.nativeClapReloadFailed (s))
            {
                // See the track block above: keep the persisted refs when a restore
                // failed (path preserved to reconnect later); clear only a genuinely
                // empty / user-removed slot.
                lane.nativeClapPath[(size_t) s].clear();
                lane.nativeClapPluginId[(size_t) s].clear();
                lane.nativeClapStateBase64[(size_t) s].clear();
            }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
            if (strip.isNativeLv2Loaded (s))
            {
                auto& nativeSlot = strip.getNativeLv2Slot (s);
                bindNativeStateToLoadedIdentity (
                    "LV2", lane.nativeLv2Path[(size_t) s],
                    lane.nativeLv2PluginId[(size_t) s],
                    lane.nativeLv2StateBase64[(size_t) s],
                    nativeSlot.getPath(), nativeSlot.getPluginId());
                if (capturePluginState)
                    nativeSlot.setStateDirectory (lv2StateDirFor (lv2CaptureRoot, lv2AuxStateTag (a, s)));
                // See the track block above: preserve the carried blob when the
                // plugin can't serialize.
                if (capturePluginState && beginNativeCapture (nativeSlot, owner, PluginStateKind::Lv2))
                    endNativeCapture (nativeSlot, auxSlotName (a, s), owner, PluginStateKind::Lv2,
                                      captureNativeState (nativeSlot, lane.nativeLv2StateBase64[(size_t) s], "aux LV2", s));
            }
            else if (! strip.hasPendingNativeLv2Restore (s)
                     && ! strip.nativeLv2ReloadFailed (s))
            {
                lane.nativeLv2Path[(size_t) s].clear();
                lane.nativeLv2PluginId[(size_t) s].clear();
                lane.nativeLv2StateBase64[(size_t) s].clear();
            }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
            if (strip.isNativeVst3Loaded (s))
            {
                auto& nativeSlot = strip.getNativeVst3Slot (s);
                bindNativeStateToLoadedIdentity (
                    "VST3", lane.nativeVst3Path[(size_t) s],
                    lane.nativeVst3PluginId[(size_t) s],
                    lane.nativeVst3StateBase64[(size_t) s],
                    nativeSlot.getPath(), nativeSlot.getPluginId());
                if (capturePluginState && beginNativeCapture (nativeSlot, owner, PluginStateKind::Vst3))
                    endNativeCapture (nativeSlot, auxSlotName (a, s), owner, PluginStateKind::Vst3,
                                      captureNativeState (nativeSlot, lane.nativeVst3StateBase64[(size_t) s], "aux VST3", s));
            }
            else if (! strip.hasPendingNativeVst3Restore (s)
                     && ! strip.nativeVst3ReloadFailed (s))
            {
                lane.nativeVst3Path[(size_t) s].clear();
                lane.nativeVst3PluginId[(size_t) s].clear();
                lane.nativeVst3StateBase64[(size_t) s].clear();
            }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
            if (strip.isNativeAuLoaded (s))
            {
                auto& nativeSlot = strip.getNativeAuSlot (s);
                bindNativeStateToLoadedIdentity (
                    "AU", lane.nativeAuIdentifier[(size_t) s],
                    lane.nativeAuStateBase64[(size_t) s],
                    nativeSlot.getPluginId());
                if (capturePluginState && beginNativeCapture (nativeSlot, owner, PluginStateKind::Au))
                    endNativeCapture (nativeSlot, auxSlotName (a, s), owner, PluginStateKind::Au,
                                      captureNativeState (nativeSlot, lane.nativeAuStateBase64[(size_t) s], "aux AU", s));
            }
            else if (! strip.hasPendingNativeAuRestore (s)
                     && ! strip.nativeAuReloadFailed (s))
            {
                lane.nativeAuIdentifier[(size_t) s].clear();
                lane.nativeAuStateBase64[(size_t) s].clear();
            }
#endif
        }
    }

    if (capturePluginState)
        pluginStateCapture = { pluginNormalizationEpoch, pluginStateReceipts.size(), stateTokens, uncaptured };
    if (nativeFailed && error != nullptr) *error = prepared->failures();
    return ! nativeFailed;
}

void AudioEngine::releaseAllPluginResources()
{
    // Walk every plugin slot and call releaseResources on its loaded
    // instance. PluginSlot::releaseResources also clears currentInstance,
    // so any audio callback that does happen to fire after this (despite
    // the caller's contract) will see null and bypass.
    for (auto& strip : stripStorage)
        strip.getPluginSlot().releaseResources();
    for (auto& laneStrip : auxLaneStrips)
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
            laneStrip.getPluginSlot (s).releaseResources();
}

bool AudioEngine::hasPendingPluginLoads() const
{
    for (const auto& strip : stripStorage)
        if (strip.getPluginSlot().isAsyncLoadPending()) return true;
    for (const auto& laneStrip : auxLaneStrips)
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
            if (laneStrip.getPluginSlot (s).isAsyncLoadPending()) return true;
    return false;
}

void AudioEngine::setNativeInsertsOfflineRender (bool offline,
                                                 const std::atomic<bool>* renderCancelled) noexcept
{
    nativeInsertsOffline.store (offline, std::memory_order_relaxed);
    nativeInsertsRenderCancelled.store (renderCancelled, std::memory_order_relaxed);
    for (auto& strip : stripStorage)
        strip.getHardwareInsertSlot().setOfflineRender (offline);
    for (auto& laneStrip : auxLaneStrips)
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
            laneStrip.getHardwareInsertSlot (s).setOfflineRender (offline);
    // Three hosts act on it: LV2 waits for its Worker replies, the soundfont
    // engine for samples still being read from disk, and the standard one for a
    // plug-in that takes longer than its block lasts.
    for (auto& strip : stripStorage)
        strip.getPluginSlot().setOfflineRender (offline, renderCancelled);
    for (auto& laneStrip : auxLaneStrips)
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
            laneStrip.getPluginSlot (s).setOfflineRender (offline, renderCancelled);
#if DUSKSTUDIO_HAS_MULTISAMPLE
    for (auto& strip : stripStorage)
        strip.getNativeMultisampleSlot().setOfflineRender (offline, renderCancelled);
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    for (auto& strip : stripStorage)
        strip.getNativeLv2Slot().setOfflineRender (offline, renderCancelled);
    for (auto& laneStrip : auxLaneStrips)
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
            laneStrip.getNativeLv2Slot (s).setOfflineRender (offline, renderCancelled);
#endif
}

void AudioEngine::leakAllPluginInstancesForShutdown()
{
    for (auto& strip : stripStorage)
    {
        strip.getPluginSlot().leakInstanceForShutdown();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        strip.getNativeClapSlot().leakForShutdown();   // u-he hangs in destroy/dlclose
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        strip.getNativeLv2Slot().leakForShutdown();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        strip.getNativeVst3Slot().leakForShutdown();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        strip.getNativeAuSlot().leakForShutdown();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
        // Same deliberate exit-time leak: destroying the instance joins its
        // loader pool, so quitting mid-GM-bank-load would block on the decode.
        strip.getNativeMultisampleSlot().leakForShutdown();
#endif
    }
    for (auto& laneStrip : auxLaneStrips)
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
        {
            laneStrip.getPluginSlot (s).leakInstanceForShutdown();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            laneStrip.getNativeClapSlot (s).leakForShutdown();   // u-he hangs in destroy/dlclose
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
            laneStrip.getNativeLv2Slot (s).leakForShutdown();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
            laneStrip.getNativeVst3Slot (s).leakForShutdown();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
            laneStrip.getNativeAuSlot (s).leakForShutdown();
#endif
        }
}

void AudioEngine::publishTransportStateForSave()
{
    session.savedLoopStart    = transport.getLoopStart();
    session.savedLoopEnd      = transport.getLoopEnd();
    session.savedLoopEnabled  = transport.isLoopEnabled();
    session.savedPunchIn      = transport.getPunchIn();
    session.savedPunchOut     = transport.getPunchOut();
    session.savedPunchEnabled = transport.isPunchEnabled();
}

void AudioEngine::consumeTransportStateAfterLoad()
{
    transport.setLoopRange (session.savedLoopStart, session.savedLoopEnd);
    transport.setLoopEnabled (session.savedLoopEnabled);
    transport.setPunchRange (session.savedPunchIn, session.savedPunchOut);
    transport.setPunchEnabled (session.savedPunchEnabled);
}

int AudioEngine::pluginNormalizationTrackOwner (int track) const noexcept
{
    return static_cast<int> (strips[(size_t) track] - stripStorage.data());
}

int AudioEngine::pluginNormalizationAuxOwner (int lane, int slot) noexcept
{
    return Session::kNumTracks + lane * AuxLaneParams::kMaxLanePlugins + slot;
}

template <typename Visitor>
bool AudioEngine::visitNativePluginOwner (int owner, NativePluginFormat format, [[maybe_unused]] Visitor&& visitor)
{
    if (owner < 0) return false;
    if (owner < Session::kNumTracks)
    {
        const auto found = std::find (strips.begin(), strips.end(), &stripStorage[(size_t) owner]);
        if (found == strips.end()) return false;
        [[maybe_unused]] auto& track = session.track (static_cast<int> (found - strips.begin()));
        [[maybe_unused]] auto& strip = **found;
        switch (format)
        {
            case NativePluginFormat::Builtin:
            {
                std::string noPluginId;
                return visitor (strip.getBuiltinSlot(), track.builtinUnitId, noPluginId,
                                track.builtinStateBase64, ! strip.builtinReloadFailed(), true);
            }
            case NativePluginFormat::Clap:
#if DUSKSTUDIO_HAS_NATIVE_CLAP
                return visitor (strip.getNativeClapSlot(), track.nativeClapPath, track.nativeClapPluginId,
                                track.nativeClapStateBase64, ! strip.nativeClapReloadFailed(), false);
#else
                return false;
#endif
            case NativePluginFormat::Lv2:
#if DUSKSTUDIO_HAS_NATIVE_LV2
                return visitor (strip.getNativeLv2Slot(), track.nativeLv2Path, track.nativeLv2PluginId,
                                track.nativeLv2StateBase64, ! strip.nativeLv2ReloadFailed(), false);
#else
                return false;
#endif
            case NativePluginFormat::Vst3:
#if DUSKSTUDIO_HAS_NATIVE_VST3
                return visitor (strip.getNativeVst3Slot(), track.nativeVst3Path, track.nativeVst3PluginId,
                                track.nativeVst3StateBase64, ! strip.nativeVst3ReloadFailed(), false);
#else
                return false;
#endif
            case NativePluginFormat::Au:
#if DUSKSTUDIO_HAS_NATIVE_AU
            {
                decltype (track.nativeAuIdentifier) noPluginId;
                return visitor (strip.getNativeAuSlot(), track.nativeAuIdentifier, noPluginId,
                                track.nativeAuStateBase64, ! strip.nativeAuReloadFailed(), true);
            }
#else
                return false;
#endif
        }
        return false;
    }
    const int laneIndex = (owner - Session::kNumTracks) / AuxLaneParams::kMaxLanePlugins;
    [[maybe_unused]] const int slot = (owner - Session::kNumTracks) % AuxLaneParams::kMaxLanePlugins;
    if (laneIndex >= Session::kNumAuxLanes) return false;
    [[maybe_unused]] auto& lane = session.auxLane (laneIndex);
    [[maybe_unused]] auto& strip = auxLaneStrips[(size_t) laneIndex];
    switch (format)
    {
        case NativePluginFormat::Builtin:
        {
            std::string noPluginId;
            return visitor (strip.getBuiltinSlot (slot), lane.builtinUnitId[(size_t) slot], noPluginId,
                            lane.builtinStateBase64[(size_t) slot], ! strip.builtinReloadFailed (slot), true);
        }
        case NativePluginFormat::Clap:
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            return visitor (strip.getNativeClapSlot (slot), lane.nativeClapPath[(size_t) slot],
                            lane.nativeClapPluginId[(size_t) slot], lane.nativeClapStateBase64[(size_t) slot],
                            ! strip.nativeClapReloadFailed (slot), false);
#else
            return false;
#endif
        case NativePluginFormat::Lv2:
#if DUSKSTUDIO_HAS_NATIVE_LV2
            return visitor (strip.getNativeLv2Slot (slot), lane.nativeLv2Path[(size_t) slot],
                            lane.nativeLv2PluginId[(size_t) slot], lane.nativeLv2StateBase64[(size_t) slot],
                            ! strip.nativeLv2ReloadFailed (slot), false);
#else
            return false;
#endif
        case NativePluginFormat::Vst3:
#if DUSKSTUDIO_HAS_NATIVE_VST3
            return visitor (strip.getNativeVst3Slot (slot), lane.nativeVst3Path[(size_t) slot],
                            lane.nativeVst3PluginId[(size_t) slot], lane.nativeVst3StateBase64[(size_t) slot],
                            ! strip.nativeVst3ReloadFailed (slot), false);
#else
            return false;
#endif
        case NativePluginFormat::Au:
#if DUSKSTUDIO_HAS_NATIVE_AU
        {
            std::remove_reference_t<decltype (lane.nativeAuIdentifier[0])> noPluginId;
            return visitor (strip.getNativeAuSlot (slot), lane.nativeAuIdentifier[(size_t) slot],
                            noPluginId, lane.nativeAuStateBase64[(size_t) slot],
                            ! strip.nativeAuReloadFailed (slot), true);
        }
#else
            return false;
#endif
    }
    return false;
}

void AudioEngine::normalizeAcceptedNativePluginIdentity (int owner, NativePluginFormat format)
{
    visitNativePluginOwner (owner, format,
        [&] (auto& slot, auto& location, auto& pluginId, std::string& state, bool healthy, bool identifierOnly)
        {
            if (! healthy || ! slot.isLoaded()) return false;
            const auto liveLocation = identifierOnly ? slot.getPluginId() : slot.getPath();
            const auto livePluginId = identifierOnly ? std::string {} : slot.getPluginId();
            const auto record = [&] (const std::string& previousLocation, const std::string& previousId)
            {
                if (previousLocation == liveLocation && previousId == livePluginId) return false;
                // Repeated replacement beyond a load's slot budget remains conservatively dirty.
                if (pluginNormalizations.size() < kMaxPluginNormalizations)
                    pluginNormalizations.push_back ({ owner, format, slot.generation(), previousLocation,
                        previousId, liveLocation, livePluginId, state });
                location = liveLocation.c_str();
                pluginId = livePluginId.c_str();
                return true;
            };
            if constexpr (std::is_same_v<std::decay_t<decltype (location)>, std::string>)
                return record (location, pluginId);
            else
                return record (location.toStdString(), pluginId.toStdString());
        });
}

AudioEngine::PluginNormalizationBaseline AudioEngine::capturePluginNormalizationBaseline() const
{
    PluginNormalizationBaseline result;
    result.epoch = pluginNormalizationEpoch;
    result.sequence = pluginNormalizations.size();
    result.bindingSequence = midiBindingNormalizations.size();
    for (int track = 0; track < Session::kNumTracks; ++track)
        result.trackOwners[(size_t) track] = pluginNormalizationTrackOwner (track);
    return result;
}

// Apply the migration to the bindings this baseline held. A MIDI edit between
// the load and the first prepare must not become part of the saved baseline.
static void normalizeKnobBindings (nlohmann::ordered_json& root, MidiBindingTarget target,
                                   int targetIndex, const std::vector<int>& indices)
{
    if (indices.empty() || ! root.contains ("transport")) return;
    auto& transport = root["transport"];
    if (! transport.contains ("midi_bindings") || ! transport["midi_bindings"].is_array()) return;
    auto& rows = transport["midi_bindings"];
    for (auto it = rows.begin(); it != rows.end();)
    {
        const bool banked = target == MidiBindingTarget::TrackPluginParam && it->contains ("target")
            && (*it)["target"] == static_cast<int> (MidiBindingTarget::TrackPluginParamBank);
        MidiBinding binding;
        binding.target = banked ? MidiBindingTarget::TrackPluginParamBank : target;
        binding.targetIndex = banked ? targetIndex % Session::kBankSize : targetIndex;
        if (! it->contains ("target") || (*it)["target"] != static_cast<int> (binding.target)
            || ! it->contains ("target_idx") || (*it)["target_idx"] != binding.targetIndex
            || ! it->contains ("param_idx") || ! (*it)["param_idx"].is_number_integer())
        {
            ++it;
            continue;
        }
        const auto index = (*it)["param_idx"].get<std::uint64_t>();
        binding.paramIndex = index <= kMaxBindingParamIndex ? static_cast<int> (index) : -1;
        if (banked || it->contains ("vst3_parameter")) readPluginBindingParameters (*it, binding);
        if (! remapPluginParamBinding (binding, target, targetIndex, indices))
            it = rows.erase (it);
        else
        {
            if (banked) writeBankParamIndices (*it, binding);
            else (*it)["param_idx"] = binding.paramIndex;
            ++it;
        }
    }
    if (rows.empty()) transport.erase ("midi_bindings");
}

bool AudioEngine::normalizePluginBaseline (PluginNormalizationBaseline& baseline, std::string& json)
{
    if (baseline.epoch != pluginNormalizationEpoch
        || (baseline.sequence >= pluginNormalizations.size()
            && baseline.bindingSequence >= midiBindingNormalizations.size()))
        return false;
    auto parsed = nlohmann::ordered_json::parse (json, nullptr, false);
    if (! parsed.is_object()) return false;
    bool changed = false;
    for (size_t sequence = baseline.sequence; sequence < pluginNormalizations.size(); ++sequence)
    {
        const auto& receipt = pluginNormalizations[sequence];
        const bool current = visitNativePluginOwner (receipt.owner, receipt.format,
            [&] (auto& slot, const auto& location, const auto& pluginId, const std::string& state,
                  bool healthy, bool)
            {
                if (! healthy || ! slot.isLoaded() || slot.generation() != receipt.generation
                    || (receipt.format != NativePluginFormat::Builtin && state != receipt.state))
                    return false;
                if constexpr (std::is_same_v<std::decay_t<decltype (location)>, std::string>)
                    return location == receipt.location && pluginId == receipt.pluginId;
                else
                    return location.toStdString() == receipt.location && pluginId.toStdString() == receipt.pluginId;
            });
        if (! current) continue;
        nlohmann::ordered_json* node = nullptr;
        int targetIndex = 0;
        if (receipt.owner < Session::kNumTracks)
        {
            const auto row = std::find (baseline.trackOwners.begin(), baseline.trackOwners.end(), receipt.owner);
            if (row == baseline.trackOwners.end() || ! parsed.contains ("tracks") || ! parsed["tracks"].is_array()) continue;
            const auto index = static_cast<size_t> (row - baseline.trackOwners.begin());
            targetIndex = static_cast<int> (index);
            if (index < parsed["tracks"].size()) node = &parsed["tracks"][index];
        }
        else
        {
            const int lane = (receipt.owner - Session::kNumTracks) / AuxLaneParams::kMaxLanePlugins;
            targetIndex = lane;
            const int slot = (receipt.owner - Session::kNumTracks) % AuxLaneParams::kMaxLanePlugins;
            if (! parsed.contains ("aux_lanes") || ! parsed["aux_lanes"].is_array()
                || static_cast<size_t> (lane) >= parsed["aux_lanes"].size()) continue;
            auto& aux = parsed["aux_lanes"][(size_t) lane];
            if (aux.is_object() && aux.contains ("plugin_slots") && aux["plugin_slots"].is_array()
                && static_cast<size_t> (slot) < aux["plugin_slots"].size()) node = &aux["plugin_slots"][(size_t) slot];
        }
        if (node == nullptr || ! node->is_object()) continue;
        const char* locationKey = nullptr;
        const char* pluginKey = nullptr;
        const char* stateKey = nullptr;
        switch (receipt.format)
        {
            case NativePluginFormat::Builtin:
                locationKey = "builtin_id"; stateKey = "builtin_state"; break;
            case NativePluginFormat::Clap:
                locationKey = "native_clap_path"; pluginKey = "native_clap_plugin"; stateKey = "native_clap_state"; break;
            case NativePluginFormat::Lv2:
                locationKey = "native_lv2_path"; pluginKey = "native_lv2_plugin"; stateKey = "native_lv2_state"; break;
            case NativePluginFormat::Vst3:
                locationKey = "native_vst3_path"; pluginKey = "native_vst3_plugin"; stateKey = "native_vst3_state"; break;
            case NativePluginFormat::Au:
                locationKey = "native_au_identifier"; stateKey = "native_au_state"; break;
        }
        const auto matches = [&] (const char* key, const std::string& expected)
        {
            return node->contains (key) && (*node)[key].is_string() && (*node)[key].get<std::string>() == expected;
        };
        if (! matches (locationKey, receipt.oldLocation) || ! matches (stateKey, receipt.state)
            || (pluginKey != nullptr && ! matches (pluginKey, receipt.oldPluginId))) continue;
        (*node)[locationKey] = receipt.location;
        if (pluginKey != nullptr) (*node)[pluginKey] = receipt.pluginId;
        if (receipt.format == NativePluginFormat::Builtin)
        {
            (*node)[stateKey] = receipt.restoredBuiltinState;
            normalizeKnobBindings (parsed, receipt.owner < Session::kNumTracks
                ? MidiBindingTarget::TrackPluginParam : MidiBindingTarget::AuxPluginParam,
                targetIndex, receipt.knobIndices);
        }
        changed = true;
    }
    baseline.sequence = pluginNormalizations.size();
    if (parsed.contains ("transport") && parsed["transport"].is_object())
    {
        auto& transportState = parsed["transport"];
        if (transportState.contains ("midi_bindings") && transportState["midi_bindings"].is_array())
        {
            auto& bindings = transportState["midi_bindings"];
            for (size_t i = baseline.bindingSequence; i < midiBindingNormalizations.size(); ++i)
            {
                const auto& [before, after] = midiBindingNormalizations[i];
                // Another bank's built-in may have moved its knob after the
                // VST3 receipt was captured. Preserve that independent edit.
                const bool banked = before.target == MidiBindingTarget::TrackPluginParamBank;
                auto expected = writeMidiBinding<nlohmann::ordered_json> (before);
                if (banked) expected.erase ("param_idx_banks");
                const auto row = std::find_if (bindings.begin(), bindings.end(), [&] (const auto& candidate)
                {
                    if (! banked || ! candidate.contains ("param_idx_banks")) return candidate == expected;
                    auto original = candidate;
                    original.erase ("param_idx_banks");
                    return original == expected;
                });
                if (row == bindings.end()) continue;
                auto resolved = writeMidiBinding<nlohmann::ordered_json> (after);
                if (banked) (*row)["vst3_parameter_banks"] = std::move (resolved["vst3_parameter_banks"]);
                else *row = std::move (resolved);
                changed = true;
            }
        }
    }
    baseline.bindingSequence = midiBindingNormalizations.size();
    if (changed) json = parsed.dump (2, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
    return changed;
}

static_assert (AudioEngine::kPluginStateKinds == 5, "one token per hosting format: hosted, CLAP, LV2, VST3, AU");

std::size_t AudioEngine::pluginStateIndex (int owner, PluginStateKind kind) noexcept
{
    return static_cast<std::size_t> (owner) * kPluginStateKinds + static_cast<std::size_t> (kind);
}

PluginStateToken AudioEngine::livePluginState (int owner, PluginStateKind kind) const noexcept
{
    if (owner < Session::kNumTracks)
    {
        [[maybe_unused]] const auto& strip = stripStorage[(size_t) owner];
        switch (kind)
        {
            case PluginStateKind::Hosted:
                return pluginStateTokenOf (strip.getPluginSlot());
            case PluginStateKind::Clap:
#if DUSKSTUDIO_HAS_NATIVE_CLAP
                return pluginStateTokenOf (strip.getNativeClapSlot());
#else
                return {};
#endif
            case PluginStateKind::Lv2:
#if DUSKSTUDIO_HAS_NATIVE_LV2
                return pluginStateTokenOf (strip.getNativeLv2Slot());
#else
                return {};
#endif
            case PluginStateKind::Vst3:
#if DUSKSTUDIO_HAS_NATIVE_VST3
                return pluginStateTokenOf (strip.getNativeVst3Slot());
#else
                return {};
#endif
            case PluginStateKind::Au:
#if DUSKSTUDIO_HAS_NATIVE_AU
                return pluginStateTokenOf (strip.getNativeAuSlot());
#else
                return {};
#endif
        }
        return {};
    }
    const int lane = (owner - Session::kNumTracks) / AuxLaneParams::kMaxLanePlugins;
    [[maybe_unused]] const int slot = (owner - Session::kNumTracks) % AuxLaneParams::kMaxLanePlugins;
    if (lane >= Session::kNumAuxLanes) return {};
    [[maybe_unused]] const auto& strip = auxLaneStrips[(size_t) lane];
    switch (kind)
    {
        case PluginStateKind::Hosted:
            return pluginStateTokenOf (strip.getPluginSlot (slot));
        case PluginStateKind::Clap:
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            return pluginStateTokenOf (strip.getNativeClapSlot (slot));
#else
            return {};
#endif
        case PluginStateKind::Lv2:
#if DUSKSTUDIO_HAS_NATIVE_LV2
            return pluginStateTokenOf (strip.getNativeLv2Slot (slot));
#else
            return {};
#endif
        case PluginStateKind::Vst3:
#if DUSKSTUDIO_HAS_NATIVE_VST3
            return pluginStateTokenOf (strip.getNativeVst3Slot (slot));
#else
            return {};
#endif
        case PluginStateKind::Au:
#if DUSKSTUDIO_HAS_NATIVE_AU
            return pluginStateTokenOf (strip.getNativeAuSlot (slot));
#else
            return {};
#endif
    }
    return {};
}

AudioEngine::PluginStateTokens AudioEngine::livePluginStates() const noexcept
{
    PluginStateTokens tokens {};
    constexpr int owners = static_cast<int> (kPluginStateSlots / kPluginStateKinds);
    for (int owner = 0; owner < owners; ++owner)
        for (const auto kind : { PluginStateKind::Hosted, PluginStateKind::Clap, PluginStateKind::Lv2,
                                 PluginStateKind::Vst3, PluginStateKind::Au })
            tokens[pluginStateIndex (owner, kind)] = livePluginState (owner, kind);
    return tokens;
}

void AudioEngine::notePluginStateRestored (const PluginStateTokens& beforePrepare, int owner, PluginStateKind kind)
{
    // A pending restore exists only between a load and the prepare that takes
    // it, so a load produces at most one receipt per slot.
    if (pluginStateReceipts.size() >= kPluginStateSlots) return;
    const auto index = pluginStateIndex (owner, kind);
    pluginStateReceipts.push_back ({ index, beforePrepare[index].generation, livePluginState (owner, kind) });
}

void AudioEngine::normalizePluginStateBaseline (PluginStateBaseline& baseline) const noexcept
{
    baseline.adopt (pluginNormalizationEpoch, pluginStateReceipts);
}

bool AudioEngine::pluginStateChangedSince (const PluginStateBaseline& baseline) const noexcept
{
    return baseline.differsFrom (livePluginStates());
}

static bool builtinRemapsBindings (const std::vector<MidiBinding>& bindings, MidiBindingTarget target,
                                   int owner, const std::vector<int>& indices)
{
    if (indices.empty()) return false;
    for (const auto& binding : bindings)
    {
        auto mapped = binding;
        if (! remapPluginParamBinding (mapped, target, owner, indices)
            || mapped.paramIndex != binding.paramIndex || mapped.bankParamIndices != binding.bankParamIndices)
            return true;
    }
    return false;
}

bool trackMoveNeedsBindingMigration (const AudioEngine& engine, int stripIndex, int from, int to)
{
    const auto& session = engine.getSession();
    const auto& bindings = session.midiBindings.current();
    if (bindings.empty()) return false;
    const auto& strip = engine.getStrip (stripIndex);
    static constexpr auto target = MidiBindingTarget::TrackPluginParam;
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (strip.hasPendingNativeVst3Restore())
        for (const auto& binding : bindings)
            for (int owner : { from, to })
            {
                const auto* parameter = legacyVst3BindingAt (binding, target, owner);
                if (parameter != nullptr && *parameter && ! (*parameter)->id) return true;
            }
#endif
    if (! strip.hasPendingBuiltinRestore()) return false;
    const auto& saved = session.track (stripIndex);
    const auto indices = builtin::knobUnitParamIndices (saved.builtinUnitId,
                                                       decodeStoredStateBase64 (saved.builtinStateBase64).bytes);
    return builtinRemapsBindings (bindings, target, from, indices)
        || builtinRemapsBindings (bindings, target, to, indices);
}

bool canTransferMidiBindingsPreset (const AudioEngine& engine, const std::vector<MidiBinding>& bindings)
{
    if (bindings.empty()) return true;
    const auto conflicts = [&] (MidiBindingTarget target, int owner, const std::string& id, const std::string& state)
    {
        const auto indices = builtin::knobUnitParamIndices (id, decodeStoredStateBase64 (state).bytes);
        return builtinRemapsBindings (bindings, target, owner, indices);
    };
    const auto& session = engine.getSession();
    for (int track = 0; track < Session::kNumTracks; ++track)
    {
        if (! engine.getChannelStrip (track).hasPendingBuiltinRestore()) continue;
        const auto& saved = session.track (track);
        if (conflicts (MidiBindingTarget::TrackPluginParam, track, saved.builtinUnitId, saved.builtinStateBase64))
            return false;
    }
    for (int lane = 0; lane < Session::kNumAuxLanes; ++lane)
    {
        if (! engine.getAuxLaneStrip (lane).hasPendingBuiltinRestore (0)) continue;
        const auto& saved = session.auxLane (lane);
        if (conflicts (MidiBindingTarget::AuxPluginParam, lane, saved.builtinUnitId[0], saved.builtinStateBase64[0]))
            return false;
    }
    return true;
}

// A pending or failed restore keeps the old preset for Save. Its bindings
// must use the old indices too, or the next load will move them a second time.
void AudioEngine::acceptBuiltinRestore (int trackOrLane, int auxSlot,
                                        const std::vector<std::uint8_t>& state, bool deferred)
{
    const bool track = auxSlot < 0;
    auto& slot = track ? getChannelStrip (trackOrLane).getBuiltinSlot()
                       : getAuxLaneStrip (trackOrLane).getBuiltinSlot (auxSlot);
    auto& saved = track ? session.track (trackOrLane).builtinStateBase64
                        : session.auxLane (trackOrLane).builtinStateBase64[(size_t) auxSlot];
    const auto& unitId = slot.getPluginId();
    std::string accepted;
    if (! captureNativeState (slot, accepted, track ? "track built-in" : "aux built-in", trackOrLane)
        || accepted.empty() || accepted == saved)
        return;

    // An aux binding drives the lane's first slot only.
    auto knobIndices = auxSlot > 0 ? std::vector<int>() : builtin::knobUnitParamIndices (unitId, state);
    if (! knobIndices.empty())
    {
        const auto target = track ? MidiBindingTarget::TrackPluginParam : MidiBindingTarget::AuxPluginParam;
        session.midiBindings.mutate ([&] (std::vector<MidiBinding>& binds)
        {
            remapPluginParamBindings (binds, target, trackOrLane, knobIndices);
        });
    }
    if (deferred && pluginNormalizations.size() < kMaxPluginNormalizations)
    {
        const int owner = track ? pluginNormalizationTrackOwner (trackOrLane)
                                : pluginNormalizationAuxOwner (trackOrLane, auxSlot);
        pluginNormalizations.push_back ({ owner, NativePluginFormat::Builtin, slot.generation(),
            unitId, {}, unitId, {}, saved, accepted, std::move (knobIndices) });
    }
    saved = std::move (accepted);
}

#if DUSKSTUDIO_HAS_NATIVE_AU
void AudioEngine::deferTrackAudioUnit (int trackIndex, std::vector<std::uint8_t> state)
{
    auto& strip = getStrip (trackIndex);
    const auto& track = session.track (trackIndex);
    strip.unloadNativeClap();
    strip.unloadNativeLv2();
    strip.unloadNativeVst3();
    strip.unloadNativeMultisample();
    strip.unloadBuiltin();
    strip.setPendingNativeAu (track.nativeAuIdentifier, std::move (state));
}
#endif

void AudioEngine::consumePluginStateAfterLoad()
{
    ++pluginNormalizationEpoch;
    pluginNormalizations.clear();
    midiBindingNormalizations.clear();
    pluginStateReceipts.clear();
#if DUSKSTUDIO_HAS_MULTISAMPLE
    ++multisampleLoads->sessionGeneration;
    multisampleLoads->worker.cancelAll();
    multisampleLoads->pending.fill (false);
    multisampleLoads->restoreFailures.clear();
    for (auto& portable : multisampleLoads->portableRestores) portable.reset();
    for (auto& request : multisampleLoads->deferred) request.reset();
#endif
    // Mirror of publish: read the (just-deserialised) strings on each track
    // and re-instantiate the plugin in the live PluginSlot. Failures log
    // and continue rather than aborting the whole session load - a missing
    // plugin shouldn't lose the rest of the user's saved state. Failures
    // are captured in lastPluginLoadFailures so the UI can surface a
    // single summary AlertWindow listing every slot that fell back to
    // empty - silent fallback is the worst case (user thinks the saved
    // mix is intact but the plugin chain it depended on is gone).
    lastPluginLoadFailures.clear();

    auto pluginName = [this] (const std::optional<PluginDescriptor>& descriptor,
                              const juce::String& legacyXml) -> std::string
    {
        if (descriptor.has_value())
            return descriptor->name;
        PluginDescriptor converted;
        if (pluginManager.descriptorFromLegacyXml (legacyXml, converted))
            return converted.name;
        return "(unknown)";
    };

    auto pluginFormat = [this] (const std::optional<PluginDescriptor>& descriptor,
                                const juce::String& legacyXml) -> std::string
    {
        if (descriptor.has_value() && ! descriptor->formatName.empty())
            return descriptor->formatName;
        PluginDescriptor converted;
        if (pluginManager.descriptorFromLegacyXml (legacyXml, converted)
            && ! converted.formatName.empty())
            return converted.formatName;
        return "JUCE-hosted";
    };

#if DUSKSTUDIO_HAS_NATIVE_AU
    auto auName = [this] (const juce::String& identifier)
    {
        const auto id = identifier.toStdString();
        auto find = [&id] (const std::vector<PluginDescriptor>& rows)
        {
            for (const auto& row : rows)
                if (row.location == id)
                    return row.name;
            return std::string {};
        };
        auto name = find (pluginManager.getAuEffectDescriptions());
        if (name.empty()) name = find (pluginManager.getAuInstrumentDescriptions());
        return name.empty() ? id : name;
    };
#endif

    auto builtinName = [] (const std::string& unitId)
    {
        const auto* unit = builtin::findUnit (unitId);
        return unit != nullptr ? std::string (unit->name) : unitId;
    };

    auto rejectUnreadableTrackState = [&] (
        const DecodedStateBlob& state, ChannelStrip& strip,
        auto&& markRestoreFailed, const std::string& location,
        const auto& name, const char* format)
    {
        if (! state.unreadable)
            return false;

#if DUSKSTUDIO_HAS_MULTISAMPLE
        strip.getNativeMultisampleSlot().drainPendingLoads();
#endif
        const bool prepared = strip.isPrepared();
        if (prepared) suspendProcessing();
        const auto reason = hosting::enforceRestorePolicy (
            true, state.supplied, false, "encoded state is unreadable",
            state.encodedBytes, [&]
            {
                strip.unloadNativeClap();
                strip.unloadNativeLv2();
                strip.unloadNativeVst3();
                strip.unloadNativeAu();
                strip.unloadNativeMultisample();
                strip.unloadBuiltin();
            });
        if (prepared) resumeProcessing();
        markRestoreFailed();
        PluginLoadFailure failure;
        failure.location = location;
        if constexpr (std::is_same_v<std::decay_t<decltype (name)>, std::string>)
            failure.pluginName = name;
        else
            failure.pluginName = name.toStdString();
        failure.format = format;
        failure.reason = reason;
        lastPluginLoadFailures.push_back (std::move (failure));
        return true;
    };

    auto rejectUnreadableAuxState = [&] (
        const DecodedStateBlob& state, AuxLaneStrip& strip, int slotIndex,
        auto&& markRestoreFailed, const std::string& location,
        const auto& name, const char* format)
    {
        if (! state.unreadable)
            return false;

        const bool prepared = strip.isPrepared();
        if (prepared) suspendProcessing();
        const auto reason = hosting::enforceRestorePolicy (
            true, state.supplied, false, "encoded state is unreadable",
            state.encodedBytes, [&]
            {
                strip.unloadNativeClap (slotIndex);
                strip.unloadNativeLv2 (slotIndex);
                strip.unloadNativeVst3 (slotIndex);
                strip.unloadNativeAu (slotIndex);
                strip.unloadBuiltin (slotIndex);
            });
        if (prepared) resumeProcessing();
        markRestoreFailed();
        PluginLoadFailure failure;
        failure.location = location;
        if constexpr (std::is_same_v<std::decay_t<decltype (name)>, std::string>)
            failure.pluginName = name;
        else
            failure.pluginName = name.toStdString();
        failure.format = format;
        failure.reason = reason;
        lastPluginLoadFailures.push_back (std::move (failure));
        return true;
    };

    // A plug-in can stay loaded behind hardware for the crossfade. Older
    // sessions inferred the active side from the contents of the slot.
    const auto selectedMode = [] (const HardwareInsertParams& hw, int inferred) -> int
    {
        switch (hw.savedSelection)
        {
            case HardwareInsertParams::Selection::Hardware: return ChannelStrip::kInsertHardware;
            case HardwareInsertParams::Selection::Plugin:   return ChannelStrip::kInsertPlugin;
            case HardwareInsertParams::Selection::Empty:    return ChannelStrip::kInsertEmpty;
            case HardwareInsertParams::Selection::Automatic: break;
        }
        return inferred;
    };

    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& track = session.track (t);
        auto& strip = *strips[(size_t) t];
        auto& slot  = strip.getPluginSlot();
        const int trackMode = selectedMode (track.hardwareInsert, ChannelStrip::kInsertPlugin);

#if DUSKSTUDIO_HAS_NATIVE_AU
        migrateLegacyAuSlot (track.pluginDescriptor,
                             track.pluginLegacyDescriptionXml,
                             track.pluginStateBase64,
                             track.nativeAuIdentifier,
                             track.nativeAuStateBase64,
                             pluginManager);
#endif


        // Native CLAP insert (takes precedence over the JUCE plugin). load() needs the
        // sample rate: load directly when prepared (device running), else stash a
        // pending restore that ChannelStrip::prepare() consummates. Linux-only; on
        // other platforms the saved path is ignored (the strip restores empty) but
        // kept in the session model so a re-save round-trips it back to Linux.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        if (! track.nativeClapPath.empty())
        {
            slot.unload();
            strip.insertMode.store (trackMode, std::memory_order_release);

            auto decoded = decodeBase64Blob (track.nativeClapStateBase64, "track CLAP");
            const auto clapFile = dusk::fs::resolveSessionPluginPath (track.nativeClapPath);
            const auto clapName = hosting::nativePluginName (clapFile.u8string());
            if (rejectUnreadableTrackState (
                    decoded, strip, [&] { strip.markNativeClapRestoreFailed(); },
                    dusk::text::format ("Track %d", t + 1),
                    clapName, "CLAP"))
                continue;
            auto& blob = decoded.bytes;
            if (strip.isPrepared())
            {
                suspendProcessing();
                std::string err;
                const bool stateWasSupplied = ! blob.empty();
                const bool loaded = strip.loadNativeClap (
                    clapFile, err, track.nativeClapPluginId);
                bool stateAccepted = ! stateWasSupplied;
                if (loaded && stateWasSupplied)
                {
                    stateAccepted = strip.getNativeClapSlot().loadState (blob);
                    if (! stateAccepted) noteStateRejected ("track CLAP", t, blob.size());
                }
                const auto reason = hosting::enforceRestorePolicy (
                    loaded, stateWasSupplied, stateAccepted, err, blob.size(),
                    [&] { strip.unloadNativeClap(); });
                if (loaded && stateAccepted)
                    normalizeAcceptedNativePluginIdentity (pluginNormalizationTrackOwner (t), NativePluginFormat::Clap);
                resumeProcessing();
                if (! reason.empty())
                {
                    // A failed RESTORE is not a user removal - mark it so the save
                    // path keeps the persisted refs (loadNativeClap cleared the flag).
                    strip.markNativeClapRestoreFailed();
                    lastPluginLoadFailures.push_back ({
                        dusk::text::format ("Track %d", t + 1),
                        clapName, "CLAP", reason });
                }
            }
            else
            {
                // Not prepared -> no live audio; safe to clear carried-over native
                // hosts unfenced (the prepared path's loadNativeClap evicts them).
                strip.unloadNativeLv2();
                strip.unloadNativeVst3();
                strip.unloadNativeAu();
                strip.unloadNativeMultisample();
                strip.unloadBuiltin();
                strip.setPendingNativeClap (clapFile, std::move (blob), track.nativeClapPluginId);
            }
            continue;
        }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        if (! track.nativeLv2Path.empty())
        {
            slot.unload();
            strip.insertMode.store (trackMode, std::memory_order_release);

            auto decoded = decodeBase64Blob (track.nativeLv2StateBase64, "track LV2");
            const auto lv2File = dusk::fs::resolveSessionPluginPath (track.nativeLv2Path);
            if (rejectUnreadableTrackState (
                    decoded, strip, [&] { strip.markNativeLv2RestoreFailed(); },
                    dusk::text::format ("Track %d", t + 1),
                    lv2File.stem().u8string(), "LV2"))
                continue;
            auto& blob = decoded.bytes;
            if (strip.isPrepared())
            {
                suspendProcessing();
                std::string err;
                const bool stateWasSupplied = ! blob.empty();
                const bool loaded = strip.loadNativeLv2 (
                    lv2File, err, track.nativeLv2PluginId);
                bool stateAccepted = ! stateWasSupplied;
                if (loaded && stateWasSupplied)
                {
                    strip.getNativeLv2Slot().setStateDirectory (
                        lv2StateDirFor (lv2SessionRoot (session), session.lv2StateTagFor (t)));
                    stateAccepted = strip.getNativeLv2Slot().loadState (blob);
                    if (! stateAccepted) noteStateRejected ("track LV2", t, blob.size());
                }
                const auto reason = hosting::enforceRestorePolicy (
                    loaded, stateWasSupplied, stateAccepted, err, blob.size(),
                    [&] { strip.unloadNativeLv2(); });
                if (loaded && stateAccepted)
                    normalizeAcceptedNativePluginIdentity (pluginNormalizationTrackOwner (t), NativePluginFormat::Lv2);
                resumeProcessing();
                if (! reason.empty())
                {
                    strip.markNativeLv2RestoreFailed();   // keep refs - see the CLAP twin
                    lastPluginLoadFailures.push_back ({
                        dusk::text::format ("Track %d", t + 1),
                        lv2File.stem().u8string(), "LV2", reason });
                }
                else if (auto missing = hosting::missingFilesReason (strip.getNativeLv2Slot().missingStateFiles());
                         ! missing.empty())
                    lastPluginLoadFailures.push_back ({
                        dusk::text::format ("Track %d", t + 1),
                        lv2File.stem().u8string(), "LV2", std::move (missing), true });
            }
            else
            {
                strip.unloadNativeClap();   // see the CLAP pending branch above
                strip.unloadNativeVst3();
                strip.unloadNativeAu();
                strip.unloadNativeMultisample();
                strip.unloadBuiltin();
                strip.setPendingNativeLv2 (lv2File, std::move (blob), track.nativeLv2PluginId,
                                           lv2StateDirFor (lv2SessionRoot (session), session.lv2StateTagFor (t)));
            }
            continue;
        }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        if (! track.nativeVst3Path.empty())
        {
            slot.unload();
            strip.insertMode.store (trackMode, std::memory_order_release);

            auto decoded = decodeBase64Blob (track.nativeVst3StateBase64, "track VST3");
            const auto vst3File = dusk::fs::resolveSessionPluginPath (track.nativeVst3Path);
            const auto vst3Name = hosting::nativePluginName (vst3File.u8string());
            if (rejectUnreadableTrackState (
                    decoded, strip, [&] { strip.markNativeVst3RestoreFailed(); },
                    dusk::text::format ("Track %d", t + 1),
                    vst3Name, "VST3"))
                continue;
            auto& blob = decoded.bytes;
            if (strip.isPrepared())
            {
                suspendProcessing();
                std::string err;
                const bool stateWasSupplied = ! blob.empty();
                const bool loaded = strip.loadNativeVst3 (
                    vst3File, err, track.nativeVst3PluginId);
                bool stateAccepted = ! stateWasSupplied;
                if (loaded && stateWasSupplied)
                {
                    stateAccepted = strip.getNativeVst3Slot().loadState (blob);
                    if (! stateAccepted) noteStateRejected ("track VST3", t, blob.size());
                }
                const auto reason = hosting::enforceRestorePolicy (
                    loaded, stateWasSupplied, stateAccepted, err, blob.size(),
                    [&] { strip.unloadNativeVst3(); });
                if (loaded && stateAccepted)
                {
                    resolveLegacyVst3Bindings (session, MidiBindingTarget::TrackPluginParam, t, strip.getNativeVst3Slot());
                    normalizeAcceptedNativePluginIdentity (pluginNormalizationTrackOwner (t), NativePluginFormat::Vst3);
                }
                resumeProcessing();
                if (! reason.empty())
                {
                    strip.markNativeVst3RestoreFailed();   // keep refs - see the CLAP twin
                    lastPluginLoadFailures.push_back ({
                        dusk::text::format ("Track %d", t + 1),
                        vst3Name, "VST3", reason });
                }
            }
            else
            {
                strip.unloadNativeClap();   // see the CLAP pending branch above
                strip.unloadNativeLv2();
                strip.unloadNativeAu();
                strip.unloadNativeMultisample();
                strip.unloadBuiltin();
                strip.setPendingNativeVst3 (vst3File, std::move (blob), track.nativeVst3PluginId);
            }
            continue;
        }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        if (track.nativeAuIdentifier.isNotEmpty())
        {
            slot.unload();
            strip.insertMode.store (trackMode, std::memory_order_release);
            auto decoded = decodeBase64Blob (track.nativeAuStateBase64, "track Audio Unit");
            if (rejectUnreadableTrackState (
                    decoded, strip, [&] { strip.markNativeAuRestoreFailed(); },
                    dusk::text::format ("Track %d", t + 1),
                    auName (track.nativeAuIdentifier), "AU"))
                continue;
            auto& blob = decoded.bytes;
            if (strip.isPrepared())
            {
                suspendProcessing();
                std::string err;
                const bool stateWasSupplied = ! blob.empty();
                const bool loaded = strip.loadNativeAu (track.nativeAuIdentifier, err);
                bool stateAccepted = ! stateWasSupplied;
                if (loaded && stateWasSupplied)
                {
                    stateAccepted = strip.getNativeAuSlot().loadState (blob);
                    if (! stateAccepted) noteStateRejected ("track AU", t, blob.size());
                }
                const auto reason = hosting::enforceRestorePolicy (
                    loaded, stateWasSupplied, stateAccepted, err, blob.size(),
                    [&] { strip.unloadNativeAu(); });
                if (loaded && stateAccepted)
                    normalizeAcceptedNativePluginIdentity (pluginNormalizationTrackOwner (t), NativePluginFormat::Au);
                resumeProcessing();
                if (! reason.empty())
                {
                    strip.markNativeAuRestoreFailed();
                    lastPluginLoadFailures.push_back ({
                        dusk::text::format ("Track %d", t + 1),
                        auName (track.nativeAuIdentifier), "AU", reason });
                }
            }
            else
                deferTrackAudioUnit (t, std::move (blob));
            continue;
        }
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
        migrateLegacyMultisampleTrack (track, pluginManager);
        if (track.nativeMultisamplePath.isNotEmpty() || track.nativeMultisampleLocator)
        {
            slot.unload();
            strip.insertMode.store (trackMode, std::memory_order_release);

            auto decoded = decodeBase64Blob (
                track.nativeMultisampleStateBase64, "track multisample");
            const juce::File soundfont (track.nativeMultisamplePath);
            if (rejectUnreadableTrackState (
                    decoded, strip,
                    [&] { strip.markNativeMultisampleRestoreFailed(); },
                    dusk::text::format ("Track %d", t + 1),
                    soundfont.getFileNameWithoutExtension(), "multisample"))
                continue;
            strip.getNativeMultisampleSlot().prepareReplacement();
            suspendProcessing();
            auto outgoing = strip.getNativeMultisampleSlot().detach();
            strip.unloadNativeClap();
            strip.unloadNativeLv2();
            strip.unloadNativeVst3();
            strip.unloadNativeAu();
            strip.unloadBuiltin();
            resumeProcessing();
            strip.markNativeMultisampleRestoreFailed();
            requestNativeMultisampleLoad (t,
                std::filesystem::u8path (track.nativeMultisamplePath.toStdString()),
                track.nativeMultisampleLocator, {}, -1, true, std::move (decoded.bytes));
            continue;
        }
#endif

        if (! track.builtinUnitId.empty())
        {
            slot.unload();
            strip.insertMode.store (trackMode, std::memory_order_release);

            auto decoded = decodeBase64Blob (track.builtinStateBase64, "track built-in");
            const auto unitId = track.builtinUnitId;
            if (rejectUnreadableTrackState (
                    decoded, strip, [&] { strip.markBuiltinRestoreFailed(); },
                    dusk::text::format ("Track %d", t + 1),
                    builtinName (unitId), "built-in"))
                continue;
            auto& blob = decoded.bytes;
            if (strip.isPrepared())
            {
                suspendProcessing();
                std::string err;
                const bool stateWasSupplied = ! blob.empty();
                const bool loaded = strip.loadBuiltin (unitId, err);
                bool stateAccepted = ! stateWasSupplied;
                if (loaded && stateWasSupplied)
                {
                    stateAccepted = strip.getBuiltinSlot().loadState (blob);
                    if (! stateAccepted) noteStateRejected ("track built-in", t, blob.size());
                }
                const auto reason = hosting::enforceRestorePolicy (
                    loaded, stateWasSupplied, stateAccepted, err, blob.size(),
                    [&] { strip.unloadBuiltin(); });
                if (reason.empty()) acceptBuiltinRestore (t, -1, blob, false);
                resumeProcessing();
                if (! reason.empty())
                {
                    strip.markBuiltinRestoreFailed();   // keep refs - see the CLAP twin
                    lastPluginLoadFailures.push_back ({
                        dusk::text::format ("Track %d", t + 1),
                        builtinName (unitId), "built-in", reason });
                }
            }
            else
            {
                strip.unloadNativeClap();   // see the CLAP pending branch above
                strip.unloadNativeLv2();
                strip.unloadNativeVst3();
                strip.unloadNativeAu();
                strip.unloadNativeMultisample();
                strip.setPendingBuiltin (unitId, std::move (blob));
            }
            continue;
        }

        // No native host in this session for this strip - tear down any native
        // instance carried over from the previously-loaded session before the JUCE
        // restore below (unload destroys the instance, so fence it when live).
        if (strip.isNativeClapLoaded() || strip.isNativeLv2Loaded() || strip.isNativeVst3Loaded()
            || strip.isNativeAuLoaded()
            || strip.isNativeMultisampleLoaded()
            || strip.isBuiltinLoaded())
        {
#if DUSKSTUDIO_HAS_MULTISAMPLE
            // Join the soundfont loader BEFORE the gate parks the audio thread -
            // the slot teardown below joins it anyway, and a GM bank takes seconds.
            strip.getNativeMultisampleSlot().drainPendingLoads();
#endif
            suspendProcessing();
            strip.unloadNativeClap();
            strip.unloadNativeLv2();
            strip.unloadNativeVst3();
            strip.unloadNativeAu();
            strip.unloadNativeMultisample();
            strip.unloadBuiltin();
            resumeProcessing();
        }
        else
        {
            strip.unloadNativeClap();   // no live instance: just clears any stale pending
            strip.unloadNativeLv2();
            strip.unloadNativeVst3();
            strip.unloadNativeAu();
            strip.unloadNativeMultisample();
            strip.unloadBuiltin();
        }

        if (! track.pluginDescriptor.has_value()
            && track.pluginLegacyDescriptionXml.isEmpty())
        {
            slot.unload();   // session has no plugin here - clear any carried over from the prior one
            const bool enabled = track.hardwareInsert.enabled.load (std::memory_order_relaxed);
            strip.insertMode.store (selectedMode (track.hardwareInsert,
                enabled ? ChannelStrip::kInsertHardware : ChannelStrip::kInsertEmpty), std::memory_order_release);
            continue;
        }
        strip.insertMode.store (trackMode, std::memory_order_release);
        juce::String error;
        if (! slot.restoreFromSavedState (track.pluginDescriptor,
                                          track.pluginLegacyDescriptionXml,
                                          track.pluginStateBase64, error))
        {
            DBG ("AudioEngine: failed to restore plugin on track " << (t + 1)
                  << ": " << error);
            lastPluginLoadFailures.push_back ({
                dusk::text::format ("Track %d", t + 1),
                pluginName (track.pluginDescriptor,
                            track.pluginLegacyDescriptionXml),
                pluginFormat (track.pluginDescriptor,
                              track.pluginLegacyDescriptionXml),
                error.isNotEmpty() ? error.toStdString()
                                   : "plug-in restore failed without a diagnostic" });
        }
        track.pluginDescriptor = slot.getDescriptorForSave (0);
        track.pluginLegacyDescriptionXml = slot.getLegacyDescriptionXmlForSave();
    }
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
    {
        auto& lane = session.auxLane (a);
        for (int s = 0; s < AuxLaneParams::kMaxLanePlugins; ++s)
        {
            auto& strip = auxLaneStrips[(size_t) a];
            auto& slot  = strip.getPluginSlot (s);
            auto& hardware = lane.hardwareInserts[(size_t) s];
            const int auxMode = selectedMode (hardware, AuxLaneStrip::kInsertPlugin);

#if DUSKSTUDIO_HAS_NATIVE_AU
            migrateLegacyAuSlot (lane.pluginDescriptor[(size_t) s],
                                 lane.pluginLegacyDescriptionXml[(size_t) s],
                                 lane.pluginStateBase64[(size_t) s],
                                 lane.nativeAuIdentifier[(size_t) s],
                                 lane.nativeAuStateBase64[(size_t) s],
                                 pluginManager);
#endif


            // Native CLAP slot (takes precedence over the JUCE plugin). load() needs
            // the sample rate: load directly when the engine is already prepared (a
            // session opened while the device runs), else stash a pending restore that
            // AuxLaneStrip::prepare() consummates when the SR is known. Linux-only;
            // elsewhere the saved path is ignored but preserved in the session model.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            if (lane.nativeClapPath[(size_t) s].isNotEmpty())
            {
                slot.unload();   // ensure no JUCE plugin lingers in this slot
                strip.insertMode[(size_t) s].store (auxMode, std::memory_order_release);

                auto decoded = decodeBase64Blob (
                    lane.nativeClapStateBase64[(size_t) s], "aux CLAP");
                const juce::File clapFile (lane.nativeClapPath[(size_t) s]);
                if (rejectUnreadableAuxState (
                        decoded, strip, s,
                        [&] { strip.markNativeClapRestoreFailed (s); },
                        dusk::text::format ("Aux %d slot %d", a + 1, s + 1),
                        clapFile.getFileNameWithoutExtension(), "CLAP"))
                    continue;
                auto& blob = decoded.bytes;
                if (strip.isPrepared())
                {
                    suspendProcessing();   // load is not RT-safe; fence the audio thread
                    std::string err;
                    const bool stateWasSupplied = ! blob.empty();
                    const bool loaded = strip.loadNativeClap (
                        s, clapFile, err, lane.nativeClapPluginId[(size_t) s]);
                    bool stateAccepted = ! stateWasSupplied;
                    if (loaded && stateWasSupplied)
                    {
                        stateAccepted = strip.getNativeClapSlot (s).loadState (blob);
                        if (! stateAccepted)
                            noteStateRejected ("aux CLAP", s, blob.size(), a);
                    }
                    const auto reason = hosting::enforceRestorePolicy (
                        loaded, stateWasSupplied, stateAccepted, err, blob.size(),
                        [&] { strip.unloadNativeClap (s); });
                    if (loaded && stateAccepted)
                        normalizeAcceptedNativePluginIdentity (pluginNormalizationAuxOwner (a, s), NativePluginFormat::Clap);
                    resumeProcessing();
                    if (! reason.empty())
                    {
                        strip.markNativeClapRestoreFailed (s);   // keep refs - restore, not removal
                        lastPluginLoadFailures.push_back ({
                            dusk::text::format ("Aux %d slot %d", a + 1, s + 1),
                            clapFile.getFileNameWithoutExtension().toStdString(), "CLAP", reason });
                    }
                }
                else
                {
                    // Not prepared -> no live audio; clear carried-over native hosts unfenced.
                    strip.unloadNativeLv2 (s);
                    strip.unloadNativeVst3 (s);
                    strip.unloadNativeAu (s);
                    strip.unloadBuiltin (s);
                    strip.setPendingNativeClap (s, clapFile, std::move (blob),
                                                lane.nativeClapPluginId[(size_t) s]);
                }
                continue;   // native handled - skip the JUCE restore for this slot
            }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
            if (! lane.nativeLv2Path[(size_t) s].empty())
            {
                slot.unload();
                strip.insertMode[(size_t) s].store (auxMode, std::memory_order_release);

                auto decoded = decodeBase64Blob (
                    lane.nativeLv2StateBase64[(size_t) s], "aux LV2");
                const auto lv2File = dusk::fs::resolveSessionPluginPath (lane.nativeLv2Path[(size_t) s]);
                if (rejectUnreadableAuxState (
                        decoded, strip, s,
                        [&] { strip.markNativeLv2RestoreFailed (s); },
                        dusk::text::format ("Aux %d slot %d", a + 1, s + 1),
                        lv2File.stem().u8string(), "LV2"))
                    continue;
                auto& blob = decoded.bytes;
                if (strip.isPrepared())
                {
                    suspendProcessing();   // load is not RT-safe; fence the audio thread
                    std::string err;
                    const bool stateWasSupplied = ! blob.empty();
                    const bool loaded = strip.loadNativeLv2 (
                        s, lv2File, err, lane.nativeLv2PluginId[(size_t) s]);
                    bool stateAccepted = ! stateWasSupplied;
                    if (loaded && stateWasSupplied)
                    {
                        strip.getNativeLv2Slot (s).setStateDirectory (
                            lv2StateDirFor (lv2SessionRoot (session), lv2AuxStateTag (a, s)));
                        stateAccepted = strip.getNativeLv2Slot (s).loadState (blob);
                        if (! stateAccepted)
                            noteStateRejected ("aux LV2", s, blob.size(), a);
                    }
                    const auto reason = hosting::enforceRestorePolicy (
                        loaded, stateWasSupplied, stateAccepted, err, blob.size(),
                        [&] { strip.unloadNativeLv2 (s); });
                    if (loaded && stateAccepted)
                        normalizeAcceptedNativePluginIdentity (pluginNormalizationAuxOwner (a, s), NativePluginFormat::Lv2);
                    resumeProcessing();
                    if (! reason.empty())
                    {
                        strip.markNativeLv2RestoreFailed (s);   // keep refs - restore, not removal
                        lastPluginLoadFailures.push_back ({
                            dusk::text::format ("Aux %d slot %d", a + 1, s + 1),
                            lv2File.stem().u8string(), "LV2", reason });
                    }
                    else if (auto missing = hosting::missingFilesReason (strip.getNativeLv2Slot (s).missingStateFiles());
                             ! missing.empty())
                        lastPluginLoadFailures.push_back ({
                            dusk::text::format ("Aux %d slot %d", a + 1, s + 1),
                            lv2File.stem().u8string(), "LV2", std::move (missing), true });
                }
                else
                {
                    strip.unloadNativeClap (s);   // see the CLAP pending branch above
                    strip.unloadNativeVst3 (s);
                    strip.unloadNativeAu (s);
                    strip.unloadBuiltin (s);
                    strip.setPendingNativeLv2 (s, lv2File, std::move (blob),
                                               lane.nativeLv2PluginId[(size_t) s],
                                               lv2StateDirFor (lv2SessionRoot (session), lv2AuxStateTag (a, s)));
                }
                continue;   // native handled - skip the JUCE restore for this slot
            }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
            if (lane.nativeVst3Path[(size_t) s].isNotEmpty())
            {
                slot.unload();
                strip.insertMode[(size_t) s].store (auxMode, std::memory_order_release);

                auto decoded = decodeBase64Blob (
                    lane.nativeVst3StateBase64[(size_t) s], "aux VST3");
                const juce::File vst3File (lane.nativeVst3Path[(size_t) s]);
                if (rejectUnreadableAuxState (
                        decoded, strip, s,
                        [&] { strip.markNativeVst3RestoreFailed (s); },
                        dusk::text::format ("Aux %d slot %d", a + 1, s + 1),
                        vst3File.getFileNameWithoutExtension(), "VST3"))
                    continue;
                auto& blob = decoded.bytes;
                if (strip.isPrepared())
                {
                    suspendProcessing();   // load is not RT-safe; fence the audio thread
                    std::string err;
                    const bool stateWasSupplied = ! blob.empty();
                    const bool loaded = strip.loadNativeVst3 (
                        s, vst3File, err, lane.nativeVst3PluginId[(size_t) s]);
                    bool stateAccepted = ! stateWasSupplied;
                    if (loaded && stateWasSupplied)
                    {
                        stateAccepted = strip.getNativeVst3Slot (s).loadState (blob);
                        if (! stateAccepted)
                            noteStateRejected ("aux VST3", s, blob.size(), a);
                    }
                    const auto reason = hosting::enforceRestorePolicy (
                        loaded, stateWasSupplied, stateAccepted, err, blob.size(),
                        [&] { strip.unloadNativeVst3 (s); });
                    if (loaded && stateAccepted)
                    {
                        if (s == 0)
                            resolveLegacyVst3Bindings (session, MidiBindingTarget::AuxPluginParam, a, strip.getNativeVst3Slot (s));
                        normalizeAcceptedNativePluginIdentity (pluginNormalizationAuxOwner (a, s), NativePluginFormat::Vst3);
                    }
                    resumeProcessing();
                    if (! reason.empty())
                    {
                        strip.markNativeVst3RestoreFailed (s);   // keep refs - restore, not removal
                        lastPluginLoadFailures.push_back ({
                            dusk::text::format ("Aux %d slot %d", a + 1, s + 1),
                            vst3File.getFileNameWithoutExtension().toStdString(), "VST3", reason });
                    }
                }
                else
                {
                    strip.unloadNativeClap (s);   // see the CLAP pending branch above
                    strip.unloadNativeLv2 (s);
                    strip.unloadNativeAu (s);
                    strip.unloadBuiltin (s);
                    strip.setPendingNativeVst3 (s, vst3File, std::move (blob),
                                                lane.nativeVst3PluginId[(size_t) s]);
                }
                continue;   // native handled - skip the JUCE restore for this slot
            }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
            if (lane.nativeAuIdentifier[(size_t) s].isNotEmpty())
            {
                slot.unload();
                strip.insertMode[(size_t) s].store (
                    auxMode, std::memory_order_release);
                auto decoded = decodeBase64Blob (
                    lane.nativeAuStateBase64[(size_t) s], "aux Audio Unit");
                const auto identifier = lane.nativeAuIdentifier[(size_t) s];
                if (rejectUnreadableAuxState (
                        decoded, strip, s,
                        [&] { strip.markNativeAuRestoreFailed (s); },
                        dusk::text::format ("Aux %d slot %d", a + 1, s + 1),
                        auName (identifier), "AU"))
                    continue;
                auto& blob = decoded.bytes;
                if (strip.isPrepared())
                {
                    suspendProcessing();
                    std::string err;
                    const bool stateWasSupplied = ! blob.empty();
                    const bool loaded = strip.loadNativeAu (s, identifier, err);
                    bool stateAccepted = ! stateWasSupplied;
                    if (loaded && stateWasSupplied)
                    {
                        stateAccepted = strip.getNativeAuSlot (s).loadState (blob);
                        if (! stateAccepted)
                            noteStateRejected ("aux AU", s, blob.size(), a);
                    }
                    const auto reason = hosting::enforceRestorePolicy (
                        loaded, stateWasSupplied, stateAccepted, err, blob.size(),
                        [&] { strip.unloadNativeAu (s); });
                    if (loaded && stateAccepted)
                        normalizeAcceptedNativePluginIdentity (pluginNormalizationAuxOwner (a, s), NativePluginFormat::Au);
                    resumeProcessing();
                    if (! reason.empty())
                    {
                        strip.markNativeAuRestoreFailed (s);
                        lastPluginLoadFailures.push_back ({
                            dusk::text::format ("Aux %d slot %d", a + 1, s + 1),
                            auName (identifier), "AU", reason });
                    }
                }
                else
                {
                    strip.unloadNativeClap (s);
                    strip.unloadNativeLv2 (s);
                    strip.unloadNativeVst3 (s);
                    strip.unloadBuiltin (s);
                    strip.setPendingNativeAu (s, identifier, std::move (blob));
                }
                continue;
            }
#endif

            if (! lane.builtinUnitId[(size_t) s].empty())
            {
                slot.unload();
                strip.insertMode[(size_t) s].store (
                    auxMode, std::memory_order_release);
                auto decoded = decodeBase64Blob (
                    lane.builtinStateBase64[(size_t) s], "aux built-in");
                const auto unitId = lane.builtinUnitId[(size_t) s];
                if (rejectUnreadableAuxState (
                        decoded, strip, s,
                        [&] { strip.markBuiltinRestoreFailed (s); },
                        dusk::text::format ("Aux %d slot %d", a + 1, s + 1),
                        builtinName (unitId), "built-in"))
                    continue;
                auto& blob = decoded.bytes;
                if (strip.isPrepared())
                {
                    suspendProcessing();
                    std::string err;
                    const bool stateWasSupplied = ! blob.empty();
                    const bool loaded = strip.loadBuiltin (s, unitId, err);
                    bool stateAccepted = ! stateWasSupplied;
                    if (loaded && stateWasSupplied)
                    {
                        stateAccepted = strip.getBuiltinSlot (s).loadState (blob);
                        if (! stateAccepted)
                            noteStateRejected ("aux built-in", s, blob.size(), a);
                    }
                    const auto reason = hosting::enforceRestorePolicy (
                        loaded, stateWasSupplied, stateAccepted, err, blob.size(),
                        [&] { strip.unloadBuiltin (s); });
                    if (reason.empty()) acceptBuiltinRestore (a, s, blob, false);
                    resumeProcessing();
                    if (! reason.empty())
                    {
                        strip.markBuiltinRestoreFailed (s);
                        lastPluginLoadFailures.push_back ({
                            dusk::text::format ("Aux %d slot %d", a + 1, s + 1),
                            builtinName (unitId), "built-in", reason });
                    }
                }
                else
                {
                    strip.unloadNativeClap (s);
                    strip.unloadNativeLv2 (s);
                    strip.unloadNativeVst3 (s);
                    strip.unloadNativeAu (s);
                    strip.setPendingBuiltin (s, unitId, std::move (blob));
                }
                continue;
            }

            // No native host for this slot - tear down any instance carried over from
            // the previous session before the JUCE restore (fence when live).
            if (strip.isNativeClapLoaded (s) || strip.isNativeLv2Loaded (s)
                || strip.isNativeVst3Loaded (s) || strip.isNativeAuLoaded (s)
                || strip.isBuiltinLoaded (s))
            {
                suspendProcessing();
                strip.unloadNativeClap (s);
                strip.unloadNativeLv2 (s);
                strip.unloadNativeVst3 (s);
                strip.unloadNativeAu (s);
                strip.unloadBuiltin (s);
                resumeProcessing();
            }
            else
            {
                strip.unloadNativeClap (s);   // clears any stale pending restore
                strip.unloadNativeLv2 (s);
                strip.unloadNativeVst3 (s);
                strip.unloadNativeAu (s);
                strip.unloadBuiltin (s);
            }

            auto& descriptor = lane.pluginDescriptor[(size_t) s];
            auto& legacyXml = lane.pluginLegacyDescriptionXml[(size_t) s];
            if (! descriptor.has_value() && legacyXml.isEmpty())
            {
                // No plugin in this slot - unload any instance left from the
                // prior session and route around it (or through the hardware
                // insert when this slot is in HW mode).
                slot.unload();
                const bool enabled = hardware.enabled.load (std::memory_order_relaxed);
                strip.insertMode[(size_t) s].store (selectedMode (hardware,
                    enabled ? AuxLaneStrip::kInsertHardware : AuxLaneStrip::kInsertEmpty), std::memory_order_release);
                continue;
            }
            strip.insertMode[(size_t) s].store (auxMode, std::memory_order_release);
            juce::String error;
            if (! slot.restoreFromSavedState (descriptor, legacyXml,
                                              lane.pluginStateBase64[(size_t) s], error))
            {
                DBG ("AudioEngine: failed to restore plugin on aux lane " << (a + 1)
                      << " slot " << (s + 1) << ": " << error);
                lastPluginLoadFailures.push_back ({
                    dusk::text::format ("Aux %d / slot %d", a + 1, s + 1),
                    pluginName (descriptor, legacyXml),
                    pluginFormat (descriptor, legacyXml),
                    error.isNotEmpty() ? error.toStdString()
                                       : "plug-in restore failed without a diagnostic" });
            }
            descriptor = slot.getDescriptorForSave (0);
            legacyXml = slot.getLegacyDescriptionXmlForSave();
        }
    }
    captureInsertSelections (*this);
    // Every restore above has returned; one the device prepare completes
    // later arrives as a receipt.
    pluginStateCapture = { pluginNormalizationEpoch, pluginStateReceipts.size(), livePluginStates(), {} };
}

void AudioEngine::audioDeviceAboutToStart (device::IODevice* device)
{
    deviceLifecycleDepth.fetch_add (1, std::memory_order_acq_rel);
    struct LifecycleGuard
    {
        std::atomic<unsigned>& depth;
        ~LifecycleGuard() { depth.fetch_sub (1, std::memory_order_release); }
    } lifecycle { deviceLifecycleDepth };
    finishPendingDeviceStop();
    // Mark that a live device is present so the next
    // onDeviceManagerChanged observing a null current device can
    // distinguish hot-unplug from steady-state "device was never up".
    // Release ordering so the message-thread reader in
    // onDeviceManagerChanged sees the bump before it inspects
    // getCurrentDevice().
    hadLiveDevice_.store (true, std::memory_order_release);

    // Baseline the readout to the device's CURRENT xrun count, not 0: a reused
    // device object can carry the previous session's count into aboutToStart
    // (it resets its own counter slightly later, in start()), and other backends
    // give no such guarantee. Subtracting the live count makes getBackendXRunCount
    // report only xruns accrued from here on.
    backendXrunBaseline.store (device->getXRunCount(), std::memory_order_relaxed);

    // Detect the silent-failure mode where a per-device ALSA name resolves
    // to 0 active output channels (PipeWire's ALSA shim does this for the
    // surround/front entries - JUCE accepts the asymmetric setup, the
    // engine writes the master mix to a non-existent destination, and the
    // user gets silence with no error). Loud stderr line + a flag the UI
    // surfaces so the failure is visible instead of mysterious.
    const int activeIn  = device->getActiveInputChannels().count();
    const int activeOut = device->getActiveOutputChannels().count();
    if (activeOut <= 0)
    {
        auto* dt = deviceManager.getCurrentDeviceType();
        const std::string devName  = device->getName();
        const std::string typeName = dt != nullptr ? dt->getTypeName() : std::string();
        std::fprintf (stderr,
                      "[Dusk Studio/AudioEngine] WARNING: device \"%s\" (type %s) opened with "
                      "0 output channels (in=%d). Engine output will be silent. Pick a "
                      "different device - \"Default ALSA Output\" or another backend - or "
                      "stop PipeWire if you want raw ALSA on this interface.\n",
                      devName.c_str(), typeName.c_str(), activeIn);
        usableOutputs.store (false, std::memory_order_relaxed);
    }
    else
    {
        usableOutputs.store (true, std::memory_order_relaxed);
    }

    // Publish the capture width for the arm gate. A track whose input is past
    // this width is the silent counterpart of the zero-output case above:
    // recording rolls, writes nothing, and says nothing. Session refuses to arm
    // such a track, and any track already armed loses its arm here so ARM
    // cannot stay lit over a device that can no longer feed it.
    session.deviceCaptureChannels.store (activeIn, std::memory_order_relaxed);
    if (const int disarmed = session.disarmAudioTracksWithoutInput(); disarmed > 0)
        std::fprintf (stderr,
                      "[Dusk Studio/AudioEngine] device \"%s\" has %d input channel(s); "
                      "disarmed %d audio track(s) whose input it does not offer.\n",
                      device->getName().c_str(), activeIn, disarmed);

    // Reset every MIDI collector with the current sample rate so it can
    // convert the MIDI thread's millisecond timestamps into per-block sample
    // positions. Without this, the first drain would emit garbage timestamps.
    // Safe to call here - the audio callback hasn't fired yet for this open.
    midiIn.resetCollectors (device->getCurrentSampleRate());

    lastDeviceSampleRate.store (device->getCurrentSampleRate(), std::memory_order_relaxed);
    prepareForSelfTest (device->getCurrentSampleRate(),
                         device->getCurrentBufferSizeSamples());

    // The callback waits on the strip-DSP workers every block, so they keep
    // the device thread's deadline too (on macOS its audio workgroup).
    suspendProcessing();
    workerPool.quiesce();
    workerPool.setDeviceDeadline (device->getCurrentSampleRate(),
                                  device->getCurrentBufferSizeSamples(), device->getName());
    resumeProcessing();
}

void AudioEngine::stageTestMidiInjection (int inputIdx, dusk::MidiBuffer events)
{
    // SPSC: wait for any previously staged buffer to be consumed before we
    // touch testInjectMidi. The synchronous self-test caller drives the
    // audio callback after every stage, so this normally observes false on
    // the first load - the bounded spin is just defensive against future
    // callers that forget to pump the callback between stages. Bound it
    // so a misuse can't hang the message thread; on timeout we drop the
    // pending buffer (the test will surface the dropped injection as a
    // failure rather than freezing the UI).
    constexpr int kMaxYieldIterations = 5000;
    for (int n = 0; n < kMaxYieldIterations
                     && testInjectReady.load (std::memory_order_acquire); ++n)
        std::this_thread::yield();
    // If the audio thread still holds the slot after the bounded spin,
    // bail without swapping - touching testInjectMidi while the audio
    // thread is mid-read races on the MidiBuffer state. The dropped
    // injection surfaces as a test failure; that's strictly better than
    // a release-build data race.
    if (testInjectReady.load (std::memory_order_acquire))
    {
        testInjectDropped.fetch_add (1, std::memory_order_relaxed);
        jassertfalse;
        return;
    }

    testInjectMidi = std::move (events);
    testInjectInputIdx.store (inputIdx, std::memory_order_relaxed);
    testInjectReady.store (true, std::memory_order_release);
}

void AudioEngine::setTrackMidiCapacityForTest (int trackIndex, std::size_t bytes)
{
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks)
        return;
    suspendProcessing();
    perTrackMidi[(size_t) trackIndex].clear();
    perTrackMidi[(size_t) trackIndex].reserveBytes (bytes);
    resumeProcessing();
}

void AudioEngine::prepareForSelfTest (double sr, int bs)
{
    finishPendingDeviceStop();
    // Must run on the message thread. The function mutates shared DSP
    // state (every strip's prepare, every smoother reset, every scratch
    // buffer resize) without locks. If a future caller invokes this
    // from another thread while the audio callback is live, the audio
    // thread reads half-prepared state and corrupts buffers silently.
    // The existing call paths (audioDeviceAboutToStart, BounceEngine,
    // DuskStudioApp startup, AudioPipelineSelfTest) all run here; assert
    // catches a future caller that gets this wrong.
    jassert (juce::MessageManager::existsAndIsCurrentThread());

    // Gate the audio callback out for the whole re-prepare, then drain worker
    // lanes. The gate makes the no-concurrent-callback invariant ENFORCED
    // rather than assumed: any callback that still fires (a backend whose stop
    // didn't join, a force-killed I/O thread's sibling, a path nobody
    // enumerated) emits one silent buffer instead of racing the resizes and
    // plugin prepareToPlay calls below. Quiesce then covers lanes orphaned by
    // a force-killed dispatcher (they don't go through the gate).
    suspendProcessing();
    workerPool.quiesce();
    struct ResumeGuard
    {
        AudioEngine& e;
        ~ResumeGuard() { e.resumeProcessing(); }
    };
    const ResumeGuard resumeGuard { *this };

    for (auto& edges : midiButtonEdges) edges.reset();
    pickupSnapshotKey = nullptr;
    for (std::size_t track = 0; track < midiDeferredPedals.size(); ++track)
        if (std::any_of (midiDeferredPedals[track].lanes.begin(), midiDeferredPedals[track].lanes.end(),
                         [] (auto lanes) { return lanes != 0; }))
            midiChaseAfterDrop[track] = true;
    midiDeferredPedals = {};
    justPrepared = true;

    // A finished render's cancel flag dies with its BounceEngine, and only the
    // next callback would clear the pointer; a slot processed directly before
    // then must not wait on it.
    setNativeInsertsOfflineRender (false, nullptr);

    // A re-prepare invalidates an armed realtime bounce: its capture
    // scratches were sized for the old block, so a grown one would overrun
    // them from the audio thread (the mixL guard tracks the NEW size and
    // passes). The gate above guarantees no callback is mid-sink-loop; kill
    // the arming here and let the bounce worker fail the render cleanly.
    {
        const std::lock_guard<std::mutex> lock (rtBounceArming);
        if (rtBounceHoldsMixer.load (std::memory_order_relaxed))
        {
            rtBounceSinkCount.store (0, std::memory_order_relaxed);
            rtBounceAborted.store (true, std::memory_order_release);
            for (auto& s : stripStorage) s.setStemCapture (nullptr, nullptr);
            for (int a = 0; a < Session::kNumBuses; ++a)    setBusStemCapture (a, nullptr, nullptr);
            for (int a = 0; a < Session::kNumAuxLanes; ++a) setAuxStemCapture (a, nullptr, nullptr);
        }
        currentSampleRate.store (sr, std::memory_order_relaxed);
        currentBlockSize.store  (bs, std::memory_order_relaxed);
    }
    seedStoppedHostedTransport();

    // Cache the tick->seconds reciprocal once - the xrun watchdog hits this
    // twice per callback otherwise, and highResolutionTicksToSeconds does a
    // 64-bit divide internally.
    {
        const auto tps = juce::Time::getHighResolutionTicksPerSecond();
        secondsPerTick = (tps > 0) ? 1.0 / (double) tps : 0.0;
    }

    // Read the global oversampling factor once per prepare and propagate it to
    // every strip and the master, which wrap their EQ in a Dusk Studio-side
    // oversampler (each rebuilds it at this factor in prepare). The buses' EQ
    // is linear and every compressor runs Multi-Comp 2's own 2x, and aux lanes
    // host plugin chains only, so none of those take the factor. The cost only
    // materialises when a strip is actually processing audio - silent /
    // skipped strips dodge the chain.
    // An offline bounce overrides the factor (e.g. 4×) so the printed mix is
    // alias-free even though realtime monitoring runs at the user's lighter
    // setting; the override is cleared before the engine re-prepares for live.
    const int oxOverride = renderOversamplingOverride.load (std::memory_order_relaxed);
    const int oxFactor   = (oxOverride > 0)
                             ? oxOverride
                             : session.oversamplingFactor.load (std::memory_order_relaxed);

    [[maybe_unused]] const auto beforePrepare = livePluginStates();
    for (int track = 0; track < Session::kNumTracks; ++track)
    {
        auto& strip = *strips[(size_t) track];
        [[maybe_unused]] const int owner = pluginNormalizationTrackOwner (track);
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        const bool pendingClap = strip.hasPendingNativeClapRestore();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        const bool pendingLv2 = strip.hasPendingNativeLv2Restore();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        const bool pendingVst3 = strip.hasPendingNativeVst3Restore();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        const bool pendingAu = strip.hasPendingNativeAuRestore();
#endif
        const bool pendingBuiltin = strip.hasPendingBuiltinRestore();
        strip.prepare (sr, bs, oxFactor);
        if (pendingBuiltin && strip.isBuiltinLoaded() && ! strip.builtinReloadFailed())
            acceptBuiltinRestore (track, -1, decodeStoredStateBase64 (session.track (track).builtinStateBase64).bytes, true);
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        if (pendingClap && ! strip.hasPendingNativeClapRestore()
            && strip.isNativeClapLoaded() && ! strip.nativeClapReloadFailed())
        {
            normalizeAcceptedNativePluginIdentity (owner, NativePluginFormat::Clap);
            notePluginStateRestored (beforePrepare, owner, PluginStateKind::Clap);
        }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        if (pendingLv2 && ! strip.hasPendingNativeLv2Restore()
            && strip.isNativeLv2Loaded() && ! strip.nativeLv2ReloadFailed())
        {
            normalizeAcceptedNativePluginIdentity (owner, NativePluginFormat::Lv2);
            notePluginStateRestored (beforePrepare, owner, PluginStateKind::Lv2);
        }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        if (pendingVst3 && ! strip.hasPendingNativeVst3Restore()
            && strip.isNativeVst3Loaded() && ! strip.nativeVst3ReloadFailed())
        {
            resolveLegacyVst3Bindings (session, MidiBindingTarget::TrackPluginParam, track,
                                      strip.getNativeVst3Slot(), &midiBindingNormalizations);
            normalizeAcceptedNativePluginIdentity (owner, NativePluginFormat::Vst3);
            notePluginStateRestored (beforePrepare, owner, PluginStateKind::Vst3);
        }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        if (pendingAu && ! strip.hasPendingNativeAuRestore()
            && strip.isNativeAuLoaded() && ! strip.nativeAuReloadFailed())
        {
            normalizeAcceptedNativePluginIdentity (owner, NativePluginFormat::Au);
            notePluginStateRestored (beforePrepare, owner, PluginStateKind::Au);
        }
#endif
    }
    for (auto& a : busStrips)     a.prepare (sr, bs);
    for (int lane = 0; lane < Session::kNumAuxLanes; ++lane)
    {
        auto& strip = auxLaneStrips[(size_t) lane];
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        std::array<bool, AuxLaneParams::kMaxLanePlugins> pendingClap {};
        for (int slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
            pendingClap[(size_t) slot] = strip.hasPendingNativeClapRestore (slot);
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        std::array<bool, AuxLaneParams::kMaxLanePlugins> pendingLv2 {};
        for (int slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
            pendingLv2[(size_t) slot] = strip.hasPendingNativeLv2Restore (slot);
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        std::array<bool, AuxLaneParams::kMaxLanePlugins> pendingVst3 {};
        for (int slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
            pendingVst3[(size_t) slot] = strip.hasPendingNativeVst3Restore (slot);
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        std::array<bool, AuxLaneParams::kMaxLanePlugins> pendingAu {};
        for (int slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
            pendingAu[(size_t) slot] = strip.hasPendingNativeAuRestore (slot);
#endif
        std::array<bool, AuxLaneParams::kMaxLanePlugins> pendingBuiltin {};
        for (std::size_t slot = 0; slot < pendingBuiltin.size(); ++slot)
            pendingBuiltin[slot] = strip.hasPendingBuiltinRestore (slot);
        strip.prepare (sr, bs);
        for (int slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
        {
            if (pendingBuiltin[(size_t) slot] && strip.isBuiltinLoaded (slot) && ! strip.builtinReloadFailed (slot))
            {
                const auto& saved = session.auxLane (lane).builtinStateBase64[(size_t) slot];
                acceptBuiltinRestore (lane, slot, decodeStoredStateBase64 (saved).bytes, true);
            }
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            if (pendingClap[(size_t) slot] && ! strip.hasPendingNativeClapRestore (slot)
                && strip.isNativeClapLoaded (slot) && ! strip.nativeClapReloadFailed (slot))
            {
                normalizeAcceptedNativePluginIdentity (pluginNormalizationAuxOwner (lane, slot), NativePluginFormat::Clap);
                notePluginStateRestored (beforePrepare, pluginNormalizationAuxOwner (lane, slot), PluginStateKind::Clap);
            }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
            if (pendingLv2[(size_t) slot] && ! strip.hasPendingNativeLv2Restore (slot)
                && strip.isNativeLv2Loaded (slot) && ! strip.nativeLv2ReloadFailed (slot))
            {
                normalizeAcceptedNativePluginIdentity (pluginNormalizationAuxOwner (lane, slot), NativePluginFormat::Lv2);
                notePluginStateRestored (beforePrepare, pluginNormalizationAuxOwner (lane, slot), PluginStateKind::Lv2);
            }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
            if (pendingVst3[(size_t) slot] && ! strip.hasPendingNativeVst3Restore (slot)
                && strip.isNativeVst3Loaded (slot) && ! strip.nativeVst3ReloadFailed (slot))
            {
                if (slot == 0)
                    resolveLegacyVst3Bindings (session, MidiBindingTarget::AuxPluginParam, lane,
                                              strip.getNativeVst3Slot (slot), &midiBindingNormalizations);
                normalizeAcceptedNativePluginIdentity (pluginNormalizationAuxOwner (lane, slot), NativePluginFormat::Vst3);
                notePluginStateRestored (beforePrepare, pluginNormalizationAuxOwner (lane, slot), PluginStateKind::Vst3);
            }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
            if (pendingAu[(size_t) slot] && ! strip.hasPendingNativeAuRestore (slot)
                && strip.isNativeAuLoaded (slot) && ! strip.nativeAuReloadFailed (slot))
            {
                normalizeAcceptedNativePluginIdentity (pluginNormalizationAuxOwner (lane, slot), NativePluginFormat::Au);
                notePluginStateRestored (beforePrepare, pluginNormalizationAuxOwner (lane, slot), PluginStateKind::Au);
            }
#endif
        }
    }
    collectDeferredNativeRestoreFailures();
    master.prepare (sr, bs, oxFactor);

    // Each stage carries its plug-in's latency, which is the same in every
    // mode and layout and fixed until the next prepare. Prepared, a stage
    // starts as the session calls for, so a render is aligned from its first
    // sample.
#if DUSKSTUDIO_HAS_DUSK_DSP
    const int stripCompLatency  = stripStorage[0].getCompressor (true).latencySamples();
    const int busCompLatency    = busStrips[0].getCompressor().latencySamples();
    const int masterCompLatency = master.getCompressor().latencySamples();
#else
    const int stripCompLatency = 0, busCompLatency = 0, masterCompLatency = 0;
#endif
    stripKeyLatency.store (stripCompLatency, std::memory_order_relaxed);
    stripCompStage.prepare (sr, stripCompLatency);
    busCompStage.prepare (sr, busCompLatency);
    masterCompStage.prepare (sr, masterCompLatency);
    snapCompStagesFromSession();
    compStageSnapsSeen = compStageSnapRequests.load (std::memory_order_relaxed);
    compStagePausesSeen = compStagePauseRequests.load (std::memory_order_relaxed);
    directBusAlign.prepare (bs, busCompLatency);
    for (auto& lane : auxBusAlign) lane.prepare (bs, busCompLatency);
    auxBusAlignHeld.fill (0);

    auxSilentRunSamples.fill (0);

    // Strips just re-prepared their plugins (re-caching latency) and rebuilt
    // their PDC delay lines - recompute the compensation against the fresh
    // latencies.
    recomputePdc();

    // Sync receiver uses the same sample-clock the engine derives its
    // per-block playhead from. Reset on every prepare so a sample-rate
    // change drops stale BPM history.
    midiSyncReceiver.prepare (sr);
    midiTimeCodeReceiver.prepare (sr);
    midiClockEmitter.prepare (sr);
    midiTimeCodeEmitter.prepare (sr);

    // Push the playhead onto every per-channel plugin slot so hosted
    // synths/effects see the session's BPM, transport state, and sample
    // position. Without this, tempo-synced LFOs / arps / delays in
    // plugins like Diva default to 120 BPM regardless of session tempo.
    for (auto& s : stripStorage)
    {
        s.getPluginSlot().setHostPlayHead (playHead.get());
        s.setTransport (&blockTransport);
    }
    for (auto& a : auxLaneStrips)
    {
        for (int p = 0; p < AuxLaneParams::kMaxLanePlugins; ++p)
            a.getPluginSlot (p).setHostPlayHead (playHead.get());
        a.setTransport (&blockTransport);
    }
    masteringChain.prepare (sr, bs);
    masteringWasProcessing = false;
    masteringPlayer.prepare (bs, sr);
    masteringMonoMix.reset (sr, 0.02);
    masteringMonoMix.setCurrentAndTargetValue (getMasteringMonoMonitor() ? 1.0f : 0.0f);
    phaseContinuityValid = false;

    {
        auto prepPdc = [] (MasterPdcDelay& d, int capacity = ChannelStrip::kMaxPdcSamples)
        {
            d.setMaximumDelayInSamples (capacity);
            d.reset();
        };
        prepPdc (masterDryPdcL);
        prepPdc (masterDryPdcR);
        for (int a = 0; a < Session::kNumAuxLanes; ++a)
        {
            prepPdc (auxReturnPdcL[(size_t) a]);
            prepPdc (auxReturnPdcR[(size_t) a]);
        }
        masterDryPdcApplied = 0;
        auxReturnPdcApplied.fill (0);
        masterDryPdcL.setDelay (0);
        masterDryPdcR.setDelay (0);
        for (int a = 0; a < Session::kNumAuxLanes; ++a)
        {
            auxReturnPdcL[(size_t) a].setDelay (0);
            auxReturnPdcR[(size_t) a].setDelay (0);
        }
    }
    metronome.prepare (sr);
    playbackEngine.prepare (bs, sr);
    pitchDetector.prepare (sr);

    mixL.assign ((size_t) bs, 0.0f);
    mixR.assign ((size_t) bs, 0.0f);
    for (auto& v : busL)      v.assign ((size_t) bs, 0.0f);
    for (auto& v : busR)      v.assign ((size_t) bs, 0.0f);
    for (auto& v : auxLaneL)  v.assign ((size_t) bs, 0.0f);
    for (auto& v : auxLaneR)  v.assign ((size_t) bs, 0.0f);
    for (auto* scratch : { &playbackScratch, &playbackScratchR, &tapeScratch, &tapeScratchR })
        for (auto& v : *scratch) v.assign ((size_t) bs, 0.0f);
    observedReadL.assign ((size_t) bs, 0.0f);
    observedReadR.assign ((size_t) bs, 0.0f);
    ownTakeWindow.prepare (bs);
    for (auto& gain : liveInputGain) gain.reset (sr, 0.02);
    // Live input, scheduled events, and loop-seam reset/chase messages share
    // this routing buffer: one input-block ceiling for each of the two live
    // sources, and three for what the engine generates, the worst
    // 8192-frame/128-sample seam-reset burst included (kMidiRoutingBlockBytes).
    for (auto& m : perTrackMidi)        m.reserveBytes (dusk::kMidiRoutingBlockBytes);
    for (auto& m : perTrackMidiScratch) m.ensureSize ((int) dusk::kMidiRoutingBlockBytes);
    liveRecordMidiScratch.reserveBytes (2 * dusk::kMidiBlockBytes);
    midiClockOutScratch.reserveBytes (dusk::kMidiBlockBytes);
    midiOutTrackScratch.reserveBytes (dusk::kMidiRoutingBlockBytes);
    midiOutMergeScratch.reserveBytes (dusk::kMidiRoutingBlockBytes + 2 * dusk::kMidiBlockBytes);
    silentInputScratch.assign ((size_t) bs, 0.0f);
    keySilence.assign ((size_t) bs, 0.0f);

    for (auto& a : laneAccum)
    {
        a.mixL.assign ((size_t) bs, 0.0f);
        a.mixR.assign ((size_t) bs, 0.0f);
        for (auto& v : a.busL) v.assign ((size_t) bs, 0.0f);
        for (auto& v : a.busR) v.assign ((size_t) bs, 0.0f);
        for (auto& v : a.auxL) v.assign ((size_t) bs, 0.0f);
        for (auto& v : a.auxR) v.assign ((size_t) bs, 0.0f);
    }

    // Parallel strip DSP. Start the worker pool ONCE, here on the first prepare
    // (this initial call has no audio thread running yet, so the start is safe).
    // The pool is block-size independent - its threads park until runBlock
    // dispatches and only touch the per-block laneAccum buffers (resized above),
    // so later device re-opens (buffer/rate changes) must NOT stop+start it:
    // their prepare runs while the audio callback is still attached and a
    // stop()/start() would race a live runBlock. Live worker-count changes go
    // through applyDesiredWorkers (callback detached). 0 -> serial.
    if (! workerPoolStarted)
    {
        workerPoolStarted = true;
        reconcileWorkerPool (resolveTargetWorkers());
    }
}

void AudioEngine::collectDeferredNativeRestoreFailures()
{
    std::vector<PluginLoadFailure> newFailures;
    const auto collect = [&newFailures] (std::string location, hosting::NativeRestoreFailure failure)
    {
        PluginLoadFailure row {
            std::move (location), std::move (failure.pluginName),
            std::move (failure.format), std::move (failure.reason), failure.loaded
        };
        std::fprintf (stderr, "[Dusk Studio/session] %s\n",
                      pluginstate::restoreFailureLine (
                          row.location, row.pluginName, row.format, row.reason).c_str());
        newFailures.push_back (std::move (row));
    };

    for (int t = 0; t < Session::kNumTracks; ++t)
        for (auto& failure : strips[(size_t) t]->takeNativeRestoreFailures())
            collect (dusk::text::format ("Track %d", t + 1), std::move (failure));

    for (int a = 0; a < Session::kNumAuxLanes; ++a)
        for (auto& failure : auxLaneStrips[(size_t) a].takeNativeRestoreFailures())
            collect (dusk::text::format ("Aux %d slot %d", a + 1, failure.slotIndex + 1),
                     std::move (failure));

    if (! newFailures.empty())
    {
        // Keep the public post-load diagnostic complete even when the restore was
        // deferred until the first device prepare. Rate changes can revisit the
        // same failure, so retain unique rows only and bound the history.
        constexpr size_t kMaxRememberedFailures = 256;
        for (const auto& failure : newFailures)
        {
            const auto duplicate = std::find_if (
                lastPluginLoadFailures.begin(), lastPluginLoadFailures.end(),
                [&failure] (const PluginLoadFailure& prior)
                {
                    return prior.location == failure.location
                        && prior.pluginName == failure.pluginName
                        && prior.format == failure.format
                        && prior.reason == failure.reason;
                });
            if (duplicate == lastPluginLoadFailures.end())
            {
                if (lastPluginLoadFailures.size() == kMaxRememberedFailures)
                    lastPluginLoadFailures.erase (lastPluginLoadFailures.begin());
                lastPluginLoadFailures.push_back (failure);
            }
        }
        std::fflush (stderr);
        if (onPluginRestoreAlert_)
            onPluginRestoreAlert_ (std::move (newFailures));
    }
}

int AudioEngine::resolveTargetWorkers() const noexcept
{
    if (const char* env = std::getenv ("DUSKSTUDIO_AUDIO_WORKERS"))
        return juce::String (env).getIntValue();
    return desiredWorkers;
}

void AudioEngine::suspendProcessing()
{
    processingSuspends.fetch_add (1, std::memory_order_relaxed);
    processingSuspended.store (true, std::memory_order_seq_cst);
    int waitedMs = 0;
    while (callbacksInFlight.load (std::memory_order_seq_cst) > 0)
    {
        juce::Thread::sleep (1);
        if (++waitedMs % 1000 == 0)
            std::fprintf (stderr,
                          "[Dusk Studio/AudioEngine] suspendProcessing waiting %d s for an "
                          "in-flight audio callback to drain (wedged plugin?)\n",
                          waitedMs / 1000);
    }
    seedStoppedHostedTransport();
}

void AudioEngine::resumeProcessing() noexcept
{
    if (processingSuspended.load (std::memory_order_seq_cst)
        && callbacksInFlight.load (std::memory_order_seq_cst) == 0)
        seedStoppedHostedTransport();
    processingSuspended.store (false, std::memory_order_release);
}

void AudioEngine::restoreMasteringLoudness (const LoudnessMeter::History& history)
{
    // The chain runs on the audio thread only, never on a worker lane, so the
    // gate alone keeps process() off the meter while its state is replaced.
    suspendProcessing();
    masteringChain.restoreLoudnessHistory (history);
    resumeProcessing();
}

void AudioEngine::applyDesiredWorkers()
{
    jassert (juce::MessageManager::existsAndIsCurrentThread());
    workerPoolStarted = true;
    reconcileWorkerPool (resolveTargetWorkers());
}

void AudioEngine::reconcileWorkerPool (int target)
{
    // Cap = cores - 2. The workers run at real-time priority alongside the
    // audio callback thread, so `workers + audio-thread` must stay BELOW the
    // core count - otherwise the real-time set saturates every core and starves
    // the normal-priority message (UI) thread, freezing the app exactly under
    // the heavy load this is meant to help. cores - 2 leaves one core for the
    // UI + the OS on top of the audio thread.
    const int cap = std::min (juce::SystemStats::getNumCpus() - 2, kMaxDspLanes - 1);
    const int n   = std::clamp (target, 0, std::max (0, cap));
    const int cur = workerPool.isActive() ? workerPool.laneCount() - 1 : 0;
    if (n == cur)
        return;

    workerPool.start (n, [this] (int lane) { processStripLane (lane); },
                      rt::queryRealtimePriority().jucePriority);

    // One-line stderr marker so it's obvious whether the parallel path is live.
    std::fprintf (stderr, "[DuskStudio] parallel strip DSP: %d worker(s)\n", n);
}

void AudioEngine::setWorkerCountForTest (int n)
{
    reconcileWorkerPool (n);
}

void AudioEngine::audioDeviceError (const std::string& message)
{
    const dusk::rt::ScopedBlockingAllowed deviceLoss { "device loss: the backend's thread prints and posts the stop" };
    // Fires from the audio thread (ALSA run() at fatal-recover exit;
    // macOS / Windows backends similar). stderr fprintf is RT-safe
    // enough for a dying-device path; everything else (FileLogger
    // write, RecordManager::stopRecording, Transport state-flip) is
    // message-thread-only and gets dispatched via callAsync. Without
    // the dispatch we'd join the disk thread + flush a ThreadedWriter
    // on the audio thread - RecordManager's stopRecording contract
    // forbids it. A backend may not deliver a follow-up
    // audioDeviceStopped after this callback, so we force it.
    std::fprintf (stderr, "[Dusk Studio/AudioEngine] audioDeviceError: %s\n",
                  message.c_str());

    dusk::callAsync (
        [this, alive = deviceCallbacksAlive, message]
        {
            if (! alive->load (std::memory_order_acquire)) return;
            juce::Logger::writeToLog (juce::String ("[Dusk Studio/AudioEngine] audioDeviceError: ")
                                          + juce::String (message));
            audioDeviceStopped();
        });
}

void AudioEngine::finishPendingDeviceStop()
{
    if (std::this_thread::get_id() == ownerThread
        && ! isProcessingSuspended() && ! offlineRenderActive.load (std::memory_order_acquire)
        && pendingDeviceStopSample.load (std::memory_order_acquire) >= 0)
        stop();
}

void AudioEngine::requestDeviceStopFinalization()
{
    // A backend can stop on its device thread; capture and preview ownership
    // remain on the message thread.
    std::int64_t expected = -1;
    const bool queued = pendingDeviceStopSample.compare_exchange_strong (
        expected, std::max<std::int64_t> (0, transport.getCommittedPlayhead()), std::memory_order_acq_rel);
    transport.setState (Transport::State::Stopped);
    finishPendingDeviceStop();
    if (queued)
        dusk::callAsync ([this, alive = deviceCallbacksAlive]
        {
            if (! alive->load (std::memory_order_acquire)) return;
            finishPendingDeviceStop();
            performPendingDspRestartIfIdle();
            schedulePlaybackService();
        });
}

void AudioEngine::audioDeviceStopped()
{
    const dusk::rt::ScopedBlockingAllowed deviceLoss { "device loss: the backend's thread drains the pool and posts the stop" };
    deviceLifecycleDepth.fetch_add (1, std::memory_order_acq_rel);
    struct LifecycleGuard
    {
        std::atomic<unsigned>& depth;
        ~LifecycleGuard() { depth.fetch_sub (1, std::memory_order_release); }
    } lifecycle { deviceLifecycleDepth };
    // Drain any in-flight worker lanes FIRST, while the device's input buffers
    // (which trackJobs points into) are still alive - the device close() that
    // follows this callback frees them. Covers the force-killed-I/O-thread case
    // where dispatched lanes outlive their dispatcher; a healthy stop makes
    // this a no-op.
    workerPool.quiesce();

    // Same force-kill case for the callback-level gate: an I/O thread killed by
    // stopThread()'s timeout can die mid-callback, before InFlightGuard
    // decrements callbacksInFlight - leaking the count so the NEXT
    // suspendProcessing() would wait on it forever. The I/O thread is confirmed
    // stopped by the time this hook runs (no callback can be in flight), so
    // reset the counter to reconcile any such leak.
    callbacksInFlight.store (0, std::memory_order_release);

    currentSampleRate.store (0.0, std::memory_order_relaxed);
    currentBlockSize.store  (0,   std::memory_order_relaxed);
    // Reset to the optimistic default so a transient "no device open" state
    // doesn't stick a NO OUTPUTS warning on the UI.
    usableOutputs.store (true, std::memory_order_relaxed);
    requestDeviceStopFinalization();
}

void AudioEngine::onDeviceManagerChanged()
{
    // H5 hot-unplug detector. The device manager fires this whenever its device
    // list / current-device state changes.

    // Persist the chosen setup. getStateBlob returns empty until the user has
    // explicitly picked something (treatAsChosen), so the first-launch default
    // pick is never frozen into the file - only deliberate choices survive a
    // restart. deviceFallbackHold_ keeps a startup fallback (saved device
    // busy) from being frozen the same way; clearDeviceFallbackHold persists
    // once the user picks.
    if (deviceManager.getCurrentDevice() != nullptr && ! deviceFallbackHold_)
        if (const auto blob = deviceManager.getStateBlob(); ! blob.empty())
            saveAudioDeviceState (blob);

    // The manager also broadcasts when the device's clock moved under its
    // stream.
    followMovedDeviceClock();
    if (deviceManager.getMovedDeviceClock().isSet())
        schedulePlaybackService();

    // The hot-unplug signal is "we had a live device, now the
    // current device is null." User-driven settings changes also
    // close the device, but they're followed by addCallback /
    // audioDeviceAboutToStart for the new selection within the same
    // dispatch loop tick - hadLiveDevice_ would still be true and
    // we'd false-alarm. To avoid that, we re-check after a one-shot
    // callAsync defer: if a new device came up in the meantime,
    // hadLiveDevice_ is true AND getCurrentDevice() is non-null,
    // so we bail. If still null, real loss; fire the alert.
    if (! hadLiveDevice_.load (std::memory_order_acquire)) return;
    if (deviceManager.getCurrentDevice() != nullptr) return;

    // Two things distinguish a real loss from a device change the user asked
    // for. The defer below covers a swap: audioDeviceAboutToStart republishes
    // hadLiveDevice_ and the deferred check sees a non-null device, so it bails.
    // That is not enough for a BACKEND switch, which selects nothing until the
    // user picks from the new backend's list - no replacement ever arrives, so
    // consult the manager's pending-change state as well. Sampled here rather
    // than inside the lambda: what matters is whether THIS notification came
    // from a deliberate change, not whether one happens to be running a tick
    // later.
    const bool fromDeliberateChange = deviceManager.isDeviceChangePending();

    dusk::callAsync ([this, alive = deviceCallbacksAlive, fromDeliberateChange]
    {
        if (! alive->load (std::memory_order_acquire)) return;
        if (deviceManager.getCurrentDevice() != nullptr) return;
        if (! hadLiveDevice_.load (std::memory_order_acquire)) return;
        if (fromDeliberateChange) return;

        // Confirmed loss. Clear the flag so a subsequent change
        // broadcast for the same loss doesn't re-fire.
        hadLiveDevice_.store (false, std::memory_order_release);

        std::fprintf (stderr,
                      "[Dusk Studio/AudioEngine] hot-unplug detected - no current "
                      "audio device. Transport stopped.\n");

        requestDeviceStopFinalization();

        if (onDeviceLostAlert_)
        {
            onDeviceLostAlert_ (
                "The active audio device has disconnected. Open Audio Settings to "
                "select a new device.");
        }
    });
}

void AudioEngine::writeMasterMixToOutput (float* const* outputChannelData,
                                          int numOutputChannels, int numSamples, bool offline) noexcept
{
    const int mp  = offline ? -1 : session.master().outputPair.load (std::memory_order_relaxed);
    const int enc = mp > 0 ? mp : outputpair::encodePair (0, 1);
    outputpair::tapStereoPairInto (outputChannelData, numOutputChannels,
                                     mixL.data(), mixR.data(), numSamples, enc);
}

void AudioEngine::addLiveInput (int track, const float* inL, const float* inR, float* outL, float* outR,
                                const float* takeGain, int numSamples) noexcept
{
    // With no right input a stereo track hears the left on both sides, as the
    // recorder writes it.
    if (inR == nullptr) inR = inL;
    auto& gain = liveInputGain[(size_t) track];
    if (takeGain == nullptr && ! gain.isSmoothing())
    {
        dusk::audio::vecAdd (outL, inL, numSamples);
        if (outR != nullptr) dusk::audio::vecAdd (outR, inR, numSamples);
        return;
    }
    for (int i = 0; i < numSamples; ++i)
    {
        const float monitored = gain.getNextValue();
        const float level = takeGain != nullptr ? 1.0f - takeGain[i] * (1.0f - monitored) : monitored;
        outL[i] += inL[i] * level;
        if (outR != nullptr) outR[i] += inR[i] * level;
    }
}

void AudioEngine::accumulateStrip (int t, float* mL, float* mR,
                                   const std::array<float*, ChannelStrip::kNumBuses>& bL,
                                   const std::array<float*, ChannelStrip::kNumBuses>& bR,
                                   const std::array<float*, ChannelStripParams::kNumAuxSends>& aL,
                                   const std::array<float*, ChannelStripParams::kNumAuxSends>& aR,
                                   int numSamples) noexcept
{
    const auto& job = trackJobs[(size_t) t];
    juce_compat::copyMidiInOrder (perTrackMidi[(size_t) t], perTrackMidiScratch[(size_t) t]);
    strips[(size_t) t]->processAndAccumulate (job.monoIn, job.monoInR,
                                             perTrackMidiScratch[(size_t) t], job.isMidi,
                                             mL, mR, bL, bR, aL, aR,
                                             numSamples, job.passes,
                                             currentDeviceInputs,  numCurrentDeviceInputs,
                                             currentDeviceOutputs, numCurrentDeviceOutputs,
                                             job.frozen);
}

void AudioEngine::routeReturnMutes (std::int64_t blockStart, bool anyBusSolo) noexcept
{
    const auto routeMute = [blockStart] (const auto& params) noexcept
    {
        const int mode = params.automationMode.load (std::memory_order_acquire);
        const auto& lane = params.automationLanes[(size_t) AutomationParam::Mute];
        const bool readsLane = (mode == (int) AutomationMode::Read || mode == (int) AutomationMode::Touch)
                             && ! lane.passOpen.load (std::memory_order_acquire);
        const auto& pts = lane.pointsForRead();
        const bool muted = (readsLane && ! pts.empty())
            ? (evaluateLane (pts, blockStart, AutomationParam::Mute) >= 0.5f)
            : params.mute.load (std::memory_order_relaxed);
        params.liveMute.store (muted, std::memory_order_relaxed);
        return muted;
    };
    for (int b = 0; b < Session::kNumBuses; ++b)
    {
        const auto& params = session.bus (b).strip;
        busPasses[(size_t) b] = ! routeMute (params)
                             && (! anyBusSolo || params.solo.load (std::memory_order_relaxed));
    }
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
        auxPasses[(size_t) a] = ! routeMute (session.auxLane (a).params);
}

void AudioEngine::resolveBlockKeys() noexcept
{
    int source[Session::kNumTracks];
    bool frozen[Session::kNumTracks];
    int busSource[Session::kNumBuses];
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        source[t] = session.track (t).strip.compKeySource.load (std::memory_order_relaxed);
        frozen[t] = trackJobs[(size_t) t].frozen;
    }
    for (int b = 0; b < Session::kNumBuses; ++b)
        busSource[b] = session.bus (b).strip.compKeySource.load (std::memory_order_relaxed);
    keyrouting::resolve (source, frozen, busSource, blockKeys);

    // A freeze prints one strip and no bus.
    bool freezing = false;
    for (int t = 0; t < Session::kNumTracks; ++t)
        freezing = freezing || strips[(size_t) t]->isFreezeCapturing();
    bool inMix[Session::kNumTracks];
    bool stripCompOn[Session::kNumTracks];
    bool busCompHeard[Session::kNumBuses];
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        inMix[t] = freezing ? strips[(size_t) t]->isFreezeCapturing()
                            : trackJobs[(size_t) t].passes && strips[(size_t) t]->outputReachesMix (busPasses, auxPasses);
        stripCompOn[t] = session.track (t).strip.compEnabled.load (std::memory_order_relaxed);
    }
    for (int b = 0; b < Session::kNumBuses; ++b)
        busCompHeard[b] = ! freezing && busPasses[(size_t) b]
                          && session.bus (b).strip.compEnabled.load (std::memory_order_relaxed);
    const auto keyHeard = keyrouting::keysHeard (blockKeys, inMix, stripCompOn, busCompHeard);

    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const int from = blockKeys.source[(size_t) t];
        strips[(size_t) t]->setKeySource (from != keyrouting::kNone ? strips[(size_t) from] : nullptr);
        strips[(size_t) t]->setKeyTapWanted (blockKeys.keysStrip[(size_t) t] || blockKeys.keysBus[(size_t) t]);
        strips[(size_t) t]->setHeard (inMix[t] || keyHeard[(size_t) t]);
    }
}

int AudioEngine::planStripLanes (int numSamples, bool fixed) noexcept
{
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& job = trackJobs[(size_t) t];
        stripHardware[(size_t) t] = job.hardwareInsert;
        stripBusy[(size_t) t] = ! fixed && ! job.hardwareInsert
            && strips[(size_t) t]->willRunChain (job.monoIn, job.monoInR, job.isMidi,
                                                 numSamples, job.passes, job.frozen);
    }
    return keyrouting::planLanes (blockKeys, stripHardware.data(), stripBusy.data(),
                                  workerPool.laneCount(), fixed, lanePlan);
}

void AudioEngine::processStripLane (int lane) noexcept DUSK_RT_NONBLOCKING
{
    const int lanes = workerPool.laneCount();
    const int n     = currentBlockSamples;
    auto& acc = laneAccum[(size_t) lane];

    // Each lane owns its accum set - clear it, build pointer views, accumulate
    // its strips. No lane writes another lane's buffers.
    dusk::audio::vecClear (acc.mixL.data(), n);
    dusk::audio::vecClear (acc.mixR.data(), n);
    std::array<float*, ChannelStrip::kNumBuses> bL {}, bR {};
    for (int a = 0; a < ChannelStrip::kNumBuses; ++a)
    {
        dusk::audio::vecClear (acc.busL[(size_t) a].data(), n);
        dusk::audio::vecClear (acc.busR[(size_t) a].data(), n);
        bL[(size_t) a] = acc.busL[(size_t) a].data();
        bR[(size_t) a] = acc.busR[(size_t) a].data();
    }
    std::array<float*, ChannelStripParams::kNumAuxSends> aL {}, aR {};
    for (int a = 0; a < ChannelStripParams::kNumAuxSends; ++a)
    {
        dusk::audio::vecClear (acc.auxL[(size_t) a].data(), n);
        dusk::audio::vecClear (acc.auxR[(size_t) a].data(), n);
        aL[(size_t) a] = acc.auxL[(size_t) a].data();
        aR[(size_t) a] = acc.auxR[(size_t) a].data();
    }

    // The busy key groups split into one share per running lane, each group
    // whole and in order, so a strip keyed from another runs after it on the
    // same lane. The audio thread's lane takes the first share, and with it
    // every group predicted not to run a chain, so one predicted wrongly
    // still runs, inline. Groups with a hardware insert write the SHARED
    // device-output buffer; a worker lane can't do that concurrently, so
    // they're skipped here and run on the audio thread after the reduce.
    keyrouting::forEachInLane (blockKeys, lanePlan, lane, lanes, [&] (int t)
    {
        accumulateStrip (t, acc.mixL.data(), acc.mixR.data(), bL, bR, aL, aR, n);
    });
}

void AudioEngine::reduceLaneAccum (int numSamples) noexcept
{
    const int lanes = workerPool.laneCount();
    for (int lane = 0; lane < lanes; ++lane)
    {
        // A worker lane the block left asleep still holds an older block's sums.
        if (lane >= plannedLanes - 1 && lane != lanes - 1)
            continue;
        auto& acc = laneAccum[(size_t) lane];
        dusk::audio::vecAdd (mixL.data(), acc.mixL.data(), numSamples);
        dusk::audio::vecAdd (mixR.data(), acc.mixR.data(), numSamples);
        for (int a = 0; a < Session::kNumBuses; ++a)
        {
            dusk::audio::vecAdd (busL[(size_t) a].data(), acc.busL[(size_t) a].data(), numSamples);
            dusk::audio::vecAdd (busR[(size_t) a].data(), acc.busR[(size_t) a].data(), numSamples);
        }
        for (int a = 0; a < Session::kNumAuxLanes; ++a)
        {
            dusk::audio::vecAdd (auxLaneL[(size_t) a].data(), acc.auxL[(size_t) a].data(), numSamples);
            dusk::audio::vecAdd (auxLaneR[(size_t) a].data(), acc.auxR[(size_t) a].data(), numSamples);
        }
    }
}

void AudioEngine::requestChaseLocateRt (std::int64_t masterSamples) noexcept
{
    if (chaseLocate.target >= 0) chaseLocate.retired = chaseLocate.target;
    chaseLocate.target = masterSamples;
    chaseLocate.clock = midiSyncSampleClock;
    chaseLocate.serial = transport.getLocateCount();
    session.pendingTransportPlayhead.store (masterSamples, std::memory_order_relaxed);
}

std::int64_t AudioEngine::pendingPlayheadWhileSuspended() const noexcept
{
    const auto pending = transport.getPlayhead();
    const bool chased = chaseLocate.target >= 0 && pending == chaseLocate.target
                     && pending != transport.getCommittedPlayhead();
    return chased ? pending + (midiSyncSampleClock - chaseLocate.clock) : pending;
}

void AudioEngine::audioDeviceIOCallback (const float* const* inputChannelData,
                                         int numInputChannels,
                                         float* const* outputChannelData,
                                         int numOutputChannels,
                                         int numSamples,
                                         const device::CallbackContext& context) DUSK_RT_NONBLOCKING
{
    dusk::audio::ScopedNoDenormals noDenormals;

    // Empty callbacks happen during device transitions (JUCE/JACK both
    // can send numSamples==0). Skip the entire pipeline - MIDI parsing,
    // automation routing, strip DSP, master bus, recording - so we don't
    // burn cycles or risk corrupting downstream invariants (smoothers,
    // playhead) on a zero-length block.
    if (numSamples <= 0) return;

    // Process gate (the Ardour _process_lock pattern, lock-free flavour).
    // suspendProcessing() (message thread) raises the flag and waits for
    // in-flight callbacks to drain; from then until resumeProcessing() every
    // callback - from ANY backend thread, joined or not - emits one silent
    // buffer instead of touching engine state mid-reconfigure. The double
    // check around the counter closes the raise-after-first-load window.
    // The flag-store-then-counter-load (suspend side) against
    // counter-add-then-flag-load (callback side) is Dekker's: only a total
    // order over those four ops excludes both sides passing, so they are
    // seq_cst - release/acquire permits the StoreLoad reordering that leaks a
    // live callback into the suspended region. On x86 the seq_cst loads and
    // RMWs cost nothing; the single fenced store sits on the cold suspend path.
    auto clearOutputs = [&]
    {
        if (outputChannelData == nullptr) return;   // matches the guard below
        for (int ch = 0; ch < numOutputChannels; ++ch)
            if (auto* out = outputChannelData[ch])
                dusk::audio::vecClear (out, numSamples);
    };
    if (processingSuspended.load (std::memory_order_seq_cst))
    {
        earlyOutBlocks.fetch_add (1, std::memory_order_relaxed);   // drained by diagTimer
        compStagePauseRequests.fetch_add (1, std::memory_order_relaxed);
        clearOutputs();
        return;
    }
    callbacksInFlight.fetch_add (1, std::memory_order_seq_cst);
    if (processingSuspended.load (std::memory_order_seq_cst))
    {
        callbacksInFlight.fetch_sub (1, std::memory_order_acq_rel);
        earlyOutBlocks.fetch_add (1, std::memory_order_relaxed);
        compStagePauseRequests.fetch_add (1, std::memory_order_relaxed);
        clearOutputs();
        return;
    }
    struct InFlightGuard
    {
        std::atomic<int>& counter;
        ~InFlightGuard() { counter.fetch_sub (1, std::memory_order_acq_rel); }
    };
    const InFlightGuard inFlightGuard { callbacksInFlight };
    callbacksEntered.fetch_add (1, std::memory_order_relaxed);

    if ((int) mixL.size() < numSamples)
    {
        phaseContinuityValid = false;
        compStagePauseRequests.fetch_add (1, std::memory_order_relaxed);
        silentDims.store (((std::uint64_t) (std::uint32_t) mixL.size() << 32)
                          | (std::uint32_t) numSamples, std::memory_order_relaxed);
        silentBlocks.fetch_add (1, std::memory_order_relaxed);
        hostedTransport.publish (nullptr);
        clearOutputs();
        return;
    }
    const bool offlineRender = context.offlineRender
                            || offlineRenderActive.load (std::memory_order_acquire);
    const auto transportBlockState = transport.getState();
    const auto transportLoopStart = transport.getLoopStart(), transportLoopEnd = transport.getLoopEnd();
    const bool transportLoopEnabled = transport.isLoopEnabled();
    const bool locateLoops = transportBlockState == Transport::State::Playing && transportLoopEnabled;
    bool keepSeek = false;
    if (transport.isStopped() || ! session.externalTimeCodeChasesTransport.load (std::memory_order_relaxed))
        chaseLocate = {};
    const auto transportBlockStart = transport.beginAudioBlock ([&] (std::int64_t& target) noexcept
    {
        if (getStage() == Stage::Mastering) return true;
        if (target == chaseLocate.retired) return false;
        const auto requested = target;
        // A target before the loop plays on into it, as the end-of-block
        // wrap only folds positions past the loop end.
        const auto fold = [&] (std::int64_t& position) noexcept
        {
            const auto start = transportLoopStart, end = transportLoopEnd;
            if (locateLoops && start >= 0 && end > start && position >= end)
                position = start + (position - end) % (end - start);
        };
        fold (target);
        keepSeek = true;
        if (! playbackEngine.locateReadyRt (target, numSamples,
                locateLoops ? transportLoopStart : -1, locateLoops ? transportLoopEnd : -1))
            return false;
        // The master rolled on while the chase's re-locate warmed: land where it
        // is now, not where it was when asked, or the chase never locks. That can
        // be past what the readers warmed, which then plays cold for a moment.
        if (requested == chaseLocate.target)
        {
            target = requested + (midiSyncSampleClock - chaseLocate.clock);
            fold (target);
        }
        return true;
    });
    playbackEngine.finishLocateBlockRt (transportBlockStart, keepSeek);
    if (transport.getLocateCount() != chaseLocate.serial)
        chaseLocate = {};

    // Every session snapshot this block reads, on this thread or a worker lane,
    // stays alive until the block returns, however often the message thread
    // publishes meanwhile.
    const SnapshotReadScope snapshotReads;

    // offlineRenderActive spans the render's re-prepares on either side, while
    // the device can still be running, so it cannot tell a native insert that
    // waiting is safe. The context can: only the render driver sets it.
    if (context.offlineRender != nativeInsertsOffline.load (std::memory_order_relaxed)
        || context.renderCancelled != nativeInsertsRenderCancelled.load (std::memory_order_relaxed))
        setNativeInsertsOfflineRender (context.offlineRender, context.renderCancelled);

    const auto callbackStart = juce::Time::getHighResolutionTicks();

    // Section attribution (see PerfSections). One cached-bool branch per
    // lap when disabled; the mastering-stage shortcut and other early
    // returns simply never lap, so only full mixer passes are counted.
    const bool perfOn = perf.enabled.load (std::memory_order_relaxed);
    std::int64_t perfMark = callbackStart;
    auto perfLap = [&] (int section) noexcept
    {
        if (! perfOn) return;
        const auto now = juce::Time::getHighResolutionTicks();
        perf.ticks[(size_t) section].fetch_add (now - perfMark,
                                                std::memory_order_relaxed);
        perfMark = now;
    };

    // Cache the device-I/O pointers + channel counts for the strips'
    // hardware-insert slots. Strips read/write through these for the
    // duration of THIS callback only - never cached across blocks.
    currentDeviceInputs     = inputChannelData;
    numCurrentDeviceInputs  = numInputChannels;
    // Physical cue taps must not accumulate into the offline render buffer.
    currentDeviceOutputs    = offlineRender ? nullptr : outputChannelData;
    numCurrentDeviceOutputs = offlineRender ? 0 : numOutputChannels;

    for (int ch = 0; ch < numOutputChannels; ++ch)
        if (outputChannelData != nullptr && outputChannelData[ch] != nullptr)
            std::memset (outputChannelData[ch], 0,
                          sizeof (float) * (size_t) numSamples);

    // Drain each MIDI input into its per-input buffer for this block. The
    // layer's drain is lock-free with respect to the MIDI thread's enqueue,
    // so the audio thread never contends. Empty buffers cost ~nothing.
    const dusk::MidiCyclePlace cyclePlace { context.cycleOffset, context.cycleSamples, context.cycleSerial };
    for (int i = 0; i < midiIn.getNumInputs() && i < (int) perInputMidi.size(); ++i)
        midiIn.drainBlock (i, perInputMidi[(size_t) i], numSamples, cyclePlace);

    // Test-hook: if the message thread staged a buffer via
    // stageTestMidiInjection, merge it into the requested input's
    // per-block buffer, clear the staging slot, and release the SPSC
    // ready flag so the next stage call may proceed. Empty in production -
    // the relaxed-equivalent acquire load costs a single load + branch.
    if (testInjectReady.load (std::memory_order_acquire))
    {
        const int idx = testInjectInputIdx.load (std::memory_order_relaxed);
        if (idx >= 0 && (size_t) idx < perInputMidi.size())
        {
            for (const auto meta : testInjectMidi)
                if (meta.samplePosition >= 0 && meta.samplePosition < numSamples)
                    perInputMidi[(size_t) idx].addEvent (meta.data, meta.numBytes,
                                                         meta.samplePosition);
        }
        else if (! testInjectMidi.isEmpty())
        {
            testInjectUnrouted.fetch_add (1, std::memory_order_relaxed);
        }
        testInjectMidi.clear();
        testInjectReady.store (false, std::memory_order_release);
    }
    if (offlineRender)
        for (auto& events : perInputMidi)
            events.clear();

    // External MIDI Clock sync. Feed the chosen input's per-block
    // buffer to the receiver; if it derived a fresh BPM and the
    // follow-tempo flag is on, push the value into session.tempoBpm
    // so PlaybackEngine + the metronome track the master. Status
    // atoms feed the UI's "EXT" badge.
    //
    // Timestamping uses a private monotonic sample clock that ticks by
    // numSamples each block. transport.getPlayhead() jumps on loop
    // wrap / Cmd-jump / scrub - using it for clock intervals would
    // produce wild BPM swings whenever the user moves the playhead.
    const int syncIdx = session.syncSourceInputIdx.load (std::memory_order_acquire);
    if (! offlineRender && syncIdx != lastSyncSourceIdx)
    {
        // Source changed (or first run). Reset both the receiver's
        // history and the local sample clock so the new source starts
        // from a clean baseline. Also clear lastExtRolling - without
        // this, if the old source was rolling and the new source is
        // stopped, the first block fires a spurious Stop edge; if the
        // new source is rolling first-block, an old "rolling" latch can
        // suppress the Start edge that should fire.
        midiSyncReceiver.reset();
        midiTimeCodeReceiver.reset();
        midiSyncSampleClock = 0;
        lastSyncSourceIdx = syncIdx;
        lastExtRolling = false;
        lastMtcRolling = false;
        mtcDriftWindowFrames = 0;
        lastSeenMtcFrames = -1;
        chaseLocate = {};
    }
    // Mackie Control surface input. Independent of sync source - the
    // user could run MIDI Clock on device A and the MCU on device B.
    // Gate on the resolved index so MCU decode is a no-op when no
    // controller is selected. Audio-thread only; receiver writes
    // directly to Session atoms.
    if (! offlineRender && mcuReceiver != nullptr)
    {
        const int mcuIdx = session.mcu.resolvedInputIdx.load (std::memory_order_acquire);
        if (mcuIdx >= 0 && (size_t) mcuIdx < perInputMidi.size())
            mcuReceiver->process (perInputMidi[(size_t) mcuIdx], midiSyncSampleClock);
    }

    if (! offlineRender && syncIdx >= 0 && (size_t) syncIdx < perInputMidi.size())
    {
        // The drained input block is already a dusk::MidiBuffer - feed it
        // straight to the receivers (Clock + MTC multiplex on the same port).
        midiSyncReceiver.process (perInputMidi[(size_t) syncIdx], midiSyncSampleClock);
        midiTimeCodeReceiver.process (perInputMidi[(size_t) syncIdx],
                                         midiSyncSampleClock, numSamples);
        // Publish MTC decoded state. Same input port - Clock + MTC
        // multiplex on it; both decoders ignore bytes they don't own.
        const auto mtcFrames  = midiTimeCodeReceiver.getFrames();
        const bool mtcRolling = midiTimeCodeReceiver.isRolling();
        const auto mtcRate    = midiTimeCodeReceiver.getFrameRate();
        session.externalTimeCodeFrames   .store (mtcFrames, std::memory_order_relaxed);
        session.externalTimeCodeRolling  .store (mtcRolling, std::memory_order_relaxed);
        session.externalTimeCodeReversed .store (midiTimeCodeReceiver.isReversed(),
                                                   std::memory_order_relaxed);
        session.externalTimeCodeFrameRate.store ((int) mtcRate,
                                                   std::memory_order_relaxed);

        // MTC transport chase (freewheeling model).
        //   Initial lock: rolling false->true -> set playhead + Play.
        //   Freewheel:    |transport - mtc| ≤ kFreewheelToleranceFrames
        //                 -> trust internal clock, no relocate.
        //   Soft re-locate: drift > tolerance for kFreewheelReSyncWindow
        //                   consecutive MTC frames -> set playhead.
        //   Stop:         rolling true->false -> Stop (UNLESS the false
        //                 came from a reverse-scrub park; reverse keeps
        //                 transport rolling forward per plan).
        const bool chaseEnabled =
            session.externalTimeCodeChasesTransport.load (std::memory_order_relaxed);
        const bool reversed = midiTimeCodeReceiver.isReversed();

        // Force re-lock when user just enabled chase mid-roll. Without
        // this, the rising-edge happened while chase was off and the
        // edge detector missed it; transport would never snap.
        if (chaseEnabled && ! lastChaseEnabled && mtcRolling)
            lastMtcRolling = false;
        lastChaseEnabled = chaseEnabled;

        if (chaseEnabled)
        {
            constexpr int kFreewheelToleranceFrames = 2;
            constexpr int kFreewheelReSyncWindow    = 4;

            // Samples-per-frame at the current SMPTE rate. Reads sr
            // off the engine atom - well-defined because this block
            // can't execute until audioDeviceAboutToStart published a
            // non-zero rate.
            const double sr = currentSampleRate.load (std::memory_order_relaxed);
            const double sPerFrame =
                  mtcRate == MidiTimeCodeReceiver::Fps24      ? sr / 24.0
                : mtcRate == MidiTimeCodeReceiver::Fps25      ? sr / 25.0
                : mtcRate == MidiTimeCodeReceiver::Fps29_97DF ? sr * 1001.0 / 30000.0
                                                              : sr / 30.0;
            // Where the master was at this block's start. The frame count was
            // taken at a quarter frame somewhere in the block, which with large
            // buffers is more than the tolerance away from its start.
            const auto mtcAtBlockStart = (std::int64_t) ((double) mtcFrames * sPerFrame)
                + (midiSyncSampleClock - midiTimeCodeReceiver.getFramesSample());

            if (mtcRolling && ! lastMtcRolling)
            {
                // Initial lock on rising edge.
                session.pendingTransportPlayhead.store (
                    mtcAtBlockStart,
                    std::memory_order_relaxed);
                session.pendingTransportAction.store (
                    (int) PendingTransportAction::Play,
                    std::memory_order_release);
                mtcDriftWindowFrames = 0;
                lastSeenMtcFrames    = mtcFrames;
            }
            else if (! mtcRolling && lastMtcRolling && ! reversed)
            {
                // Falling edge -> stop. Gated on !reversed so a reverse-
                // scrub (which the receiver reports as rolling=false +
                // reversed=true) doesn't drag the transport into Stop;
                // master scrubbing back leaves Dusk Studio rolling forward.
                session.pendingTransportAction.store (
                    (int) PendingTransportAction::SyncStop,
                    std::memory_order_release);
                mtcDriftWindowFrames = 0;
            }
            else if (mtcRolling && ! reversed && sPerFrame > 0.0)
            {
                // Freewheel + soft re-locate. Drift counter ticks only
                // when MTC actually advances a frame (not every audio
                // block) so kFreewheelReSyncWindow is in MTC-frame
                // units as the comment promises. Without the gate the
                // counter ticks at audio-block rate (~21 ms @ 48 k /
                // 1024 samples) and the window collapses to ~80 ms.
                if (mtcFrames != lastSeenMtcFrames)
                {
                    const auto mtcSamples = mtcAtBlockStart;
                    // While its re-locate waits, the chase measures the master
                    // against where that re-locate will land, so it neither asks
                    // again for the same jump nor misses a second one.
                    const bool asked = chaseLocate.target >= 0
                        && (session.pendingTransportPlayhead.load (std::memory_order_relaxed) == chaseLocate.target
                            || (transport.getPlayhead() == chaseLocate.target
                                && transport.getPlayhead() != transport.getCommittedPlayhead()));
                    const auto transportSamples = asked
                        ? chaseLocate.target + (midiSyncSampleClock - chaseLocate.clock)
                        : transportBlockStart;
                    const auto deltaSamples = transportSamples - mtcSamples;
                    const auto deltaFrames = std::llabs (
                        (std::int64_t) ((double) deltaSamples / sPerFrame));
                    if (deltaFrames > kFreewheelToleranceFrames)
                    {
                        if (++mtcDriftWindowFrames >= kFreewheelReSyncWindow)
                        {
                            requestChaseLocateRt (mtcSamples);
                            mtcDriftWindowFrames = 0;
                        }
                    }
                    else
                    {
                        mtcDriftWindowFrames = 0;
                    }
                    lastSeenMtcFrames = mtcFrames;
                }
            }
        }

        // Edge detector advances every block regardless of chaseEnabled
        // so re-enabling chase mid-roll observes the correct current
        // state (combined with the force-relock above this gives the
        // user "snap to MTC now" UX without missing edges that
        // happened while disabled).
        lastMtcRolling = mtcRolling;

        const float ext = midiSyncReceiver.getBpm();
        const bool extRolling = midiSyncReceiver.isRolling();
        session.externalBpm.store (ext, std::memory_order_relaxed);
        session.externalSyncRolling.store (extRolling, std::memory_order_relaxed);
        if (ext > 0.0f
            && session.externalSyncFollowsTempo.load (std::memory_order_relaxed))
        {
            session.tempoBpm.store (ext, std::memory_order_relaxed);
        }

        // Transport chase. Edge-triggered on the rolling flag so a
        // long-running Start signal doesn't restart the transport
        // every block. The actual play()/stop() calls are message-
        // thread - we signal via pendingTransportAction and let the
        // engine's existing timer drain it (same path MIDI Learn
        // transport bindings use).
        if (session.externalSyncChasesTransport.load (std::memory_order_relaxed))
        {
            if (extRolling && ! lastExtRolling)
            {
                session.pendingTransportAction.store (
                    (int) PendingTransportAction::Play,
                    std::memory_order_release);
            }
            else if (! extRolling && lastExtRolling)
            {
                session.pendingTransportAction.store (
                    (int) PendingTransportAction::SyncStop,
                    std::memory_order_release);
            }
        }
        lastExtRolling = extRolling;
    }
    else if (! offlineRender)
    {
        // Clear the readouts when no source is selected so the UI badge
        // doesn't stay frozen at the last value after the user turns
        // sync off.
        session.externalBpm.store (0.0f, std::memory_order_relaxed);
        session.externalSyncRolling.store (false, std::memory_order_relaxed);
        session.externalTimeCodeFrames  .store (0,     std::memory_order_relaxed);
        session.externalTimeCodeRolling .store (false, std::memory_order_relaxed);
        session.externalTimeCodeReversed.store (false, std::memory_order_relaxed);
        lastExtRolling = false;
    }
    if (! offlineRender)
        midiSyncSampleClock += numSamples;

    // MIDI Clock OUTPUT (master mode). Generates F8 + FA/FC (+ MTC) bytes into
    // a dusk scratch buffer and hands it to the out-bank's RT queue for the
    // pump thread to deliver. Uses the same monotonic sync clock so receiver +
    // emitter share a sample-time origin (matters when a user has Dusk Studio
    // as both slave AND master - rare but possible via a MIDI thru).
    // acquire pairs with the release stores in rebuildMidiBanks and
    // AudioSettingsView: any state the writer published before flipping the
    // index (the opened output port + its background-thread state) is visible
    // here before we route bytes to it.
    const int syncOutIdx = session.syncOutputIdx.load (std::memory_order_acquire);
    if (! offlineRender && syncOutIdx != lastSyncOutputIdx)
    {
        midiClockEmitter.reset();
        midiTimeCodeEmitter.reset();
        lastSyncOutputIdx = syncOutIdx;
    }
    const bool portReady = ! offlineRender && syncOutIdx >= 0 && midiOut.isOpen (syncOutIdx);
    const bool emitClock = portReady
                         && session.syncOutputEmitClock.load (std::memory_order_relaxed);
    const bool emitTimeCode = portReady
                            && session.syncOutputEmitTimeCode.load (std::memory_order_relaxed);
    if (emitClock || emitTimeCode)
    {
        // Rolling state from the engine's transport - the bytes drive
        // SLAVES, so they need to mirror Dusk Studio's local state, not the
        // external master's.
        const bool rolling = transportBlockState != Transport::State::Stopped;
        midiClockOutScratch.clear();

        if (emitClock)
        {
            const float emitBpm = session.tempoBpm.load (std::memory_order_relaxed);
            midiClockEmitter.generateBlock (midiSyncSampleClock - numSamples,
                                              numSamples, emitBpm, rolling,
                                              midiClockOutScratch);
        }
        if (emitTimeCode)
        {
            // MTC + Clock multiplex onto the same buffer; the emitter appends
            // its QF/sysex bytes after the clock bytes, delivered together.
            const auto rate = (MidiTimeCodeEmitter::FrameRate)
                session.syncOutputTimeCodeFrameRate.load (std::memory_order_relaxed);
            midiTimeCodeEmitter.generateBlock (midiSyncSampleClock - numSamples,
                                                  numSamples,
                                                  transportBlockStart,
                                                  rolling, rate,
                                                  midiClockOutScratch);
        }

        if (! midiClockOutScratch.isEmpty())
            midiOut.queueRt (syncOutIdx, kSyncOutputMidiStream, midiClockOutScratch,
                             currentSampleRate.load (std::memory_order_relaxed), context.cycleOffset);
    }

    // Held-MIDI-notes tracking for the chord display. Walk every drained
    // MIDI buffer and flip the per-note atomic on Note On / Note Off.
    // Treat NoteOn vel=0 as NoteOff (running-status convention). Cheap -
    // ~100 ns per event - and the SystemStatusBar's chord poll reads a
    // snapshot of the array off-thread.
    for (const auto& buf : perInputMidi)
    {
        if (buf.isEmpty()) continue;
        for (const auto meta : buf)
        {
            const auto& v = meta.getMessage();
            const auto* raw = v.getRawData();
            const int size = v.getRawDataSize();
            if (raw == nullptr || size < 3) continue;
            const auto type = (std::uint8_t) (raw[0] & 0xF0);
            const int n = (int) raw[1];
            const bool noteOn = type == 0x90 && raw[2] > 0;
            const bool noteOff = type == 0x80 || (type == 0x90 && raw[2] == 0);
            if (noteOn)
            {
                if (n >= 0 && n < Session::kNumMidiNotes)
                    session.heldMidiNotes[(size_t) n].store (true,
                                                                std::memory_order_relaxed);
            }
            else if (noteOff)
            {
                if (n >= 0 && n < Session::kNumMidiNotes)
                    session.heldMidiNotes[(size_t) n].store (false,
                                                                std::memory_order_relaxed);
            }
        }
    }

    // MIDI controller bindings - apply BEFORE the per-track filter so a
    // bound CC drives its target regardless of which track the message
    // happens to be addressed to. Lock-free acquire-load of the binding
    // snapshot (mutated only on the message thread via AtomicSnapshot's
    // copy-and-swap). Continuous targets write atoms directly; transport
    // actions queue into pendingTransportAction (engine.play/stop/record
    // aren't RT-safe). Observe source edges before binding fanout, including
    // releases while no binding is published. Note releases only rearm edges;
    // they never drive controls or MIDI Learn.
    const auto bindingGeneration = session.midiBindings.generation();
    const auto* bindings = session.midiBindings.read();
    const bool hasBindings = bindings != nullptr && ! bindings->empty();
    if (bindings != pickupSnapshotKey || bindingGeneration != pickupGeneration)
    {
        pickupGeneration = bindingGeneration;
        pickupSnapshotKey = bindings;
        pickupLatched.fill (0);
        pickupPrevIn.fill (-1.0f);
        bankedButtonDown.fill (0);
        for (auto& banks : controllerBanks) banks.fill (-1);
        hasControllerBindings = hasBindings && std::any_of (bindings->begin(), bindings->end(),
            [] (const MidiBinding& b) { return b.controller.has_value(); });
    }
    {
        for (std::size_t input = 0; input < perInputMidi.size(); ++input)
        {
            auto& buf = perInputMidi[input];
            auto& edges = midiButtonEdges[input];
            if (buf.isEmpty()) continue;
            auto& banks = controllerBanks[input];
            const auto& port = midiIn.getDevices()[input].identifier;
            if (hasControllerBindings) controllerPassthrough.clear();
            for (const auto meta : buf)
            {
                const auto& v = meta.getMessage();
                const auto* raw = v.getRawData();
                const int size = v.getRawDataSize();
                MidiBindingTrigger tg = MidiBindingTrigger::CC;
                int dn = 0, val = 0;
                bool noteRelease = false;
                if (raw == nullptr || size < 1) continue;
                const auto type = (std::uint8_t) (raw[0] & 0xF0);
                const int ch = type != 0xF0 ? (int) (raw[0] & 0x0F) + 1 : 0;
                bool rising = type == 0xB0 && size >= 3 && edges.controller (ch, raw[1], raw[2]);
                std::size_t controllerRow = 0;
                if (hasControllerBindings)
                {
                    bool reserved = false;
                    if (type == 0xB0 && size >= 3)
                    {
                        for (std::size_t row = 0; row < bindings->size(); ++row)
                        {
                            const auto& b = (*bindings)[row];
                            if (! b.controller) continue;
                            const auto& cc = *b.controller;
                            if (! cc.input.empty() && cc.input != port) continue;
                            if (raw[1] == 0 && cc.bankChannel == ch)
                            {
                                banks[static_cast<std::size_t> (ch - 1)] = raw[2];
                                reserved = true;
                                break;
                            }
                            if (b.channel != ch || b.dataNumber != raw[1]) continue;
                            reserved = true;
                            if (raw[2] < 64 && row < bankedButtonDown.size()) bankedButtonDown[row] = 0;
                            if (controllerRow == 0 && cc.selected (banks)) controllerRow = row + 1;
                        }
                    }
                    if (! reserved)
                        controllerPassthrough.addEvent (raw, size, meta.samplePosition);
                    else if (controllerRow == 0)
                        continue;
                }
                if (type == 0xB0 && size >= 3)
                {
                    tg = MidiBindingTrigger::CC;
                    dn = raw[1];
                    val = raw[2];
                }
                else if ((type == 0x90 || type == 0x80) && size >= 3)
                {
                    tg = MidiBindingTrigger::Note;
                    dn = raw[1];
                    val = type == 0x80 ? 0 : raw[2];
                    rising = edges.note (ch, dn, val);
                    noteRelease = val == 0;
                }
                else if (type == 0xE0 && size >= 3)
                {
                    tg = MidiBindingTrigger::PitchBend;
                    val = (int) raw[1] | ((int) raw[2] << 7);
                }
                else if (size >= 6 && raw[0] == 0xF0 && raw[1] == 0x7F
                         && raw[3] == 0x06 && raw[5] == 0xF7)
                {
                    tg = MidiBindingTrigger::MmcCommand;
                    dn = raw[4];
                    val = 127;
                }
                else continue;
                if (noteRelease) continue;

                // Learn capture - take the first matching event when a
                // learn target is pending. Audio-thread CAS-store; the
                // message thread drains and appends a binding, then
                // clears midiLearnPending. We still apply normal binding
                // matching below so a freshly-captured CC also drives
                // its target on the same block (cheap, harmless).
                if (session.midiLearnPending.load (std::memory_order_relaxed) >= 0
                    && ! learnCaptureIsValid (session.midiLearnCapture.load (std::memory_order_relaxed)))
                {
                    session.midiLearnCapture.store (
                        packLearnCapture (tg, ch, dn, controllerRow, bindingGeneration), std::memory_order_relaxed);
                }

                if (! hasBindings) continue;
                for (const auto& sourceBinding : *bindings)
                {
                    if (! sourceBinding.sourceMatches (ch, dn, tg)) continue;
                    if (! sourceBinding.isValid()) continue;
                    const auto row = static_cast<std::size_t> (&sourceBinding - bindings->data());
                    bool buttonDown = rising;
                    if (sourceBinding.controller)
                    {
                        const auto& cc = *sourceBinding.controller;
                        if ((! cc.input.empty() && cc.input != port) || ! cc.selected (banks))
                            continue;
                        if (cc.bankChannel != 0 && row < bankedButtonDown.size())
                            buttonDown = val >= 64 && std::exchange (bankedButtonDown[row], std::uint8_t { 1 }) == 0;
                    }

                    // Resolve bank-relative targets up front so the switch
                    // below stays one big case per absolute target. For
                    // bank-relative variants `targetIndex` is a position
                    // 0..kBankSize-1 (or packed pos*N+sub); rewrite into the
                    // matching absolute target + absolute track index by
                    // adding activeBank * kBankSize to the position. The
                    // load is relaxed because the bank index is written
                    // only from the message thread - a page press, or the
                    // console's poll tick mirroring the MCU surface and
                    // any move a resize queued for it - and a binding
                    // resolving against the previous bank for one block
                    // is not worth ordering the whole dispatch for.
                    // Copy only the scalar dispatch fields. The published
                    // snapshot owns the VST3 selector for the whole block.
                    MidiBindingDispatch b { sourceBinding.target, sourceBinding.targetIndex,
                                            sourceBinding.paramIndex, sourceBinding.trigger,
                                            sourceBinding.buttonMode };
                    if (isBankRelativeTarget (b.target))
                    {
                        const int bank = session.activeBank
                                              .load (std::memory_order_relaxed);
                        const int base = bank * Session::kBankSize;
                        switch (b.target)
                        {
                            case MidiBindingTarget::TrackFaderBank:
                                b.target = MidiBindingTarget::TrackFader;
                                b.targetIndex = base + b.targetIndex;
                                break;
                            case MidiBindingTarget::TrackPanBank:
                                b.target = MidiBindingTarget::TrackPan;
                                b.targetIndex = base + b.targetIndex;
                                break;
                            case MidiBindingTarget::TrackMuteBank:
                                b.target = MidiBindingTarget::TrackMute;
                                b.targetIndex = base + b.targetIndex;
                                break;
                            case MidiBindingTarget::TrackSoloBank:
                                b.target = MidiBindingTarget::TrackSolo;
                                b.targetIndex = base + b.targetIndex;
                                break;
                            case MidiBindingTarget::TrackArmBank:
                                b.target = MidiBindingTarget::TrackArm;
                                b.targetIndex = base + b.targetIndex;
                                break;
                            case MidiBindingTarget::TrackAuxSendBank:
                            {
                                const int pos = b.targetIndex / kPackedAuxLanes;
                                const int aux = b.targetIndex % kPackedAuxLanes;
                                b.target = MidiBindingTarget::TrackAuxSend;
                                b.targetIndex = packTrackAux (base + pos, aux);
                                break;
                            }
                            case MidiBindingTarget::TrackHpfFreqBank:
                                b.target = MidiBindingTarget::TrackHpfFreq;
                                b.targetIndex = base + b.targetIndex;
                                break;
                            case MidiBindingTarget::TrackEqGainBank:
                            case MidiBindingTarget::TrackEqFreqBank:
                            case MidiBindingTarget::TrackEqQBank:
                            {
                                const int pos = b.targetIndex / kPackedEqBands;
                                const int band = b.targetIndex % kPackedEqBands;
                                b.target = b.target == MidiBindingTarget::TrackEqGainBank ? MidiBindingTarget::TrackEqGain
                                         : b.target == MidiBindingTarget::TrackEqFreqBank ? MidiBindingTarget::TrackEqFreq
                                                                                          : MidiBindingTarget::TrackEqQ;
                                b.targetIndex = packTrackEqBand (base + pos, band);
                                break;
                            }
                            case MidiBindingTarget::TrackCompThreshBank:
                                b.target = MidiBindingTarget::TrackCompThresh;
                                b.targetIndex = base + b.targetIndex;
                                break;
                            case MidiBindingTarget::TrackCompMakeupBank:
                                b.target = MidiBindingTarget::TrackCompMakeup;
                                b.targetIndex = base + b.targetIndex;
                                break;
                            case MidiBindingTarget::TrackPluginParamBank:
                                b.target = MidiBindingTarget::TrackPluginParam;
                                b.targetIndex = base + b.targetIndex;
                                break;
                            default: break;
                        }
                    }

                    // 7-bit (CC/Note vel) and 14-bit (pitch-bend) sources
                    // normalize to a common 0..1 fraction. `pressed` is the
                    // trigger for discrete (toggle) targets - its
                    // definition depends on `buttonMode` so latching
                    // controllers (D-type buttons that alternate 127/0
                    // each press, e.g. Panorama T6 in some modes) toggle
                    // once per physical press instead of every other.
                    //
                    // MMC commands are one-shot events with no value - treat
                    // them as fully-pressed (frac = 1, pressed = true) so a
                    // bound transport / arm target fires on receipt.
                    float frac;
                    bool pressed;
                    if (b.trigger == MidiBindingTrigger::MmcCommand)
                    {
                        frac = 1.0f; pressed = true;
                    }
                    else if (b.trigger == MidiBindingTrigger::PitchBend)
                    {
                        frac = (float) val / 16383.0f; pressed = val >= 8192;
                    }
                    else
                    {
                        frac = sourceBinding.controller ? sourceBinding.controller->map (val)
                                                        : (float) val / 127.0f;
                        pressed = (b.buttonMode == MidiButtonMode::Toggle)
                                      ? true : buttonDown;
                    }

                    // Soft takeover (pickup): an absolute controller snaps the
                    // target to its own position on first touch. When enabled,
                    // a continuous binding stays dormant until the controller
                    // lands near - or sweeps across - the parameter's current
                    // position, then latches and tracks 1:1. Latch state is
                    // keyed by snapshot index and reset whenever the bindings
                    // snapshot is republished (edits re-arm the pickup).
                    if (midiSoftTakeover.load (std::memory_order_relaxed)
                        && b.trigger != MidiBindingTrigger::MmcCommand)
                    {
                        if (row < pickupLatched.size() && ! pickupLatched[row])
                        {
                            float cur = currentFracForTarget (session, b);
                            if (cur >= 0.0f)   // continuous, readable target
                            {
                                // A calibrated fader can top out below the software maximum.
                                if (sourceBinding.controller && ! sourceBinding.controller->curve.empty())
                                {
                                    const auto& points = sourceBinding.controller->curve;
                                    const auto limits = std::minmax_element (points.begin(), points.end(),
                                        [] (const auto& a, const auto& other) { return a.second < other.second; });
                                    cur = std::clamp (cur, limits.first->second, limits.second->second);
                                }
                                constexpr float kPickupEps = 2.0f / 127.0f;
                                const float prev = pickupPrevIn[row];
                                const bool atCurrent = std::abs (frac - cur) <= kPickupEps;
                                const bool crossed   = prev >= 0.0f
                                                      && (prev - cur) * (frac - cur) <= 0.0f;
                                if (atCurrent || crossed)
                                {
                                    pickupLatched[row] = 1;
                                }
                                else
                                {
                                    pickupPrevIn[row] = frac;
                                    continue;   // dormant until pickup
                                }
                            }
                        }
                    }

                    switch (b.target)
                    {
                        case MidiBindingTarget::TransportPlay:
                            if (pressed) session.pendingTransportAction.store (
                                (int) PendingTransportAction::Play, std::memory_order_release);
                            break;
                        case MidiBindingTarget::TransportStop:
                            if (pressed) session.pendingTransportAction.store (
                                (int) PendingTransportAction::Stop, std::memory_order_release);
                            break;
                        case MidiBindingTarget::TransportRecord:
                            if (pressed) session.pendingTransportAction.store (
                                (int) PendingTransportAction::Record, std::memory_order_release);
                            break;
                        case MidiBindingTarget::TransportToggle:
                            if (pressed) session.pendingTransportAction.store (
                                (int) PendingTransportAction::Toggle, std::memory_order_release);
                            break;

                        case MidiBindingTarget::TrackFader:
                            if (b.targetIndex >= 0 && b.targetIndex < Session::kNumTracks)
                            {
                                // CC/Note: linear -90..+12 dB. PitchBend: the
                                // Mackie taper (faderBindingFracToDb) so an
                                // MCU-style motor fader tracks its printed
                                // scale - 0 dB at ~3/4 throw, bottom at -100 dB
                                // (below kFaderInfThreshDb, hard-muted).
                                const float db = faderBindingFracToDb (
                                    frac, b.trigger == MidiBindingTrigger::PitchBend);
                                session.setTrackFaderGrouped (b.targetIndex, db);
                            }
                            break;
                        case MidiBindingTarget::TrackPan:
                            if (b.targetIndex >= 0 && b.targetIndex < Session::kNumTracks)
                            {
                                const float p = frac * 2.0f - 1.0f;
                                session.track (b.targetIndex).strip.pan.store (
                                    p, std::memory_order_relaxed);
                            }
                            break;
                        case MidiBindingTarget::TrackMute:
                            if (pressed && b.targetIndex >= 0 && b.targetIndex < Session::kNumTracks)
                            {
                                auto& a = session.track (b.targetIndex).strip.mute;
                                a.store (! a.load (std::memory_order_relaxed),
                                          std::memory_order_relaxed);
                            }
                            break;
                        case MidiBindingTarget::TrackSolo:
                            if (pressed && b.targetIndex >= 0 && b.targetIndex < Session::kNumTracks)
                            {
                                // Route through Session helper so the
                                // soloTrackCount RT counter stays in sync.
                                // Direct atom store bypasses the counter
                                // -> audio thread misjudges "any soloed?".
                                const bool was = session.track (b.targetIndex).strip.solo
                                                       .load (std::memory_order_relaxed);
                                session.setTrackSoloed (b.targetIndex, ! was);
                            }
                            break;
                        case MidiBindingTarget::TrackArm:
                            if (pressed && b.targetIndex >= 0 && b.targetIndex < Session::kNumTracks)
                            {
                                // Same counter-consistency reason as solo
                                // above: setTrackArmed maintains
                                // armedTrackCount which gates the
                                // "any-armed" fast path.
                                const bool was = session.track (b.targetIndex).recordArmed
                                                       .load (std::memory_order_relaxed);
                                session.setTrackArmed (b.targetIndex, ! was);
                            }
                            break;
                        case MidiBindingTarget::TrackAuxSend:
                        {
                            // Decode the packed (track, aux) index and map
                            // the 0..1 fraction onto the aux-send dB range.
                            // A zero-position source lands on the kAuxSendOffDb
                            // sentinel so a fully-down controller hard-mutes the
                            // send (matches the UI knob's CCW behaviour).
                            const int trk = unpackTrackAuxTrack (b.targetIndex);
                            const int aux = unpackTrackAuxLane  (b.targetIndex);
                            if (trk >= 0 && trk < Session::kNumTracks
                                && aux >= 0 && aux < ChannelStripParams::kNumAuxSends)
                            {
                                const float db = (val == 0)
                                    ? ChannelStripParams::kAuxSendOffDb
                                    : ChannelStripParams::kAuxSendMinDb
                                       + frac * (ChannelStripParams::kAuxSendMaxDb
                                                 - ChannelStripParams::kAuxSendMinDb);
                                session.track (trk).strip.auxSendDb[(size_t) aux]
                                    .store (db, std::memory_order_relaxed);
                            }
                            break;
                        }
                        case MidiBindingTarget::TrackHpfFreq:
                        {
                            // Zero-position maps to kHpfOffHz (bypass sentinel).
                            // Above zero is log-mapped across the band so the
                            // perceived sweep stays linear.
                            if (b.targetIndex >= 0 && b.targetIndex < Session::kNumTracks)
                            {
                                float freq;
                                if (val == 0)
                                {
                                    freq = ChannelStripParams::kHpfOffHz;
                                }
                                else
                                {
                                    freq = ChannelStripParams::kHpfMinHz
                                         * std::exp (kHpfLogRange * frac);
                                }
                                session.track (b.targetIndex).strip
                                    .moveEqFreq (ChannelStripParams::EqFreq::Hpf, freq);
                            }
                            break;
                        }
                        case MidiBindingTarget::TrackEqGain:
                        {
                            // 0..1 fraction -> -15..+15 dB linearly. Band index
                            // 0=LF, 1=LM, 2=HM, 3=HF; the apply path writes
                            // the matching atom on the strip.
                            const int trk  = unpackTrackEqTrack (b.targetIndex);
                            const int band = unpackTrackEqBand  (b.targetIndex);
                            if (trk >= 0 && trk < Session::kNumTracks
                                && band >= 0 && band < kPackedEqBands)
                            {
                                const float db = -15.0f + frac * 30.0f;
                                auto& strip = session.track (trk).strip;
                                switch (band)
                                {
                                    case 0: strip.moveEqBand (strip.lfGainDb, db); break;
                                    case 1: strip.moveEqBand (strip.lmGainDb, db); break;
                                    case 2: strip.moveEqBand (strip.hmGainDb, db); break;
                                    case 3: strip.moveEqBand (strip.hfGainDb, db); break;
                                }
                            }
                            break;
                        }
                        case MidiBindingTarget::TrackEqFreq:
                        {
                            // Per-band frequency, log-mapped over each band's range
                            // (LF/LM/HM/HF have distinct min/max - see ChannelStripParams).
                            const int trk  = unpackTrackEqTrack (b.targetIndex);
                            const int band = unpackTrackEqBand  (b.targetIndex);
                            if (trk >= 0 && trk < Session::kNumTracks
                                && band >= 0 && band < kPackedEqBands)
                            {
                                auto logFreq = [frac] (float lo, float hi)
                                { return lo * std::exp (frac * std::log (hi / lo)); };
                                auto& strip = session.track (trk).strip;
                                switch (band)
                                {
                                    case 0: strip.moveEqFreq (ChannelStripParams::EqFreq::Lf, logFreq (ChannelStripParams::kLfFreqMin, ChannelStripParams::kLfFreqMax)); break;
                                    case 1: strip.moveEqFreq (ChannelStripParams::EqFreq::Lm, logFreq (ChannelStripParams::kLmFreqMin, ChannelStripParams::kLmFreqMax)); break;
                                    case 2: strip.moveEqFreq (ChannelStripParams::EqFreq::Hm, logFreq (ChannelStripParams::kHmFreqMin, ChannelStripParams::kHmFreqMax)); break;
                                    case 3: strip.moveEqFreq (ChannelStripParams::EqFreq::Hf, logFreq (ChannelStripParams::kHfFreqMin, ChannelStripParams::kHfFreqMax)); break;
                                }
                            }
                            break;
                        }
                        case MidiBindingTarget::TrackEqQ:
                        {
                            // Only the two bell bands carry a Q (LM / HM); LF / HF are
                            // shelves and ignore this target.
                            const int trk  = unpackTrackEqTrack (b.targetIndex);
                            const int band = unpackTrackEqBand  (b.targetIndex);
                            if (trk >= 0 && trk < Session::kNumTracks)
                            {
                                const float q = ChannelStripParams::kBandQMin
                                    + frac * (ChannelStripParams::kBandQMax - ChannelStripParams::kBandQMin);
                                auto& strip = session.track (trk).strip;
                                if (band == 1) strip.moveEqBand (strip.lmQ, q);
                                else if (band == 2) strip.moveEqBand (strip.hmQ, q);
                            }
                            break;
                        }
                        case MidiBindingTarget::TrackCompThresh:
                        case MidiBindingTarget::TrackCompMakeup:
                        {
                            // The comp map sweeps the CC across the host range
                            // of whichever parameter the strip's CURRENT mode
                            // plays for the role, so one binding follows the
                            // user's mode switches.
                            if (b.targetIndex < 0 || b.targetIndex >= Session::kNumTracks)
                                break;
                            auto& strip = session.track (b.targetIndex).strip;
                            comp::applyTrackRoleFrac (strip,
                                                      b.target == MidiBindingTarget::TrackCompMakeup
                                                          ? comp::Role::Makeup : comp::Role::Threshold,
                                                      frac);
                            strip.armComp();
                            break;
                        }
                        case MidiBindingTarget::BusFader:
                            if (b.targetIndex >= 0 && b.targetIndex < Session::kNumBuses)
                            {
                                const float db = faderBindingFracToDb (
                                    frac, b.trigger == MidiBindingTrigger::PitchBend);
                                session.bus (b.targetIndex).strip.faderDb.store (
                                    db, std::memory_order_relaxed);
                            }
                            break;
                        case MidiBindingTarget::BusPan:
                            if (b.targetIndex >= 0 && b.targetIndex < Session::kNumBuses)
                            {
                                const float p = frac * 2.0f - 1.0f;
                                session.bus (b.targetIndex).strip.pan.store (
                                    p, std::memory_order_relaxed);
                            }
                            break;
                        case MidiBindingTarget::BusHpfFreq:
                            // As the track HPF: the bottom of the travel is
                            // OFF, the rest log-maps across the sweep.
                            if (b.targetIndex >= 0 && b.targetIndex < Session::kNumBuses)
                            {
                                const float freq = val == 0
                                    ? BusParams::kHpfOffHz
                                    : BusParams::kHpfMinHz * std::exp (kBusHpfLogRange * frac);
                                session.bus (b.targetIndex).strip.moveHpf (freq);
                            }
                            break;
                        case MidiBindingTarget::BusMute:
                            if (pressed && b.targetIndex >= 0 && b.targetIndex < Session::kNumBuses)
                            {
                                auto& a = session.bus (b.targetIndex).strip.mute;
                                a.store (! a.load (std::memory_order_relaxed),
                                          std::memory_order_relaxed);
                            }
                            break;
                        case MidiBindingTarget::BusSolo:
                            // Routes through Session::setBusSoloed so the
                            // anyBusSoloed counter stays in sync (the audio
                            // thread relies on it for O(1) "is any bus
                            // soloed?" checks).
                            if (pressed && b.targetIndex >= 0 && b.targetIndex < Session::kNumBuses)
                            {
                                const bool was = session.bus (b.targetIndex)
                                                       .strip.solo.load (std::memory_order_relaxed);
                                session.setBusSoloed (b.targetIndex, ! was);
                            }
                            break;
                        case MidiBindingTarget::TrackPluginParam:
                        {
                            // 0..1 fraction targets the strip's plugin slot
                            // at the param index stored in the binding
                            // (filled at learn-resolve time from the slot's
                            // last-touched tracker). paramIndex >= 0 is
                            // enforced here so the apply site matches the
                            // inline-validation pattern other targets use;
                            // the setters also no-op on out-of-range as a
                            // second line of defence. A native host owns the
                            // insert when loaded - same precedence as the
                            // audio chain (CLAP -> LV2 -> VST3 -> JUCE).
                            if (b.targetIndex >= 0
                                && b.targetIndex < Session::kNumTracks
                                && b.paramIndex >= 0)
                            {
                                auto& strip = getChannelStrip (b.targetIndex);
                                const auto& parameter = sourceBinding.target == MidiBindingTarget::TrackPluginParamBank
                                    ? sourceBinding.vst3BankParameters[(size_t) (b.targetIndex / Session::kBankSize)]
                                    : sourceBinding.vst3Parameter;
                                if (parameter)
                                {
#if DUSKSTUDIO_HAS_NATIVE_VST3
                                    if (parameter->id && strip.isNativeVst3Loaded())
                                        strip.getNativeVst3Slot().queueParamIdBinding (
                                            *parameter->id, parameter->classReference, frac);
#endif
                                    break;
                                }
                                if (sourceBinding.target == MidiBindingTarget::TrackPluginParamBank)
                                {
                                    b.paramIndex = sourceBinding.paramIndexForBank (b.targetIndex / Session::kBankSize);
                                    if (b.paramIndex < 0) break;
                                }
#if DUSKSTUDIO_HAS_NATIVE_CLAP
                                if (strip.isNativeClapLoaded())
                                {
                                    strip.getNativeClapSlot()
                                        .queueParamBinding ((uint32_t) b.paramIndex, frac);
                                    break;
                                }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
                                if (strip.isNativeLv2Loaded())
                                {
                                    strip.getNativeLv2Slot()
                                        .queueParamBinding ((uint32_t) b.paramIndex, frac);
                                    break;
                                }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
                                if (strip.isNativeVst3Loaded())
                                {
                                    strip.getNativeVst3Slot()
                                        .queueParamBinding ((uint32_t) b.paramIndex, frac);
                                    break;
                                }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
                                if (strip.isNativeAuLoaded())
                                {
                                    strip.getNativeAuSlot()
                                        .queueParamBinding ((uint32_t) b.paramIndex, frac);
                                    break;
                                }
#endif
                                if (strip.isBuiltinLoaded())
                                {
                                    strip.getBuiltinSlot()
                                        .queueParamBinding ((uint32_t) b.paramIndex, frac);
                                    break;
                                }
                                strip.getPluginSlot()
                                    .setParamNormalised (b.paramIndex, frac);
                            }
                            break;
                        }
                        case MidiBindingTarget::AuxPluginParam:
                        {
                            // Same shape as TrackPluginParam: the loaded host
                            // owns the slot (CLAP -> LV2 -> VST3 -> JUCE).
                            if (b.targetIndex >= 0
                                && b.targetIndex < Session::kNumAuxLanes
                                && b.paramIndex >= 0)
                            {
                                auto& lane = auxLaneStrips[(size_t) b.targetIndex];
                                if (const auto& parameter = sourceBinding.vst3Parameter)
                                {
#if DUSKSTUDIO_HAS_NATIVE_VST3
                                    if (parameter->id && lane.isNativeVst3Loaded (0))
                                        lane.getNativeVst3Slot (0).queueParamIdBinding (
                                            *parameter->id, parameter->classReference, frac);
#endif
                                    break;
                                }
#if DUSKSTUDIO_HAS_NATIVE_CLAP
                                if (lane.isNativeClapLoaded (0))
                                {
                                    lane.getNativeClapSlot (0)
                                        .queueParamBinding ((uint32_t) b.paramIndex, frac);
                                    break;
                                }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
                                if (lane.isNativeLv2Loaded (0))
                                {
                                    lane.getNativeLv2Slot (0)
                                        .queueParamBinding ((uint32_t) b.paramIndex, frac);
                                    break;
                                }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
                                if (lane.isNativeVst3Loaded (0))
                                {
                                    lane.getNativeVst3Slot (0)
                                        .queueParamBinding ((uint32_t) b.paramIndex, frac);
                                    break;
                                }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
                                if (lane.isNativeAuLoaded (0))
                                {
                                    lane.getNativeAuSlot (0)
                                        .queueParamBinding ((uint32_t) b.paramIndex, frac);
                                    break;
                                }
#endif
                                if (lane.isBuiltinLoaded (0))
                                {
                                    lane.getBuiltinSlot (0)
                                        .queueParamBinding ((uint32_t) b.paramIndex, frac);
                                    break;
                                }
                                lane.getPluginSlot (0)
                                    .setParamNormalised (b.paramIndex, frac);
                            }
                            break;
                        }
                        case MidiBindingTarget::AuxLaneFader:
                            if (b.targetIndex >= 0 && b.targetIndex < Session::kNumAuxLanes)
                            {
                                const float db = faderBindingFracToDb (
                                    frac, b.trigger == MidiBindingTrigger::PitchBend);
                                session.auxLane (b.targetIndex).params.returnLevelDb
                                    .store (db, std::memory_order_relaxed);
                            }
                            break;
                        case MidiBindingTarget::AuxLaneMute:
                            if (pressed && b.targetIndex >= 0 && b.targetIndex < Session::kNumAuxLanes)
                            {
                                auto& a = session.auxLane (b.targetIndex).params.mute;
                                a.store (! a.load (std::memory_order_relaxed),
                                          std::memory_order_relaxed);
                            }
                            break;

                        case MidiBindingTarget::MasterFader:
                        {
                            const float db = faderBindingFracToDb (
                                frac, b.trigger == MidiBindingTrigger::PitchBend);
                            session.master().faderDb.store (db, std::memory_order_relaxed);
                            break;
                        }

                        // Per-track discrete expansion toggles. `pressed` covers
                        // both Press (rising-edge from upstream) and
                        // Toggle (every-message from upstream) button
                        // modes - the binding-decoder normalises both
                        // into a single rising edge here.
                        case MidiBindingTarget::TrackEqEnabled:
                            if (pressed && b.targetIndex >= 0
                                && b.targetIndex < Session::kNumTracks)
                            {
                                auto& a = session.track (b.targetIndex).strip.eqEnabled;
                                a.store (! a.load (std::memory_order_relaxed),
                                          std::memory_order_relaxed);
                            }
                            break;
                        case MidiBindingTarget::TrackCompEnabled:
                            if (pressed && b.targetIndex >= 0
                                && b.targetIndex < Session::kNumTracks)
                            {
                                auto& a = session.track (b.targetIndex).strip.compEnabled;
                                a.store (! a.load (std::memory_order_relaxed),
                                          std::memory_order_relaxed);
                            }
                            break;
                        case MidiBindingTarget::TrackInsertBypass:
                            // Bypasses the per-channel HARDWARE insert. The
                            // channel-strip mixer routes around the
                            // hardware-insert slot when enabled=false; the
                            // plugin slot is a separate gate (bypassed
                            // through the slot's own bypassed flag, not
                            // this MIDI target).
                            if (pressed && b.targetIndex >= 0
                                && b.targetIndex < Session::kNumTracks)
                            {
                                auto& a = session.track (b.targetIndex)
                                              .hardwareInsert.enabled;
                                a.store (! a.load (std::memory_order_relaxed),
                                          std::memory_order_relaxed);
                            }
                            break;

                        case MidiBindingTarget::TrackAuxSendPrePost:
                        {
                            if (! pressed) break;
                            const int track = unpackTrackAuxTrack (b.targetIndex);
                            const int aux   = unpackTrackAuxLane  (b.targetIndex);
                            if (track < 0 || track >= Session::kNumTracks) break;
                            if (aux   < 0 || aux   >= ChannelStripParams::kNumAuxSends) break;
                            auto& a = session.track (track).strip
                                          .auxSendPreFader[(size_t) aux];
                            a.store (! a.load (std::memory_order_relaxed),
                                      std::memory_order_relaxed);
                            break;
                        }

                        // Bus EQ gain (packed bus * kBusEqBands + band)
                        case MidiBindingTarget::BusEqGain:
                        {
                            const int bus  = unpackBusEqBus  (b.targetIndex);
                            const int band = unpackBusEqBand (b.targetIndex);
                            if (bus < 0 || bus >= Session::kNumBuses) break;
                            // The bus Tone EQ's -9..+9 dB band range.
                            const float db = -9.0f + frac * 18.0f;
                            auto& strip = session.bus (bus).strip;
                            switch (band)
                            {
                                case 0: strip.moveEqGain (strip.eqLfGainDb,  db); break;
                                case 1: strip.moveEqGain (strip.eqMidGainDb, db); break;
                                case 2: strip.moveEqGain (strip.eqHfGainDb,  db); break;
                                default: break;
                            }
                            break;
                        }

                        // Master section (one master - targetIndex unused)
                        case MidiBindingTarget::MasterEqLfBoost:
                            // Pultec low-boost: 0..10 (per
                            // MasterBusParams::eqLfBoost doc comment).
                            session.master().eqLfBoost.store (
                                frac * 10.0f, std::memory_order_relaxed);
                            break;
                        case MidiBindingTarget::MasterEqHfBoost:
                            session.master().eqHfBoost.store (
                                frac * 10.0f, std::memory_order_relaxed);
                            break;
                        // The master's Bus-mode threshold, makeup and ratio
                        // steps, across their host ranges. The master
                        // compressor's engage switch is its own: a bound
                        // control leaves it as it is.
                        case MidiBindingTarget::MasterCompThresh:
                            comp::applyRoleFrac (session.master().comp, comp::kBusMode,
                                                 comp::Role::Threshold, frac);
                            break;
                        case MidiBindingTarget::MasterCompMakeup:
                            comp::applyRoleFrac (session.master().comp, comp::kBusMode,
                                                 comp::Role::Makeup, frac);
                            break;
                        case MidiBindingTarget::MasterCompRatio:
                            comp::applyRoleFrac (session.master().comp, comp::kBusMode,
                                                 comp::Role::Ratio, frac);
                            break;

                        case MidiBindingTarget::None:
                            break;
                    }
                }
            }
            if (hasControllerBindings) std::swap (buf, controllerPassthrough);
        }
    }

    // Mastering stage runs an entirely different signal flow: stereo file ->
    // MasteringChain -> output. No track processing, no aux/master, no
    // recorder. We share `mixL/mixR` as scratch so we don't allocate on
    // the audio thread. A realtime bounce started here prints the mix, so the
    // mixer runs until it is done.
    if (stage.load (std::memory_order_acquire) == Stage::Mastering
        && ! rtBounceHoldsMixer.load (std::memory_order_acquire))
    {
        // The mixer's blocks stop here, and what its compressor stages held
        // must not play when they start again.
        stripCompStage.markGap();
        busCompStage.markGap();
        masterCompStage.markGap();
        auto stopped = captureHostedTransport (Transport::State::Stopped, transportBlockStart,
            transportLoopEnabled, transportLoopStart, transportLoopEnd);
        const double sampleRate = currentSampleRate.load (std::memory_order_relaxed);
        if (! std::isfinite (sampleRate) || sampleRate <= 0.0)
            stopped.timeInSeconds = stopped.ppqPosition = stopped.ppqLoopStart = stopped.ppqLoopEnd
                = std::numeric_limits<double>::quiet_NaN();
        hostedTransport.publish (&stopped);
        const auto block = masteringPlayer.process (mixL.data(), mixR.data(), numSamples);
        const bool capturePhase = ! context.offlineRender && block.stable && block.completeSourceRead
                               && session.mastering().phase.enabled.load (std::memory_order_relaxed);
        const auto gatedBlocks = getGatedBlockCount();
        if (capturePhase && (! phaseContinuityValid || gatedBlocks != phaseGatedBlockCount
            || block.revision != previousPhaseBlock.revision
            || (block.playing && previousPhaseBlock.playing && block.sourceStart != previousPhaseBlock.sourceEnd)))
            masteringChain.getPhaseFeed().markDiscontinuity();
        masteringChain.processInPlace (mixL.data(), mixR.data(), numSamples, capturePhase);
        masteringWasProcessing = true;
        previousPhaseBlock = block;
        phaseGatedBlockCount = gatedBlocks;
        phaseContinuityValid = capturePhase;

        // Monitoring follows the analysis tap and is never part of an export.
        if (! context.offlineRender)
        {
            masteringMonoMix.setTargetValue (getMasteringMonoMonitor() ? 1.0f : 0.0f);
            if (masteringMonoMix.isSmoothing() || masteringMonoMix.getCurrentValue() > 0.0f)
                for (int i = 0; i < numSamples; ++i)
                {
                    const float mix = masteringMonoMix.getNextValue();
                    const float mid = 0.5f * mixL[(size_t) i] + 0.5f * mixR[(size_t) i];
                    if (mix >= 1.0f)
                        mixL[(size_t) i] = mixR[(size_t) i] = mid;
                    else
                    {
                        mixL[(size_t) i] += mix * (mid - mixL[(size_t) i]);
                        mixR[(size_t) i] += mix * (mid - mixR[(size_t) i]);
                    }
                }
        }

        writeMasterMixToOutput (outputChannelData, numOutputChannels, numSamples, context.offlineRender);

        const auto sr = currentSampleRate.load (std::memory_order_relaxed);
        if (sr > 0.0)
        {
            const double bufferMs = 1000.0 * (double) numSamples / sr;
            // Multiply by cached reciprocal instead of calling
            // highResolutionTicksToSeconds (which does an internal divide
            // every call). secondsPerTick is set in prepareForSelfTest.
            const double elapsedMs = (double) (juce::Time::getHighResolutionTicks() - callbackStart)
                                         * secondsPerTick * 1000.0;
            if (elapsedMs > bufferMs)
                noteEngineXRun();

            // Drive the same DSP-load smoother the mix path uses, so the badge
            // keeps updating in Mastering (this branch returns before the
            // shared cpuUsage update below).
            if (bufferMs > 0.0)
            {
                const float instant = (float) std::clamp (elapsedMs / bufferMs, 0.0, 2.0);
                const float prev = cpuUsage.load (std::memory_order_relaxed);
                cpuUsage.store (prev + 0.2f * (instant - prev), std::memory_order_relaxed);
            }
        }
        return;
    }

    // A realtime bounce runs the mixer even when the page stays in MASTERING.
    if (masteringWasProcessing)
    {
        masteringChain.markGap();
        masteringWasProcessing = false;
    }
    phaseContinuityValid = false;
    dusk::audio::vecClear (mixL.data(), numSamples);
    dusk::audio::vecClear (mixR.data(), numSamples);
    for (auto& v : busL) dusk::audio::vecClear (v.data(), numSamples);
    for (auto& v : busR) dusk::audio::vecClear (v.data(), numSamples);
    for (auto& v : auxLaneL) dusk::audio::vecClear (v.data(), numSamples);
    for (auto& v : auxLaneR) dusk::audio::vecClear (v.data(), numSamples);

    // Refresh PDC compensation before the strip loop reads it. Cheap atomic
    // sweep; auto-tracks any latency change without a separate trigger.
    recomputePdc();
    // Each compressor stage's state for this block, before any strip, bus or
    // worker lane reads it.
    advanceCompStages (transportBlockState == Transport::State::Stopped, numSamples);

    // Solo automation routes into per-track liveSolo (in the strip loop below)
    // and bypasses the manual-solo RT counter anyTrackSoloed() reads - so an
    // automation-only solo would never engage the aggregate mute gate. Scan
    // liveSolo too (last block's routed value: one block stale, imperceptible
    // for a discrete solo) so the gate fires for automated solos as well.
    bool anyChannelSolo = session.anyTrackSoloed();
    if (! anyChannelSolo)
        for (int t = 0; t < Session::kNumTracks; ++t)
            if (session.track (t).strip.liveSolo.load (std::memory_order_relaxed))
            { anyChannelSolo = true; break; }
    const bool anyBusSolo     = session.anyBusSoloed();

    std::array<float*, ChannelStrip::kNumBuses> busLPtrs {};
    std::array<float*, ChannelStrip::kNumBuses> busRPtrs {};
    for (int a = 0; a < Session::kNumBuses; ++a)
    {
        busLPtrs[(size_t) a] = busL[(size_t) a].data();
        busRPtrs[(size_t) a] = busR[(size_t) a].data();
    }
    std::array<float*, ChannelStripParams::kNumAuxSends> auxLanePtrsL {};
    std::array<float*, ChannelStripParams::kNumAuxSends> auxLanePtrsR {};
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
    {
        auxLanePtrsL[(size_t) a] = auxLaneL[(size_t) a].data();
        auxLanePtrsR[(size_t) a] = auxLaneR[(size_t) a].data();
    }

    const auto state = transportBlockState;
    const bool isPlaying   = (state == Transport::State::Playing);
    const bool isRecording = (state == Transport::State::Recording);
    std::int64_t blockStartSamples = transportBlockStart;

    // Loop recording uses the immutable plan published before Record entered
    // the rolling state. Live Loop/Punch edits apply to the next gesture, so a
    // current take cannot change shape halfway through a callback or pass.
    const bool recordManagerActive = isRecording && recordManager.isActive();
    const auto loopRecordPlan = recordManagerActive
                              ? recordManager.getLoopCapturePlan()
                              : RecordManager::LoopCapturePlan {};
    const bool loopRecordingActive = recordManagerActive && loopRecordPlan.enabled;
    // Where the recording captures MIDI. Its start stays put when the punch-in
    // moves during the take.
    std::int64_t midiCaptureStart = 0;
    std::int64_t midiCaptureEnd = 0;
    if (loopRecordingActive)
    {
        midiCaptureStart = loopRecordPlan.captureStartSample;
        midiCaptureEnd = loopRecordPlan.captureEndSample;
    }
    else if (recordManagerActive)
    {
        midiCaptureStart = activeRecordStart.load (std::memory_order_relaxed);
        std::optional<std::int64_t> punchedOut;
        if (transport.isPunchEnabled())
            punchedOut = transport.getPunchOut() > transport.getPunchIn()
                ? transport.getPunchOut() : midiCaptureStart;
        recordManager.setLinearMidiCaptureEndSample (punchedOut);
        midiCaptureEnd = punchedOut.value_or (std::numeric_limits<std::int64_t>::max());
    }
    const auto captureTrackMask = recordManagerActive
        ? recordManager.getActiveCaptureTrackMask() : std::uint32_t { 0 };
    const auto midiCaptureTrackMask = recordManagerActive
        ? recordManager.getActiveMidiCaptureTrackMask() : std::uint32_t { 0 };
    const auto stereoCaptureTrackMask = recordManagerActive
        ? recordManager.getActiveStereoCaptureTrackMask() : std::uint32_t { 0 };
    const auto printCaptureTrackMask = recordManagerActive
        ? recordManager.getActivePrintCaptureTrackMask() : std::uint32_t { 0 };
    if (loopRecordingActive && lastBlockWasLoopRecording
        && blockStartSamples != lastBlockEndSample)
    {
        // Loop-record seeks are deferred until the gesture ends. Restoring the
        // expected wrapped endpoint keeps pass coordinates and writer offsets
        // contiguous even if a ruler click lands between callbacks.
        blockStartSamples = lastBlockEndSample;
        transport.finishAudioBlock (blockStartSamples);
    }
    const int loopRecordPassAtBlockStart = loopRecordingActive
        ? std::max (1, activeLoopRecordPassOrdinal.load (std::memory_order_acquire)) : 0;

    // Unarmed/frozen accompaniment must hear the same seam as the recorder.
    // Plain playback still follows the live transport bounds.
    const auto liveLoopStart = transportLoopStart;
    const auto liveLoopEnd = transportLoopEnd;
    const bool playbackLoopActive = isPlaying && transportLoopEnabled && liveLoopEnd > liveLoopStart;
    const std::int64_t loopReadStart = loopRecordingActive
        ? loopRecordPlan.loopStartSample
        : (playbackLoopActive ? liveLoopStart : -1);
    const std::int64_t loopReadEnd = loopRecordingActive
        ? loopRecordPlan.loopEndSample
        : (playbackLoopActive ? liveLoopEnd : -1);
    blockTransport = captureHostedTransport (transportBlockState, blockStartSamples,
        loopRecordingActive || transportLoopEnabled,
        loopRecordingActive ? loopReadStart : transportLoopStart,
        loopRecordingActive ? loopReadEnd : transportLoopEnd);
    hostedTransport.publish (&blockTransport);
    playbackEngine.beginAudioBlock (blockStartSamples, loopReadStart, loopReadEnd);

    // Re-enumerated at each capture site instead of storing a variable-size
    // span list. The helper invokes callbacks directly, so the audio thread
    // performs no allocation or synchronization at a seam.
    auto forEachRecordCaptureSpan = [&] (auto&& callback) noexcept
    {
        if (! loopRecordingActive)
            return;

        int passOrdinal = loopRecordPassAtBlockStart;
        forEachLoopTimelineSpan (
            blockStartSamples, numSamples, true,
            loopRecordPlan.loopStartSample, loopRecordPlan.loopEndSample,
            [&] (const LoopTimelineSpan& timelineSpan) noexcept
            {
                if (timelineSpan.wrappedBefore)
                    ++passOrdinal;

                auto timelineStart = timelineSpan.timelineStart;
                int callbackOffset = timelineSpan.bufferOffset;
                int remaining = timelineSpan.length;
                const auto captureSpan = recordManager.coordinateLoopCaptureSpan (
                    passOrdinal, timelineStart, callbackOffset, remaining);
                if (captureSpan.passOrdinal > 0 && captureSpan.numSamples > 0)
                    callback (captureSpan);
            });
    };

    // Gesture-global pass descriptors are registered exactly once. MIDI and
    // audio re-enumerate the same immutable coordinates below but use explicit
    // spans, so neither path mutates or double-counts this shared descriptor.
    forEachRecordCaptureSpan ([&] (const RecordManager::LoopCaptureSpan& span) noexcept
    {
        recordManager.beginLoopCaptureSpan (span);
    });

    // Hanging-note protection. Detect two events that warrant a per-MIDI-
    // track hanging-note panic this block:
    //   - Transport rolling -> stopped (held notes won't get their Note
    //     Off from the region or input stream).
    //   - Playhead discontinuity while still rolling (loop wrap, scrub).
    // Both cases produce stuck synth voices without an explicit flush.
    const bool isRolling = isPlaying || isRecording;
    // A prepare puts every strip at rest, so the first block behind one is a
    // start even where the last one was rolling: one render behind another.
    const bool startsOver = std::exchange (justPrepared, false);
    const bool transportJustStarted = isRolling && (startsOver || ! wasRolling);
    const bool transportJustStopped = wasRolling && ! isRolling;
    const bool playheadJumped = isRolling
                              && lastBlockEndSample != 0
                              && blockStartSamples != lastBlockEndSample;
    const bool flushHangingMidi = transportJustStopped || playheadJumped;
    // The sinks are armed while stopped, so the first block that rolls with them
    // is the first one they print.
    const bool rtBounceStarts = isPlaying && rtBounceSinkCount.load (std::memory_order_acquire) > 0
                             && ! rtBounceRolled.load (std::memory_order_relaxed);
    const bool renderStarts = rtBounceStarts || (startsOver && offlineRender);
    wasRolling = isRolling;
    const bool recordingJustStarted = isRecording && ! wasRecording;
    wasRecording = isRecording;

    // Where it captures audio, on every pass of a loop recording: past count-in
    // and pre-roll, inside the punch window as it stands now.
    std::int64_t captureStart = 0;
    std::int64_t captureEnd = 0;
    if (loopRecordingActive)
    {
        captureStart = loopRecordPlan.captureStartSample;
        captureEnd = loopRecordPlan.captureEndSample;
    }
    else if (recordManagerActive)
    {
        captureStart = activeRecordStart.load (std::memory_order_relaxed);
        captureEnd = std::numeric_limits<std::int64_t>::max();
        if (transport.isPunchEnabled())
        {
            const auto punchIn  = transport.getPunchIn();
            const auto punchOut = transport.getPunchOut();
            captureStart = std::max (captureStart, punchIn);
            captureEnd = punchOut > punchIn ? punchOut : captureStart;
        }
    }
    if (recordManagerActive)
    {
        ownTakeWindow.beginBlock();
        forEachLoopTimelineSpan (
            blockStartSamples, numSamples, loopRecordingActive,
            loopRecordPlan.loopStartSample, loopRecordPlan.loopEndSample,
            [&] (const LoopTimelineSpan& span) noexcept
            {
                ownTakeWindow.cover (span, captureStart, captureEnd);
            });
    }
    else if (isRolling)
        ownTakeWindow.play();
    else
        ownTakeWindow.stop();

    // The piano roll keyboard's notes for this block, merged into their tracks
    // below. An offline render leaves them queued, as it must stay
    // deterministic; they reach their tracks in the first block after it.
    auditionBlockCount = 0;
    if (! offlineRender)
    {
        auditionQueue.drain ([this] (const midi::AuditionEvent& event) noexcept
        {
            auditionBlock[(size_t) auditionBlockCount++] = event;
            auditionGates[(size_t) event.track].hear (event.bytes);
        });
        auditionDrains.store (auditionDrains.load (std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        if (auditionBlockCount > 0)
            auditionDelivered.fetch_add ((std::uint64_t) auditionBlockCount, std::memory_order_relaxed);
    }

    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& trackParams = session.track (t).strip;

        // Automation routing runs FIRST so the per-strip routing decisions
        // below (passes / monitorPasses / etc.) see the automated values
        // when in Read or Touch mode. Writes liveFaderDb / livePan /
        // liveAuxSendDb / liveMute. ChannelStrip's processAndAccumulate
        // also reads these live atoms when computing per-sample gains.
        //
        // The mode atom is loaded with `acquire` so the audio thread sees
        // every prior write to the lane's points vector (made on the
        // message thread during a Write pass) before reading it - the UI
        // release-stores the new mode after appending, so the load-acquire
        // here pairs with the store-release there.
        {
            const int amode = session.track (t).automationMode.load (std::memory_order_acquire);

            // Per-param continuous routing: Read pulls from the lane
            // unconditionally; Touch pulls from the lane only while the
            // user is NOT grabbing that specific control; Off / Write
            // always pass the manual setpoint through. Per-control
            // `touched` flags so a grab on the fader doesn't release pan;
            // the fader's also counts a control surface's touch.
            auto routeContinuous = [&] (AutomationParam param,
                                          const std::atomic<float>& manual,
                                          const std::atomic<bool>* touched,
                                          const std::atomic<bool>* surfaceTouched,
                                          std::atomic<float>& live)
            {
                const auto held = [touched, surfaceTouched]
                {
                    return touched->load (std::memory_order_acquire)
                        || (surfaceTouched != nullptr && surfaceTouched->load (std::memory_order_acquire));
                };
                // passOpen first: once it reads down, the acquire makes the
                // splice the recorder published before lowering it visible.
                const auto& lane = session.track (t).automationLanes[(size_t) param];
                const bool readsLane =
                       (amode == (int) AutomationMode::Read
                        || (amode == (int) AutomationMode::Touch
                            && touched != nullptr
                            && ! held()))
                    && ! lane.passOpen.load (std::memory_order_acquire);
                const auto& pts = lane.pointsForRead();
                const float v = (readsLane && ! pts.empty())
                    ? evaluateLane (pts, blockStartSamples, param)
                    : manual.load (std::memory_order_relaxed);
                live.store (v, std::memory_order_relaxed);
            };

            routeContinuous (AutomationParam::FaderDb,
                              trackParams.faderDb, &trackParams.faderTouched,
                              &trackParams.surfaceFaderTouched, trackParams.liveFaderDb);
            routeContinuous (AutomationParam::Pan,
                              trackParams.pan, &trackParams.panTouched, nullptr,
                              trackParams.livePan);
            for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
            {
                const auto param = (AutomationParam) ((int) AutomationParam::AuxSend1 + i);
                routeContinuous (param,
                                  trackParams.auxSendDb[(size_t) i],
                                  &trackParams.auxSendTouched[(size_t) i], nullptr,
                                  trackParams.liveAuxSendDb[(size_t) i]);
            }

            // Mute / Solo - discrete, no Touch flag. Read or Touch reads
            // lane; Off or Write reads manual. Discrete params return
            // 0.0 or 1.0 from evaluateLane (after denormalize); we
            // threshold at 0.5 to a bool. Empty lane falls through to
            // manual.
            auto routeDiscrete = [&] (AutomationParam param,
                                       const std::atomic<bool>& manual,
                                       std::atomic<bool>& live)
            {
                const auto& lane = session.track (t).automationLanes[(size_t) param];
                const bool readsLane =
                       (amode == (int) AutomationMode::Read
                        || amode == (int) AutomationMode::Touch)
                    && ! lane.passOpen.load (std::memory_order_acquire);
                const auto& pts = lane.pointsForRead();
                const bool effective = (readsLane && ! pts.empty())
                    ? (evaluateLane (pts, blockStartSamples, param) >= 0.5f)
                    : manual.load (std::memory_order_relaxed);
                live.store (effective, std::memory_order_relaxed);
            };
            routeDiscrete (AutomationParam::Mute, trackParams.mute, trackParams.liveMute);
            routeDiscrete (AutomationParam::Solo, trackParams.solo, trackParams.liveSolo);
        }

        // Reads liveMute / liveSolo - just-routed by the block above, so
        // the strip's passes / monitorPasses calculation sees automated
        // mute and solo state.
        const bool muted   = trackParams.liveMute.load (std::memory_order_relaxed);
        const bool soloed  = trackParams.liveSolo.load (std::memory_order_relaxed);
        const bool liveArmed = session.track (t).recordArmed.load (std::memory_order_relaxed);
        const auto trackBit = std::uint32_t { 1 } << t;
        const bool capturedTrack = (captureTrackMask & trackBit) != 0;
        const bool armed = isRecording
            ? capturedTrack
            : liveArmed;
        const bool monitorEnabled = session.track (t).inputMonitor.load (std::memory_order_relaxed);
        const int liveTrackMode = session.track (t).mode.load (std::memory_order_relaxed);
        const bool midiTrack = isRecording && capturedTrack
            ? (midiCaptureTrackMask & trackBit) != 0
            : liveTrackMode == (int) Track::Mode::Midi;
        // Frozen: this track plays a pre-rendered WAV through the strip with the
        // instrument/insert + EQ/comp bypassed (baked in). Works for MIDI and
        // audio tracks alike. Acquire pairs with the release store in
        // commitFreeze so the source switch + the frozen-strip path observe a
        // consistent frozenRegion. A frozen track's mode is locked, so the flag
        // can't strand on a mode that didn't bake the WAV.
        const bool isFrozen = session.track (t).frozen.load (std::memory_order_acquire);

        // The track will read from disk during Play, or during Record on
        // un-armed tracks (so other tracks keep playing while we record into
        // an armed one). Otherwise the strip's source is live device input.
        // A frozen track reads its baked WAV during Play/Record even if armed
        // (frozen playback is the render, never live input) - but it stays silent
        // when stopped, like any other disk track.
        const bool willReadFromDisk = isPlaying || (isRecording
            && (isFrozen || ! armed || (midiTrack && recordManager.isMidiMergeCapture())));

        // A track being recorded plays what it already holds up to where the
        // recording starts to capture and again from where it stops, so a punch
        // is heard in its place.
        const bool recordsOver = isRecording && capturedTrack && ! willReadFromDisk;
        const auto ownRoutes = recordsOver ? playbackEngine.routesRt (t, ! midiTrack && ownTakeWindow.heard())
                                           : PlaybackEngine::Routes {};
        const bool playsOwnTake = ! midiTrack && (ownRoutes.chain || ownRoutes.tape);
        const auto* ownMidi = recordsOver && midiTrack ? session.track (t).midiRegions.read() : nullptr;
        const bool playsOwnMidi = ownMidi != nullptr && ownMidi->size() > 0;

        // Audio-input monitor gate. IN is the ONLY control over live-input
        // monitoring. ARM is purely a recorder-enable; it does NOT gate
        // monitor passthrough. Safety against feedback comes from IN
        // defaulting to false - the user must explicitly click IN to
        // open the live-input -> master path. What a track plays off the
        // timeline always passes (independent of IN).
        // A frozen track plays its baked WAV only - never live input. When stopped it
        // stays silent instead of monitoring the device through a frozen (bypassed) strip.
        // While the piano roll's keyboard plays a MIDI track (midi::AuditionGate) its
        // strip passes as it does for the timeline, IN or not. Only the keyboard's
        // notes are heard that way: live input still needs IN (pullsLiveMidi below).
        const bool auditionHeard = midiTrack && ! isFrozen && auditionGates[(size_t) t].isOpen();
        const bool monitorPasses = willReadFromDisk || playsOwnTake || playsOwnMidi
                                || ((monitorEnabled || auditionHeard) && ! isFrozen);

        // SIP-style bus solo (matches Pro Tools / Logic / Cubase): when any
        // bus is soloed, a track is audible ONLY if it feeds a soloed bus.
        // Tracks routed solely to non-soloed buses - and direct-to-master
        // (unassigned) tracks like a guitar with no bus - are muted entirely,
        // so their dry, bus, AND aux sends all stop. Aux RETURNS stay
        // solo-safe (summed unconditionally further down). Without this, an
        // unassigned track bypassed the bus-solo gate and leaked to master.
        bool busSoloPasses = true;
        if (anyBusSolo)
        {
            busSoloPasses = false;
            for (int a = 0; a < Session::kNumBuses; ++a)
                if (trackParams.busAssign[(size_t) a].load (std::memory_order_relaxed)
                    && session.bus (a).strip.solo.load (std::memory_order_relaxed))
                { busSoloPasses = true; break; }
        }

        const bool passes = ! muted && (anyChannelSolo ? soloed : true)
                          && monitorPasses && busSoloPasses;

        // Resolve the input source for this track.
        const auto inputChannel = [&] (int index) noexcept -> const float*
        {
            return index >= 0 && index < numInputChannels ? inputChannelData[(size_t) index] : nullptr;
        };
        const float* deviceInput  = inputChannel (session.resolveInputForTrack (t));
        const float* deviceInputR = inputChannel (session.resolveInputRForTrack (t));

        // Tuner: when this track is the selected target, feed the device
        // input to the YIN-style PitchDetector. Allocation-free; the
        // detector publishes the latest Hz / level into Session atoms
        // that the TunerOverlay polls at 30 Hz on the message thread.
        // Inactive when tuneTrackIndex < 0.
        if (deviceInput != nullptr
            && session.tuneTrackIndex.load (std::memory_order_relaxed) == t)
        {
            pitchDetector.pushBlock (deviceInput, numSamples);
            session.tuneLatestHz   .store (pitchDetector.getLatestHz(),    std::memory_order_relaxed);
            session.tuneLatestLevel.store (pitchDetector.getLatestLevel(), std::memory_order_relaxed);
        }

        // Tell the strip whether the recorder is going to ask for the
        // post-effects buffer this block - if so, the strip MUST run its
        // DSP even when it's not passing to master. Otherwise we let it
        // skip the heavy pass to save CPU on silent tracks. The recorder
        // reads PRINT once, when the take starts, so the take never switches
        // between its input and the strip's delayed output.
        auto& print = printCaptures[(size_t) t];
        if (isRecording && armed && deviceInput != nullptr && ! print.latched)
        {
            print.latched = true;
            print.print = (printCaptureTrackMask & trackBit) != 0;
            print.from = captureClock;
            anyPrintCapture = anyPrintCapture || print.print;
        }
        const bool needPrintBuffer = isRecording && armed && deviceInput != nullptr && print.print;
        strips[(size_t) t]->setNeedsProcessedMono (needPrintBuffer);

        // Choose the source the channel strip will process.
        //   - Playing & not armed: read previous take from disk (un-armed
        //     playback tracks).
        //   - Playing & armed: ALSO read previous take from disk. Standard
        //     DAW behavior - stopping a record pass leaves the track armed
        //     for the next take, but Play should still reproduce what was
        //     recorded. Without this, hitting Play after a stop produced
        //     silence on the just-recorded track (the live input branch
        //     fired instead of disk read).
        //   - Recording & armed: live input feeds the strip, beside the take
        //     the track already holds where the recording captures nothing;
        //     the recorder captures via writeInputBlock below. The IN toggle
        //     gates whether the live input is heard, not whether the strip
        //     processes it.
        //   - Stopped & armed (or stopped + IN on, un-armed): live input
        //     for monitoring.
        //   - Stopped & un-armed & IN off: monoIn null -> strip is silent.
        // Stereo tracks fill both channels, mono tracks have no right one. A
        // frozen track's baked WAV is always stereo.
        const float* monoIn = nullptr;
        const float* monoInR = nullptr;
        const bool stereoTrackInput = isRecording && capturedTrack
            ? (stereoCaptureTrackMask & trackBit) != 0
            : liveTrackMode == (int) Track::Mode::Stereo;
        float* const diskL = playbackScratch[(size_t) t].data();
        float* const diskR = stereoTrackInput || isFrozen ? playbackScratchR[(size_t) t].data() : nullptr;
        float* const tapeL = tapeScratch[(size_t) t].data();
        float* const tapeR = stereoTrackInput ? tapeScratchR[(size_t) t].data() : nullptr;
        TapeReturn::Block tape;
        bool takeCutShort = false;

        auto& inputGain = liveInputGain[(size_t) t];
        if (isRolling && ! transportJustStarted
            && (willReadFromDisk || (playsOwnTake && ! needPrintBuffer)))
            inputGain.setTargetValue (monitorEnabled ? 1.0f : 0.0f);
        else
            inputGain.setCurrentAndTargetValue (monitorEnabled ? 1.0f : 0.0f);
        const bool inputHeard = inputGain.isSmoothing() || inputGain.getCurrentValue() > 0.0f;

        if (willReadFromDisk)
        {
            // A take the strip printed already holds what its chain would do to
            // it, so it plays on the tape return. A frozen track's WAV holds the
            // whole strip and plays through its frozen path.
            const bool splitsRoutes = ! midiTrack && ! isFrozen;
            const auto routes = playbackEngine.readForTrack (t, blockStartSamples, diskL, diskR,
                                                             numSamples, loopReadStart, loopReadEnd,
                                                             splitsRoutes ? tapeL : nullptr,
                                                             splitsRoutes ? tapeR : nullptr);
            // An instrument plays instead of what its track's regions hold.
            takeCutShort = routes.cutShort && (! midiTrack || isFrozen);
            if (playbackReadObserver != nullptr)
            {
                const auto bothRoutes = [&] (const float* chain, const float* returned, std::vector<float>& sum) noexcept
                {
                    if (chain == nullptr || ! routes.tape) return chain;
                    dusk::audio::vecCopy (sum.data(), chain, numSamples);
                    dusk::audio::vecAdd (sum.data(), returned, numSamples);
                    return (const float*) sum.data();
                };
                playbackReadObserver (playbackReadContext, t, blockStartSamples, loopReadStart, loopReadEnd,
                                      bothRoutes (diskL, tapeL, observedReadL),
                                      bothRoutes (diskR, tapeR, observedReadR), numSamples);
            }

            // Live-audio play-along overlay, the audio twin of the MIDI overlay
            // below. Playing forces willReadFromDisk, so without this an
            // IN-monitored audio track hears only the disk take and every send
            // fed from its live input is silent while rolling. Sum the live input
            // on top of the take so the strip, and its aux sends, process both,
            // matching Record. Frozen (baked WAV, no live input), MIDI (served by
            // its own overlay) and offline renders (deterministic) are excluded.
            const bool playsAlong = splitsRoutes && ! offlineRender && deviceInput != nullptr && inputHeard;
            if (playsAlong)
                addLiveInput (t, deviceInput, deviceInputR, diskL, diskR, nullptr, numSamples);
            if (routes.tape)
                tape = { tapeL, tapeR, nullptr, routes.chain || playsAlong ? 1.0f : 0.0f };

            monoIn = diskL;
            monoInR = diskR;
        }
        else if (playsOwnTake)
        {
            const bool heard = ownTakeWindow.heard();
            tape.chainChanged = recordingJustStarted;
            const auto window = [&] (std::initializer_list<float*> channels) noexcept
            {
                if (ownTakeWindow.whole()) return;
                const auto* gain = ownTakeWindow.gain();
                for (auto* channel : channels)
                    if (channel != nullptr)
                        for (int i = 0; i < numSamples; ++i) channel[i] *= gain[i];
            };
            if (needPrintBuffer)
            {
                // The recorder prints the chain's output, so the chain gets the
                // input alone and the whole take goes around it.
                if (heard)
                {
                    playbackEngine.readForTrack (t, blockStartSamples, tapeL, tapeR, numSamples,
                                                 loopReadStart, loopReadEnd);
                    window ({ tapeL, tapeR });
                    tape.left = tapeL;
                    tape.right = tapeR;
                }
                tape.chainLevel = monitorEnabled ? 1.0f : 0.0f;
                monoIn = deviceInput;
                monoInR = stereoTrackInput ? deviceInputR : nullptr;
            }
            else
            {
                PlaybackEngine::Routes routes;
                if (heard)
                {
                    routes = playbackEngine.readForTrack (t, blockStartSamples, diskL, diskR, numSamples,
                                                          loopReadStart, loopReadEnd, tapeL, tapeR);
                    window ({ diskL, diskR });
                    if (routes.tape)
                    {
                        window ({ tapeL, tapeR });
                        tape.left = tapeL;
                        tape.right = tapeR;
                    }
                }
                else
                {
                    dusk::audio::vecClear (diskL, numSamples);
                    if (diskR != nullptr) dusk::audio::vecClear (diskR, numSamples);
                }

                // A compressor keyed from this track goes on hearing its input
                // where the take is silent, with IN off too. The chain then runs
                // on it unheard, but for the take's own stretch.
                const bool keys = blockKeys.keysStrip[(size_t) t] || blockKeys.keysBus[(size_t) t];
                const float* takeGain = keys ? ownTakeWindow.gain() : nullptr;
                if (deviceInput != nullptr && (inputHeard || keys))
                    addLiveInput (t, deviceInput, deviceInputR, diskL, diskR, takeGain, numSamples);
                if (keys)
                {
                    tape.chainGate = routes.chain ? takeGain : nullptr;
                    tape.chainLevel = monitorEnabled ? 1.0f : 0.0f;
                }
                else
                    tape.chainLevel = ownRoutes.chain || (inputHeard && deviceInput != nullptr) ? 1.0f : 0.0f;
                monoIn = diskL;
                monoInR = diskR;
            }
        }
        else if (deviceInput != nullptr && (armed || monitorEnabled) && ! isFrozen)
        {
            monoIn = deviceInput;
            monoInR = stereoTrackInput ? deviceInputR : nullptr;
        }
        else if ((! isFrozen && strips[(size_t) t]->getPluginSlot().isLoaded())
                 || session.track (t).hardwareInsert.pingPending.load (std::memory_order_acquire))
        {
            // Generator-style insert with no input source: feed a
            // pre-zeroed buffer so the chain runs and the plugin can
            // emit its output. Costs one extra strip per loaded-but-
            // unfed channel; effects feeding zero just produce zero.
            // Same feed while a hardware-insert ping is in flight -
            // with transport stopped and IN off the track has no
            // source, and the slot needs to be serviced to run the
            // chirp + capture. The ping feed ignores frozen state: the
            // frozen strip path runs the hardware slot too, and a
            // stopped frozen track otherwise has no input at all. A stereo
            // track's silent R makes ChannelStrip enter the stereo path, so
            // the donor plugin's stereo output is preserved end-to-end.
            monoIn = silentInputScratch.data();
            monoInR = stereoTrackInput || isFrozen ? silentInputScratch.data() : nullptr;
        }
        strips[(size_t) t]->setTapeReturn (tape);
        // The strip had nothing to play while stopped. Its fade-in is for a
        // start in the middle of a region; one that begins here or later, or an
        // instrument's first note, keeps its attack.
        if (transportJustStarted && ! playbackEngine.cutsIntoRegionRt (t, blockStartSamples))
            strips[(size_t) t]->skipFadeIn();

        // Input meter - armed tracks always show live input (so the user can
        // set gain for tracking even with monitor muted). Un-armed tracks
        // show their playback signal during transport, or live input when IN
        // is engaged. With IN off and no transport, the meter reads silence
        // even though the strip's DSP is still running on deviceInput (so a
        // PRINT-mode recorder can capture post-effects audio).
        const float* meterSrc = nullptr;
        const float* meterTape = nullptr;
        if (armed && deviceInput != nullptr)
            meterSrc = deviceInput;
        else if (isRolling && ! armed)
        {
            meterSrc = monoIn;
            meterTape = tape.left;
        }
        else if (monitorEnabled && deviceInput != nullptr)
            meterSrc = deviceInput;

        float inputPeak = 0.0f;
        for (const auto* metered : { meterSrc, meterTape })
            if (metered != nullptr && numSamples > 0)
            {
                const auto rng = findSignedMinMax (metered, numSamples);
                inputPeak = std::max ({ inputPeak, std::abs (rng.min), std::abs (rng.max) });
            }
        const float inputDb = (inputPeak > 1e-5f)
                              ? dusk::audio::gainToDecibels (inputPeak, -100.0f)
                              : -100.0f;
        session.track (t).meterInputDb.store (inputDb, std::memory_order_relaxed);

        // R-channel input meter for stereo tracks. Phase 1 only renders the
        // peak; the strip's audio path is still mono until Phase 2 wires in
        // stereo recording. Mono / Midi tracks get -100 so the UI can fall
        // back to a single LED bar without gating on mode.
        float inputRDb = -100.0f;
        if (deviceInputR != nullptr && (armed || monitorEnabled) && numSamples > 0)
        {
            const auto rng = findSignedMinMax (deviceInputR, numSamples);
            const float peak = std::max (std::abs (rng.min), std::abs (rng.max));
            if (peak > 1e-5f)
                inputRDb = dusk::audio::gainToDecibels (peak, -100.0f);
        }
        session.track (t).meterInputRDb.store (inputRDb, std::memory_order_relaxed);

        // MIDI input filter - pull events from the track's selected input
        // Hanging-note flush, emitted FIRST (sample 0) so the instrument lets
        // go before this block's new events land on top. Skipped on non-MIDI
        // tracks; perTrackMidi on those tracks stays an empty buffer for
        // effect inserts.
        //
        // A jump the timeline takes while the transport rolls - Play, a seek
        // or scrub, a loop wrap at the block's head, or the instrument's
        // latency rising further than a window can bridge (below), which is
        // handled as a locate - ends only what the timeline itself holds
        // there: its notes by note-off, its controllers back to their
        // defaults. The keys, pedal and tails the player has going through the
        // live input carry on, as they do across a wrap inside the block (the
        // seam below).
        //
        // The other triggers reset the instrument outright with the hanging
        // reset (CC 64 off, all notes off, all sound off on every channel),
        // because what they cut off is not the timeline's to name:
        //   - the transport stopped (Stop's full reset, after a note-off for
        //     each note the timeline holds, for an instrument that ignores
        //     all notes off)
        //   - the track's live MIDI route narrowed since last block: it no
        //     longer reads a source it read (another input chosen, IN off
        //     while the timeline plays, the on-screen keyboard's audition
        //     ended with the arm) or its channel filter now drops a channel.
        //     The note-off for a key held through that arrives where the
        //     track no longer listens, and the synth would hold it forever.
        //   - the last block lost events and went out as a bare reset (see
        //     midiEventsDropped below), so this one chases what it silenced.
        //   - the strip's insert is fed MIDI again after a stretch it was not
        //     (the track was frozen, or in an audio mode where the insert never
        //     ran): the note-offs of that stretch never reached it.
        //   - a render starts and the instrument has had MIDI since the last
        //     full reset: a key the player or the piano roll's keyboard holds,
        //     a note that still rings, a controller moved. A render prints the
        //     timeline alone, so it gets Stop's full reset.
        //
        // The audible route excludes capture-only input: changing that input
        // must not reset the instrument's timeline voices. A MIDI track
        // takes live input except in an offline render, which must stay
        // deterministic. Recording auditions live MIDI as well as any merged
        // timeline. Outside recording, timeline playback needs IN for live
        // input, and so does a recording around which the track plays its own
        // notes: its strip passes for them. The output port is no part of the
        // strip and takes the input being recorded either way. A record-armed
        // track also auditions the on-screen keyboard, so it plays from the
        // keyboard however the instrument was loaded, unless its input already
        // is the keyboard and events would double.
        // While the piano roll's keyboard is all that opens the strip, no live
        // input is taken, so IN off keeps it silent; the route that narrows
        // resets what the track held ahead of the keyboard's note.
        const bool capturesLiveMidi = isRecording && armed && midiTrack && ! offlineRender;
        const bool openedByAudition = auditionHeard && ! monitorEnabled && ! willReadFromDisk;
        const bool pullsLiveMidi = midiTrack && ! offlineRender && ! openedByAudition
                                && (monitorEnabled
                                    || (! playsOwnMidi && (capturesLiveMidi || ! willReadFromDisk || isFrozen)));
        midi::LiveMidiRoute inputRoute;
        if (pullsLiveMidi || capturesLiveMidi)
        {
            const int numInputs = (int) perInputMidi.size();
            const auto readable = [numInputs] (int index) noexcept
            {
                return index >= 0 && index < numInputs ? index : -1;
            };
            inputRoute.input = readable (session.track (t).midiInputIndex.load (std::memory_order_relaxed));
            const int keyboard = readable (midiIn.getVirtualKeyboardIndex());
            if (armed && keyboard != inputRoute.input)
                inputRoute.keyboard = keyboard;
            inputRoute.channel = session.track (t).midiChannel.load (std::memory_order_relaxed);
        }
        const bool portTakesLive = pullsLiveMidi || (capturesLiveMidi && playsOwnMidi);
        const LiveMidiRoutes liveRoutes { pullsLiveMidi ? inputRoute : midi::LiveMidiRoute {},
                                          portTakesLive ? inputRoute : midi::LiveMidiRoute {} };
        const auto routesWere = std::exchange (lastLiveMidiRoute[(size_t) t], liveRoutes);
        const bool liveRouteNarrowed = midi::liveRouteNarrows (routesWere.port, liveRoutes.port);
        const bool liveLeavesInstrument = ! liveRouteNarrowed
            && midi::liveRouteNarrows (routesWere.instrument, liveRoutes.instrument);
        auto& liveHeld = liveMidiHeld[(size_t) t];

        // A MIDI track reports 0 to PDC (recomputePdc), so its instrument's
        // latency comes out of the timeline window instead: the window runs
        // that far ahead of the block and the delayed output lands on the
        // note's timeline sample. The insert-wide read, not the plug-in
        // slot's, so native and built-in instruments count too. Audio tracks
        // never shift - an effect's latency is PDC's to align.
        //
        // The latency can move while the transport rolls (Sunset's
        // Oversampling switch). A window that jumped with it would skip the
        // events in between going up - a note-off there hangs - and send some
        // twice going down. So a window starts where the last one ended and
        // stretches or shrinks to the new lead: every event goes out once, the
        // ones a rise passes over at the top of the block, and held voices are
        // left alone. Only a rise past kMaxMidiLatencyBridge is a locate,
        // released and chased the way a playhead jump is.
        const bool schedulesTimelineMidi = midiTrack && ! isFrozen && (willReadFromDisk || playsOwnMidi);
        const int scheduledAhead = midiScheduledAhead[(size_t) t];
        int instrumentLatency = 0;
        int midiWindowAhead = 0;
        bool latencyLocate = false;
        if (schedulesTimelineMidi)
        {
            instrumentLatency = std::clamp (strips[(size_t) t]->getInsertPluginLatencySamples(),
                                            0, ChannelStrip::kMaxPdcSamples);
            midiWindowAhead = (scheduledAhead < 0 || flushHangingMidi) ? instrumentLatency
                                                                      : scheduledAhead;
            if (instrumentLatency - midiWindowAhead > kMaxMidiLatencyBridge)
            {
                latencyLocate = true;
                midiWindowAhead = instrumentLatency;
            }
            midiScheduledAhead[(size_t) t] = std::max (instrumentLatency,
                                                       midiWindowAhead - numSamples);
        }
        else
        {
            midiScheduledAhead[(size_t) t] = -1;
            midiTimelineSilenced[(size_t) t] = false;
        }
        const bool insertFedAgain = midiTrack && ! isFrozen
                                 && strips[(size_t) t]->owesMidiReset();
        const bool renderNeedsRest = renderStarts && instrumentPlayed[(size_t) t];
        const bool fullReset = transportJustStopped || renderNeedsRest;
        // The room the full reset leaves in the buffer. The same room at the end
        // of the block says that nothing followed it.
        std::optional<std::size_t> roomAtRest;
        const bool perTrackFlush = flushHangingMidi || liveRouteNarrowed || latencyLocate
                                || midiChaseAfterDrop[(size_t) t] || insertFedAgain || renderNeedsRest;
        const bool blanketFlush = fullReset || liveRouteNarrowed
                               || midiChaseAfterDrop[(size_t) t] || insertFedAgain;
        midiChaseAfterDrop[(size_t) t] = false;
        const bool midiWindowContinues = schedulesTimelineMidi && scheduledAhead >= 0
                                      && ! perTrackFlush;

        perTrackMidi[(size_t) t].clear();
        liveRecordMidiScratch.clear();
        // Any event this block cannot carry - the routing buffer full, or the
        // generated-event budget spent - may be a note-off, so the whole block
        // then gives way to a reset (below). The recorder keeps its own buffer
        // and its own overflow.
        bool midiEventsDropped = false;
        bool liveRecordOverflow = false;
        constexpr int kGeneratedMidiBudget = kGeneratedMidiBudgetBytes;
        constexpr int kMidiScheduleScanBudget = 32768;
        static_assert (kGeneratedMidiBudget
                       >= (8192 / kMinLoopRecordSamples + 1)
                            * kHangingResetBytes + kTransportStopResetBytes - kHangingResetBytes);
        // A bridged window's seams, plus the flush a narrowed live route can add.
        static_assert (kGeneratedMidiBudget
                       >= ((8192 + kMaxMidiLatencyBridge) / kMinLoopRecordSamples + 2)
                            * kHangingResetBytes + kTransportStopResetBytes - kHangingResetBytes);
        GeneratedMidiBudget generatedMidiBudget (kGeneratedMidiBudget);
        auto& timelineSounding = midiTimelineSounding[(size_t) t];
        int stopReleaseBytes = 0;
        if (midiTrack && perTrackFlush)
        {
            const bool reserved = generatedMidiBudget.reserveStructural (
                fullReset ? kTransportStopResetBytes : kHangingResetBytes);
            jassert (reserved);
            (void) reserved;
            // Nothing is scheduled once stopped, so no seam needs the room.
            const int releaseBytes = timelineSounding.total * kGeneratedEventBytes;
            if (transportJustStopped && generatedMidiBudget.reserveStructural (releaseBytes))
                stopReleaseBytes = releaseBytes;
        }
        int midiScheduleScansRemaining = kMidiScheduleScanBudget;
        auto addGeneratedMidi = [&] (std::uint8_t status, std::uint8_t data1,
                                     std::uint8_t data2, int sampleOffset) noexcept
        {
            const std::array<std::uint8_t, 3> bytes { status, data1, data2 };
            const int size = ((status & 0xf0) == 0xc0 || (status & 0xf0) == 0xd0) ? 2 : 3;
            const bool added = generatedMidiBudget.spendDiscretionary (kGeneratedEventBytes)
                && perTrackMidi[(size_t) t].addEvent (bytes.data(), size,
                                                      sampleOffset);
            if (! added) midiEventsDropped = true;
            return added;
        };
        const auto timelineBeforeBlock = timelineSounding;
        auto& timelineControls = midiTimelineControls[(size_t) t];
        const auto controlsBeforeBlock = timelineControls;
        auto& deferredPedals = midiDeferredPedals[(size_t) t];
        if (perTrackFlush || ! schedulesTimelineMidi) deferredPedals = {};
        const auto carriedPedals = deferredPedals;
        deferredPedals = {};
        const bool hadDeferredPedals = std::any_of (carriedPedals.lanes.begin(), carriedPedals.lanes.end(),
                                                   [] (auto lanes) { return lanes != 0; });
        // Where releases last lifted the pedals that keep released notes
        // sounding, and on which channels, gathered over every release at that
        // sample. A chase putting one back down there lands a sample later, so
        // the pedal-up and the note-offs behind it survive: a VST3 host keeps
        // the last point per parameter and sample, and JUCE's wrapper hands a
        // plug-in its parameter points ahead of its events. With no later
        // sample, hold the re-press for the next nonempty callback instead.
        int liftedAt = -1;
        std::array<std::uint16_t, 16> liftedPedals {};
        auto liftPedals = [&] (int sampleOffset, std::size_t channel, std::uint16_t lanes) noexcept
        {
            if (sampleOffset != liftedAt) liftedPedals.fill (0);
            liftedAt = sampleOffset;
            liftedPedals[channel] = (std::uint16_t) (liftedPedals[channel] | lanes);
        };
        auto addTimelineMidi = [&] (std::uint8_t status, std::uint8_t data1,
                                    std::uint8_t data2, int sampleOffset) noexcept
        {
            if ((status & 0xF0) == 0xB0 && data1 >= 64 && data1 <= 69)
            {
                const auto channel = (std::size_t) (status & 0x0F);
                const auto lane = (std::size_t) (data1 - 64);
                const auto bit = (std::uint16_t) (1u << lane);
                deferredPedals.lanes[channel] &= (std::uint16_t) ~bit;
                if (data2 >= 64 && sampleOffset == liftedAt && (liftedPedals[channel] & bit) != 0)
                {
                    if (sampleOffset + 1 == numSamples)
                    {
                        deferredPedals.lanes[channel] |= bit;
                        deferredPedals.values[channel][lane] = data2;
                        return true;
                    }
                    ++sampleOffset;
                }
            }
            return addGeneratedMidi (status, data1, data2, sampleOffset);
        };
        auto emitMidiReset = [&] (int sampleOffset, bool transportStop) noexcept
        {
            // Discretionary events cannot spend the reset's reserved capacity.
            if (! generatedMidiBudget.consumeStructural (
                    transportStop ? kTransportStopResetBytes : kHangingResetBytes))
                return false;
            const bool emitted = transportStop
                ? midi::emitTransportStopReset (perTrackMidi[(size_t) t], sampleOffset)
                : midi::emitHangingReset (perTrackMidi[(size_t) t], sampleOffset);
            if (! emitted) return false;
            for (std::size_t channel = 0; channel < liftedPedals.size(); ++channel)
                liftPedals (sampleOffset, channel, (std::uint16_t) (1u << midischedule::HeldControls::Pedal64));
            timelineSounding.clear();
            liveHeld = {};
            if (transportStop) roomAtRest = perTrackMidi[(size_t) t].remainingBytes();
            return true;
        };
        auto addNoteOffsAt = [&] (midischedule::NoteCount& notes, int sampleOffset) noexcept
        {
            midiTimelineHeldScratch.clear();
            return midischedule::releaseBeyond (notes, midiTimelineHeldScratch,
                [&] (std::uint8_t status, std::uint8_t data1, std::uint8_t data2, int) noexcept
                {
                    const std::array<std::uint8_t, 3> bytes { status, data1, data2 };
                    return perTrackMidi[(size_t) t].addEvent (bytes.data(), 3, sampleOffset);
                }) == midischedule::Outcome::complete;
        };
        // What the timeline holds on the instrument as this block has left it
        // so far: the state it began with, read on through the block's own
        // events from where the last read stopped. A release only adds events
        // at or after what was read, so reading on keeps sample order.
        auto& heldNotes = midiReleaseNotesScratch;
        auto& heldControls = midiReleaseControlsScratch;
        std::size_t heldReadUpTo = 0;
        bool heldStarted = false;
        auto readTimelineHeld = [&] () noexcept
        {
            if (! heldStarted)
            {
                heldNotes = timelineBeforeBlock;
                heldControls = controlsBeforeBlock;
                heldStarted = true;
            }
            return midi::forEachMidiSortedFrom (perTrackMidi[(size_t) t], heldReadUpTo, heldReadUpTo,
                midiOutSortScratch, [&] (const midi::MidiSortScratch::EventRef& event) noexcept
                {
                    midischedule::hearTimeline (heldNotes, heldControls, event.data, event.numBytes);
                    return true;
                });
        };
        auto noteLiftedPedals = [&] (int sampleOffset) noexcept
        {
            for (std::size_t channel = 0; channel < liftedPedals.size(); ++channel)
                liftPedals (sampleOffset, channel, (std::uint16_t) (heldControls.away[channel]
                                                                    & midischedule::HeldControls::kHoldingPedals));
        };
        // Ends what the timeline holds on the instrument at sampleOffset and
        // nothing the player does: its pedals up, a note-off for each of its
        // notes, then its other controllers back to their defaults as far as
        // the reset the jump reserved room for goes; the rest stay for the next
        // release. Only when the pedals and notes alone take more than that
        // room, or the block cannot be read back in order, does the reset go
        // instead. On a block's last sample it all goes a sample early, so a
        // chase can still put a pedal back down after it.
        auto emitTimelineRelease = [&] (int sampleOffset) noexcept
        {
            const int at = (sampleOffset + 1 < numSamples || sampleOffset == 0) ? sampleOffset : sampleOffset - 1;
            static constexpr int kRoom = kHangingResetBytes / kGeneratedEventBytes;
            if (! readTimelineHeld()) return emitMidiReset (at, false);
            const int needed = heldNotes.total + heldControls.pedalCount();
            if (needed > kRoom) return emitMidiReset (at, false);
            const int others = std::min (heldControls.otherCount(), kRoom - needed);
            const int bytes = (needed + others) * kGeneratedEventBytes;
            if (! generatedMidiBudget.consumeStructural (bytes)
                || ! generatedMidiBudget.releaseStructural (kHangingResetBytes - bytes))
                return false;
            auto& out = perTrackMidi[(size_t) t];
            const auto add = [&out, at] (const std::uint8_t* data, int numBytes) noexcept
            {
                return out.addEvent (data, numBytes, at);
            };
            noteLiftedPedals (at);
            const bool released = heldControls.forEachPedalDefault (add)
                && addNoteOffsAt (heldNotes, at)
                && heldControls.forEachOtherDefault (others, add) == others;
            timelineSounding.clear();
            return released;
        };
        // `lanes` back to their defaults through the block's discretionary
        // room, after the note-offs the caller sent at sampleOffset: a pedal-up
        // behind them still lets them go, and the instrument hears no pedal-up
        // that a chase then puts straight back down.
        auto returnControls = [&] (const midischedule::HeldControls& lanes, int sampleOffset) noexcept
        {
            const auto add = [&] (const std::uint8_t* data, int numBytes) noexcept
            {
                return addGeneratedMidi (data[0], data[1], numBytes == 3 ? data[2] : 0, sampleOffset);
            };
            return lanes.forEachPedalDefault (add) && lanes.forEachOtherDefault (lanes.otherCount(), add) >= 0;
        };
        auto emitStopRelease = [&] () noexcept
        {
            if (stopReleaseBytes == 0) return true;
            if (! generatedMidiBudget.consumeStructural (stopReleaseBytes) || ! readTimelineHeld()) return false;
            return addNoteOffsAt (heldNotes, 0);
        };
        if (midiTrack && perTrackFlush
            && ! (blanketFlush ? emitStopRelease() && emitMidiReset (0, fullReset)
                               : emitTimelineRelease (0)))
            midiEventsDropped = true;

        // The timeline stops playing at sampleOffset while the transport rolls
        // on: nothing will end the notes it left sounding, or let its pedal up,
        // but these.
        auto endTimelineAt = [&] (int sampleOffset) noexcept
        {
            midiTimelineHeldScratch.clear();
            bool ended = readTimelineHeld();
            if (ended)
            {
                noteLiftedPedals (sampleOffset);
                ended = midischedule::releaseBeyond (heldNotes, midiTimelineHeldScratch,
                            [&] (std::uint8_t status, std::uint8_t data1, std::uint8_t data2, int) noexcept
                            {
                                return addGeneratedMidi (status, data1, data2, sampleOffset);
                            }) == midischedule::Outcome::complete
                    && returnControls (heldControls, sampleOffset);
            }
            if (! ended) midiEventsDropped = true;
        };
        // Record pressed with the track armed: nothing of its timeline plays any
        // more.
        if (midiTrack && ! schedulesTimelineMidi
            && (timelineSounding.total > 0 || controlsBeforeBlock.count() > 0))
        {
            endTimelineAt (0);
            timelineSounding.clear();
        }

        auto pullInput = [&] (int srcIdx, int chFilter, bool capture)
        {
            if (srcIdx < 0 || srcIdx >= (int) perInputMidi.size()) return;
            if (perInputMidi[(size_t) srcIdx].isEmpty()) return;
            for (const auto meta : perInputMidi[(size_t) srcIdx])
            {
                // Copy raw bytes into the routing and recording buffers. The
                // channel convention is 1..16 for channel messages, 0 for system.
                const auto& v = meta.getMessage();
                if (chFilter != 0)
                {
                    const std::uint8_t status = v.getRawDataSize() > 0 ? v.getRawData()[0] : 0;
                    const int ch = (status & 0xF0) != 0xF0 ? (int) (status & 0x0F) + 1 : 0;
                    if (ch != chFilter) continue;
                }
                if (! capture && ! midiEventsDropped)
                {
                    if (perTrackMidi[(size_t) t].addEvent (v.getRawData(), v.getRawDataSize(),
                                                           meta.samplePosition))
                        midischedule::hearTimeline (liveHeld.notes, liveHeld.controls,
                                                    v.getRawData(), v.getRawDataSize());
                    else
                        midiEventsDropped = true;
                }
                if (capture && ! liveRecordOverflow
                    && ! liveRecordMidiScratch.addEvent (v.getRawData(),
                                                         v.getRawDataSize(),
                                                         meta.samplePosition))
                    liveRecordOverflow = true;
            }
        };
        // Reads the route the flush above judged, not the session again: a
        // message-thread change between the two reads would otherwise pull
        // from a source the flush never compared.
        auto pullLiveMidi = [&] (bool capture)
        {
            pullInput (inputRoute.input, inputRoute.channel, capture);
            pullInput (inputRoute.keyboard, inputRoute.channel, capture);
        };

        // A callback can already play the following pass. Capture every
        // input span first; instruments may also consume their MIDI buffer.
        auto captureLiveInput = [&] () noexcept
        {
            if (capturesLiveMidi) pullLiveMidi (true);
            if (liveRecordOverflow) liveRecordMidiScratch.clear();
            if (! isRecording || ! armed || ! midiTrack) return;
            if (loopRecordingActive)
            {
                // Pass the SAME unsliced callback buffer to every span. The
                // explicit absolute inputOffset filters events into exactly one
                // pass before the instrument is allowed to consume the buffer.
                forEachRecordCaptureSpan (
                    [&] (const RecordManager::LoopCaptureSpan& span) noexcept
                    {
                        recordManager.writeMidiBlock (
                            t, liveRecordMidiScratch, 0, &span);
                    });
            }
            else
            {
                const auto recStart = activeRecordStart.load (std::memory_order_relaxed);
                const auto blockOffsetFromRecord = blockStartSamples - recStart;
                recordManager.writeMidiBlock (
                    t, liveRecordMidiScratch, blockOffsetFromRecord, nullptr, numSamples);
            }
        };

        auto scheduleTimelineMidi = [&] (MidiMergePlayback* pendingPlayback) noexcept
        {
            // Acquire tempo before the snapshot whose positions it publishes.
            const float bpm = schedulesTimelineMidi ? session.tempoBpm.load (std::memory_order_acquire) : 0.0f;
            const auto timelineEdits = schedulesTimelineMidi ? session.track (t).midiRegions.edits() : 0;
            const auto* timeline = schedulesTimelineMidi ? session.track (t).midiRegions.read() : nullptr;
            if (pendingPlayback && timeline) pendingPlayback->discardConsumed (timeline->capture);
            captureLiveInput();
            if (! schedulesTimelineMidi) return;
            if (pendingPlayback)
            {
                if (liveRecordOverflow) pendingPlayback->recoverGap();
                if (pendingPlayback->takeOverflow()) { midiEventsDropped = true; return; }
            }
            const double sr = currentSampleRate.load (std::memory_order_relaxed);
            // Lock-free tempo-map snapshot. When non-empty, note/CC ticks resolve
            // to absolute timeline samples through the map (so playback follows
            // tempo changes); when null/empty this is the exact constant-bpm path.
            const TempoMap* tm = rtTempoMap.read();
            const bool useMap = (tm != nullptr && ! tm->empty());
            // The timeline window, from where the last one ended to the
            // instrument's latency past this block's end (see
            // midiScheduledAhead). Usually exactly the block shifted by that
            // latency. After a rise it is longer, and what falls before the
            // block lands on its first sample, but for a note wholly inside
            // that stretch (midischedule::Span); after a fall it is shorter, or
            // empty while the block is still inside what was already sent.
            const auto windowStart = blockStartSamples + midiWindowAhead;
            const int windowLength = numSamples + instrumentLatency - midiWindowAhead;
            const int windowToBuffer = midiWindowAhead - instrumentLatency;
            const auto bufferOffsetOf = [windowToBuffer] (int offsetInWindow) noexcept
            {
                return std::max (0, offsetInWindow + windowToBuffer);
            };

            // The track's MIDI timeline, loaded once for the block and kept
            // alive by the callback's snapshot scope. The edit count, loaded
            // first, is at least as old as it.
            MidiTimelineStamp timelineStamp { timelineEdits, 0, tm };
            std::memcpy (&timelineStamp.bpmBits, &bpm, sizeof (timelineStamp.bpmBits));
            const auto& midiTimeline = *timeline;
            midischedule::PendingCapture pending;
            pending.playback = pendingPlayback;
            if (! pending.locateTarget (midiTimeline, loopRecordPlan.captureStartSample,
                                        loopRecordPlan.captureEndSample, sr, bpm,
                                        midiScheduleScansRemaining, useMap ? tm : nullptr))
            {
                midiEventsDropped = true;
                return;
            }
            // Due until the window's head has looked; a block that never gets
            // there leaves it to the next.
            bool strandedCheckDue = midiTrack
                && (pendingPlayback != nullptr || timelineStamp != midiTimelineSeen[(size_t) t]);

            // Loop recording already rejects ranges shorter than the shared
            // recording minimum.
            // Plain playback still permits them, so keep its pre-existing
            // bounded linear MIDI window instead of enumerating more seams
            // than the fixed generated-event budget can reserve room for.
            const bool midiLoopActive = loopReadEnd > loopReadStart
                && static_cast<std::uint64_t> (loopReadEnd)
                     - static_cast<std::uint64_t> (loopReadStart)
                   >= static_cast<std::uint64_t> (kMinLoopRecordSamples);

            // Reserve a reset's room for every seam's release before
            // discretionary notes/controllers can consume their bytes. At the
            // supported 8192-frame maximum, plus a bridged latency rise of up to
            // kMaxMidiLatencyBridge, and the 128-sample minimum loop this is at
            // most 73 seams.
            //
            // A window that carries on from the last one has a seam at its head
            // exactly when it does not start where that one ended, on the
            // timeline the instrument hears. If it starts there past the loop
            // end, which the loop reports as a wrap at its head, the last
            // window already crossed that seam and sent its release and chase.
            // If it starts anywhere else, the timeline jumped between them
            // without a span reporting it: the transport wrapped at a loop end
            // the last window ended on, as any loop end on a block boundary
            // does at no latency, or the loop was switched off or moved after a
            // window running ahead had crossed it. Under the minimum, a loop's
            // window runs straight through the transport's wraps (above), so
            // its jumps are not seams.
            bool headSeam = false;
            if (midiTrack)
            {
                int futureSeamCount = 0;
                auto& scheduledUpTo = midiScheduledUpTo[(size_t) t];
                const auto lastWindowEnd = scheduledUpTo;
                const bool headFollowsLastWindow = midiWindowContinues
                    && ! (loopReadEnd > loopReadStart && ! midiLoopActive);
                forEachLoopTimelineSpan (
                    windowStart, windowLength, midiLoopActive, loopReadStart, loopReadEnd,
                    [&] (const LoopTimelineSpan& span) noexcept
                    {
                        bool seam = span.wrappedBefore;
                        if (span.bufferOffset == 0)
                        {
                            if (headFollowsLastWindow)
                                seam = span.timelineStart != lastWindowEnd;
                            headSeam = seam;
                        }
                        if (seam)
                            ++futureSeamCount;
                        scheduledUpTo = span.timelineStart + span.length;
                    });
                const bool reserved = generatedMidiBudget.reserveStructural (
                    futureSeamCount * kHangingResetBytes);
                jassert (reserved);
                (void) reserved;
            }

            const bool refreshDeferredPedals = hadDeferredPedals && timelineStamp != midiTimelineSeen[(size_t) t];
            if (hadDeferredPedals && ! headSeam && ! refreshDeferredPedals)
                for (std::size_t channel = 0; channel < carriedPedals.lanes.size(); ++channel)
                    for (unsigned lane = 0; lane < carriedPedals.values[channel].size(); ++lane)
                        if ((carriedPedals.lanes[channel] & (1u << lane)) != 0)
                            addGeneratedMidi ((std::uint8_t) (0xB0 | channel), (std::uint8_t) (64 + lane),
                                              carriedPedals.values[channel][lane], 0);
            if (refreshDeferredPedals && windowLength <= 0)
                deferredPedals = carriedPedals;

            const auto playSpan = [&] (const LoopTimelineSpan& span, bool chase) noexcept
            {
                // What the span cannot carry, or the scan budget leaves
                // unread, may hold a note-off: the block gives way to the
                // reset below either way.
                if (generatedMidiBudget.discretionaryBytesAvailable() < kGeneratedEventBytes
                    || midiScheduleScansRemaining <= 0)
                {
                    midiEventsDropped = true;
                    return;
                }

                // The timeline changed since the last block: the notes it
                // started that it no longer ends end here. After a reset
                // at the head there are none left to end. A pedal the
                // edited timeline still holds there keeps them ringing, as
                // it would have; the controllers chase to what it holds,
                // and those it no longer sets go back to their defaults
                // after the note-offs, which a pedal-up behind them still
                // lets go.
                bool restoreControls = false;
                int strandedAt = 0;
                midischedule::HeldControls chasedLanes;
                if (span.bufferOffset == 0 && strandedCheckDue)
                {
                    strandedCheckDue = false;
                    strandedAt = bufferOffsetOf (span.bufferOffset);
                    bool releasedAny = false;
                    const auto released = midischedule::releaseStranded (
                        midiTimeline, useMap ? tm : nullptr, sr, bpm,
                        span.timelineStart, midiScheduleScansRemaining, timelineSounding,
                        midiTimelineHeldScratch,
                        [&] (std::uint8_t status, std::uint8_t data1, std::uint8_t data2,
                             std::int64_t) noexcept
                        {
                            releasedAny = true;
                            return addGeneratedMidi (status, data1, data2, strandedAt);
                        }, &pending);
                    // An edit can take a pedal away without ending a
                    // note. A merge recording looks here every block,
                    // and moves the controllers only when the timeline
                    // changed or a note ended.
                    const bool edited = releasedAny || timelineStamp != midiTimelineSeen[(size_t) t];
                    if (released != midischedule::Outcome::complete
                        || (edited && ! readTimelineHeld()))
                    {
                        midiEventsDropped = true;
                        return;
                    }
                    restoreControls = edited && (heldControls.count() > 0 || refreshDeferredPedals);
                }

                const auto outcome = midischedule::scheduleSpan (
                    midiTimeline, useMap ? tm : nullptr, sr, bpm,
                    { span.timelineStart, span.timelineStart + span.length, chase || restoreControls,
                      span.timelineStart - windowToBuffer - span.bufferOffset, ! chase && restoreControls },
                    midiScheduleScansRemaining, midiControllerChase,
                    [&] (std::uint8_t status, std::uint8_t data1, std::uint8_t data2,
                         std::int64_t sampleInSpan) noexcept
                    {
                        if (restoreControls && sampleInSpan == 0)
                        {
                            const std::array<std::uint8_t, 3> message { status, data1, data2 };
                            chasedLanes.touch (message.data(), (status & 0xF0) == 0xD0 ? 2 : 3);
                        }
                        const int at = bufferOffsetOf (span.bufferOffset + (int) sampleInSpan);
                        return addTimelineMidi (status, data1, data2, at);
                    }, &pending);
                if (outcome == midischedule::Outcome::complete && restoreControls
                    && ! returnControls (heldControls.without (chasedLanes), strandedAt))
                    midiEventsDropped = true;
                if (outcome == midischedule::Outcome::scanBudgetSpent)
                    midiEventsDropped = true;
            };

            // What the recording captures replaces the track's own notes, so the
            // timeline ends where that starts and is chased back in where it
            // stops, wherever the window has got to.
            const auto silentFrom = playsOwnMidi ? midiCaptureStart : 0;
            const auto silentTo   = playsOwnMidi ? midiCaptureEnd : 0;
            auto& silenced = midiTimelineSilenced[(size_t) t];
            forEachLoopTimelineSpan (
                windowStart, windowLength, midiLoopActive, loopReadStart, loopReadEnd,
                [&] (const LoopTimelineSpan& span) noexcept
                {
                    if (pendingPlayback != nullptr)
                    {
                        const auto unwrapped = blockStartSamples - loopReadStart + midiWindowAhead + span.bufferOffset;
                        const auto wraps = std::max<std::int64_t> (0, unwrapped / (loopReadEnd - loopReadStart));
                        pending.playbackPass = loopRecordPassAtBlockStart + (int) wraps;
                    }
                    const bool seam = span.bufferOffset == 0 ? headSeam : span.wrappedBefore;
                    // Structural releases are emitted before every overload
                    // bailout. Their capacity was reserved exactly above, so
                    // an exhausted musical-event or scan budget cannot suppress
                    // this or any later seam's.
                    if (midiTrack && seam
                        && ! emitTimelineRelease (bufferOffsetOf (span.bufferOffset)))
                    {
                        midiEventsDropped = true;
                        return;
                    }

                    forEachPartAround (span, silentFrom, silentTo,
                                       [&] (const LoopTimelineSpan& part, bool silent) noexcept
                    {
                        const bool wasSilent = std::exchange (silenced, silent);
                        if (silent)
                        {
                            if (! wasSilent) endTimelineAt (bufferOffsetOf (part.bufferOffset));
                            if (part.bufferOffset == 0) strandedCheckDue = false;
                            return;
                        }
                        // A first scheduling window can start inside held notes,
                        // even when no previous callback established a discontinuity.
                        const bool head = part.bufferOffset == 0 && (perTrackFlush || scheduledAhead < 0);
                        playSpan (part, midiTrack && ((seam && part.bufferOffset == span.bufferOffset)
                                                      || head || wasSilent));
                    });
                });
            if (! strandedCheckDue)
                midiTimelineSeen[(size_t) t] = timelineStamp;
        };
        if (loopRecordingActive && capturesLiveMidi)
            recordManager.withPendingMidiPlayback (t, scheduleTimelineMidi);
        else
            scheduleTimelineMidi (nullptr);

        if (midiTrack && ! midiEventsDropped)
        {
            timelineSounding = timelineBeforeBlock;
            timelineControls = controlsBeforeBlock;
            const bool counted = midi::forEachMidiSorted (perTrackMidi[(size_t) t], midiOutSortScratch,
                [&] (const midi::MidiSortScratch::EventRef& event) noexcept
                {
                    midischedule::hearTimeline (timelineSounding, timelineControls, event.data, event.numBytes);
                    return true;
                });
            if (! counted) midiEventsDropped = true;
        }

        // Keep live onsets behind scheduled releases at equal timestamps.
        if (pullsLiveMidi) pullLiveMidi (false);

        // The piano roll's keyboard plays a MIDI track past its input routing,
        // and never into the recorder. A frozen track starts no note, its MIDI
        // output port included, but still ends one it started.
        if (midiTrack && auditionBlockCount > 0 && ! midiEventsDropped
            && ! midi::appendAuditions (auditionBlock.data(), auditionBlockCount, t, ! isFrozen,
                                        perTrackMidi[(size_t) t]))
            midiEventsDropped = true;

        // A torn block can deliver a note-on without its note-off, and a
        // dropped one loses note-offs for notes it never started, so neither
        // goes out: the instrument gets the hanging reset in the block's place,
        // which an emptied buffer always holds, and the next block resets
        // again and chases the timeline's held notes back in.
        if (midiEventsDropped)
        {
            deferredPedals = {};
            perTrackMidi[(size_t) t].clear();
            const bool reset = fullReset
                ? midi::emitTransportStopReset (perTrackMidi[(size_t) t], 0)
                : midi::emitHangingReset (perTrackMidi[(size_t) t], 0);
            jassert (reset);
            (void) reset;
            if (fullReset) roomAtRest = perTrackMidi[(size_t) t].remainingBytes();
            timelineSounding.clear();
            liveHeld = {};
            if (midiTrack)
            {
                timelineControls = controlsBeforeBlock;
                for (const auto meta : perTrackMidi[(size_t) t])
                    timelineControls.hear (meta.data, meta.numBytes);
            }
            midiChaseAfterDrop[(size_t) t] = true;
        }
        // Live notes the recorder takes and the instrument does not, its strip
        // passing for the track's own notes with IN off. The lamp and the output
        // port still get them.
        const bool sendsPastInstrument = playsOwnMidi && ! pullsLiveMidi && ! liveRecordMidiScratch.isEmpty();
        if (midiTrack && (sendsPastInstrument || ! perTrackMidi[(size_t) t].isEmpty()))
            session.track (t).midiActivity.store (true, std::memory_order_relaxed);

        // External MIDI output. When this MIDI track has a hardware port
        // selected, mirror the just-built per-track buffer to that port
        // so an external synth/drum machine receives the same notes the
        // loaded instrument plugin (if any) does. Handed to the pump thread
        // via the out-bank's lock-free RT queue, which validates the port
        // under its mutex. Empty buffer skipped to avoid pointless slot use.
        if (! offlineRender && midiTrack && (sendsPastInstrument || ! perTrackMidi[(size_t) t].isEmpty()))
        {
            const int outIdx = session.track (t).midiOutputIndex.load (
                                  std::memory_order_relaxed);
            if (outIdx >= 0)
            {
                // Sort into the pre-reserved output scratch for the dusk
                // queue boundary. Whole-block or
                // nothing, since a partial copy on cap overflow could split
                // paired events (note on/off); empty means the block was
                // dropped and there is nothing to send.
                const auto* outgoing = &perTrackMidi[(size_t) t];
                if (sendsPastInstrument)
                {
                    dusk::copyEventsWhole (*outgoing, midiOutMergeScratch);
                    for (const auto meta : liveRecordMidiScratch)
                        midiOutMergeScratch.addEvent (meta.data, meta.numBytes, meta.samplePosition);
                    outgoing = &midiOutMergeScratch;
                }
                midi::copyMidiSorted (*outgoing, midiOutTrackScratch, midiOutSortScratch);
                if (! midiOutTrackScratch.isEmpty())
                    midiOut.queueRt (outIdx, t, midiOutTrackScratch,
                                     currentSampleRate.load (std::memory_order_relaxed),
                                     context.cycleOffset);
            }
        }

        // Behind the port's copy, which goes on taking the input: what live
        // input holds on the instrument ends there, but for what the timeline
        // holds too.
        if (midiTrack && liveLeavesInstrument)
        {
            const auto add = [&] (const std::uint8_t* data, int numBytes) noexcept
            {
                return perTrackMidi[(size_t) t].addEvent (data, numBytes, 0);
            };
            const auto lanes = liveHeld.controls.without (timelineControls);
            const bool ended = midischedule::releaseBeyond (liveHeld.notes, timelineSounding,
                    [&] (std::uint8_t status, std::uint8_t key, std::uint8_t velocity, int) noexcept
                    {
                        const std::array<std::uint8_t, 3> message { status, key, velocity };
                        return add (message.data(), 3);
                    }) == midischedule::Outcome::complete
                && lanes.forEachPedalDefault (add)
                && lanes.forEachOtherDefault (lanes.otherCount(), add) >= 0;
            if (! ended) midiChaseAfterDrop[(size_t) t] = true;
            liveHeld = {};
        }
        if (midiTrack && ! perTrackMidi[(size_t) t].isEmpty())
            instrumentPlayed[(size_t) t] = roomAtRest != perTrackMidi[(size_t) t].remainingBytes();

        // MIDI tracks have no audio input - their gate is just mute/solo.
        // Audio tracks (and frozen tracks, which read a WAV) require a non-null
        // source to pass.
        const bool stripPasses = (midiTrack && ! isFrozen) ? passes
                                                           : (passes && monoIn != nullptr);

        // A frozen track runs the strip's frozen path: stereo source from the
        // baked WAV (monoIn/monoInR), instrument + EQ/comp skipped. isMidi is
        // therefore false (the plugin path is bypassed); the frozen flag drives
        // the strip. stereoInput true so the R channel is recognised.
        strips[(size_t) t]->latchInsertRequest();
        trackJobs[(size_t) t] = { monoIn, monoInR, deviceInput, deviceInputR,
                                  midiTrack && ! isFrozen, stripPasses, armed,
                                  stereoTrackInput || isFrozen, isFrozen,
                                  strips[(size_t) t]->mayRunHardwareInsert(), takeCutShort };
    }

    // DSP pass
    // Heavy per-strip DSP (the only thing that fans out). Serial path
    // accumulates straight into mixL/busL/auxLaneL; the worker pool
    // instead has each lane accumulate its strip subset into its own buffer
    // set, then a serial reduce sums the lanes in. Metering + recording run on
    // the serial tail below - the audio thread, after all strips are done -
    // reading each strip's just-produced output, so worker threads only ever
    // run pure DSP. (The parallel reduce regroups the float sum, so the master
    // is bit-identical only in serial mode; the parallel difference is a
    // deterministic ~1e-7, far below audibility.)
    perfLap (PerfSections::kPre);

    // The pool takes a block only when two or more strips will run their
    // chain, and wakes a worker for each of them past the first, up to every
    // worker it holds; the others sleep through the block. With none or one,
    // the audio thread runs the block's strips itself and no worker wakes.
    // willRunChain only steers the plan: every strip runs exactly once either
    // way, so a wrong guess costs time, not correctness. A strip whose
    // compressor is keyed from another runs after it, on its lane.
    routeReturnMutes (blockStartSamples, anyBusSolo);
    resolveBlockKeys();
    // A sample missed up to here was for live playing.
    if (rtBounceStarts)
    {
        for (auto* strip : strips)
        {
            strip->startRender();
            strip->expectInsert (false);
        }
        for (auto& laneStrip : auxLaneStrips) laneStrip.expectInserts (false);
        rtBounceRolled.store (true, std::memory_order_release);
    }
    for (int t = 0; t < Session::kNumTracks; ++t)
        if (trackJobs[(size_t) t].takeCutShort) strips[(size_t) t]->countTakeFailure();
    int poolLanes = 0;
    if (workerPool.isActive())
    {
        fixedLanes = poolDispatchForced.load (std::memory_order_relaxed);
        poolLanes = planStripLanes (numSamples, fixedLanes);
    }

    if (poolLanes >= 2)
    {
        poolDispatches.fetch_add (1, std::memory_order_relaxed);
        lastPoolLanes.store (poolLanes, std::memory_order_relaxed);
        plannedLanes = poolLanes;
        currentBlockSamples = numSamples;
        workerPool.runBlock (poolLanes - 1);
        reduceLaneAccum (numSamples);
        // Groups with a hardware insert were skipped in the lanes
        // (processStripLane) because its send writes the shared device-output
        // buffer; sum them here on the audio thread, where that write is
        // single-threaded.
        keyrouting::forEachHeld (blockKeys, lanePlan, [&] (int t)
        {
            accumulateStrip (t, mixL.data(), mixR.data(),
                             busLPtrs, busRPtrs, auxLanePtrsL, auxLanePtrsR, numSamples);
        });
    }
    else
    {
        lastPoolLanes.store (0, std::memory_order_relaxed);
        keyrouting::forEachInOrder (blockKeys, [&] (int t)
        {
            accumulateStrip (t, mixL.data(), mixR.data(),
                             busLPtrs, busRPtrs, auxLanePtrsL, auxLanePtrsR, numSamples);
        });
    }

    perfLap (PerfSections::kStrips);

    // The part of this block a linear take keeps, shared by every armed track.
    // Outside samples are discarded, NOT written as zeros, so the WAV's frame
    // count equals the punch window length. Loop capture uses the immutable
    // per-pass spans instead.
    int linearCaptureOffset = 0;
    int linearCaptureLength = 0;
    if (recordManagerActive && ! loopRecordingActive)
    {
        const auto sliceStart = std::max (blockStartSamples, captureStart);
        const auto sliceEnd   = std::min (blockStartSamples + numSamples, captureEnd);
        if (sliceEnd > sliceStart)
        {
            linearCaptureOffset = (int) (sliceStart - blockStartSamples);
            linearCaptureLength = (int) (sliceEnd - sliceStart);
        }
    }

    // What the input capture keeps of this block, so a printed track keeps
    // the same input samples, passes and positions when its strip delivers
    // them.
    bool captureKeepsInput = false;
    if (recordManagerActive && anyPrintCapture)
    {
        if (loopRecordingActive)
            forEachRecordCaptureSpan ([this, &captureKeepsInput] (const RecordManager::LoopCaptureSpan& span) noexcept
            {
                captureSchedule.add ({ captureClock + span.inputOffset, span.numSamples, span.passOrdinal,
                                       span.timelineStart, span.startsPass, span.endsPass });
                captureKeepsInput = true;
            });
        else if (linearCaptureLength > 0)
        {
            captureSchedule.add ({ captureClock + linearCaptureOffset, linearCaptureLength, 0,
                                   blockStartSamples + linearCaptureOffset, false, false });
            captureKeepsInput = true;
        }
    }

    // Post-DSP serial tail: metering + recording (audio thread).
    const double auditionRate = currentSampleRate.load (std::memory_order_relaxed);
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& job = trackJobs[(size_t) t];
        session.track (t).meterGrDb.store (strips[(size_t) t]->getCurrentGrDb(),
                                            std::memory_order_relaxed);
        session.track (t).meterOutLDb.store (strips[(size_t) t]->getOutLDb(),
                                              std::memory_order_relaxed);
        session.track (t).meterOutRDb.store (strips[(size_t) t]->getOutRDb(),
                                              std::memory_order_relaxed);

        // Output peak for MIDI tracks: the strip's "input" meter only
        // measures the audio source feeding the strip, which is null on
        // a MIDI track since the audio is generated INSIDE the strip by
        // the instrument plugin. Without this branch the strip meter
        // stays flat even while the synth is audible at master. Write
        // the post-DSP peak (same buffer the recorder uses for printed-
        // FX captures) into the input-meter atom so the UI's existing
        // poll renders a real level for MIDI tracks.
        float instrumentPeak = 0.0f;
        if (job.isMidi)
        {
            const int n = strips[(size_t) t]->getLastProcessedSamples();
            if (auto* lp = strips[(size_t) t]->getLastProcessedMono(); lp != nullptr && n > 0)
            {
                const auto rng = findSignedMinMax (lp, n);
                const float pk = std::max (std::abs (rng.min), std::abs (rng.max));
                instrumentPeak = pk;
                session.track (t).meterInputDb.store (
                    pk > 1e-5f ? dusk::audio::gainToDecibels (pk, -100.0f) : -100.0f,
                    std::memory_order_relaxed);
            }
            if (auto* rp = strips[(size_t) t]->getLastProcessedR(); rp != nullptr && n > 0)
            {
                const auto rng = findSignedMinMax (rp, n);
                const float pk = std::max (std::abs (rng.min), std::abs (rng.max));
                instrumentPeak = std::max (instrumentPeak, pk);
                session.track (t).meterInputRDb.store (
                    pk > 1e-5f ? dusk::audio::gainToDecibels (pk, -100.0f) : -100.0f,
                    std::memory_order_relaxed);
            }
        }
        auditionGates[(size_t) t].afterBlock (numSamples, instrumentPeak, auditionRate);

        // Recording capture - armed tracks always commit their input to
        // disk while recording. By default the raw deviceInput is written;
        // when the take prints (PRINT was on when Record was pressed), the
        // post-EQ/post-comp buffer that the strip just produced is written
        // instead, "printing" the channel-strip processing to the WAV.
        if (isRecording && job.armed && job.deviceInput != nullptr)
        {
            // Default sources: the device input, on R for stereo tracks only.
            const float* recL = job.deviceInput;
            const float* recR = job.stereoInput ? job.deviceInputR : nullptr;
            auto& print = printCaptures[(size_t) t];
            if (print.print)
            {
                // The strip's post-effect buffers, both L and R. A strip
                // resting on a silent input produced none, and its output
                // would be that silence.
                auto& strip = *strips[(size_t) t];
                if (auto* processed = strip.getLastProcessedMono();
                    processed != nullptr
                    && strip.getLastProcessedSamples() >= numSamples)
                {
                    recL = processed;
                    if (job.stereoInput)
                        recR = strip.getLastProcessedR();  // may be nullptr -> recorder duplicates L
                }
                // A count-in, a pre-roll or the wait for a punch-in keeps no
                // input, and the strip's delay can still move in it, so the
                // take's delay is the one the strip has in the first block
                // whose input the capture keeps.
                if (print.delay < 0 && captureKeepsInput)
                {
                    print.delay = (int) std::min<std::int64_t> (strip.getProcessedLatencySamples(),
                                                                CaptureSchedule::kHorizonSamples);
                    longestPrintDelay = std::max (longestPrintDelay, print.delay);
                }
                if (print.delay >= 0)
                    capturePrinted (t, recL, recR, print, numSamples, loopRecordingActive);
            }
            else if (loopRecordingActive)
            {
                forEachRecordCaptureSpan (
                    [&] (const RecordManager::LoopCaptureSpan& span) noexcept
                    {
                        const float* writeL = recL + span.inputOffset;
                        const float* writeR = recR != nullptr
                            ? recR + span.inputOffset : nullptr;
                        recordManager.writeInputBlock (
                            t, writeL, writeR, span.numSamples, &span);
                    });
            }
            else if (linearCaptureLength > 0)
            {
                const float* writeL = recL + linearCaptureOffset;
                const float* writeR = recR != nullptr ? recR + linearCaptureOffset : nullptr;
                recordManager.writeInputBlock (t, writeL, writeR, linearCaptureLength);
            }
        }

    }

    if (recordManagerActive)
    {
        captureClock += numSamples;
        captureSchedule.forgetBefore (captureClock - longestPrintDelay);
    }

    perfLap (PerfSections::kMeterRecordTail);

    // Only the direct tracks are in the mix yet; while the buses' compressor
    // stage holds its latency they carry it too, so the bus-routed tracks
    // land with them.
    directBusAlign.process (mixL.data(), mixR.data(), numSamples, busCompStage.block(), false, nullptr);

    for (int a = 0; a < Session::kNumBuses; ++a)
    {
        const auto& params = session.bus (a).strip;

        // Bus automation routing - mirror of the per-track / per-aux blocks.
        // Drive liveFaderDb / livePan from the lane in Read or
        // (Touch && !touched) mode; pass the manual setpoint through
        // otherwise. BusStrip::updateGainTargets reads both. routeReturnMutes
        // has done the mute, which the keys need before the strips run.
        {
            const int amode = params.automationMode.load (std::memory_order_acquire);
            {
                const auto& lane = params.automationLanes[(size_t) AutomationParam::FaderDb];
                const bool touched = params.faderTouched.load (std::memory_order_acquire);
                const bool readsLane = (amode == (int) AutomationMode::Read
                                        || (amode == (int) AutomationMode::Touch && ! touched))
                                     && ! lane.passOpen.load (std::memory_order_acquire);
                const auto& pts = lane.pointsForRead();
                const float v = (readsLane && ! pts.empty())
                    ? evaluateLane (pts, blockStartSamples, AutomationParam::FaderDb)
                    : params.faderDb.load (std::memory_order_relaxed);
                params.liveFaderDb.store (v, std::memory_order_relaxed);
            }
            {
                const auto& lane = params.automationLanes[(size_t) AutomationParam::Pan];
                const bool touched = params.panTouched.load (std::memory_order_acquire);
                const bool readsLane = (amode == (int) AutomationMode::Read
                                        || (amode == (int) AutomationMode::Touch && ! touched))
                                     && ! lane.passOpen.load (std::memory_order_acquire);
                const auto& pts = lane.pointsForRead();
                const float v = (readsLane && ! pts.empty())
                    ? evaluateLane (pts, blockStartSamples, AutomationParam::Pan)
                    : params.pan.load (std::memory_order_relaxed);
                params.livePan.store (v, std::memory_order_relaxed);
            }
        }

        if (! busPasses[(size_t) a])
        {
            busStrips[(size_t) a].discardPendingDrain();
            continue;
        }

        // A bus keyed from a track reads that strip's key in time with the
        // strips' outputs, or silence when the strip published none.
        const float* keyL = nullptr;
        const float* keyR = nullptr;
        bool keySounds = false;
        if (const int from = blockKeys.busSource[(size_t) a]; from != keyrouting::kNone)
        {
            const auto& keyStrip = *strips[(size_t) from];
            const bool published = keyStrip.keyTapSamples() == numSamples
                                && keyStrip.busKeyTapL() != nullptr;
            keyL = published ? keyStrip.busKeyTapL() : keySilence.data();
            keyR = published ? keyStrip.busKeyTapR() : keySilence.data();
            if (published && params.compEnabled.load (std::memory_order_relaxed))
            {
                const auto kL = findSignedMinMax (keyL, numSamples);
                const auto kR = findSignedMinMax (keyR, numSamples);
                keySounds = std::max ({ std::abs (kL.min), std::abs (kL.max),
                                        std::abs (kR.min), std::abs (kR.max) }) > 1e-6f;
            }
        }

        // Let held DSP output drain before sleeping an input-silent subgroup.
        {
            const auto rngL = findSignedMinMax (busL[(size_t) a].data(), numSamples);
            const auto rngR = findSignedMinMax (busR[(size_t) a].data(), numSamples);
            const float peak = std::max (
                std::max (std::abs (rngL.min), std::abs (rngL.max)),
                std::max (std::abs (rngR.min), std::abs (rngR.max)));
            if (peak <= 1e-6f && ! keySounds && ! busStrips[(size_t) a].hasPendingDrain())
            {
                // Bus pass is being skipped (no audio routed). Reset the
                // post-bus meter to silence so the UI doesn't keep showing
                // the last-played level - otherwise the LED freezes at
                // whatever value the meter held right before the skip
                // engaged.
                params.meterPostBusLDb.store (-100.0f, std::memory_order_relaxed);
                params.meterPostBusRDb.store (-100.0f, std::memory_order_relaxed);
                params.meterPostBusRmsL.store (0.0f, std::memory_order_relaxed);
                params.meterPostBusRmsR.store (0.0f, std::memory_order_relaxed);
                params.meterGrDb.store (0.0f, std::memory_order_relaxed);
                continue;
            }
        }

        busStrips[(size_t) a].processInPlace (busL[(size_t) a].data(),
                                              busR[(size_t) a].data(),
                                              numSamples, keyL, keyR);
        auto* capBusL = stemBusCapL[(size_t) a].load (std::memory_order_acquire);
        auto* capBusR = stemBusCapR[(size_t) a].load (std::memory_order_relaxed);
        if (capBusL != nullptr && capBusR != nullptr)
        {
            dusk::audio::vecAdd (capBusL, busL[(size_t) a].data(), numSamples);
            dusk::audio::vecAdd (capBusR, busR[(size_t) a].data(), numSamples);
        }
        dusk::audio::vecAdd (mixL.data(), busL[(size_t) a].data(), numSamples);
        dusk::audio::vecAdd (mixR.data(), busR[(size_t) a].data(), numSamples);
    }

    perfLap (PerfSections::kBuses);

    // Master-stage PDC (see recomputePdc): the dry mix - tracks + buses, all
    // summed by here - waits for the deepest aux-lane latency so the wet
    // returns added below land aligned. Retarget only while stopped; a
    // mid-roll delay-length change on the full mix would click.
    {
        const int dryTarget = masterDryPdcTarget.load (std::memory_order_relaxed);
        if (! (isPlaying || isRecording))
        {
            if (dryTarget != masterDryPdcApplied)
            {
                masterDryPdcApplied = dryTarget;
                masterDryPdcL.reset();
                masterDryPdcR.reset();
                masterDryPdcL.setDelay (dryTarget);
                masterDryPdcR.setDelay (dryTarget);
            }
            for (int a = 0; a < Session::kNumAuxLanes; ++a)
            {
                const int t = auxReturnPdcTarget[(size_t) a].load (std::memory_order_relaxed);
                if (t != auxReturnPdcApplied[(size_t) a])
                {
                    auxReturnPdcApplied[(size_t) a] = t;
                    auxReturnPdcL[(size_t) a].reset();
                    auxReturnPdcR[(size_t) a].reset();
                    auxReturnPdcL[(size_t) a].setDelay (t);
                    auxReturnPdcR[(size_t) a].setDelay (t);
                }
            }
        }
        if (masterDryPdcApplied > 0)
        {
            auto* mL = mixL.data();
            auto* mR = mixR.data();
            for (int i = 0; i < numSamples; ++i)
            {
                masterDryPdcL.pushSample (mL[i]);
                masterDryPdcR.pushSample (mR[i]);
                mL[i] = masterDryPdcL.popSample();
                mR[i] = masterDryPdcR.popSample();
            }
        }
    }

    // AUX automation routing. Mirror of the per-track per-block block
    // up at the top: for each aux lane, drive liveReturnLevelDb from the
    // lane in Read or (Touch && !touched) mode, and pass the manual
    // setpoint through otherwise. AuxLaneStrip reads the live atom - see
    // updateGainTarget. routeReturnMutes has done the mute.
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
    {
        auto& aparams = session.auxLane (a).params;
        const int amode = aparams.automationMode.load (std::memory_order_acquire);

        const auto& lane = aparams.automationLanes[(size_t) AutomationParam::FaderDb];
        const bool touched = aparams.faderTouched.load (std::memory_order_acquire);
        const bool readsLane = (amode == (int) AutomationMode::Read
                                || (amode == (int) AutomationMode::Touch && ! touched))
                             && ! lane.passOpen.load (std::memory_order_acquire);
        const auto& pts = lane.pointsForRead();
        const float v = (readsLane && ! pts.empty())
            ? evaluateLane (pts, blockStartSamples, AutomationParam::FaderDb)
            : aparams.returnLevelDb.load (std::memory_order_relaxed);
        aparams.liveReturnLevelDb.store (v, std::memory_order_relaxed);
    }

    // Master automation routing - single FaderDb lane.
    {
        auto& mparams = session.master();
        const int amode = mparams.automationMode.load (std::memory_order_acquire);
        const auto& lane = mparams.automationLanes[(size_t) AutomationParam::FaderDb];
        const bool touched = mparams.faderTouched.load (std::memory_order_acquire)
                          || mparams.surfaceFaderTouched.load (std::memory_order_acquire);
        const bool readsLane = (amode == (int) AutomationMode::Read
                                || (amode == (int) AutomationMode::Touch && ! touched))
                             && ! lane.passOpen.load (std::memory_order_acquire);
        const auto& pts = lane.pointsForRead();
        const float v = (readsLane && ! pts.empty())
            ? evaluateLane (pts, blockStartSamples, AutomationParam::FaderDb)
            : mparams.faderDb.load (std::memory_order_relaxed);
        mparams.liveFaderDb.store (v, std::memory_order_relaxed);
    }

    // AUX return lanes - process each lane's accumulated send buffer
    // through its plugin chain, then sum the wet output into master. Same
    // silence-skip optimisation as the bus pass above so idle lanes (no
    // channel sending to them) don't run their plugins.
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
    {
        // Tail-aware skip. A loaded send effect (reverb / delay) keeps
        // ringing after its input goes silent, so an input-peak skip
        // would hard-cut the tail at a block boundary. Instead, a lane
        // with loaded plugin slots only sleeps once its wet OUTPUT has
        // measured <= 1e-6 (~-120 dBFS) for kAuxTailSilenceSeconds of
        // CONSECUTIVE blocks - any audible output resets the clock
        // below, so the skip cannot engage mid-decay. What freezes is
        // the plugin's sub-audible residue, which resumes (still
        // sub-audible) on the next send. Hardware-insert lanes never
        // skip (outboard gear returns audio regardless of the send
        // level, and measuring that return requires running the block).
        bool laneHasPlugin = false, laneHasHardware = false;
        for (auto& m : auxLaneStrips[(size_t) a].insertMode)
        {
            const int mode = m.load (std::memory_order_relaxed);
            if (mode == AuxLaneStrip::kInsertPlugin)   laneHasPlugin   = true;
            if (mode == AuxLaneStrip::kInsertHardware) laneHasHardware = true;
        }

        const auto lanePeak = [this, numSamples] (int lane) -> float
        {
            const auto rngL = findSignedMinMax (auxLaneL[(size_t) lane].data(), numSamples);
            const auto rngR = findSignedMinMax (auxLaneR[(size_t) lane].data(), numSamples);
            return std::max (
                std::max (std::abs (rngL.min), std::abs (rngL.max)),
                std::max (std::abs (rngR.min), std::abs (rngR.max)));
        };

        if (! laneHasHardware)
        {
            const float inPeak = lanePeak (a);
            const bool inputSilent = inPeak <= 1e-6f;

            // auxSilentRunSamples is zeroed in prepareForSelfTest, so a
            // sample-rate change can't hold a stale count against the
            // new window.
            const double srNow = currentSampleRate.load (std::memory_order_relaxed);
            const std::int64_t tailSamples = (std::int64_t) (kAuxTailSilenceSeconds
                                                            * (srNow > 0.0 ? srNow : 48000.0));
            // Empty lanes skip immediately on silent input (no tail to
            // protect); plugin lanes wait out the tail window.
            const bool canSkip = inputSilent
                              && (! laneHasPlugin
                                  || auxSilentRunSamples[(size_t) a] >= tailSamples)
                              && auxBusAlignHeld[(size_t) a] <= 0;
            if (canSkip)
            {
                // Reset the aux-lane meter on skip - same rationale as the
                // bus-pass skip above. Without this the lane LED freezes
                // at the last-played level.
                auto& auxLaneRef = session.auxLane (a);
                auxLaneRef.params.meterPostL.store (-100.0f, std::memory_order_relaxed);
                auxLaneRef.params.meterPostR.store (-100.0f, std::memory_order_relaxed);
                continue;
            }
            if (! inputSilent)
                auxSilentRunSamples[(size_t) a] = 0;
        }

        auxLaneStrips[(size_t) a].processStereoBlock (auxLaneL[(size_t) a].data(),
                                                        auxLaneR[(size_t) a].data(),
                                                        numSamples,
                                                        currentDeviceInputs,
                                                        numCurrentDeviceInputs,
                                                        currentDeviceOutputs,
                                                        numCurrentDeviceOutputs);
        // Master-stage PDC: shorter-latency returns wait for the deepest lane
        // so every wet path lands on the (equally delayed) dry mix.
        if (auxReturnPdcApplied[(size_t) a] > 0)
        {
            auto* wL = auxLaneL[(size_t) a].data();
            auto* wR = auxLaneR[(size_t) a].data();
            auto& dL = auxReturnPdcL[(size_t) a];
            auto& dR = auxReturnPdcR[(size_t) a];
            for (int i = 0; i < numSamples; ++i)
            {
                dL.pushSample (wL[i]);
                dR.pushSample (wR[i]);
                wL[i] = dL.popSample();
                wR[i] = dR.popSample();
            }
        }
        // The return carries the buses' compressor stage, as the direct tracks
        // do, and keeps its lane awake until what that delay holds is out.
        if (const auto& busStage = busCompStage.block(); busStage.write)
        {
            const auto rngL = findSignedMinMax (auxLaneL[(size_t) a].data(), numSamples);
            const auto rngR = findSignedMinMax (auxLaneR[(size_t) a].data(), numSamples);
            const float returnPeak = std::max ({ std::abs (rngL.min), std::abs (rngL.max),
                                                 std::abs (rngR.min), std::abs (rngR.max) });
            auxBusAlignHeld[(size_t) a] = returnPeak > 1e-6f
                ? busStage.latency : std::max (0, auxBusAlignHeld[(size_t) a] - numSamples);
            auxBusAlign[(size_t) a].process (auxLaneL[(size_t) a].data(), auxLaneR[(size_t) a].data(),
                                             numSamples, busStage, false, nullptr);
        }
        else
            auxBusAlignHeld[(size_t) a] = 0;
        auto* capAuxL = stemAuxCapL[(size_t) a].load (std::memory_order_acquire);
        auto* capAuxR = stemAuxCapR[(size_t) a].load (std::memory_order_relaxed);
        if (capAuxL != nullptr && capAuxR != nullptr)
        {
            dusk::audio::vecAdd (capAuxL, auxLaneL[(size_t) a].data(), numSamples);
            dusk::audio::vecAdd (capAuxR, auxLaneR[(size_t) a].data(), numSamples);
        }
        dusk::audio::vecAdd (mixL.data(), auxLaneL[(size_t) a].data(), numSamples);
        dusk::audio::vecAdd (mixR.data(), auxLaneR[(size_t) a].data(), numSamples);

        // Tail clock: advances only while the wet output has decayed to
        // silence (input silence is implied - a loud input resets the
        // run above before processing). Once it passes the tail window
        // the skip engages on the next silent-input block.
        if (laneHasPlugin && ! laneHasHardware)
        {
            if (std::max (lanePeak (a), auxLaneStrips[(size_t) a].getPreReturnPeak()) <= 1e-6f)
                auxSilentRunSamples[(size_t) a] += numSamples;
            else
                auxSilentRunSamples[(size_t) a] = 0;
        }
    }

    perfLap (PerfSections::kAuxes);

    master.processInPlace (mixL.data(), mixR.data(), numSamples);

    // Realtime bounce: push each armed sink's block to its disk writer.
    // Post-master, pre-metronome, so the monitoring click never prints.
    // Writes are gated on the transport actually rolling - the sinks are
    // armed while stopped, and capturing the pre-roll would front-pad every
    // file with silence. The scratch WIPES are not gated: the taps
    // accumulate during stopped callbacks too (input monitoring runs the
    // strips), and an unwiped pre-roll prints as a summed burst at sample 0.
    // ThreadedFileWriter::push is a lock-free SPSC ring push (a shared drain
    // pool writes it to disk), so this stays RT-safe.
    if (const int nSinks = rtBounceSinkCount.load (std::memory_order_acquire);
        nSinks > 0)
    {
        auto* sinks = rtBounceSinks.load (std::memory_order_relaxed);
        for (int s = 0; sinks != nullptr && s < nSinks; ++s)
        {
            auto& sink = sinks[s];
            if (isPlaying)
            {
                const float* srcL = sink.srcL != nullptr ? sink.srcL : mixL.data();
                const float* srcR = sink.srcR != nullptr ? sink.srcR : mixR.data();

                int offset = 0;
                if (sink.leadRemaining > 0)
                {
                    offset = (int) std::min ((std::int64_t) numSamples, sink.leadRemaining);
                    sink.leadRemaining -= offset;
                }
                const auto already = sink.written.load (std::memory_order_relaxed);
                const int n = (int) std::min ((std::int64_t) (numSamples - offset),
                                                sink.cap - already);
                if (n > 0)
                {
                    const float* chans[2] = { srcL + offset, srcR + offset };
                    if (sink.writer->push (chans, 2, n))
                        sink.written.store (already + n, std::memory_order_release);
                    else
                        sink.writeFailed.store (true, std::memory_order_release);
                }
            }
            if (sink.wipeL != nullptr)
            {
                dusk::audio::vecClear (sink.wipeL, numSamples);
                dusk::audio::vecClear (sink.wipeR, numSamples);
            }
        }
    }
    if (! (isPlaying || isRecording) && rtBounceHoldsMixer.load (std::memory_order_relaxed))
        rtBounceRestedSamples.fetch_add (numSamples, std::memory_order_release);

    // Metronome - push session BPM + enable into the click generator each
    // block (cheap atomic loads), then mix the click into the post-master
    // bus. Click is post-master so it never gets EQ'd or compressed by
    // the master strip - it's purely a monitoring aid.
    // Apply per-mode metronome flags from the right-click menu:
    //   - clickWhileRecording / clickWhilePlaying say whether a take and
    //     playback click.
    //   - onlyDuringCountIn overrides the first - the click stops the
    //     instant the take's first sample arrives.
    //   - polyphonic forwarded to Metronome.setPolyphonic so a new
    //     click can trigger before the previous body finishes.
    const bool wantWhileRec  = session.metronomeClickWhileRecording.load (std::memory_order_relaxed);
    const bool wantWhilePlay = session.metronomeClickWhilePlaying  .load (std::memory_order_relaxed);
    const bool onlyCountIn   = session.metronomeOnlyDuringCountIn  .load (std::memory_order_relaxed);
    const bool polyphonic    = session.metronomePolyphonic         .load (std::memory_order_relaxed);

    metronome.setEnabled    (session.metronomeEnabled.load (std::memory_order_relaxed));
    const TempoMap* tmMetro = rtTempoMap.read();
    metronome.setBpm (session.tempoBpm.load (std::memory_order_relaxed));
    metronome.setBeatsPerBar(session.beatsPerBar.load (std::memory_order_relaxed));
    metronome.setVolumeDb   (session.metronomeVolDb.load (std::memory_order_relaxed));
    metronome.setPolyphonic (polyphonic);
    {
        const auto recStart     = activeRecordStart.load (std::memory_order_relaxed);
        const auto countInStart = activeCountInStart.load (std::memory_order_relaxed);

        // Whether a stretch of the block may start clicks:
        //   - Count-in bar: always. The user enabled count-in to get these
        //     clicks, so they sound with the CLICK toggle off too.
        //   - The rest of the way to the take, a punch pre-roll or the wait
        //     for the punch-in: while the CLICK toggle is on.
        //   - Recording: gated by clickWhileRecording AND NOT
        //     (onlyDuringCountIn).
        //   - Playing: gated by clickWhilePlaying.
        // The click is a monitoring aid and must never print: an offline
        // bounce captures the mix it is about to be added to, so a render
        // starts none. (Realtime bounces capture pre-click, upstream.)
        const bool clicksInRoll = ! offlineRender
                               && (isRecording ? wantWhileRec && ! onlyCountIn
                                               : isPlaying && wantWhilePlay);
        const bool rollsIntoTake = isRecording
                                && (! loopRecordingActive || loopRecordPassAtBlockStart == 1);

        // The post-master click follows every mix delay. Master-stage PDC
        // uses the applied delay because its target can change mid-roll.
        const int mixLatency = getAggregatePdcLatencySamples()
                             + strips[0]->getOversamplingLatencySamples()
                             + stripCompStage.latencySamples() + busCompStage.latencySamples()
                             + masterDryPdcApplied + master.getOversamplingLatencySamples()
                             + masterCompStage.latencySamples() + getMasterTapeLatencySamples();
        auto clickStart = blockStartSamples - (std::int64_t) mixLatency;
        // It crosses a loop seam that much after the playhead, so behind a wrap
        // it first plays out the end of the loop. A seek takes it along at once.
        const auto loopLength = loopReadEnd - loopReadStart;
        if (loopLength > 0 && clickStart < loopReadStart && blockStartSamples == lastBlockEndSample
            && lastClickEndSample > clickStart && (lastClickEndSample - clickStart) % loopLength == 0)
            clickStart = lastClickEndSample;

        const double clickRate = currentSampleRate.load (std::memory_order_relaxed);
        const bool followsMap = tmMetro != nullptr && ! tmMetro->empty() && clickRate > 0.0;
        forEachLoopTimelineSpan (clickStart, numSamples, loopLength > 0, loopReadStart, loopReadEnd,
            [&] (const LoopTimelineSpan& span) noexcept
            {
                const auto spanEnd = span.timelineStart + span.length;
                for (auto start = span.timelineStart; start < spanEnd;)
                {
                    auto end = spanEnd;
                    bool clicks = clicksInRoll, countIn = false;
                    if (rollsIntoTake && ! span.wrappedBefore && start < recStart)
                    {
                        clicks  = ! offlineRender;
                        countIn = start >= countInStart;
                        end = std::min (end, countIn ? recStart : countInStart);
                    }

                    auto quarterNote = std::numeric_limits<double>::quiet_NaN();
                    if (followsMap && clicks && (countIn || metronome.isEnabled()))
                    {
                        const auto& points = tmMetro->points();
                        const auto next = std::upper_bound (points.begin(), points.end(), start,
                            [] (std::int64_t sample, const TempoPoint& point) { return sample < point.timelineSamples; });
                        if (next != points.end())
                            end = std::min (end, next->timelineSamples);
                        quarterNote = start < 0
                            ? (double) start * (double) points.front().bpm / (60.0 * clickRate)
                            : tmMetro->samplesToTicksFractional (start, clickRate) / (double) kMidiTicksPerQuarter;
                        metronome.setBpm (tmMetro->bpmAt (start));
                    }

                    const auto offset = span.bufferOffset + (int) (start - span.timelineStart);
                    metronome.process (start, clicks, mixL.data() + offset, mixR.data() + offset,
                                       (int) (end - start), countIn, quarterNote);
                    start = end;
                }
                lastClickEndSample = spanEnd;
            });
        if (! isRolling)
            lastClickEndSample = std::numeric_limits<std::int64_t>::min();
    }

    writeMasterMixToOutput (outputChannelData, numOutputChannels, numSamples, context.offlineRender);

    auto nextBlockStart = blockStartSamples + numSamples;
    if (isPlaying || isRecording)
    {
        if (loopRecordingActive)
        {
            const auto loopStart = loopRecordPlan.loopStartSample;
            const auto loopEnd   = loopRecordPlan.loopEndSample;
            if (nextBlockStart >= loopEnd)
            {
                const auto loopLength = loopEnd - loopStart;
                const auto distancePastEnd = nextBlockStart - loopEnd;
                const auto crossings = 1 + distancePastEnd / loopLength;
                nextBlockStart = loopStart + distancePastEnd % loopLength;
                activeLoopRecordPassOrdinal.fetch_add ((int) crossings,
                                                        std::memory_order_relaxed);
            }
        }
        else if (playbackLoopActive && nextBlockStart >= loopReadEnd)
        {
            nextBlockStart = loopReadStart + (nextBlockStart - loopReadEnd) % (loopReadEnd - loopReadStart);
        }
        transport.finishAudioBlock (nextBlockStart);
    }

    lastBlockWasLoopRecording = loopRecordingActive;
    lastBlockEndSample = nextBlockStart;

    // Detect xrun: callback work shouldn't exceed the buffer's wall-clock
    // budget. If it does, we'd glitch on the next callback. Track the count
    // for the status bar. Same pass also updates the smoothed CPU usage
    // (callback wall-time / buffer audio-time, one-pole LPF) which the
    // status bar polls.
    perfLap (PerfSections::kMasterOut);
    if (perfOn)
    {
        perf.totalTicks.fetch_add (juce::Time::getHighResolutionTicks() - callbackStart,
                                   std::memory_order_relaxed);
        perf.blocks.fetch_add (1, std::memory_order_relaxed);
    }

    const auto sr = currentSampleRate.load (std::memory_order_relaxed);
    if (sr > 0.0)
    {
        const double bufferMs = 1000.0 * (double) numSamples / sr;
        const double elapsedMs = (double) (juce::Time::getHighResolutionTicks() - callbackStart)
                                     * secondsPerTick * 1000.0;
        if (elapsedMs > bufferMs)
            noteEngineXRun();

        if (bufferMs > 0.0)
        {
            const float instant = (float) std::clamp (elapsedMs / bufferMs, 0.0, 2.0);
            // 0.2 coefficient -> ~5-block smoothing; fast enough that the
            // user sees real spikes, slow enough to mask single-block jitter.
            const float prev = cpuUsage.load (std::memory_order_relaxed);
            cpuUsage.store (prev + 0.2f * (instant - prev), std::memory_order_relaxed);
        }
    }
}
} // namespace duskstudio
