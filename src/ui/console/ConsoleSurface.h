#pragma once

#include "ConsoleModel.h"
#include "ShellServices.h"
#include "StripLayout.h"
#include "../NativeEmbeddedParent.h"
#include "../imgui/DuskPanelWindow.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace duskstudio::console
{
// The native console's one view, inline in the window it fills: the strips the
// model's page shows, the buses and the master, and the focus ring.
class ConsoleSurface final : public imgui::DuskPanelView
{
public:
    ConsoleSurface (const ConsoleModel& model, const ShellServices& shell);

    ImVec2 preferredSize() const override;
    bool wantsPlate() const override { return false; }
    bool escapeDismisses() const override { return false; }
    // Every key goes on to the shell whole, the console's own bindings included.
    bool claimsShortcut (imgui::ShellShortcut) const override { return true; }
    std::optional<std::uint64_t> liveStamp() override;
    // The stamp folds in everything the console draws.
    std::chrono::milliseconds frameFloor() const override { return std::chrono::milliseconds (1000); }
    void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2 size) override;

    // "strip:<track>", "bus:<index>" or "master", while the console shows it.
    bool controlPointForScenario (const std::string& control, ImVec2& point, float position) const override;
    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override;

private:
    ConsoleFramesInput framesInput() const;
    std::optional<Rect> frameFor (const std::string& control) const;
    ImVec2 toWindow (float x, float y) const;
    float coverDim() const;

    const ConsoleModel& model;
    const ShellServices& shell;
    ImVec2 origin {}, size {};
    float scale = 1.0f;
    ConsoleFrames frames;
};

// Keeps the console's window open on the shell's native parent for as long as it
// is there, hidden while the shell does not want the console and shown again with
// its state when it does. A new parent (the shell's peer was recreated) closes the
// window, and the next sync opens it on the new one.
class ConsoleSurfaceHost final
{
public:
    ConsoleSurfaceHost (const ConsoleModel& model, ShellServices shell);
    ~ConsoleSurfaceHost();

    ConsoleSurfaceHost (const ConsoleSurfaceHost&) = delete;
    ConsoleSurfaceHost& operator= (const ConsoleSurfaceHost&) = delete;

    void sync();

private:
    void open (std::uintptr_t parent, const platform::NativeEmbeddedParent& live);

    const ConsoleModel& model;
    ShellServices shell;
    platform::EmbeddedChildLatch latch;
    bool closing = false;
    ConsoleSurface* surface = nullptr;
    // Last, so it goes first: its callbacks reach the members above.
    std::unique_ptr<imgui::DuskPanelWindow> window;
};
} // namespace duskstudio::console
