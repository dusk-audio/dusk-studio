#pragma once

#include "AccessibleTree.h"

#include <accesskit.h>

#include <cstdint>
#include <memory>

// One AccessKit platform adapter, as the bridge drives it. Each platform has
// its own implementation file; the build compiles the one for its platform.
namespace duskstudio::a11y
{
class PlatformAdapter
{
public:
    virtual ~PlatformAdapter() = default;

    // `factory` is called before update() returns, on the calling thread, and
    // only while assistive technology is listening.
    virtual void update (accesskit_tree_update_factory factory, void* userdata) = 0;
    virtual void setFocused (bool focused) = 0;
    // Where the window is on the screen, for a platform whose adapter cannot
    // ask the window itself. Called on activation and now and then while active.
    virtual void refreshScreenBounds() {}
};

// Null when the window system has no adapter here. `token` is the registry
// token every callback the adapter makes carries as its userdata.
std::unique_ptr<PlatformAdapter> makePlatformAdapter (const NativeWindow& window, std::uint64_t token);

// The callbacks every adapter registers, with the token as userdata. None of
// them allocates or touches a bridge: they leave requests in the registry.
accesskit_tree_update* activationCallback (void* userdata) noexcept;
// Frees the request, as AccessKit asks.
void actionCallback (accesskit_action_request* request, void* userdata) noexcept;
void deactivationCallback (void* userdata) noexcept;

// What actionCallback does short of freeing the request: copies it into the
// token's queue. False when the token is retired or its queue is full.
bool postRequest (std::uint64_t token, const accesskit_action_request& request) noexcept;

inline void* tokenAsUserdata (std::uint64_t token) noexcept
{
    return reinterpret_cast<void*> (static_cast<std::uintptr_t> (token));
}

inline std::uint64_t tokenFromUserdata (void* userdata) noexcept
{
    return static_cast<std::uint64_t> (reinterpret_cast<std::uintptr_t> (userdata));
}
} // namespace duskstudio::a11y
