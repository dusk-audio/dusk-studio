#pragma once

#include "MasterStripView.h"

#include <array>

// The master strip edits Tape Machine 2's parameters by host index through the console controller.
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
    void drawDeckSelector (MasterContext& master);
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
