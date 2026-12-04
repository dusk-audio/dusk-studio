#pragma once

#include "../NativeRasterShell.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include <DearImGui/imgui.h>
 #if DUSKSTUDIO_HAS_DUSK_DSP
  #include <ui/DuskImGuiFont.hpp>
 #endif
#endif

#include <algorithm>
#include <cmath>
#include <map>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <tuple>
#include <vector>

namespace duskstudio::imgui
{
inline constexpr std::uint32_t kEqPanelBackground = 0xff141414;
inline constexpr int kConsoleToggleHeight = 21;
inline constexpr int kConsoleToggleMaxWidth = 36;
enum class EqPlate { caption, selection, raisedButton, latchedButton };

inline void paintEqPlate (void* target, int x, int y, int width, int height, EqPlate style)
{
    if (width <= 0 || height <= 0) return;
    using Key = std::tuple<int, int, EqPlate>;
    static std::map<Key, std::shared_ptr<const shell::RasterImage>> backgrounds;
    const Key key { width, height, style };
    auto found = backgrounds.find (key);
    if (found == backgrounds.end())
    {
        const auto shade = style == EqPlate::selection ? 237u : (kEqPanelBackground & 0xffu);
        std::vector<std::uint8_t> rgb (static_cast<std::size_t> (width * height * 3),
                                       static_cast<std::uint8_t> (shade));
        if (style == EqPlate::raisedButton || style == EqPlate::latchedButton)
        {
            const auto fill = [&] (int left, int top, int right, int bottom, std::uint32_t colour)
            {
                for (int row = top; row < bottom; ++row)
                    for (int col = left; col < right; ++col)
                    {
                        auto* pixel = rgb.data() + 3 * (row * width + col);
                        pixel[0] = static_cast<std::uint8_t> (colour >> 16);
                        pixel[1] = static_cast<std::uint8_t> (colour >> 8);
                        pixel[2] = static_cast<std::uint8_t> (colour);
                    }
            };
            const bool latched = style == EqPlate::latchedButton;
            fill (0, 1, width, height - 1, 0x090a0a);
            fill (1, 1, width - 1, height - 1, latched ? 0x192c20 : 0xacb1ac);
            fill (2, 2, width - 1, height - 1, latched ? 0x78977c : 0x343935);
            fill (2, latched ? 3 : 2, width - 2, height - (latched ? 2 : 4),
                  latched ? 0x375b40 : 0x5a605c);
        }
        // Window resizing can visit many widths. Keep only recent strip sizes.
        if (backgrounds.size() >= 96) backgrounds.clear();
        found = backgrounds.emplace (key, shell::makeRgbRaster (rgb.data(), width, height)).first;
    }
    shell::paintRaster (target, *found->second, static_cast<float> (x), static_cast<float> (y),
                        static_cast<float> (width), static_cast<float> (height));
}

template <typename Bounds, typename PaintCaption>
void paintConsoleToggle (void* target, const Bounds& face, const char* text, bool latched,
                         bool focused, const PaintCaption& paintCaption)
{
    if (face.isEmpty()) return;
    paintEqPlate (target, face.getX(), face.getY(), face.getWidth(), face.getHeight(),
                  latched ? EqPlate::latchedButton : EqPlate::raisedButton);
    const auto label = face.reduced (1).withSizeKeepingCentre (face.getWidth() - 2, 11);
    paintCaption (label.translated (0, latched ? 1 : -1), text);
    if (focused)
        paintEqPlate (target, face.getX() + 3, face.getBottom() - 3, face.getWidth() - 6, 1, EqPlate::selection);
}

#if DUSKSTUDIO_HAS_NATIVE_UI
// Fixed DAF font masks keep the strip legends sharp without a native window per track.
struct EqLegend
{
    std::shared_ptr<const shell::RasterImage> image;
    int width;
    int height;
};

inline EqLegend makeEqLegend (std::string_view text)
{
    struct GlyphAtlas
    {
        ImFontAtlas atlas;
        ImFont* font = nullptr;
        int extraStroke = 0;
        unsigned char* alpha = nullptr;
        int stride = 0, height = 0;

        GlyphAtlas()
        {
           #if DUSKSTUDIO_HAS_DUSK_DSP
            if (const char* path = duskdaf::findCrispFontPath())
            {
                ImFontConfig config;
                // The raster below reads one atlas texel per output pixel.
                config.OversampleH = config.OversampleV = 1;
                config.PixelSnapH = true;
                font = atlas.AddFontFromFileTTF (path, 13.f, &config);
            }
           #endif
            if (font == nullptr)
            {
                font = atlas.AddFontDefault();
                extraStroke = 1;
            }
            atlas.GetTexDataAsAlpha8 (&alpha, &stride, &height);
        }
    };
    static const GlyphAtlas glyphs;
    int width = glyphs.extraStroke;
    const int height = static_cast<int> (glyphs.font->FontSize);
    for (const char c : text)
        width += static_cast<int> (glyphs.font->FindGlyph (static_cast<unsigned char> (c))->AdvanceX);
    std::vector<std::uint8_t> rgba (static_cast<std::size_t> (width * height * 4), 0);
    int pen = 0;
    for (const char c : text)
    {
        const auto& glyph = *glyphs.font->FindGlyph (static_cast<unsigned char> (c));
        const int u = static_cast<int> (std::lround (glyph.U0 * static_cast<float> (glyphs.stride)));
        const int v = static_cast<int> (std::lround (glyph.V0 * static_cast<float> (glyphs.height)));
        const int w = static_cast<int> (std::lround ((glyph.U1 - glyph.U0) * static_cast<float> (glyphs.stride)));
        const int h = static_cast<int> (std::lround ((glyph.V1 - glyph.V0) * static_cast<float> (glyphs.height)));
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w + glyphs.extraStroke; ++x)
            {
                const auto dx = pen + static_cast<int> (glyph.X0) + x;
                const auto dy = static_cast<int> (glyph.Y0) + y;
                if (dx < 0 || dx >= width || dy < 0 || dy >= height) continue;
                auto* pixel = rgba.data() + 4 * (dy * width + dx);
                pixel[0] = pixel[1] = pixel[2] = 246;
                const auto* row = glyphs.alpha + (v + y) * glyphs.stride + u;
                const std::uint8_t ink = x < w ? row[x] : 0;
                const std::uint8_t previous = glyphs.extraStroke && x > 0 ? row[x - 1] : 0;
                pixel[3] = std::max ({ pixel[3], ink, previous });
            }
        pen += static_cast<int> (glyph.AdvanceX);
    }
    return { shell::makeRgbaRaster (rgba.data(), width, height), width, height };
}

inline void paintEqLegend (void* target, std::string_view text, int x, int y, int width, int height)
{
    if (width < 1 || height < 1) return;
    static std::map<std::string_view, EqLegend> legends; // Keys are strip caption literals.
    auto it = legends.find (text);
    if (it == legends.end()) it = legends.emplace (text, makeEqLegend (text)).first;
    const auto& legend = it->second;
    const float scale = std::min ({ 1.f, static_cast<float> (width) / static_cast<float> (legend.width),
                                   static_cast<float> (height) / static_cast<float> (legend.height) });
    const float w = std::round (scale * static_cast<float> (legend.width));
    const float h = std::round (scale * static_cast<float> (legend.height));
    shell::paintRaster (target, *legend.image, static_cast<float> (x + (width - static_cast<int> (w)) / 2),
                        static_cast<float> (y + (height - static_cast<int> (h)) / 2), w, h);
}
#endif
}
