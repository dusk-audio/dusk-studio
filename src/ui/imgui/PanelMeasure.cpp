#include "PanelMeasure.h"
#include "PanelText.h"

#ifndef DGL_NO_SHARED_RESOURCES
# include "src/Resources.hpp"
#endif

#include <cfloat>
#include <memory>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;

enum class Weight { regular, bold };

#ifndef DGL_NO_SHARED_RESOURCES
// Measurement is available before any window exists. The fonts live with their
// atlases for the process.
ImFont* bakeMeasuringFace (const char* data, unsigned int bytes, const ImWchar* glyphs)
{
    static constexpr float kMeasuringSize = 16.0f;
    auto atlas = std::make_unique<ImFontAtlas>();
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    config.OversampleH = 1;
    config.OversampleV = 1;
    auto* font = atlas->AddFontFromMemoryTTF (const_cast<char*> (data), static_cast<int> (bytes),
                                                    kMeasuringSize, &config, glyphs);
    if (font == nullptr || ! atlas->Build())
        return nullptr;
    (void) atlas.release();
    return font;
}
#endif

ImFont* measuringFace (Weight weight)
{
   #ifndef DGL_NO_SHARED_RESOURCES
    if (weight == Weight::bold)
    {
        static ImFont* const face = bakeMeasuringFace (daf_resources::dejavusans_bold_ttf,
                                                            daf_resources::dejavusans_bold_ttf_size,
                                                            dw::consoleGlyphRanges());
        return face;
    }
    static ImFont* const face = bakeMeasuringFace (daf_resources::dejavusans_ttf,
                                                        daf_resources::dejavusans_ttf_size,
                                                        dw::textEntryGlyphRanges());
    return face;
   #else
    (void) weight;
    return nullptr;
   #endif
}

float measure (const std::string& text, float size, Weight weight)
{
    const auto shown = displayText (text);
    if (auto* face = measuringFace (weight))
        return face->CalcTextSizeA (size, FLT_MAX, 0.0f, shown.c_str(), shown.c_str() + shown.size()).x;
    std::size_t characters = 0;
    for (const char c : shown)
        if ((static_cast<unsigned char> (c) & 0xc0) != 0x80) ++characters;
    return 0.62f * size * static_cast<float> (characters);
}
} // namespace

float measuredTextWidth (const std::string& text, float size)
{
    return measure (text, size, Weight::regular);
}

float measuredBoldTextWidth (const std::string& text, float size)
{
    return measure (text, size, Weight::bold);
}
} // namespace duskstudio::imgui
