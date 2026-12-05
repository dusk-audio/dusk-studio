#pragma once

#include "MasterStripView.h"

#include <array>
#include <functional>
#include <string>

// The master strip's TAPE module: the pill that engages the tape and opens Tape
// Machine 2's editor, the "+" that expands the controls, and the controls
// themselves: SWISS/AMERICAN, the record VUs, INPUT, BIAS and OUTPUT, the speed
// list, the gain link and AUTO BIAS. Every control writes Tape Machine 2's
// parameter by its host index through the console controller.
namespace duskstudio::console
{
class TapeModule final : public MasterSection
{
public:
    void layoutInput (MasterLayoutInput& input, const ConsoleController& controller) const override;
    void draw (MasterContext& master) override;
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model,
                const ConsoleController& controller) const override;
    bool capturesKeyboard() const override { return typing; }
    void sessionReplaced() override;

    // The user asked for the controls; the strip shows them when it has the room.
    bool expanded() const noexcept { return isExpanded; }

    // What a dial's value line reads and accepts: the plug-in's own text, and the
    // bias as its offset from the plug-in's default, "AUTO" while AUTO BIAS is on.
    struct Dial
    {
        const TapeBinding* tape = nullptr;
        int index = -1;
        bool automaticBias = false;
    };

private:
    void drawPanel (MasterContext& master);
    void drawHeader (MasterContext& master);
    void drawControls (MasterContext& master);
    void drawDial (MasterContext& master, const KnobCell& cell, int index, const char* control, const char* caption,
                   int slot);
    void drawSpeed (MasterContext& master, const Rect& label, const Rect& box);
    void drawLink (MasterContext& master, const Rect& r);
    void openMenu (MasterContext& master);
    void send (MasterContext& master, int index, float value) const;

    bool isExpanded = false;
    bool typing = false;
    std::array<Dial, 3> dials {};
};

namespace tape
{
std::string dialText (const TapeModule::Dial& dial, float value);
bool parseDial (const TapeModule::Dial& dial, const std::string& text, float& value);
// The speed list's label, " IPS" dropped; the Swiss deck runs a stored 3.75 at
// its default speed and reads "15*".
std::string speedText (const TapeBinding& tape, float stored, bool american);
// Swiss or American, from the machine parameter's two choices.
bool american (const TapeBinding& tape, float machine);
} // namespace tape

namespace menus
{
inline constexpr int kTapeEditor = 11;

// The TAPE pill's menu: Open editor...
dusk::MenuModel tapeMenu (std::function<void()> openEditor);
// Tape Machine 2's speeds, the stored one ticked; 3.75 only on the American deck.
dusk::MenuModel tapeSpeedMenu (const TapeBinding& tape, float stored, bool american,
                               std::function<void (float value)> pick);
} // namespace menus
} // namespace duskstudio::console
