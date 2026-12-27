#pragma once

#include "PluginIpc.h"
#include "platform/IpcChannel.h"
#include "platform/IpcProcess.h"
#include "platform/IpcShm.h"
#include "platform/IpcSync.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../foundation/MidiBuffer.h"
#include "../../foundation/TransportPosition.h"

namespace duskstudio::ipc
{
// Parent-side connection to a dusk-studio-plugin-host child process. Owns:
//   - the SHM file descriptor (memfd_create) and its mmap.
//   - the child PID + fork/exec + waitpid lifecycle.
//   - the cross-process signal round-trip that drives processBlockSync.
//
// Phase 1 surface is intentionally minimal: just construct, run a stub
// echo round-trip, tear down. Plugin loading, state save/restore, editor
// embedding, and crash recovery come in subsequent phases - they're
// stubbed here so callers in Phase 2+ have stable signatures.
//
// Threading rules:
//   - construct / connect / disconnect       - message thread only.
//   - processBlockSync                       - audio thread, RT-safe
//     (no allocations, no syscalls beyond the platform signal pair).
//   - isCrashed                              - any thread, atomic load.
class RemotePluginConnection
{
public:
    RemotePluginConnection() = default;
    ~RemotePluginConnection();

    RemotePluginConnection (const RemotePluginConnection&) = delete;
    RemotePluginConnection& operator= (const RemotePluginConnection&) = delete;

    // Fork + exec the child binary at `hostExecutablePath`, pass it the
    // memfd via SCM_RIGHTS over a socketpair, wait for the child's
    // "ready" handshake. Returns false on any failure with `errorOut`
    // populated. Idempotent: a second connect() on a live connection is
    // a no-op.
    //
    // `extraArg` selects the host's mode: "--ipc-stub" runs the
    // dependency-light Phase-1 echo loop (used by the IPC self-test),
    // "--ipc-host" runs the full JUCE-backed plugin host (Phase 2+).
    bool connect (const std::string& hostExecutablePath,
                   const std::string& extraArg,
                   std::string& errorOut);

    // connect() split in two so a caller can keep the spawn on a long-lived
    // thread and move only the waiting off it. spawnChild must run on a thread
    // that outlives the child (see its definition); completeConnect may run
    // anywhere. Calling connect() is equivalent to calling both in order.
    bool spawnChild (const std::string& hostExecutablePath,
                      const std::string& extraArg,
                      std::string& errorOut);
    bool completeConnect (const std::string& extraArg, std::string& errorOut);

    // --- Control plane (Phase 2 - message-thread only) -------------------
    // Each of these does a synchronous request/reply over the control
    // socket. Not RT-safe; not callable from the audio thread.

    // Heartbeat round-trip. Returns true if the child responds within
    // `timeoutMs`. Used by the supervisor heartbeat in Phase 4.
    bool ping (int timeoutMs, std::string& errorOut);

    // Load a plugin from its PluginDescription XML string at the given
    // sample rate / block size. Fills `numInOut`
    // with the plugin's reported channel layout, `latencyOut` with its
    // reported latency, and `isInstrumentOut` with the instantiated
    // plugin description's classification.
    bool loadPlugin (const std::string& pluginDescriptionXml,
                      double sampleRate, int blockSize,
                      int& numInOut, int& numOutOut, int& latencyOut,
                      bool& isInstrumentOut,
                      std::string& errorOut);

    // Re-prepare the loaded plugin (sample-rate or block-size change).
    bool prepareToPlay (double sampleRate, int blockSize,
                         std::string& errorOut);

    // Unload the current plugin. Idempotent - a release on an empty
    // host succeeds silently.
    bool release (std::string& errorOut);

    // Plugin-state save / restore. The blob travels through the SHM
    // staging area, not the socket, to avoid exhausting the socket
    // buffer for heavy plugins. stateRevisionOut receives the child's
    // revision as of the read (GetStateReply::stateRevision).
    bool getState (std::vector<std::uint8_t>& blobOut, std::string& errorOut,
                   std::uint64_t* stateRevisionOut = nullptr);
    bool setState (const std::uint8_t* data, std::size_t size,
                    std::string& errorOut);

    // Editor RPCs (Phase 4). The child wraps the plugin's editor in its
    // own borderless toplevel and reports the native window ID; the
    // parent embeds that window via XEmbed.
    //
    // showEditor: tell the child to create / show the plugin's editor
    // and report its native window ID + initial size. windowIdOut is
    // a host-OS native handle (X11 Window on Linux, cast through
    // std::uint64_t for portability).
    bool showEditor (std::uint64_t& windowIdOut, int& widthOut, int& heightOut,
                      std::string& errorOut);

    // hideEditor: tell the child to drop the editor toplevel (and its
    // peer). Idempotent; calling on a hidden editor is a no-op success.
    // A caller that already knows the child is not answering passes a short
    // timeout rather than parking the message thread for the default deadline.
    bool hideEditor (std::string& errorOut, int timeoutMs = 5000);

    // resizeEditor: parent's embedding window changed size; resize the
    // child's editor wrapper to match so the plugin sees a resized()
    // callback. Width/height are the inner content size in points.
    bool resizeEditor (int width, int height, std::string& errorOut);

    // --- Parameter mirror (3c-3a, --ipc-host mode only) ------------------
    // Parent -> child one-shot SetParam send. The child applies the new
    // value to its DSP-side instance on the message thread.
    // No reply is expected; this returns false only if the socket write
    // itself fails (peer-closed, EBADF, etc.).
    //
    // Message thread only. RT-unsafe (acquires controlMutex + a socket
    // write syscall). PluginSlot's Phase-2 SPSC FIFO already deferred
    // audio-thread param writes to the message thread, so the only
    // realistic caller here is the parent's shell-editor parameter
    // listener (wired in 3c-3b).
    bool setRemoteParam (int paramIndex, float value01) noexcept;

    // Subscribe to async ParamChangedFromChild pushes from the child.
    // Invoked on the JUCE message thread (the reader thread marshals
    // every push via MessageManager::callAsync - no MessageManagerLock,
    // no audio-thread reentry, no blocking).
    //
    // The sink may be replaced or cleared (pass {}) at any time from
    // the message thread; the change is published under controlMutex
    // so an in-flight push that has already been read off the socket
    // and is sitting in a callAsync queue will invoke whichever sink
    // is set at dispatch time (including null = drop).
    using ParamChangedSink = std::function<void (int paramIndex, float value01,
                                                   std::uint32_t sequenceNumber)>;
    void setParamChangedSink (ParamChangedSink sink);

    // Send the audio + MIDI buffers in shared memory, signal the child,
    // wait up to `timeoutNs` nanoseconds for the reply. On timeout the
    // connection's `crashed` flag is set and the function returns false
    // (caller should engage bypass). On success the audio output buffer
    // in SHM is filled and ready to read, and `midi` has been overwritten
    // with whatever the plugin emitted (matching JUCE's processBlock
    // contract - input MIDI is consumed, output MIDI replaces it).
    // `renderCancelled` is the cancel flag of the offline render the block is
    // part of: once it is set, at most kCancelledRenderNs of the wait is left.
    //
    // Audio data is `numIn` channel pointers each `numSamples` long;
    // they're memcpy'd into the SHM input region. After successful
    // return, the caller can read from `audioOutChannel(...)` for
    // `numOut` channels.
    //
    // MIDI crosses in the wire format both ends share (MidiWire.h): each
    // event is `[int sample][uint16 len][bytes]`, the block capped at
    // PluginIpc::kMidiBytes, which is at least a track's routing ceiling. An
    // event longer than a uint16 can say, or one past the cap, is left out and
    // the rest still go - the child's serialiser does the same.
    //
    // RT-safe: only memcpy + bounded signal syscalls, no allocation. The output
    // MIDI buffer is rebuilt via clear() + addEvent() into the caller's
    // `midi`; dusk::MidiBuffer::clear is RT-safe and addEvent drops
    // events over the reserved cap instead of allocating - the engine
    // pre-sizes per-track scratch buffers so this stays allocation-free.
    // numOut is the plugin's output channel count (queried at scan/load
    // and stored in PluginSlot::remoteNumOut). The child copies its
    // plugin's processBlock output into the first `numOut` SHM channels;
    // the parent then reads via readOutChannel(0..numOut-1). Passing the
    // wrong numOut breaks instrument plugins (numIn=0, numOut=2): with
    // numIn used as numOut, the child writes 0 channels and the parent
    // reads stale SHM.
    static constexpr long long kCancelledRenderNs = 2'000'000'000LL;
    bool processBlockSync (const float* const* inChannels, int numIn, int numOut,
                            int numSamples,
                            dusk::MidiBuffer& midi,
                            long long timeoutNs,
                            const dusk::TransportPosition* transport = nullptr,
                            const std::atomic<bool>* renderCancelled = nullptr) noexcept;

    // Read the i'th output channel from SHM. Valid pointer for the life
    // of the connection. Audio thread calls this after processBlockSync
    // returns true.
    const float* readOutChannel (int chan) const noexcept
    {
        return audioOutChannel (shm.data(), chan);
    }

    // True once the child has been declared dead (timeout, crash, or
    // explicit disconnect). Sticky for the life of the connection.
    bool isCrashed() const noexcept { return crashed.load (std::memory_order_acquire); }

    // True while the child's last answered RPC reported that its message thread
    // did not run the work in time. Unlike isCrashed this is not terminal - the
    // child is alive and still processing audio - so the connection stays
    // usable; callers only stop spending long deadlines on it. Cleared by the
    // next RPC the child answers cleanly.
    bool isMessageThreadWedged() const noexcept
    {
        return messageThreadWedged.load (std::memory_order_acquire);
    }

    // Cooperative cancellation for the blocking calls a background loader makes.
    // The ready handshake and every sync-RPC reply wait poll this flag in slices,
    // so an owner that raises it gets the call back within one slice instead of
    // its full deadline. The flag is the only thing shared with the canceller:
    // the pointer itself is set by the calling thread before connect() and
    // cleared once the connection is handed on, so no connection state is
    // mutated from outside.
    void setCancelFlag (std::shared_ptr<std::atomic<bool>> flag) noexcept
    {
        cancelFlag = std::move (flag);
    }

    // Non-blocking child-exit check. Calls waitpid(childPid, &status,
    // WNOHANG); if the child has exited, sets `crashed` and returns
    // true. Returns false if the child is still alive or the connection
    // isn't connected. Idempotent - once crashed, returns false on
    // subsequent calls because childPid has been reaped (set to -1).
    //
    // Designed to be called from a low-frequency message-thread timer
    // (~1 Hz). Catches the case where the child dies while the audio
    // thread isn't actively running processBlockSync - without this
    // the slot would still appear loaded until the user resumed
    // playback and the audio thread's futex deadline tripped.
    //
    // Message thread only.
    bool pollReaper() noexcept;

    // Tear down. Idempotent. Sends SIGTERM to the child, waits briefly,
    // then SIGKILL. Unmaps SHM, closes fds.
    void disconnect();

    // The child's count of persistent-state changes (BlockHeader::stateRevision).
    // Never decreases, and keeps the last value it saw once disconnect() has
    // unmapped the shared memory. Message thread.
    std::uint64_t stateRevision() const noexcept;

    // Total round-trip blocks completed since connect() returned true.
    // Used by the self-test to assert progress; not RT-relevant.
    std::uint64_t getRoundTripCount() const noexcept
    {
        return roundTrips.load (std::memory_order_relaxed);
    }

    // OS pid of the plugin-host child, or -1 when none is running (always -1 on
    // Windows, which tracks the child by handle). Message thread.
    int getChildPid() const noexcept { return child.getPid(); }

private:
    platform::SharedMemory  shm;
    platform::ChildProcess  child;
    platform::NativeHandle  controlChannel {};
    platform::InterprocessSignal commandSignal;
    platform::InterprocessSignal replySignal;

    std::uint32_t   localSeq { 0 };
    std::atomic<std::uint64_t> roundTrips { 0 };
    std::atomic<bool> crashed { false };
    std::atomic<bool> messageThreadWedged { false };

    // Highest stateRevision seen, so a value read before teardown survives it
    // and a child that rewrote the counter cannot move it backwards.
    mutable std::atomic<std::uint64_t> observedStateRevision { 0 };
    std::uint64_t noteStateRevision (std::uint64_t seen) const noexcept;

    std::shared_ptr<std::atomic<bool>> cancelFlag;

    bool isCancelRequested() const noexcept
    {
        const auto* flag = cancelFlag.get();
        return flag != nullptr && flag->load (std::memory_order_acquire);
    }

    // --- 3c-3a control-plane demuxer state -------------------------------
    // The reader thread blocks on readExact(controlChannel, ...), peels
    // one frame off, then either:
    //   - routes ParamChangedFromChild pushes through callAsync to
    //     paramChangedSink_;
    //   - parks every other opcode in {replyHeader, replyPayload, reply
    //     Ready} as the next sync-RPC reply and signals replyCv.
    //
    // Started for --ipc-host and the control-reply regression stubs. The
    // audio-only --ipc-stub child never sends a frame after the 'k'
    // handshake; spinning a reader on it would block forever and burn a
    // thread per slot.
    std::thread             readerThread;
    bool                    readerStarted { false };
    std::atomic<bool>       readerExited  { false };

    // Serialises synchronous callers without holding the gate's own mutex
    // while a request owns controlMutex. Lease destruction clears the active
    // slot after the later-declared control lock has been released, including
    // on early returns and exceptions.
    class SyncRpcGate
    {
    public:
        class Lease
        {
        public:
            explicit Lease (SyncRpcGate& ownerIn) noexcept : owner (ownerIn) {}
            ~Lease() { owner.release(); }

            Lease (const Lease&) = delete;
            Lease& operator= (const Lease&) = delete;

        private:
            SyncRpcGate& owner;
        };

        [[nodiscard]] Lease acquire()
        {
            std::unique_lock<std::mutex> lk (mutex);
            available.wait (lk, [this] { return ! active; });
            active = true;
            return Lease (*this);
        }

    private:
        void release()
        {
            {
                std::lock_guard<std::mutex> lk (mutex);
                active = false;
            }
            available.notify_one();
        }

        std::mutex              mutex;
        std::condition_variable available;
        bool                    active { false };
    };

    SyncRpcGate                syncRpcGate;
    mutable std::mutex          controlMutex;
    std::condition_variable     replyCv;
    // The release/acquire handoff also makes the reply payload visible to
    // older TSan runtimes that do not intercept pthread_cond_clockwait.
    std::atomic<bool>           replyReady { false };
    ControlMsgHeader            replyHeader {};
    std::vector<std::uint8_t>   replyPayload;
    std::uint32_t               nextControlRequestId { 1 };
    std::uint32_t               pendingControlRequestId { 0 };

    // Sink state lives in a separately-allocated shared object so a
    // callAsync lambda queued by the reader thread can outlive the
    // RemotePluginConnection itself without deref'ing freed memory.
    // The lambda captures sinkState_ BY VALUE (shared_ptr copy ->
    // atomic ref-count bump); the dispatch path therefore does not
    // touch `this`. If the connection destroys before the lambda
    // fires, sinkState_ keeps the SinkState alive until the last
    // pending lambda runs + releases its copy.
    //
    // sinkState_ itself is initialised in-class + never reassigned,
    // so reading it from the reader thread without sync is data-race-
    // free (no concurrent writer).
    struct SinkState
    {
        std::mutex       mutex;
        ParamChangedSink sink;
    };
    std::shared_ptr<SinkState> sinkState_ { std::make_shared<SinkState>() };

    // Internal helpers (defined in the .cpp). startReaderThread is only
    // valid in --ipc-host mode; stop is idempotent.
    void startReaderThread();
    void stopReaderThread() noexcept;
    void readerLoop();

    // Replaces the old "sendControl + recvControl" pair for every sync
    // RPC. Holds a SyncRpcGate lease through reply consumption or timeout and
    // uses controlMutex with replyCv for the reader handoff. The monotonically
    // increasing request ID keeps a late timed-out reply from completing the
    // next waiter.
    bool sendAndAwaitReply (OpCode op,
                              const void* payload, std::uint32_t payloadLen,
                              ControlMsgHeader& hdrOut,
                              std::vector<std::uint8_t>& replyOut,
                              std::string& errorOut,
                              int timeoutMs);
};
} // namespace duskstudio::ipc
