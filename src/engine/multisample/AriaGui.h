#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio
{
// Plogue ARIA GUI XML widget model. Loosely follows the subset Karoryfer
// libraries (Swirly Drums) ship: StaticImage, StaticText, Slider, Knob,
// CommandButton, OptionMenu/OptionItem. Unknown tags are kept for
// labelled placeholders.
enum class AriaWidgetKind
{
    Unknown,
    StaticImage,
    StaticText,
    Slider,
    Knob,
    CommandButton,
    OptionMenu,
};

enum class AriaOrientation
{
    Vertical,
    Horizontal,
};

struct AriaOption
{
    std::string text;
    float value { 0.0f };   // normalized 0..1 CC value sent when picked
};

struct AriaBounds
{
    int x { 0 }, y { 0 }, width { 0 }, height { 0 };

    bool isEmpty() const noexcept { return width <= 0 || height <= 0; }
};

struct AriaWidget
{
    AriaWidgetKind kind { AriaWidgetKind::Unknown };
    std::string tagName;
    AriaBounds bounds;  // Knob dimensions can be derived from its filmstrip.

    // Common-ish attributes. Not every field applies to every kind;
    // unused fields stay at default.
    std::string image;
    std::string imageBg;
    std::string imageHandle;
    std::string text;
    std::uint32_t textColour { 0xffffffff };  // ARGB
    bool transparent { false };

    AriaOrientation orient { AriaOrientation::Vertical };

    int paramCC { -1 };   // 0..511, or -1 for unbound
    int frames { 1 };    // filmstrip frame count for Knob

    std::string command;
    std::string data0;

    std::vector<AriaOption> options;
};

struct AriaGuiDoc
{
    int width { 0 };
    int height { 0 };
    std::vector<AriaWidget> widgets;
    std::filesystem::path resourceDir;
    std::filesystem::path sourceFile;

    static std::optional<AriaGuiDoc> parse (const std::filesystem::path& xmlFile);

    // Synthesize a skin for a stock (non-ARIA) SFZ that declares a
    // <control> image= plus label_cc& entries: the image becomes the
    // background and each labelled CC gets an auto-placed knob + caption
    // laid out in a grid below it. Returns a doc with width/height sized
    // to fit. ccLabels = (cc number, caption) pairs.
    static AriaGuiDoc buildAutoSkin (const std::filesystem::path& bgImage,
                                     const std::vector<std::pair<int, std::string>>& ccLabels,
                                     int imageWidth, int imageHeight);
};
} // namespace duskstudio
