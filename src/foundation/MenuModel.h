#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A context menu as data: what a menu offers, apart from whatever draws it.
// Items carry a result id, a tick, an enabled state, an optional colour
// swatch and an optional action; headers, separators and submenus sit among
// them. The same model drives the console's in-window menus and, through an
// adapter, the JUCE menus that remain.
namespace dusk
{
class MenuModel;

struct MenuItem
{
    enum class Kind
    {
        item,
        header,
        separator,
        submenu
    };

    Kind kind = Kind::item;
    std::string text;
    int id = 0;               // the result a pick returns; 0 for none
    bool enabled = true;
    bool ticked = false;
    std::uint32_t colour = 0; // 0xAARRGGBB swatch; 0 for none
    std::function<void()> action;
    std::vector<MenuItem> submenu;
};

class MenuModel
{
public:
    // A host that reopens a list at a moving anchor can follow the current
    // presentation without keeping its window alive.
    struct Presentation
    {
        std::weak_ptr<const bool> open;
        int highlighted = -1;
    };
    std::shared_ptr<Presentation> presentation;

    // A dropdown opens from the top left of its control and scrolls after this many rows.
    struct Dropdown
    {
        int anchorHeight = 0;
        int visibleRows = 0;
    };
    Dropdown dropdown;

    MenuModel& addItem (int id, std::string text, bool enabled = true, bool ticked = false,
                        std::function<void()> action = {})
    {
        MenuItem item;
        item.text = std::move (text);
        item.id = id;
        item.enabled = enabled;
        item.ticked = ticked;
        item.action = std::move (action);
        entries.push_back (std::move (item));
        return *this;
    }

    MenuModel& addColourItem (int id, std::string text, std::uint32_t argb, bool ticked = false,
                              std::function<void()> action = {})
    {
        addItem (id, std::move (text), true, ticked, std::move (action));
        entries.back().colour = argb;
        return *this;
    }

    MenuModel& addHeader (std::string text)
    {
        MenuItem item;
        item.kind = MenuItem::Kind::header;
        item.text = std::move (text);
        item.enabled = false;
        entries.push_back (std::move (item));
        return *this;
    }

    MenuModel& addSeparator()
    {
        MenuItem item;
        item.kind = MenuItem::Kind::separator;
        item.enabled = false;
        entries.push_back (std::move (item));
        return *this;
    }

    MenuModel& addSubMenu (std::string text, MenuModel sub, bool enabled = true)
    {
        MenuItem item;
        item.kind = MenuItem::Kind::submenu;
        item.text = std::move (text);
        item.enabled = enabled;
        item.submenu = std::move (sub.entries);
        entries.push_back (std::move (item));
        return *this;
    }

    const std::vector<MenuItem>& items() const noexcept { return entries; }
    bool empty() const noexcept { return entries.empty(); }

    // The item with this result id, in submenus too; null when none has it.
    const MenuItem* find (int id) const noexcept { return id == 0 ? nullptr : find (entries, id); }

    const MenuItem* findText (const std::string& text) const noexcept { return findText (entries, text); }

    // Runs the picked item's action. False when no enabled item has the id, or
    // it has no action: the caller then handles the result itself.
    bool trigger (int id) const
    {
        const auto* item = find (id);
        if (item == nullptr || ! item->enabled || ! item->action) return false;
        item->action();
        return true;
    }

private:
    static const MenuItem* find (const std::vector<MenuItem>& in, int id) noexcept
    {
        for (const auto& item : in)
        {
            if (item.kind == MenuItem::Kind::item && item.id == id) return &item;
            if (const auto* inner = find (item.submenu, id)) return inner;
        }
        return nullptr;
    }

    static const MenuItem* findText (const std::vector<MenuItem>& in, const std::string& text) noexcept
    {
        for (const auto& item : in)
        {
            if (item.kind != MenuItem::Kind::separator && item.text == text) return &item;
            if (const auto* inner = findText (item.submenu, text)) return inner;
        }
        return nullptr;
    }

    std::vector<MenuItem> entries;
};
} // namespace dusk
