#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <chrono>
#include <functional>

namespace duskstudio
{
inline constexpr float kEditorDimAlpha = 0.82f;

// Translucent black overlay used to "dim" the rest of the UI behind a modal
// surface (CallOutBox popups in TIMELINE mode, the TapeMachine gear modal,
// etc.). Sits as a sibling of the modal in the top-level component, sized
// to the parent's local bounds.
//
// onClick fires when the user clicks anywhere on the overlay - owners use
// this to dismiss whatever modal is being shadowed.
class DimOverlay final : public juce::Component
{
public:
    // Zero keeps a transparent click catcher. A visible dim uses at least the
    // shared modal darkness even when the caller requests a lighter overlay.
    explicit DimOverlay (float alpha = kEditorDimAlpha);

    void paint (juce::Graphics& g) override;
    void mouseDown (const juce::MouseEvent& e) override;
    void parentSizeChanged() override;

    // Region covered by an embedded native child window, in this overlay's
    // coordinates. JUCE selects XInput2 on the top-level while a raw X11
    // child (DAF/pugl, plugin editors) takes core events, so a press over the
    // child is delivered to both: the child acts on it AND the overlay sees an
    // XI2 press it must not read as a click-outside dismissal.
    void setNativeChildArea (juce::Rectangle<int> area);

    std::function<void()> onClick;

    // Any overlay took a press as a click outside what it dims a moment ago. Under
    // X11 a native child under the overlay gets its own copy of that press, which may
    // arrive after the overlay has gone.
    static bool pressJustTaken() noexcept;

    // The darkness it paints; zero for a transparent click catcher.
    float alpha() const noexcept { return fillAlpha; }

private:
    float fillAlpha;
    juce::Rectangle<int> nativeChildArea;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DimOverlay)
};
} // namespace duskstudio
