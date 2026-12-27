#pragma once

#include "ClapHost.h"
#include "../hosting/INativeInstance.h"
#include "../hosting/SpscRing.h"

#include <clap/events.h>
#include <clap/process.h>

#include <array>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

struct clap_plugin;

namespace duskstudio::clap
{
class ClapBundle;

// One CLAP plugin instance: create from a factory + plugin id, activate at a
// fixed sample rate / max block, and process audio through it. Manages the
// full lifecycle (init -> activate -> start_processing -> process -> stop_processing
// -> deactivate -> destroy). Setup is message-thread; processBlock is the audio
// path. Parameters are enumerated at create(); changes are queued (message thread,
// single producer) and consumed as CLAP events by the next process() block, or by
// a params.flush outside process() for an instance no block is running.
//
// Implements the host-agnostic INativeInstance so one plugin slot can drive
// CLAP, VST3 and LV2 through a single pointer. processStereo() is a compatibility
// adapter for older tests and call sites; production routing uses processBlock().
class ClapInstance : public hosting::INativeInstance
{
public:
    // One plugin parameter (snapshot of clap_param_info at create()).
    struct ParamInfo
    {
        clap_id id = 0;
        std::string name;
        double minValue = 0.0, maxValue = 1.0, defaultValue = 0.0;
        clap_param_info_flags flags = 0;
        void* cookie = nullptr;
    };

    ClapInstance();
    ~ClapInstance();
    ClapInstance (const ClapInstance&)            = delete;
    ClapInstance& operator= (const ClapInstance&) = delete;

    // Create + init the plugin `pluginId` from `bundle`. The bundle owns the
    // dlopen'd .clap whose code backs the plugin's vtable, so it MUST outlive this
    // instance - we keep a reference to make that dependency explicit. False
    // (+ errorOut) on failure.
    bool create (const ClapBundle& bundle, const std::string& pluginId, std::string& errorOut);

    // The negotiated bus/port shape, populated at create(). [INativeInstance]
    const hosting::PortLayout& portLayout() const noexcept override { return layout; }

    // Activate at the given config (sizes the process scratch; no later RT alloc).
    bool activate (double sampleRate, int maxBlock, std::string& errorOut) override;
    void deactivate() override;

    // Re-activate the SAME plugin at a new sample-rate / block-size (device-rate or
    // oversampling-factor change). Deactivate -> activate without destroying the plugin,
    // so an open editor's GUI and the plugin's parameter state both survive. Caller
    // must fence the audio thread (engine process gate) around the call.
    bool reactivate (double sampleRate, int maxBlock, std::string& errorOut) override;

    bool isActive() const noexcept override { return active; }

    // Audio thread. Bus-aware process entry [INativeInstance]: reads io.mainIn,
    // writes io.mainOut (pointers into the caller's pre-sized scratch - the plugin
    // writes CLAP output directly there, no instance-owned copy). Starts processing
    // lazily on the first call. No-op if not active or io.numFrames is out of range.
    void processBlock (const hosting::PortBuffers& io) noexcept override;
    bool lastBlockFailed() const noexcept override { return blockFailed; }

    // Plugin-reported latency in samples at the active config (CLAP_EXT_LATENCY);
    // 0 until activate() or if the plugin has no latency extension. [INativeInstance]
    int getLatencySamples() const noexcept override { return latencySamples; }

    // Audio thread. Compatibility stereo adapter - inL/inR -> outL/outR through
    // processBlock(). The slot routes production audio through processBlock directly.
    void processStereo (const float* inL, const float* inR,
                        float* outL, float* outR, int numFrames) noexcept;

    // Message thread: serialise / restore the plugin's state via the CLAP state
    // extension. saveState REPLACES `out` with the plugin's blob (clears it first);
    // loadState feeds `in` back. False if the call fails. A plugin without the
    // extension has nothing to save and takes nothing back. Used for session
    // persistence of a native CLAP.
    bool saveState (std::vector<uint8_t>& out) const override;
    bool loadState (const std::vector<uint8_t>& in) override;
    std::uint64_t stateRevision() const noexcept override { return hostObj.stateRevision(); }

    // Parameters (message thread). Enumerated once at create().
    int               paramCount() const noexcept { return (int) params.size(); }
    const ParamInfo*  paramInfo (int index) const noexcept
        { return (index >= 0 && index < (int) params.size()) ? &params[(size_t) index] : nullptr; }
    bool getParamValue    (clap_id id, double& out) const;
    bool paramValueToText (clap_id id, double value, std::string& out) const;

    // Queue a parameter change. SINGLE PRODUCER: call from the message thread only
    // (the ring has no inter-producer synchronisation). Applied on the next process()
    // block - i.e. the next audio buffer while the device runs - or the next flush
    // outside process(). A block the plug-in fails leaves it queued for the one after.
    // Silently dropped only if the ring overflows (pathological flood).
    void setParamValue (clap_id id, double value) noexcept;

    // Message thread, outside process(): hands host writes still queued for the
    // audio thread, and a pending request_flush, to the plug-in through
    // params.flush, so a saveState() that follows captures them and a
    // stateRevision() read after it covers them. An active plug-in takes the
    // call on its audio thread, which this thread becomes for the call (CLAP
    // lets any thread be it while no other is). False when writes stay queued:
    // a block is inside process() right now and delivers them itself, or the
    // plug-in has no flush.
    bool flushParamsOutsideProcess() noexcept;
    bool flushPendingWrites() override { return flushParamsOutsideProcess(); }

    // Message thread, on a timer: the same flush, for an instance no block has
    // processed for a while, so a request_flush or a queued write reaches a
    // bypassed, skipped or stopped insert. A running one is left to process().
    void serviceIdleParams (std::chrono::steady_clock::time_point now) noexcept;

    // MIDI Learn: index (into paramInfo order) of the parameter the user last moved
    // in the plugin's own GUI, stamped from the plugin's outgoing param events.
    // -1 when nothing has been touched. Message thread (scans the param snapshot).
    int lastTouchedParamIndex() const noexcept
    {
        const auto id = lastTouchedParamId.load (std::memory_order_relaxed);
        if (id < 0) return -1;
        for (size_t i = 0; i < params.size(); ++i)
            if ((int64_t) params[i].id == id) return (int) i;
        return -1;
    }

    bool isCreated()      const noexcept { return plugin != nullptr; }
    int  inputChannels()  const noexcept { return layout.mainInChannels(); }
    int  outputChannels() const noexcept { return layout.mainOutChannels(); }

    // For the editor: the live plugin + the host that owns its callback/pump state.
    const ::clap_plugin* getPlugin() const noexcept { return plugin; }
    ClapHost&            getHost()         noexcept  { return hostObj; }

private:
    ClapHost hostObj;
    const ClapBundle*    owningBundle = nullptr;   // must outlive this instance (non-owning)
    const ::clap_plugin* plugin = nullptr;
    bool active     = false;
    bool processing = false;
    bool startFailed = false;   // plugin refused start_processing - stay asleep, don't retry every block
    bool blockFailed = false;
    int  maxFrames = 0;
    double activeSampleRate = 0.0;

    hosting::PortLayout layout;   // negotiated at create()
    int latencySamples = 0;       // cached at activate() from CLAP_EXT_LATENCY

    // Separate input + output scratch so the compatibility stereo adapter never
    // assumes the plugin supports in-place processing. Sized in activate().
    std::vector<float> inScratchL, inScratchR, outScratchL, outScratchR;

    struct AudioPort
    {
        uint32_t channelCount = 0;
        uint32_t channelOffset = 0;
        bool isMain = false;
        std::string name;
    };
    std::vector<AudioPort> audioInPorts, audioOutPorts;
    int mainAudioInPort = -1, mainAudioOutPort = -1;

    // One CLAP audio buffer per advertised port, backed by flattened channel
    // pointer arrays. The selected main port is repointed to PortBuffers each
    // block; every other port stays connected to pre-sized silence/sink storage.
    // CLAP requires process() to receive the complete advertised port array,
    // even when the mixer only exposes one stereo insert.
    std::vector<clap_audio_buffer_t> clapInBuffers, clapOutBuffers;
    std::vector<float*> clapInData, clapOutData;
    std::vector<float> clapInScratch, clapOutScratch;

    // Output sink for parameter touches and persistent state changes. Instance
    // storage avoids a first-process thread-safe-static initialization guard.
    clap_output_events_t emptyOut {};

    // Parameter automation. UI->RT ring of pending changes (message-thread
    // setParamValue -> audio-thread drain), turned into a per-block CLAP event
    // list. inEvents reports eventCount (0 => no changes), so it doubles as the
    // "empty" list when nothing is queued.
    struct ParamChange { clap_id id; double value; void* cookie; };
    static constexpr uint32_t kParamRingCap = 512;
    hosting::SpscRing<ParamChange, kParamRingCap> paramRing;

    // One slot per staged input event: params from the ring, then the block's
    // notes / raw MIDI. The union keeps inEvents.get's header-pointer contract
    // for every kind. Sized in activate(), never RT-grown.
    union AnyEvent
    {
        clap_event_header_t      header;
        clap_event_param_value_t param;
        clap_event_note_t        note;
        clap_event_midi_t        midi;
    };
    std::vector<AnyEvent> eventScratch;

    // Note-input negotiation (CLAP_EXT_NOTE_PORTS), recorded at create().
    bool noteInPort = false, noteDialectClap = false, noteDialectMidi = false;
    int16_t primaryNoteInputPort = 0;
    std::vector<int16_t> clapNoteInputPorts;

    // Audio thread. Convert the block's MidiBuffer into note / raw-MIDI events
    // appended after the drained param changes. A block the event list cannot
    // hold keeps its releases (hosting/MidiFit.h).
    void appendMidiEvents (const dusk::MidiBuffer& midi) noexcept;
    // CLAP events one MIDI message becomes here; appendMidiEvent appends them.
    std::size_t clapEventsFor (const uint8_t* data, int numBytes) const noexcept;
    void appendMidiEvent (const uint8_t* data, int numBytes, int samplePosition) noexcept;
    uint32_t             eventCount = 0;
    clap_input_events_t  inEvents {};

    // Refills eventScratch[0..eventCount) from the param ring and returns how many
    // changes that took. The caller discards them from the ring once the plug-in has
    // taken them. Audio-thread role.
    uint32_t stageParamChanges() noexcept;

    // Whoever calls the plug-in's [audio-thread] functions holds this: the
    // block in processBlock, or the message thread flushing outside process().
    // The audio thread only ever tries for it - a block that meets a flush in
    // flight stays silent rather than wait, except an offline render, which has
    // no deadline. Acquire on claim, release on hand-back, so the event scratch,
    // the ring's consumer side and the thread stamp move between holders whole.
    std::atomic<bool> audioRoleHeld { false };
    bool claimAudioRole (bool wait) noexcept;
    struct AudioRoleRelease
    {
        std::atomic<bool>& held;
        ~AudioRoleRelease() { held.store (false, std::memory_order_release); }
    };
    // Audio-thread role. The thread the host's is_audio_thread answers for;
    // re-stamped whenever a block arrives on another one (a worker-lane change).
    std::thread::id stampedAudioThread {};

    // Blocks that reached process(): written in the audio-thread role, read by
    // the message-thread idle check, which owns the two fields after it. The
    // seen count starts at a value no block count reaches, so the first look
    // only starts the idle clock.
    std::atomic<std::uint64_t> processCalls { 0 };
    std::uint64_t processCallsSeen = ~std::uint64_t { 0 };
    std::chrono::steady_clock::time_point processSeenAt {};

    const clap_plugin_params_t* paramsExt = nullptr;
    std::vector<ParamInfo>      params;

    // Last param id the plugin's GUI touched (audio-thread store from the output
    // event sink, message-thread read). -1 = none since create().
    std::atomic<int64_t> lastTouchedParamId { -1 };
    // Sorted once at create so output events never scan the parameter metadata.
    std::vector<clap_id> writableParamIds;
};
} // namespace duskstudio::clap
