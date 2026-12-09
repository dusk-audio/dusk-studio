#include "AccessibilityRegistry.h"

namespace duskstudio::a11y
{
AccessibilityRegistry& AccessibilityRegistry::process()
{
    static auto* registry = new AccessibilityRegistry();
    return *registry;
}

AccessibilityRegistry::Slot* AccessibilityRegistry::find (std::uint64_t token) noexcept
{
    if (token == 0)
        return nullptr;
    for (auto& slot : slots)
        if (slot.token == token)
            return &slot;
    return nullptr;
}

const AccessibilityRegistry::Slot* AccessibilityRegistry::find (std::uint64_t token) const noexcept
{
    return const_cast<AccessibilityRegistry*> (this)->find (token);
}

std::uint64_t AccessibilityRegistry::enroll()
{
    const std::lock_guard<std::mutex> lock (mutex);
    for (auto& slot : slots)
    {
        if (slot.token != 0)
            continue;
        slot = Slot {};
        slot.token = nextToken++;
        return slot.token;
    }
    return 0;
}

void AccessibilityRegistry::retire (std::uint64_t token) noexcept
{
    const std::lock_guard<std::mutex> lock (mutex);
    if (auto* slot = find (token))
        slot->token = 0;
}

void AccessibilityRegistry::publishGeneration (std::uint64_t token, std::uint64_t generation) noexcept
{
    const std::lock_guard<std::mutex> lock (mutex);
    if (auto* slot = find (token))
        slot->generation = generation;
}

bool AccessibilityRegistry::takeActivationRequest (std::uint64_t token) noexcept
{
    const std::lock_guard<std::mutex> lock (mutex);
    auto* slot = find (token);
    if (slot == nullptr || ! slot->activationRequested)
        return false;
    slot->activationRequested = false;
    return true;
}

bool AccessibilityRegistry::takeDeactivation (std::uint64_t token) noexcept
{
    const std::lock_guard<std::mutex> lock (mutex);
    auto* slot = find (token);
    if (slot == nullptr || ! slot->deactivated)
        return false;
    slot->deactivated = false;
    return true;
}

std::size_t AccessibilityRegistry::drain (std::uint64_t token, PendingAction* out, std::size_t capacity) noexcept
{
    const std::lock_guard<std::mutex> lock (mutex);
    auto* slot = find (token);
    if (slot == nullptr)
        return 0;
    std::size_t taken = 0;
    while (taken < capacity && slot->count > 0)
    {
        out[taken++] = slot->queue[slot->head];
        slot->head = (slot->head + 1) % kQueue;
        --slot->count;
    }
    return taken;
}

std::uint64_t AccessibilityRegistry::droppedActions (std::uint64_t token) const noexcept
{
    const std::lock_guard<std::mutex> lock (mutex);
    const auto* slot = find (token);
    return slot != nullptr ? slot->dropped : 0;
}

bool AccessibilityRegistry::isLive (std::uint64_t token) const noexcept
{
    const std::lock_guard<std::mutex> lock (mutex);
    return find (token) != nullptr;
}

bool AccessibilityRegistry::requestActivation (std::uint64_t token) noexcept
{
    const std::lock_guard<std::mutex> lock (mutex);
    auto* slot = find (token);
    if (slot == nullptr)
        return false;
    slot->activationRequested = true;
    return true;
}

bool AccessibilityRegistry::requestDeactivation (std::uint64_t token) noexcept
{
    const std::lock_guard<std::mutex> lock (mutex);
    auto* slot = find (token);
    if (slot == nullptr)
        return false;
    slot->deactivated = true;
    return true;
}

bool AccessibilityRegistry::post (std::uint64_t token, const PendingAction& action) noexcept
{
    const std::lock_guard<std::mutex> lock (mutex);
    auto* slot = find (token);
    if (slot == nullptr)
        return false;
    if (slot->count == kQueue)
    {
        ++slot->dropped;
        return false;
    }
    auto& entry = slot->queue[(slot->head + slot->count) % kQueue];
    entry = action;
    entry.generation = slot->generation;
    ++slot->count;
    return true;
}
} // namespace duskstudio::a11y
