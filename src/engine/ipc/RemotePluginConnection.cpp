#include "RemotePluginConnection.h"
#include "MidiWire.h"

#include "platform/IpcSync.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>

#if defined(_WIN32)
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
#else
 #include <sys/socket.h>
#endif

#include "../../foundation/MessageThread.h"
#include "../../foundation/RtAttributes.h"
#include "../../foundation/ThreadName.h"

namespace duskstudio::ipc
{
namespace
{
// 3c-4 Windows-wake helper. Cancels any in-flight blocking I/O on the
// control channel so the reader thread's readExact returns immediately
// rather than waiting for kernel-level cancellation on disconnect.
//
// On Windows the previous shape relied on closing the HANDLE while the
// reader was mid-ReadFile, which behaves "implementation-defined"
// (ReadFile can return INVALID_HANDLE_VALUE / ERROR_INVALID_HANDLE but
// some pipe configurations sit blocked until the kernel-side IRP is
// torn down). CancelIoEx is the documented way: it cancels pending
// operations on the calling thread's behalf without closing the handle,
// so the close that follows is benign.
//
// On Linux + macOS, shutdown(fd, SHUT_RD) wakes the blocked read with
// EOF semantics - the standard portable way to unblock a thread sitting
// on read(socketpair_fd, ...). Safe to call before the actual close.
//
// Idempotent: invalid handle -> no-op success.
void wakeReaderForShutdown (platform::NativeHandle& ch) noexcept
{
   #if defined(_WIN32)
    if (ch.h == nullptr || ch.h == reinterpret_cast<void*> (-1)) return;
    // CancelIoEx returns FALSE on Win 7+ if no pending I/O - that's not
    // an error condition for our use case, so the return value is
    // ignored. The handle pointer doubles as both SOCKET and HANDLE on
    // Windows; either type is valid for CancelIoEx.
    (void) ::CancelIoEx (ch.h, nullptr);
   #else
    if (ch.fd < 0) return;
    // SHUT_RD: future reads return 0 (EOF). The reader's readExact
    // returns false on the next iteration. EBADF / ENOTSOCK from a
    // non-socket fd is harmless - disconnect immediately proceeds to
    // closeHandle. Return value intentionally unused.
    (void) ::shutdown (ch.fd, SHUT_RD);
   #endif
}


// Send a control request: [header][payload]. Returns true on success.
// Caller (sendAndAwaitReply / setRemoteParam) holds controlMutex so
// concurrent senders can't interleave bytes on the socket.
bool sendControl (platform::NativeHandle& ch, OpCode op, std::uint32_t requestId,
                    const void* payload, std::uint32_t payloadLen) noexcept
{
    ControlMsgHeader hdr {};
    hdr.totalLen   = (std::uint32_t) sizeof (hdr) + payloadLen;
    hdr.op         = (std::uint32_t) op;
    hdr.requestId  = requestId;
    hdr.status     = 0;
    hdr.payloadLen = payloadLen;
    if (! platform::writeExact (ch, &hdr, sizeof (hdr))) return false;
    if (payloadLen > 0 && ! platform::writeExact (ch, payload, payloadLen))
        return false;
    return true;
}
} // namespace

RemotePluginConnection::~RemotePluginConnection()
{
    disconnect();
}

bool RemotePluginConnection::connect (const std::string& hostExecutablePath,
                                        const std::string& extraArg,
                                        std::string& errorOut)
{
    return spawnChild (hostExecutablePath, extraArg, errorOut)
             && completeConnect (extraArg, errorOut);
}

// Must run on a thread that outlives the child. The child arms
// prctl(PR_SET_PDEATHSIG, SIGTERM), and on Linux that signal is delivered when
// the spawning THREAD exits, not when the process does - so spawning from a
// short-lived worker kills the child as soon as that worker returns.
bool RemotePluginConnection::spawnChild (const std::string& hostExecutablePath,
                                            const std::string& extraArg,
                                            std::string& errorOut)
{
    if (child.isAlive())
        return true;

    if (! shm.createAnonymous ("dusk-studio-plugin-shm", kTotalSize, errorOut))
        return false;

    auto* hdr = headerOf (shm.data());
    new (hdr) BlockHeader();
    hdr->magic   = kMagic;
    hdr->version = kVersion;
    hdr->cmdSeq.store (0, std::memory_order_relaxed);
    hdr->replySeq.store (0, std::memory_order_relaxed);
    hdr->state.store (kStateReady, std::memory_order_relaxed);
    hdr->stateRevision.store (0, std::memory_order_relaxed);

    if (! commandSignal.create (errorOut) || ! replySignal.create (errorOut))
    {
        disconnect();
        return false;
    }

    platform::ChannelPair pair;
    if (! platform::createChannelPair (pair, errorOut))
    {
        disconnect();
        return false;
    }

    std::vector<std::string> args { extraArg };
    if (! child.spawn (hostExecutablePath, args, pair.childEnd, pair.parentEnd,
                       { shm.handle(), commandSignal.handle(), replySignal.handle() },
                       errorOut))
    {
        platform::closeHandle (pair.parentEnd);
        platform::closeHandle (pair.childEnd);
        disconnect();
        return false;
    }

    controlChannel = pair.parentEnd;
    return true;
}

bool RemotePluginConnection::completeConnect (const std::string& extraArg,
                                                 std::string& errorOut)
{
    if (! platform::sendHandle (controlChannel, shm.handle()))
    {
        errorOut = std::string ("sendHandle failed: ") + std::strerror (errno);
        disconnect();
        return false;
    }
    if (! commandSignal.sendToChild (controlChannel)
        || ! replySignal.sendToChild (controlChannel))
    {
        errorOut = "failed to send audio synchronization handles";
        disconnect();
        return false;
    }

    // Sliced rather than one 5 s read so a cancel raised by the owner is seen
    // within a slice.
    constexpr int kHandshakeSliceMs  = 100;
    constexpr int kHandshakeBudgetMs = 5000;
    if (! platform::setReadTimeout (controlChannel, kHandshakeSliceMs))
    {
        errorOut = "failed to configure child handshake timeout";
        disconnect();
        return false;
    }
    char ack = 0;
    bool acked = false;
    const auto handshakeEnd = std::chrono::steady_clock::now()
                                + std::chrono::milliseconds (kHandshakeBudgetMs);
    for (;;)
    {
        if (isCancelRequested())
        {
            errorOut = "cancelled while waiting for the child handshake";
            disconnect();
            return false;
        }
        const auto sliceStart = std::chrono::steady_clock::now();
        if (platform::readExact (controlChannel, &ack, 1)) { acked = true; break; }
        // The platform read cannot say whether it timed out or hit a dead peer,
        // but the socket option guarantees a timeout consumes its whole slice.
        // Anything quicker is a broken channel, and retrying it would spin.
        const auto sliceEnd = std::chrono::steady_clock::now();
        if (sliceEnd - sliceStart < std::chrono::milliseconds (kHandshakeSliceMs / 2))
            break;
        if (sliceEnd >= handshakeEnd) break;
    }
    if (! acked || ack != 'k')
    {
        errorOut = "child did not send ready handshake";
        disconnect();
        return false;
    }
    // Disable the kernel-level timeout now that the handshake is past.
    // Sync RPCs use replyCv.wait_until for per-call timeouts; reader
    // thread must be able to block indefinitely on an idle socket.
    if (! platform::setReadTimeout (controlChannel, 0))
    {
        errorOut = "failed to clear child handshake timeout";
        disconnect();
        return false;
    }

    // --- Modes that need the demultiplexing reader thread ---
    // It carries control replies and, just as importantly, peer death: its
    // read returns EOF the moment the child's end of the channel closes, which
    // is the only channel processBlockSync has for noticing a killed child.
    // Plain --ipc-stub never writes a control frame after 'k' and the self-test
    // connects to it per block, so it stays without one.
    if (extraArg == "--ipc-host"
        || extraArg == "--ipc-control-reply-stub"
        || extraArg == "--ipc-park-timeout-stub"
        || extraArg == "--ipc-load-reply-stub"
        || extraArg == "--ipc-load-audio-stub"
        || extraArg == "--ipc-stub-sudden-death")
        startReaderThread();

    return true;
}

bool RemotePluginConnection::processBlockSync (const float* const* inChannels,
                                                 int numIn, int numOut, int numSamples,
                                                 dusk::MidiBuffer& midi,
                                                 long long timeoutNs,
                                                 const dusk::TransportPosition* transport,
                                                 const std::atomic<bool>* renderCancelled) noexcept
{
    if (! shm.isMapped() || crashed.load (std::memory_order_acquire))
        return false;

    if (numSamples <= 0 || numSamples > kMaxBlock) return false;
    if (numIn     <  0 || numIn      > kMaxChans) return false;
    if (numOut    <  0 || numOut     > kMaxChans) return false;

    auto* hdr = headerOf (shm.data());

    for (int c = 0; c < numIn; ++c)
    {
        if (inChannels[c] != nullptr)
            std::memcpy (audioInChannel (shm.data(), c), inChannels[c],
                          (std::size_t) numSamples * sizeof (float));
    }

    {
        std::uint8_t* out = midiIn (shm.data());
        std::uint32_t written = 0;
        for (const auto meta : midi)
            midiwire::append (out, written, kMidiBytes, meta.data, meta.numBytes, meta.samplePosition);
        hdr->midiInBytes = written;
    }

    hdr->numSamples  = (std::uint32_t) numSamples;
    hdr->numInChans  = (std::uint32_t) numIn;
    hdr->numOutChans = (std::uint32_t) numOut;
    hdr->midiOutBytes = 0;
    hdr->bpm = transport != nullptr ? transport->bpm : 0.0;
    hdr->timeInSamples = transport != nullptr ? transport->timeInSamples : 0;
    hdr->timeInSeconds = transport != nullptr ? transport->timeInSeconds : 0.0;
    hdr->ppqPosition = transport != nullptr ? transport->ppqPosition : 0.0;
    hdr->timeSignatureNumerator = transport != nullptr ? transport->timeSignatureNumerator : 0;
    hdr->timeSignatureDenominator = transport != nullptr ? transport->timeSignatureDenominator : 0;
    hdr->loopStartSamples = transport != nullptr ? transport->loopStartSamples : 0;
    hdr->loopEndSamples = transport != nullptr ? transport->loopEndSamples : 0;
    hdr->ppqLoopStart = transport != nullptr ? transport->ppqLoopStart : 0.0;
    hdr->ppqLoopEnd = transport != nullptr ? transport->ppqLoopEnd : 0.0;
    hdr->flags = transport != nullptr
        ? kTransportPresent
            | (transport->isPlaying || transport->isRecording ? kTransportPlaying : 0u)
            | (transport->isRecording ? kTransportRecording : 0u)
            | (transport->isLooping ? kTransportLooping : 0u)
        : 0u;

    const std::uint32_t mySeq = ++localSeq;
    hdr->cmdSeq.store (mySeq, std::memory_order_release);
    {
        const dusk::rt::ScopedBlockingAllowed wake { "sandbox: one non-blocking wake of the child's futex" };
        commandSignal.wake (&hdr->cmdSeq);
    }

    auto deserialiseMidiOut = [&]
    {
        midi.clear();
        const std::uint32_t midiOutBytes = hdr->midiOutBytes;
        if (midiOutBytes > kMidiBytes) return;
        // addEvent copies straight out of the shared region, so an event of
        // any length the wire carries comes back whole.
        midiwire::forEachEvent (midiOut (shm.data()), midiOutBytes,
                                [&midi] (const std::uint8_t* data, int numBytes, int sample)
                                { midi.addEvent (data, numBytes, sample); });
    };

    constexpr int kSpinIters = 2000;
    for (int i = 0; i < kSpinIters; ++i)
    {
        if (hdr->replySeq.load (std::memory_order_acquire) == mySeq)
        {
            deserialiseMidiOut();
            roundTrips.fetch_add (1, std::memory_order_relaxed);
            return true;
        }
        platform::cpuRelax();
    }

    // No platform wait carries peer death: the Linux futex and the Windows
    // event have no such channel, and on macOS the parent holds its own write
    // end of the wake pipe. A child killed outright therefore never trips the
    // kStateCrashed check below, and a single wait for the whole timeout would
    // hold the audio thread for ~70 buffers at 64 frames / 48 kHz before
    // falling through to bypass. Waiting in slices bounds that to one slice,
    // after which readerExited - published as soon as the child's end of the
    // control channel closes - is re-read.
    constexpr long long kLivenessSliceNs = 2'000'000LL;

    auto budgetEnd = std::chrono::steady_clock::now()
                       + std::chrono::nanoseconds (timeoutNs);
    for (;;)
    {
        const auto seen = hdr->replySeq.load (std::memory_order_acquire);
        if (seen == mySeq) break;
        // Fast crash detection: the child publishes kStateCrashed
        // when its handler trips before getting a chance to bump
        // replySeq. Without this check the parent would wait the
        // full futex deadline before noticing.
        if (hdr->state.load (std::memory_order_acquire) == kStateCrashed
            || readerExited.load (std::memory_order_acquire))
        {
            crashed.store (true, std::memory_order_release);
            return false;
        }

        const auto now = std::chrono::steady_clock::now();
        if (renderCancelled != nullptr && renderCancelled->load (std::memory_order_relaxed))
        {
            budgetEnd = std::min (budgetEnd, now + std::chrono::nanoseconds (kCancelledRenderNs));
            renderCancelled = nullptr;
        }
        if (now >= budgetEnd)
        {
            crashed.store (true, std::memory_order_release);
            return false;
        }
        const auto remainingNs = std::chrono::duration_cast<std::chrono::nanoseconds> (
                                     budgetEnd - now).count();
        const auto sliceDeadline = platform::deadlineFromNow (
            remainingNs < kLivenessSliceNs ? (long long) remainingNs : kLivenessSliceNs);

        // Pass the CURRENT replySeq as the "expected" value for the
        // signal wait. After a prior call's timeout, replySeq can be stuck
        // at an older value (e.g. mySeq-2); a hardcoded `mySeq-1`
        // would mismatch and cause the value-aware wait to spin-return
        // ValueChanged until the deadline. Reading the live value
        // makes the wait correctly block until the child actually
        // bumps replySeq.
        const auto r = [&]
        {
            const dusk::rt::ScopedBlockingAllowed wait { "sandbox: futex wait for the child's reply, bounded by the slice" };
            return replySignal.wait (&hdr->replySeq, seen, &sliceDeadline);
        }();
        if (r == platform::WaitResult::Error)
        {
            crashed.store (true, std::memory_order_release);
            return false;
        }
        // Timeout ends this slice only; the budget check at the top of the
        // loop owns the overall deadline. Awoken / ValueChanged /
        // Interrupted: re-loop and re-check.
    }

    deserialiseMidiOut();
    roundTrips.fetch_add (1, std::memory_order_relaxed);
    return true;
}

bool RemotePluginConnection::sendAndAwaitReply (OpCode op,
                                                  const void* payload,
                                                  std::uint32_t payloadLen,
                                                  ControlMsgHeader& hdrOut,
                                                  std::vector<std::uint8_t>& replyOut,
                                                  std::string& errorOut,
                                                  int timeoutMs)
{
    auto rpcLifetime = syncRpcGate.acquire();

    if (! platform::isValid (controlChannel)) { errorOut = "not connected"; return false; }

    std::unique_lock<std::mutex> lk (controlMutex);

    if (readerExited.load (std::memory_order_acquire))
    {
        errorOut = "reader thread has exited";
        return false;
    }

    // Clear the consumed/empty slot and publish the correlation ID before
    // writing. The reader drops any reply whose ID does not match this one,
    // including a late frame from a request that already timed out.
    replyReady.store (false, std::memory_order_relaxed);
    replyHeader  = {};
    replyPayload.clear();

    std::uint32_t requestId = nextControlRequestId++;
    if (requestId == 0)
        requestId = nextControlRequestId++;
    pendingControlRequestId = requestId;

    if (! sendControl (controlChannel, op, requestId, payload, payloadLen))
    {
        pendingControlRequestId = 0;
        errorOut = std::string ("control send failed: ") + std::strerror (errno);
        return false;
    }

    // A cancellable caller waits in slices so it observes the flag without the
    // canceller having to touch this connection; everyone else keeps the single
    // wait to the deadline and pays no extra wakeups.
    constexpr auto kCancelPollSlice = std::chrono::milliseconds (100);
    const bool cancellable = cancelFlag != nullptr;

    const auto deadline = std::chrono::steady_clock::now()
                            + std::chrono::milliseconds (timeoutMs);
    while (! replyReady.load (std::memory_order_acquire)
           && ! readerExited.load (std::memory_order_acquire))
    {
        if (cancellable && isCancelRequested())
        {
            pendingControlRequestId = 0;
            errorOut = "cancelled while waiting for a reply";
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        const auto sliceEnd = cancellable
                                ? std::min (deadline, now + kCancelPollSlice)
                                : deadline;
        if (replyCv.wait_until (lk, sliceEnd) == std::cv_status::timeout)
        {
            if (! replyReady.load (std::memory_order_acquire)
                && std::chrono::steady_clock::now() >= deadline)
            {
                pendingControlRequestId = 0;
                errorOut = "reply timeout";
                return false;
            }
        }
    }

    if (! replyReady.load (std::memory_order_acquire))
    {
        pendingControlRequestId = 0;
        errorOut = "reader thread exited before reply arrived";
        return false;
    }

    hdrOut   = replyHeader;
    replyOut = std::move (replyPayload);
    replyReady.store (false, std::memory_order_relaxed);
    pendingControlRequestId = 0;
    if (hdrOut.requestId != requestId)
    {
        errorOut = "reply request ID mismatch";
        return false;
    }
    if (hdrOut.op != (std::uint32_t) op)
    {
        errorOut = "reply opcode mismatch";
        return false;
    }
    // Park and lifecycle failures are terminal. An editor dispatch timeout
    // leaves audio running and latches only the wedged flag, which the next
    // clean reply clears.
    if (hdrOut.status == kControlStatusWorkerParkTimeout || hdrOut.status == kControlStatusLifecycleFailed)
        crashed.store (true, std::memory_order_release);
    else if (hdrOut.status == kControlStatusMessageThreadTimeout)
        messageThreadWedged.store (true, std::memory_order_release);
    else if (hdrOut.status == 0)
        messageThreadWedged.store (false, std::memory_order_release);
    return true;
}

bool RemotePluginConnection::ping (int timeoutMs, std::string& errorOut)
{
    ControlMsgHeader hdr {};
    std::vector<std::uint8_t> reply;
    if (! sendAndAwaitReply (OpCode::Ping, nullptr, 0, hdr, reply, errorOut, timeoutMs))
        return false;
    if (hdr.status != 0) { errorOut = "Ping reply status != 0"; return false; }
    if (! reply.empty()) { errorOut = "Ping reply payload size mismatch"; return false; }
    return true;
}

bool RemotePluginConnection::loadPlugin (const std::string& pluginDescriptionXml,
                                          double sampleRate, int blockSize,
                                          int& numInOut, int& numOutOut,
                                          int& latencyOut, bool& isInstrumentOut,
                                          std::string& errorOut)
{
    PrepareToPlayPayload header {};
    header.sampleRate = sampleRate;
    header.blockSize  = (std::int32_t) blockSize;
    header.reserved   = 0;

    std::vector<std::uint8_t> payload;
    payload.resize (sizeof (header) + pluginDescriptionXml.size());
    std::memcpy (payload.data(), &header, sizeof (header));
    std::memcpy (payload.data() + sizeof (header),
                  pluginDescriptionXml.data(), pluginDescriptionXml.size());

    ControlMsgHeader hdr {};
    std::vector<std::uint8_t> reply;
    if (! sendAndAwaitReply (OpCode::LoadPlugin,
                              payload.data(), (std::uint32_t) payload.size(),
                              hdr, reply, errorOut, 30000))
        return false;

    if (hdr.status != 0)
    {
        errorOut = reply.empty()
                     ? "LoadPlugin failed (no message)"
                     : std::string (reinterpret_cast<const char*> (reply.data()),
                                      reply.size());
        return false;
    }
    if (reply.size() != sizeof (LoadPluginReply))
    {
        errorOut = "LoadPlugin reply size mismatch";
        return false;
    }
    LoadPluginReply r {};
    std::memcpy (&r, reply.data(), sizeof (r));
    numInOut    = r.numInChans;
    numOutOut   = r.numOutChans;
    latencyOut  = r.latencySamples;
    isInstrumentOut = r.isInstrument != 0;
    return true;
}

bool RemotePluginConnection::prepareToPlay (double sampleRate, int blockSize,
                                              std::string& errorOut)
{
    PrepareToPlayPayload p {};
    p.sampleRate = sampleRate;
    p.blockSize  = (std::int32_t) blockSize;
    ControlMsgHeader hdr {};
    std::vector<std::uint8_t> reply;
    if (! sendAndAwaitReply (OpCode::PrepareToPlay, &p, sizeof (p),
                               hdr, reply, errorOut, 10000))
        return false;
    if (hdr.status != 0) { errorOut = "PrepareToPlay status != 0"; return false; }
    if (! reply.empty()) { errorOut = "PrepareToPlay reply payload size mismatch"; return false; }
    return true;
}

bool RemotePluginConnection::release (std::string& errorOut)
{
    ControlMsgHeader hdr {};
    std::vector<std::uint8_t> reply;
    if (! sendAndAwaitReply (OpCode::Release, nullptr, 0,
                               hdr, reply, errorOut, 5000))
        return false;
    if (hdr.status != 0) { errorOut = "Release status != 0"; return false; }
    if (! reply.empty()) { errorOut = "Release reply payload size mismatch"; return false; }
    return true;
}

bool RemotePluginConnection::getState (std::vector<std::uint8_t>& blobOut,
                                         std::string& errorOut,
                                         std::uint64_t* stateRevisionOut)
{
    ControlMsgHeader hdr {};
    std::vector<std::uint8_t> reply;
    if (! sendAndAwaitReply (OpCode::GetState, nullptr, 0,
                               hdr, reply, errorOut, 30000))
        return false;
    if (hdr.status != 0) { errorOut = "GetState status != 0"; return false; }
    if (reply.size() != sizeof (GetStateReply))
    {
        errorOut = "GetState reply size mismatch";
        return false;
    }
    GetStateReply r {};
    std::memcpy (&r, reply.data(), sizeof (r));
    if (r.stateBytes > kStateBytes) { errorOut = "state blob exceeds staging area"; return false; }
    blobOut.assign (
        reinterpret_cast<const std::uint8_t*> (shm.data()) + kStateOffset,
        reinterpret_cast<const std::uint8_t*> (shm.data()) + kStateOffset + r.stateBytes);
    if (stateRevisionOut != nullptr) *stateRevisionOut = r.stateRevision;
    return true;
}

bool RemotePluginConnection::setState (const std::uint8_t* data, std::size_t size,
                                         std::string& errorOut)
{
    if (size > kStateBytes)
    {
        errorOut = "state blob exceeds staging area";
        return false;
    }
    std::memcpy (static_cast<char*> (shm.data()) + kStateOffset, data, size);
    const std::uint32_t sz = (std::uint32_t) size;
    ControlMsgHeader hdr {};
    std::vector<std::uint8_t> reply;
    if (! sendAndAwaitReply (OpCode::SetState, &sz, sizeof (sz),
                               hdr, reply, errorOut, 30000))
        return false;
    if (hdr.status != 0) { errorOut = "SetState status != 0"; return false; }
    if (! reply.empty()) { errorOut = "SetState reply payload size mismatch"; return false; }
    return true;
}

bool RemotePluginConnection::showEditor (std::uint64_t& windowIdOut,
                                            int& widthOut, int& heightOut,
                                            std::string& errorOut)
{
    windowIdOut = 0; widthOut = 0; heightOut = 0;
    ControlMsgHeader hdr {};
    std::vector<std::uint8_t> reply;
    if (! sendAndAwaitReply (OpCode::ShowEditor, nullptr, 0,
                               hdr, reply, errorOut, 10000))
        return false;
    if (hdr.status != 0) { errorOut = "ShowEditor status != 0"; return false; }
    if (reply.size() != sizeof (ShowEditorReply))
    {
        errorOut = "ShowEditor reply size mismatch";
        return false;
    }
    ShowEditorReply r {};
    std::memcpy (&r, reply.data(), sizeof (r));
    windowIdOut = r.windowId;
    widthOut    = (int) r.width;
    heightOut   = (int) r.height;
    return true;
}

bool RemotePluginConnection::hideEditor (std::string& errorOut, int timeoutMs)
{
    ControlMsgHeader hdr {};
    std::vector<std::uint8_t> reply;
    if (! sendAndAwaitReply (OpCode::HideEditor, nullptr, 0,
                               hdr, reply, errorOut, timeoutMs))
        return false;
    if (hdr.status != 0) { errorOut = "HideEditor status != 0"; return false; }
    if (! reply.empty()) { errorOut = "HideEditor reply payload size mismatch"; return false; }
    return true;
}

bool RemotePluginConnection::resizeEditor (int width, int height, std::string& errorOut)
{
    ResizeEditorPayload p {};
    p.width  = (std::int32_t) width;
    p.height = (std::int32_t) height;
    ControlMsgHeader hdr {};
    std::vector<std::uint8_t> reply;
    if (! sendAndAwaitReply (OpCode::ResizeEditor, &p, sizeof (p),
                               hdr, reply, errorOut, 5000))
        return false;
    if (hdr.status != 0) { errorOut = "ResizeEditor status != 0"; return false; }
    if (! reply.empty()) { errorOut = "ResizeEditor reply payload size mismatch"; return false; }
    return true;
}

// --- Parameter mirror (3c-3a) -------------------------------------------

bool RemotePluginConnection::setRemoteParam (int paramIndex, float value01) noexcept
{
    if (! platform::isValid (controlChannel)) return false;
    if (paramIndex < 0) return false;

    SetParamPayload p {};
    p.paramIndex = (std::uint32_t) paramIndex;
    p.value      = std::min (1.0f, std::max (0.0f, value01));

    std::lock_guard<std::mutex> lk (controlMutex);
    if (readerExited.load (std::memory_order_acquire)) return false;
    // Fire-and-forget: child suppresses the reply for SetParam (per
    // PluginIpc.h opcode contract), so we do not wait on replyCv.
    return sendControl (controlChannel, OpCode::SetParam, 0, &p, sizeof (p));
}

void RemotePluginConnection::setParamChangedSink (ParamChangedSink sink)
{
    // Mutate the shared SinkState under its own mutex (independent of
    // controlMutex - that one guards the reply-correlation queue only).
    std::lock_guard<std::mutex> lk (sinkState_->mutex);
    sinkState_->sink = std::move (sink);
}

// --- Reader-thread infrastructure ---------------------------------------

void RemotePluginConnection::startReaderThread()
{
    if (readerStarted) return;
    readerExited.store (false, std::memory_order_release);
    readerThread = std::thread ([this] { dusk::setCurrentThreadName ("DuskOopReader"); readerLoop(); });
    readerStarted = true;
}

void RemotePluginConnection::stopReaderThread() noexcept
{
    if (! readerStarted) return;
    // Wake any sender currently blocked on replyCv first.
    {
        std::lock_guard<std::mutex> lk (controlMutex);
        readerExited.store (true, std::memory_order_release);
        replyCv.notify_all();
    }
    // 3c-4: explicitly wake the reader thread. Before this call the
    // reader could be sitting in a blocking readExact even after the
    // child terminated - on Windows the close-during-blocking-ReadFile
    // race left the reader stuck until the kernel finished tearing
    // down the IRP, sometimes seconds. Now CancelIoEx (Win) /
    // shutdown(SHUT_RD) (POSIX) returns the reader from its syscall
    // in O(microseconds) so the join below completes promptly.
    wakeReaderForShutdown (controlChannel);
    if (readerThread.joinable())
        readerThread.join();
    readerStarted = false;
}

void RemotePluginConnection::readerLoop()
{
    while (! readerExited.load (std::memory_order_acquire))
    {
        ControlMsgHeader hdr {};
        if (! platform::readExact (controlChannel, &hdr, sizeof (hdr)))
            break;  // EOF / peer closed / EBADF on disconnect

        if (hdr.payloadLen > kMaxControlPayload)
            break;  // corrupt/hostile header - refuse the alloc, drop the link

        // Header self-consistency: both writers set totalLen = sizeof(hdr) +
        // payloadLen, so a mismatch is a framing bug / corruption - drop the link.
        if (hdr.totalLen != (std::uint32_t) sizeof (hdr) + hdr.payloadLen)
            break;

        std::vector<std::uint8_t> payload (hdr.payloadLen);
        if (hdr.payloadLen > 0
            && ! platform::readExact (controlChannel, payload.data(), hdr.payloadLen))
            break;

        if (hdr.op == (std::uint32_t) OpCode::ParamChangedFromChild)
        {
            // Async push from child. Marshal to the message thread via
            // dusk::callAsync - never invoke the sink directly here (we're
            // on the reader thread, sink callers may touch UI / JUCE
            // listener state).
            //
            // Lifetime: capture the SinkState shared_ptr BY VALUE. The
            // lambda no longer references `this`, so if the parent's
            // RemotePluginConnection is destroyed before this lambda
            // dispatches (e.g. PluginSlot::unload tears down the
            // connection between read and message-loop tick), the
            // shared_ptr keeps the SinkState alive until the lambda
            // runs + the last reference drops. No UAF on controlMutex
            // or paramChangedSink_.
            if (payload.size() == sizeof (ParamChangedPayload))
            {
                ParamChangedPayload p {};
                std::memcpy (&p, payload.data(), sizeof (p));
                auto state = sinkState_;
                dusk::callAsync ([state, p]
                {
                    ParamChangedSink localSink;
                    {
                        std::lock_guard<std::mutex> lk (state->mutex);
                        localSink = state->sink;
                    }
                    if (localSink)
                        localSink ((int) p.paramIndex, p.value, p.sequenceNumber);
                });
            }
            continue;
        }

        // Anything else is a sync-RPC reply. A timed-out request can reply
        // after its caller has started a newer RPC, so only publish a frame
        // carrying the currently pending request ID.
        std::lock_guard<std::mutex> lk (controlMutex);
        if (pendingControlRequestId == 0
            || hdr.requestId != pendingControlRequestId)
            continue;
        if (replyReady.load (std::memory_order_relaxed))
            std::fprintf (stderr,
                          "[Dusk Studio/RemotePluginConnection] reader: "
                          "dropping unread reply slot (op=%u) - caller "
                          "did not consume the previous reply.\n",
                          (unsigned) replyHeader.op);
        replyHeader = hdr;
        replyPayload = std::move (payload);
        replyReady.store (true, std::memory_order_release);
        replyCv.notify_all();
    }

    // Exiting - either peer-closed (child terminated) or disconnect
    // explicitly requested. Wake any sender waiting on replyCv so it
    // returns with an error rather than blocking forever.
    std::lock_guard<std::mutex> lk (controlMutex);
    readerExited.store (true, std::memory_order_release);
    replyCv.notify_all();
}

std::uint64_t RemotePluginConnection::stateRevision() const noexcept
{
    if (shm.isMapped())
        return noteStateRevision (headerOf (shm.data())->stateRevision.load (std::memory_order_acquire));
    return observedStateRevision.load (std::memory_order_acquire);
}

std::uint64_t RemotePluginConnection::noteStateRevision (std::uint64_t seen) const noexcept
{
    auto observed = observedStateRevision.load (std::memory_order_acquire);
    while (seen > observed
           && ! observedStateRevision.compare_exchange_weak (observed, seen,
                                                              std::memory_order_acq_rel,
                                                              std::memory_order_acquire))
    {
    }
    return std::max (seen, observed);
}

bool RemotePluginConnection::pollReaper() noexcept
{
    if (! child.isAlive()) return false;
    if (! child.pollExit()) return false;
    crashed.store (true, std::memory_order_release);
    return true;
}

void RemotePluginConnection::disconnect()
{
    // Order matters:
    //   1. Signal SHM teardown + ask the child to exit. The child's
    //      sockThread closes its socket end on the way out, which makes
    //      our reader's readExact return false.
    //   2. stopReaderThread joins after readerExited/replyCv have been
    //      published - any sender currently in CV wait wakes up and
    //      returns with an error.
    //   3. Close our half of the control channel.
    //   4. shm.close drops the mmap.
    //
    // Closing the channel BEFORE joining the reader is the standard
    // race: on Linux closing the fd while another thread is mid-read
    // returns EBADF and the read fails (well-defined since 2.6.31).
    // On macOS the close-during-blocking-read behaviour is the same;
    // on Windows the equivalent is CancelIoEx - out of scope for
    // 3c-3a but documented as a 3c-4 hardening item.
    if (child.isAlive())
    {
        if (shm.isMapped())
        {
            auto* hdr = headerOf (shm.data());
            hdr->state.store (kStateTeardown, std::memory_order_release);
            commandSignal.wake (&hdr->cmdSeq);
        }
        child.terminate (500);
    }
    stopReaderThread();
    platform::closeHandle (controlChannel);
    (void) stateRevision();
    shm.close();
    commandSignal.close();
    replySignal.close();
}

} // namespace duskstudio::ipc
