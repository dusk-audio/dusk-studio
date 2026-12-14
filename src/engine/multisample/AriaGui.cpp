#include "AriaGui.h"

#include "../../foundation/Fs.h"

#include <pugixml.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <string_view>

namespace duskstudio
{
namespace
{
std::uint32_t parseAriaColour (std::string_view text)
{
    const bool alphaLast = text.size() == 9 && text.front() == '#';
    if (alphaLast)
        text.remove_prefix (1);
    if (text.size() == 8)
    {
        std::uint32_t colour = 0;
        const auto end = text.data() + text.size();
        const auto result = std::from_chars (text.data(), end, colour, 16);
        if (result.ec == std::errc{} && result.ptr == end)
            return alphaLast ? (colour >> 8) | (colour << 24) : colour;
    }
    return 0xffffffff;
}

AriaWidget parseWidget (pugi::xml_node node)
{
    AriaWidget widget;
    widget.tagName = node.name();
    widget.bounds = { node.attribute ("x").as_int(), node.attribute ("y").as_int(),
                      node.attribute ("w").as_int(), node.attribute ("h").as_int() };
    if (widget.tagName == "StaticImage")
    {
        widget.kind = AriaWidgetKind::StaticImage;
        widget.image = node.attribute ("image").value();
        widget.transparent = node.attribute ("transparent").as_int() != 0;
    }
    else if (widget.tagName == "StaticText")
    {
        widget.kind = AriaWidgetKind::StaticText;
        widget.text = node.attribute ("text").value();
        widget.textColour = parseAriaColour (node.attribute ("color_text").value());
        widget.transparent = node.attribute ("transparent").as_int() != 0;
    }
    else if (widget.tagName == "Slider")
    {
        widget.kind = AriaWidgetKind::Slider;
        widget.paramCC = node.attribute ("param").as_int (-1);
        widget.imageHandle = node.attribute ("image_handle").value();
        widget.imageBg = node.attribute ("image_bg").value();
        if (dusk::text::toLowerCase (node.attribute ("orientation").value()) == "horizontal")
            widget.orient = AriaOrientation::Horizontal;
    }
    else if (widget.tagName == "Knob")
    {
        widget.kind = AriaWidgetKind::Knob;
        widget.paramCC = node.attribute ("param").as_int (-1);
        widget.image = node.attribute ("image").value();
        widget.frames = std::max (1, node.attribute ("frames").as_int (1));
    }
    else if (widget.tagName == "CommandButton")
    {
        widget.kind = AriaWidgetKind::CommandButton;
        widget.image = node.attribute ("image").value();
        widget.command = node.attribute ("command").value();
        widget.data0 = node.attribute ("data0").value();
    }
    else if (widget.tagName == "OptionMenu")
    {
        widget.kind = AriaWidgetKind::OptionMenu;
        widget.paramCC = node.attribute ("param").as_int (-1);
        for (const auto& child : node.children ("OptionItem"))
        {
            AriaOption option;
            option.text = child.attribute ("name").value();
            if (option.text.empty())
                option.text = child.attribute ("text").value();
            const float value = child.attribute ("value").as_float();
            option.value = std::isfinite (value) ? value : 0.0f;
            widget.options.push_back (std::move (option));
        }
    }
    return widget;
}

bool caption (const AriaWidget& widget)
{
    return widget.kind == AriaWidgetKind::StaticText && ! widget.bounds.isEmpty();
}

void fitCaptions (std::vector<AriaWidget>& widgets)
{
    // Some skins give captions overlapping boxes wider than their control
    // spacing. Keep each caption centred while reserving a gap to its peers.
    std::vector<int> textWidths (widgets.size(), 0);
    for (size_t i = 0; i < widgets.size(); ++i)
    {
        const auto& widget = widgets[i];
        if (! caption (widget))
            continue;
        const auto& bounds = widget.bounds;
        const auto centre = std::int64_t (bounds.x) + bounds.width / 2;
        auto& width = textWidths[i];
        width = bounds.width;
        for (const auto& other : widgets)
        {
            const auto& peer = other.bounds;
            if (! caption (other) || peer.y != bounds.y
                || peer.x >= std::int64_t (bounds.x) + bounds.width
                || bounds.x >= std::int64_t (peer.x) + peer.width)
                continue;
            const auto spacing = std::abs (std::int64_t (peer.x) + peer.width / 2 - centre);
            if (spacing > 0)
                width = static_cast<int> (std::min<std::int64_t> (width, std::max<std::int64_t> (1, spacing - 2)));
        }
    }
    for (size_t i = 0; i < widgets.size(); ++i)
    {
        const int width = textWidths[i];
        if (width <= 0)
            continue;
        auto& bounds = widgets[i].bounds;
        const auto centredX = std::int64_t (bounds.x) + bounds.width / 2 - width / 2;
        bounds.x = static_cast<int> (std::min<std::int64_t> (centredX, std::numeric_limits<int>::max()));
        bounds.width = width;
    }
}
}

std::optional<AriaGuiDoc> AriaGuiDoc::parse (const std::filesystem::path& xmlFile)
{
    std::error_code error;
    if (! std::filesystem::is_regular_file (dusk::fs::nativeIOPath (xmlFile), error))
        return std::nullopt;

    pugi::xml_document xml;
    if (! xml.load_file (dusk::fs::nativeIOPath (xmlFile).c_str()))
        return std::nullopt;

    const auto root = xml.document_element();
    if (std::string_view (root.name()) != "GUI")
        return std::nullopt;

    AriaGuiDoc doc;
    doc.sourceFile = xmlFile;
    doc.resourceDir = xmlFile.parent_path();
    doc.width = root.attribute ("w").as_int();
    doc.height = root.attribute ("h").as_int();
    static constexpr int kMaxDesignExtent = 16384;
    if (doc.width <= 0 || doc.height <= 0 || doc.width > kMaxDesignExtent || doc.height > kMaxDesignExtent)
        return std::nullopt;

    for (const auto& child : root.children())
        if (child.type() == pugi::node_element)
            doc.widgets.push_back (parseWidget (child));

    fitCaptions (doc.widgets);
    return doc;
}

AriaGuiDoc AriaGuiDoc::buildAutoSkin (const std::filesystem::path& bgImage,
                                       const std::vector<std::pair<int, std::string>>& ccLabels,
                                       int imageWidth, int imageHeight)
{
    AriaGuiDoc doc;
    doc.resourceDir = bgImage.parent_path();
    doc.sourceFile = bgImage;

    constexpr int kCellW = 76, kKnobSz = 48, kCapH = 16, kCellH = kKnobSz + kCapH + 8;
    const bool hasImage = imageWidth > 0 && imageHeight > 0;
    const int gridW = hasImage ? std::max (imageWidth, 480) : 480;
    const int perRow = gridW / kCellW;
    const int rows = static_cast<int> ((ccLabels.size() + static_cast<size_t> (perRow) - 1)
                                       / static_cast<size_t> (perRow));
    const int top = hasImage ? imageHeight : 0;
    doc.width = gridW;
    doc.height = top + rows * kCellH + 8;

    if (hasImage)
    {
        AriaWidget bg;
        bg.kind = AriaWidgetKind::StaticImage;
        bg.image = bgImage.filename().u8string();
        bg.bounds = { 0, 0, imageWidth, imageHeight };
        doc.widgets.push_back (std::move (bg));
    }

    for (size_t i = 0; i < ccLabels.size(); ++i)
    {
        const int col = static_cast<int> (i) % perRow;
        const int row = static_cast<int> (i) / perRow;
        const int cx = col * kCellW + (kCellW - kKnobSz) / 2;
        const int cy = top + 4 + row * kCellH;

        AriaWidget cap;
        cap.kind = AriaWidgetKind::StaticText;
        cap.text = ccLabels[i].second;
        cap.textColour = 0xffd0d0d4;
        cap.bounds = { col * kCellW, cy, kCellW, kCapH };
        doc.widgets.push_back (std::move (cap));

        AriaWidget knob;
        knob.kind = AriaWidgetKind::Knob;
        knob.paramCC = ccLabels[i].first;
        knob.bounds = { cx, cy + kCapH, kKnobSz, kKnobSz };
        doc.widgets.push_back (std::move (knob));
    }

    return doc;
}
} // namespace duskstudio
