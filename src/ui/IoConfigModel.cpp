#include "IoConfigModel.h"

#include <algorithm>

namespace duskstudio::ioconfig
{
namespace
{
constexpr int kWidth = 290;
constexpr int kInset = 8;
constexpr int kRowHeight = 24;
constexpr int kRowGap = 6;
constexpr int kTitleHeight = 20;
constexpr int kTitleGap = 8;
constexpr int kGutterWidth = 90;
constexpr int kGutterGap = 6;
constexpr int kActivityCaptionWidth = 50;
constexpr int kActivityLamp = 12;

constexpr int kFollowId = 1;
constexpr int kNoneId = 2;
constexpr int kFixedId = 100;

std::string number (int value)
{
    return std::to_string (value);
}

void addInputs (dusk::MenuModel& menu, int source, int inputCount, int captureWidth)
{
    for (int i = 0; i < inputCount; ++i)
        menu.addItem (kFixedId + i, "In " + number (i + 1) + " (fixed)", offered (i, captureWidth), source == i);
}
} // namespace

int clampMode (int mode) noexcept
{
    return std::clamp (mode, kMono, kMidi);
}

std::vector<Field> fields (int mode)
{
    switch (clampMode (mode))
    {
        case kMono:   return { Field::mode, Field::input };
        case kStereo: return { Field::mode, Field::input, Field::inputR };
        default:      return { Field::mode, Field::midiInput, Field::midiChannel, Field::midiOutput };
    }
}

std::string caption (Field field, int mode)
{
    switch (field)
    {
        case Field::mode:        return "Mode";
        case Field::input:       return clampMode (mode) == kStereo ? "Input L" : "Input";
        case Field::inputR:      return "Input R";
        case Field::midiInput:   return "MIDI port";
        case Field::midiChannel: return "Channel";
        case Field::midiOutput:  return "MIDI out";
    }
    return {};
}

std::string controlName (Field field)
{
    switch (field)
    {
        case Field::mode:        return "mode";
        case Field::input:       return "input";
        case Field::inputR:      return "input_r";
        case Field::midiInput:   return "midi_port";
        case Field::midiChannel: return "channel";
        case Field::midiOutput:  return "midi_out";
    }
    return {};
}

std::string modeText (int mode)
{
    switch (clampMode (mode))
    {
        case kMono:   return "Mono";
        case kStereo: return "Stereo";
        default:      return "MIDI";
    }
}

std::string inputText (int source, int trackIndex)
{
    if (source == -2) return "In " + number (trackIndex + 1) + " (follow)";
    if (source < 0)   return "None";
    return "In " + number (source + 1) + " (fixed)";
}

int resolvedLeft (int source, int trackIndex) noexcept
{
    return source == -2 ? trackIndex : source;
}

std::string inputRText (int sourceR, int leftInput)
{
    if (sourceR == -2) return leftInput >= 0 ? "In " + number (leftInput + 2) + " (follow)" : "(follow)";
    if (sourceR < 0)   return "None";
    return "In " + number (sourceR + 1) + " (fixed)";
}

std::string channelText (int channel)
{
    return channel <= 0 ? "Omni" : "Ch " + number (channel);
}

std::string portText (const std::vector<std::string>& names, int index)
{
    return index >= 0 && index < static_cast<int> (names.size()) ? names[static_cast<std::size_t> (index)] : "None";
}

std::string summary (int mode, const std::string& input, const std::string& inputR,
                     const std::string& port, const std::string& channel)
{
    switch (clampMode (mode))
    {
        case kMono:
            return "Mono " + (input.empty() ? std::string ("None") : input);
        case kStereo:
            return "Stereo " + (input.empty() ? std::string ("?") : input)
                 + " / " + (inputR.empty() ? std::string ("?") : inputR);
        default:
            return "MIDI " + (port.empty() ? std::string ("None") : port) + " \xc2\xb7 "
                 + (channel.empty() ? std::string ("Omni") : channel);
    }
}

bool offered (int input, int captureWidth) noexcept
{
    return captureWidth < 0 || (input >= 0 && input < captureWidth);
}

dusk::MenuModel modeMenu (int mode)
{
    dusk::MenuModel menu;
    for (int m = kMono; m <= kMidi; ++m)
        menu.addItem (m + 1, modeText (m), true, clampMode (mode) == m);
    return menu;
}

dusk::MenuModel inputMenu (int source, int trackIndex, int inputCount, int captureWidth)
{
    dusk::MenuModel menu;
    menu.addItem (kFollowId, inputText (-2, trackIndex), offered (trackIndex, captureWidth), source == -2);
    menu.addItem (kNoneId, "None", true, source == -1);
    addInputs (menu, source, inputCount, captureWidth);
    return menu;
}

dusk::MenuModel inputRMenu (int sourceR, int leftInput, int inputCount, int captureWidth)
{
    dusk::MenuModel menu;
    menu.addItem (kFollowId, inputRText (-2, leftInput), leftInput >= 0 && offered (leftInput + 1, captureWidth),
                  sourceR == -2);
    menu.addItem (kNoneId, "None", true, sourceR == -1);
    addInputs (menu, sourceR, inputCount, captureWidth);
    return menu;
}

dusk::MenuModel channelMenu (int channel)
{
    dusk::MenuModel menu;
    menu.addItem (1, "Omni", true, channel <= 0);
    for (int ch = 1; ch <= 16; ++ch)
        menu.addItem (1 + ch, channelText (ch), true, channel == ch);
    return menu;
}

dusk::MenuModel portMenu (const std::vector<std::string>& names, int index)
{
    dusk::MenuModel menu;
    const bool known = index >= 0 && index < static_cast<int> (names.size());
    menu.addItem (1, "None", true, ! known);
    for (int i = 0; i < static_cast<int> (names.size()); ++i)
        menu.addItem (2 + i, names[static_cast<std::size_t> (i)], true, i == index);
    return menu;
}

int modeFor (int id) noexcept
{
    return clampMode (id - 1);
}

int sourceFor (int id) noexcept
{
    if (id == kFollowId) return -2;
    if (id >= kFixedId)  return id - kFixedId;
    return -1;
}

int channelFor (int id) noexcept
{
    return id <= 1 ? 0 : std::min (16, id - 1);
}

int portFor (int id) noexcept
{
    return id <= 1 ? -1 : id - 2;
}

std::string title (const std::string& trackName, int track)
{
    return (trackName.empty() ? "Track " + number (track + 1) : trackName) + " \xe2\x80\x94 Input";
}

std::string fieldText (const TrackIo& io, Field field, const std::vector<std::string>& inputPorts,
                       const std::vector<std::string>& outputPorts)
{
    switch (field)
    {
        case Field::mode:        return modeText (io.mode);
        case Field::input:       return inputText (io.source, io.track);
        case Field::inputR:      return inputRText (io.sourceR, resolvedLeft (io.source, io.track));
        case Field::midiInput:   return portText (inputPorts, io.midiInput);
        case Field::midiChannel: return channelText (io.midiChannel);
        case Field::midiOutput:  return portText (outputPorts, io.midiOutput);
    }
    return {};
}

std::string summary (const TrackIo& io, const std::vector<std::string>& inputPorts)
{
    const int mode = clampMode (io.mode);
    if (mode == kMidi)
        return summary (mode, {}, {}, portText (inputPorts, io.midiInput), channelText (io.midiChannel));
    return summary (mode, fieldText (io, Field::input, inputPorts, {}),
                    mode == kStereo ? fieldText (io, Field::inputR, inputPorts, {}) : std::string {}, {}, {});
}

dusk::MenuModel menu (const TrackIo& io, Field field, int trackCount, int captureWidth,
                      const std::vector<std::string>& inputPorts, const std::vector<std::string>& outputPorts)
{
    switch (field)
    {
        case Field::mode:        return modeMenu (io.mode);
        case Field::input:       return inputMenu (io.source, io.track, trackCount, captureWidth);
        case Field::inputR:
            return inputRMenu (io.sourceR, resolvedLeft (io.source, io.track), trackCount, captureWidth);
        case Field::midiInput:   return portMenu (inputPorts, io.midiInput);
        case Field::midiChannel: return channelMenu (io.midiChannel);
        case Field::midiOutput:  return portMenu (outputPorts, io.midiOutput);
    }
    return {};
}

std::optional<Refusal> modeRefusal (int current, int mode, bool recording, bool frozen)
{
    if (mode == current)
        return std::nullopt;
    if (recording)
        return Refusal { "Recording in progress", "Stop recording before changing this track's mode." };
    // Its rendered file and bypassed DSP assume the mode it froze in.
    if (frozen)
        return Refusal { "Track is frozen", "Unfreeze this track before changing its mode." };
    return std::nullopt;
}

bool modeUnloadsInsert (int mode, bool insertIsInstrument) noexcept
{
    return (clampMode (mode) == kMidi) != insertIsInstrument;
}

int resolvePort (const std::string& identifier, int index, const std::vector<std::string>& identifiers)
{
    if (! identifier.empty())
    {
        const auto found = std::find (identifiers.begin(), identifiers.end(), identifier);
        return found != identifiers.end() ? static_cast<int> (found - identifiers.begin()) : -1;
    }
    return index >= 0 && index < static_cast<int> (identifiers.size()) ? index : -1;
}

const Row* Layout::row (Field field) const noexcept
{
    const auto found = std::find_if (rows.begin(), rows.end(), [field] (const Row& r) { return r.field == field; });
    return found != rows.end() ? &*found : nullptr;
}

Layout layout (int mode)
{
    Layout laid;
    const auto shown = fields (mode);
    const int count = static_cast<int> (shown.size());
    laid.width = kWidth;
    laid.height = kInset + kTitleHeight + kTitleGap + count * kRowHeight + (count - 1) * kRowGap + kInset;

    const int inner = kWidth - 2 * kInset;
    laid.title = { kInset, kInset, inner, kTitleHeight };
    if (clampMode (mode) == kMidi)
    {
        const int right = kInset + inner;
        laid.activity = { right - kTitleHeight + (kTitleHeight - kActivityLamp) / 2,
                          kInset + (kTitleHeight - kActivityLamp) / 2, kActivityLamp, kActivityLamp };
        laid.activityCaption = { right - kTitleHeight - 4 - kActivityCaptionWidth, kInset,
                                 kActivityCaptionWidth, kTitleHeight };
        laid.title.width = laid.activityCaption.x - kInset;
    }

    int y = kInset + kTitleHeight + kTitleGap;
    for (const auto field : shown)
    {
        Row row;
        row.field = field;
        row.caption = { kInset, y, kGutterWidth, kRowHeight };
        row.box = { kInset + kGutterWidth + kGutterGap, y, inner - kGutterWidth - kGutterGap, kRowHeight };
        laid.rows.push_back (row);
        y += kRowHeight + kRowGap;
    }
    return laid;
}
} // namespace duskstudio::ioconfig
