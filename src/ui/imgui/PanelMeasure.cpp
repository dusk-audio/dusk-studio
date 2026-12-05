#include "PanelMeasure.h"
#include "PanelText.h"

#ifndef DGL_NO_SHARED_RESOURCES
# include "src/Resources.hpp"
#endif

#include <cfloat>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;

constexpr float kMeasuringSize = 16.0f;

// Loaded once more, outside any Dear ImGui context, to measure with. Never freed: it
// lives for the process.
ImFont* measuringFace()
{
   #ifndef DGL_NO_SHARED_RESOURCES
    static ImFont* const face = []() -> ImFont*
    {
        auto* atlas = new ImFontAtlas();
        ImFontConfig config;
        config.FontDataOwnedByAtlas = false;
        config.OversampleH = 1;
        config.OversampleV = 1;
        auto* font = atlas->AddFontFromMemoryTTF (const_cast<char*> (daf_resources::dejavusans_ttf),
                                                  static_cast<int> (daf_resources::dejavusans_ttf_size),
                                                  kMeasuringSize, &config, dw::textEntryGlyphRanges());
        return font != nullptr && atlas->Build() ? font : nullptr;
    }();
    return face;
   #else
    return nullptr;
   #endif
}
} // namespace

float measuredTextWidth (const std::string& text, float size)
{
    const auto shown = displayText (text);
    if (auto* face = measuringFace())
        return face->CalcTextSizeA (size, FLT_MAX, 0.0f, shown.c_str(), shown.c_str() + shown.size()).x;
    std::size_t characters = 0;
    for (const char c : shown)
        if ((static_cast<unsigned char> (c) & 0xc0) != 0x80) ++characters;
    return 0.62f * size * static_cast<float> (characters);
}
} // namespace duskstudio::imgui
