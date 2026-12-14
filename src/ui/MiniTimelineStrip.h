#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "../foundation/MessageThread.h"
#include "GuiHost.h"
#include "RepaintGate.h"
#include "NativeEmbeddedParent.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace duskstudio
{
class Session;
class AudioEngine;
namespace imgui { class DuskPanelWindow; class MiniTimelineView; }

// A component that hosts a native child, with the bridges that carry what the child
// receives back to the shell window it sits in, the component's parent: the keys
// the child does not keep, the keyboard after a press, and the child's tooltips.
class NativeChildHost : public juce::Component
{
public:
    NativeChildHost();
    ~NativeChildHost() override;

    // Whether native children cover the whole component, so that a press anywhere on
    // it lands in one of them.
    virtual bool nativeChildrenFill() const { return false; }

    // The text of the tooltip the child has up beside it; empty while none is.
    const std::string& shellTooltipForScenario() const noexcept { return shownTooltip; }

protected:
    // Posts a key the child received, described as the shell's key handler reads
    // one, to the shell. Dropped while a covering surface is up.
    void forwardKeyToShell (const std::string& description);
    // Posts the keyboard's return to the shell: a press on a child moves the
    // system's focus into it, and the shell's shortcuts stop until it comes back.
    void returnFocusToShell();
    // Shows text beside the child at a point in this component's coordinates,
    // moved above or below the component when it would cover it; empty hides it.
    void showShellTooltip (const std::string& text, float x, float y);
    void hideShellTooltip();

private:
    struct Tooltip;
    std::unique_ptr<Tooltip> tooltip;
    std::string shownTooltip;
    std::shared_ptr<char> alive = std::make_shared<char>();
};

class MiniTimelineStrip final : public NativeChildHost, private dusk::Timer
{
public:
    MiniTimelineStrip (Session&, AudioEngine&);
    ~MiniTimelineStrip() override;

    void captureMarkerPaintForScenario (bool enabled) { capturePaint = enabled; }
    bool refreshRunningForScenario() const noexcept { return isTimerRunning(); }
    std::vector<scenario::MiniMarkerPaint> markerPaintForScenario() const;
    std::int64_t shownEndForScenario() const;
    bool clickSampleForScenario (std::int64_t);
    bool clickMarkerForScenario (int);
    bool pressKeyForScenario (const std::string& description);

    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;

    std::function<void (int)> onMarkerEdit;

private:
    static constexpr int kTimerHz = 30;

    void timerCallback() override;
    void showStateChanged();
    void syncWindow (bool allowOpen);
    void updateState();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    std::int64_t contentEndSamples() const noexcept;
    std::uint64_t regionSignature() const noexcept;
   #endif

    Session& session;
    AudioEngine& engine;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    std::unique_ptr<imgui::DuskPanelWindow> window;
    imgui::MiniTimelineView* view = nullptr;
   #endif
    platform::EmbeddedChildLatch latch;
    bool closing = false, capturePaint = false;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    std::int64_t contentEnd = 0;
    std::uint64_t scannedRegions = 0, scannedEdits = 0;
    double scannedRate = 0.0;
    bool contentScanned = false;
   #endif
    MeterTimerCount timerCount;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MiniTimelineStrip)
};
} // namespace duskstudio
