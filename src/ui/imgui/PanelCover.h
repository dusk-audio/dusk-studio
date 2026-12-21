#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>

namespace duskstudio::imgui
{
// A shell surface over the native panels, such as a menu, and what it asks of
// them while it is up: to dim with the window around them, and to take a press
// on any of them as the end of it rather than as a press on what is under it.
// A cover lies over the panels that were open when it went up, not over one
// opened above it later, such as an alert over a menu. DuskPanelWindow's panels
// and the plug-in editors a DafEditorHost embeds read it here. Message thread only.
class PanelCover final
{
public:
    // No value means inactive. Zero intercepts outside presses without dimming.
    // dismissed hears of a press on a panel under it.
    PanelCover (std::function<std::optional<float>()> dim, std::function<void()> dismissed);
    ~PanelCover();

    PanelCover (const PanelCover&) = delete;
    PanelCover& operator= (const PanelCover&) = delete;

    // What a panel takes as it opens, to say which covers lie over it.
    static std::uint64_t stamp();

    // Whether this cover lies over the panel that opened with `opened`.
    bool isOver (std::uint64_t opened) const noexcept { return opened < id; }

    // The darkest active cover over the panel that opened with `opened`.
    static std::optional<float> over (std::uint64_t opened);
    static float darkestOver (std::uint64_t opened) { return over (opened).value_or (0.0f); }
    // The darkest cover up over anything, for the page that lies under them all.
    static float darkest() { return darkestOver (0); }

    // A press landed on the panel that opened with `opened`. Every cover up over it
    // hears it, in turn; one that an earlier answer took down does not.
    static void dismissOver (std::uint64_t opened);

    // How long a press on a panel that was under a cover still belongs to it once
    // it has gone. X11 hands the shell a copy of a press on a child as well, and
    // the shell's copy can end the cover before the child reads its own.
    static constexpr std::chrono::milliseconds kLatePress { 300 };

private:
    std::uint64_t id;
};
} // namespace duskstudio::imgui
