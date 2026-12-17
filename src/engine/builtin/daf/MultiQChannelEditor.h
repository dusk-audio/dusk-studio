#pragma once

#include "../DafPlugin.h"

namespace duskaudio { class SpectrumRing; }

namespace duskstudio::builtin
{
struct ChannelEqEditorView
{
    static constexpr int kTopTrim = 42;
    static constexpr int designHeight (bool britGraphShown, bool digital) noexcept
    {
        return (digital || britGraphShown ? 680 : 556) - kTopTrim;
    }
    static int designWidth() noexcept;

    using ResponseCurve = std::array<float, 96>;
    std::function<ResponseCurve()> response;
    std::function<const duskaudio::SpectrumRing*()> britSpectrum;
    void* digitalInstance = nullptr;
    std::function<int()> oversamplingFactor;
    std::function<double()> effectiveSampleRate;
    std::function<std::string()> uiPresets;
    std::function<std::string()> trackName;
    std::function<bool()> britGraphVisible;
    std::function<void()> toggleBritGraph;
};

std::unique_ptr<DafEditor> createChannelEqEditor (std::uintptr_t parent, std::uint32_t width,
                                                 std::uint32_t height, double scale, double sampleRate,
                                                 ChannelEqEditorView& view, DafEditorCallbacks callbacks);
}
