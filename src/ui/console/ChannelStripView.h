#pragma once

#include "ConsoleController.h"
#include "ConsoleModel.h"
#include "StripLayout.h"
#include "StripServices.h"
#include "../imgui/DuskPanelWindow.h"
#include "../../foundation/MenuModel.h"

#include <DuskWidgets.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// One channel strip of the native console: its body, its name and the controls
// every strip carries, with three slots the EQ, COMP and AUX sections fill. The
// slot contract is in docs/dejuce/g3-console.md, section 4.5.
namespace duskstudio::console
{
// Where the last frame drew each control, by its ConsoleSemantics id, in console
// design pixels.
using ControlBounds = std::unordered_map<std::string, Rect>;

// Channel strips report the same controls on most frames. Retain their storage
// across frames and build full node IDs only for the accessibility bridge.
class ChannelControlBounds
{
public:
    void beginFrame() noexcept;
    void record (int track, std::string_view control, Rect rect);
    std::optional<Rect> find (std::string_view id) const noexcept;
    void appendTo (ControlBounds& bounds) const;

    // visit (track, control, rect) for each control the frame recorded, in the order drawn.
    template <typename Visit>
    void forEach (Visit&& visit) const
    {
        for (std::size_t track = 0; track < tracks.size(); ++track)
            for (std::size_t i = 0; i < tracks[track].used; ++i)
                visit (static_cast<int> (track), std::string_view (tracks[track].entries[i].control),
                       tracks[track].entries[i].rect);
    }

private:
    struct Entry
    {
        std::string control;
        Rect rect;
    };
    struct TrackBounds
    {
        std::vector<Entry> entries;
        std::size_t used = 0;
    };
    std::array<TrackBounds, SessionLayout::kNumTracks> tracks;
};

using FaderScaleTicks = std::array<DuskWidgets::FaderTick, kFaderScaleDb.size()>;

// Points a strip fader's style at DAF's printed scale with the labels a fader
// `faderHeight` design pixels tall has no room for left off. `ticks` holds that
// scale while the fader draws. A DAF scale this console does not know is left whole.
void thinFaderScale (DuskWidgets::FaderStyle& style, FaderScaleTicks& ticks, int faderHeight, float scale);

// An output strip's printed fader scale, taken out of the fader's style so the fader
// draws none, and drawn over the fader by drawOutputFaderScale.
struct OutputFaderScale
{
    const DuskWidgets::FaderTick* ticks = nullptr;
    int count = 0;
};
OutputFaderScale takeFaderScale (DuskWidgets::FaderStyle& style);

// Ticks 3 px either side of the track, 6 px at 0 dB, over the track but not over the
// cap at `capValue`, and the numbers right-aligned 30 px left of the track.
void drawOutputFaderScale (const DuskWidgets::Context& ctx, ImVec2 tl, ImVec2 br, const DuskWidgets::Range& range,
                           const DuskWidgets::FaderStyle& style, const OutputFaderScale& scale, float capValue);

// A strip's peak number under its meter: 1 px above the centre of its row, amber
// from -12 dB and red from -3 dB, and smaller where it would not fit.
void drawPeakReadout (const DuskWidgets::Context& ctx, ImVec2 tl, ImVec2 br, float fontSize, float peakDb,
                      const char* text);

// A knob's value under its dial: the 15 px face centred under the dial in the box less
// 5 px side borders, set smaller where it would not fit.
void drawKnobValue (const DuskWidgets::Context& ctx, ImVec2 tl, ImVec2 br, ImU32 colour, const char* text);

inline constexpr float kFaderReadoutSize = 14.0f;

// The legend size for a button `height` design pixels tall.
inline float buttonLegendSize (int height) noexcept { return std::min (16.0f, 0.6f * static_cast<float> (height)); }

inline constexpr float kButtonRounding = 6.0f;
inline constexpr ImU32 kButtonEdge = IM_COL32 (0x8e, 0x98, 0x9b, 0xff);
inline constexpr ImU32 kSwitchOffFill = IM_COL32 (0x28, 0x33, 0x38, 0xff);
inline constexpr ImU32 kSwitchLegend = IM_COL32 (0xff, 0xff, 0xff, 0xff);
// No fill at all. Not zero, which the button kit reads as "its own default fill".
inline constexpr ImU32 kClearFill = IM_COL32 (0xff, 0xff, 0xff, 0x00);

// A control that automation in Read mode drives shows its colours at half strength.
ImU32 lockedInk (ImU32 colour, bool locked) noexcept;
// A button's fills and legends at half strength, as lockedInk sets them. Takes the
// colours the style names, so it names them all first.
void lockedLook (DuskWidgets::ButtonStyle& style) noexcept;

// A button fill as the strip shows it: 10% less saturated than the colour named.
ImU32 buttonFill (ImU32 colour) noexcept;

// A rectangle's outline traced `inset` design pixels inside the box, so a stroke one
// physical pixel wide lands on one pixel row rather than blurring across two.
void insetOutline (const DuskWidgets::Context& ctx, ImVec2 tl, ImVec2 br, float inset, ImU32 colour, float rounding,
                   float thickness);

void buttonOutline (const DuskWidgets::Context& ctx, ImVec2 tl, ImVec2 br, float rounding);

// A strip's text button: rounded corners and a crisp 1 px grey outline round whatever
// fill the style gives it, the lit fill softened as buttonFill does. A legend too long
// for the button is set narrower, then cut short. The legend is centred in the full
// height.
DuskWidgets::ButtonResult outlinedButton (DuskWidgets::Context& ctx, const char* id, ImVec2 tl, ImVec2 br,
                                          const char* label, bool on, DuskWidgets::ButtonStyle style, bool compact = false);

// A section header on a strip: the pill's light and its two click halves, with the
// label centred on `labelCentre` (window pixels, the strip's centre) where that
// keeps it between `labelLeft` (the strip's headerLabelX) and 3 px short of the
// right end.
DuskWidgets::PillResult headerPill (DuskWidgets::Context& ctx, const char* id, ImVec2 tl, ImVec2 br, const char* label,
                                    bool on, const DuskWidgets::PillStyle& style, float labelLeft, float labelCentre);

// `label` centred on `centreX` and between `top` and `bottom`. Wider than `room`, it is
// set narrower, down to 70% of its width, then cut short.
void fittedLegend (const DuskWidgets::Context& ctx, ImFont* font, float size, float centreX, float top, float bottom,
                   float room, ImU32 ink, const char* label);

// A section header's label: centred on `centre` where it fits between `left` and
// `left + room`, else held inside them, and centred between `top` and `bottom`. It
// is fitted to `room` as fittedLegend fits it.
void headerLegend (const DuskWidgets::Context& ctx, ImFont* font, float size, float left, float centre, float top,
                   float bottom, float room, ImU32 ink, const char* label);

// One segment of the EQ type row. The selected field lights the lamp beside its
// label. A cell under 17 design pixels wide sets the lamp over the label.
bool typeSegment (DuskWidgets::Context& ctx, const char* id, ImVec2 tl, ImVec2 br, const char* label, bool picked);

// What one frame of the console draws every strip with.
struct ConsoleFrame
{
    DuskWidgets::Context& ctx;
    Session& session;
    const ConsoleModel& model;
    ConsoleController& controller;
    const StripServices& services;
    // Opens a menu at a point in console design pixels. Called from inside the
    // frame, so it must defer opening the window.
    std::function<void (dusk::MenuModel menu, float x, float y)> showMenu;
    ControlBounds& bounds;
    ImVec2 origin {};   // where console design pixel (0, 0) sits, in window pixels
    float scale = 1.0f; // window pixels per design pixel
    bool interactive = true; // false while a surface covers the console
    // Opens a strip's name for typing from a menu, which can outlive the frame.
    std::function<void (int track)> rename;
    ChannelControlBounds* channelBounds = nullptr;

    ImVec2 toWindow (float x, float y) const noexcept { return { origin.x + x * scale, origin.y + y * scale }; }
    // The pointer, in console design pixels.
    ImVec2 pointer() const;
};

std::unique_ptr<imgui::DuskPanelView> makeGateEditor (const Session& session, ConsoleController& controller, int track);

int drawStripDropdown (ConsoleFrame& frame, Strip owner, int index, const char* control, ImVec2 tl, ImVec2 br,
                       bool pressed, int selected, std::initializer_list<const char*> choices);

struct ChannelDrawnState
{
    std::string groupLabel, highPassText, lowPassText;
    std::string ioText, insertText;
    std::string printText; // "PRINT (lit)" while it is on
    int groupMaster = -1;
    bool groupFilled = false;
    bool armLit = false;
    bool monitorLit = false;
    bool faderEditing = false;
    float faderDb = 0.0f;
    float meterDb = -100.0f;
};

// One strip being drawn: the frame, the strip's place in the console, and its
// layout, which a section reads its own rectangles from.
struct StripContext
{
    ConsoleFrame& frame;
    int track = 0;
    Rect area;              // the strip, in console design pixels
    const ChannelLayout& layout;
    const StripResidue& residue;
    // READ plays the lanes, so the controls they drive do not take input.
    bool readLocked = false;
    // A control asked for its menu this frame, so the body's must not follow.
    mutable bool menuShown = false;
    ChannelDrawnState* scenarioState = nullptr;

    DuskWidgets::Context& ctx() const noexcept { return frame.ctx; }
    // A rectangle of the layout, which is strip-local, in console design pixels.
    Rect inConsole (const Rect& r) const noexcept { return { area.x + r.x, area.y + r.y, r.w, r.h }; }
    ImVec2 topLeft (const Rect& r) const noexcept;
    ImVec2 bottomRight (const Rect& r) const noexcept;
    // Records where the control went, for scenarios and accessibility.
    void note (std::string_view control, const Rect& r) const;
    void showMenu (dusk::MenuModel menu) const;
};

enum class StripSlot
{
    eq,    // eqArea or eqCompactPill, and every eq*, hpf* and lpf* rectangle
    comp,  // compArea or compCompactPill
    sends, // auxRow or auxCompactPill, auxIndex, auxKnob and auxValue
    count
};

// What fills a slot. A section draws only inside its own rectangles, takes its
// input through the console controller, and keeps whatever view state it has
// (an open graph, the compact band) itself.
class StripSection
{
public:
    virtual ~StripSection() = default;

    // The layout inputs the section owns: the EQ's graph and expanded flags and
    // its compact band.
    virtual void layoutInput (ChannelLayoutInput&) const {}

    virtual void draw (StripContext& strip) = 0;

    // Everything draw() shows that the strip's own stamp does not fold in. Read
    // between frames, so from the session and the model alone.
    virtual void stamp (imgui::StampHash&, const Session&, const ConsoleModel&, int /*track*/) const {}

    // A text field of the section is being typed into.
    virtual bool capturesKeyboard() const { return false; }

    // Another session replaced the one shown: drop a value being typed.
    virtual void sessionReplaced() {}

    // The section's controls stopped drawing, with the strip or on their own: a
    // control still held ends its gesture as a release would, and a field open for
    // typing closes as Escape would.
    virtual void letGo (ConsoleController&, int /*track*/) {}
};

class ChannelStripView
{
public:
    explicit ChannelStripView (int track);

    void setSection (StripSlot slot, std::unique_ptr<StripSection> section);
    StripSection* section (StripSlot slot) const noexcept;

    // The strip in `area`, console design pixels.
    void draw (ConsoleFrame& frame, const Rect& area, ChannelDrawnState* scenarioState = nullptr);

    // Folds in everything draw() shows.
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model,
                const StripResidue& residue) const;

    // Opens the name for typing, as a double-click on it does.
    void startRename (const Session& session);
    bool capturesKeyboard() const noexcept;
    void sessionReplaced();
    // The console stopped drawing the strip, under a page that turned or a window
    // that went: what was held or open lets go, each held control's gesture ending
    // once.
    void letGo (ConsoleController& controller);

    ChannelLayout layoutFor (const Session& session, const ConsoleModel& model, const Rect& area) const;

private:
    void drawBody (StripContext& strip);
    void drawName (StripContext& strip);
    void drawRecordControls (StripContext& strip);
    void drawInsert (StripContext& strip);
    void drawSwitches (StripContext& strip);
    void drawPanAndFader (StripContext& strip);
    void drawMeter (StripContext& strip);
    void drawSlot (StripContext& strip, StripSlot slot);
    void openStripMenu (StripContext& strip);
    void openLearnMenu (StripContext& strip, int target);
    void sendControl (StripContext& strip, AutomationParam control, Gesture gesture, float amount) const;
    void sendParameter (StripContext& strip, Parameter::Kind kind, int sub, float amount) const;

    int track = 0;
    std::array<std::unique_ptr<StripSection>, (size_t) StripSlot::count> sections;

    bool renaming = false, renameFocus = false;
    std::array<char, 256> nameBuffer {};

    bool faderHeld = false, panHeld = false;
    // A double-click reset the gate threshold and its press is still down.
    bool gateResetHeld = false;
};
} // namespace duskstudio::console
