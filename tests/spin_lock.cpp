#include <catch2/catch_test_macros.hpp>

#include "foundation/SpinLock.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

using dusk::SpinLock;

TEST_CASE ("A live block goes without a lock the message thread holds", "[foundation][spinlock]")
{
    SpinLock lock;
    CHECK (dusk::lockForBlock (lock, false, nullptr).owns_lock());
    const std::lock_guard<SpinLock> held (lock);
    CHECK_FALSE (dusk::lockForBlock (lock, false, nullptr).owns_lock());
}

TEST_CASE ("A block of an offline render waits for the lock", "[foundation][spinlock]")
{
    using namespace std::chrono_literals;
    SpinLock lock;
    std::atomic<bool> cancelled { false };
    lock.lock();

    SECTION ("and has it once the message thread lets go")
    {
        std::thread messageThread ([&] { std::this_thread::sleep_for (20ms); lock.unlock(); });
        const bool taken = dusk::lockForBlock (lock, true, &cancelled).owns_lock();
        messageThread.join();
        CHECK (taken);
        CHECK (lock.try_lock());
    }
    SECTION ("and goes without it once the render is cancelled")
    {
        std::thread messageThread ([&] { std::this_thread::sleep_for (20ms); cancelled.store (true); });
        const bool taken = dusk::lockForBlock (lock, true, &cancelled).owns_lock();
        messageThread.join();
        CHECK_FALSE (taken);
    }
    SECTION ("but not for ever")
    {
        CHECK_FALSE (dusk::lockForBlock (lock, true, &cancelled, 20ms).owns_lock());
    }
}
