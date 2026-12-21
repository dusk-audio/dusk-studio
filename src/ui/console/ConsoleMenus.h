#pragma once

#include "StripServices.h"
#include "../../foundation/MenuModel.h"
#include "../../session/Session.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string>

namespace duskstudio { enum class MidiBindingTarget : int; }
namespace duskstudio::console
{
class ConsoleController;
class ConsoleModel;
enum class Strip;
struct TapeBinding;
} // namespace duskstudio::console

// The console's menus as data. Each item carries its action, so whatever shows
// the menu only has to run the pick. The texts and the order are the JUCE
// strip's, which the scenarios and the manual quote.
namespace duskstudio::console::menus
{
// The insert slot's items, the JUCE slot menu's ids.
inline constexpr int kInsertEditor = 2001;
inline constexpr int kInsertReplace = 2002;
inline constexpr int kInsertRemove = 2003;
inline constexpr int kInsertReenable = 2004;
inline constexpr int kInsertLearnLastTouched = 2005;
inline constexpr int kInsertEditHardware = 2006;
inline constexpr int kInsertRemoveHardware = 2007;
inline constexpr int kInsertAdd = 2010;
inline constexpr int kInsertSfzManager = 2011;

// The strip menu's own items. Its insert rows run the insert items above under
// ids of their own, clear of the clone range.
inline constexpr int kColourFirst = 1;
inline constexpr int kRename = 1001;
inline constexpr int kStripReplaceInsert = 1010;
inline constexpr int kStripRemoveInsert = 1011;
inline constexpr int kStripReenable = 1012;
inline constexpr int kCloneFirst = 2000;
inline constexpr int kGroupFirst = 2100;

inline constexpr int kFaderGroups = 8;

struct TrackColour
{
    const char* name;
    std::uint32_t argb;
};

// The colour presets, in the order the menu lists them.
const TrackColour* trackColours (int& count) noexcept;

struct StripMenuActions
{
    std::function<void (std::uint32_t argb)> colour;
    std::function<void()> rename;
    std::function<void (int destination)> cloneTo;
    std::function<void (int group)> group;
    // An insert item, by its id above.
    std::function<void (int item)> insert;
};

// An item whose action is missing is listed but cannot be picked.
dusk::MenuModel colourItems (const StripMenuActions& actions);
dusk::MenuModel cloneMenu (const Session& session, int track, const StripMenuActions& actions);
dusk::MenuModel groupMenu (int currentGroup, const StripMenuActions& actions);

// The strip's right-click menu: colours, Rename, the insert's Replace, Remove and
// Re-enable while the slot holds something, then Clone and Fader group.
dusk::MenuModel stripMenu (const Session& session, int track, const InsertMenuState& insert,
                           const StripMenuActions& actions);

// The insert slot's right-click menu.
dusk::MenuModel insertMenu (const InsertMenuState& insert, const StripMenuActions& actions);

// Off, Read, Write, Touch, the current mode ticked.
dusk::MenuModel automationMenu (int currentMode, std::function<void (int mode)> pick);

// The EQ section's items, the JUCE EQ menu's ids.
inline constexpr int kEqEType = 1;
inline constexpr int kEqGType = 2;
inline constexpr int kEqDigital = 3;
inline constexpr int kEqReset = 10;
inline constexpr int kEqEditor = 11;
inline constexpr int kEqBandFirst = 30; // + band, 0 HF to 3 LF

struct EqMenuState
{
    ChannelStripParams::EqMode mode = ChannelStripParams::EqMode::EType;
    bool bandChoice = false; // compact mode shows one band, which the menu picks
    int band = 3;
};

struct EqMenuActions
{
    std::function<void (ChannelStripParams::EqMode mode)> type;
    std::function<void (int band)> band;
    std::function<void()> reset;
    std::function<void()> editor;
};

// The three types, the compact band choice, Reset EQ and Open editor.
dusk::MenuModel eqMenu (const EqMenuState& state, const EqMenuActions& actions);

// MIDI learn for one of a strip's controls; see midilearn::buildLearnMenu.
dusk::MenuModel learnMenu (Session& session, MidiBindingTarget target, int index);

// MIDI learn for a bus tone EQ knob: band 0 to 2 the LF, MID and HF gains, -1 the
// highpass corner.
dusk::MenuModel busEqLearnMenu (Session& session, int bus, int band);

// The bus name's right-click menu: "Bus colour" over the colour presets.
dusk::MenuModel busColourMenu (std::function<void (std::uint32_t argb)> pick);
dusk::MenuModel busNameMenu (const StripServices& services, int bus);

inline constexpr int kEqHeaderReset = 10;
inline constexpr int kEqHeaderEditor = 11;

// A bus or master EQ header's menu: Reset EQ, then Open editor...
dusk::MenuModel eqHeaderMenu (std::function<void()> reset, std::function<void()> openEditor);
dusk::MenuModel busEqSectionMenu (ConsoleController& controller, const StripServices& services, int bus);
dusk::MenuModel masterEqSectionMenu (ConsoleController& controller, const StripServices& services);

inline constexpr int kCompOpto = 2;
inline constexpr int kCompFet = 3;
inline constexpr int kCompVca = 4;
inline constexpr int kCompDigital = 5;
inline constexpr int kCompReset = 10;
inline constexpr int kCompEditor = 11;
inline constexpr int kCompKeyNone = 20;
inline constexpr int kCompKeyTrack = 21;
inline constexpr int kCompKeyListen = kCompKeyTrack + SessionLayout::kNumTracks;

// A track as the track menus list it: "6: Drumloop" once it has a name, "Track 6" while
// it keeps its default one.
std::string trackMenuLabel (const Session& session, int track);

// A channel or bus compressor's sidechain source, None or a track, then SC Listen: the
// face's sidechain badge opens it, and the COMP menu carries the same list.
dusk::MenuModel sidechainMenu (const Session& session, ConsoleController& controller, Strip strip, int index);

// The compressor editor's SIDECHAIN button for a source track, kNoKeySource for none:
// "SIDECHAIN", unlit, without a source, otherwise "SC " and the track as the track menus
// list it, lit.
struct SidechainButtonFace
{
    std::string caption;
    bool lit = false;
};
SidechainButtonFace sidechainButtonFace (const Session& session, int source);
// The same for a channel or bus compressor, from the source the session holds.
SidechainButtonFace sidechainButtonFace (const Session& session, Strip strip, int index);

struct CompMenuActions
{
    std::function<void()> reset;
    std::function<void()> editor;
};

// A compressor header's menu: Reset comp, then Open editor...
dusk::MenuModel compMenu (const CompMenuActions& actions);
// The list a channel compressor's mode dropdown opens: Opto, FET, VCA and Digital, the mode
// that plays ticked.
dusk::MenuModel compModeMenu (const Session& session, ConsoleController& controller, int track);
dusk::MenuModel channelCompMenu (const Session& session, ConsoleController& controller, const StripServices& services,
                                 int track);
dusk::MenuModel busCompMenu (const Session& session, ConsoleController& controller, const StripServices& services, int bus);
dusk::MenuModel masterCompMenu (ConsoleController& controller, const StripServices& services);

inline constexpr int kTapeEditor = 11;

// The TAPE pill's menu: Open editor...
dusk::MenuModel tapeMenu (std::function<void()> openEditor);
dusk::MenuModel tapeSectionMenu (const StripServices& services);
// Tape Machine 2's speeds, the stored one ticked; 3.75 only on the American deck.
dusk::MenuModel tapeSpeedMenu (const TapeBinding& tape, float stored, bool american,
                               std::function<void (float value)> pick);
dusk::MenuModel tapeSpeedMenu (const Session& session, ConsoleController& controller);

// One aux send knob's items.
inline constexpr int kSendPrePost = 1;
inline constexpr int kSendReset = 2;
inline constexpr int kSendLearnLevel = 3;
inline constexpr int kSendLearnPrePost = 4;

struct SendMenuActions
{
    std::function<void()> togglePreFader;
    std::function<void()> reset;
    std::function<void()> learnLevel;
    std::function<void()> learnPreFader;
};

// "Track N AUX K send": the PRE/POST switch named for what a pick does, Reset to
// off, and MIDI learn for the level and for the tap.
dusk::MenuModel sendMenu (int track, int send, bool preFader, const SendMenuActions& actions);

// The compact AUX pill's items.
inline constexpr int kSendsTapFirst = 10; // + send
inline constexpr int kSendsReset = 20;
inline constexpr int kSendsEditor = 21;

struct SendsMenuActions
{
    std::function<void (int send)> togglePreFader;
    std::function<void()> reset;
    std::function<void()> editor;
};

// "Track N AUX sends": each send's tap, ticked when pre-fader, then Reset sends
// and Open AUX editor.
dusk::MenuModel sendsMenu (int track, const std::array<bool, 4>& preFader, const SendsMenuActions& actions);

// The two menus run through the console: the tap through the controller, read
// when the pick runs; a reset as one gesture per send, which READ refuses; learn
// as a menu of its own through showLearn; the editor through openEditor.
dusk::MenuModel sendMenu (Session& session, const ConsoleModel& model, ConsoleController& controller, int track,
                          int send, std::function<void (dusk::MenuModel learn)> showLearn);
dusk::MenuModel sendsMenu (Session& session, const ConsoleModel& model, ConsoleController& controller, int track,
                           std::function<void()> openEditor);
} // namespace duskstudio::console::menus
