#include "AuxSourcesView.h"

#include "../a11y/AccessibilityBridge.h"
#include "../imgui/PanelText.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace duskstudio::console
{
namespace
{
namespace dw = DuskWidgets;

constexpr ImU32 kLaneFill = IM_COL32 (0x18, 0x18, 0x20, 0xff);
constexpr ImU32 kPlateFill = IM_COL32 (0x14, 0x14, 0x18, 0xff);
constexpr ImU32 kPlateEdge = IM_COL32 (0x2a, 0x2a, 0x2e, 0xff);
constexpr ImU32 kHeader = IM_COL32 (0xb0, 0xb0, 0xb8, 0xff);
constexpr ImU32 kNumberOn = IM_COL32 (0xff, 0xff, 0xff, 0xff);
constexpr ImU32 kNumberOff = IM_COL32 (0x70, 0x70, 0x78, 0xff);
constexpr ImU32 kTextOn = IM_COL32 (0xe0, 0xe0, 0xe4, 0xff);
constexpr ImU32 kNameOff = IM_COL32 (0x60, 0x60, 0x68, 0xff);
constexpr ImU32 kValueOff = IM_COL32 (0x50, 0x50, 0x58, 0xff);
constexpr ImU32 kMeterWell = IM_COL32 (0x18, 0x18, 0x20, 0xff);

// The colour at `alpha`, whatever alpha it carried.
ImU32 fromArgb (std::uint32_t c, float alpha)
{
    const auto a = static_cast<int> (std::lround (255.0f * std::clamp (alpha, 0.0f, 1.0f)));
    return IM_COL32 ((c >> 16) & 255, (c >> 8) & 255, c & 255, a);
}

a11y::Bounds boundsOf (const Rect& r)
{
    return { (double) r.x, (double) r.y, (double) r.w, (double) r.h };
}

const std::string& trackNumber (int track)
{
    static const auto numbers = []
    {
        std::array<std::string, SessionLayout::kNumTracks> all;
        for (std::size_t i = 0; i < all.size(); ++i) all[i] = std::to_string (i + 1);
        return all;
    }();
    return numbers[(std::size_t) track];
}

// Track N from 1 in "row.N", and what follows it.
std::optional<int> rowNamed (const std::string& control, std::string& part)
{
    if (control.rfind ("row.", 0) != 0) return std::nullopt;
    char* end = nullptr;
    const long track = std::strtol (control.c_str() + 4, &end, 10);
    if (end == control.c_str() + 4 || track < 1 || track > SessionLayout::kNumTracks) return std::nullopt;
    part = end;
    return static_cast<int> (track - 1);
}
} // namespace

AuxSourcesView::AuxSourcesView (std::shared_ptr<auxlane::SourcesModel> m) : model (std::move (m))
{
    laid = model->layout();
}

ImVec2 AuxSourcesView::preferredSize() const
{
    const auto plate = model->layout().plate;
    return { static_cast<float> (plate.w), static_cast<float> (plate.h) };
}

ImVec2 AuxSourcesView::at (int x, int y) const noexcept
{
    return { drawnOrigin.x + static_cast<float> (x) * drawnScale, drawnOrigin.y + static_cast<float> (y) * drawnScale };
}

std::optional<std::uint64_t> AuxSourcesView::liveStamp()
{
    model->sample();
    imgui::StampHash hash;
    hash.add (model->generation()).add (capturing);
    return hash.value;
}

void AuxSourcesView::captureRowsForScenario (bool enabled)
{
    capturing = enabled;
    drawnRows.clear();
}

float AuxSourcesView::drawnLevelForScenario (int track) const
{
    return track >= 0 && track < (int) drawnLevels.size() ? drawnLevels[(std::size_t) track] : -1.0f;
}

void AuxSourcesView::draw (dw::Context& ctx, ImVec2 origin, ImVec2 size)
{
    drawnOrigin = origin;
    drawnScale = ctx.scale;
    model->setSize (static_cast<int> (std::lround (size.x / ctx.scale)),
                    static_cast<int> (std::lround (size.y / ctx.scale)));
    laid = model->layout();
    if (capturing) drawnRows.clear();
    drawnLevels.assign ((std::size_t) SessionLayout::kNumTracks, -1.0f);

    auto& dl = *ctx.dl;
    dl.AddRectFilled (origin, { origin.x + size.x, origin.y + size.y }, kLaneFill);
    const auto plateTl = at (laid.plate.x, laid.plate.y), plateBr = at (laid.plate.right(), laid.plate.bottom());
    dl.AddRectFilled (plateTl, plateBr, kPlateFill, ctx.s (4.0f));
    dl.AddRect (plateTl, plateBr, kPlateEdge, ctx.s (4.0f), 0, ctx.s (1.0f));

    ImFont* const title = ctx.fonts->titleBold != nullptr ? ctx.fonts->titleBold
                        : (ctx.fonts->title != nullptr ? ctx.fonts->title : ImGui::GetFont());
    const float titlePx = ctx.s (12.0f);
    const auto headerTl = at (laid.header.x, laid.header.y);
    dl.AddText (title, titlePx,
                { std::round (headerTl.x), std::round (headerTl.y + (ctx.s ((float) laid.header.h) - titlePx) * 0.5f) },
                kHeader, "SEND SOURCES");

    ImFont* const label = ctx.fonts->label != nullptr ? ctx.fonts->label : ImGui::GetFont();
    ImFont* const names = imgui::nameFace (*ctx.fonts);
    const float px = ctx.s (11.0f);
    const auto centredY = [&] (const Rect& r)
    {
        return std::round (at (r.x, r.y).y + (ctx.s ((float) r.h) - px) * 0.5f);
    };

    for (std::size_t track = 0; track < laid.rows.size(); ++track)
    {
        const auto& row = laid.rows[track];
        const auto& shown = model->row ((int) track);
        const auto& number = trackNumber ((int) track);

        const auto swatch = row.swatch.reduced (2, 4);
        dl.AddRectFilled (at (swatch.x, swatch.y), at (swatch.right(), swatch.bottom()),
                          fromArgb (shown.colour, shown.sendOn ? 0.9f : 0.35f));
        dw::text (ctx, label, px, { at (row.swatch.x, 0).x, centredY (row.swatch) }, ctx.s ((float) row.swatch.w),
                  shown.sendOn ? kNumberOn : kNumberOff, number.c_str());

        const auto& displayName = shown.shownName;
        const auto nameArea = row.name.reduced (4, 0);
        if (names != nullptr)
        {
            const auto cut = imgui::panelText (displayName, names, px, ctx.s ((float) nameArea.w), "...");
            dl.AddText (names, px, { std::round (at (nameArea.x, 0).x), centredY (nameArea) },
                        shown.sendOn ? kTextOn : kNameOff, cut.c_str());
        }

        dw::text (ctx, label, px, { at (row.value.x, 0).x, centredY (row.value) }, ctx.s ((float) row.value.w),
                  shown.sendOn ? kTextOn : kValueOff, shown.value.c_str(), dw::Align::right);

        if (! row.meter.isEmpty())
        {
            const auto tl = at (row.meter.x, row.meter.y), br = at (row.meter.right(), row.meter.bottom());
            dl.AddRectFilled (tl, br, kMeterWell);
            if (shown.sendOn)
            {
                const long fill = std::lround (static_cast<float> (row.meter.w) * shown.level);
                drawnLevels[track] = static_cast<float> (fill) / static_cast<float> (row.meter.w);
                if (fill > 0)
                    dl.AddRectFilled (tl, at (row.meter.x + (int) fill, row.meter.bottom()),
                                      fromArgb (auxlane::meterColour (shown.level), 0.85f));
            }
        }
        if (capturing) drawnRows.push_back (auxSourceRowText (*model, (int) track));
    }
}

bool AuxSourcesView::controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const
{
    if (drawnScale <= 0.0f) return false;
    Rect r;
    std::string part;
    if (control == "header")
        r = laid.header;
    else if (const auto track = rowNamed (control, part); track.has_value() && *track < (int) laid.rows.size())
    {
        const auto& row = laid.rows[(std::size_t) *track];
        if (part.empty()) r = row.row;
        else if (part == ".meter") r = row.meter;
        else if (part == ".value") r = row.value;
        else return false;
    }
    if (r.isEmpty()) return false;
    min = at (r.x, r.y);
    max = at (r.right(), r.bottom());
    return true;
}

bool AuxSourcesView::controlPointForScenario (const std::string& control, ImVec2& point, float position) const
{
    ImVec2 min, max;
    if (! controlRectForScenario (control, min, max)) return false;
    point = { min.x + (max.x - min.x) * std::clamp (position, 0.0f, 1.0f), (min.y + max.y) * 0.5f };
    return true;
}

std::string auxSourceRowText (const auxlane::SourcesModel& model, int track)
{
    const auto laid = model.layout();
    const auto& shown = model.row (track);
    const bool meter = track < (int) laid.rows.size() && ! laid.rows[(std::size_t) track].meter.isEmpty();
    return trackNumber (track) + "\t" + shown.shownName + "\t" + shown.value + (meter ? "\tmeter" : "\tno meter");
}

std::vector<a11y::Node> auxSourcesNodes (const auxlane::SourcesModel& model)
{
    const auto laid = model.layout();
    const std::string group = "aux." + std::to_string (model.lane()) + ".sources";
    std::vector<a11y::Node> nodes;
    a11y::Node root;
    root.id = group;
    root.label = "Aux " + std::to_string (model.lane() + 1) + " send sources";
    root.help = "Every channel's send to this aux, with its level and input meter";
    root.bounds = boundsOf (laid.plate);
    nodes.push_back (std::move (root));
    for (int track = 0; track < SessionLayout::kNumTracks; ++track)
    {
        const auto& shown = model.row (track);
        a11y::Node node;
        node.id = group + "." + std::to_string (track + 1);
        node.parent = group;
        node.role = a11y::Role::text;
        const auto number = std::to_string (track + 1);
        node.label = shown.shownName == "Trk " + number ? "Track " + number : "Track " + number + " " + shown.shownName;
        node.valueText = shown.sendOn ? shown.value : "No send";
        if (track < (int) laid.rows.size()) node.bounds = boundsOf (laid.rows[(std::size_t) track].row);
        nodes.push_back (std::move (node));
    }
    return nodes;
}

void attachAuxSourcesAccessibility (a11y::AccessibilityBridge& bridge, std::shared_ptr<auxlane::SourcesModel> model)
{
    std::weak_ptr<auxlane::SourcesModel> weak = model;
    bridge.setRefresh ([weak, &bridge, published = std::make_shared<std::vector<a11y::Node>>()]
    {
        const auto self = weak.lock();
        if (self == nullptr) return;
        auto nodes = auxSourcesNodes (*self);
        if (! published->empty() && a11y::sameTree (nodes, *published)) return;
        *published = nodes;
        bridge.setTree (std::move (nodes), 1);
    });
    bridge.setActionHandler ([] (const std::string&, std::uint64_t, a11y::Action, double, const std::string&)
    {
        return a11y::ActionResult::unsupported;
    });
}
} // namespace duskstudio::console
