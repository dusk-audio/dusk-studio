#include "AccessKitAdapter.h"

#include <objc/message.h>
#include <objc/runtime.h>

namespace duskstudio::a11y
{
namespace
{
// AccessKit aborts the process when it is asked to subclass a view that
// key-value observing has already subclassed, so such a view goes without.
bool observedByKeyValueObserving (void* view)
{
    auto* object = static_cast<id> (view);
    using ClassMessage = Class (*) (id, SEL);
    const auto reported = reinterpret_cast<ClassMessage> (objc_msgSend) (object, sel_registerName ("class"));
    return reported != object_getClass (object);
}

void raise (accesskit_macos_queued_events* events)
{
    if (events != nullptr)
        accesskit_macos_queued_events_raise (events);
}

// The subclassing adapter swaps the view's class for one that answers
// NSAccessibility, which the framework's view does not do itself; the view
// has not had one before, as the adapter requires.
class MacAdapter final : public PlatformAdapter
{
public:
    MacAdapter (void* view, std::uint64_t token)
        : adapter (accesskit_macos_subclassing_adapter_new (view, &activationCallback, tokenAsUserdata (token),
                                                            &actionCallback, tokenAsUserdata (token)))
    {
    }

    ~MacAdapter() override { accesskit_macos_subclassing_adapter_free (adapter); }

    void update (accesskit_tree_update_factory factory, void* userdata) override
    {
        raise (accesskit_macos_subclassing_adapter_update_if_active (adapter, factory, userdata));
    }

    void setFocused (bool focused) override
    {
        raise (accesskit_macos_subclassing_adapter_update_view_focus_state (adapter, focused));
    }

private:
    accesskit_macos_subclassing_adapter* adapter;
};
} // namespace

std::unique_ptr<PlatformAdapter> makePlatformAdapter (const NativeWindow& window, std::uint64_t token)
{
    if (window.system != NativeWindow::System::cocoa || window.handle == 0
        || observedByKeyValueObserving (reinterpret_cast<void*> (window.handle)))
        return nullptr;
    return std::make_unique<MacAdapter> (reinterpret_cast<void*> (window.handle), token);
}
} // namespace duskstudio::a11y
