#include "Vst3Instance.h"
#include "Vst3Bundle.h"
#include "Vst3BusPlan.h"
#include "Vst3HostContext.h"
#include "Vst3MidiNoteTracker.h"
#include "Vst3ParameterChanges.h"
#include "Vst3StateBlob.h"

#include <public.sdk/source/vst/hosting/connectionproxy.h>
#include <public.sdk/source/vst/hosting/eventlist.h>
#include <public.sdk/source/vst/hosting/module.h>
#include <public.sdk/source/vst/hosting/processdata.h>
#include <public.sdk/source/vst/utility/stringconvert.h>
#include <public.sdk/source/common/memorystream.h>

#include "../hosting/MidiFit.h"
#include "../hosting/SpscRing.h"
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivsthostapplication.h>
#include <pluginterfaces/vst/ivstmidicontrollers.h>
#include <pluginterfaces/vst/ivstunits.h>
#include <pluginterfaces/vst/vstspeaker.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <utility>

namespace duskstudio::vst3
{
using namespace Steinberg;

namespace
{
// A plug-in can call its UI handler from process(). Other threads may still
// be editing the same instance, so this belongs to the calling thread.
thread_local Vst3HostContext::Callbacks* inAudioBlock = nullptr;
thread_local Vst3HostContext::Callbacks* inFlush = nullptr;

// Bit for bit, so a processor repeating the value it last reported changes nothing.
bool sameValue (double a, double b) noexcept { return std::memcmp (&a, &b, sizeof a) == 0; }
} // namespace

// Impl is the host-context Callbacks owner: editor param edits (performEdit) land
// here and join host-initiated setParamValue in one UI->RT ring; resize requests
// forward to whatever Vst3Editor is attached.
struct Vst3Instance::Impl : public Vst3HostContext::Callbacks
{
    Vst3HostContext host;

    IPtr<Vst::IComponent>      component;
    IPtr<Vst::IAudioProcessor> processor;
    IPtr<Vst::IEditController> controller;
    bool controllerIsComponent = false;   // single-component plugin
    IPlugView* editorView = nullptr;

    // Keeps component<->controller messaging alive (presets, custom UIs).
    IPtr<Vst::ConnectionProxy> componentCP, controllerCP;

    hosting::PortLayout layout;
    detail::AudioBusPlan audioBuses;
    int  mainInBus = -1, mainOutBus = -1, sidechainBus = -1;
    bool hasEventIn = false;

    // One audio bus as discoverBuses() read it.
    struct ReadBus
    {
        bool  valid = false;
        int32 busType = 0;
        int32 channelCount = 0;
        uint32 flags = 0;

        bool operator== (const ReadBus& other) const noexcept
        {
            return valid == other.valid && busType == other.busType
                && channelCount == other.channelCount && flags == other.flags;
        }
    };
    // What the last discovery read, so a bus-layout change announced after it
    // can be told apart from one that leaves the buses as they were.
    std::vector<ReadBus> discoveredInputs, discoveredOutputs;
    int32 discoveredEventInputs = 0;

    bool   created = false, active = false, processing = false;
    bool   keepsState = false;   // the component has given or been given one
    bool   controllerGaveState = false, controllerTookState = false;
    double sampleRate = 0.0;
    int    maxFrames = 0;
    int    latencySamples = 0;

    // Audio-thread process plumbing, sized in activate(). HostProcessData owns
    // the AudioBusBuffers arrays; per block we only re-point channel buffers.
    Vst::HostProcessData     processData;
    Vst::ProcessContext      processContext {};
    detail::BoundedParameterChanges inParams;
    detail::OutputParameterChanges  outParams;
    // The SDK's EventList defaults to 50 and addEvent() silently drops past
    // that. A block denser than this keeps its note-offs and drops other
    // events first (MidiFit.h).
    static constexpr int32 kMaxEventsPerBlock = 1024;
    Vst::EventList           inEvents  { kMaxEventsPerBlock },
                             outEvents { kMaxEventsPerBlock };
    std::vector<float>       silence;                 // per-channel silent input scratch
    std::vector<float>       sink;                    // per-channel output sink scratch
    std::vector<float*>      scratchPtrs;             // per-channel pointer scratch
    detail::MidiNoteTracker  midiNotes;
    std::uint16_t pendingMidiPanicChannels = 0;
    std::uint16_t pendingMidiParameterResetChannels = 0;

    // Parameters: snapshot at create(); UI->RT ring handed over in inParams each block.
    // A change leaves the ring once the plug-in has accepted the call it came with, so
    // one it refuses goes out again, ahead of newer ones.
    std::vector<ParamInfo> params;
    struct ParamChange
    {
        uint32_t id;
        double value;
        std::uint64_t number;   // delivery order
        std::uint64_t origin;   // a preset may have arrived well before we queued its values
    };
    hosting::SpscRing<ParamChange, detail::kEditorParameterRingSize> paramRing;

    // What the ring has no room for, because a bypassed, sleeping or offline insert
    // runs no blocks while its editor goes on sending: the newest value of each
    // parameter, in the order they were set.
    std::vector<ParamChange> waitingChanges;
    // Held to queue a change, and over params, because the editor of a bridged plug-in
    // may send its edits from a thread of its own. processBlock never takes it.
    std::mutex queueLock;
    std::atomic<std::uint64_t> changesQueued { 0 };   // orders edits and preset notifications
    std::map<uint32_t, ParamChange> newestChange;     // each parameter's

    // With the lock held.
    void queueChange (uint32_t id, double value, std::uint64_t preset = 0)
    {
        const auto number = ++changesQueued;
        const ParamChange change { id, value, number, preset != 0 ? preset : number };
        newestChange[id] = change;
        if (waitingChanges.empty() && paramRing.push (change)) return;
        const auto older = std::find_if (waitingChanges.begin(), waitingChanges.end(),
                                         [id] (const ParamChange& waiting) { return waiting.id == id; });
        if (older != waitingChanges.end()) waitingChanges.erase (older);
        waitingChanges.push_back (change);
        fillRing();
    }

    // With the lock held.
    void fillRing()
    {
        auto next = waitingChanges.begin();
        while (next != waitingChanges.end() && paramRing.push (*next)) ++next;
        waitingChanges.erase (waitingChanges.begin(), next);
    }

    std::thread::id controllerThread;   // create()'s
    // A block must leave the queued edits alone until the controller has
    // reconciled them with this preset, even if the insert just woke up.
    std::atomic<std::uint64_t> valuesNewBefore { 0 };
    std::atomic<std::uint64_t> reconciledPreset { 0 };
    bool checkAfterNotification = false;   // controller thread

    // An edit can move controls besides its own, and the controller tells no one. Those
    // would look like a preset's to hasPendingProgram(), so they are read again after one.
    std::atomic<bool> editedInEditor { false };
    bool editedByHost = false;   // controller thread

    // The controller's thread, without the lock. A preset still to be reconciled needs
    // the readings from before it.
    void noteMovedControls()
    {
        if (! controller || checkAfterNotification
            || valuesNewBefore.load (std::memory_order_acquire) != reconciledPreset.load (std::memory_order_relaxed))
            return;
        const bool inEditor = editedInEditor.exchange (false, std::memory_order_acquire);
        if (! std::exchange (editedByHost, false) && ! inEditor) return;
        for (std::size_t i = 0; i < declaredCount; ++i)
            if (declared[i].writable) noteShownValue (declared[i]);
    }

    // A preset picked in the editor goes straight to the processor, past the changes
    // still queued from before it, which would end up on top of it. The controller
    // shows the preset's values, so those follow. A change queued since is newer than
    // the preset, and the controller may not show it yet: DAF's leaves out a value of
    // the host's that a block is about to bring. What the processor reported before the
    // preset is older too. The controller's thread, without the lock.
    void queueCurrentValues (bool inNotification = false)
    {
        const auto preset = valuesNewBefore.load (std::memory_order_acquire);
        if (! controller) return;
        if (preset == reconciledPreset.load (std::memory_order_relaxed))
        {
            if (! inNotification && checkAfterNotification)
                dropReportsFromBefore (preset, false);
            return;
        }
        std::set<uint32_t> stillQueued;
        const auto note = [&stillQueued] (const ParamChange& change) { stillQueued.insert (change.id); };
        {
            const std::lock_guard<std::mutex> lock (queueLock);
            paramRing.peek (note);
            std::for_each (waitingChanges.begin(), waitingChanges.end(), note);
        }
        for (const auto id : stillQueued)
        {
            const double current = controller->getParamNormalized ((Vst::ParamID) id);
            const std::lock_guard<std::mutex> lock (queueLock);
            if (valuesNewBefore.load (std::memory_order_acquire) != preset) return;
            if (newestChange[id].origin < preset) queueChange (id, current, preset);
        }
        dropReportsFromBefore (preset, inNotification);
        // With a full ring these values can be a block behind the older
        // edits. The consumer must skip those even in that first block.
        reconciledPreset.store (preset, std::memory_order_release);
    }

    // A synth can announce a program change after reporting its values in a
    // block. Its controller relies on us to deliver those values. A preset
    // picked in the editor sends the same notification but moves the controls
    // itself, superseding the pending report.
    bool hasPendingProgram (std::uint64_t preset)
    {
        const auto pending = [preset] (const DeclaredParam& param)
        {
            return param.unheard.load (std::memory_order_acquire)
                && param.reportedAt.load (std::memory_order_relaxed) < preset;
        };
        if (std::none_of (declared.get(), declared.get() + declaredCount, [&] (const DeclaredParam& param)
            {
                return param.isProgram && pending (param)
                    && ! sameValue (param.current.load (std::memory_order_relaxed),
                                    controller->getParamNormalized ((Vst::ParamID) param.id));
            })) return false;

        bool editedControl = false, otherControlMoved = false;
        for (std::size_t i = 0; i < declaredCount; ++i)
        {
            const auto& param = declared[i];
            if (! param.writable) continue;
            const double now = controller->getParamNormalized ((Vst::ParamID) param.id);
            const auto edited = changeSince (param.id, param.shownSince);
            if (edited && sameValue (edited->value, now)) editedControl = true;
            else if (sameValue (param.shown, now)) continue;
            else if (pending (param)) return false;
            else otherControlMoved = true;
        }
        // An editor knob can move a linked control without a second edit.
        return ! otherControlMoved || editedControl;
    }

    void dropReportsFromBefore (std::uint64_t preset, bool inNotification)
    {
        const bool programUnheard = hasPendingProgram (preset);
        // A preset selector may update only after restartComponent returns.
        // Keep the earlier readings for an ambiguous program. Otherwise drop
        // stale reports now, then refresh the readings before the next block's
        // reports reach the editor.
        checkAfterNotification = inNotification;
        if (programUnheard && inNotification) return;
        for (std::size_t i = 0; i < declaredCount; ++i)
        {
            auto& param = declared[i];
            if (! param.writable) continue;
            const auto edited = changeSince (param.id, param.shownSince);
            const double before = param.shown;
            noteShownValue (param);
            // An edit it rounded back to where it was has not moved it either.
            const bool moved = ! sameValue (before, param.shown) && ! (edited && sameValue (edited->value, param.shown));
            double reported = param.reported.load (std::memory_order_relaxed);
            const bool unheard = param.unheard.exchange (false, std::memory_order_acquire);
            const bool superseded = (moved || (unheard && ! programUnheard))
                                 && param.reportedAt.load (std::memory_order_relaxed) < preset;
            // From here on the processor moving it back is a change. A block may be
            // reporting right now, and that one stands.
            if (superseded) param.reported.compare_exchange_strong (reported, param.shown, std::memory_order_relaxed);
            if (unheard && ! superseded)
            {
                param.unheard.store (true, std::memory_order_release);
                anyUnheard.store (true, std::memory_order_release);
            }
        }
    }

    // The newest change of a parameter, if it came after the one with that number.
    std::optional<ParamChange> changeSince (uint32_t id, std::uint64_t number)
    {
        const std::lock_guard<std::mutex> lock (queueLock);
        const auto newest = newestChange.find (id);
        if (newest == newestChange.end() || newest->second.number <= number) return std::nullopt;
        return newest->second;
    }

    // How many blocks, or zero-sample calls, take everything queued now.
    std::size_t blocksToDeliver()
    {
        const std::lock_guard<std::mutex> lock (queueLock);
        static constexpr auto perBlock = detail::kEditorParameterRingSize - 1;
        return (paramRing.empty() ? 0u : 1u) + (waitingChanges.size() + perBlock - 1) / perBlock;
    }

    // setupProcessing succeeded, so the component may be activated again.
    bool setupDone = false;

    static_assert (std::atomic<std::uint64_t>::is_always_lock_free,
                   "VST3 state revision must be lock-free");
    std::atomic<std::uint64_t> revision { 0 };
    void markStateChanged() noexcept { revision.fetch_add (1, std::memory_order_release); }

    // The parameters the controller declares, sorted by id. Rebuilt with no block in
    // flight (create, activate).
    static_assert (std::atomic<double>::is_always_lock_free,
                   "reported parameter values must be lock-free");
    struct DeclaredParam
    {
        uint32_t id = 0;
        bool writable = false;
        bool isProgram = false;
        // The value the processor last reported or the controller held, so process()
        // can tell a change of state apart from a meter or a repeated value.
        std::atomic<double> reported { 0.0 };
        // For passOnValues(): the value the processor last reported or had from a MIDI
        // controller, the newest queued change it had by then, and whether that is news.
        std::atomic<double> current { 0.0 };
        std::atomic<std::uint64_t> currentSince { 0 };
        std::atomic<bool> unheard { false };
        // The call's starting revision or a restart it announced itself.
        std::atomic<std::uint64_t> reportedAt { 0 };
        // Where the controller last had it as far as the host knows, but for the changes
        // queued since the one with that number. The controller's thread.
        double shown = 0.0;
        std::uint64_t shownSince = 0;
        bool movedByMidi = false;   // in the call being made; its thread
    };
    std::unique_ptr<DeclaredParam[]> declared;
    std::size_t declaredCount = 0;
    std::atomic<bool> anyUnheard { false };
    bool firstReports = false;   // the next to be passed on are the first since activate(); controller's thread
    std::uint64_t newestTaken = 0;   // number of the newest change the processor took; its thread
    std::uint64_t reportOrder = 0;   // the call being made, on its thread

    const ParamInfo* findParam (uint32_t id) const noexcept
    {
        for (const auto& p : params)
            if (p.id == id) return &p;
        return nullptr;
    }

    void rebuildDeclared()
    {
        struct Kind { bool writable = false, isProgram = false; };
        std::map<uint32_t, Kind> kinds;
        for (const auto& p : params)
        {
            auto& kind = kinds[p.id];
            kind.writable = kind.writable || ! p.isReadOnly;
            kind.isProgram = kind.isProgram || p.isProgram;
        }
        declared = std::make_unique<DeclaredParam[]> (kinds.size());
        declaredCount = 0;
        for (const auto& [id, kind] : kinds)
        {
            auto& param = declared[declaredCount++];
            param.id = id;
            param.writable = kind.writable;
            param.isProgram = kind.isProgram;
        }
        syncReportedValues();
    }

    // Message thread: a value the controller already holds is no change when
    // the processor reports it.
    void syncReportedValues()
    {
        if (! controller) return;
        for (size_t i = 0; i < declaredCount; ++i)
            if (declared[i].writable)
            {
                noteShownValue (declared[i]);
                declared[i].reported.store (declared[i].shown, std::memory_order_relaxed);
            }
    }

    // The editor may send a change while it is asked, so the number comes first.
    void noteShownValue (DeclaredParam& param)
    {
        param.shownSince = changesQueued.load (std::memory_order_relaxed);
        param.shown = controller->getParamNormalized ((Vst::ParamID) param.id);
    }

    DeclaredParam* findDeclared (uint32_t id) const noexcept
    {
        auto* const first = declared.get();
        auto* const last = first + declaredCount;
        auto* const it = std::lower_bound (first, last, id, [] (const DeclaredParam& p, uint32_t v)
                                           { return p.id < v; });
        return it != last && it->id == id ? it : nullptr;
    }

    // The flag goes last: who sees it sees the rest at least as new.
    void noteCurrentValue (DeclaredParam& param, double value) noexcept
    {
        param.current.store (value, std::memory_order_relaxed);
        param.currentSince.store (newestTaken, std::memory_order_release);
        param.reportedAt.store (reportOrder, std::memory_order_relaxed);
        param.unheard.store (true, std::memory_order_release);
        anyUnheard.store (true, std::memory_order_release);
    }

    // After a process() call that brought the oldest `hostWrites` changes of the ring, the
    // newest of them numbered `newestBrought`: one step for these, once the processor has
    // taken them, or for a writable parameter it reports at a new value.
    void finishCall (bool accepted, std::uint32_t hostWrites, std::uint64_t newestBrought) noexcept
    {
        bool changed = accepted && hostWrites != 0;
        if (accepted)
        {
            paramRing.discard (hostWrites);
            newestTaken = newestBrought;
        }
        for (int32 i = 0; i < inParams.getParameterCount(); ++i)
        {
            auto* const queue = inParams.getParameterData (i);
            auto* const param = findDeclared (queue->getParameterId());
            if (param == nullptr || ! std::exchange (param->movedByMidi, false) || ! accepted) continue;
            int32 offset = 0;
            double value = 0.0;
            if (queue->getPoint (queue->getPointCount() - 1, offset, value) == kResultTrue)
                noteCurrentValue (*param, value);
        }
        for (std::size_t i = 0; i < outParams.queueCount(); ++i)
        {
            if (outParams.pointCount (i) == 0) continue;
            auto* const param = findDeclared (outParams.parameterId (i));
            if (param == nullptr) continue;
            const double value = outParams.lastValue (i);
            if (param->writable && ! sameValue (param->reported.exchange (value, std::memory_order_relaxed), value))
                changed = true;
            noteCurrentValue (*param, value);
        }
        if (changed) markStateChanged();
    }

    // An open editor shows what the edit controller holds, and that hears from the host
    // alone what the processor reports or had from a MIDI controller. DAF's VST3s announce
    // a new latency that way: as a read-only parameter, whatever its value, which their
    // controller answers with a restart. A change queued since is newer than what the
    // processor had to say. kParamValuesChanged is no sign of that: a synth built with
    // JUCE that changes its program in a block reports the new values with it, and
    // announces them only afterwards. The controller's thread, without the lock.
    void passOnValues()
    {
        if (! controller || ! anyUnheard.exchange (false, std::memory_order_acquire)) return;
        const auto askedBefore = restartAsked.load (std::memory_order_relaxed);
        for (std::size_t i = 0; i < declaredCount; ++i)
        {
            auto& param = declared[i];
            if (! param.unheard.exchange (false, std::memory_order_acquire)) continue;
            const auto since = param.currentSince.load (std::memory_order_acquire);
            const double value = param.current.load (std::memory_order_relaxed);
            if (changeSince (param.id, since)) continue;
            controller->setParamNormalized ((Vst::ParamID) param.id, value);
            editedByHost = editedByHost || param.writable;
            // The editor of a bridged plug-in may have sent one during that call.
            if (const auto newer = changeSince (param.id, since))
                controller->setParamNormalized ((Vst::ParamID) param.id, newer->value);
            else if (param.writable)
                noteShownValue (param);
        }
        // DAF's last announced a latency before they were activated, so with their first
        // block they announce the one activate() has read. A restart for that would only
        // cut the sound, as playback starts.
        static constexpr int32_t latency = Vst::RestartFlags::kLatencyChanged;
        if (std::exchange (firstReports, false)
            && (restartAsked.load (std::memory_order_relaxed) & ~askedBefore & latency) != 0
            && (int) processor->getLatencySamples() == latencySamples)
            restartAsked.fetch_and (~latency, std::memory_order_relaxed);
    }

    std::function<bool (int, int)> resizeViewFn;

    // Last param id the plugin's editor touched (performEdit), for MIDI Learn.
    std::atomic<int64_t> lastTouchedParamId { -1 };

    // kLatencyChanged and kReloadComponent, as they arrived; the engine's drain timer
    // consumes them and cycles the instance (VST3 latency only re-reads across a setActive
    // cycle).
    std::atomic<int32_t> restartAsked { 0 };
    // Keep the audio path offline until the message thread has rebuilt every
    // bus array and its scratch storage for the component's new shape.
    std::atomic<bool> ioChanged { false };
    bool blockFailed = false;   // audio thread
    // kParamTitlesChanged arrived; the drain timer re-snapshots on the message
    // thread (misbehaving plugins fire restartComponent off-thread, and the
    // snapshot allocates).
    std::atomic<bool> paramInfoChanged { false };
    std::atomic<bool> ccMapChanged     { false };

    // MIDI CC -> parameter bridge (VST3 has no CC events: IMidiMapping assigns a
    // parameter per (channel, controller) and the host feeds value changes).
    // Cached on the message thread - getMidiControllerAssignment is a controller
    // call - and read lock-free by the audio thread per incoming CC.
    static constexpr uint32_t kNoCcParam = 0xFFFFFFFFu;
    std::array<std::atomic<uint32_t>, 16 * Vst::kCountCtrlNumber> ccParamId {};

    void rebuildMidiCcMap()
    {
        FUnknownPtr<Vst::IMidiMapping> mapping (controller);
        for (int16 ch = 0; ch < 16; ++ch)
            for (int16 ctrl = 0; ctrl < Vst::kCountCtrlNumber; ++ctrl)
            {
                Vst::ParamID id = 0;
                const bool mapped = mapping
                    && mapping->getMidiControllerAssignment (0, ch,
                           (Vst::CtrlNumber) ctrl, id) == kResultTrue;
                ccParamId[(size_t) (ch * Vst::kCountCtrlNumber + ctrl)]
                    .store (mapped ? (uint32_t) id : kNoCcParam,
                            std::memory_order_relaxed);
            }
    }

    void snapshotParams()
    {
        std::vector<ParamInfo> current;
        const int32 numParams = controller ? controller->getParameterCount() : 0;
        current.reserve ((size_t) std::max<int32> (0, numParams));
        for (int32 i = 0; i < numParams; ++i)
        {
            Vst::ParameterInfo pi {};
            if (controller->getParameterInfo (i, pi) != kResultOk)
                continue;
            ParamInfo p;
            p.id           = (uint32_t) pi.id;
            p.name         = VST3::StringConvert::convert (pi.title);
            p.defaultValue = pi.defaultNormalizedValue;
            p.stepCount    = (int) pi.stepCount;
            p.canAutomate  = (pi.flags & Vst::ParameterInfo::kCanAutomate) != 0;
            p.isReadOnly   = (pi.flags & Vst::ParameterInfo::kIsReadOnly)  != 0;
            p.isProgram    = (pi.flags & Vst::ParameterInfo::kIsProgramChange) != 0;
            current.push_back (std::move (p));
        }
        const std::lock_guard<std::mutex> lock (queueLock);
        params.swap (current);
    }

    std::vector<ReadBus> readAudioBuses (Vst::BusDirection direction) const
    {
        std::vector<ReadBus> buses ((size_t) std::max<int32> (
            0, component->getBusCount (Vst::kAudio, direction)));
        for (size_t i = 0; i < buses.size(); ++i)
        {
            Vst::BusInfo info {};
            auto& bus = buses[i];
            bus.valid = component->getBusInfo (Vst::kAudio, direction, (int32) i, info) == kResultOk;
            if (! bus.valid) continue;
            bus.busType = info.busType;
            bus.channelCount = info.channelCount;
            bus.flags = info.flags;
        }
        return buses;
    }

    bool busesAsDiscovered() const
    {
        return readAudioBuses (Vst::kInput) == discoveredInputs
            && readAudioBuses (Vst::kOutput) == discoveredOutputs
            && component->getBusCount (Vst::kEvent, Vst::kInput) == discoveredEventInputs;
    }

    bool discoverBuses (std::string& errorOut)
    {
        layout = {};
        mainInBus = mainOutBus = sidechainBus = -1;

        discoveredInputs  = readAudioBuses (Vst::kInput);
        discoveredOutputs = readAudioBuses (Vst::kOutput);
        const auto& inputs  = discoveredInputs;
        const auto& outputs = discoveredOutputs;
        const int numIn  = (int) inputs.size();
        const int numOut = (int) outputs.size();

        audioBuses = detail::AudioBusPlan (numIn, numOut);
        for (int i = 0; i < numIn; ++i)
        {
            const auto& bus = inputs[(size_t) i];
            if (! bus.valid) continue;
            bool hostConnected = false;
            if (bus.busType == Vst::kMain && mainInBus < 0)
            {
                mainInBus = i;
                hostConnected = true;
            }
            else if (bus.busType == Vst::kAux && sidechainBus < 0)
            {
                sidechainBus = i;
                hostConnected = true;
            }
            audioBuses.setBus (
                detail::AudioBusDirection::Input, i, (int) bus.channelCount,
                hostConnected || (bus.flags & Vst::BusInfo::kDefaultActive) != 0);
        }
        for (int i = 0; i < numOut; ++i)
        {
            const auto& bus = outputs[(size_t) i];
            if (! bus.valid) continue;
            const bool hostConnected = bus.busType == Vst::kMain && mainOutBus < 0;
            if (hostConnected) mainOutBus = i;
            audioBuses.setBus (
                detail::AudioBusDirection::Output, i, (int) bus.channelCount,
                hostConnected || (bus.flags & Vst::BusInfo::kDefaultActive) != 0);
        }

        if (mainOutBus < 0)
        {
            errorOut = "plugin has no main audio output bus";
            return false;
        }

        detail::applyAudioBusPlan (
            audioBuses,
            [this] (detail::AudioBusDirection direction, int bus, bool shouldActivate)
            {
                return component->activateBus (
                    Vst::kAudio,
                    direction == detail::AudioBusDirection::Input
                        ? Vst::kInput : Vst::kOutput,
                    bus, shouldActivate) == kResultOk;
            });

        for (int i = 0; i < numIn; ++i)
        {
            if (! inputs[(size_t) i].valid) continue;
            hosting::BusInfo bus;
            bus.kind = hosting::BusInfo::Kind::Audio;
            bus.dir = hosting::BusInfo::Direction::Input;
            bus.role = hosting::BusInfo::Role::Aux;
            if (i == mainInBus)
            {
                bus.role = hosting::BusInfo::Role::Main;
                layout.mainInIndex = (int) layout.inputs.size();
            }
            else if (i == sidechainBus)
            {
                bus.role = hosting::BusInfo::Role::Sidechain;
                layout.sidechainInIndex = (int) layout.inputs.size();
            }
            bus.channelCount = audioBuses.channelCount (detail::AudioBusDirection::Input, i);
            bus.active = audioBuses.isActive (detail::AudioBusDirection::Input, i);
            layout.inputs.push_back (bus);
        }
        for (int i = 0; i < numOut; ++i)
        {
            if (! outputs[(size_t) i].valid) continue;
            hosting::BusInfo bus;
            bus.kind = hosting::BusInfo::Kind::Audio;
            bus.dir = hosting::BusInfo::Direction::Output;
            bus.role = i == mainOutBus
                         ? hosting::BusInfo::Role::Main : hosting::BusInfo::Role::Aux;
            if (i == mainOutBus)
                layout.mainOutIndex = (int) layout.outputs.size();
            bus.channelCount = audioBuses.channelCount (detail::AudioBusDirection::Output, i);
            bus.active = audioBuses.isActive (detail::AudioBusDirection::Output, i);
            layout.outputs.push_back (bus);
        }

        discoveredEventInputs = component->getBusCount (Vst::kEvent, Vst::kInput);
        hasEventIn = discoveredEventInputs > 0;
        if (hasEventIn)
        {
            hosting::BusInfo eventBus;
            eventBus.kind = hosting::BusInfo::Kind::Event;
            eventBus.dir = hosting::BusInfo::Direction::Input;
            eventBus.carriesMidi = true;
            eventBus.active = true;
            eventBus.name = "Events";
            layout.eventInIndex = (int) layout.inputs.size();
            layout.inputs.push_back (eventBus);
            component->activateBus (Vst::kEvent, Vst::kInput, 0, true);
        }
        layout.isInstrument = mainInBus < 0 && hasEventIn && mainOutBus >= 0;
        return true;
    }

    // Vst3HostContext::Callbacks (message thread)
    bool onPerformEdit (uint32_t paramId, double normalised) override
    {
        if (inAudioBlock)
        {
            // Queueing takes a lock. The processor made this move itself, so only the
            // save has to hear of it.
            const auto* own = findDeclared (paramId);
            if (own == nullptr || own->writable) markStateChanged();
            return false;
        }
        // The controller already holds the new value (the edit came from its own
        // editor); the processor hears it through the ring -> IParameterChanges.
        // An id the snapshot lacks may be one announced since; it still counts.
        const std::lock_guard<std::mutex> lock (queueLock);
        const auto* param = findParam (paramId);
        if (param != nullptr && param->isReadOnly) return true;
        queueChange (paramId, normalised);
        editedInEditor.store (true, std::memory_order_release);
        lastTouchedParamId.store ((int64_t) paramId, std::memory_order_relaxed);
        markStateChanged();
        return true;
    }
    void onSetDirty() override { markStateChanged(); }
    bool onResizeView (int w, int h) override
    {
        return resizeViewFn != nullptr && resizeViewFn (w, h);
    }
    void onRestartComponent (int32_t flags) override
    {
        // Flags for the engine's message-thread drain timer, which does all work
        // that can allocate or call back into the component.
        if ((flags & Vst::RestartFlags::kParamTitlesChanged) != 0)
            paramInfoChanged.store (true, std::memory_order_relaxed);
        if ((flags & Vst::RestartFlags::kMidiCCAssignmentChanged) != 0)
            ccMapChanged.store (true, std::memory_order_relaxed);
        restartAsked.fetch_or (flags & (Vst::RestartFlags::kLatencyChanged | Vst::RestartFlags::kReloadComponent),
                               std::memory_order_relaxed);
        if ((flags & Vst::RestartFlags::kIoChanged) != 0)
            ioChanged.store (true, std::memory_order_release);
        // A program or preset load, or a MIDI-learned assignment.
        if ((flags & (Vst::RestartFlags::kParamValuesChanged
                      | Vst::RestartFlags::kMidiCCAssignmentChanged)) != 0)
            markStateChanged();
        if ((flags & Vst::RestartFlags::kParamValuesChanged) != 0)
        {
            // Two threads can announce values at once, and the later number has to stand.
            const auto preset = ++changesQueued;
            // A correction returned by this process call belongs to the values it
            // just announced. A preset on another thread still supersedes the call,
            // one from before the announcement too.
            if ((inFlush == this || inAudioBlock == this)
                && valuesNewBefore.load (std::memory_order_acquire) <= reportOrder)
                reportOrder = preset;
            auto latest = valuesNewBefore.load (std::memory_order_relaxed);
            while (latest < preset
                   && ! valuesNewBefore.compare_exchange_weak (latest, preset, std::memory_order_release,
                                                               std::memory_order_relaxed)) {}
            // Inside a flush the changes still in the ring are the ones the plug-in is
            // taking right now, so they wait until it has.
            if (! inAudioBlock && ! inFlush && std::this_thread::get_id() == controllerThread) queueCurrentValues (true);
        }
    }

    void destroy()
    {
        if (processor && processing) processor->setProcessing (false);
        if (component && active)     component->setActive (false);
        processing = false;
        active = false;

        if (editorView != nullptr)
        {
            editorView->setFrame (nullptr);
            editorView = nullptr;
        }
        if (controller)
            controller->setComponentHandler (nullptr);

        // No-arg disconnect(), same as the SDK's PlugProvider teardown: it
        // disconnects the destination AND clears srcConnection. The
        // IConnectionPoint overload treats nullptr as kInvalidArgument and
        // leaves the peers wired - ComponentBase stores its peer without an
        // addRef, so the terminate() calls below would then reach into the
        // already-released proxies.
        if (componentCP)  componentCP->disconnect();
        if (controllerCP) controllerCP->disconnect();
        componentCP  = nullptr;
        controllerCP = nullptr;

        host.setCallbacks (nullptr);
        params.clear();
        newestChange.clear();
        declared.reset();
        declaredCount = 0;
        setupDone = false;
        audioBuses = {};
        midiNotes.reset();
        pendingMidiPanicChannels = 0;
        pendingMidiParameterResetChannels = 0;
        ioChanged.store (false, std::memory_order_relaxed);
        resizeViewFn = nullptr;
        if (controller && ! controllerIsComponent)
            controller->terminate();
        controller = nullptr;
        controllerIsComponent = false;   // create() only ever sets it true
        processor = nullptr;
        if (component)
            component->terminate();
        component = nullptr;
        created = keepsState = controllerGaveState = controllerTookState = false;
        valuesNewBefore.store (0, std::memory_order_relaxed);
        reconciledPreset.store (0, std::memory_order_relaxed);
        checkAfterNotification = false;
        editedInEditor.store (false, std::memory_order_relaxed);
        editedByHost = false;
        processData.unprepare();
    }
};

Vst3Instance::Vst3Instance() : impl (std::make_unique<Impl>()) {}
Vst3Instance::~Vst3Instance() { impl->destroy(); }

const hosting::PortLayout& Vst3Instance::portLayout() const noexcept { return impl->layout; }
bool Vst3Instance::isActive() const noexcept { return impl->active; }
bool Vst3Instance::lastBlockFailed() const noexcept { return impl->blockFailed; }
int  Vst3Instance::getLatencySamples() const noexcept { return impl->latencySamples; }
Vst3HostContext&       Vst3Instance::getHost()       noexcept { return impl->host; }
const Vst3HostContext& Vst3Instance::getHost() const noexcept { return impl->host; }
void* Vst3Instance::editController() const noexcept { return impl->controller.get(); }

int Vst3Instance::paramCount() const noexcept { return (int) impl->params.size(); }

std::vector<std::optional<std::uint32_t>> Vst3Instance::legacyParameterOrder() const
{
    if (! impl->controller) return {};
    FUnknownPtr<Vst::IUnitInfo> unitInfo (impl->component);
    if (! unitInfo) unitInfo = FUnknownPtr<Vst::IUnitInfo> (impl->controller);

    struct Unit
    {
        Vst::UnitID parent;
        int32 firstParameter = -1;
    };
    std::map<Vst::UnitID, Unit> units;
    if (unitInfo)
    {
        const auto numUnits = unitInfo->getUnitCount();
        for (int32 i = 1; i < numUnits; ++i)
        {
            Vst::UnitInfo info {};
            if (unitInfo->getUnitInfo (i, info) != kResultOk || info.id == Vst::kRootUnitId
                || ! units.emplace (info.id, Unit { info.parentUnitId }).second)
                return {};
        }
    }

    struct Parameter
    {
        std::vector<int32> order;
        std::optional<std::uint32_t> writableId;
    };
    std::vector<Parameter> parameters;
    std::set<Vst::ParamID> ids;
    const auto count = impl->controller->getParameterCount();
    for (int32 i = 0; i < count; ++i)
    {
        Vst::ParameterInfo info {};
        if (impl->controller->getParameterInfo (i, info) != kResultOk || ! ids.insert (info.id).second)
            return {};

        // A unit entered the old tree at the first parameter in its subtree.
        // Sorting by those insertion positions reproduces depth-first order,
        // including parameters interleaved with child groups in one unit.
        Parameter parameter;
        parameter.order.push_back (i);
        auto unit = units.find (info.unitId);
        while (unit != units.end())
        {
            if (parameter.order.size() > units.size()) return {};
            if (unit->second.firstParameter < 0) unit->second.firstParameter = i;
            parameter.order.push_back (unit->second.firstParameter);
            unit = units.find (unit->second.parent);
        }
        std::reverse (parameter.order.begin(), parameter.order.end());
        if (info.id <= Vst::kMaxParamId && (info.flags & Vst::ParameterInfo::kIsReadOnly) == 0)
            parameter.writableId = info.id;
        parameters.push_back (std::move (parameter));
    }

    std::sort (parameters.begin(), parameters.end(), [] (const Parameter& a, const Parameter& b)
    {
        return a.order < b.order;
    });
    std::vector<std::optional<std::uint32_t>> order;
    order.reserve (parameters.size());
    for (const auto& parameter : parameters) order.push_back (parameter.writableId);
    return order;
}

const Vst3Instance::ParamInfo* Vst3Instance::paramInfo (int index) const noexcept
{
    return (index >= 0 && index < (int) impl->params.size())
             ? &impl->params[(size_t) index] : nullptr;
}

bool Vst3Instance::getParamValue (uint32_t id, double& out) const
{
    if (! impl->controller) return false;
    for (const auto& p : impl->params)
        if (p.id == id)
        {
            out = impl->controller->getParamNormalized ((Vst::ParamID) id);
            return true;
        }
    return false;
}

bool Vst3Instance::paramValueToText (uint32_t id, double value, std::string& out) const
{
    if (! impl->controller) return false;
    Vst::String128 text {};
    if (impl->controller->getParamStringByValue ((Vst::ParamID) id, value, text) != kResultOk)
        return false;
    out = VST3::StringConvert::convert (text);
    return true;
}

void Vst3Instance::setParamValue (uint32_t id, double value) noexcept
{
    const auto* param = impl->findParam (id);
    if (param != nullptr && param->isReadOnly) return;
    // The last lines here forget the editor's edit of this control, so what it moved is read first.
    if (impl->editedInEditor.load (std::memory_order_acquire)) impl->noteMovedControls();
    // Controller first so an open editor tracks the move; processor hears it
    // through the ring -> IParameterChanges on the next block.
    if (impl->controller)
        impl->controller->setParamNormalized ((Vst::ParamID) id, value);
    {
        const std::lock_guard<std::mutex> lock (impl->queueLock);
        impl->queueChange (id, value);
    }
    impl->editedByHost = true;
    impl->markStateChanged();
    // One with steps holds the nearest. One that has yet to take the value will hold it as sent.
    if (auto* const own = impl->findDeclared (id); own != nullptr && impl->controller)
        if (! sameValue (own->shown, impl->controller->getParamNormalized ((Vst::ParamID) id)))
            impl->noteShownValue (*own);
}

void Vst3Instance::moveWaitingChanges()
{
    impl->queueCurrentValues();
    impl->noteMovedControls();
    impl->passOnValues();
    const std::lock_guard<std::mutex> lock (impl->queueLock);
    impl->fillRing();
}

std::uint64_t Vst3Instance::stateRevision() const noexcept
{
    return impl->revision.load (std::memory_order_acquire);
}

bool Vst3Instance::flushPendingWrites()
{
    auto& d = *impl;
    moveWaitingChanges();
    if (! d.created || d.blocksToDeliver() == 0) return true;
    // The SDK allows a parameter flush only between setActive (true) and
    // setActive (false), and setActive (true) only after setupProcessing. The
    // processing bracket matches the SDK validator's flush test.
    const bool temporarilyActive = ! d.active;
    if (temporarilyActive)
    {
        if (! d.setupDone || d.component->setActive (true) != kResultOk)
            return false;
        d.processor->setProcessing (true);
    }

    const auto deliver = [this, &d]
    {
        moveWaitingChanges();
        d.inParams.beginBlock (0);
        auto newestBrought = d.newestTaken;
        const auto preset = d.reconciledPreset.load (std::memory_order_acquire);
        if (preset != d.valuesNewBefore.load (std::memory_order_acquire)) return false;
        const auto queued = d.paramRing.peek ([&d, &newestBrought, preset] (const Impl::ParamChange& pc)
        {
            if (pc.origin >= preset)
                d.inParams.append (pc.id, 0, pc.value, pc.number, detail::ParameterPointPriority::Chase);
            newestBrought = pc.number;
        });
        d.inParams.finalize();
        d.outParams.beginBlock();
        d.inEvents.clear();
        d.outEvents.clear();

        // No audio buses: the SDK's flush form, valid even while a bus change is pending.
        Vst::ProcessData data;
        data.processMode = Vst::kRealtime;
        data.symbolicSampleSize = Vst::kSample32;
        data.inputParameterChanges = &d.inParams;
        data.outputParameterChanges = &d.outParams;
        data.inputEvents = &d.inEvents;
        data.outputEvents = &d.outEvents;
        auto* const wasInFlush = std::exchange (inFlush, &d);
        d.reportOrder = d.changesQueued.load (std::memory_order_acquire);
        const bool accepted = d.processor->process (data) == kResultOk;
        inFlush = wasInFlush;
        d.finishCall (accepted, queued, newestBrought);
        return accepted;
    };

    // An editor may answer what a call reports with a change of its own, and the state
    // read after this has to have that one too. One that answers every call is given up
    // on, and has changes left that the state will not have.
    static constexpr int kMaxRounds = 16;
    bool taken = true;
    for (int round = 0; taken && round < kMaxRounds; ++round)
    {
        auto calls = d.blocksToDeliver();
        if (calls == 0) break;
        for (; taken && calls > 0; --calls) taken = deliver();
        moveWaitingChanges();
    }

    if (temporarilyActive)
    {
        d.processor->setProcessing (false);
        d.component->setActive (false);
    }
    return taken && d.blocksToDeliver() == 0;
}

void Vst3Instance::setResizeViewHandler (std::function<bool (int, int)> fn)
{
    impl->resizeViewFn = std::move (fn);
}

void Vst3Instance::setActiveEditorView (void* view) noexcept
{
    impl->editorView = static_cast<IPlugView*> (view);
}

bool Vst3Instance::consumeLatencyChanged() noexcept
{
    return impl->restartAsked.exchange (0, std::memory_order_relaxed) != 0;
}

bool Vst3Instance::ioChangePending() const noexcept
{
    return impl->ioChanged.load (std::memory_order_acquire);
}

bool Vst3Instance::consumeIoChanged() noexcept
{
    return impl->ioChanged.exchange (false, std::memory_order_acq_rel);
}

void Vst3Instance::refreshParamInfoIfChanged()
{
    if (impl->paramInfoChanged.exchange (false, std::memory_order_relaxed))
        impl->snapshotParams();
    if (impl->ccMapChanged.exchange (false, std::memory_order_relaxed))
        impl->rebuildMidiCcMap();
}

int Vst3Instance::midiCcMappingCount() const noexcept
{
    int n = 0;
    for (const auto& id : impl->ccParamId)
        if (id.load (std::memory_order_relaxed) != Impl::kNoCcParam)
            ++n;
    return n;
}

int Vst3Instance::lastTouchedParamIndex() const noexcept
{
    const auto id = impl->lastTouchedParamId.load (std::memory_order_relaxed);
    if (id < 0) return -1;
    for (size_t i = 0; i < impl->params.size(); ++i)
        if ((int64_t) impl->params[i].id == id) return (int) i;
    return -1;
}

bool Vst3Instance::create (const Vst3Bundle& bundle, const std::string& classId, std::string& errorOut)
{
    impl->destroy();

    auto* module = static_cast<VST3::Hosting::Module*> (bundle.module());
    if (module == nullptr) { errorOut = "bundle not loaded"; return false; }

    const auto uid = VST3::UID::fromString (classId);
    if (! uid) { errorOut = "malformed class id: " + classId; return false; }

    auto* hostApp = static_cast<Vst::IHostApplication*> (impl->host.hostApplication());

    const auto factory = module->getFactory();
    impl->component = factory.createInstance<Vst::IComponent> (*uid);
    if (! impl->component) { errorOut = "createInstance(IComponent) failed"; return false; }
    if (impl->component->initialize (hostApp) != kResultOk)
    { errorOut = "component initialize() failed"; impl->component = nullptr; return false; }
    impl->created = true;   // terminate() is owed from here on
    impl->controllerThread = std::this_thread::get_id();

    impl->processor = FUnknownPtr<Vst::IAudioProcessor> (impl->component);
    if (! impl->processor)
    { errorOut = "plugin has no IAudioProcessor"; impl->destroy(); return false; }
    if (impl->processor->canProcessSampleSize (Vst::kSample32) != kResultTrue)
    { errorOut = "plugin cannot process 32-bit float"; impl->destroy(); return false; }

    // Controller: separate class (created + connected) or the component itself.
    TUID controllerCid {};
    if (impl->component->getControllerClassId (controllerCid) == kResultTrue)
    {
        impl->controller = factory.createInstance<Vst::IEditController> (VST3::UID (controllerCid));
        if (impl->controller && impl->controller->initialize (hostApp) != kResultOk)
            impl->controller = nullptr;
    }
    if (! impl->controller)
    {
        impl->controller = FUnknownPtr<Vst::IEditController> (impl->component);
        impl->controllerIsComponent = impl->controller != nullptr;
    }
    if (impl->controller)
    {
        impl->controller->setComponentHandler (
            static_cast<Vst::IComponentHandler*> (impl->host.componentHandler()));

        // Wire the private component<->controller message path, then hand the
        // controller the component's initial state so both sides agree.
        FUnknownPtr<Vst::IConnectionPoint> compICP (impl->component);
        FUnknownPtr<Vst::IConnectionPoint> ctrlICP (impl->controller);
        if (compICP && ctrlICP && ! impl->controllerIsComponent)
        {
            impl->componentCP  = owned (new Vst::ConnectionProxy (compICP));
            impl->controllerCP = owned (new Vst::ConnectionProxy (ctrlICP));
            impl->componentCP->connect (ctrlICP);
            impl->controllerCP->connect (compICP);
        }
    }
    MemoryStream initial;
    const bool gaveState = impl->component->getState (&initial) == kResultOk;
    impl->keepsState = gaveState && initial.getSize() > 0;
    if (impl->controller)
    {
        if (gaveState)
        {
            initial.seek (0, IBStream::kIBSeekSet, nullptr);
            impl->controller->setComponentState (&initial);
        }
        impl->snapshotParams();
        impl->rebuildMidiCcMap();
    }
    impl->rebuildDeclared();
    impl->host.setCallbacks (impl.get());

    if (! impl->discoverBuses (errorOut))
    {
        impl->destroy();
        return false;
    }
    return true;
}

bool Vst3Instance::activate (double sampleRate, int maxBlockFrames, std::string& errorOut)
{
    if (! impl->created) { errorOut = "not created"; return false; }
    if (impl->active) return true;

    impl->sampleRate = sampleRate;
    impl->maxFrames  = std::max (1, maxBlockFrames);

    Vst::ProcessSetup setup {};
    setup.processMode        = Vst::kRealtime;
    setup.symbolicSampleSize = Vst::kSample32;
    setup.maxSamplesPerBlock = impl->maxFrames;
    setup.sampleRate         = sampleRate;
    impl->setupDone = false;
    if (impl->processor->setupProcessing (setup) != kResultOk)
    { errorOut = "setupProcessing() failed"; return false; }
    impl->setupDone = true;
    // Sized for every declared parameter, plus a margin for ids the controller
    // announces later.
    impl->outParams.prepare (impl->params.size() + 16);
    impl->rebuildDeclared();

    // HostProcessData builds the AudioBusBuffers arrays from the component's bus
    // config. bufferSamples MUST be 0: a non-zero count makes it allocate and OWN
    // the channel buffers, and setChannelBuffers then silently refuses to point
    // at ours - the plugin would process the SDK's private (silent) scratch.
    if (! impl->processData.prepare (*impl->component, 0, Vst::kSample32))
    { errorOut = "process-data prepare failed"; return false; }
    if (! detail::matchesAudioBusShape (
            impl->audioBuses,
            (int) impl->processData.numInputs, (int) impl->processData.numOutputs,
            [this] (int bus) { return (int) impl->processData.inputs[bus].numChannels; },
            [this] (int bus) { return (int) impl->processData.outputs[bus].numChannels; }))
    {
        impl->processData.unprepare();
        errorOut = "process-data bus shape changed after discovery";
        return false;
    }
    detail::applyAudioBufferPlan (
        impl->audioBuses,
        [this] (detail::AudioBusDirection direction, int bus, int channels)
        {
            auto* buffers = direction == detail::AudioBusDirection::Input
                              ? impl->processData.inputs : impl->processData.outputs;
            buffers[bus].numChannels = channels;
        });
    impl->processData.inputParameterChanges  = &impl->inParams;
    impl->processData.outputParameterChanges = &impl->outParams;
    impl->processData.inputEvents  = &impl->inEvents;
    impl->processData.outputEvents = &impl->outEvents;
    impl->processData.processContext = nullptr;

    // Give every channel independent scratch. VST3 buffers are writable and
    // may be processed in place, so aliasing unused buses lets one bus corrupt
    // another. Pointer scratch is sized to the widest bus.
    const auto scratch = detail::planScratch (impl->audioBuses);
    impl->silence.assign (scratch.inputChannels * (size_t) impl->maxFrames, 0.0f);
    impl->sink.assign (scratch.outputChannels * (size_t) impl->maxFrames, 0.0f);
    impl->scratchPtrs.assign ((size_t) scratch.widestBus, nullptr);

    if (impl->component->setActive (true) != kResultOk)
    { errorOut = "setActive(true) failed"; return false; }

    impl->latencySamples = (int) impl->processor->getLatencySamples();
    impl->firstReports = true;
    // The same instance can retain voices while inactive; its release ledger survives too.

    impl->processor->setProcessing (true);
    impl->processing = true;
    impl->active = true;

    // A pending bus-layout change stands only if the component now reports
    // buses other than the ones the process arrays were just built from. One
    // announced from setActive or setProcessing comes after that read; if it
    // changed nothing, keeping it would hold processBlock silent for a restart
    // that would read the same buses again. Taken, then put back, so one a
    // plug-in thread raises meanwhile is kept; the flag may read clear for that
    // moment because no block runs here (unpublished, or under the engine fence).
    if (impl->ioChanged.exchange (false, std::memory_order_acq_rel) && ! impl->busesAsDiscovered())
        impl->ioChanged.store (true, std::memory_order_release);
    return true;
}

void Vst3Instance::deactivate()
{
    if (! impl->created) return;
    if (impl->processing) { impl->processor->setProcessing (false); impl->processing = false; }
    if (impl->active)     { impl->component->setActive (false);     impl->active = false; }
}

bool Vst3Instance::reactivate (double sampleRate, int maxBlockFrames, std::string& errorOut)
{
    if (! impl->created) { errorOut = "not created"; return false; }

    // The blocks of a render outrun the timer that refills the ring, so changes the
    // first block has no room for go in now, before the restart reads the latency
    // they lead to.
    moveWaitingChanges();
    if (impl->blocksToDeliver() > 1 && ! flushPendingWrites())
    {
        // Some processors refuse zero-sample calls. With the audio thread
        // fenced, discard intermediate moves. Distinct controls beyond the
        // first block still need the timer to pass their values on.
        const std::lock_guard<std::mutex> lock (impl->queueLock);
        std::vector<Impl::ParamChange> pending;
        pending.reserve (detail::kEditorParameterRingSize);
        impl->paramRing.peek ([&] (const Impl::ParamChange& change)
        {
            const auto it = impl->newestChange.find (change.id);
            if (it != impl->newestChange.end() && it->second.number == change.number)
                pending.push_back (change);
        });
        impl->paramRing.clear();
        for (const auto& change : pending) impl->paramRing.push (change);
        impl->fillRing();
    }

    // VST3 renegotiates rate/block through setupProcessing on the SAME instance,
    // so state and any open editor survive without a re-instantiate.
    deactivate();
    if (! impl->discoverBuses (errorOut))
        return false;
    return activate (sampleRate, maxBlockFrames, errorOut);
}

void Vst3Instance::processBlock (const hosting::PortBuffers& io) noexcept
{
    const int numFrames = io.numFrames;

    auto clearOutputs = [&]
    {
        if (io.mainOut == nullptr || numFrames <= 0) return;
        for (int c = 0; c < io.mainOutChannels; ++c)
            if (io.mainOut[c] != nullptr)
                std::memset (io.mainOut[c], 0, sizeof (float) * (size_t) numFrames);
    };

    impl->blockFailed = true;
    if (! impl->active || ! impl->processing
        || impl->ioChanged.load (std::memory_order_acquire)
        || numFrames <= 0 || numFrames > impl->maxFrames
        || io.mainOut == nullptr || io.mainOutChannels <= 0)
    {
        clearOutputs();
        return;
    }

    // Connect every planned input bus. The mixer-facing main and sidechain buses
    // receive caller data; all other active buses receive valid silence.
    size_t inputScratchChannel = 0;
    for (int bus = 0;
         bus < impl->audioBuses.busCount (detail::AudioBusDirection::Input); ++bus)
    {
        const int busCh = impl->audioBuses.processChannelCount (
            detail::AudioBusDirection::Input, bus);
        for (int c = 0; c < busCh; ++c)
        {
            float* channel = impl->silence.data()
                           + detail::scratchChannelOffset (inputScratchChannel,
                                                           impl->maxFrames);
            if (bus == impl->mainInBus
                && io.mainIn != nullptr && c < io.mainInChannels && io.mainIn[c] != nullptr)
                channel = io.mainIn[c];
            else if (bus == impl->sidechainBus
                     && io.sidechainIn != nullptr && c < io.sidechainInChannels
                     && io.sidechainIn[c] != nullptr)
                channel = io.sidechainIn[c];
            else
                std::fill (channel, channel + numFrames, 0.0f);
            impl->scratchPtrs[(size_t) c] = channel;
            ++inputScratchChannel;
        }
        impl->processData.setChannelBuffers (Vst::kInput, bus,
                                             impl->scratchPtrs.data(), busCh);
    }

    // Likewise, connect every output. Only the selected main bus reaches the
    // mixer; auxiliary outputs are safely discarded into independent sinks.
    size_t outputScratchChannel = 0;
    for (int bus = 0;
         bus < impl->audioBuses.busCount (detail::AudioBusDirection::Output); ++bus)
    {
        const int busCh = impl->audioBuses.processChannelCount (
            detail::AudioBusDirection::Output, bus);
        for (int c = 0; c < busCh; ++c)
        {
            impl->scratchPtrs[(size_t) c] =
                (bus == impl->mainOutBus
                 && c < io.mainOutChannels && io.mainOut[c] != nullptr)
                    ? io.mainOut[c]
                    : impl->sink.data()
                        + detail::scratchChannelOffset (outputScratchChannel,
                                                        impl->maxFrames);
            ++outputScratchChannel;
        }
        impl->processData.setChannelBuffers (Vst::kOutput, bus,
                                             impl->scratchPtrs.data(), busCh);
    }

    impl->processData.numSamples = numFrames;
    impl->inEvents.clear();
    impl->outEvents.clear();
    impl->inParams.beginBlock (numFrames);
    impl->outParams.beginBlock();

    bool recoveringMidi = impl->pendingMidiPanicChannels != 0 || impl->pendingMidiParameterResetChannels != 0;
    if (impl->hasEventIn)
        for (int16 channel = 0; channel < 16; ++channel)
        {
            const auto mask = (std::uint16_t) (1u << channel);
            if ((impl->pendingMidiPanicChannels & mask) == 0) continue;
            const bool complete = impl->midiNotes.releaseChannel (channel, [&] (int key) noexcept
            {
                Vst::Event event {};
                event.busIndex = 0;
                event.sampleOffset = 0;
                event.flags = Vst::Event::kIsLive;
                event.type = Vst::Event::kNoteOffEvent;
                event.noteOff = { channel, (int16_t) key, 0.0f, -1, 0.0f };
                return impl->inEvents.addEvent (event) == kResultTrue;
            });
            if (! complete) break;
            impl->pendingMidiPanicChannels &= (std::uint16_t) ~mask;
        }

    using Priority = detail::ParameterPointPriority;
    std::uint64_t parameterOrder = 0;
    const auto queueCcParam = [&] (int16 channel, int16 ctrl, double normalized, int32 offset, Priority priority) noexcept
    {
        if (ctrl < 0 || ctrl >= Vst::kCountCtrlNumber) return false;
        const auto id = impl->ccParamId[(size_t) (channel * Vst::kCountCtrlNumber + ctrl)].load (std::memory_order_relaxed);
        if (id == Impl::kNoCcParam) return false;
        const bool accepted = impl->inParams.append (id, offset, normalized, parameterOrder++, priority);
        if (accepted)
            if (auto* const param = impl->findDeclared (id)) param->movedByMidi = true;
        if (! accepted && priority == Priority::Reset)
        {
            impl->pendingMidiParameterResetChannels |= (std::uint16_t) (1u << channel);
            recoveringMidi = true;
        }
        return accepted;
    };
    const auto ccPriority = [] (int ctrl, int value, int offset) noexcept
    {
        if (ctrl == Vst::kCtrlAllSoundsOff || ctrl == Vst::kCtrlAllNotesOff
            || (value == 0 && (ctrl == 64 || ctrl == 121))) return Priority::Reset;
        return offset == 0 ? Priority::Chase : Priority::Modulation;
    };
    const auto parameterResets = std::exchange (impl->pendingMidiParameterResetChannels, (std::uint16_t) 0);
    if (parameterResets != 0)
        midi::forEachTransportStopResetMessage ([&] (const std::uint8_t* data, int bytes) noexcept
        {
            const auto channel = (int16) (data[0] & 0x0F);
            if ((parameterResets & (1u << channel)) == 0) return true;
            if ((data[0] & 0xF0) == 0xB0)
                queueCcParam (channel, data[1], data[2] / 127.0, 0, Priority::Reset);
            else if ((data[0] & 0xF0) == 0xE0)
                queueCcParam (channel, Vst::kPitchBend, 8192.0 / 16383.0, 0, Priority::Reset);
            else if (bytes == 2)
                queueCcParam (channel, Vst::kAfterTouch, 0.0, 0, Priority::Reset);
            return true;
        });
    auto newestBrought = impl->newestTaken;
    const auto preset = impl->reconciledPreset.load (std::memory_order_acquire);
    const auto hostWrites = impl->valuesNewBefore.load (std::memory_order_acquire) != preset ? 0u
                          : impl->paramRing.peek ([&] (const Impl::ParamChange& pc)
    {
        if (pc.origin >= preset)
            impl->inParams.append (pc.id, 0, pc.value, parameterOrder++, Priority::Chase);
        newestBrought = pc.number;
    });

    // Notes, key pressure, program changes and SysEx -> the event bus; CCs / pitch bend /
    // channel pressure -> the IMidiMapping-assigned parameters (VST3 has no CC events by
    // design).
    if (io.midiIn != nullptr)
    {
        const auto isPanic = [] (const uint8_t* d) noexcept
        {
            return (d[0] & 0xF0u) == 0xB0
                && (d[1] == Vst::kCtrlAllSoundsOff || d[1] == Vst::kCtrlAllNotesOff);
        };

        // Controllers, bend and pressure become parameter points, which take
        // nothing from the event list.
        bool anyPanic = false;
        for (const auto meta : *io.midiIn)
        {
            const auto* d = meta.data;
            if (meta.numBytes < 2) continue;
            const auto status  = (uint8_t) (d[0] & 0xF0u);
            const auto channel = (int16_t) (d[0] & 0x0Fu);
            if (status == 0xB0 && meta.numBytes >= 3 && d[1] < 128)
            {
                queueCcParam (channel, (int16_t) d[1], (double) d[2] / 127.0,
                              meta.samplePosition, ccPriority (d[1], d[2], meta.samplePosition));
                anyPanic = anyPanic || isPanic (d);
            }
            else if (status == 0xE0 && meta.numBytes >= 3)
            {
                const int bend14 = (int) d[1] | ((int) d[2] << 7);
                queueCcParam (channel, Vst::kPitchBend,
                              (double) bend14 / 16383.0, meta.samplePosition,
                              bend14 == 8192 ? Priority::Reset : meta.samplePosition == 0 ? Priority::Chase : Priority::Modulation);
            }
            else if (status == 0xD0)
            {
                queueCcParam (channel, Vst::kAfterTouch,
                              (double) d[1] / 127.0, meta.samplePosition,
                              d[1] == 0 ? Priority::Reset : meta.samplePosition == 0 ? Priority::Chase : Priority::Modulation);
            }
        }

        // Notes go on the event list, which holds kMaxEventsPerBlock, and a
        // block too dense for it keeps its note-offs (MidiFit.h). A panic
        // becomes a note-off for each note the host saw start on its channel
        // and not yet end, whether or not a parameter takes it too: a mapping
        // for all notes off says nothing of whether the voices act on it, and
        // JUCE's wrapper maps every controller. So a panic is charged the most
        // that can be: the notes sounding there as the block starts, or
        // started since the channel's last panic. A second panic straight
        // after the first, as in the hanging reset, costs nothing.
        std::array<std::size_t, 16> releasable {};
        if (anyPanic)
            for (int channel = 0; channel < 16; ++channel)
                releasable[(std::size_t) channel] = impl->midiNotes.soundingOnChannel (channel);

        if (impl->hasEventIn)
        {
            const auto eventsFor = [&isPanic, releasable, recoveringMidi]
                                   (const uint8_t* d, int numBytes) mutable noexcept -> std::size_t
            {
                const auto status = (uint8_t) (d[0] & 0xF0u);
                if (d[0] == 0xF0 || (status == 0xC0 && numBytes >= 2)) return 1;
                if (numBytes < 3) return 0;
                auto& onChannel = releasable[d[0] & 0x0Fu];
                if (status == 0x90 && d[2] > 0)
                {
                    if (recoveringMidi) return 0;
                    ++onChannel;
                }
                if (status == 0x90 || status == 0x80 || status == 0xA0) return 1;
                if (isPanic (d)) return std::exchange (onChannel, 0);
                return 0;
            };
            const auto addEvent = [&] (const uint8_t* d, int numBytes, int samplePosition) noexcept
            {
                const auto status  = (uint8_t) (d[0] & 0xF0u);
                const auto channel = (int16_t) (d[0] & 0x0Fu);
                Vst::Event ev {};
                ev.busIndex     = 0;
                ev.sampleOffset = samplePosition;
                ev.flags        = Vst::Event::kIsLive;
                if (d[0] == 0xF0)
                {
                    // The bytes outlive the call: they are the block's own.
                    ev.type = Vst::Event::kDataEvent;
                    ev.data = { (uint32) numBytes, Vst::DataEvent::kMidiSysEx, d };
                    impl->inEvents.addEvent (ev);
                    return;
                }
                if (status == 0xC0 && numBytes >= 2)
                {
                    // VST3 has no event for one. This is how JUCE's host sends it, and
                    // what plug-ins built on JUCE take it from.
                    ev.type = Vst::Event::kLegacyMIDICCOutEvent;
                    ev.midiCCOut = { (uint8) Vst::kCtrlProgramChange, (int8) channel, (int8) d[1], 0 };
                    impl->inEvents.addEvent (ev);
                    return;
                }
                if (numBytes < 3) return;
                if (status == 0xA0)
                {
                    ev.type = Vst::Event::kPolyPressureEvent;
                    ev.polyPressure = { channel, (int16_t) d[1], (float) d[2] / 127.0f, -1 };
                    impl->inEvents.addEvent (ev);
                    return;
                }
                // Bend and channel pressure have already gone through parameter mapping.
                if (status != 0xB0 && status != 0x80 && status != 0x90) return;
                if (status == 0xB0)
                {
                    // The block's own controllers went to their parameters
                    // above; what comes here is a panic or, when the block
                    // gave way to the hanging reset, that reset.
                    queueCcParam (channel, (int16_t) d[1], (double) d[2] / 127.0,
                                  samplePosition, ccPriority (d[1], d[2], samplePosition));
                    if (! isPanic (d)) return;
                    const auto mask = (std::uint16_t) (1u << channel);
                    impl->pendingMidiPanicChannels |= mask;
                    const bool complete = impl->midiNotes.releaseChannel (channel, [&] (int key)
                    {
                        ev.type    = Vst::Event::kNoteOffEvent;
                        ev.noteOff = { channel, (int16_t) key, 0.0f, -1, 0.0f };
                        return impl->inEvents.addEvent (ev) == kResultTrue;
                    });
                    if (complete) impl->pendingMidiPanicChannels &= (std::uint16_t) ~mask;
                    return;
                }
                if (status == 0x90 && d[2] > 0)
                {
                    if (recoveringMidi) return;
                    ev.type   = Vst::Event::kNoteOnEvent;
                    ev.noteOn = { channel, (int16_t) d[1], 0.0f,
                                  (float) d[2] / 127.0f, 0, -1 };
                }
                else
                {
                    ev.type    = Vst::Event::kNoteOffEvent;
                    ev.noteOff = { channel, (int16_t) d[1],
                                   (float) d[2] / 127.0f, -1, 0.0f };
                }
                if (impl->inEvents.addEvent (ev) != kResultTrue) return;
                if (ev.type == Vst::Event::kNoteOnEvent)
                    impl->midiNotes.noteOn (channel, (int) d[1]);
                else
                    impl->midiNotes.noteOff (channel, (int) d[1]);
            };
            hosting::deliverWithinRoom (*io.midiIn,
                                        (std::size_t) (Impl::kMaxEventsPerBlock
                                                       - impl->inEvents.getEventCount()),
                                        eventsFor, addEvent);
        }
    }

    impl->processData.processContext = nullptr;
    if (const auto* position = io.transport)
    {
        auto& context = impl->processContext;
        context = {};
        context.sampleRate = impl->sampleRate;
        context.projectTimeSamples = position->timeInSamples;
        if (position->isPlaying || position->isRecording)
            context.state |= Vst::ProcessContext::kPlaying;
        if (position->isRecording)
            context.state |= Vst::ProcessContext::kRecording;
        if (std::isfinite (position->ppqPosition))
        {
            context.projectTimeMusic = position->ppqPosition;
            context.state |= Vst::ProcessContext::kProjectTimeMusicValid;
        }
        if (std::isfinite (position->bpm) && position->bpm > 0.0)
        {
            context.tempo = position->bpm;
            context.state |= Vst::ProcessContext::kTempoValid;
        }
        if (position->timeSignatureNumerator > 0 && position->timeSignatureDenominator > 0)
        {
            context.timeSigNumerator = position->timeSignatureNumerator;
            context.timeSigDenominator = position->timeSignatureDenominator;
            context.state |= Vst::ProcessContext::kTimeSigValid;
            if ((context.state & Vst::ProcessContext::kProjectTimeMusicValid) != 0)
            {
                const double quartersPerBar = (double) context.timeSigNumerator * 4.0
                                            / (double) context.timeSigDenominator;
                const double barPosition = std::floor (context.projectTimeMusic / quartersPerBar)
                                         * quartersPerBar;
                if (std::isfinite (barPosition))
                {
                    context.barPositionMusic = barPosition;
                    context.state |= Vst::ProcessContext::kBarPositionValid;
                }
            }
        }
        if (std::isfinite (position->ppqLoopStart) && std::isfinite (position->ppqLoopEnd)
            && position->ppqLoopEnd > position->ppqLoopStart)
        {
            context.cycleStartMusic = position->ppqLoopStart;
            context.cycleEndMusic = position->ppqLoopEnd;
            context.state |= Vst::ProcessContext::kCycleValid;
            if (position->isLooping)
                context.state |= Vst::ProcessContext::kCycleActive;
        }
        impl->processData.processContext = &context;
    }

    impl->inParams.finalize();
    auto* const wasInAudioBlock = std::exchange (inAudioBlock, impl.get());
    impl->reportOrder = impl->changesQueued.load (std::memory_order_acquire);
    impl->blockFailed = impl->processor->process (impl->processData) != kResultOk;
    inAudioBlock = wasInAudioBlock;
    if (impl->blockFailed) clearOutputs();
    // A capture taken between a write and this block must not leave it clean.
    impl->finishCall (! impl->blockFailed, hostWrites, newestBrought);
}

namespace
{
stateblob::Streams streamsOf (MemoryStream& component, MemoryStream& controller)
{
    const auto sizeOf = [] (MemoryStream& stream)
        { return (std::size_t) std::max<Steinberg::TSize> (0, stream.getSize()); };
    stateblob::Streams streams;
    streams.component = reinterpret_cast<const uint8_t*> (component.getData());
    streams.componentSize = sizeOf (component);
    streams.controller = reinterpret_cast<const uint8_t*> (controller.getData());
    streams.controllerSize = sizeOf (controller);
    return streams;
}
} // namespace

bool Vst3Instance::saveState (std::vector<uint8_t>& out) const
{
    out.clear();
    if (! impl->created) return false;

    MemoryStream compStream;
    const auto result = impl->component->getState (&compStream);
    const bool hasComponent = result == kResultOk;
    // A plug-in without a state answers kNotImplemented, as the SDK's own classes
    // do, or kResultFalse, as JUCE's do. From one that has had a state either is a
    // failure like any other.
    const bool mayKeepNone = ! impl->keepsState && (result == kNotImplemented || result == kResultFalse);
    if (! hasComponent && ! mayKeepNone) return false;
    if (! hasComponent) compStream.setSize (0);

    MemoryStream ctrlStream;
    const auto controllerResult = impl->controller ? impl->controller->getState (&ctrlStream) : kNotImplemented;
    const bool hasController = controllerResult == kResultOk;
    // Most controllers have no state. One that took a state and has never given any
    // may belong to a newer version of the plug-in, which keeps none there any more.
    if (! hasController && (impl->controllerGaveState
                            || (impl->controllerTookState && controllerResult != kNotImplemented)))
        return false;
    if (! hasComponent && ! hasController) return true;
    if (! hasController) ctrlStream.setSize (0);

    auto streams = streamsOf (compStream, ctrlStream);
    streams.hasComponent = hasComponent;
    impl->keepsState = impl->keepsState || streams.componentSize != 0;
    impl->controllerGaveState = impl->controllerGaveState || streams.controllerSize != 0;
    return stateblob::pack (streams, out);
}

bool Vst3Instance::loadState (const std::vector<uint8_t>& in)
{
    if (! impl->created) return false;
    stateblob::Streams streams;
    if (! stateblob::unpack (in, streams)) return false;

    bool componentOk = true;
    if (streams.hasComponent)
    {
        impl->keepsState = impl->keepsState || streams.componentSize != 0;
        MemoryStream compStream (const_cast<uint8_t*> (streams.component), (TSize) streams.componentSize);
        componentOk = impl->component->setState (&compStream) == kResultOk;
        if (impl->controller)
        {
            compStream.seek (0, IBStream::kIBSeekSet, nullptr);
            impl->controller->setComponentState (&compStream);
        }
    }
    const bool hasControllerState = ! streams.hasComponent || streams.controllerSize > 0;
    bool controllerOk = ! hasControllerState;
    if (impl->controller && hasControllerState)
    {
        MemoryStream ctrlStream (const_cast<uint8_t*> (streams.controller), (TSize) streams.controllerSize);
        controllerOk = impl->controller->setState (&ctrlStream) == kResultOk;
        impl->controllerTookState = impl->controllerTookState || (controllerOk && streams.controllerSize != 0);
    }
    const bool accepted = componentOk && controllerOk;
    if (accepted)
    {
        impl->restartAsked.fetch_or (Vst::RestartFlags::kLatencyChanged, std::memory_order_relaxed);
        impl->syncReportedValues();
    }
    // Even a rejected stream may have reached the plug-in's state part way.
    impl->markStateChanged();
    return accepted;
}
} // namespace duskstudio::vst3
