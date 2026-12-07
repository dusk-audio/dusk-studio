#pragma once

#include <memory>

namespace juce { class Graphics; }

namespace duskstudio::shell
{
class RasterImage;

std::shared_ptr<const RasterImage> makeRgbRaster (const unsigned char* rgb, int width, int height);
std::shared_ptr<const RasterImage> makeRgbaRaster (const unsigned char* rgba, int width, int height);
void paintRaster (juce::Graphics& target, const RasterImage&, float x, float y, float width, float height);
}
