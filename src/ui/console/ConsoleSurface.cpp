#include "ConsoleSurface.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <utility>

namespace duskstudio::console
{
namespace
{
constexpr std::uint32_t kConsoleFill = 0xff121214;
constexpr std::uint32_t kStripFill = 0xff1a1a1c;
constexpr std::uint32_t kStripEdge = 0xff2a2a2e;
constexpr std::uint32_t kFocusRing = 0xffd0a050;

ImU32 rgba (std::uint32_t c, float alpha = 1.0f)
{
    const auto a = static_cast<int> (std::lround (static_cast<float> (c >> 24) * std::clamp (alpha, 0.0f, 1.0f)));
    return IM_COL32 ((c >> 16) & 255, (c >> 8) & 255, c & 255, a);
}

// The cover's darkness in steps the eye cannot tell apart, so the stamp holds still.
int coverStep (float alpha) noexcept
{
    return static_cast<int> (std::lround (std::clamp (alpha, 0.0f, 1.0f) * 64.0f));
}
} // namespace

ConsoleSurface::ConsoleSurface (const ConsoleModel& m, const ShellServices& s) : model (m), shell (s) {}

ImVec2 ConsoleSurface::preferredSize() const
{
    return { size.x / scale, size.y / scale };
}

ConsoleFramesInput ConsoleSurface::framesInput() const
{
    return { model.getWidth(), static_cast<int> (std::lround (size.y / scale)), model.page(), model.showsAllTracks() };
}

float ConsoleSurface::coverDim() const
{
    return shell.coverDim ? shell.coverDim() : 0.0f;
}

std::optional<std::uint64_t> ConsoleSurface::liveStamp()
{
    const auto input = framesInput();
    imgui::StampHash hash;
    hash.add (input.width).add (input.height).add (input.page).add (input.showAll)
        .add (model.focusedStrip()).add (model.compact()).add (model.mixing).add (coverStep (coverDim()));
    return hash.value;
}

ImVec2 ConsoleSurface::toWindow (float x, float y) const
{
    return { origin.x + x * scale, origin.y + y * scale };
}

void ConsoleSurface::draw (DuskWidgets::Context& ctx, ImVec2 at, ImVec2 bounds)
{
    origin = at;
    size = bounds;
    scale = std::max (0.01f, ctx.scale);
    frames = layoutConsoleFrames (framesInput());

    auto* dl = ctx.dl;
    dl->AddRectFilled (at, { at.x + bounds.x, at.y + bounds.y }, rgba (kConsoleFill));

    const auto plate = [&] (const Rect& r)
    {
        const auto min = toWindow (static_cast<float> (r.x), static_cast<float> (r.y));
        const auto max = toWindow (static_cast<float> (r.right()), static_cast<float> (r.bottom()));
        dl->AddRectFilled (min, max, rgba (kStripFill), ctx.s (4.0f));
        const float inset = ctx.s (1.5f);
        dl->AddRect ({ min.x + inset, min.y + inset }, { max.x - inset, max.y - inset }, rgba (kStripEdge),
                     ctx.s (4.0f), 0, ctx.s (1.0f));
    };
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        if (frames.shown[(size_t) t])
            plate (frames.channel[(size_t) t]);
    for (const auto& bus : frames.bus)
        plate (bus);
    plate (frames.master);

    const int focused = model.focusedStrip();
    if (focused >= 0 && focused < SessionLayout::kNumTracks && frames.shown[(size_t) focused])
    {
        const auto& r = frames.channel[(size_t) focused];
        const auto min = toWindow (static_cast<float> (r.x) + 1.0f, static_cast<float> (r.y) + 1.0f);
        const auto max = toWindow (static_cast<float> (r.right()) - 1.0f, static_cast<float> (r.bottom()) - 1.0f);
        dl->AddRect (min, max, rgba (kFocusRing), ctx.s (4.0f), 0, ctx.s (2.0f));
    }

    if (const float dim = coverDim(); dim > 0.0f)
        dl->AddRectFilled (at, { at.x + bounds.x, at.y + bounds.y }, rgba (0xff000000, dim));

    if (shell.forwardKey)
        for (const auto& description : imgui::pressedShellKeys())
            shell.forwardKey (description);
}

std::optional<Rect> ConsoleSurface::frameFor (const std::string& control) const
{
    try
    {
        if (control == "master") return frames.master;
        if (control.rfind ("bus:", 0) == 0)
        {
            const auto index = std::stoul (control.substr (4));
            if (index < frames.bus.size()) return frames.bus[index];
        }
        if (control.rfind ("strip:", 0) == 0)
        {
            const auto track = std::stoul (control.substr (6));
            if (track < frames.channel.size() && frames.shown[track]) return frames.channel[track];
        }
    }
    catch (const std::exception&) {}
    return std::nullopt;
}

bool ConsoleSurface::controlPointForScenario (const std::string& control, ImVec2& point, float position) const
{
    const auto frame = frameFor (control);
    if (! frame || frame->isEmpty() || size.x <= 0.0f) return false;
    point = toWindow (static_cast<float> (frame->x) + static_cast<float> (frame->w) * 0.5f,
                      static_cast<float> (frame->y) + static_cast<float> (frame->h) * std::clamp (position, 0.0f, 1.0f));
    return true;
}

bool ConsoleSurface::controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const
{
    const auto frame = frameFor (control);
    if (! frame || frame->isEmpty() || size.x <= 0.0f) return false;
    min = toWindow (static_cast<float> (frame->x), static_cast<float> (frame->y));
    max = toWindow (static_cast<float> (frame->right()), static_cast<float> (frame->bottom()));
    return true;
}

ConsoleSurfaceHost::ConsoleSurfaceHost (const ConsoleModel& m, ShellServices s) : model (m), shell (std::move (s)) {}

ConsoleSurfaceHost::~ConsoleSurfaceHost() = default;

void ConsoleSurfaceHost::sync()
{
    const auto parent = shell.nativeParent ? shell.nativeParent() : std::uintptr_t {};
    const auto live = platform::describeEmbeddedParent (parent);
    const bool wanted = parent != 0 && shell.wanted && shell.wanted();
    if (window != nullptr && window->isOpen())
    {
        if (closing) return;
        if (live != latch.parent())
        {
            closing = true;
            window->close();
            return;
        }
        if (window->isShown() != wanted)
            window->setShown (wanted);
        return;
    }
    if (! wanted || closing || latch.blocks (live)) return;
    open (parent, live);
}

void ConsoleSurfaceHost::open (std::uintptr_t parent, const platform::NativeEmbeddedParent& live)
{
    window = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-console", "console", "Console");
    window->setTakesKeyboardOnOpen (false);
    window->setKeepAtBottom (true);

    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.geometry = [this]
    {
        const auto g = shell.geometry ? shell.geometry() : ChildGeometry {};
        return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scaleFactor };
    };
    callbacks.closed = [this]
    {
        surface = nullptr;
        latch.closed (std::exchange (closing, false), platform::isEmbeddedParentAlive (latch.parent()));
        if (latch.isLatched() && shell.unavailable)
            shell.unavailable();
    };
    callbacks.pressed = [this]
    {
        if (shell.pressed) shell.pressed();
        if (shell.returnFocus && (surface == nullptr || ! surface->capturesKeyboard()))
            shell.returnFocus();
    };
    const auto geometry = callbacks.geometry();
    window->setCallbacks (std::move (callbacks));

    auto view = std::make_unique<ConsoleSurface> (model, shell);
    surface = view.get();
    window->setView (std::move (view));
    latch.opening (live);
    if (! window->open (parent, geometry))
    {
        surface = nullptr;
        latch.openFailed();
        if (shell.unavailable) shell.unavailable();
    }
}
} // namespace duskstudio::console
