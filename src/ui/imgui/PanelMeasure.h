#pragma once

#include <string>

namespace duskstudio::imgui
{
// The width of `text` at `size` in the face the panels draw names in, measured before
// any window exists: a context menu or an alert is sized for the stand-in that holds
// its place in the modal stack before its native child opens.
float measuredTextWidth (const std::string& text, float size);
float measuredBoldTextWidth (const std::string& text, float size);
} // namespace duskstudio::imgui
