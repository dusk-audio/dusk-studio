#pragma once

#include "MasterStripView.h"

#include <array>

// The master strip's TAPE module: the pill that engages the tape and opens Tape
// Machine 2's editor, the SWISS | AMERICAN row under it, the "-" and "+" that fold
// and open the controls, and the controls themselves: the record VUs, INPUT, BIAS
// and OUTPUT, the speed list, the gain link and AUTO BIAS. Every control writes
// Tape Machine 2's parameter by its host index through the console controller.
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

    // The user has not folded the controls away; the strip shows them when it has the room.
    bool expanded() const noexcept { return isExpanded; }
    void toggleExpanded() noexcept { isExpanded = ! isExpanded; }

private:
    // What a dial's value line parses typed text against.
    struct Dial
    {
        const TapeBinding* tape = nullptr;
        int index = -1;
    };

    void drawPanel (MasterContext& master);
    void drawHeader (MasterContext& master);
    void drawTypeRow (MasterContext& master);
    void drawControls (MasterContext& master);
    void drawDial (MasterContext& master, const KnobCell& cell, int index, const char* control, const char* caption,
                   int slot, bool automaticBias);
    void drawSpeed (MasterContext& master, const Rect& label, const Rect& box);
    void drawLink (MasterContext& master, const Rect& r);
    void send (MasterContext& master, int index, float value) const;
    static bool parseDialEntry (const char* text, float& value, void* user);

    bool isExpanded = true;
    bool typing = false;
    std::array<Dial, 3> dials {};
};
} // namespace duskstudio::console
