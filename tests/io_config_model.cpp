#include <catch2/catch_test_macros.hpp>

#include "ui/IoConfigModel.h"

#include <string>
#include <vector>

// The input settings' rows, texts and lists, which the strip, its I/O button and the
// native dialog all read: the follow choices name the input they resolve to, an input
// the device lacks stays listed greyed, and a pick maps back to the value it stands for.

namespace io = duskstudio::ioconfig;

namespace
{
std::vector<std::string> texts (const dusk::MenuModel& menu)
{
    std::vector<std::string> out;
    for (const auto& item : menu.items())
        out.push_back (item.text);
    return out;
}

const dusk::MenuItem& item (const dusk::MenuModel& menu, const std::string& text)
{
    const auto* found = menu.findText (text);
    REQUIRE (found != nullptr);
    return *found;
}
} // namespace

TEST_CASE ("Input settings show the rows each mode uses, with their captions")
{
    using F = io::Field;
    REQUIRE (io::fields (io::kMono) == std::vector<F> { F::mode, F::input });
    REQUIRE (io::fields (io::kStereo) == std::vector<F> { F::mode, F::input, F::inputR });
    REQUIRE (io::fields (io::kMidi) == std::vector<F> { F::mode, F::midiInput, F::midiChannel, F::midiOutput });
    REQUIRE (io::fields (7) == io::fields (io::kMidi));
    REQUIRE (io::caption (F::input, io::kMono) == "Input");
    REQUIRE (io::caption (F::input, io::kStereo) == "Input L");
    REQUIRE (io::caption (F::inputR, io::kStereo) == "Input R");
    REQUIRE (io::caption (F::midiInput, io::kMidi) == "MIDI port");
    REQUIRE (io::caption (F::midiChannel, io::kMidi) == "Channel");
    REQUIRE (io::caption (F::midiOutput, io::kMidi) == "MIDI out");
}

TEST_CASE ("Input settings name the input each choice reads from")
{
    REQUIRE (io::inputText (-2, 0) == "In 1 (follow)");
    REQUIRE (io::inputText (-2, 17) == "In 18 (follow)");
    REQUIRE (io::inputText (-1, 3) == "None");
    REQUIRE (io::inputText (5, 3) == "In 6 (fixed)");

    SECTION ("the right input's follow choice pairs with where the left one resolves")
    {
        REQUIRE (io::resolvedLeft (-2, 4) == 4);
        REQUIRE (io::resolvedLeft (9, 4) == 9);
        REQUIRE (io::inputRText (-2, io::resolvedLeft (-2, 4)) == "In 6 (follow)");
        REQUIRE (io::inputRText (-2, io::resolvedLeft (9, 4)) == "In 11 (follow)");
        REQUIRE (io::inputRText (-2, io::resolvedLeft (-1, 4)) == "(follow)");
        REQUIRE (io::inputRText (-1, 4) == "None");
        REQUIRE (io::inputRText (2, 4) == "In 3 (fixed)");
    }

    SECTION ("channels and ports")
    {
        REQUIRE (io::channelText (0) == "Omni");
        REQUIRE (io::channelText (16) == "Ch 16");
        const std::vector<std::string> ports { "Keys", "Pads" };
        REQUIRE (io::portText (ports, 1) == "Pads");
        REQUIRE (io::portText (ports, -1) == "None");
        REQUIRE (io::portText (ports, 2) == "None");
    }
}

TEST_CASE ("The I/O button sums up the mode and its inputs")
{
    REQUIRE (io::summary (io::kMono, "In 1 (follow)", "", "", "") == "Mono In 1 (follow)");
    REQUIRE (io::summary (io::kMono, "", "", "", "") == "Mono None");
    REQUIRE (io::summary (io::kStereo, "In 1 (follow)", "None", "", "") == "Stereo In 1 (follow) / None");
    REQUIRE (io::summary (io::kMidi, "", "", "Keys", "Ch 3") == "MIDI Keys \xc2\xb7 Ch 3");
    REQUIRE (io::summary (io::kMidi, "", "", "", "") == "MIDI None \xc2\xb7 Omni");
}

TEST_CASE ("Input lists keep an input the device lacks, greyed, and tick the current one")
{
    const auto menu = io::inputMenu (5, 0, 24, 4);
    const auto shown = texts (menu);
    REQUIRE (shown.size() == 26);
    REQUIRE (shown[0] == "In 1 (follow)");
    REQUIRE (shown[1] == "None");
    REQUIRE (shown[25] == "In 24 (fixed)");
    REQUIRE (item (menu, "In 1 (follow)").enabled);
    REQUIRE (item (menu, "In 4 (fixed)").enabled);
    REQUIRE_FALSE (item (menu, "In 5 (fixed)").enabled);
    REQUIRE (item (menu, "In 6 (fixed)").ticked);
    REQUIRE_FALSE (item (menu, "None").ticked);

    SECTION ("a following track's input is greyed when the device lacks it")
    {
        REQUIRE_FALSE (item (io::inputMenu (-2, 6, 24, 4), "In 7 (follow)").enabled);
        REQUIRE (item (io::inputMenu (-2, 6, 24, -1), "In 7 (follow)").enabled);
    }

    SECTION ("the right input follows the left one, and is greyed past the device's last input")
    {
        REQUIRE (item (io::inputRMenu (-2, 2, 24, 4), "In 4 (follow)").enabled);
        REQUIRE_FALSE (item (io::inputRMenu (-2, 3, 24, 4), "In 5 (follow)").enabled);
        REQUIRE_FALSE (item (io::inputRMenu (-2, -1, 24, 4), "(follow)").enabled);
        REQUIRE (item (io::inputRMenu (-2, 2, 24, 4), "In 4 (follow)").ticked);
    }
}

TEST_CASE ("A pick from an input settings list stands for the value it names")
{
    const auto pick = [] (const dusk::MenuModel& menu, const std::string& text) { return item (menu, text).id; };

    REQUIRE (io::modeFor (pick (io::modeMenu (io::kMono), "MIDI")) == io::kMidi);
    REQUIRE (item (io::modeMenu (io::kStereo), "Stereo").ticked);

    const auto inputs = io::inputMenu (-2, 0, 24, -1);
    REQUIRE (io::sourceFor (pick (inputs, "In 1 (follow)")) == -2);
    REQUIRE (io::sourceFor (pick (inputs, "None")) == -1);
    REQUIRE (io::sourceFor (pick (inputs, "In 18 (fixed)")) == 17);

    const auto channels = io::channelMenu (3);
    REQUIRE (texts (channels).size() == 17);
    REQUIRE (item (channels, "Ch 3").ticked);
    REQUIRE (io::channelFor (pick (channels, "Omni")) == 0);
    REQUIRE (io::channelFor (pick (channels, "Ch 16")) == 16);

    const std::vector<std::string> ports { "Keys", "Pads" };
    const auto portList = io::portMenu (ports, 7);
    REQUIRE (item (portList, "None").ticked);
    REQUIRE (io::portFor (pick (portList, "None")) == -1);
    REQUIRE (io::portFor (pick (portList, "Pads")) == 1);
    REQUIRE (item (io::portMenu (ports, 0), "Keys").ticked);
}

TEST_CASE ("A MIDI port is found again by its identifier after the list changes")
{
    const std::vector<std::string> ids { "seq:20", "seq:24", "seq:32" };
    REQUIRE (io::resolvePort ("seq:32", 0, ids) == 2);
    REQUIRE (io::resolvePort ("seq:99", 1, ids) == -1);
    REQUIRE (io::resolvePort ("", 1, ids) == 1);
    REQUIRE (io::resolvePort ("", 3, ids) == -1);
    REQUIRE (io::resolvePort ("", -1, ids) == -1);
}

TEST_CASE ("Input settings grow a row at a time and keep their boxes in one column")
{
    const auto mono = io::layout (io::kMono);
    const auto stereo = io::layout (io::kStereo);
    const auto midi = io::layout (io::kMidi);
    REQUIRE (mono.width == 290);
    REQUIRE (mono.height == 98);
    REQUIRE (stereo.height == mono.height + 30);
    REQUIRE (midi.height == stereo.height + 30);
    REQUIRE (mono.activity.width == 0);
    REQUIRE (midi.activity.width > 0);
    REQUIRE (midi.title.x + midi.title.width <= midi.activityCaption.x);

    const auto* channel = midi.row (io::Field::midiChannel);
    REQUIRE (channel != nullptr);
    REQUIRE (mono.row (io::Field::midiChannel) == nullptr);
    for (const auto& row : midi.rows)
    {
        REQUIRE (row.box.x == channel->box.x);
        REQUIRE (row.box.width == channel->box.width);
        REQUIRE (row.box.x + row.box.width <= midi.width - 8);
    }
    REQUIRE (channel->box.contains (static_cast<float> (channel->box.x), static_cast<float> (channel->box.y)));
    REQUIRE_FALSE (channel->box.contains (static_cast<float> (channel->box.x + channel->box.width),
                                          static_cast<float> (channel->box.y)));
}

TEST_CASE ("Input settings read a track's own settings, with its MIDI ports named from the device lists")
{
    using F = io::Field;
    const std::vector<std::string> ins { "Keystation 49", "Virtual Keyboard" };
    const std::vector<std::string> outs { "TR-8S" };

    io::TrackIo track;
    track.track = 4;
    REQUIRE (io::title ("", 4) == "Track 5 \xe2\x80\x94 Input");
    REQUIRE (io::title ("Bass DI", 4) == "Bass DI \xe2\x80\x94 Input");
    REQUIRE (io::fieldText (track, F::mode, ins, outs) == "Mono");
    REQUIRE (io::fieldText (track, F::input, ins, outs) == "In 5 (follow)");
    REQUIRE (io::summary (track, ins) == "Mono In 5 (follow)");

    track.mode = io::kStereo;
    REQUIRE (io::fieldText (track, F::inputR, ins, outs) == "In 6 (follow)");
    REQUIRE (io::summary (track, ins) == "Stereo In 5 (follow) / In 6 (follow)");

    track.mode = io::kMidi;
    track.midiInput = 1;
    track.midiChannel = 10;
    track.midiOutput = 0;
    REQUIRE (io::fieldText (track, F::midiInput, ins, outs) == "Virtual Keyboard");
    REQUIRE (io::fieldText (track, F::midiChannel, ins, outs) == "Ch 10");
    REQUIRE (io::fieldText (track, F::midiOutput, ins, outs) == "TR-8S");
    REQUIRE (io::summary (track, ins) == "MIDI Virtual Keyboard \xc2\xb7 Ch 10");

    // A port the list no longer has reads None, as an unplugged device does.
    track.midiInput = 5;
    REQUIRE (io::fieldText (track, F::midiInput, ins, outs) == "None");
    REQUIRE (io::summary (track, ins) == "MIDI None \xc2\xb7 Ch 10");
}

TEST_CASE ("Input settings drop the list of the row pressed, ticked at the track's choice")
{
    using F = io::Field;
    const std::vector<std::string> ins { "Keystation 49", "Virtual Keyboard" };
    io::TrackIo track;
    track.mode = io::kMidi;
    track.midiInput = 1;
    const auto ports = io::menu (track, F::midiInput, 24, 8, ins, {});
    REQUIRE (texts (ports) == texts (io::portMenu (ins, 1)));
    REQUIRE (item (ports, "Virtual Keyboard").ticked);
    REQUIRE (texts (io::menu (track, F::mode, 24, 8, ins, {})) == texts (io::modeMenu (io::kMidi)));
    REQUIRE (texts (io::menu (track, F::midiOutput, 24, 8, ins, {})) == texts (io::portMenu ({}, -1)));
}

TEST_CASE ("A mode pick is turned down while recording or frozen, and unloads an insert of the other kind")
{
    REQUIRE_FALSE (io::modeRefusal (io::kMono, io::kMidi, false, false).has_value());
    REQUIRE_FALSE (io::modeRefusal (io::kMidi, io::kMidi, true, true).has_value());
    const auto recording = io::modeRefusal (io::kMono, io::kStereo, true, true);
    REQUIRE (recording.has_value());
    REQUIRE (recording->title == "Recording in progress");
    const auto frozen = io::modeRefusal (io::kMidi, io::kMono, false, true);
    REQUIRE (frozen.has_value());
    REQUIRE (frozen->title == "Track is frozen");
    REQUIRE (frozen->message == "Unfreeze this track before changing its mode.");

    REQUIRE (io::modeUnloadsInsert (io::kMidi, false));
    REQUIRE_FALSE (io::modeUnloadsInsert (io::kMidi, true));
    REQUIRE (io::modeUnloadsInsert (io::kStereo, true));
    REQUIRE_FALSE (io::modeUnloadsInsert (io::kMono, false));
}
