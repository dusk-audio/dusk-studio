#include "PluginPickerModel.h"
#include "../engine/builtin/BuiltinRegistry.h"
#include "../foundation/Text.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace duskstudio::pluginpicker
{
namespace
{
constexpr int kPad = 10;
constexpr int kTitleHeight = 28;
constexpr int kFilterHeight = 28;
constexpr int kGroupWidth = 110;
constexpr int kActionsHeight = 32;
constexpr int kGap = 6;
constexpr int kScrollbarWidth = 8;
constexpr int kMinListHeight = 2 * kListInset + kHeaderHeight + kRowHeight;

bool isBuiltin (const PluginDescriptor& row)
{
    return row.backend == PluginBackend::Native && row.formatName == builtin::kFormatName;
}

int compareIgnoringCase (const std::string& a, const std::string& b)
{
    const auto lowerA = dusk::text::toLowerCaseLatin (a);
    const auto lowerB = dusk::text::toLowerCaseLatin (b);
    return lowerA < lowerB ? -1 : lowerB < lowerA ? 1 : 0;
}

void replaceHosted (std::vector<PluginDescriptor>& rows, const char* format,
                    std::vector<PluginDescriptor> native)
{
    rows.erase (std::remove_if (rows.begin(), rows.end(), [format] (const PluginDescriptor& row)
                {
                    return row.backend == PluginBackend::JuceLegacy && row.formatName == format;
                }),
                rows.end());
    rows.insert (rows.end(), std::make_move_iterator (native.begin()), std::make_move_iterator (native.end()));
}
} // namespace

std::vector<PluginDescriptor> mergeRows (RowSources sources)
{
    auto rows = std::move (sources.hosted);
    if (sources.clap.has_value())
        rows.insert (rows.end(), std::make_move_iterator (sources.clap->begin()),
                     std::make_move_iterator (sources.clap->end()));
    if (sources.lv2.has_value())
        replaceHosted (rows, "LV2", std::move (*sources.lv2));
    if (sources.vst3.has_value())
        replaceHosted (rows, "VST3", std::move (*sources.vst3));
    if (sources.audioUnit.has_value())
        replaceHosted (rows, "AudioUnit", std::move (*sources.audioUnit));
    if (sources.builtin.has_value())
        rows.insert (rows.end(), std::make_move_iterator (sources.builtin->begin()),
                     std::make_move_iterator (sources.builtin->end()));
    return rows;
}

std::string groupKey (const PluginDescriptor& row, Grouping grouping)
{
    // The built-in suite is what a user with nothing installed reaches for, so it is
    // findable without knowing who made it.
    if (isBuiltin (row))
        return kBuiltinGroup;
    if (grouping == Grouping::maker)
        return row.manufacturer.empty() ? std::string ("(unknown)") : row.manufacturer;
    auto category = dusk::text::trim (row.category);
    if (dusk::text::contains (category, "|"))
        category = dusk::text::trim (dusk::text::fromLastOccurrenceOf (category, "|", false));
    if (! category.empty())
        return category;
    return row.isInstrument ? "Instrument" : "Effect";
}

std::string formatTag (const PluginDescriptor& row)
{
    if (row.backend == PluginBackend::Native)
    {
        if (row.formatName == "LV2")
            return "LV2-Native";
        if (row.formatName == "VST3")
            return "VST3-Native";
        if (row.formatName == builtin::kFormatName)
            return kBuiltinGroup;
    }
    return row.formatName;
}

std::string rowLabel (const PluginDescriptor& row)
{
    if (row.formatName.empty())
        return row.name;
    return row.name + "  (" + formatTag (row) + ")";
}

Route routeFor (const PluginDescriptor& row, PluginKind kind)
{
    if (row.backend == PluginBackend::Native)
    {
        if (row.formatName == "AudioUnit") return Route::audioUnit;
        if (row.formatName == builtin::kFormatName) return Route::builtin;
        if (row.formatName == "CLAP") return Route::clap;
        if (row.formatName == "LV2") return Route::lv2;
        if (row.formatName == "VST3") return Route::vst3;
        return Route::none;
    }
    // The standard host's lists are filtered by kind already, but a stale cache entry
    // can carry a plug-in its maker has since reclassified.
    return row.isInstrument == (kind == PluginKind::Instruments) ? Route::hosted : Route::wrongKind;
}

std::string actionLabel (Action action)
{
    switch (action)
    {
        case Action::hardwareInsert: return "Hardware Insert";
        case Action::loadSoundfont: return "Load Soundfont";
        case Action::browse: return "Browse file...";
        case Action::scan: return "Scan plugins";
        case Action::close: return "Close";
    }
    return {};
}

std::string actionName (Action action)
{
    switch (action)
    {
        case Action::hardwareInsert: return "hardware-insert";
        case Action::loadSoundfont: return "load-soundfont";
        case Action::browse: return "browse";
        case Action::scan: return "scan";
        case Action::close: return "close";
    }
    return {};
}

Layout layout (bool hardwareInsert, bool soundfont, int width, int height)
{
    Layout laid;
    laid.width = width;
    laid.height = height;
    const int inner = std::max (0, width - 2 * kPad);
    laid.title = { kPad, kPad, inner, kTitleHeight };
    const int filterTop = kPad + kTitleHeight + kGap;
    laid.group = { width - kPad - kGroupWidth, filterTop, kGroupWidth, kFilterHeight };
    laid.filter = { kPad, filterTop, std::max (0, inner - kGroupWidth - kGap), kFilterHeight };
    const int listTop = filterTop + kFilterHeight + 8;
    const int listHeight = std::max (kMinListHeight, height - kPad - kActionsHeight - 8 - listTop);
    const int actionsTop = listTop + listHeight + 8;
    laid.list = { kPad, listTop, inner, listHeight };
    laid.scrollbar = { laid.list.x + laid.list.width - kScrollbarWidth, listTop, kScrollbarWidth, laid.list.height };

    struct Wanted { Action action; int width; };
    std::vector<Wanted> wanted;
    if (soundfont) wanted.push_back ({ Action::loadSoundfont, 140 });
    if (hardwareInsert) wanted.push_back ({ Action::hardwareInsert, 140 });
    wanted.push_back ({ Action::browse, 130 });
    wanted.push_back ({ Action::scan, 130 });
    wanted.push_back ({ Action::close, 90 });
    int total = kGap * static_cast<int> (wanted.size() - 1);
    for (const auto& w : wanted)
        total += w.width;
    int x = width - kPad;
    for (auto it = wanted.rbegin(); it != wanted.rend(); ++it)
    {
        // Every slot offers at most one of the optional two; both still fit, narrower.
        const int gaps = kGap * static_cast<int> (wanted.size() - 1);
        const int wide = total > inner ? it->width * std::max (0, inner - gaps) / (total - gaps) : it->width;
        x -= wide;
        laid.actions.insert (laid.actions.begin(), { it->action, { x, actionsTop, wide, kActionsHeight } });
        x -= kGap;
    }
    return laid;
}

Model::Model (std::vector<PluginDescriptor> rows, PluginKind kind, bool hardwareInsert, bool soundfont)
    : all (std::move (rows)), slotKind (kind), offersHardwareInsert (hardwareInsert), offersSoundfont (soundfont),
      laid (layout (hardwareInsert, soundfont))
{
    rebuild();
}

void Model::fitTo (int width, int height)
{
    if (width == laid.width && height == laid.height)
        return;
    laid = layout (offersHardwareInsert, offersSoundfont, width, height);
    offset = std::clamp (offset, 0, maxScroll());
    ++revision;
}

std::string Model::title() const
{
    return slotKind == PluginKind::Instruments ? "Insert instrument" : "Insert effect";
}

void Model::toggleGrouping()
{
    groupedBy = groupedBy == Grouping::maker ? Grouping::type : Grouping::maker;
    rebuild();
}

std::string Model::groupingText() const
{
    return groupedBy == Grouping::type ? "Group: Type" : "Group: Maker";
}

void Model::setFilter (std::string text)
{
    if (text == needle)
        return;
    needle = std::move (text);
    applyFilter();
}

void Model::focusFilter() noexcept
{
    filterFocusWanted = true;
    ++revision;
}

bool Model::takeFilterFocus() noexcept
{
    return std::exchange (filterFocusWanted, false);
}

void Model::rebuild()
{
    std::vector<std::size_t> order (all.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::vector<std::string> keys;
    keys.reserve (all.size());
    for (const auto& row : all)
        keys.push_back (groupKey (row, groupedBy));
    std::stable_sort (order.begin(), order.end(), [this, &keys] (std::size_t a, std::size_t b)
    {
        if (keys[a] != keys[b])
        {
            const bool builtinA = keys[a] == kBuiltinGroup;
            const bool builtinB = keys[b] == kBuiltinGroup;
            if (builtinA != builtinB)
                return builtinA;
            // Two spellings of one maker stay two headings, in a fixed order.
            const int folded = compareIgnoringCase (keys[a], keys[b]);
            return folded != 0 ? folded < 0 : keys[a] < keys[b];
        }
        return compareIgnoringCase (all[a].name, all[b].name) < 0;
    });

    grouped.clear();
    for (std::size_t i = 0; i < order.size(); ++i)
    {
        const auto at = order[i];
        if (i == 0 || keys[at] != keys[order[i - 1]])
            grouped.push_back ({ true, dusk::text::toUpperCaseLatin (keys[at]), 0 });
        grouped.push_back ({ false, rowLabel (all[at]), at });
    }
    applyFilter();
}

void Model::applyFilter()
{
    visible.clear();
    const auto lowered = dusk::text::toLowerCaseLatin (needle);
    for (std::size_t i = 0; i < grouped.size();)
    {
        if (! grouped[i].header)
        {
            ++i;
            continue;
        }
        const auto heading = i++;
        bool headed = false;
        for (; i < grouped.size() && ! grouped[i].header; ++i)
        {
            if (! lowered.empty() && ! dusk::text::contains (dusk::text::toLowerCaseLatin (grouped[i].text), lowered))
                continue;
            if (! headed)
                visible.push_back (grouped[heading]);
            headed = true;
            visible.push_back (grouped[i]);
        }
    }
    offset = std::clamp (offset, 0, maxScroll());
    ++revision;
}

int Model::contentHeight() const noexcept
{
    int total = 2 * kListInset;
    for (const auto& entry : visible)
        total += entry.header ? kHeaderHeight : kRowHeight;
    return total;
}

int Model::maxScroll() const noexcept
{
    return std::max (0, contentHeight() - laid.list.height);
}

void Model::scrollBy (int pixels)
{
    const int moved = std::clamp (offset + pixels, 0, maxScroll());
    if (moved == offset)
        return;
    offset = moved;
    ++revision;
}

std::vector<Placed> Model::placed (bool wholeOnly) const
{
    std::vector<Placed> out;
    int y = kListInset - offset;
    for (std::size_t i = 0; i < visible.size(); ++i)
    {
        const int height = visible[i].header ? kHeaderHeight : kRowHeight;
        const bool shown = wholeOnly ? (y >= 0 && y + height <= laid.list.height)
                                     : (y + height > 0 && y < laid.list.height);
        if (shown)
            out.push_back ({ i, y, height });
        y += height;
    }
    return out;
}

std::vector<Placed> Model::drawn() const { return placed (false); }
std::vector<Placed> Model::whole() const { return placed (true); }

std::optional<std::size_t> Model::entryAt (int y) const
{
    for (const auto& entry : drawn())
        if (y >= entry.y && y < entry.y + entry.height)
            return entry.index;
    return std::nullopt;
}

std::optional<Rect> Model::controlArea (const std::string& control) const
{
    if (control == "title")
        return Rect { laid.title.x, laid.title.y, std::min (20, laid.title.width), laid.title.height };
    if (control == "filter")
        return laid.filter;
    if (control == "group")
        return laid.group;
    if (control == "list")
        return laid.list;
    for (const auto& button : laid.actions)
        if (actionName (button.action) == control)
            return button.area;
    for (const auto& placed : whole())
    {
        const auto& entry = visible[placed.index];
        if (control == (entry.header ? "heading:" : "row:") + entry.text)
            return Rect { laid.list.x, laid.list.y + placed.y, laid.list.width - laid.scrollbar.width, placed.height };
    }
    return std::nullopt;
}

std::uint64_t Model::stamp() const noexcept
{
    return revision * 4u + (groupedBy == Grouping::type ? 1u : 0u);
}
} // namespace duskstudio::pluginpicker
