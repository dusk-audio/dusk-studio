#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>

// Where AccessKit's callbacks meet the message thread. A callback carries a
// token, never a pointer to a view or a window: the registry hands out tokens
// that only grow, so one retired by a closing window is never mistaken for a
// later one, and a callback that arrives after its window is gone finds
// nothing. AccessKit's Linux adapter, for one, keeps calling for a while after
// it is freed. What a callback leaves is copied into fixed storage and drained
// on the message thread, so no callback allocates.
namespace duskstudio::a11y
{
struct PendingAction
{
    static constexpr std::size_t kMaxText = 256;

    std::uint64_t node = 0;  // AccessKit's node id
    int kind = 0;            // an accesskit_action
    bool hasNumber = false;
    double number = 0.0;
    bool hasText = false;
    bool textTruncated = false;
    std::uint32_t textLength = 0;
    char text[kMaxText] {};
    std::uint64_t generation = 0; // the tree the request was made against
};

class AccessibilityRegistry
{
public:
    static constexpr std::size_t kSlots = 32;
    static constexpr std::size_t kQueue = 32;

    // The one every bridge uses; never destroyed, so a late callback during
    // static teardown still finds it.
    static AccessibilityRegistry& process();

    // Message thread. 0 when every slot is in use.
    std::uint64_t enroll();
    void retire (std::uint64_t token) noexcept;
    void publishGeneration (std::uint64_t token, std::uint64_t generation) noexcept;
    bool takeActivationRequest (std::uint64_t token) noexcept;
    bool takeDeactivation (std::uint64_t token) noexcept;
    std::size_t drain (std::uint64_t token, PendingAction* out, std::size_t capacity) noexcept;
    std::uint64_t droppedActions (std::uint64_t token) const noexcept;
    bool isLive (std::uint64_t token) const noexcept;

    // Any thread. False for a token that is retired or was never enrolled.
    bool requestActivation (std::uint64_t token) noexcept;
    bool requestDeactivation (std::uint64_t token) noexcept;
    // Stamps the generation last published for the token.
    bool post (std::uint64_t token, const PendingAction& action) noexcept;

private:
    struct Slot
    {
        std::uint64_t token = 0;
        std::uint64_t generation = 0;
        bool activationRequested = false;
        bool deactivated = false;
        std::array<PendingAction, kQueue> queue {};
        std::size_t head = 0, count = 0;
        std::uint64_t dropped = 0;
    };

    Slot* find (std::uint64_t token) noexcept;
    const Slot* find (std::uint64_t token) const noexcept;

    mutable std::mutex mutex;
    std::array<Slot, kSlots> slots {};
    std::uint64_t nextToken = 1;
};
} // namespace duskstudio::a11y
