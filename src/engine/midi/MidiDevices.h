#pragma once

#include "MidiBackend.h"
#include "../../foundation/AutoResetEvent.h"
#include "../../foundation/MidiBuffer.h"
#include "../../foundation/MidiCollector.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

// The single seam between Dusk Studio's engine and the platform MIDI backend.
// Everything above it - the engine, the UI, the session - speaks dusk types;
// below it an IMidiInputBackend / IMidiOutputBackend pair does the OS work
// (native ALSA sequencer on Linux, a JUCE-backed fallback elsewhere). The seam
// owns what the backends deliberately do not: the index<->identifier mapping the
// session persists, the per-input retiming collectors, and the RT out-queue.
namespace duskstudio::midi
{
struct MidiDeviceInfo
{
    std::string name;
    std::string identifier;
};

// Owns the per-input collector bank and receives every enabled input's bytes on
// the backend's MIDI thread, routing them by source identifier. The
// detach-rebuild-reattach fence around a hot-plug is orchestrated by the engine
// (which also detaches its own audio callback) - this class only exposes the
// pieces.
class MidiInputClient final
{
public:
    // Fixed identifier for the synthetic Virtual-Keyboard slot so saved sessions
    // resolve back to it across hot-plug (its index is otherwise re-derived).
    static constexpr const char* kVirtualKeyboardIdentifier = "Dusk Studio:virtual-keyboard";

    // Over the platform's own backend. Where that is the JUCE fallback (macOS,
    // Windows) the client has no device manager to enable inputs through, so the
    // engine builds its client over a backend bound to its own manager instead.
    MidiInputClient();

    // The same client over a caller-supplied backend: the engine's path on the
    // JUCE fallback, where the backend has to carry the engine's device manager,
    // and the seam tests use to drive enable-vs-dispatch ordering without an OS
    // device.
    explicit MidiInputClient (std::unique_ptr<IMidiInputBackend> backendIn);

    ~MidiInputClient();

    // Message thread, audio callback DETACHED, disableAllDevices() first.
    // Enumerate the hardware inputs, build the whole bank (one collector per
    // input plus the synthetic Virtual-Keyboard slot last, fixed identifier, no
    // OS device), and only then enable the inputs on the backend: a source can
    // deliver the instant it is subscribed, so none is subscribed before the
    // route its bytes need exists.
    //
    // Stopping the backend's dispatch for the duration (restored after, if it
    // was running) is the one part of the fence this owns. The other two stay
    // with the caller: the audio thread drains these same collectors in
    // drainBlock while they are cleared and reallocated here, and only
    // disableAllDevices() clears the backend's source-address -> identifier map,
    // without which a vanished port's reused address demuxes a new device's
    // bytes under the dead identifier.
    void rebuild (double sampleRate);

    // Message thread. Takes effect at the next fenced rebuild; enumeration and
    // the synthetic keyboard slot stay intact while hardware is unsubscribed.
    bool setHardwareInputsEnabledForTest (bool enabled) noexcept;

    // Message thread, before the first attachCallback. Delivery context is
    // backend-defined; defer handling to a fresh message-thread turn to avoid
    // re-entering backend callbacks. The consumer coalesces notification bursts;
    // backends without an OS notification never fire it.
    void setDeviceChangeHandler (std::function<void()> h);

    // Detach half of the fence: stop backend dispatch and wait for admitted
    // callbacks before returning, so a rebuild can safely change the routes.
    void detachCallback();
    void disableAllDevices();

    // Reattach: start the backend's dispatch again. Every enabled input fans in
    // to one receiver, routed to a collector by source identifier.
    void attachCallback();

    // Re-arm every collector to a new sample rate so the MIDI thread's ms
    // timestamps convert to per-block sample offsets (audioDeviceAboutToStart).
    void resetCollectors (double sampleRate);

    const std::vector<MidiDeviceInfo>& getDevices() const noexcept { return devices; }
    int getNumInputs() const noexcept { return (int) collectors.size(); }

    int getVirtualKeyboardIndex() const noexcept { return virtualKeyboardIndex; }

    // Message thread. Saved-identifier -> current index, with the backend's
    // migration fallback for identifiers minted by an earlier backend. -1 when
    // the device is gone (or the identifier is empty).
    int resolveIndex (const std::string& savedIdentifier);

    // Message thread. Push a complete MIDI message into the synthetic
    // Virtual-Keyboard slot, stamped with the same clock the backends use so it
    // retimes like hardware input. No-op before the bank is built.
    void postVirtualKeyboardMidi (const std::uint8_t* bytes, int numBytes) noexcept;

    // Audio thread. Retime this input's pending events into the dusk boundary
    // buffer. RT-safe: the collector's ring is pre-sized and never grows (an
    // over-capacity burst drops whole records), and `out` was reserveBytes()'d
    // off the RT path by the caller. A block that overruns that cap arrives
    // empty rather than truncated, matching the out path: a torn tail would let
    // a note-on through while its note-off was dropped. Call once per input
    // index per block - the drain is destructive. `place` is the block's place
    // in a device cycle handed over as several blocks (device::CallbackContext),
    // all zero otherwise: the events then land in the block, and at the offset,
    // their arrival maps to within the whole cycle.
    void drainBlock (int inputIndex, dusk::MidiBuffer& out, int numSamples,
                     const dusk::MidiCyclePlace& place = {}) noexcept;

private:
    // Backend MIDI thread. Routes by source identifier to the matching
    // collector, which the audio thread later drains lock-free.
    void handleIncoming (const std::string& identifier,
                         const std::uint8_t* bytes, int numBytes, double timeMs) noexcept;

    std::unique_ptr<IMidiInputBackend> backend;
    std::vector<MidiDeviceInfo> devices;
    std::vector<std::unique_ptr<dusk::MidiCollector>> collectors;

    // Identifier -> collector index for the receiver's demux. Rebuilt only with
    // the backend stopped, so the MIDI thread reads it without synchronisation.
    std::unordered_map<std::string, int> indexByIdentifier;

    // Message thread only. Mirrors whether the backend's dispatch is started, so
    // rebuild can fence itself against a caller that skipped detachCallback.
    bool dispatchRunning = false;
    bool hardwareInputsEnabled = true;

    int virtualKeyboardIndex = -1;
};

// Owns the output-port bank plus the whole RT out-queue apparatus: the SPSC
// queue the audio thread pushes per-port blocks into and the pump thread that
// drains it into the backend, where blocking is harmless. The audio thread
// cannot signal the pump, so the pump polls every 1 ms while an output is
// open. With none open queueRt drops every block, and the pump sleeps until
// ensureOpen wakes it.
class MidiOutputBank
{
public:
    MidiOutputBank();
    ~MidiOutputBank();

    // Test seam: run the bank over a caller-supplied backend, so what it would
    // hand to the OS can be observed instead. Message thread, audio callback
    // DETACHED - it retires the outgoing device order and re-enumerates exactly
    // as rebuild() does. A null backend is ignored.
    void installBackend (std::unique_ptr<IMidiOutputBackend> backendIn);

    // Message thread, audio callback DETACHED. Discard queued blocks (their port
    // indices were minted against the old device order), close open outputs, and
    // re-enumerate. Does NOT eager-open: opening every port at startup blocks the
    // message thread on each subscription, stalling MainWindow::setVisible for
    // seconds on USB-MIDI systems. Open on demand via ensureOpen. Session
    // sync/MCU eager-opens stay with the engine.
    void rebuild();

    // Lazy open. Message thread.
    bool ensureOpen (int index);

    void closeAll();

    const std::vector<MidiDeviceInfo>& getDevices() const noexcept { return devices; }
    int  getNumOutputs() const noexcept { return (int) devices.size(); }

    // As MidiInputClient::resolveIndex.
    int resolveIndex (const std::string& savedIdentifier);

    // Audio thread reads this to skip queueing at a closed port, so it is an
    // atomic flag rather than a backend query (which walks a string-keyed map
    // the message thread mutates).
    bool isOpen (int index) const noexcept;

    // Message thread. Direct send, serialised against the pump's drain - the
    // backends own one encoder and one connection per direction.
    bool send (int index, const dusk::MidiBuffer& events) noexcept;

    // Blocks the audio thread can have in flight at once. A push past this is
    // dropped, so it also bounds how much the pump can deliver per wake.
    static constexpr int kQueueDepth = 64;

    // Audio thread. Backend sends are not audio-thread safe (they block on the
    // OS port), so the audio thread pushes whole per-port blocks into the
    // lock-free queue and the pump drains them. Slot buffers are pre-sized so
    // the copy never allocates; a closed port, a block past the slot cap, or a
    // full queue drops the block (dropping clock bytes beats an xrun).
    // stream (>= 0) names the producer - one per track, one for the sync
    // output - whose blocks a port must receive in the order they were queued
    // (IMidiOutputBackend::send). sampleRate carries the sample-offset->ms math.
    // cycleOffset is the block's first sample within a device cycle handed over
    // as several blocks (device::CallbackContext): those blocks are all queued
    // at the cycle's start, so each is timed from where it plays.
    void queueRt (int port, int stream, const dusk::MidiBuffer& events, double sampleRate,
                  int cycleOffset = 0) noexcept;

    // Pump lifecycle (message thread).
    void startPump();
    void stopPump();

    struct QueueProgress
    {
        std::uint32_t published, retired, generation;
        bool portOpen;
    };

    QueueProgress queueProgressForScenario (int port) const noexcept
    {
        return { writeCount.load (std::memory_order_acquire), readCount.load (std::memory_order_acquire),
                 queueGeneration.load (std::memory_order_acquire), isOpen (port) };
    }

    // Test seam: runs on the pump thread each time it finds no output open,
    // just before it sleeps. Set before startPump.
    void setPumpIdleHookForTest (std::function<void()> hook) { pumpIdleHook = std::move (hook); }

private:
    bool drainQueue();     // pump thread; false when no output is open
    void pumpLoop();

    // bankMutex held. A send through the backend that reopens, once per failure
    // streak, every port the open flags still promise but the backend dropped.
    bool deliver (int port, int stream, const dusk::MidiBuffer& events,
                  double baseTimeMs, double sampleRate);
    void reopenDroppedPorts();

    // Message-thread direct sends (MCU feedback) are their own stream.
    static constexpr int kDirectStream = -1;

    std::unique_ptr<IMidiOutputBackend> backend;
    std::vector<MidiDeviceInfo> devices;

    // bankMutex. Set by an automatic reopen, cleared by the next send that
    // succeeds: a backend failing again before then is not recovering.
    bool reopenUnconfirmed = false;

    // Ports the audio thread may see beyond this are not addressable; no
    // sequencer exposes anywhere near it.
    static constexpr int kMaxPorts = 256;

    // Parallel to `devices`, but fixed storage with a published count: the audio
    // thread reads these in isOpen while the message thread re-enumerates, so
    // neither the array nor its bound may be swapped under it. rebuild()
    // publishes 0 before it touches anything and the new count after, so a
    // racing reader sees "closed", never a stale bound. The pump also clears a
    // flag, under bankMutex, when a failed send leaves its port unrecoverable.
    // Every write to the flags holds bankMutex: the pump scans them under it
    // before it retires the queue and sleeps.
    std::array<std::atomic<bool>, kMaxPorts> openFlags {};
    std::atomic<int> numOpenFlags { 0 };

    // Serialises the pump thread's backend access against message-thread bank
    // mutation (rebuild / ensureOpen / send). The audio thread never takes it -
    // it only touches the queue's writer side.
    std::mutex bankMutex;

    struct QueuedMidiOut
    {
        int              port       = -1;
        int              stream     = 0;
        double           timeMs     = 0.0;
        double           sampleRate = 48000.0;
        std::uint32_t    generation = 0;
        dusk::MidiBuffer events;
    };
    std::array<QueuedMidiOut, kQueueDepth> queue;

    // SPSC cursors over `queue`: monotonic counters, slot index = counter %
    // kQueueDepth. The audio thread owns writeCount, the pump owns readCount;
    // each publishes with release and observes the other with acquire.
    std::atomic<std::uint32_t> writeCount { 0 };
    std::atomic<std::uint32_t> readCount  { 0 };

    // Bumped by every close or re-enumeration. queueRt samples it before it
    // tests the port, so a producer preempted between that test and its publish
    // carries the OLD value and the pump discards its block. Resetting the
    // cursors alone cannot cover that: the block is not committed yet when the
    // discard runs, so it survives as if it had been queued afterwards.
    std::atomic<std::uint32_t> queueGeneration { 0 };

    std::thread       pump;
    std::atomic<bool> pumpRunning { false };
    // ensureOpen and stopPump signal it after storing what the pump checks
    // before it sleeps. The event latches, so one that lands between that
    // check and the wait ends the wait at once.
    dusk::AutoResetEvent pumpWake;
    std::function<void()> pumpIdleHook;
};
} // namespace duskstudio::midi
