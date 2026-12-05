#include "AccessKitAdapter.h"

#include <xcb/xcb.h>

#include <cstdlib>

namespace duskstudio::a11y
{
namespace
{
// AT-SPI asks for screen coordinates, which a Wayland client cannot know and
// which AccessKit's Linux adapter cannot ask an X11 server for, so the bridge
// tells it where the window is. A private connection, opened only once
// assistive technology is listening, keeps this off the toolkit's own
// connection and its error handler.
class UnixAdapter final : public PlatformAdapter
{
public:
    UnixAdapter (const NativeWindow& nativeWindow, std::uint64_t token)
        : window (nativeWindow),
          adapter (accesskit_unix_adapter_new (&activationCallback, tokenAsUserdata (token),
                                               &actionCallback, tokenAsUserdata (token),
                                               &deactivationCallback, tokenAsUserdata (token)))
    {
    }

    ~UnixAdapter() override
    {
        // Frees the C side at once, but the adapter's own thread removes it
        // from the bus later and may call back until then: the callbacks
        // carry a token the bridge retired first.
        accesskit_unix_adapter_free (adapter);
        if (connection != nullptr)
            xcb_disconnect (connection);
    }

    void update (accesskit_tree_update_factory factory, void* userdata) override
    {
        accesskit_unix_adapter_update_if_active (adapter, factory, userdata);
    }

    void setFocused (bool focused) override
    {
        accesskit_unix_adapter_update_window_focus_state (adapter, focused);
    }

    void refreshScreenBounds() override
    {
        if (window.system != NativeWindow::System::x11 || window.handle == 0 || connectionFailed)
            return;
        if (connection == nullptr)
        {
            connection = xcb_connect (nullptr, nullptr);
            if (xcb_connection_has_error (connection) != 0)
            {
                xcb_disconnect (connection);
                connection = nullptr;
                connectionFailed = true;
                return;
            }
        }

        const auto id = static_cast<xcb_window_t> (window.handle);
        auto* geometry = xcb_get_geometry_reply (connection, xcb_get_geometry (connection, id), nullptr);
        if (geometry == nullptr)
            return;
        auto* origin = xcb_translate_coordinates_reply (
            connection, xcb_translate_coordinates (connection, id, geometry->root, 0, 0), nullptr);
        if (origin != nullptr)
        {
            const double x = origin->dst_x, y = origin->dst_y;
            const accesskit_rect bounds { x, y, x + geometry->width, y + geometry->height };
            // A child of the shell's window has no decorations of its own.
            accesskit_unix_adapter_set_root_window_bounds (adapter, bounds, bounds);
            std::free (origin);
        }
        std::free (geometry);
    }

private:
    NativeWindow window;
    accesskit_unix_adapter* adapter = nullptr;
    xcb_connection_t* connection = nullptr;
    bool connectionFailed = false;
};
} // namespace

std::unique_ptr<PlatformAdapter> makePlatformAdapter (const NativeWindow& window, std::uint64_t token)
{
    if (window.system != NativeWindow::System::x11 && window.system != NativeWindow::System::wayland)
        return nullptr;
    return std::make_unique<UnixAdapter> (window, token);
}
} // namespace duskstudio::a11y
