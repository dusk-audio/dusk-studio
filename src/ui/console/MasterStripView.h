#pragma once

#include "ChannelStripView.h"

#include <array>
#include <functional>
#include <memory>
#include <string>

// The master strip of the native console: its body and name, the cream VU, the
// Tube EQ in two rows, the fader with its readout, M, the automation mode,
// MONO/STEREO and the output meters. The compressor face and the TAPE module are
// slots; an empty one shows a plate whose header opens the unit's editor.
namespace duskstudio::console
{
// The master being drawn, as StripContext is for a channel strip. Controls are
// noted under "master.<control>", the ConsoleSemantics ids.
struct MasterContext
{
    ConsoleFrame& frame;
    Rect area;              // the strip, in console design pixels
    const MasterLayout& layout;
    // READ plays the fader's lane, so the fader takes no input.
    bool readLocked = false;
    // A control asked for its menu this frame.
    mutable bool menuShown = false;

    DuskWidgets::Context& ctx() const noexcept { return frame.ctx; }
    Rect inConsole (const Rect& r) const noexcept { return { area.x + r.x, area.y + r.y, r.w, r.h }; }
    ImVec2 topLeft (const Rect& r) const noexcept;
    ImVec2 bottomRight (const Rect& r) const noexcept;
    void note (const std::string& control, const Rect& r) const;
    std::string id (const std::string& control) const;
    void showMenu (dusk::MenuModel menu) const;
};

enum class MasterSlot
{
    comp, // compArea or compCompactPill, and compMeter
    tape, // tapeArea or tapeCompactPill, tapeExpand and every tape control
    count
};

// What fills a master slot. It keeps the StripSection contract of
// docs/dejuce/g3-console.md section 4.5, noting its group (`comp`, `tape`) and
// its controls under the master's ids.
class MasterSection
{
public:
    virtual ~MasterSection() = default;
    virtual void layoutInput (MasterLayoutInput&, const ConsoleController&) const {}
    virtual void draw (MasterContext& master) = 0;
    virtual void stamp (imgui::StampHash&, const Session&, const ConsoleModel&, const ConsoleController&) const {}
    virtual bool capturesKeyboard() const { return false; }
    virtual void sessionReplaced() {}
};

class MasterStripView
{
public:
    void setSection (MasterSlot slot, std::unique_ptr<MasterSection> section);
    MasterSection* section (MasterSlot slot) const noexcept;

    // The strip in `area`, console design pixels.
    void draw (ConsoleFrame& frame, const Rect& area);
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model,
                const ConsoleController& controller) const;

    bool capturesKeyboard() const noexcept;
    void sessionReplaced();

    MasterLayout layoutFor (const ConsoleModel& model, const ConsoleController& controller, const Rect& area) const;

private:
    void drawBody (MasterContext& master);
    void drawVu (MasterContext& master);
    void drawEq (MasterContext& master);
    void drawEqKnob (MasterContext& master, int control);
    void drawPlaceholder (MasterContext& master, MasterSlot slot);
    void drawSwitches (MasterContext& master);
    void drawFader (MasterContext& master);
    void drawMeter (MasterContext& master);
    void openEqMenu (MasterContext& master);
    void sendFader (MasterContext& master, Gesture gesture, float db) const;
    void sendParameter (MasterContext& master, Parameter::Kind kind, int sub, float amount) const;

    std::array<std::unique_ptr<MasterSection>, (size_t) MasterSlot::count> sections;
    bool typing = false;
    bool faderHeld = false;
};

namespace menus
{
inline constexpr int kMasterSectionReset = 10;
inline constexpr int kMasterSectionEditor = 11;

// The EQ header's menu: Reset EQ, then Open editor...
dusk::MenuModel masterEqMenu (std::function<void()> reset, std::function<void()> openEditor);
} // namespace menus

namespace mastereq
{
// "lfBoost", "hfAttenFreq": the control's id under master.eq.
const char* name (int control) noexcept;
// The JUCE strip's captions: "LF BOOST", "+ FREQ".
const char* caption (int control) noexcept;
bool stepped (int control) noexcept;
// A gain's 0 to 10 with 3 at the middle of the travel, or a frequency's steps by
// index.
const DuskWidgets::Range& range (int control);
// Where the knob sits: the gain, or the index of the step nearest the session's
// frequency.
float knobValue (const Session& session, int control);
// What the knob writes for a position: the gain, or the step's frequency.
float sessionValue (int control, float knob);
// "2.5", "60 Hz", "8k".
std::string text (int control, float knob);
// A gain with an optional '+', or a frequency as "8k", "8 kHz" or "60 Hz",
// landing on the nearest step. False when the text holds no value.
bool parse (int control, const std::string& text, float& knob);
} // namespace mastereq
} // namespace duskstudio::console
