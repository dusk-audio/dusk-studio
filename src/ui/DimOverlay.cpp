#include "DimOverlay.h"

#include <algorithm>

namespace duskstudio
{
namespace
{
std::chrono::steady_clock::time_point lastPress {};
} // namespace

bool DimOverlay::pressJustTaken() noexcept
{
    static constexpr auto kSamePress = std::chrono::milliseconds (300);
    return std::chrono::steady_clock::now() - lastPress < kSamePress;
}

DimOverlay::DimOverlay (float alpha)
    : fillAlpha (alpha > 0.0f ? std::clamp (alpha, kEditorDimAlpha, 1.0f) : 0.0f)
{
    setInterceptsMouseClicks (true, false);
    setWantsKeyboardFocus (false);
    setOpaque (false);
}

void DimOverlay::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colours::black.withAlpha (fillAlpha));
}

void DimOverlay::mouseDown (const juce::MouseEvent& e)
{
    if (nativeChildArea.contains (e.getPosition()))
        return;
    lastPress = std::chrono::steady_clock::now();

    // Local copy BEFORE invoking - the handler may destroy this overlay
    // (and with it the member std::function) mid-call. Same idiom as
    // EmbeddedModal's dim onClick.
    if (auto cb = onClick) cb();
}

void DimOverlay::setNativeChildArea (juce::Rectangle<int> area)
{
    nativeChildArea = area;
}

void DimOverlay::parentSizeChanged()
{
    if (auto* p = getParentComponent())
        setBounds (p->getLocalBounds());
}
} // namespace duskstudio
