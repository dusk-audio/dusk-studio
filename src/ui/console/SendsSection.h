#pragma once

#include "ChannelStripView.h"

#include <array>
#include <string>

namespace duskstudio::console
{
// What a send knob reads and writes, shared by the strip's sends and the AUX
// sends panel so the two cannot disagree.
namespace sends
{
// -60 to +6 dB with -12 at the middle of the travel, in 0.1 dB steps. The
// bottom of the travel is OFF.
const DuskWidgets::Range& knobRange();
// Where the knob sits for a level the strip stores, the OFF sentinel included.
float knobDb (float storedDb) noexcept;
// What the strip stores for a knob position: the OFF sentinel at the bottom.
float storedDb (float knob) noexcept;
// A typed level: OFF, or a number with an optional '+' and unit. Text with no
// number in it, the OFF caption's minus sign among it, changes nothing.
bool parseTyped (const char* text, float& value, void* user);
// The colour of aux K's knob and captions.
ImU32 colour (int send) noexcept;
ImU32 captionColour (int send, const DuskWidgets::Theme& theme) noexcept;
// The outline that marks a pre-fader send; zero for post-fader.
ImU32 outline (bool preFader) noexcept;
// A typed aux name, trimmed and cut to the 12 characters a send label holds;
// empty keeps the name it had.
std::string auxName (const std::string& typed);
inline constexpr int kAuxNameMaxChars = 12;
// Text in `width` window pixels, shrunk down to half its size before it would
// spill out.
void fittedText (const DuskWidgets::Context& ctx, ImFont* font, float size, ImVec2 tl, ImVec2 br, ImU32 colour,
                 const char* text);
} // namespace sends

// The channel strip's four AUX sends, in the strip's sends slot: a staggered row
// of knobs under the aux names, each with its level caption, or in compact mode
// the AUX pill whose light bypasses every send and whose label opens the AUX
// sends panel.
class SendsSection final : public StripSection
{
public:
    void draw (StripContext& strip) override;
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model, int track) const override;
    bool capturesKeyboard() const override { return renaming >= 0 || typing; }
    void sessionReplaced() override;
    void letGo (ConsoleController& controller, int track) override;

    // Opens aux `lane`'s name for typing, as a double-click on it does.
    void startRename (const Session& session, int lane);

private:
    void drawRow (StripContext& strip);
    void drawName (StripContext& strip, int send);
    void drawSend (StripContext& strip, int send);
    void drawPill (StripContext& strip);
    void openSendMenu (StripContext& strip, int send);
    void openSectionMenu (StripContext& strip);

    std::array<bool, ChannelStripParams::kNumAuxSends> held {};
    bool typing = false;
    int renaming = -1;
    bool renameFocus = false;
    std::array<char, 64> nameBuffer {};
};
} // namespace duskstudio::console
