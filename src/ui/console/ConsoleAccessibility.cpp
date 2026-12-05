#include "ConsoleAccessibility.h"

#include "ConsoleMenus.h"
#include "../a11y/AccessibilityBridge.h"
#include "../../session/MidiBindings.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <utility>

namespace duskstudio::console
{
namespace
{
constexpr auto kRebuildInterval = std::chrono::milliseconds (100);
constexpr const char* kTitle = "Console";

static_assert ((unsigned) a11y::Action::press == (unsigned) Action::press
               && (unsigned) a11y::Action::toggle == (unsigned) Action::toggle
               && (unsigned) a11y::Action::setValue == (unsigned) Action::setValue
               && (unsigned) a11y::Action::setValueText == (unsigned) Action::setValueText
               && (unsigned) a11y::Action::increment == (unsigned) Action::increment
               && (unsigned) a11y::Action::decrement == (unsigned) Action::decrement
               && (unsigned) a11y::Action::showMenu == (unsigned) Action::showMenu
               && (unsigned) a11y::Action::focus == (unsigned) Action::focus,
               "the bridge's action mask is ConsoleSemantics' own");

a11y::Role roleFor (Role role)
{
    switch (role)
    {
        case Role::group:  return a11y::Role::group;
        case Role::slider: return a11y::Role::slider;
        case Role::button: return a11y::Role::button;
        case Role::toggle: return a11y::Role::toggle;
        case Role::radio:  return a11y::Role::radio;
        case Role::text:   return a11y::Role::text;
        case Role::meter:  return a11y::Role::meter;
    }
    return a11y::Role::group;
}

a11y::ActionResult resultFor (ActionResult result)
{
    switch (result)
    {
        case ActionResult::done:            return a11y::ActionResult::done;
        case ActionResult::unknownNode:     return a11y::ActionResult::unknownNode;
        case ActionResult::staleGeneration: return a11y::ActionResult::staleGeneration;
        case ActionResult::disabled:        return a11y::ActionResult::disabled;
        case ActionResult::blocked:         return a11y::ActionResult::blocked;
        case ActionResult::unsupported:     return a11y::ActionResult::unsupported;
        case ActionResult::badValue:        return a11y::ActionResult::badValue;
    }
    return a11y::ActionResult::unsupported;
}

// "track.3.fader" is track 3 and "fader"; nullopt for anything not on a track.
std::optional<std::pair<int, std::string>> trackControl (const std::string& id)
{
    if (id.rfind ("track.", 0) != 0) return std::nullopt;
    const auto dot = id.find ('.', 6);
    const auto digits = id.substr (6, dot == std::string::npos ? std::string::npos : dot - 6);
    if (digits.empty() || ! std::all_of (digits.begin(), digits.end(), [] (char c) { return c >= '0' && c <= '9'; }))
        return std::nullopt;
    const int track = std::atoi (digits.c_str());
    if (track < 0 || track >= SessionLayout::kNumTracks) return std::nullopt;
    return std::make_pair (track, dot == std::string::npos ? std::string() : id.substr (dot + 1));
}

// Bit for bit, so a value that did not move is never sent again.
template <typename Number>
bool moved (Number a, Number b) noexcept
{
    return std::memcmp (&a, &b, sizeof (Number)) != 0;
}

// Meters move with the audio; their readings go out with the next change of
// anything else and never make a change of their own.
bool sameTree (const std::vector<a11y::Node>& a, const std::vector<a11y::Node>& b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        const auto& x = a[i];
        const auto& y = b[i];
        const bool meter = x.role == a11y::Role::meter;
        if (x.id != y.id || x.parent != y.parent || x.role != y.role || x.label != y.label || x.help != y.help
            || x.enabled != y.enabled || x.checked != y.checked || x.focused != y.focused || x.actions != y.actions
            || x.clipsChildren != y.clipsChildren || moved (x.minimum, y.minimum) || moved (x.maximum, y.maximum)
            || moved (x.step, y.step) || moved (x.bounds.x, y.bounds.x) || moved (x.bounds.y, y.bounds.y)
            || moved (x.bounds.width, y.bounds.width) || moved (x.bounds.height, y.bounds.height))
            return false;
        if (! meter && (moved (x.value, y.value) || x.valueText != y.valueText))
            return false;
    }
    return true;
}
} // namespace

ConsoleAccessibility::ConsoleAccessibility (Session& s, const ConsoleModel& m, ConsoleController& c,
                                            const StripServices& st, const ShellServices& sh)
    : session (s), model (m), controller (c), strips (st), shell (sh), producer (s, m, c)
{
    SemanticsHooks hooks;
    hooks.press = [this] (const std::string& id) { return press (id); };
    hooks.showMenu = [this] (const std::string& id) { return showMenu (id); };
    producer.setHooks (std::move (hooks));
}

void ConsoleAccessibility::attach (a11y::AccessibilityBridge& target, std::function<void()> requestFrame)
{
    bridge = &target;
    frameRequest = std::move (requestFrame);
    producer.newWindow();
    published.clear();
    bounds.clear();
    focusedControl.clear();
    wasActive = false;
    pending = true;
    boundsChanged = true;
    target.setTitle (kTitle);
    target.setActionHandler ([this] (const std::string& id, std::uint64_t generation, a11y::Action action,
                                     double value, const std::string& text)
    {
        return perform (id, generation, action, value, text);
    });
    target.setRefresh ([this] { refresh (false); });
}

void ConsoleAccessibility::frameDrawn (const std::unordered_map<std::string, Rect>& drawn, const ConsoleFrames& frames,
                                       float x, float y, float windowScale)
{
    if (bridge == nullptr || ! bridge->isActive())
    {
        wasActive = false;
        return;
    }
    std::unordered_map<std::string, Rect> next (drawn);
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        if (frames.shown[(size_t) t])
            next["track." + std::to_string (t)] = frames.channel[(size_t) t];
    for (std::size_t b = 0; b < frames.bus.size(); ++b)
        next["bus." + std::to_string (b)] = frames.bus[b];
    next["master"] = frames.master;
    if (next != bounds || moved (x, originX) || moved (y, originY) || moved (windowScale, scale))
    {
        bounds = std::move (next);
        originX = x;
        originY = y;
        scale = windowScale;
        boundsChanged = true;
    }
}

void ConsoleAccessibility::block()
{
    producer.setBlocked (shell.coverDim && shell.coverDim() > 0.0f);
}

std::string ConsoleAccessibility::focusedNode() const
{
    const int strip = model.focusedStrip();
    if (const auto control = trackControl (focusedControl); control && control->first == strip)
        return focusedControl;
    return strip >= 0 && strip < SessionLayout::kNumTracks ? "track." + std::to_string (strip) : std::string();
}

std::vector<a11y::Node> ConsoleAccessibility::accessibleNodes()
{
    block();
    producer.setFrameBounds (bounds);
    const auto focus = focusedNode();
    std::vector<a11y::Node> out;
    for (auto& node : producer.nodes())
    {
        a11y::Node n;
        n.id = std::move (node.id);
        n.parent = std::move (node.parent);
        n.role = roleFor (node.role);
        n.label = std::move (node.title);
        n.help = std::move (node.help);
        n.valueText = std::move (node.valueText);
        n.value = node.value;
        n.minimum = node.minimum;
        n.maximum = node.maximum;
        n.step = node.step;
        n.enabled = node.enabled;
        n.checked = node.checked;
        n.actions = node.actions;
        n.focused = n.id == focus;
        if (! node.bounds.isEmpty())
            n.bounds = { originX + node.bounds.x * scale, originY + node.bounds.y * scale,
                         node.bounds.w * scale, node.bounds.h * scale };
        out.push_back (std::move (n));
    }
    return out;
}

void ConsoleAccessibility::refresh (bool force)
{
    if (bridge == nullptr) return;
    // The window draws again, so the bounds of what it shows reach the tree.
    if (! wasActive && frameRequest) frameRequest();
    wasActive = true;
    const auto now = std::chrono::steady_clock::now();
    if (! force && ! pending && ! boundsChanged && now - builtAt < kRebuildInterval) return;
    builtAt = now;
    pending = false;
    boundsChanged = false;
    auto nodes = accessibleNodes();
    if (! published.empty() && sameTree (nodes, published)) return;
    published = nodes;
    bridge->setTree (std::move (nodes), producer.generation());
}

a11y::ActionResult ConsoleAccessibility::perform (const std::string& id, std::uint64_t generation,
                                                  a11y::Action action, double value, const std::string& text)
{
    block();
    const auto result = producer.perform (id, generation, (Action) (unsigned) action, value, text);
    if (result == ActionResult::done)
    {
        if (action == a11y::Action::focus) focusedControl = id;
        pending = true;
    }
    return resultFor (result);
}

bool ConsoleAccessibility::press (const std::string& id)
{
    const auto control = trackControl (id);
    if (! control) return false;
    const auto [track, name] = *control;
    // The automation label opens its menu on a click.
    if (name == "automation") return showMenu (id);
    if (name == "aux.editor")
    {
        if (! strips.toggleEditor) return false;
        strips.toggleEditor ({ EditorKind::channelSends, track });
        return true;
    }
    if (name == "name")
    {
        if (! renameStrip) return false;
        renameStrip (track);
        return true;
    }
    if (! strips.press) return false;
    if (name == "arm") return strips.press (track, StripPress::arm);
    if (name == "io") return strips.press (track, StripPress::io);
    if (name == "insert") return strips.press (track, StripPress::insert);
    if (name == "print") return strips.press (track, StripPress::print);
    return false;
}

bool ConsoleAccessibility::showMenu (const std::string& id)
{
    const auto control = trackControl (id);
    if (! control || ! shell.showMenu) return false;
    const auto [track, name] = *control;
    float x = 0.0f, y = 0.0f;
    if (const auto found = bounds.find (id); found != bounds.end())
    {
        x = (float) found->second.centreX();
        y = (float) found->second.centreY();
    }
    const auto residue = strips.residue ? strips.residue (track) : StripResidue {};
    const auto open = [&] (dusk::MenuModel menu)
    {
        if (menu.empty()) return false;
        shell.showMenu (std::move (menu), x, y);
        return true;
    };
    const auto learn = [&] (MidiBindingTarget target, int index)
    {
        return open (menus::learnMenu (session, target, index));
    };

    if (name == "name" || name == "insert")
    {
        menus::StripMenuActions actions;
        if (strips.insertItem)
            actions.insert = [track, run = strips.insertItem] (int item) { run (track, item); };
        if (name == "insert") return open (menus::insertMenu (residue.insertMenu, actions));
        if (strips.colour)
            actions.colour = [track, run = strips.colour] (std::uint32_t argb) { run (track, argb); };
        if (renameStrip) actions.rename = [track, run = renameStrip] { run (track); };
        if (strips.clone)
            actions.cloneTo = [track, run = strips.clone] (int destination) { run (track, destination); };
        actions.group = [track, &s = session] (int group)
        {
            s.track (track).strip.faderGroupId.store (group, std::memory_order_relaxed);
        };
        return open (menus::stripMenu (session, track, residue.insertMenu, actions));
    }
    if (name == "automation")
    {
        const int mode = std::clamp (session.track (track).automationMode.load (std::memory_order_relaxed), 0, 3);
        return open (menus::automationMenu (mode, [&c = controller, track] (int picked)
        {
            c.submit (Command::setParameterOf ({ Parameter::Kind::automationMode, track, 0 }, (float) picked));
        }));
    }
    if (name == "fader") return learn (MidiBindingTarget::TrackFader, track);
    if (name == "pan") return learn (MidiBindingTarget::TrackPan, track);
    if (name == "mute") return learn (MidiBindingTarget::TrackMute, track);
    if (name == "solo") return learn (MidiBindingTarget::TrackSolo, track);
    if (name == "arm") return learn (MidiBindingTarget::TrackArm, track);
    if (name == "eq.hpf") return learn (MidiBindingTarget::TrackHpfFreq, track);
    if (name.rfind ("aux.send", 0) == 0)
    {
        const int send = std::atoi (name.c_str() + 8) - 1;
        if (send < 0 || send >= ChannelStripParams::kNumAuxSends) return false;
        return open (menus::sendMenu (session, model, controller, track, send,
                                      [show = shell.showMenu, x, y] (dusk::MenuModel menu) { show (std::move (menu), x, y); }));
    }
    if (name == "aux")
    {
        std::function<void()> openEditor;
        if (strips.toggleEditor)
            openEditor = [toggle = strips.toggleEditor, track] { toggle ({ EditorKind::channelSends, track }); };
        return open (menus::sendsMenu (session, model, controller, track, std::move (openEditor)));
    }
    return false;
}
} // namespace duskstudio::console
