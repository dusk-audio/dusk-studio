#include "DeviceManager.h"
#include "DeviceStateBlob.h"
#include "IODeviceCallback.h"

#include "../../foundation/MessageThread.h"
#include "../../foundation/ScopedNoDenormals.h"

// Both native backends implement the dusk device interfaces directly and
// register without adapters. Gated so a build with neither backend (the
// narrow-link test target) compiles this TU standalone.
#if defined(DUSKSTUDIO_HAS_PIPEWIRE)
 #include "../pipewire/PipeWireAudioIODeviceType.h"
#endif
#if defined(DUSKSTUDIO_HAS_ALSA)
 #include "../alsa/AlsaAudioIODeviceType.h"
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace duskstudio::device
{
namespace
{
enum class SetupOrigin { transient, userChoice, session };

// Rate defaulting when a setup carries 0: prefer 48k, then 44.1k, then the
// largest listed rate at or above 44.1k, then the max available. Re-derived
// contract (JUCE prefers the 44.1-48k band), pinned by the mock tests.
double chooseSampleRate (const std::vector<double>& rates)
{
    auto listed = [&rates] (double r)
    {
        for (double x : rates) if (std::abs (x - r) < 1.0) return true;
        return false;
    };
    if (listed (48000.0)) return 48000.0;
    if (listed (44100.0)) return 44100.0;

    double best = 0.0;
    for (double x : rates) if (x >= 44100.0 && x > best) best = x;   // largest listed >= 44.1k
    if (best > 0.0) return best;

    for (double x : rates) if (x > best) best = x;                   // max available
    return best > 0.0 ? best : 44100.0;
}

// Equality for the setSetup short-circuit. Sample rate goes through a tolerance
// rather than == (the discrete rates never sit within it, so it is exact in
// practice while sidestepping a float-equality comparison).
bool sameSetup (const DeviceSetup& a, const DeviceSetup& b) noexcept
{
    return a.outputDeviceName == b.outputDeviceName
        && a.inputDeviceName  == b.inputDeviceName
        && std::abs (a.sampleRate - b.sampleRate) < 1e-6
        && a.bufferSize == b.bufferSize
        && a.inputChannels  == b.inputChannels
        && a.outputChannels == b.outputChannels
        && a.useDefaultInputChannels  == b.useDefaultInputChannels
        && a.useDefaultOutputChannels == b.useDefaultOutputChannels;
}

// The single IODeviceCallback handed to IODevice::start. Fans the device's RT
// blocks out to the registered engine callbacks (list size 1 in practice; the
// N-callback path is retained but uses pre-sized scratch, never resizing in the
// callback).
class CallbackFanout final : public IODeviceCallback
{
public:
    explicit CallbackFanout (std::atomic<bool>* pending) : deviceChangePending (pending)
    {
        activeCallbacks = std::make_unique<CallbackSnapshot>();
        publishedCallbacks.store (activeCallbacks.get(), std::memory_order_seq_cst);
    }

    void audioDeviceIOCallback (const float* const* in, int numIn,
                                float* const* out, int numOut, int numSamples,
                                const CallbackContext& ctx) override
    {
        const dusk::audio::ScopedNoDenormals noDenormals;
        if (numSamples == 0) return;

        const SnapshotLease lease (*this);
        const auto& callbacks = lease->callbacks;

        if (callbacks.empty())
        {
            for (int ch = 0; ch < numOut; ++ch)
                if (out[ch] != nullptr) std::fill (out[ch], out[ch] + numSamples, 0.0f);
            return;
        }

        // The first client writes the device output buffers directly.
        callbacks[0]->audioDeviceIOCallback (in, numIn, out, numOut, numSamples, ctx);
        if (callbacks.size() == 1) return;

        // Defensive: an over-quantum or over-channel block can't be summed into
        // the pre-sized scratch. callbacks[0] already ran; skip the summed extras
        // rather than allocate (PipeWire's over-quantum guard already drops those
        // cycles, so this is belt-and-braces).
        if ((std::size_t) numOut > scratchPtrs.size()
            || (std::size_t) numOut * (std::size_t) numSamples > scratch.size())
            return;

        for (std::size_t c = 1; c < callbacks.size(); ++c)
        {
            for (int ch = 0; ch < numOut; ++ch)
                scratchPtrs[(std::size_t) ch] = scratch.data() + (std::size_t) ch * (std::size_t) numSamples;

            callbacks[c]->audioDeviceIOCallback (in, numIn, scratchPtrs.data(), numOut, numSamples, ctx);

            for (int ch = 0; ch < numOut; ++ch)
                if (out[ch] != nullptr)
                    for (int s = 0; s < numSamples; ++s)
                        out[ch][s] += scratchPtrs[(std::size_t) ch][s];
        }
    }

    void audioDeviceAboutToStart (IODevice* device) override
    {
        // Synchronous counterpart to the change-broadcast clear: a device that
        // starts and is pulled again before the (async) broadcast lands would
        // otherwise leave the flag set with no live device to clear it.
        deviceChangePending->store (false, std::memory_order_release);

        const int outCh = std::max (0, (int) device->getOutputChannelNames().size());
        const int bufSz = std::max (0, device->getCurrentBufferSizeSamples());
        scratch.assign ((std::size_t) outCh * (std::size_t) bufSz, 0.0f);
        scratchPtrs.assign ((std::size_t) outCh, nullptr);

        const SnapshotLease lease (*this);
        for (auto* cb : lease->callbacks) cb->audioDeviceAboutToStart (device);
    }

    void audioDeviceStopped() override
    {
        const SnapshotLease lease (*this);
        for (auto* cb : lease->callbacks) cb->audioDeviceStopped();
    }

    void audioDeviceError (const std::string& message) override
    {
        const SnapshotLease lease (*this);
        for (auto* cb : lease->callbacks) cb->audioDeviceError (message);
    }

    bool contains (const IODeviceCallback* callback) const
    {
        const auto& callbacks = activeCallbacks->callbacks;
        return std::find (callbacks.begin(), callbacks.end(), callback) != callbacks.end();
    }

    bool add (IODeviceCallback* callback)
    {
        if (contains (callback)) return false;
        auto callbacks = activeCallbacks->callbacks;
        callbacks.push_back (callback);
        publish (std::make_unique<CallbackSnapshot> (std::move (callbacks)));
        return true;
    }

    bool remove (IODeviceCallback* callback)
    {
        auto callbacks = activeCallbacks->callbacks;
        const auto it = std::find (callbacks.begin(), callbacks.end(), callback);
        if (it == callbacks.end()) return false;
        callbacks.erase (it);
        publish (std::make_unique<CallbackSnapshot> (std::move (callbacks)));
        return true;
    }

private:
    struct CallbackSnapshot
    {
        CallbackSnapshot() = default;
        explicit CallbackSnapshot (std::vector<IODeviceCallback*> value)
            : callbacks (std::move (value)) {}

        std::vector<IODeviceCallback*> callbacks;
        std::atomic<std::uint32_t> readers { 0 };
    };

    class SnapshotLease
    {
    public:
        explicit SnapshotLease (CallbackFanout& owner) noexcept
        {
            owner.acquiringReaders.fetch_add (1, std::memory_order_seq_cst);
            snapshot = owner.publishedCallbacks.load (std::memory_order_seq_cst);
            snapshot->readers.fetch_add (1, std::memory_order_seq_cst);
            owner.acquiringReaders.fetch_sub (1, std::memory_order_seq_cst);
        }

        ~SnapshotLease()
        {
            snapshot->readers.fetch_sub (1, std::memory_order_seq_cst);
        }

        SnapshotLease (const SnapshotLease&) = delete;
        SnapshotLease& operator= (const SnapshotLease&) = delete;

        CallbackSnapshot* operator->() const noexcept { return snapshot; }

    private:
        CallbackSnapshot* snapshot = nullptr;
    };

    void publish (std::unique_ptr<CallbackSnapshot> callbacks)
    {
        auto retired = std::move (activeCallbacks);
        activeCallbacks = std::move (callbacks);
        publishedCallbacks.store (activeCallbacks.get(), std::memory_order_seq_cst);

        while (acquiringReaders.load (std::memory_order_seq_cst) != 0)
            std::this_thread::yield();
        while (retired->readers.load (std::memory_order_seq_cst) != 0)
            std::this_thread::yield();
    }

    static_assert (std::atomic<CallbackSnapshot*>::is_always_lock_free);
    static_assert (std::atomic<std::uint32_t>::is_always_lock_free);

    std::unique_ptr<CallbackSnapshot> activeCallbacks;
    std::atomic<CallbackSnapshot*> publishedCallbacks { nullptr };
    std::atomic<std::uint32_t> acquiringReaders { 0 };
    std::atomic<bool>* deviceChangePending;
    std::vector<float>  scratch;     // planar, numOutputChannels x bufferSize
    std::vector<float*> scratchPtrs; // one entry per output channel
};

} // namespace

struct DeviceManager::Impl : private dusk::Timer
{
    // Channel counts the app asks for (the initialise(16, 2) arguments); default
    // channel masks take the first min(needed, deviceChannels) channels.
    int numInputChannelsNeeded  = 0;
    int numOutputChannelsNeeded = 0;

    std::vector<std::unique_ptr<IODeviceType>> types;   // stable pointers for the selector
    IODeviceType*              currentType = nullptr;   // points into `types`
    std::shared_ptr<IODevice>  currentDevice;
    DeviceSetup                currentSetup;             // effective setup as applied

    // The user's chosen configuration, empty until an explicit pick (or a
    // restored blob seeds it). getStateBlob() serialises this; the engine only
    // persists it when a device is live, so a first-launch default never freezes.
    std::optional<DeviceStateBlob> lastExplicitSettings;

    // Set by a deliberate device-type / setup change / close, cleared once a
    // device starts. See DeviceManager::isDeviceChangePending.
    std::atomic<bool> deviceChangePending { false };
    std::shared_ptr<std::atomic<bool>> alive { std::make_shared<std::atomic<bool>> (true) };
    CallbackFanout fanout { &deviceChangePending };

    std::map<void*, std::function<void()>> listeners;
    std::atomic<bool> broadcastPending { false };
    bool backendsRegistered = false;
    DeviceClock announcedClock;   // the moved clock the listeners last heard of

    ~Impl() override
    {
        stopTimer();
        // Pending async broadcasts must not touch this after teardown (the
        // message pump can outlive the manager during shutdown). Flip the latch
        // first, then stop + close the device so any still-registered client
        // gets its audioDeviceStopped. Never fire listeners or callAsync here.
        alive->store (false, std::memory_order_release);
        if (currentDevice != nullptr)
        {
            currentDevice->stop();
            currentDevice->close();
            currentDevice.reset();
        }
        listeners.clear();
    }

    void timerCallback() override
    {
        if (currentDevice != nullptr && currentDevice->isOpen())
        {
            const auto moved = currentDevice->getMovedClock();
            if (moved.bufferSize != announcedClock.bufferSize
                || std::abs (moved.sampleRate - announcedClock.sampleRate) > 0.5)
            {
                announcedClock = moved;
                if (moved.isSet()) broadcast();
            }
            return;
        }
        stopTimer();
        if (currentDevice == nullptr) return;

        // Retire before notifying clients: a stopped callback may select a new device.
        auto lostDevice = std::move (currentDevice);
        lostDevice->stop();
        lostDevice->close();
        broadcast();
    }

    void registerBackends()
    {
        if (backendsRegistered) return;
        backendsRegistered = true;
        // Preference order preserved from the wrapped manager: PipeWire first,
        // ALSA second (the default pick lands on the first type that enumerates
        // devices).
       #if defined(DUSKSTUDIO_HAS_PIPEWIRE)
        types.push_back (std::make_unique<PipeWireAudioIODeviceType>());
       #endif
       #if defined(DUSKSTUDIO_HAS_ALSA)
        types.push_back (std::make_unique<AlsaAudioIODeviceType>());
       #endif
        for (auto& t : types) t->scanForDevices();
    }

    IODeviceType* findType (const std::string& name)
    {
        for (auto& t : types)
            if (t->getTypeName() == name) return t.get();
        return nullptr;
    }

    IODeviceType* firstTypeWithDevices()
    {
        for (auto& t : types)
        {
            t->scanForDevices();
            if (! t->getDeviceNames (false).empty() || ! t->getDeviceNames (true).empty())
                return t.get();
        }
        return types.empty() ? nullptr : types.front().get();
    }

    // The type's default output/input device with default channel masks and
    // backend-default rate/buffer.
    DeviceSetup defaultSetupFor (IODeviceType* type)
    {
        DeviceSetup s;
        if (type == nullptr) return s;
        type->scanForDevices();
        const auto outNames = type->getDeviceNames (false);
        const auto inNames  = type->getDeviceNames (true);
        const int outIdx = type->getDefaultDeviceIndex (false);
        const int inIdx  = type->getDefaultDeviceIndex (true);
        if (outIdx >= 0 && outIdx < (int) outNames.size())
            s.outputDeviceName = outNames[(std::size_t) outIdx];
        if (numInputChannelsNeeded > 0 && inIdx >= 0 && inIdx < (int) inNames.size())
            s.inputDeviceName = inNames[(std::size_t) inIdx];
        s.useDefaultInputChannels  = true;
        s.useDefaultOutputChannels = true;
        s.sampleRate = 0.0;
        s.bufferSize = 0;
        return s;
    }

    // The running setup with the rate and block size the user chose, where a
    // graph runs the device at others. Those are what a pick is compared with
    // and what a request that changes something else has to carry.
    DeviceSetup chosenSetup() const
    {
        DeviceSetup s = currentSetup;
        if (lastExplicitSettings && currentType != nullptr && currentType->clockSetByGraph()
            && lastExplicitSettings->deviceType == currentType->getTypeName()
            && lastExplicitSettings->setup.outputDeviceName == s.outputDeviceName
            && lastExplicitSettings->setup.inputDeviceName == s.inputDeviceName)
        {
            if (lastExplicitSettings->setup.sampleRate > 0.0)
                s.sampleRate = lastExplicitSettings->setup.sampleRate;
            if (lastExplicitSettings->setup.bufferSize > 0)
                s.bufferSize = lastExplicitSettings->setup.bufferSize;
        }
        return s;
    }

    std::string changeSetup (const DeviceSetup& setup, SetupOrigin origin)
    {
        if (currentDevice != nullptr && currentDevice->isOpen())
        {
            if (origin == SetupOrigin::userChoice)
            {
                if (sameSetup (setup, chosenSetup()))
                    return {};
                // The device already runs what was picked, under a graph held
                // at a clock other than the saved one: only what is saved moves.
                if (sameSetup (setup, currentSetup))
                {
                    lastExplicitSettings->setup = currentSetup;
                    broadcast();
                    return {};
                }
            }
            else if (sameSetup (setup, currentSetup))
            {
                return {};
            }
        }

        deviceChangePending.store (true, std::memory_order_release);
        return openDeviceFromSetup (setup, origin);
    }

    std::string openDeviceFromSetup (const DeviceSetup& requested, SetupOrigin origin)
    {
        if (currentDevice != nullptr)
        {
            currentDevice->stop();     // fan-out delivers audioDeviceStopped
            currentDevice->close();
            currentDevice.reset();
        }
        if (currentType == nullptr) return "No audio device type selected";

        auto dev = currentType->createDevice (requested.outputDeviceName, requested.inputDeviceName);
        if (! dev) return "Could not create audio device";

        // Never ask a device for channels it does not list, default or named:
        // a backend that reports the mask it was handed would otherwise claim
        // them as active, and the engine arms tracks against that width.
        const int deviceIns  = (int) dev->getInputChannelNames().size();
        const int deviceOuts = (int) dev->getOutputChannelNames().size();
        ChannelSet inMask, outMask;
        if (requested.useDefaultInputChannels)
            inMask.setRange (0, std::min (numInputChannelsNeeded, deviceIns), true);
        else
            inMask = clampToChannelCount (requested.inputChannels, deviceIns);
        if (requested.useDefaultOutputChannels)
            outMask.setRange (0, std::min (numOutputChannelsNeeded, deviceOuts), true);
        else
            outMask = clampToChannelCount (requested.outputChannels, deviceOuts);

        double rate = requested.sampleRate;
        if (rate <= 0.0) rate = chooseSampleRate (dev->getAvailableSampleRates());
        int buf = requested.bufferSize;
        if (buf <= 0) buf = dev->getDefaultBufferSize();

        const std::string err = dev->open (inMask, outMask, rate, buf);
        if (! err.empty()) { dev->close(); return err; }

        currentDevice = std::move (dev);
        announcedClock = {};

        // Effective setup as applied (a backend may round rate/buffer or clamp
        // channels); keep the requested useDefault flags.
        currentSetup = requested;
        currentSetup.inputChannels  = currentDevice->getActiveInputChannels();
        currentSetup.outputChannels = currentDevice->getActiveOutputChannels();
        currentSetup.sampleRate = currentDevice->getCurrentSampleRate();
        currentSetup.bufferSize = currentDevice->getCurrentBufferSizeSamples();

        // start() synchronously drives audioDeviceAboutToStart, clearing
        // deviceChangePending and sizing the fan-out scratch. It also adopts a
        // clock the device moved to since open(), so the two are read again.
        currentDevice->start (&fanout);
        currentSetup.sampleRate = currentDevice->getCurrentSampleRate();
        currentSetup.bufferSize = currentDevice->getCurrentBufferSizeSamples();
        startTimerHz (30);

        const bool graphClock = currentType->clockSetByGraph();
        const bool rateMatches = std::abs (currentSetup.sampleRate - requested.sampleRate) <= 0.5;
        if (origin == SetupOrigin::userChoice || (origin == SetupOrigin::session && (! graphClock || rateMatches)))
        {
            DeviceStateBlob b;
            b.deviceType = currentType->getTypeName();
            b.setup      = currentSetup;
            // The graph decides what runs; what was asked of the device is the
            // choice. Callers build a request from getChosenSetup, so a field
            // they left alone carries the earlier choice, not the graph's clock.
            if (graphClock)
            {
                b.setup.sampleRate = rate;
                b.setup.bufferSize = buf;
            }
            lastExplicitSettings = b;
        }

        broadcast();
        return {};
    }

    // The device stays open: only the stream restarts, so the graph keeps our
    // node and its links, and nothing reads this as a disconnection.
    bool followDeviceClock (const DeviceClock& expected)
    {
        if (currentDevice == nullptr || ! currentDevice->isPlaying()) return false;
        const auto moved = currentDevice->getMovedClock();
        if (! moved.isSet() || moved.bufferSize != expected.bufferSize
            || std::abs (moved.sampleRate - expected.sampleRate) > 0.5)
            return false;

        // Lifecycle callbacks may close or replace the selected device.
        const auto restarting = currentDevice;
        restarting->stop();
        if (currentDevice != restarting) return false;
        restarting->start (&fanout);
        if (currentDevice != restarting) return false;
        currentSetup.sampleRate = restarting->getCurrentSampleRate();
        currentSetup.bufferSize = restarting->getCurrentBufferSizeSamples();
        announcedClock = {};
        broadcast();
        return true;
    }

    void broadcast()
    {
        // Coalesced + async on the message thread, replicating the JUCE
        // ChangeBroadcaster timing onDeviceManagerChanged's defer logic expects.
        if (broadcastPending.exchange (true, std::memory_order_acq_rel)) return;
        auto keepAlive = alive;
        const bool queued = dusk::callAsync ([this, keepAlive]
        {
            if (! keepAlive->load (std::memory_order_acquire)) return;
            broadcastPending.store (false, std::memory_order_release);
            // A live device means the deliberate change that closed the previous
            // one has landed.
            if (currentDevice != nullptr)
                deviceChangePending.store (false, std::memory_order_release);
            fireListeners();
        });
        if (! queued) broadcastPending.store (false, std::memory_order_release);
    }

    void fireListeners()
    {
        // Snapshot the owner keys, not the closures: a listener may add or remove
        // subscribers (e.g. the settings UI relays out). Re-check each owner
        // against the live map and pull its current callback before calling; copy
        // that callback so an owner removing itself mid-call is safe.
        std::vector<void*> owners;
        owners.reserve (listeners.size());
        for (auto& entry : listeners)
            owners.push_back (entry.first);
        for (auto* owner : owners)
        {
            auto it = listeners.find (owner);
            if (it == listeners.end()) continue;
            auto cb = it->second;
            if (cb) cb();
        }
    }

    void addCallback (IODeviceCallback* cb)
    {
        if (cb == nullptr) return;
        if (fanout.contains (cb)) return;
        // Prime the newcomer BEFORE inserting (JUCE's order): a first block must
        // not hit an engine that hasn't seen aboutToStart.
        if (currentDevice != nullptr && currentDevice->isPlaying())
            cb->audioDeviceAboutToStart (currentDevice.get());

        fanout.add (cb);
    }

    void removeCallback (IODeviceCallback* cb)
    {
        if (cb == nullptr) return;
        // Symmetric with addCallback's prime gate: only a callback that saw
        // aboutToStart (device live AND playing) gets a matching stopped, so a
        // self-stopped device is never stopped a second time on removal.
        const bool wasRegistered = fanout.remove (cb);
        const bool needsStop = wasRegistered
                            && currentDevice != nullptr
                            && currentDevice->isPlaying();
        if (needsStop) cb->audioDeviceStopped();
    }
};

DeviceManager::DeviceManager() : impl (std::make_unique<Impl>()) {}
DeviceManager::~DeviceManager() = default;

std::vector<IODeviceType*> DeviceManager::getAvailableDeviceTypes()
{
    impl->registerBackends();
    std::vector<IODeviceType*> out;
    out.reserve (impl->types.size());
    for (auto& t : impl->types)
        out.push_back (t.get());
    return out;
}

void DeviceManager::scanAllDeviceTypes()
{
    impl->registerBackends();
    for (auto& t : impl->types)
        t->scanForDevices();
}

std::string DeviceManager::initialise (int numInputChannels, int numOutputChannels,
                                       const std::string& savedState, bool selectDefaultOnFailure)
{
    impl->registerBackends();
    impl->numInputChannelsNeeded  = numInputChannels;
    impl->numOutputChannelsNeeded = numOutputChannels;

    // Seed lastExplicitSettings from a parsed blob so a restored selection
    // round-trips without a re-pick (an unparseable/empty blob behaves as a
    // fresh machine, leaving it empty).
    std::optional<DeviceStateBlob> saved = DeviceStateBlob::parse (savedState);
    if (saved) impl->lastExplicitSettings = saved;

    IODeviceType* type = nullptr;
    if (saved && ! saved->deviceType.empty())
        type = impl->findType (saved->deviceType);
    if (type == nullptr)
        type = impl->firstTypeWithDevices();
    if (type == nullptr)
        return "No audio device types available";
    impl->currentType = type;

    const bool usedSaved = saved.has_value();
    const DeviceSetup setup = usedSaved ? saved->setup : impl->defaultSetupFor (type);

    // lastExplicitSettings is already seeded, or empty for a fresh machine.
    std::string err = impl->openDeviceFromSetup (setup, SetupOrigin::transient);
    if (err.empty()) return {};
    if (! selectDefaultOnFailure) return err;
    if (! usedSaved) return err;   // the first attempt was already the default

    // Fallback: open the type's default device WITHOUT clobbering
    // lastExplicitSettings, so the saved intent survives a busy device (the
    // engine's DeviceFallbackMessage + deviceIdentityFromState depend on it).
    return impl->openDeviceFromSetup (impl->defaultSetupFor (type), SetupOrigin::transient);
}

std::string DeviceManager::getStateBlob() const
{
    if (! impl->lastExplicitSettings) return {};
    return impl->lastExplicitSettings->toJson();
}

IODevice* DeviceManager::getCurrentDevice() { return impl->currentDevice.get(); }

IODeviceType* DeviceManager::getCurrentDeviceType() { return impl->currentType; }

void DeviceManager::setCurrentDeviceType (const std::string& typeName, bool /*treatAsChosen*/)
{
    // Only arm for a request that will actually move: an unknown name or the
    // already-current type closes nothing and broadcasts nothing, and arming
    // those would strand the flag while a device is still live.
    const bool differsFromCurrent = impl->currentType == nullptr
                                  || impl->currentType->getTypeName() != typeName;
    IODeviceType* target = differsFromCurrent ? impl->findType (typeName) : nullptr;
    if (target == nullptr) return;

    impl->deviceChangePending.store (true, std::memory_order_release);

    // Close the current device (fan-out delivers audioDeviceStopped); leave the
    // device null until the user picks an interface from the new type's list -
    // documented app contract, and the H5 detector's assumption. Do not auto-open.
    if (impl->currentDevice != nullptr)
    {
        impl->currentDevice->stop();
        impl->currentDevice->close();
        impl->currentDevice.reset();
    }
    impl->currentType = target;
    // Nothing is selected on the new type yet, so drop the old type's device
    // names / rate / masks: getSetup() reads empty until the user picks, and a
    // stale cross-backend device name never reaches createDevice.
    impl->currentSetup = DeviceSetup{};
    impl->broadcast();
}

bool DeviceManager::isDeviceChangePending() const noexcept
{
    return impl->deviceChangePending.load (std::memory_order_acquire);
}

DeviceSetup DeviceManager::getSetup() const { return impl->currentSetup; }

DeviceSetup DeviceManager::getChosenSetup() const { return impl->chosenSetup(); }

std::string DeviceManager::setSetup (const DeviceSetup& d, bool treatAsChosen)
{
    return impl->changeSetup (d, treatAsChosen ? SetupOrigin::userChoice : SetupOrigin::transient);
}

std::string DeviceManager::setSessionSampleRate (double sampleRate)
{
    auto setup = getChosenSetup();
    setup.sampleRate = sampleRate;
    return impl->changeSetup (setup, SetupOrigin::session);
}

DeviceClock DeviceManager::getMovedDeviceClock() const
{
    return impl->currentDevice != nullptr ? impl->currentDevice->getMovedClock() : DeviceClock {};
}

bool DeviceManager::followDeviceClock (const DeviceClock& expected) { return impl->followDeviceClock (expected); }

void DeviceManager::addCallback (IODeviceCallback* callback) { impl->addCallback (callback); }

void DeviceManager::removeCallback (IODeviceCallback* callback) { impl->removeCallback (callback); }

bool DeviceManager::containsCallback (const IODeviceCallback* callback) const
{ return impl->fanout.contains (callback); }

void DeviceManager::closeDevice()
{
    // An explicit close is never a disconnection. Nothing to arm when there is
    // no device to close.
    if (impl->currentDevice != nullptr)
    {
        impl->deviceChangePending.store (true, std::memory_order_release);
        impl->currentDevice->stop();
        impl->currentDevice->close();
        impl->currentDevice.reset();
        impl->broadcast();
    }
}

void DeviceManager::addChangeListener (void* owner, std::function<void()> onChange)
{
    if (owner != nullptr) impl->listeners[owner] = std::move (onChange);
}

void DeviceManager::removeChangeListener (void* owner) { impl->listeners.erase (owner); }

void DeviceManager::notifyChange() { impl->fireListeners(); }

void DeviceManager::setDeviceTypesForTest (std::vector<std::unique_ptr<IODeviceType>> types)
{
    // The type in use goes with the set it came from.
    impl->currentType = nullptr;
    impl->types = std::move (types);
    impl->backendsRegistered = true;
}

void DeviceManager::restoreDeviceTypesForTest()
{
    impl->currentType = nullptr;
    impl->currentSetup = DeviceSetup{};
    impl->types.clear();
    impl->backendsRegistered = false;
}

void DeviceManager::clearDeviceChangePendingForTest() noexcept
{
    impl->deviceChangePending.store (false, std::memory_order_release);
}
} // namespace duskstudio::device
