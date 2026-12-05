#include "AccessKitAdapter.h"

#include <commctrl.h>

#include <unordered_map>

namespace duskstudio::a11y
{
namespace
{
constexpr UINT_PTR kSubclassId = 0x4475736b;

// Message thread only, as the window procedure is.
std::unordered_map<std::uint64_t, accesskit_windows_adapter*>& liveAdapters()
{
    static auto* adapters = new std::unordered_map<std::uint64_t, accesskit_windows_adapter*>();
    return *adapters;
}

LRESULT CALLBACK subclassProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id,
                               DWORD_PTR refData)
{
    if (message == WM_GETOBJECT)
    {
        const auto token = static_cast<std::uint64_t> (refData);
        const auto found = liveAdapters().find (token);
        if (found != liveAdapters().end())
        {
            const auto result = accesskit_windows_adapter_handle_wm_getobject (
                found->second, wParam, lParam, &activationCallback, tokenAsUserdata (token));
            if (result.has_value)
                return result.value;
        }
    }
    else if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass (hwnd, &subclassProc, id);
    }
    return DefSubclassProc (hwnd, message, wParam, lParam);
}

void raise (accesskit_windows_queued_events* events)
{
    if (events != nullptr)
        accesskit_windows_queued_events_raise (events);
}

// AccessKit's own subclassing adapter refuses a window that is already
// visible, and the framework shows its embedded child as it creates it, so
// the bridge subclasses the window itself and hands WM_GETOBJECT to the
// regular adapter. The window procedure finds the adapter by token.
class WindowsAdapter final : public PlatformAdapter
{
public:
    WindowsAdapter (HWND window, std::uint64_t tokenToUse)
        : hwnd (window), token (tokenToUse),
          adapter (accesskit_windows_adapter_new (hwnd, GetFocus() == hwnd, &actionCallback,
                                                  tokenAsUserdata (token)))
    {
        liveAdapters()[token] = adapter;
        SetWindowSubclass (hwnd, &subclassProc, kSubclassId, static_cast<DWORD_PTR> (token));
    }

    ~WindowsAdapter() override
    {
        if (IsWindow (hwnd))
            RemoveWindowSubclass (hwnd, &subclassProc, kSubclassId);
        liveAdapters().erase (token);
        accesskit_windows_adapter_free (adapter);
    }

    void update (accesskit_tree_update_factory factory, void* userdata) override
    {
        raise (accesskit_windows_adapter_update_if_active (adapter, factory, userdata));
    }

    void setFocused (bool focused) override
    {
        raise (accesskit_windows_adapter_update_window_focus_state (adapter, focused));
    }

private:
    HWND hwnd;
    std::uint64_t token;
    accesskit_windows_adapter* adapter;
};
} // namespace

std::unique_ptr<PlatformAdapter> makePlatformAdapter (const NativeWindow& window, std::uint64_t token)
{
    if (window.system != NativeWindow::System::win32 || window.handle == 0)
        return nullptr;
    return std::make_unique<WindowsAdapter> (reinterpret_cast<HWND> (window.handle), token);
}
} // namespace duskstudio::a11y
