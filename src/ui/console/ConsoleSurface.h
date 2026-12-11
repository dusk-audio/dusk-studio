#pragma once

#include "BusStripView.h"
#include "ChannelStripView.h"
#include "ConsoleAccessibility.h"
#include "ConsoleController.h"
#include "ConsoleModel.h"
#include "ConsoleTooltips.h"
#include "MasterStripView.h"
#include "ShellServices.h"
#include "StripLayout.h"
#include "StripServices.h"
#include "../NativeEmbeddedParent.h"
#include "../WheelScroll.h"
#include "../imgui/DuskPanelWindow.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace duskstudio::console
{
class TapeModule;

// The native console's one view, inline in the window it fills: the strips the
// model's page shows, the buses and the master, and the focus ring.
class ConsoleSurface final : public imgui::DuskPanelView
{
public:
    ConsoleSurface (Session& session, const ConsoleModel& model, ConsoleController& controller,
                    const StripServices& strips, const ShellServices& shell);
    // The window closing under a held control ends its gesture here.
    ~ConsoleSurface() override;

    ImVec2 preferredSize() const override;
    bool wantsPlate() const override { return false; }
    bool followsAppearance() const override { return true; }
    bool drawsCover() const override { return true; }
    bool drawsBoldCaptions() const override { return true; }
    bool escapeDismisses() const override { return false; }
    // Every key goes on to the shell whole, the console's own bindings included.
    bool claimsShortcut (imgui::ShellShortcut) const override { return true; }
    std::optional<std::uint64_t> liveStamp() override;
    // The stamp folds in everything the console draws. Under llvmpipe each frame wakes
    // every raster thread, about 23 wake-ups, so a 1 s floor took the idle app past
    // its llvmpipe ceiling in tools/idle-wakeup-budget.tsv.
    std::chrono::milliseconds frameFloor() const override { return std::chrono::milliseconds (2000); }
    void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2 size) override;
    bool capturesKeyboard() const override;
    void closeLists() override { dismissDropdown = true; }
    void sessionReplaced() override;
    // Before a track move: what the strips of moving tracks had open goes, as it
    // would with the session replaced, so nothing typed for one track lands on
    // another. The one value entry the console shares goes with them.
    void tracksMoving (const TrackMovePlan& plan);
    // The window stops showing the console: every strip lets go of what it held or
    // had open, as one the page turned away from does.
    void letGo();

    ChannelStripView& strip (int track) { return channelStrips[(size_t) track]; }
    BusStripView& bus (int index) { return busStrips[(size_t) index]; }
    // As the TAPE header's "+" does.
    void toggleTapeControls();

    // The window took a press. One made while something covers the console, or the
    // one the shell's dim has just taken, only dismisses what covers it: the console
    // takes no pointer input until that button is let go, even if the cover is gone
    // before the press reaches a control. A press that ends with no field open hands
    // the keyboard back to the shell.
    void pressed();
    // Hides the tooltip and drops the hover, as when the console's window steps aside.
    void hideTooltip();
    // How far the view is scrolled across the console, in design pixels, as drawn.
    float scrollOffset() const noexcept { return drawnScroll; }
    ImVec2 drawnSize() const noexcept { return size; }

    // Gets each frame's bounds; null while nothing reads them.
    void setAccessibility (ConsoleAccessibility* target) noexcept { accessibility = target; }

    // "strip:<track>", "bus:<index>", "master" or the scroll bar's thumb, "scroll",
    // while the console shows it, or a control by its ConsoleSemantics id
    // ("track.3.fader") where the last frame drew it.
    bool controlPointForScenario (const std::string& control, ImVec2& point, float position) const override;
    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override;
    // The layout the next frame gives a track's strip, at the size the last frame
    // gave the page's strips, whether or not its page shows. Empty before a frame.
    std::optional<ChannelLayout> channelLayout (int track) const;
    void observeMeterFramesForScenario() noexcept { observeMeterFrames = true; }

    void observeDrawnStateForScenario();
    std::optional<int> drawnPageForScenario() const noexcept { return lastDrawnPage; }
    const ChannelDrawnState* channelDrawnStateForScenario (int track) const noexcept;
    void invalidateDrawnStateForScenario() noexcept { lastDrawnPage.reset(); }

private:
    ConsoleFramesInput framesInput() const;
    void followFocus (float viewWidth, float contentWidth);
    void countMeterFrameForScenario();
    void drawScrollBar (DuskWidgets::Context& ctx, ImVec2 at, ImVec2 bounds, float contentWidth, bool interactive);
    void updateTooltip (ImVec2 at, bool interactive);
    // The smallest control the last frame drew under a point in console design pixels,
    // by its ConsoleSemantics id, spelled into `key` for a channel's; empty over none.
    // `track` is the channel's, -1 for any other.
    std::string_view controlAt (ImVec2 point, std::array<char, 64>& key, int& track) const;
    TooltipView tooltipView (int track) const;
    void showTooltip (const std::string& text, float x, float y) const;
    std::optional<Rect> frameFor (const std::string& control) const;
    ImVec2 toWindow (float x, float y) const;
    float coverDim() const;

    Session& session;
    const ConsoleModel& model;
    ConsoleController& controller;
    const StripServices& stripServices;
    const ShellServices& shell;
    // Where console design pixel (0, 0) sits in the window: the panel's corner, less
    // the scroll across a console wider than its view.
    ImVec2 origin {}, size {};
    float scroll = 0.0f, drawnScroll = 0.0f; // in design pixels
    int scrollFocus = -1; // the focused strip the scroll last brought into view
    Rect scrollThumb;     // empty while the console fits its view
    wheel::Accumulator wheelX;
    float scale = 1.0f;
    ConsoleFrames frames;
    std::unique_ptr<std::array<ChannelDrawnState, SessionLayout::kNumTracks>> scenarioChannels;
    std::optional<int> lastDrawnPage;
    bool observeMeterFrames = false;
    std::optional<std::uint64_t> previousMeterStamp;
    std::vector<ChannelStripView> channelStrips;
    std::vector<BusStripView> busStrips;
    MasterStripView masterStrip;
    TapeModule* tapeModule = nullptr;
    ControlBounds drawn;
    ChannelControlBounds channelBounds;
    TooltipHover tooltip;
    DuskWidgets::EntryState entry;
    ConsoleAccessibility* accessibility = nullptr;
    bool pressOpen = false, pressDown = false, pressCovered = false;
    bool capturedLastFrame = false;
    bool dropdownOpen = false, dismissDropdown = false;
    std::shared_ptr<char> alive = std::make_shared<char>();
};

// Keeps the console's window open on the shell's native parent for as long as it
// is there, hidden while the shell does not want the console and shown again with
// its state when it does. A new parent (the shell's peer was recreated) closes the
// window, and the next sync opens it on the new one.
class ConsoleSurfaceHost final
{
public:
    ConsoleSurfaceHost (Session& session, const ConsoleModel& model, ConsoleController& controller,
                        StripServices strips, ShellServices shell);
    ~ConsoleSurfaceHost();

    ConsoleSurfaceHost (const ConsoleSurfaceHost&) = delete;
    ConsoleSurfaceHost& operator= (const ConsoleSurfaceHost&) = delete;

    void sync();
    bool isOpen() const noexcept;
    // Lets a window that failed, or closed by itself, try the same parent again on
    // the next sync. A new parent needs no retry.
    void retry() noexcept;

    struct CaptureTarget
    {
        imgui::DuskPanelWindow& window;
        std::uintptr_t parent;
        ImVec2 drawnSize;
    };
    std::optional<CaptureTarget> x11CaptureTarget() const noexcept;

    void tracksMoving (const TrackMovePlan& plan);
    // A key the shell got while a field of the console types: the field's. False
    // while none types or the console is not shown.
    bool offerKey (const std::string& description, std::uint32_t character);

    // A request as assistive technology makes it, "press" or "showMenu"; false when
    // the console refused it or has no window.
    bool accessibleActionForScenario (const std::string& id, const std::string& action);
    // The console's tree, kept from the first window on; null before one opened.
    ConsoleAccessibility* accessibilityForScenario() noexcept { return accessibility.get(); }
    void observeMeterFramesForScenario()
    {
        observeMeterFrames = true;
        if (surface != nullptr) surface->observeMeterFramesForScenario();
    }
    std::optional<ChannelLayout> channelLayoutForScenario (int track) const
    {
        return surface != nullptr ? surface->channelLayout (track) : std::nullopt;
    }
    void observeDrawnStateForScenario();
    // Closes the window, and the next count opens fail as on a display that cannot
    // carry it. Zero cancels the failures left and closes nothing.
    void failOpensForScenario (int count);
    int openAttemptsForScenario() const noexcept { return openAttempts; }
    std::optional<int> drawnPageForScenario() const noexcept
    {
        return surface != nullptr ? surface->drawnPageForScenario() : std::nullopt;
    }
    const ChannelDrawnState* channelDrawnStateForScenario (int track) const noexcept
    {
        return surface != nullptr ? surface->channelDrawnStateForScenario (track) : nullptr;
    }

private:
    void open (std::uintptr_t parent, const platform::NativeEmbeddedParent& live);

    Session& session;
    const ConsoleModel& model;
    ConsoleController& controller;
    StripServices strips;
    ShellServices shell;
    platform::EmbeddedChildLatch latch;
    bool closing = false;
    int failOpens = 0;
    int openAttempts = 0;
    bool observeMeterFrames = false;
    bool observeDrawnState = false;
    ConsoleSurface* surface = nullptr;
    std::unique_ptr<ConsoleAccessibility> accessibility;
    // Last, so it goes first: its callbacks reach the members above.
    std::unique_ptr<imgui::DuskPanelWindow> window;
};
} // namespace duskstudio::console
