#include "AccessibilityFixture.h"
#include "AccessibilityBridge.h"
#include "../../foundation/MessageThread.h"

#include <DearImGui.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <system_error>
#include <utility>

namespace duskstudio::a11y
{
namespace
{
constexpr int kRows = 8;
constexpr float kRowHeight = 22.0f;
// Three rows show; the fourth starts at the list's bottom edge and so does not.
constexpr float kListHeight = kRowHeight * 3.0f;
constexpr double kLevelStep = 0.05;

std::string percentText (double level)
{
    return std::to_string (static_cast<int> (std::lround (level * 100.0))) + " percent";
}

std::string decibelText (double level)
{
    if (level <= 0.0)
        return "minus infinity dB";
    char text[32];
    std::snprintf (text, sizeof (text), "%.1f dB", 20.0 * std::log10 (level));
    return text;
}

std::string actionName (Action action)
{
    switch (action)
    {
        case Action::press:        return "press";
        case Action::toggle:       return "toggle";
        case Action::setValue:     return "setValue";
        case Action::setValueText: return "setValueText";
        case Action::increment:    return "increment";
        case Action::decrement:    return "decrement";
        case Action::showMenu:     return "showMenu";
        case Action::focus:        return "focus";
    }
    return "unknown";
}
} // namespace

struct AccessibilityFixture::State
{
    std::filesystem::path directory;
    imgui::DuskPanelWindow* window = nullptr;
    bool mute = false;
    bool decibels = false;
    int presses = 0;
    double level = 0.5;
    std::string focused;
    std::map<std::string, Bounds> drawn;
    std::string published;
    std::vector<std::string> actions;
    bool readyWritten = false;

    std::string levelText() const { return decibels ? decibelText (level) : percentText (level); }

    std::vector<Node> nodes() const
    {
        const auto at = [this] (const std::string& id)
        {
            const auto found = drawn.find (id);
            return found != drawn.end() ? found->second : Bounds {};
        };
        std::vector<Node> list;
        const auto add = [&] (Node node)
        {
            node.bounds = at (node.id);
            node.focused = node.id == focused;
            list.push_back (std::move (node));
        };

        Node muteNode;
        muteNode.id = "mute";
        muteNode.role = Role::toggle;
        muteNode.label = "Mute";
        muteNode.help = "Silences the fixture";
        muteNode.checked = mute;
        muteNode.actions = Action::toggle | Action::focus;
        add (muteNode);

        Node units;
        units.id = "units";
        units.role = Role::toggle;
        units.label = "Show decibels";
        units.checked = decibels;
        units.actions = Action::toggle | Action::focus;
        add (units);

        Node freeze;
        freeze.id = "freeze";
        freeze.role = Role::button;
        freeze.label = "Freeze";
        freeze.actions = Action::press | Action::focus;
        add (freeze);

        Node levelNode;
        levelNode.id = "level";
        levelNode.role = Role::slider;
        levelNode.label = "Level";
        levelNode.valueText = levelText();
        levelNode.value = level;
        levelNode.minimum = 0.0;
        levelNode.maximum = 1.0;
        levelNode.step = kLevelStep;
        levelNode.actions = Action::setValue | Action::increment | Action::decrement | Action::focus;
        add (levelNode);

        Node status;
        status.id = "status";
        status.role = Role::text;
        status.label = "Status";
        status.valueText = "Pressed " + std::to_string (presses) + (presses == 1 ? " time" : " times");
        add (status);

        Node offscreen;
        offscreen.id = "offscreen";
        offscreen.role = Role::button;
        offscreen.label = "Offscreen";
        offscreen.actions = static_cast<unsigned> (Action::press);
        add (offscreen);

        Node takes;
        takes.id = "takes";
        takes.role = Role::group;
        takes.label = "Takes";
        takes.clipsChildren = true;
        add (takes);
        for (int row = 0; row < kRows; ++row)
        {
            Node take;
            take.id = "takes." + std::to_string (row);
            take.parent = "takes";
            take.role = Role::text;
            take.label = "Take " + std::to_string (row + 1);
            add (take);
        }
        return list;
    }

    // What the producer side of the bridge does after every change: the whole
    // tree, sent only when it differs from the last.
    void publish()
    {
        if (window == nullptr)
            return;
        auto list = nodes();
        std::string key;
        for (const auto& node : list)
        {
            char numbers[160];
            std::snprintf (numbers, sizeof (numbers), "|%.6f|%.1f,%.1f,%.1f,%.1f|%d|%d|", node.value,
                           node.bounds.x, node.bounds.y, node.bounds.width, node.bounds.height,
                           node.checked.has_value() ? (*node.checked ? 1 : 0) : -1, node.focused ? 1 : 0);
            key += node.id + node.valueText + numbers;
        }
        if (key == published)
            return;
        published = std::move (key);
        window->accessibility().setTree (std::move (list), 1);
    }

    ActionResult perform (const std::string& id, Action action, double value, const std::string& text)
    {
        if (action == Action::focus)
            focused = id;
        else if (id == "mute" && action == Action::toggle)
            mute = ! mute;
        else if (id == "units" && action == Action::toggle)
            decibels = ! decibels;
        else if (id == "freeze" && action == Action::press)
            ++presses;
        else if (id == "level" && action == Action::setValue)
            level = std::clamp (value, 0.0, 1.0);
        else if (id == "level" && action == Action::increment)
            level = std::min (1.0, level + kLevelStep);
        else if (id == "level" && action == Action::decrement)
            level = std::max (0.0, level - kLevelStep);
        else
            return ActionResult::unsupported;

        char number[32];
        std::snprintf (number, sizeof (number), "%.4f", value);
        auto line = id + "\t" + actionName (action) + "\t" + (action == Action::setValueText ? text : number);
        std::ofstream (directory / "actions.tsv", std::ios::app) << line << "\n";
        actions.push_back (std::move (line));
        publish();
        if (window != nullptr)
            window->wake();
        return ActionResult::done;
    }
};

namespace
{
class FixtureView final : public imgui::DuskPanelView
{
public:
    explicit FixtureView (std::shared_ptr<AccessibilityFixture::State> stateToShow) : state (std::move (stateToShow)) {}

    ImVec2 preferredSize() const override { return { 360.0f, 300.0f }; }

    void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2) override
    {
        auto* dl = ctx.dl;
        const float scale = ctx.scale;
        float y = origin.y;
        const auto row = [&] (const std::string& id, const std::string& text, bool on)
        {
            const ImVec2 min (origin.x, y), max (origin.x + 200.0f * scale, y + 26.0f * scale);
            dl->AddRectFilled (min, max, on ? IM_COL32 (0x60, 0xd0, 0x60, 0xff) : IM_COL32 (0x40, 0x40, 0x48, 0xff));
            dl->AddText (ImVec2 (min.x + 6.0f * scale, min.y + 5.0f * scale), IM_COL32_WHITE, text.c_str());
            state->drawn[id] = { min.x, min.y, max.x - min.x, max.y - min.y };
            y = max.y + 6.0f * scale;
        };
        row ("mute", "Mute", state->mute);
        row ("units", "Show decibels", state->decibels);
        row ("freeze", "Freeze", false);
        row ("level", "Level " + state->levelText(), false);
        row ("status", "Pressed " + std::to_string (state->presses), false);

        const ImVec2 listMin (origin.x, y), listMax (origin.x + 200.0f * scale, y + kListHeight * scale);
        state->drawn["takes"] = { listMin.x, listMin.y, listMax.x - listMin.x, listMax.y - listMin.y };
        dl->PushClipRect (listMin, listMax, true);
        for (int take = 0; take < kRows; ++take)
        {
            const ImVec2 min (listMin.x, listMin.y + take * kRowHeight * scale);
            const ImVec2 max (listMax.x, min.y + kRowHeight * scale);
            dl->AddText (ImVec2 (min.x + 6.0f * scale, min.y + 3.0f * scale), IM_COL32_WHITE,
                         ("Take " + std::to_string (take + 1)).c_str());
            state->drawn["takes." + std::to_string (take)] = { min.x, min.y, max.x - min.x, max.y - min.y };
        }
        dl->PopClipRect();
        state->publish();

        if (! state->readyWritten && state->window != nullptr && state->window->accessibility().isAttached())
        {
            state->readyWritten = true;
            std::ofstream (state->directory / "ready") << "ready\n";
            // The keyboard, so the focus a probe moves is the window's focus too.
            dusk::callAsync ([weak = std::weak_ptr<AccessibilityFixture::State> (state)]
            {
                if (auto alive = weak.lock(); alive != nullptr && alive->window != nullptr)
                    alive->window->focusForScenario();
            });
        }
    }

    std::chrono::milliseconds frameFloor() const override { return std::chrono::milliseconds (100); }

private:
    std::shared_ptr<AccessibilityFixture::State> state;
};
} // namespace

AccessibilityFixture::AccessibilityFixture (std::filesystem::path dir)
    : directory (std::move (dir)), state (std::make_shared<State>()),
      window ("dusk-studio-a11y-fixture", kLogTag, kTitle)
{
    state->directory = directory;
    std::error_code ignored;
    std::filesystem::remove (directory / "ready", ignored);
    std::filesystem::remove (directory / "actions.tsv", ignored);
    window.setTakesKeyboardOnOpen (false);
    auto& bridge = window.accessibility();
    bridge.setTitle (kTitle);
    std::weak_ptr<State> weak = state;
    bridge.setActionHandler ([weak] (const std::string& id, std::uint64_t, Action action, double value,
                                     const std::string& text)
    {
        auto alive = weak.lock();
        return alive != nullptr ? alive->perform (id, action, value, text) : ActionResult::blocked;
    });
    window.setView (std::make_unique<FixtureView> (state));
}

AccessibilityFixture::~AccessibilityFixture()
{
    close();
}

imgui::DuskPanelWindow::PlateSize AccessibilityFixture::plateSize() const
{
    return window.plateSize();
}

bool AccessibilityFixture::open (std::uintptr_t nativeParent, imgui::DuskPanelWindow::Geometry geometry,
                                 std::function<imgui::DuskPanelWindow::Geometry()> follow)
{
    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.geometry = std::move (follow);
    window.setCallbacks (std::move (callbacks));
    state->window = &window;
    if (window.open (nativeParent, geometry))
        return true;
    state->window = nullptr;
    return false;
}

void AccessibilityFixture::close()
{
    if (window.isOpen())
        window.close();
}

bool AccessibilityFixture::isOpen() const noexcept
{
    return window.isOpen();
}

bool AccessibilityFixture::attached() const noexcept
{
    return state->readyWritten;
}

bool AccessibilityFixture::probeFinished() const
{
    std::error_code ignored;
    return std::filesystem::exists (directory / "done", ignored);
}

std::vector<std::string> AccessibilityFixture::actions() const
{
    return state->actions;
}
} // namespace duskstudio::a11y
