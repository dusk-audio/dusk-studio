#pragma once

#include "../../engine/multisample/AriaGui.h"
#include "../imgui/AtlasImage.h"

#include <functional>
#include <memory>
#include <string_view>
#include <unordered_map>

namespace duskstudio
{
namespace sfz { struct ArtworkPixels; }

class AriaSkin
{
public:
    struct Hdcc
    {
        std::function<float (int)> read;
        std::function<void (int, float)> write;
    };

    explicit AriaSkin (AriaGuiDoc);
    AriaSkin (const AriaSkin&) = delete;
    AriaSkin& operator= (const AriaSkin&) = delete;

    static std::unique_ptr<AriaSkin> autoSkin (const std::filesystem::path& image,
                                              const std::vector<std::pair<int, std::string>>& labels);

    ImVec2 preferredSize() const noexcept;
    void reserveAtlasImages (ImFontAtlas&);
    void rasteriseAtlasImages (ImFontAtlas&);
    void draw (DuskWidgets::Context&, ImVec2 origin, const Hdcc&, float fitScale = 1.0f);
    bool controlRectForScenario (std::string_view, ImVec2& min, ImVec2& max) const;
    bool menuOpen() const noexcept { return popupOpen; }

private:
    struct Image
    {
        std::shared_ptr<const sfz::ArtworkPixels> pixels;
        imgui::AtlasImage atlas;

        void draw (ImDrawList&, ImVec2 min, ImVec2 max, AriaBounds source,
                   ImU32 tint = IM_COL32_WHITE) const;
    };

    struct Control
    {
        const Image* image = nullptr;
        const Image* background = nullptr;
        const Image* handle = nullptr;
        AriaBounds frame;
        bool verticalStrip = true;
        float value = -1.0f;
        ImVec2 min, max;
    };

    AriaSkin (AriaGuiDoc, std::shared_ptr<const sfz::ArtworkPixels> background);
    const Image* loadImage (const std::string&);
    void drawSlider (DuskWidgets::Context&, const AriaWidget&, Control&, const Hdcc&);
    void drawKnob (DuskWidgets::Context&, const AriaWidget&, Control&, const Hdcc&);
    void drawMenu (DuskWidgets::Context&, const AriaWidget&, Control&, const Hdcc&);

    AriaGuiDoc doc;
    std::unordered_map<std::string, Image> images;
    std::vector<Control> controls;
    std::size_t imageBytes = 0;
    bool popupOpen = false;
};
} // namespace duskstudio
