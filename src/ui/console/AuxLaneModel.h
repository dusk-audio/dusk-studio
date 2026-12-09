#pragma once

#include "Rect.h"
#include "../../engine/device/ChannelSet.h"
#include "../../foundation/MenuModel.h"
#include "../../session/Session.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace duskstudio { enum class MidiBindingTarget : int; }

// The AUX stage's side columns as data: the return strip on the lane's left
// (name, mute, automation mode, output routing, return fader and output meter)
// and the Sources panel on its right (each channel's send to the lane). The
// lane's centre, the insert slot and its editor, is not here.
namespace duskstudio::console::auxlane
{
inline constexpr int kReturnWidth = 150;
inline constexpr int kSourcesWidth = 280;

inline constexpr float kMeterMinDb = -60.0f;
inline constexpr float kMeterMaxDb = 6.0f;

// 0 at -60 dB and below, 1 at +6 dB and above.
float meterFraction (float db) noexcept;
// 0 green, 1 yellow from 0 dB, 2 red into clipping.
int meterZone (float fraction) noexcept;
// The zone's colour, 0xAARRGGBB.
std::uint32_t meterColour (float fraction) noexcept;

// "OFF", "READ", "WRITE" or "TOUCH", what the mode button reads, as on every strip.
const char* automationLabel (int mode) noexcept;
// "Off", "Read", "Write" or "Touch".
const char* automationName (int mode) noexcept;

// The device's output channels: the ones open, and how many it has; total is -1
// with no device.
struct OutputChannels
{
    device::ChannelSet active;
    int total = -1;
};

inline constexpr int kMasterOnly = 1;

struct OutputPair
{
    int id = kMasterOnly;
    std::string label;
};

// "Master only", then "Out 1-2", "Out 3-4" and on for each pair whose two
// channels are both open: a cue to a closed pair would play nothing.
std::vector<OutputPair> outputPairs (const OutputChannels& outputs);
// What a stored routing shows as: its pair while the device has it open, and
// Master only otherwise, without the stored routing changing.
const OutputPair& shownOutputPair (const std::vector<OutputPair>& pairs, int stored);
// The routing a picked entry stores: -1 for Master only.
int storedOutputPair (int id) noexcept;

// A Sources row's name. A default name is the track's own number, which the row's
// swatch already shows, so it reads "Trk N".
std::string sourceName (const std::string& name, int track);

// The return strip's controls, in design pixels from the strip's top-left.
struct ReturnLayout
{
    Rect plate, name, mute, automation, output, fader, faderValue, meter;
};
ReturnLayout returnLayout (int width, int height);
// Where a control's help of this size sits: under the control, or over it where the
// strip has no room below, and inside the strip either way.
Rect helpBox (const ReturnLayout& layout, const Rect& control, int width, int height);

// One Sources row: the track's swatch and number, its name, its input meter and
// its send level.
struct SourceRowLayout
{
    Rect row, swatch, name, meter, value;
};

struct SourcesLayout
{
    Rect plate, header;
    // The rows that fit, from track 1 down.
    std::vector<SourceRowLayout> rows;
};
SourcesLayout sourcesLayout (int width, int height);

// The return fader's position. It follows the live level, which automation, MIDI
// and the engine move, once that has moved by more than 0.05 dB, and otherwise
// stays where the user put it: with the engine stopped the live level stands
// still, and a level the user set must not spring back to it.
struct FaderFollow
{
    float shown = 0.0f;
    float lastLive = 0.0f;

    void follow (float live, bool touched) noexcept;
};

struct ReturnHost
{
    // A name the lane takes, already trimmed and cut, as one undoable edit.
    std::function<void (const std::string& name)> rename;
    // The mute a click left, after it is stored; the lane records it in WRITE.
    std::function<void (bool muted)> muteClicked;
    std::function<OutputChannels()> outputs;
};

// The return strip's state and every change it makes, the same for the pointer,
// the keyboard and assistive technology. Message thread only.
class ReturnController final : public std::enable_shared_from_this<ReturnController>
{
public:
    static std::shared_ptr<ReturnController> create (Session& session, int lane, ReturnHost host);

    int lane() const noexcept { return laneIndex; }
    const AuxLane& auxLane() const;

    // The strip's size in design pixels, which the host's layout gives it.
    void setSize (int width, int height) noexcept;
    ReturnLayout layout() const { return returnLayout (width, height); }

    // Samples what the strip draws from the audio thread and the device: the live
    // return level, the output meter and the output routing. Between frames, never
    // from inside a draw.
    void sample();
    // A load stored the lane's levels, which a stopped engine never carries to the
    // live level the fader follows: the fader takes the stored level, and any hold
    // on it ends.
    void sessionReplaced();

    bool readLocked() const noexcept;
    int automationMode() const noexcept;
    // READ and TOUCH play the lane's mute; OFF and WRITE show the switch, which the
    // lane's value trails by a block.
    bool muteShown() const noexcept;
    float faderDb() const noexcept { return fader.shown; }
    float meterLeft() const noexcept { return meterL; }
    float meterRight() const noexcept { return meterR; }
    const std::string& outputLabel() const noexcept { return output.label; }
    int outputId() const noexcept { return output.id; }

    // READ locks the mute and the fader, so these do nothing then.
    void setMuted (bool muted);
    // A drag: TOUCH hands the fader to the user between begin and end.
    void beginFader();
    void moveFader (float db);
    void endFader();
    // A click, a typed level or a reset: one gesture.
    void setFaderDb (float db);

    void setAutomationMode (int mode);
    void setOutputPair (int id);
    // Blank, or the name the lane has, changes nothing.
    void rename (const std::string& name);

    // Menus whose items do their own work, safe to pick after the strip has gone.
    dusk::MenuModel automationMenu();
    dusk::MenuModel outputMenu();
    dusk::MenuModel learnMenu (MidiBindingTarget target);

private:
    ReturnController (Session& session, int lane, ReturnHost host);
    AuxLaneParams& params() const;
    // Lists the pairs again only when the device's outputs change, and finds the
    // shown entry again only when they or the stored routing do.
    void refreshOutput();

    Session& session;
    int laneIndex = 0;
    ReturnHost host;
    int width = kReturnWidth, height = 400;
    FaderFollow fader;
    bool faderHeld = false;
    float meterL = 0.0f, meterR = 0.0f;
    OutputChannels device;
    std::vector<OutputPair> pairs;
    int shownFor = 0;
    OutputPair output;
};

struct SourceRow
{
    bool sendOn = false;
    float level = 0.0f; // the track's input meter, as meterFraction
    std::string value = "-inf";
    std::uint32_t colour = 0;
    std::string name;
    std::string shownName; // sourceName of the name
};

// The Sources rows as last sampled. The input meters are raw per-block peaks, so
// a panel draws the sample and never reads them again. Message thread only.
class SourcesModel
{
public:
    SourcesModel (const Session& session, int lane);

    // The panel's size in design pixels, which the host's layout gives it.
    void setSize (int width, int height) noexcept;
    SourcesLayout layout() const { return sourcesLayout (width, height); }

    // True when what the rows draw moved: a send, a name, a colour, or a meter's
    // fill to the pixel or its colour. Between frames, never from inside a draw.
    bool sample();
    const SourceRow& row (int track) const { return rows[(std::size_t) track]; }
    int lane() const noexcept { return laneIndex; }
    // Counts the samples that moved what the rows draw.
    std::uint64_t generation() const noexcept { return moves; }

private:
    const Session& session;
    int laneIndex = 0;
    int width = kSourcesWidth, height = 400;
    std::uint64_t moves = 0;
    bool sampled = false;
    std::array<SourceRow, SessionLayout::kNumTracks> rows {};
};
} // namespace duskstudio::console::auxlane
