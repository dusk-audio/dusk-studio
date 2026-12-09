#pragma once

#include "../engine/PluginDescriptor.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// What the plug-in picker lists and how: the rows a slot is offered, their grouping,
// labels and filter, the list's scroll, and where everything sits, in design pixels.
namespace duskstudio::pluginpicker
{
// Effect slots (a channel strip in Mono or Stereo, an aux lane) list effects only:
// an instrument needs notes and does nothing as an audio insert. A MIDI track's slot
// lists instruments only.
enum class PluginKind { Effects, Instruments };

enum class Grouping { maker, type };

inline constexpr const char* kBuiltinGroup = "Built-In";

// The rows a picker is built from. `hosted` is the standard host's list of the slot's
// kind. A native list is present when the surface hosts that format itself; a native
// LV2, VST3 or AU list then replaces the standard host's rows of that format, so each
// plug-in is listed once.
struct RowSources
{
    std::vector<PluginDescriptor> hosted;
    std::optional<std::vector<PluginDescriptor>> clap, lv2, vst3, audioUnit, builtin;
};

std::vector<PluginDescriptor> mergeRows (RowSources sources);

// The heading a row sorts under: the Built-In section under either grouping, else the
// maker, or the most specific token of the category ("Fx|EQ" is "EQ").
std::string groupKey (const PluginDescriptor& row, Grouping grouping);
// "VST3", "LV2-Native", "Built-In": what the row's label names its format by.
std::string formatTag (const PluginDescriptor& row);
// "Name  (Format)".
std::string rowLabel (const PluginDescriptor& row);

// Where a picked row goes.
// A native row of a format no native host takes goes nowhere.
enum class Route { builtin, audioUnit, clap, lv2, vst3, hosted, wrongKind, none };
Route routeFor (const PluginDescriptor& row, PluginKind kind);

enum class Action { hardwareInsert, loadSoundfont, browse, scan, close };

std::string actionLabel (Action action);
// What a scenario and the accessibility tree call the action.
std::string actionName (Action action);

struct Rect
{
    int x = 0, y = 0, width = 0, height = 0;

    bool contains (float px, float py) const noexcept
    {
        return px >= static_cast<float> (x) && py >= static_cast<float> (y)
            && px < static_cast<float> (x + width) && py < static_cast<float> (y + height);
    }
};

struct ActionButton
{
    Action action;
    Rect area;
};

struct Layout
{
    int width = 0, height = 0;
    Rect title, filter, group, list, scrollbar;
    // Left to right.
    std::vector<ActionButton> actions;
};

inline constexpr int kPanelWidth = 560;
inline constexpr int kPanelHeight = 540;

// The panel with Close, Scan plugins and Browse file... always, and Hardware Insert
// and Load Soundfont where the slot offers them. A size other than the panel's own
// widens or narrows the list and the actions with it.
Layout layout (bool hardwareInsert, bool soundfont, int width = kPanelWidth, int height = kPanelHeight);

inline constexpr int kRowHeight = 22;
inline constexpr int kHeaderHeight = 22;
inline constexpr int kListInset = 6;
// What one unit of the window's wheel scrolls. A unit is a notch on every platform and
// twenty points of a macOS trackpad. Two rows a notch keep the wheel's step from before
// the native picker, so a trackpad point scrolls about two pixels.
inline constexpr int kWheelUnitPixels = 2 * kRowHeight;

struct Entry
{
    bool header = false;
    // A heading's text as it is drawn, in capitals; a row's label.
    std::string text;
    // The row in Model::rows() a non-heading entry picks.
    std::size_t row = 0;
};

// An entry where the list draws it: y from the top of the list's area.
struct Placed
{
    std::size_t index = 0;
    int y = 0, height = 0;
};

class Model
{
public:
    Model (std::vector<PluginDescriptor> rows, PluginKind kind, bool hardwareInsert, bool soundfont);

    const std::vector<PluginDescriptor>& rows() const noexcept { return all; }
    PluginKind kind() const noexcept { return slotKind; }
    const Layout& laidOut() const noexcept { return laid; }
    // Lays the panel out in the size it was given, in design pixels.
    void fitTo (int width, int height);
    std::string title() const;

    Grouping grouping() const noexcept { return groupedBy; }
    void toggleGrouping();
    std::string groupingText() const;

    const std::string& filter() const noexcept { return needle; }
    // Asks the view to put the keyboard in the filter on its next frame, as assistive
    // technology does when it moves the focus there.
    void focusFilter() noexcept;
    bool takeFilterFocus() noexcept;
    // Case-insensitive on the label, Latin letters included; a heading stays only while
    // a row under it does.
    void setFilter (std::string text);

    const std::vector<Entry>& shown() const noexcept { return visible; }

    int scroll() const noexcept { return offset; }
    int maxScroll() const noexcept;
    void scrollBy (int pixels);

    // Every entry the list's area shows any of, and only those it shows whole.
    std::vector<Placed> drawn() const;
    std::vector<Placed> whole() const;
    // The entry at y down the list's area, if any.
    std::optional<std::size_t> entryAt (int y) const;

    // Where a control is, for a scenario: "title", "filter", "group", "list", an action
    // by its name, or "row:<label>" or "heading:<text>" for an entry the list shows whole.
    std::optional<Rect> controlArea (const std::string& control) const;

    // Everything the panel draws from the model, folded into one value.
    std::uint64_t stamp() const noexcept;

private:
    void rebuild();
    void applyFilter();
    int contentHeight() const noexcept;
    std::vector<Placed> placed (bool wholeOnly) const;

    std::vector<PluginDescriptor> all;
    PluginKind slotKind;
    bool offersHardwareInsert, offersSoundfont;
    Layout laid;
    Grouping groupedBy = Grouping::maker;
    std::string needle;
    std::vector<Entry> grouped, visible;
    int offset = 0;
    bool filterFocusWanted = false;
    std::uint64_t revision = 0;
};
} // namespace duskstudio::pluginpicker
