#pragma once

#include "RtAttributes.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace dusk
{
// Keeps the message thread and the audio thread out of each other's way around
// one object. The message thread holds it (std::lock_guard) and the audio
// thread only tries it (lockForBlock). Not recursive.
class SpinLock
{
public:
    bool try_lock() noexcept { return ! held.exchange (true, std::memory_order_acquire); }

    void lock() noexcept
    {
        while (! try_lock()) std::this_thread::yield();
    }

    void unlock() noexcept { held.store (false, std::memory_order_release); }

private:
    std::atomic<bool> held { false };
};

// Audio thread: the lock for one block, or nothing when the block has to do
// without. A live block does whenever the message thread holds it. An offline
// render has the time to wait, until it is cancelled. The wait still ends by
// itself: a message thread that holds the lock may come to wait for the block.
inline std::unique_lock<SpinLock> lockForBlock (
    SpinLock& lock, bool offlineRender, const std::atomic<bool>* renderCancelled,
    std::chrono::milliseconds longestWait = std::chrono::seconds (10)) noexcept
{
    std::unique_lock<SpinLock> held (lock, std::try_to_lock);
    if (held || ! offlineRender) return held;

    const auto giveUp = std::chrono::steady_clock::now() + longestWait;
    while (! held && std::chrono::steady_clock::now() < giveUp
           && ! (renderCancelled != nullptr && renderCancelled->load (std::memory_order_relaxed)))
    {
        const rt::ScopedBlockingAllowed wait { "offline render: waits for the message thread to leave the plug-in" };
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
        (void) held.try_lock();
    }
    return held;
}
} // namespace dusk
