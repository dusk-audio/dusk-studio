#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <limits>

namespace duskstudio
{
struct ChannelDigitalEqState
{
    // The stored slots use Multi-Q 2's stable host parameter indices.
    static constexpr int kSlotCount = 188;
    static constexpr float kDefault = std::numeric_limits<float>::infinity();
    using Snapshot = std::array<float, kSlotCount>;

    ChannelDigitalEqState() noexcept { reset(); }

    void reset() noexcept
    {
        for (auto& value : values)
            value.store (kDefault, std::memory_order_relaxed);
        presets = { -1, -1, -1 };
    }

    Snapshot snapshot() const noexcept
    {
        Snapshot result;
        for (std::size_t i = 0; i < result.size(); ++i)
            result[i] = values[i].load (std::memory_order_relaxed);
        return result;
    }

    void restore (const Snapshot& snapshot) noexcept
    {
        for (std::size_t i = 0; i < snapshot.size(); ++i)
            values[i].store (snapshot[i], std::memory_order_relaxed);
    }

    std::array<std::atomic<float>, kSlotCount> values;
    std::array<int, 3> presets {};
};
} // namespace duskstudio
