#include "DuskContextMenu.h"
#include "ContextMenuLayout.h"
#include "EmbeddedModal.h"
#include "MiniTimelineStrip.h"
#include "../foundation/MessageThread.h"
#include "../foundation/Text.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "NativeEditorEmbedScale.h"
 #include "imgui/ContextMenuView.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace duskstudio
{
namespace
{
namespace cm = contextmenu;

// The submenu opens into a second modal, so the menu it belongs to stays up beside it.
EmbeddedModal& sharedContextModal()
{
    static EmbeddedModal m { EmbeddedModal::BodyDrawsFrame {} };
    return m;
}
EmbeddedModal& sharedSubmenuModal()
{
    static EmbeddedModal m { EmbeddedModal::BodyDrawsFrame {} };
    return m;
}

dusk::MenuModel modelOf (const juce::PopupMenu& menu)
{
    dusk::MenuModel model;
    juce::PopupMenu::MenuItemIterator it (menu, false);
    while (it.next())
    {
        const auto& item = it.getItem();
        auto text = item.text.toStdString();
        if (item.isSeparator)
            model.addSeparator();
        else if (item.isSectionHeader)
            model.addHeader (std::move (text));
        else if (item.subMenu != nullptr)
            model.addSubMenu (std::move (text), modelOf (*item.subMenu), item.isEnabled);
        else if (item.colour.getARGB() != 0 && item.isEnabled)
            model.addColourItem (item.itemID, std::move (text), item.colour.getARGB(), item.isTicked, item.action);
        else
            model.addItem (item.itemID, std::move (text), item.isEnabled, item.isTicked, item.action);
    }
    return model;
}

int menusOpened = 0;

// What the menu reports, once, whichever of its levels the user ends it from.
struct OpenMenu
{
    std::function<void (int)> onResult;
    bool reported = false;
    bool dropdown = false;
    float dimAlpha = kEditorDimAlpha;
    // The native child host it was opened from, which must stay up behind every level.
    const NativeChildHost* openedFrom = nullptr;

    void pick (const std::function<void()>& action, int id)
    {
        if (std::exchange (reported, true)) return;
        if (action) action();
        if (onResult && id != 0) onResult (id);
    }

    void dismiss()
    {
        if (std::exchange (reported, true)) return;
        if (onResult) onResult (0);
    }
};

void dismissMenu (const std::shared_ptr<OpenMenu>& menu, bool restoreFocus = true)
{
    sharedSubmenuModal().close (restoreFocus);
    sharedContextModal().close (restoreFocus);
    menu->dismiss();
}

// One open level of the menu. Under the native UI it is the stand-in that keeps the
// menu in the modal stack - the dim, outside clicks, Escape and focus - while a native
// child over it draws the rows, takes their input and covers the other panels. It
// paints the rows itself only where no native child could be opened.
class DuskContextMenuPanel final : public juce::Component
{
public:
    DuskContextMenuPanel (std::vector<dusk::MenuItem> rows, std::shared_ptr<OpenMenu> owner, bool isSubmenu)
        : items (std::move (rows)), menu (std::move (owner)), submenu (isSubmenu)
    {
        setOpaque (true);
        setWantsKeyboardFocus (true);
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto size = imgui::contextMenuSize (items);
        setSize (static_cast<int> (size.x), static_cast<int> (size.y));
       #else
        const juce::Font font { juce::FontOptions (cm::kTextSize) };
        float widest = 0.0f;
        for (const auto& item : items)
            widest = std::max (widest, font.getStringWidthFloat (item.text));
        setSize (cm::width (items, static_cast<int> (std::ceil (widest))), cm::height (items));
       #endif
    }

    ~DuskContextMenuPanel() override
    {
        *alive = false;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        imgui::DuskPanelWindow::retire (std::move (window));
       #endif
    }

    // The modal takes the panel out of the window when it closes and destroys it a
    // tick later; the native child goes with the first.
    void parentHierarchyChanged() override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (getParentComponent() == nullptr && window != nullptr)
        {
            *alive = false;
            native = false;
            imgui::DuskPanelWindow::retire (std::move (window));
        }
       #endif
    }

    // Opens the native child over this panel, once the modal has put it in place.
    void present (int height, bool highlightFirst, const std::shared_ptr<dusk::MenuModel::Presentation>& presentation = {})
    {
        visibleHeight = height;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        juce::Component* top = getTopLevelComponent();
        const auto parent = top != nullptr ? embedscale::nativeParentHandle (*top) : 0;
        if (parent == 0)
            return;

        window = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-menu",
                                                            submenu ? "context-submenu" : "context-menu", "Menu");
        window->setShellKeys (imgui::PanelShellKeys::dialog);
        window->setKeepOnTop (true);
        window->setCoversPanels (menu->dimAlpha);
        const auto alivePanel = alive;
        imgui::DuskPanelWindow::Callbacks callbacks;
        callbacks.dismissed = [this, alivePanel]
        {
            dusk::callAsync ([this, alivePanel] { if (*alivePanel) dismissLevel(); });
        };
        callbacks.closed = [this, dismiss = callbacks.dismissed]
        {
            // An open dropdown leaves the editor visible over any fallback painting.
            if (std::exchange (native, false) && menu->dropdown)
                dismiss();
            else
                repaint();
        };
        callbacks.shortcut = [] (imgui::ShellShortcut shortcut) { dispatchShellShortcut (shortcut); };
        // A press back on this level closes the submenu beside it, as a press on the
        // window around them does.
        callbacks.pressed = [this, alivePanel]
        {
            dusk::callAsync ([this, alivePanel]
            {
                if (*alivePanel && *openSubmenuRow >= 0)
                    closeSubmenu (openSubmenuRow);
            });
        };
        callbacks.geometry = [this] { return geometry(); };
        window->setCallbacks (std::move (callbacks));

        imgui::ContextMenuLevel level;
        level.items = items;
        level.submenu = submenu;
        level.highlightFirst = highlightFirst;
        level.presentation = presentation;
        level.openSubmenuRow = openSubmenuRow;
        level.scrolled = scrolled;
        level.chosen = [this, alivePanel] (int row, bool byKeyboard)
        {
            dusk::callAsync ([this, alivePanel, row, byKeyboard] { if (*alivePanel) choose (row, byKeyboard); });
        };
        window->setView (imgui::makeContextMenuView (std::move (level)));
        if (! window->open (parent, geometry()))
        {
            window.reset();
            return;
        }
        native = true;
        if (presentation) presentation->open = alive;
        // The scenario step after the one that opened the menu waits for its first frames.
        window->expectInputForScenario();
        repaint();
       #else
        (void) highlightFirst;
        (void) presentation;
       #endif
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff1a1a22));
        g.setColour (juce::Colour (0xff3a3a44));
        g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), 4.0f, 1.0f);
        if (native)
            return;

        for (int i = 0; i < static_cast<int> (items.size()); ++i)
        {
            const auto& r = items[static_cast<std::size_t> (i)];
            const int y = shownRowTop (i);
            const int h = cm::rowHeight (r);
            if (r.kind == dusk::MenuItem::Kind::separator)
            {
                g.setColour (juce::Colour (0xff2a2a30));
                g.drawHorizontalLine (y + h / 2, 4.0f, static_cast<float> (getWidth()) - 4.0f);
                continue;
            }
            if (r.kind == dusk::MenuItem::Kind::header)
            {
                g.setColour (juce::Colour (0xff8090a0));
                g.setFont (juce::Font (juce::FontOptions (cm::kHeaderTextSize, juce::Font::bold)));
                g.drawText (dusk::text::toUpperCase (r.text), 10, y, getWidth() - 20, h,
                            juce::Justification::centredLeft, false);
                continue;
            }
            if (i == hoveredRow && r.enabled)
            {
                g.setColour (juce::Colour (0xff2a3a50));
                g.fillRect (2, y, getWidth() - 4, h);
            }
            g.setColour (juce::Colour (r.enabled ? 0xffffffffu : 0xff707080u));
            g.setFont (juce::Font (juce::FontOptions (cm::kTextSize)));
            g.drawText (r.text, cm::kTextX, y, getWidth() - cm::kTextX - 22, h,
                        juce::Justification::centredLeft, false);
            if (r.ticked)
            {
                g.setColour (juce::Colour (0xff60d060));
                g.fillEllipse (8.0f, static_cast<float> (y) + static_cast<float> (h) * 0.5f - 3.5f, 7.0f, 7.0f);
            }
            if (r.kind == dusk::MenuItem::Kind::submenu)
            {
                g.setColour (juce::Colour (0xffa0a0a8));
                const float ax = static_cast<float> (getWidth()) - 12.0f;
                const float ay = static_cast<float> (y) + static_cast<float> (h) * 0.5f;
                juce::Path arrow;
                arrow.addTriangle (ax, ay - 4.0f, ax, ay + 4.0f, ax + 5.0f, ay);
                g.fillPath (arrow);
            }
        }
    }

    // Drawn natively, the pointer is the native child's: X11 hands JUCE a copy of its motion.
    void mouseMove (const juce::MouseEvent& e) override
    {
        const int y = e.y;
        const bool moved = ! native && cm::scrollAtEdge (items, visibleHeight, y, *scrolled);
        const int row = native ? -1 : cm::shownRowAt (items, y, *scrolled);
        if (moved || row != hoveredRow)
        {
            hoveredRow = row;
            repaint();
        }
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        if (hoveredRow != -1)
        {
            hoveredRow = -1;
            repaint();
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (! native)
            choose (cm::shownRowAt (items, e.y, *scrolled), false);
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (native && window != nullptr)
            return window->takeKeptKey (key.getTextDescription().toStdString(),
                                        static_cast<std::uint32_t> (key.getTextCharacter()));
       #endif
        if (key == juce::KeyPress::escapeKey)
        {
            dismissLevel();
            return true;
        }
        return false;
    }

    void choose (int row, bool byKeyboard)
    {
        if (row < 0 || row >= static_cast<int> (items.size()) || ! cm::choosable (items[static_cast<std::size_t> (row)]))
            return;
        const auto& item = items[static_cast<std::size_t> (row)];
        if (item.kind == dusk::MenuItem::Kind::submenu)
        {
            openSubmenu (row, byKeyboard);
            return;
        }
        const auto action = item.action;
        const int id = item.id;
        const auto owner = menu;
        sharedSubmenuModal().close();
        sharedContextModal().close();
        owner->pick (action, id);
    }

    // Escape, or Left on a submenu: a submenu closes alone, the menu ends.
    void dismissLevel()
    {
        if (submenu)
            closeSubmenu (parentOpenRow);
        else
            dismissMenu (menu);
    }

    static void closeSubmenu (const std::shared_ptr<int>& parentRow)
    {
        if (parentRow != nullptr)
            *parentRow = -1;
        sharedSubmenuModal().close();
    }

    void dismissAll (bool restoreFocus = true) { dismissMenu (menu, restoreFocus); }
    bool openedFrom (const NativeChildHost& owner) const noexcept { return menu->openedFrom == &owner; }

    const std::vector<dusk::MenuItem>& rows() const noexcept { return items; }
    int shownRowTop (int row) const { return cm::shownRowTop (items, row, *scrolled); }

    void revealSelection (int height)
    {
        for (int i = 0; i < static_cast<int> (items.size()); ++i)
        {
            const auto& item = items[static_cast<std::size_t> (i)];
            if (! item.ticked) continue;
            const int bottom = cm::rowTop (items, i) + cm::rowHeight (item) + cm::kPad;
            *scrolled = static_cast<float> (std::max (0, bottom - height));
            break;
        }
    }
    bool drawnNatively() const noexcept { return native; }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::DuskPanelWindow* nativeWindow() const noexcept { return native ? window.get() : nullptr; }
   #endif

private:
    void openSubmenu (int row, bool byKeyboard)
    {
        juce::Component* host = getTopLevelComponent();
        if (host == nullptr)
            return;
        closeSubmenu (openSubmenuRow);
        *openSubmenuRow = row;

        auto panel = std::make_unique<DuskContextMenuPanel> (items[static_cast<std::size_t> (row)].submenu, menu, true);
        panel->parentOpenRow = openSubmenuRow;
        const int w = panel->getWidth();
        const int h = std::min (panel->getHeight(), std::max (cm::kMinHeight, host->getHeight() - 16));
        panel->setSize (w, h);

        // Beside this level, level with the row, flipped left where the window ends.
        const juce::Rectangle<int> mine = host->getLocalArea (this, getLocalBounds());
        int x = mine.getRight() + 2;
        if (x + w > host->getWidth() - 8)
            x = std::max (8, mine.getX() - w - 2);
        const int top = 8;
        const int bottom = std::max (top, host->getHeight() - h - 8);
        const int y = std::clamp (mine.getY() + cm::shownRowTop (items, row, *scrolled) - cm::kPad, top, bottom);

        auto* shown = panel.get();
        const auto parentRow = openSubmenuRow;
        sharedSubmenuModal().show (*host, std::move (panel), [parentRow] { closeSubmenu (parentRow); },
                                   true, true, 0.0f, false);
        sharedSubmenuModal().repositionBody ({ x, y });
        shown->present (h, byKeyboard);
    }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::DuskPanelWindow::Geometry geometry() const
    {
        juce::Component* top = getTopLevelComponent();
        if (top == nullptr || ! isShowing())
            return {};
        const auto child = embedscale::childGeometryFor (*top, top->getLocalArea (this, getLocalBounds()));
        return { child.x, child.y, child.width, child.height, child.scale };
    }

    std::unique_ptr<imgui::DuskPanelWindow> window;
   #endif

    std::vector<dusk::MenuItem> items;
    std::shared_ptr<OpenMenu> menu;
    bool submenu = false;
    bool native = false;
    int visibleHeight = 0;
    int hoveredRow = -1;
    std::shared_ptr<int> openSubmenuRow = std::make_shared<int> (-1);
    std::shared_ptr<float> scrolled = std::make_shared<float> (0.0f);
    std::shared_ptr<int> parentOpenRow;
    std::shared_ptr<bool> alive = std::make_shared<bool> (true);
};

void showContextMenuAt (const dusk::MenuModel& model,
                        juce::Component& host,
                        int screenX,
                        int screenY,
                        std::function<void (int)> onResult,
                        const NativeChildHost* openedFrom,
                        std::optional<int> bottomAbove = std::nullopt,
                        MenuOrigin origin = MenuOrigin::context)
{
    if (model.empty())
    {
        if (onResult) onResult (0);
        return;
    }

    ++menusOpened;
    auto menu = std::make_shared<OpenMenu>();
    menu->onResult = std::move (onResult);
    menu->openedFrom = openedFrom;
    menu->dropdown = model.dropdown.visibleRows > 0;
    if (menu->dropdown || origin == MenuOrigin::menuBar)
        menu->dimAlpha = 0.0f;
    auto panel = std::make_unique<DuskContextMenuPanel> (model.items(), menu, false);
    const int w = panel->getWidth();
    // Taller than the window, the menu takes the window's height and scrolls.
    int tallest = std::min (panel->getHeight(), std::max (cm::kMinHeight, host.getHeight() - 16));
    if (menu->dropdown)
        tallest = std::min (tallest, 2 * cm::kPad + model.dropdown.visibleRows * cm::kRowHeight);

    // Below and right of the anchor, above it where the window ends, and pulled in
    // from the right edge, so the whole menu stays inside the window.
    if (bottomAbove.has_value())
        *bottomAbove -= host.getScreenY();
    const auto placed = cm::place (screenY - host.getScreenY(), bottomAbove, tallest, host.getHeight());
    panel->setSize (w, placed.height);
    if (menu->dropdown) panel->revealSelection (placed.height);
    int x = screenX - host.getScreenX();
    if (x + w > host.getWidth() - 8)
        x = host.getWidth() - w - 8;
    x = std::max (8, x);
    const int y = placed.y;

    auto* shown = panel.get();
    sharedContextModal().show (host, std::move (panel), [menu] { dismissMenu (menu); }, true, true,
                               menu->dimAlpha, false, /*useOverlay*/ ! menu->dropdown);
    sharedContextModal().repositionBody ({ x, y });
    shown->present (placed.height, false, model.presentation);
    if (menu->dropdown && ! shown->drawnNatively())
        sharedContextModal().hideEditorsUnderBody();
}

DuskContextMenuPanel* openMenuForScenario()
{
    const auto& stack = EmbeddedModal::activeModalStack();
    return stack.empty() ? nullptr : dynamic_cast<DuskContextMenuPanel*> (stack.back()->getBody());
}
} // namespace

void showContextMenu (const juce::PopupMenu& menu,
                       juce::Component& target,
                       std::function<void (int)> onResult,
                       juce::Point<int> screenPos)
{
    auto* host = target.getTopLevelComponent();
    if (host == nullptr) host = &target;
    juce::Point<int> anchor = screenPos;
    if (anchor.x < 0 || anchor.y < 0)
    {
        const auto tb = target.getScreenBounds();
        anchor = { tb.getX(), tb.getBottom() + 2 };
    }
    showContextMenuAt (modelOf (menu), *host, anchor.x, anchor.y, std::move (onResult), nullptr);
}

void showContextMenu (const juce::PopupMenu& menu,
                       juce::Component& hostParent,
                       juce::Point<int> screenPos,
                       std::function<void (int)> onResult,
                       MenuOrigin origin)
{
    auto* host = hostParent.getTopLevelComponent();
    if (host == nullptr) host = &hostParent;
    showContextMenuAt (modelOf (menu), *host, screenPos.x, screenPos.y, std::move (onResult), nullptr, std::nullopt, origin);
}

void showContextMenu (dusk::MenuModel menu, NativeChildHost& owner, int x, int y, std::function<void (int)> onResult,
                      std::optional<int> bottomAbove)
{
    juce::Component* host = owner.getTopLevelComponent();
    if (host == nullptr || ! owner.isShowing())
    {
        if (onResult) onResult (0);
        return;
    }
    if (menu.dropdown.anchorHeight > 0)
    {
        bottomAbove = y - 2;
        y += menu.dropdown.anchorHeight + 2;
    }
    if (bottomAbove.has_value())
        *bottomAbove += owner.getScreenY();
    showContextMenuAt (menu, *host, owner.getScreenX() + x, owner.getScreenY() + y, std::move (onResult), &owner,
                       bottomAbove);
    // The press that opened the menu, and every later one on the children, reaches
    // the dim too under X11; a child closes the menu itself and must not see it
    // closed before its own press arrives.
    const auto [left, top, width, height] = owner.nativeChildArea();
    if (width > 0 && height > 0 && sharedContextModal().isOpen())
    {
        juce::Rectangle<int> area { left, top, width, height };
        area = host->getLocalArea (&owner, area);
        sharedContextModal().leaveNativeChildArea (area.getX(), area.getY(), area.getWidth(), area.getHeight());
    }
}

bool contextMenuOpen()
{
    return sharedContextModal().isOpen();
}

bool dismissContextMenu()
{
    auto* panel = openMenuForScenario();
    if (panel == nullptr) return false;
    panel->dismissAll();
    return true;
}

bool dismissContextMenuFrom (const NativeChildHost& owner)
{
    auto* panel = dynamic_cast<DuskContextMenuPanel*> (sharedContextModal().getBody());
    if (panel == nullptr || ! panel->openedFrom (owner)) return false;
    panel->dismissAll (false);
    return true;
}

std::vector<std::string> contextMenuItemsForScenario()
{
    std::vector<std::string> texts;
    if (const auto* panel = openMenuForScenario())
        for (const auto& row : panel->rows())
            texts.push_back (row.kind == dusk::MenuItem::Kind::separator ? "-" : row.text);
    return texts;
}

bool contextMenuItemEnabledForScenario (const std::string& text)
{
    const auto* panel = openMenuForScenario();
    return panel != nullptr && panel->isShowing() && cm::find (panel->rows(), text) >= 0;
}

bool contextMenuItemPointForScenario (const std::string& text, int& x, int& y)
{
    const auto* panel = openMenuForScenario();
    if (panel == nullptr || ! panel->isShowing())
        return false;
    const int row = cm::find (panel->rows(), text);
    if (row < 0)
        return false;
    x = panel->getWidth() / 2;
    y = panel->shownRowTop (row) + cm::rowHeight (panel->rows()[static_cast<std::size_t> (row)]) / 2;
    return true;
}

bool clickContextMenuItemForScenario (const std::string& text)
{
    auto* panel = openMenuForScenario();
    if (panel == nullptr || ! panel->isShowing())
        return false;
    const int row = cm::find (panel->rows(), text);
    if (row < 0)
        return false;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (auto* window = panel->nativeWindow())
        return window->clickControlOnceDrawnForScenario (text);
   #endif
    panel->choose (row, false);
    return true;
}

bool clickContextMenuAtForScenario (float xFraction, float yFraction)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (const auto* panel = openMenuForScenario())
        if (auto* window = panel->nativeWindow())
            return window->clickControlOnceDrawnForScenario ("at:" + std::to_string (xFraction) + "," + std::to_string (yFraction));
   #else
    (void) xFraction;
    (void) yFraction;
   #endif
    return false;
}

bool contextMenuKeyForScenario (const std::string& description)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (const auto* panel = openMenuForScenario())
        if (auto* window = panel->nativeWindow())
            return window->inputForScenario (description);
   #else
    (void) description;
   #endif
    return false;
}

int contextMenusOpenedForScenario()
{
    return menusOpened;
}

bool contextMenuNativeForScenario()
{
    const auto* panel = openMenuForScenario();
    return panel != nullptr && panel->drawnNatively();
}
} // namespace duskstudio
