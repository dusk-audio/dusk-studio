#include "ConsoleAccessibility.h"

#include "ConsoleMenus.h"
#include "../a11y/AccessibilityBridge.h"
#include "../../session/MidiBindings.h"

#include <algorithm>
#include <cmath>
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
constexpr const char* kScrollBarId = "scroll";
constexpr unsigned kScrollBarActions = a11y::Action::setValue | a11y::Action::increment | a11y::Action::decrement;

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

struct StripControl
{
    Strip strip = Strip::channel;
    int index = 0;
    std::string name;
};

// "track.3.fader" is track 3's "fader", "bus.1.eq.lf" bus 1's "eq.lf", "master.tape.speed"
// the master's "tape.speed"; nullopt for anything on no strip.
std::optional<StripControl> stripControl (const std::string& id)
{
    if (id.rfind ("master.", 0) == 0) return StripControl { Strip::master, 0, id.substr (7) };
    const auto parse = [&id] (const std::string& prefix, Strip strip, int count) -> std::optional<StripControl>
    {
        if (id.rfind (prefix, 0) != 0) return std::nullopt;
        const auto start = prefix.size();
        const auto dot = id.find ('.', start);
        const auto digits = id.substr (start, dot == std::string::npos ? std::string::npos : dot - start);
        if (digits.empty() || ! std::all_of (digits.begin(), digits.end(), [] (char c) { return c >= '0' && c <= '9'; }))
            return std::nullopt;
        const int index = std::atoi (digits.c_str());
        if (index < 0 || index >= count) return std::nullopt;
        return StripControl { strip, index, dot == std::string::npos ? std::string() : id.substr (dot + 1) };
    };
    if (auto track = parse ("track.", Strip::channel, SessionLayout::kNumTracks)) return track;
    return parse ("bus.", Strip::bus, SessionLayout::kNumBuses);
}

// Bit for bit, so a value that did not move is never sent again.
template <typename Number>
bool moved (Number a, Number b) noexcept
{
    return std::memcmp (&a, &b, sizeof (Number)) != 0;
}
} // namespace

ConsoleAccessibility::ConsoleAccessibility (Session& s, const ConsoleModel& m, ConsoleController& c,
                                            const StripServices& st, const ShellServices& sh)
    : session (s), model (m), controller (c), strips (st), shell (sh), producer (s, m, c)
{
    SemanticsHooks hooks;
    hooks.press = [this] (const std::string& id) { return press (id); };
    hooks.showMenu = [this] (const std::string& id) { return showMenu (id); };
    hooks.compText = st.compText;
    producer.setHooks (std::move (hooks));
}

void ConsoleAccessibility::attach (a11y::AccessibilityBridge& target, std::function<void()> requestFrame,
                                   std::function<bool()> shown)
{
    bridge = &target;
    frameRequest = std::move (requestFrame);
    windowShown = std::move (shown);
    producer.newWindow();
    published.clear();
    bounds.clear();
    hideScrollBar();
    scrollTo = {};
    focusedControl.clear();
    stripAtFocusRequest = -1;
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

void ConsoleAccessibility::detach() noexcept
{
    bridge = nullptr;
    frameRequest = nullptr;
    windowShown = nullptr;
}

void ConsoleAccessibility::frameDrawn (const std::unordered_map<std::string, Rect>& drawn, const ConsoleFrames& frames,
                                       float x, float y, float windowScale)
{
    if (bridge == nullptr || ! bridge->isActive())
    {
        if (wasActive) hideScrollBar();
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

void ConsoleAccessibility::scrollBarDrawn (a11y::Bounds windowBounds, double value, double maximum, double step)
{
    if (windowBounds.isEmpty() || maximum <= 0.0)
    {
        hideScrollBar();
        return;
    }
    if (scrollBar.id.empty())
    {
        scrollBar.id = kScrollBarId;
        scrollBar.label = "Console horizontal scrollbar";
        scrollBar.role = a11y::Role::horizontalScrollBar;
        scrollBar.actions = kScrollBarActions;
        boundsChanged = true;
    }
    scrollBar.bounds = windowBounds;
    scrollBar.value = value;
    scrollBar.maximum = maximum;
    scrollBar.step = step;
}

void ConsoleAccessibility::hideScrollBar()
{
    if (scrollBar.id.empty()) return;
    scrollBar = {};
    boundsChanged = true;
}

bool ConsoleAccessibility::block()
{
    const bool blocked = (windowShown && ! windowShown()) || (shell.coverDim && shell.coverDim() > 0.0f);
    producer.setBlocked (blocked);
    return blocked;
}

std::string ConsoleAccessibility::focusedNode() const
{
    const int strip = model.focusedStrip();
    if (! focusedControl.empty() && strip == stripAtFocusRequest)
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
            n.bounds = { originX + static_cast<float> (node.bounds.x) * scale,
                         originY + static_cast<float> (node.bounds.y) * scale,
                         static_cast<float> (node.bounds.w) * scale,
                         static_cast<float> (node.bounds.h) * scale };
        out.push_back (std::move (n));
    }
    if (! scrollBar.id.empty())
        out.push_back (scrollBar);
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
    if (! published.empty() && a11y::sameTree (nodes, published)) return;
    published = nodes;
    bridge->setTree (std::move (nodes), producer.generation());
}

a11y::ActionResult ConsoleAccessibility::perform (const std::string& id, std::uint64_t generation,
                                                  a11y::Action action, double value, const std::string& text)
{
    const bool blocked = block();
    if (id == kScrollBarId)
    {
        if (generation != producer.generation()) return a11y::ActionResult::staleGeneration;
        if (scrollBar.id.empty() || ! scrollTo) return a11y::ActionResult::unknownNode;
        if (blocked) return a11y::ActionResult::blocked;
        if (! a11y::offers (scrollBar.actions, action)) return a11y::ActionResult::unsupported;
        if (action == a11y::Action::increment) value = scrollBar.value + scrollBar.step;
        if (action == a11y::Action::decrement) value = scrollBar.value - scrollBar.step;
        if (! std::isfinite (value)) return a11y::ActionResult::badValue;

        const auto offset = static_cast<float> (std::clamp (value, scrollBar.minimum, scrollBar.maximum));
        if (! scrollTo (offset)) return a11y::ActionResult::unknownNode;
        scrollBar.value = offset;
        pending = true;
        if (frameRequest) frameRequest();
        return a11y::ActionResult::done;
    }
    const auto result = producer.perform (id, generation, (Action) (unsigned) action, value, text);
    if (result == ActionResult::done)
    {
        if (action == a11y::Action::focus)
        {
            focusedControl = id;
            stripAtFocusRequest = model.focusedStrip();
        }
        pending = true;
    }
    return resultFor (result);
}

bool ConsoleAccessibility::press (const std::string& id)
{
    const auto control = stripControl (id);
    if (! control) return false;
    const auto& name = control->name;
    const int index = control->index;
    // The automation label opens its menu on a click.
    if (name == "automation") return showMenu (id);
    if (name == "name")
    {
        if (! renameStrip) return false;
        renameStrip (control->strip, index);
        return true;
    }
    const auto toggle = [this, index] (EditorKind kind)
    {
        if (! strips.toggleEditor) return false;
        strips.toggleEditor ({ kind, index });
        return true;
    };
    if (control->strip == Strip::bus)
    {
        if (name == "eq.editor") return toggle (EditorKind::busEq);
        if (name == "comp.editor") return toggle (EditorKind::busComp);
        return false;
    }
    if (control->strip == Strip::master)
    {
        if (name == "eq.editor") return toggle (EditorKind::masterEq);
        if (name == "comp.editor") return toggle (EditorKind::masterComp);
        if (name == "tape.editor") return toggle (EditorKind::masterTape);
        if (name == "tape.speed") return showMenu (id);
        if (name == "tape.expand" && expandTape)
        {
            expandTape();
            return true;
        }
        return false;
    }
    if (name == "aux.editor") return toggle (EditorKind::channelSends);
    if (name == "comp.editor") return toggle (EditorKind::channelComp);
    if (name == "comp.mode") return showMenu (id);
    if (name == "eq.editor") return toggle (EditorKind::channelEq);
    if (name == "eq.graph") return toggleEqGraph && toggleEqGraph (index);
    if (! strips.press) return false;
    if (name == "arm") return strips.press (index, StripPress::arm);
    if (name == "io") return strips.press (index, StripPress::io);
    if (name == "insert") return strips.press (index, StripPress::insert);
    if (name == "print") return strips.press (index, StripPress::print);
    return false;
}

bool ConsoleAccessibility::showMenu (const std::string& id)
{
    const auto control = stripControl (id);
    if (! control || ! shell.showMenu) return false;
    float x = 0.0f, y = 0.0f;
    if (const auto found = bounds.find (id); found != bounds.end())
    {
        x = (float) found->second.centreX();
        y = (float) found->second.centreY();
    }
    const auto open = [&] (dusk::MenuModel menu)
    {
        if (menu.empty()) return false;
        shell.showMenu (std::move (menu), x, y);
        return true;
    };
    if (control->strip == Strip::bus) return open (busMenu (control->index, control->name));
    if (control->strip == Strip::master) return open (masterMenu (control->name));
    return open (trackMenu (control->index, control->name, x, y));
}

dusk::MenuModel ConsoleAccessibility::busMenu (int bus, const std::string& name)
{
    const auto learn = [&] (MidiBindingTarget target) { return menus::learnMenu (session, target, bus); };
    if (name == "name") return menus::busNameMenu (strips, bus);
    if (name == "eq") return menus::busEqSectionMenu (controller, strips, bus);
    if (name == "comp" || name == "comp.key") return menus::busCompMenu (session, controller, strips, bus);
    if (name == "automation")
    {
        const int mode = std::clamp (session.bus (bus).strip.automationMode.load (std::memory_order_relaxed), 0, 3);
        return menus::automationMenu (mode, [&c = controller, bus] (int picked)
        {
            c.submit (Command::setParameterOf ({ Parameter::Kind::busAutomationMode, bus, 0 }, (float) picked));
        });
    }
    if (name == "fader") return learn (MidiBindingTarget::BusFader);
    if (name == "pan") return learn (MidiBindingTarget::BusPan);
    if (name == "mute") return learn (MidiBindingTarget::BusMute);
    if (name == "solo") return learn (MidiBindingTarget::BusSolo);
    if (name == "eq.hpf") return menus::busEqLearnMenu (session, bus, -1);
    if (name == "eq.lf") return menus::busEqLearnMenu (session, bus, 0);
    if (name == "eq.mid") return menus::busEqLearnMenu (session, bus, 1);
    if (name == "eq.hf") return menus::busEqLearnMenu (session, bus, 2);
    return {};
}

dusk::MenuModel ConsoleAccessibility::masterMenu (const std::string& name)
{
    if (name == "eq") return menus::masterEqSectionMenu (controller, strips);
    if (name == "comp") return menus::masterCompMenu (controller, strips);
    if (name == "tape") return menus::tapeSectionMenu (strips);
    if (name == "tape.speed") return menus::tapeSpeedMenu (session, controller);
    if (name == "automation")
    {
        const int mode = std::clamp (session.master().automationMode.load (std::memory_order_relaxed), 0, 3);
        return menus::automationMenu (mode, [&c = controller] (int picked)
        {
            c.submit (Command::setParameterOf ({ Parameter::Kind::masterAutomationMode, 0, 0 }, (float) picked));
        });
    }
    const auto learn = [&] (MidiBindingTarget target) { return menus::learnMenu (session, target, 0); };
    if (name == "fader") return learn (MidiBindingTarget::MasterFader);
    if (name == "eq.lfBoost") return learn (MidiBindingTarget::MasterEqLfBoost);
    if (name == "eq.hfBoost") return learn (MidiBindingTarget::MasterEqHfBoost);
    return {};
}

dusk::MenuModel ConsoleAccessibility::trackMenu (int track, const std::string& name, float x, float y)
{
    if (name == "eq" && channelEqMenu) return channelEqMenu (track);
    const auto residue = strips.residue ? strips.residue (track) : StripResidue {};
    const auto learn = [&] (MidiBindingTarget target) { return menus::learnMenu (session, target, track); };

    if (name == "name" || name == "insert")
    {
        menus::StripMenuActions actions;
        if (strips.insertItem)
            actions.insert = [track, run = strips.insertItem] (int item) { run (track, item); };
        if (name == "insert") return menus::insertMenu (residue.insertMenu, actions);
        if (strips.colour)
            actions.colour = [track, run = strips.colour] (std::uint32_t argb) { run (track, argb); };
        if (renameStrip) actions.rename = [track, run = renameStrip] { run (Strip::channel, track); };
        if (strips.clone)
            actions.cloneTo = [track, run = strips.clone] (int destination) { run (track, destination); };
        actions.group = [track, &s = session] (int group)
        {
            s.track (track).strip.faderGroupId.store (group, std::memory_order_relaxed);
        };
        return menus::stripMenu (session, track, residue.insertMenu, actions);
    }
    if (name == "automation")
    {
        const int mode = std::clamp (session.track (track).automationMode.load (std::memory_order_relaxed), 0, 3);
        return menus::automationMenu (mode, [&c = controller, track] (int picked)
        {
            c.submit (Command::setParameterOf ({ Parameter::Kind::automationMode, track, 0 }, (float) picked));
        });
    }
    if (name == "fader") return learn (MidiBindingTarget::TrackFader);
    if (name == "pan") return learn (MidiBindingTarget::TrackPan);
    if (name == "mute") return learn (MidiBindingTarget::TrackMute);
    if (name == "solo") return learn (MidiBindingTarget::TrackSolo);
    if (name == "arm") return learn (MidiBindingTarget::TrackArm);
    if (name == "eq.hpf") return learn (MidiBindingTarget::TrackHpfFreq);
    if (name == "comp" || name == "comp.key") return menus::channelCompMenu (session, controller, strips, track);
    if (name == "comp.mode") return menus::compModeMenu (session, controller, track);
    if (name == "comp.peakReduction" || name == "comp.fetInput" || name == "comp.vcaThreshold" || name == "comp.digitalThreshold")
        return learn (MidiBindingTarget::TrackCompThresh);
    if (name == "comp.optoGain" || name == "comp.fetOutput" || name == "comp.vcaOutput" || name == "comp.digitalOutput")
        return learn (MidiBindingTarget::TrackCompMakeup);
    if (name.rfind ("aux.send", 0) == 0)
    {
        const int send = std::atoi (name.c_str() + 8) - 1;
        if (send < 0 || send >= ChannelStripParams::kNumAuxSends) return {};
        return menus::sendMenu (session, model, controller, track, send,
                                [show = shell.showMenu, x, y] (dusk::MenuModel menu) { show (std::move (menu), x, y); });
    }
    if (name == "aux")
    {
        std::function<void()> openEditor;
        if (strips.toggleEditor)
            openEditor = [toggle = strips.toggleEditor, track] { toggle ({ EditorKind::channelSends, track }); };
        return menus::sendsMenu (session, model, controller, track, std::move (openEditor));
    }
    return {};
}
} // namespace duskstudio::console
