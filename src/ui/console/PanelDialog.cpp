#include "PanelDialog.h"

#include "../a11y/AccessibilityBridge.h"
#include "../imgui/DuskPanelWindow.h"
#include "../../foundation/MessageThread.h"


namespace duskstudio::console
{
PanelDialog::PanelDialog (EditorShell s) : shell (std::move (s)) {}

PanelDialog::~PanelDialog()
{
    close();
}

void PanelDialog::build (Spec next, std::unique_ptr<imgui::DuskPanelView> view)
{
    close();
    spec = std::move (next);
    openFailure.clear();
    panel = std::make_unique<imgui::DuskPanelWindow> (spec.className, spec.logTag, spec.title);
    panel->setShellKeys (imgui::PanelShellKeys::dialog);
    panel->accessibility().setTitle (spec.title);

    // Raw `this`: close() retires the window, which drops these first.
    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.dismissed = [this]
    {
        later ([this]
        {
            if (spec.dismissed) spec.dismissed();
        });
    };
    // The child went by itself, from a graphics failure or its parent going.
    callbacks.closed = [this]
    {
        later ([this]
        {
            if (panel == nullptr || panel->isOpen()) return;
            panel.reset();
            uncover();
            if (spec.dismissed) spec.dismissed();
        });
    };
    callbacks.shortcut = [this] (imgui::ShellShortcut shortcut)
    {
        if (shell.shortcut) shell.shortcut (shortcut);
    };
    callbacks.geometry = [this]
    {
        const auto g = placed();
        if (panel != nullptr) panel->accessibility().setScaleFactor (g.scaleFactor);
        return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scaleFactor };
    };
    panel->setCallbacks (std::move (callbacks));
    panel->setView (std::move (view));
}

a11y::AccessibilityBridge* PanelDialog::accessibility()
{
    return panel != nullptr ? &panel->accessibility() : nullptr;
}

bool PanelDialog::open (float dimAlpha)
{
    if (panel == nullptr || panel->isOpen()) return isOpen();
    if (shell.beforeModal) shell.beforeModal();
    if (panel == nullptr) return false;
    if (shell.cover) shell.cover (spec.editor, dimAlpha);
    covered = true;
    const auto parent = shell.nativeParent ? shell.nativeParent() : std::uintptr_t {};
    const auto g = placed();
    panel->accessibility().setScaleFactor (g.scaleFactor);
    if (parent != 0 && g.width >= 2 && g.height >= 2
        && panel->open (parent, { g.x, g.y, g.width, g.height, g.scaleFactor }))
    {
        // The scenario step after the one that opened the dialog waits for its first frames.
        panel->expectInputForScenario();
        return true;
    }
    const auto why = panel->lastOpenFailure();
    close();
    openFailure = why;
    return false;
}

std::string PanelDialog::failure() const
{
    return openFailure;
}

void PanelDialog::close()
{
    ++generation;
    if (panel != nullptr)
        imgui::DuskPanelWindow::retire (std::move (panel));
    panel.reset();
    uncover();
}

bool PanelDialog::isOpen() const noexcept
{
    return panel != nullptr && panel->isOpen();
}

std::optional<EditorRef> PanelDialog::editor() const noexcept
{
    if (panel == nullptr) return std::nullopt;
    return spec.editor;
}

imgui::DuskPanelWindow* PanelDialog::window() const noexcept
{
    return isOpen() ? panel.get() : nullptr;
}

void PanelDialog::setShown (bool shown)
{
    if (isOpen() && panel->isShown() != shown)
        panel->setShown (shown);
}

void PanelDialog::dropList (dusk::MenuModel menu, DropBox where, std::function<void (int)> picked)
{
    const auto console = shell.consoleGeometry ? shell.consoleGeometry() : ChildGeometry {};
    if (! isOpen() || ! shell.dropList || console.scaleFactor <= 0.0)
    {
        if (picked) picked (0);
        return;
    }
    const auto g = placed();
    const auto top = plateToArea (g, console, where.x, where.top);
    const auto bottom = plateToArea (g, console, where.x, where.bottom);
    shell.dropList (std::move (menu), top[0], top[1], bottom[1], std::move (picked));
}

void PanelDialog::closeList()
{
    if (shell.closeList) shell.closeList();
}

bool PanelDialog::offerKey (const std::string& description, std::uint32_t character)
{
    auto* shown = window();
    if (shown == nullptr) return false;
    if (shown->offerShellKey (description, character) || shown->takeKeptKey (description, character))
    {
        shown->expectInputForScenario();
        return true;
    }
    return shown->claimsShellKey (description);
}

std::vector<int> PanelDialog::windowPointForScenario (int x, int y) const
{
    const auto console = shell.consoleGeometry ? shell.consoleGeometry() : ChildGeometry {};
    if (! isOpen() || console.scaleFactor <= 0.0) return {};
    const auto at = plateToArea (placed(), { 0, 0, 0, 0, console.scaleFactor }, x, y);
    return { at[0], at[1] };
}

ChildGeometry PanelDialog::placed() const
{
    if (panel == nullptr || ! shell.placePanel) return {};
    const auto plate = panel->plateSize();
    return shell.placePanel (plate.width, plate.height);
}

void PanelDialog::uncover()
{
    if (covered && shell.uncover) shell.uncover (spec.editor);
    covered = false;
}

void PanelDialog::later (std::function<void()> work)
{
    dusk::callAsync ([guard = std::weak_ptr<char> (alive), built = generation, this, callback = std::move (work)]
    {
        if (! guard.expired() && built == generation) callback();
    });
}
} // namespace duskstudio::console
