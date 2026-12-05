#pragma once

#include "ChannelStripView.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

// One bus strip of the native console: its body, name and colour menu, the tone
// EQ, pan, the fader with its readout, M and S, the automation mode, the cream VU
// and the output meter. The compressor face is a slot the Bus face fills; until
// it does, a plain plate there opens the bus compressor's editor.
namespace duskstudio::console
{
// One bus being drawn, as StripContext is for a channel strip. Controls are noted
// under "bus.N.<control>", the ConsoleSemantics ids.
struct BusContext
{
    ConsoleFrame& frame;
    int bus = 0;
    Rect area;              // the strip, in console design pixels
    const BusLayout& layout;
    // READ plays the lanes, so the fader, pan and mute do not take input.
    bool readLocked = false;
    // A control asked for its menu this frame, so the body's must not follow.
    mutable bool menuShown = false;

    DuskWidgets::Context& ctx() const noexcept { return frame.ctx; }
    Rect inConsole (const Rect& r) const noexcept { return { area.x + r.x, area.y + r.y, r.w, r.h }; }
    ImVec2 topLeft (const Rect& r) const noexcept;
    ImVec2 bottomRight (const Rect& r) const noexcept;
    void note (const std::string& control, const Rect& r) const;
    std::string id (const std::string& control) const;
    void showMenu (dusk::MenuModel menu) const;
};

// What fills the bus's COMP slot: compArea or compCompactPill, and compMeter. It
// keeps the StripSection contract of docs/dejuce/g3-console.md section 4.5, noting
// the `comp` group and its controls under the bus's ids.
class BusSection
{
public:
    virtual ~BusSection() = default;
    virtual void draw (BusContext& bus) = 0;
    virtual void stamp (imgui::StampHash&, const Session&, const ConsoleModel&, int /*bus*/) const {}
    virtual bool capturesKeyboard() const { return false; }
    virtual void sessionReplaced() {}
};

class BusStripView
{
public:
    explicit BusStripView (int bus);

    void setCompSection (std::unique_ptr<BusSection> section) { compSection = std::move (section); }
    BusSection* compSectionView() const noexcept { return compSection.get(); }

    // The strip in `area`, console design pixels.
    void draw (ConsoleFrame& frame, const Rect& area);
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model) const;

    // Opens the name for typing, as a double-click on it does.
    void startRename (const Session& session);
    bool capturesKeyboard() const noexcept;
    void sessionReplaced();

    BusLayout layoutFor (const ConsoleModel& model, const Rect& area) const;

private:
    void drawBody (BusContext& bus);
    void drawName (BusContext& bus);
    void drawVu (BusContext& bus);
    void drawEq (BusContext& bus);
    void drawEqKnob (BusContext& bus, int knob);
    void drawComp (BusContext& bus);
    void drawSwitches (BusContext& bus);
    void drawPanAndFader (BusContext& bus);
    void drawMeter (BusContext& bus);
    void openColourMenu (BusContext& bus);
    void openEqMenu (BusContext& bus);
    void openLearnMenu (BusContext& bus, int target, int index);
    void sendControl (BusContext& bus, AutomationParam control, Gesture gesture, float amount) const;
    void sendParameter (BusContext& bus, Parameter::Kind kind, int sub, float amount) const;

    int index = 0;
    std::unique_ptr<BusSection> compSection;

    bool renaming = false, renameFocus = false;
    std::array<char, 256> nameBuffer {};
    bool typing = false;
    bool faderHeld = false, panHeld = false;
};

namespace menus
{
// The bus name's right-click menu: "Bus colour" over the colour presets.
dusk::MenuModel busColourMenu (std::function<void (std::uint32_t argb)> pick);

inline constexpr int kBusSectionReset = 10;
inline constexpr int kBusSectionEditor = 11;

// The EQ header's menu: Reset EQ, then Open editor...
dusk::MenuModel busEqMenu (std::function<void()> reset, std::function<void()> openEditor);
} // namespace menus

namespace buseq
{
// The tone EQ's knobs in the order the strip and the panel show them.
enum Knob
{
    hpf,
    lf,
    mid,
    hf,
    knobCount
};

// "hpf", "lf", "mid" or "hf".
const char* name (int knob) noexcept;
const DuskWidgets::Range& gainRange();
// 20 Hz to 3 kHz with 245 Hz at the middle of the travel; the bottom is OFF.
const DuskWidgets::Range& hpfRange();
// What the knob shows: the band's gain, or the highpass corner, OFF at the floor.
float value (const Session& session, int bus, int knob);
// "OFF", "120", "1.2k"; a gain as "-1.5", or "-1.5 dB" with the unit.
std::string text (int knob, float value, bool withUnit = false);
// A typed value: a gain with an optional '+' and unit, a corner as "OFF", "1.2k"
// or "120 Hz". False when the text holds no value.
bool parse (int knob, const std::string& text, float& value);
// The session write a knob move makes.
Parameter parameterFor (int bus, int knob) noexcept;
} // namespace buseq
} // namespace duskstudio::console
