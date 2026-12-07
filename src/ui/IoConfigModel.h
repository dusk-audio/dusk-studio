#pragma once

#include "../foundation/MenuModel.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

// What a track's input settings dialog offers: the rows each mode shows, the text
// each choice reads, the list each row opens and where everything sits, in design
// pixels. Modes are Track::Mode values: 0 Mono, 1 Stereo, 2 MIDI.
namespace duskstudio::ioconfig
{
enum class Field
{
    mode,
    input,
    inputR,
    midiInput,
    midiChannel,
    midiOutput
};

inline constexpr std::array<Field, 6> kAllFields { Field::mode, Field::input, Field::inputR,
                                                  Field::midiInput, Field::midiChannel, Field::midiOutput };

inline constexpr int kMono = 0;
inline constexpr int kStereo = 1;
inline constexpr int kMidi = 2;

int clampMode (int mode) noexcept;

// The rows a mode shows, top to bottom.
std::vector<Field> fields (int mode);
std::string caption (Field field, int mode);
// What a scenario and the accessibility tree call the row.
std::string controlName (Field field);

std::string modeText (int mode);
// A track's input source: -2 follows the track number, -1 is none, else a fixed input.
std::string inputText (int source, int trackIndex);
// The input the left side reads from, which a following track takes from its number;
// -1 for none.
int resolvedLeft (int source, int trackIndex) noexcept;
// The right input's follow choice pairs with wherever the left one resolves.
std::string inputRText (int sourceR, int leftInput);
// 0 is Omni, 1 to 16 a channel.
std::string channelText (int channel);
// A MIDI port by its index in `names`; None for -1 and for an index the list lacks.
std::string portText (const std::vector<std::string>& names, int index);

// What the strip's I/O button reads.
std::string summary (int mode, const std::string& input, const std::string& inputR,
                     const std::string& port, const std::string& channel);

// Whether the audio device offers an input; every one is while its width is unknown (-1).
bool offered (int input, int captureWidth) noexcept;

// The lists, with the current choice ticked. An input the device does not offer stays
// listed, greyed, so a session made on a bigger interface still shows what it was set to.
dusk::MenuModel modeMenu (int mode);
dusk::MenuModel inputMenu (int source, int trackIndex, int inputCount, int captureWidth);
dusk::MenuModel inputRMenu (int sourceR, int leftInput, int inputCount, int captureWidth);
dusk::MenuModel channelMenu (int channel);
dusk::MenuModel portMenu (const std::vector<std::string>& names, int index);

// The value a pick from each list stands for.
int modeFor (int id) noexcept;
int sourceFor (int id) noexcept;
int channelFor (int id) noexcept;
int portFor (int id) noexcept;

// The port a track's saved identifier names in the current list, which survives a
// reordered list; a track that never chose by identifier keeps its index while the
// list still has it. -1 when the port is gone.
int resolvePort (const std::string& identifier, int index, const std::vector<std::string>& identifiers);

// A track's input settings as the dialog and the strip's I/O button read them.
struct TrackIo
{
    int track = 0;
    int mode = kMono;
    int source = -2;
    int sourceR = -2;
    int midiInput = -1;
    int midiChannel = 0;
    int midiOutput = -1;
};

// The dialog's title: the track's name, or its number while it has none.
std::string title (const std::string& trackName, int track);
// What a row's box reads, with the MIDI ports named from the current device lists.
std::string fieldText (const TrackIo& io, Field field, const std::vector<std::string>& inputPorts,
                       const std::vector<std::string>& outputPorts);
// What the strip's I/O button reads for the track.
std::string summary (const TrackIo& io, const std::vector<std::string>& inputPorts);
// The list a row opens, the current choice ticked.
dusk::MenuModel menu (const TrackIo& io, Field field, int trackCount, int captureWidth,
                      const std::vector<std::string>& inputPorts, const std::vector<std::string>& outputPorts);

// Why a mode pick is turned down, as the alert that says so.
struct Refusal
{
    std::string title, message;
};
// Empty when the pick may change the mode: none is taken while recording or frozen.
std::optional<Refusal> modeRefusal (int current, int mode, bool recording, bool frozen);
// A plug-in of the other kind in the insert unloads on a mode change: an effect cannot
// ride a MIDI track, nor an instrument an audio one.
bool modeUnloadsInsert (int mode, bool insertIsInstrument) noexcept;

struct Rect
{
    int x = 0, y = 0, width = 0, height = 0;

    bool contains (float px, float py) const noexcept
    {
        return px >= static_cast<float> (x) && py >= static_cast<float> (y)
            && px < static_cast<float> (x + width) && py < static_cast<float> (y + height);
    }
};

struct Row
{
    Field field = Field::mode;
    Rect caption;
    Rect box;
};

struct Layout
{
    int width = 0;
    int height = 0;
    Rect title;
    // The MIDI activity lamp and its caption, at the title row's right; empty off MIDI.
    Rect activity;
    Rect activityCaption;
    std::vector<Row> rows;

    const Row* row (Field field) const noexcept;
};

Layout layout (int mode);
} // namespace duskstudio::ioconfig
