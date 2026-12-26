#pragma once

#include <atomic>
#include <mutex>
#include <thread>

namespace dusk
{
// Keeps the message thread and the audio thread out of each other's way around
// one object. The message thread holds it (std::lock_guard) and the audio
// thread only tries it (std::try_to_lock). Not recursive.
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
} // namespace dusk
