// The panic-probe and no-window fixture plugins, exercised on their own: the
// scenario suite reads these counters to decide whether a transport panic
// reached the plugin, so the fixtures need coverage of their own.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "foundation/MidiBuffer.h"

#if DUSKSTUDIO_HAS_NATIVE_CLAP
 #include "engine/clap/NativeClapSlot.h"
#endif

#if DUSKSTUDIO_HAS_NATIVE_VST3
 #include "engine/MidiPanic.h"
 #include "engine/vst3/NativeVst3Slot.h"
 #include "engine/vst3/Vst3Bundle.h"
 #include "engine/vst3/Vst3ParameterChanges.h"
 #include "fixtures/MappedVst3Probe.h"
 #include "support/AllocationObserver.h"
 #include <pluginterfaces/vst/ivstmidicontrollers.h>
#endif

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using Catch::Matchers::WithinAbs;

namespace
{
constexpr int kBlock = 64;

void addMidi (dusk::MidiBuffer& buffer, std::uint8_t status, std::uint8_t d1,
              std::uint8_t d2)
{
    const std::array<std::uint8_t, 3> bytes { status, d1, d2 };
    buffer.addEvent (bytes.data(), (int) bytes.size(), 0);
}

void addMidiAt (dusk::MidiBuffer& buffer, std::uint8_t status, std::uint8_t d1,
                std::uint8_t d2, int samplePosition)
{
    const std::array<std::uint8_t, 3> bytes { status, d1, d2 };
    buffer.addEvent (bytes.data(), (int) bytes.size(), samplePosition);
}
} // namespace

#if DUSKSTUDIO_HAS_NATIVE_CLAP
namespace
{
union AnyClapEvent
{
    clap_event_header_t header;
    clap_event_note_t   note;
    clap_event_midi_t   midi;
};

// A hand-built CLAP event list: the host picks the note port itself, so
// addressing port 1 (or a wildcard choke) needs the plugin driven directly.
struct ClapEventList
{
    ClapEventList()
    {
        view.ctx = this;
        view.size = [] (const clap_input_events_t* list) -> uint32_t
        { return (uint32_t) static_cast<const ClapEventList*> (list->ctx)->events.size(); };
        view.get = [] (const clap_input_events_t* list, uint32_t index) -> const clap_event_header_t*
        {
            const auto& self = *static_cast<const ClapEventList*> (list->ctx);
            return index < self.events.size() ? &self.events[index].header : nullptr;
        };
    }

    void addNote (uint16_t type, int16_t port, int16_t channel, int16_t key)
    {
        AnyClapEvent event {};
        event.note.header = { (uint32_t) sizeof (clap_event_note_t), 0,
                              CLAP_CORE_EVENT_SPACE_ID, type, 0 };
        event.note.note_id = -1;
        event.note.port_index = port;
        event.note.channel = channel;
        event.note.key = key;
        event.note.velocity = type == CLAP_EVENT_NOTE_ON ? 0.8 : 0.0;
        events.push_back (event);
    }

    void addMidi (uint16_t port, std::uint8_t status, std::uint8_t d1, std::uint8_t d2)
    {
        AnyClapEvent event {};
        event.midi.header = { (uint32_t) sizeof (clap_event_midi_t), 0,
                              CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0 };
        event.midi.port_index = port;
        event.midi.data[0] = status;
        event.midi.data[1] = d1;
        event.midi.data[2] = d2;
        events.push_back (event);
    }

    std::vector<AnyClapEvent> events;
    clap_input_events_t view {};
};

struct ClapProbe
{
    duskstudio::clap::NativeClapSlot slot;
    std::array<float, kBlock> inL {}, inR {}, outL {}, outR {};

    bool load (const char* bundle, const char* pluginId = "")
    {
        std::string error;
        return slot.load (std::filesystem::u8path (bundle), 48000.0, kBlock, error, pluginId);
    }

    const clap_plugin_t* plugin()
    {
        auto* instance = slot.getInstance();
        return instance != nullptr ? instance->getPlugin() : nullptr;
    }

    // Drives the plugin directly so the event list addresses whichever note
    // port the case is about. Returns the block's DC level.
    float runRaw (ClapEventList& list)
    {
        outL.fill (0.0f);
        outR.fill (0.0f);
        float* channels[2] = { outL.data(), outR.data() };
        clap_audio_buffer_t out {};
        out.data32 = channels;
        out.channel_count = 2;

        clap_output_events_t sink {};
        sink.ctx = nullptr;
        sink.try_push = [] (const clap_output_events_t*, const clap_event_header_t*)
        { return true; };

        clap_process_t process {};
        process.steady_time = -1;
        process.frames_count = (uint32_t) kBlock;
        process.audio_outputs = &out;
        process.audio_outputs_count = 1;
        process.in_events = &list.view;
        process.out_events = &sink;

        const auto* p = plugin();
        REQUIRE (p != nullptr);
        REQUIRE (p->process (p, &process) != CLAP_PROCESS_ERROR);
        return outL[kBlock - 1];
    }

    // Drives the plugin the way the mixer does, so the host's own MIDI
    // translation is part of the result.
    float runHosted (const dusk::MidiBuffer& midi)
    {
        inL.fill (0.0f);
        inR.fill (0.0f);
        outL.fill (0.0f);
        outR.fill (0.0f);
        slot.processStereo (inL.data(), inR.data(), outL.data(), outR.data(), kBlock, &midi);
        return outL[kBlock - 1];
    }

    double counter (const char* name)
    {
        for (int i = 0; i < slot.paramCount(); ++i)
        {
            const auto* info = slot.paramInfo (i);
            if (info == nullptr || info->name != name) continue;
            double value = 0.0;
            if (slot.getParamValue (info->id, value)) return value;
        }
        return -1.0;
    }
};
} // namespace

TEST_CASE ("panic-probe CLAP fixture loads as an instrument with read-only counters",
           "[clap][fixture][panic]")
{
    ClapProbe probe;
    const char* pluginId = "";
    int latency = 0;
    SECTION ("default zero-latency probe") {}
    SECTION ("immutable latency probe") { pluginId = "studio.dusk.test.panic-probe-latency-400"; latency = 400; }
    SECTION ("immutable MIDI-primary probe") { pluginId = "studio.dusk.test.panic-probe-midi-primary"; }
    REQUIRE (probe.load (DUSKSTUDIO_PANIC_PROBE_CLAP_FIXTURE_PATH, pluginId));
    REQUIRE (probe.slot.isLoadedInstrument());
    REQUIRE (probe.slot.getLatencySamples() == latency);
    REQUIRE (probe.slot.paramCount() == 17);

    for (const char* name : { "voicesHeld", "chokesSeen", "cc120Seen", "cc123Seen",
                              "noteOffsSeen", "noteOnsSeen", "lastNoteOnOffset", "lastNoteOffOffset",
                              "cc121Seen", "pitchCentersSeen", "pressureZerosSeen", "bentChannels", "pressedChannels",
                              "lastNoteOnKey", "lastNoteOnVelocity", "lastNoteOnChannel", "lastNoteOffKey" })
    {
        INFO ("counter: " << name);
        REQUIRE_THAT (probe.counter (name), WithinAbs (0.0, 1.0e-9));
    }

    for (int i = 0; i < probe.slot.paramCount(); ++i)
    {
        const auto* info = probe.slot.paramInfo (i);
        REQUIRE (info != nullptr);
        REQUIRE ((info->flags & CLAP_PARAM_IS_READONLY) != 0);
        REQUIRE ((info->flags & CLAP_PARAM_IS_STEPPED) != 0);
    }
}

TEST_CASE ("panic-probe CLAP fixture tracks voices on both note ports",
           "[clap][fixture][panic]")
{
    ClapProbe probe;
    REQUIRE (probe.load (DUSKSTUDIO_PANIC_PROBE_CLAP_FIXTURE_PATH));

    ClapEventList on;
    on.addNote (CLAP_EVENT_NOTE_ON, 0, 0, 60);
    on.events[0].note.header.time = 5;
    REQUIRE_THAT (probe.runRaw (on), WithinAbs (0.1, 1.0e-6));
    REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (1.0, 1.0e-9));

    ClapEventList onSecondPort;
    onSecondPort.addNote (CLAP_EVENT_NOTE_ON, 1, 0, 64);
    onSecondPort.events[0].note.header.time = 7;
    REQUIRE_THAT (probe.runRaw (onSecondPort), WithinAbs (0.2, 1.0e-6));
    REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (2.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("noteOnsSeen"), WithinAbs (2.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("lastNoteOnOffset"), WithinAbs (7.0, 1.0e-9));
    onSecondPort.events[0].note.header.time = 9;
    REQUIRE_THAT (probe.runRaw (onSecondPort), WithinAbs (0.2, 1.0e-6));
    REQUIRE_THAT (probe.counter ("noteOnsSeen"), WithinAbs (3.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("lastNoteOnOffset"), WithinAbs (9.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("lastNoteOnKey"), WithinAbs (64.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("lastNoteOnVelocity"), WithinAbs (102.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("lastNoteOnChannel"), WithinAbs (0.0, 1.0e-9));

    ClapEventList off;
    off.addNote (CLAP_EVENT_NOTE_OFF, 0, 0, 60);
    off.addNote (CLAP_EVENT_NOTE_OFF, 1, 0, 64);
    off.events[0].note.header.time = 10;
    off.events[1].note.header.time = 12;
    REQUIRE_THAT (probe.runRaw (off), WithinAbs (0.0, 1.0e-6));
    REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (0.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("noteOffsSeen"), WithinAbs (2.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("lastNoteOffOffset"), WithinAbs (12.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("lastNoteOffKey"), WithinAbs (64.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("chokesSeen"), WithinAbs (0.0, 1.0e-9));
}

TEST_CASE ("panic-probe CLAP fixture chokes voices and survives reset",
           "[clap][fixture][panic]")
{
    ClapProbe probe;
    REQUIRE (probe.load (DUSKSTUDIO_PANIC_PROBE_CLAP_FIXTURE_PATH));

    ClapEventList notes;
    notes.addNote (CLAP_EVENT_NOTE_ON, 0, 0, 60);
    notes.addNote (CLAP_EVENT_NOTE_ON, 0, 1, 64);
    REQUIRE_THAT (probe.runRaw (notes), WithinAbs (0.2, 1.0e-6));

    SECTION ("a targeted choke releases only the named voice")
    {
        ClapEventList choke;
        choke.addNote (CLAP_EVENT_NOTE_CHOKE, 0, 0, 60);
        REQUIRE_THAT (probe.runRaw (choke), WithinAbs (0.1, 1.0e-6));
        REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (1.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("chokesSeen"), WithinAbs (1.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("noteOffsSeen"), WithinAbs (0.0, 1.0e-9));
    }

    SECTION ("a wildcard choke releases every voice")
    {
        ClapEventList choke;
        choke.addNote (CLAP_EVENT_NOTE_CHOKE, 0, -1, -1);
        REQUIRE_THAT (probe.runRaw (choke), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (0.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("chokesSeen"), WithinAbs (1.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("noteOffsSeen"), WithinAbs (0.0, 1.0e-9));
    }

    SECTION ("reset drops the voices and keeps the counters")
    {
        ClapEventList choke;
        choke.addNote (CLAP_EVENT_NOTE_CHOKE, 0, -1, -1);
        probe.runRaw (choke);

        ClapEventList revoice;
        revoice.addNote (CLAP_EVENT_NOTE_ON, 0, 0, 72);
        REQUIRE_THAT (probe.runRaw (revoice), WithinAbs (0.1, 1.0e-6));

        const auto* plugin = probe.plugin();
        REQUIRE (plugin != nullptr);
        plugin->reset (plugin);

        ClapEventList idle;
        REQUIRE_THAT (probe.runRaw (idle), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (0.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("chokesSeen"), WithinAbs (1.0, 1.0e-9));
    }
}

TEST_CASE ("panic-probe CLAP fixture counts raw MIDI on its MIDI-dialect port",
           "[clap][fixture][panic]")
{
    ClapProbe probe;
    REQUIRE (probe.load (DUSKSTUDIO_PANIC_PROBE_CLAP_FIXTURE_PATH));

    ClapEventList notes;
    notes.addMidi (1, 0x90, 60, 100);
    notes.addMidi (1, 0x90, 64, 90);
    notes.events[1].midi.header.time = 9;
    REQUIRE_THAT (probe.runRaw (notes), WithinAbs (0.2, 1.0e-6));
    REQUIRE_THAT (probe.counter ("noteOnsSeen"), WithinAbs (2.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("lastNoteOnOffset"), WithinAbs (9.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("lastNoteOnKey"), WithinAbs (64.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("lastNoteOnVelocity"), WithinAbs (90.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("lastNoteOnChannel"), WithinAbs (0.0, 1.0e-9));

    SECTION ("CC 120 silences every voice")
    {
        ClapEventList allSoundOff;
        allSoundOff.addMidi (1, 0xB0, 120, 0);
        REQUIRE_THAT (probe.runRaw (allSoundOff), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.counter ("cc120Seen"), WithinAbs (1.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("cc123Seen"), WithinAbs (0.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (0.0, 1.0e-9));
    }

    SECTION ("CC 123 silences every voice")
    {
        ClapEventList allNotesOff;
        allNotesOff.addMidi (1, 0xB0, 123, 0);
        REQUIRE_THAT (probe.runRaw (allNotesOff), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.counter ("cc123Seen"), WithinAbs (1.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("cc120Seen"), WithinAbs (0.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (0.0, 1.0e-9));
    }

    SECTION ("a raw note-off behaves like the CLAP note event")
    {
        ClapEventList off;
        off.addMidi (1, 0x80, 60, 0);
        off.addMidi (1, 0x90, 64, 0);
        off.events[1].midi.header.time = 15;
        REQUIRE_THAT (probe.runRaw (off), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.counter ("noteOffsSeen"), WithinAbs (2.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("lastNoteOffOffset"), WithinAbs (15.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (0.0, 1.0e-9));
    }

    SECTION ("expression values and neutral messages are observed on every channel")
    {
        ClapEventList expression;
        for (int channel = 0; channel < 16; ++channel)
        {
            expression.addMidi (1, (std::uint8_t) (0xE0 | channel), 127, 127);
            expression.addMidi (1, (std::uint8_t) (0xD0 | channel), 90, 0);
        }
        probe.runRaw (expression);
        REQUIRE_THAT (probe.counter ("bentChannels"), WithinAbs (65535.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("pressedChannels"), WithinAbs (65535.0, 1.0e-9));

        ClapEventList reset;
        for (int channel = 0; channel < 16; ++channel)
        {
            reset.addMidi (1, (std::uint8_t) (0xB0 | channel), 121, 0);
            reset.addMidi (1, (std::uint8_t) (0xE0 | channel), 0, 64);
            reset.addMidi (1, (std::uint8_t) (0xD0 | channel), 0, 0);
        }
        probe.runRaw (reset);
        REQUIRE_THAT (probe.counter ("cc121Seen"), WithinAbs (16.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("pitchCentersSeen"), WithinAbs (16.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("pressureZerosSeen"), WithinAbs (16.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("bentChannels"), WithinAbs (0.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("pressedChannels"), WithinAbs (0.0, 1.0e-9));
    }
}

TEST_CASE ("the host turns a hosted panic into a choke on every CLAP note port",
           "[clap][fixture][panic]")
{
    ClapProbe probe;
    bool midiPrimary = false;
    SECTION ("CLAP-only primary") {}
    SECTION ("MIDI and CLAP primary") { midiPrimary = true; }
    REQUIRE (probe.load (DUSKSTUDIO_PANIC_PROBE_CLAP_FIXTURE_PATH,
                        midiPrimary ? "studio.dusk.test.panic-probe-midi-primary" : ""));

    dusk::MidiBuffer notes;
    addMidi (notes, 0x90, 60, 100);
    if (midiPrimary)
    {
        addMidi (notes, 0xe0, 0, 65);
        const std::array<std::uint8_t, 2> pressure { 0xd0, 80 };
        notes.addEvent (pressure.data(), (int) pressure.size(), 0);
    }
    REQUIRE_THAT (probe.runHosted (notes), WithinAbs (0.1, 1.0e-6));
    REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (1.0, 1.0e-9));

    dusk::MidiBuffer panic;
    addMidi (panic, 0xB0, 120, 0);
    if (midiPrimary)
    {
        REQUIRE_THAT (probe.counter ("bentChannels"), WithinAbs (1.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("pressedChannels"), WithinAbs (1.0, 1.0e-9));
        addMidi (panic, 0xb0, 121, 0);
        addMidi (panic, 0xe0, 0, 64);
        const std::array<std::uint8_t, 2> pressure { 0xd0, 0 };
        panic.addEvent (pressure.data(), (int) pressure.size(), 0);
    }
    REQUIRE_THAT (probe.runHosted (panic), WithinAbs (0.0, 1.0e-6));
    REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (0.0, 1.0e-9));
    // One choke per CLAP note port, which is what makes a CLAP-only port
    // reachable by a panic at all.
    REQUIRE_THAT (probe.counter ("chokesSeen"), WithinAbs (2.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("noteOffsSeen"), WithinAbs (0.0, 1.0e-9));
    if (midiPrimary)
    {
        REQUIRE_THAT (probe.counter ("cc121Seen"), WithinAbs (1.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("pitchCentersSeen"), WithinAbs (1.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("pressureZerosSeen"), WithinAbs (1.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("bentChannels"), WithinAbs (0.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("pressedChannels"), WithinAbs (0.0, 1.0e-9));
    }
}

TEST_CASE ("a hosted CLAP block bigger than the host's event list still ends its notes",
           "[clap][fixture][panic][midi]")
{
    ClapProbe probe;
    REQUIRE (probe.load (DUSKSTUDIO_PANIC_PROBE_CLAP_FIXTURE_PATH));
    constexpr int kFlood = 12000;

    SECTION ("a flood of other events between a note's start and its end")
    {
        // The probe's primary note port takes CLAP notes only, so the flood is
        // note-ons, repeated on one other key: each still takes an event.
        dusk::MidiBuffer block;
        addMidiAt (block, 0x90, 60, 100, 0);
        for (int i = 0; i < kFlood; ++i)
            addMidiAt (block, 0x90, 61, 100, 1 + i * (kBlock - 2) / kFlood);
        addMidiAt (block, 0x80, 60, 0, kBlock - 1);
        probe.runHosted (block);
        REQUIRE_THAT (probe.counter ("noteOffsSeen"), WithinAbs (1.0, 1.0e-9));
        REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (1.0, 1.0e-9));   // 61 alone
    }

    SECTION ("more note-offs than the host can carry")
    {
        dusk::MidiBuffer start;
        addMidiAt (start, 0x90, 60, 100, 0);
        probe.runHosted (start);
        REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (1.0, 1.0e-9));

        // Keys other than the held one, then its own note-off last.
        dusk::MidiBuffer block;
        for (int i = 0; i < kFlood; ++i)
            addMidiAt (block, 0x80, (std::uint8_t) (61 + i % 60), 0, i * (kBlock - 1) / kFlood);
        addMidiAt (block, 0x80, 60, 0, kBlock - 1);
        probe.runHosted (block);
        REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (0.0, 1.0e-9));
    }
}

TEST_CASE ("a bypassed native insert that swallowed a note-off is reset when it comes back",
           "[clap][fixture][panic][midi]")
{
    ClapProbe probe;
    REQUIRE (probe.load (DUSKSTUDIO_PANIC_PROBE_CLAP_FIXTURE_PATH));

    dusk::MidiBuffer on;
    addMidiAt (on, 0x90, 60, 100, 0);
    probe.runHosted (on);
    REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (1.0, 1.0e-9));

    probe.slot.setBypassed (true);
    dusk::MidiBuffer off;
    addMidiAt (off, 0x80, 60, 0, 0);
    probe.runHosted (off);
    probe.slot.setBypassed (false);

    const dusk::MidiBuffer none;
    probe.runHosted (none);
    REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (0.0, 1.0e-9));
    REQUIRE (probe.counter ("chokesSeen") >= 2.0);

    // Bypassed with nothing to swallow, it owes nothing.
    probe.runHosted (on);
    probe.slot.setBypassed (true);
    probe.runHosted (none);
    probe.slot.setBypassed (false);
    const double chokes = probe.counter ("chokesSeen");
    probe.runHosted (none);
    REQUIRE_THAT (probe.counter ("voicesHeld"), WithinAbs (1.0, 1.0e-9));
    REQUIRE_THAT (probe.counter ("chokesSeen"), WithinAbs (chokes, 1.0e-9));
}

TEST_CASE ("no-window CLAP fixture passes audio and advertises a GUI it never fills",
           "[clap][fixture][editor]")
{
   #if defined(_WIN32)
    const char* platformApi = CLAP_WINDOW_API_WIN32;
   #elif defined(__APPLE__)
    const char* platformApi = CLAP_WINDOW_API_COCOA;
   #else
    const char* platformApi = CLAP_WINDOW_API_X11;
   #endif

    ClapProbe probe;
    REQUIRE (probe.load (DUSKSTUDIO_NO_WINDOW_CLAP_FIXTURE_PATH));
    REQUIRE (probe.slot.isLoaded());
    REQUIRE_FALSE (probe.slot.isLoadedInstrument());

    probe.inL.fill (0.25f);
    probe.inR.fill (-0.25f);
    probe.outL.fill (0.0f);
    probe.outR.fill (0.0f);
    probe.slot.processStereo (probe.inL.data(), probe.inR.data(),
                              probe.outL.data(), probe.outR.data(), kBlock);
    REQUIRE_THAT (probe.outL[kBlock - 1], WithinAbs (0.25, 1.0e-6));
    REQUIRE_THAT (probe.outR[kBlock - 1], WithinAbs (-0.25, 1.0e-6));

    const auto* plugin = probe.plugin();
    REQUIRE (plugin != nullptr);
    const auto* gui = static_cast<const clap_plugin_gui_t*> (
        plugin->get_extension (plugin, CLAP_EXT_GUI));
    REQUIRE (gui != nullptr);
    REQUIRE (gui->is_api_supported (plugin, platformApi, false));
    REQUIRE_FALSE (gui->is_api_supported (plugin, platformApi, true));
    REQUIRE (gui->create (plugin, platformApi, false));

    uint32_t width = 0, height = 0;
    REQUIRE (gui->get_size (plugin, &width, &height));
    REQUIRE (width > 0);
    REQUIRE (height > 0);
    REQUIRE (gui->set_size (plugin, width, height));

    clap_window_t window {};
    window.api = platformApi;
    REQUIRE (gui->set_parent (plugin, &window));
    REQUIRE (gui->show (plugin));
    gui->destroy (plugin);
}
#endif // DUSKSTUDIO_HAS_NATIVE_CLAP

#if DUSKSTUDIO_HAS_NATIVE_VST3
namespace
{
struct Vst3Probe
{
    duskstudio::vst3::Vst3Bundle bundle;
    duskstudio::vst3::NativeVst3Slot slot;
    std::array<float, 128> inL {}, inR {}, outL {}, outR {};
    std::string heldNotesParam;
    uint32_t heldNotesId = 0;
    int blockFrames = kBlock;

    bool load (const char* name = "Dusk Panic Probe Fixture", int frames = kBlock)
    {
        if (frames <= 0 || frames > (int) outL.size()) return false;
        blockFrames = frames;
        const std::filesystem::path module =
            std::filesystem::u8path (DUSKSTUDIO_PANIC_PROBE_VST3_FIXTURE_PATH);
        std::string error;
        if (! bundle.load (module.string(), error)) return false;

        std::string classId;
        for (const auto& plugin : bundle.plugins())
            if (plugin.isInstrument && plugin.name == name) { classId = plugin.id; break; }
        if (classId.empty()) return false;
        if (! slot.load (module, 48000.0, blockFrames, error, classId)) return false;

        for (int i = 0; i < slot.paramCount(); ++i)
            if (const auto* info = slot.paramInfo (i); info != nullptr && info->isReadOnly)
            {
                heldNotesParam = info->name;
                heldNotesId = info->id;
                return true;
            }
        return false;
    }

    float run (const dusk::MidiBuffer* midi)
    {
        inL.fill (0.0f);
        inR.fill (0.0f);
        outL.fill (0.0f);
        outR.fill (0.0f);
        slot.processStereo (inL.data(), inR.data(), outL.data(), outR.data(), blockFrames, midi);
        return outL[(std::size_t) blockFrames - 1];
    }

    double heldNotes()
    {
        double value = -1.0;
        slot.getParamValue (heldNotesId, value);
        return value;
    }

    double counter (const char* name)
    {
        for (int i = 0; i < slot.paramCount(); ++i)
            if (const auto* info = slot.paramInfo (i); info != nullptr && info->name == name)
            {
                double value = -1.0;
                if (slot.getParamValue (info->id, value)) return value * 65535.0;
            }
        return -1.0;
    }

    double noteOffsSeen() { return counter ("Note Offs Seen"); }

    double normalized (std::uint32_t id)
    {
        double value = -1.0;
        slot.getParamValue (id, value);
        return value;
    }
};
} // namespace

TEST_CASE ("panic-probe VST3 fixture reports held notes through its read-only parameter",
           "[vst3][fixture][panic]")
{
    Vst3Probe probe;
    REQUIRE (probe.load());
    REQUIRE (probe.slot.isLoadedInstrument());
    REQUIRE (probe.heldNotesParam == "Held Notes");
    REQUIRE (probe.slot.getInstance()->midiCcMappingCount() == 0);

    dusk::MidiBuffer notes;
    addMidi (notes, 0x90, 60, 100);
    addMidi (notes, 0x90, 64, 100);
    REQUIRE_THAT (probe.run (&notes), WithinAbs (0.2, 1.0e-6));
    REQUIRE_THAT (probe.heldNotes(), WithinAbs (2.0 / 16.0, 1.0e-6));

    dusk::MidiBuffer off;
    addMidi (off, 0x80, 60, 0);
    REQUIRE_THAT (probe.run (&off), WithinAbs (0.1, 1.0e-6));
    REQUIRE_THAT (probe.heldNotes(), WithinAbs (1.0 / 16.0, 1.0e-6));
}

TEST_CASE ("the host's note-off fallback silences a VST3 synth with no CC mapping",
           "[vst3][fixture][panic]")
{
    Vst3Probe probe;
    REQUIRE (probe.load());

    dusk::MidiBuffer notes;
    addMidi (notes, 0x90, 60, 100);
    REQUIRE_THAT (probe.run (&notes), WithinAbs (0.1, 1.0e-6));

    dusk::MidiBuffer panic;
    addMidi (panic, 0xB0, 123, 0);
    REQUIRE_THAT (probe.run (&panic), WithinAbs (0.0, 1.0e-6));
    REQUIRE_THAT (probe.heldNotes(), WithinAbs (0.0, 1.0e-6));
}

TEST_CASE ("a panic ends every held note on a VST3 synth that maps all notes off to a parameter",
           "[vst3][fixture][panic][midi][regression]")
{
    namespace EveryCc = duskstudio::test::everyccvst3;
    Vst3Probe probe;
    REQUIRE (probe.load (EveryCc::kName));
    REQUIRE (probe.slot.getInstance()->midiCcMappingCount() == 16 * Steinberg::Vst::kCountCtrlNumber);

    // B4 over an E minor chord on channel 1, and a key held on channel 2.
    dusk::MidiBuffer notes;
    for (const std::uint8_t key : { 52, 55, 59, 71 })
        addMidi (notes, 0x90, key, 90);
    addMidi (notes, 0x91, 64, 90);
    REQUIRE_THAT (probe.run (&notes), WithinAbs (0.5, 1.0e-6));

    SECTION ("Stop's reset")
    {
        dusk::MidiBuffer stop;
        REQUIRE (duskstudio::midi::emitTransportStopReset (stop, 0));
        REQUIRE_THAT (probe.run (&stop), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.heldNotes(), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.noteOffsSeen(), WithinAbs (5.0, 1.0e-6));
        // CC 120 and 123 on every channel still reach a synth that acts on them.
        REQUIRE_THAT (probe.counter ("Panic Points Seen"), WithinAbs (32.0, 1.0e-6));

        // A second Stop has nothing left to end.
        probe.run (&stop);
        REQUIRE_THAT (probe.noteOffsSeen(), WithinAbs (5.0, 1.0e-6));
    }

    SECTION ("Stop after reactivation keeps the held-note ledger")
    {
        std::string error;
        REQUIRE (probe.slot.reactivate (44100.0, kBlock, error));
        dusk::MidiBuffer stop;
        REQUIRE (duskstudio::midi::emitTransportStopReset (stop, 0));
        REQUIRE_THAT (probe.run (&stop), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.heldNotes(), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.noteOffsSeen(), WithinAbs (5.0, 1.0e-6));
    }

    SECTION ("a hanging reset and the chase behind it")
    {
        dusk::MidiBuffer seam;
        REQUIRE (duskstudio::midi::emitHangingReset (seam, 0));
        addMidi (seam, 0x90, 52, 90);
        REQUIRE_THAT (probe.run (&seam), WithinAbs (0.1, 1.0e-6));
        REQUIRE_THAT (probe.noteOffsSeen(), WithinAbs (5.0, 1.0e-6));
        REQUIRE_THAT (probe.counter ("Panic Points Seen"), WithinAbs (32.0, 1.0e-6));
        REQUIRE_THAT (probe.counter ("Retriggers"), WithinAbs (0.0, 1.0e-6));
    }
}

// A region plays the first two back, and a keyboard can send all three.
TEST_CASE ("a hosted VST3 synth gets key pressure, program changes and SysEx",
           "[vst3][fixture][midi][regression]")
{
    Vst3Probe probe;
    REQUIRE (probe.load());
    dusk::MidiBuffer block;
    addMidi (block, 0x9A, 60, 100);
    addMidi (block, 0xAA, 60, 77);
    const std::array<std::uint8_t, 2> program { 0xCF, 12 };
    REQUIRE (block.addEvent (program.data(), (int) program.size(), 3));
    const std::array<std::uint8_t, 6> sysEx { 0xF0, 0x7D, 1, 2, 3, 0xF7 };
    REQUIRE (block.addEvent (sysEx.data(), (int) sysEx.size(), 5));

    REQUIRE_THAT (probe.run (&block), WithinAbs (0.1, 1.0e-6));
    CHECK_THAT (probe.counter ("Pressed Key"), WithinAbs (10 * 128 + 60, 1.0e-6));
    CHECK_THAT (probe.counter ("Key Pressure"), WithinAbs (77, 1.0e-6));
    CHECK_THAT (probe.counter ("Program"), WithinAbs (15 * 128 + 12, 1.0e-6));
    CHECK_THAT (probe.counter ("SysEx Bytes"), WithinAbs ((double) sysEx.size(), 1.0e-6));
}

TEST_CASE ("a hosted VST3 block bigger than the host's event list still ends its notes",
           "[vst3][fixture][panic][midi]")
{
    Vst3Probe probe;
    REQUIRE (probe.load());
    // Past the host's 1024-event list either way.
    constexpr int kFlood = 2000;

    SECTION ("a panic backlog drains without MIDI input and excludes new onsets during recovery")
    {
        dusk::MidiBuffer repeated;
        for (int i = 0; i < 1024; ++i) addMidi (repeated, 0x90, 60, 100);
        probe.run (&repeated);
        probe.run (&repeated);
        dusk::MidiBuffer later;
        addMidi (later, 0x90, 61, 100);
        probe.run (&later);
        REQUIRE_THAT (probe.heldNotes(), WithinAbs (2.0 / 16.0, 1.0e-6));

        dusk::MidiBuffer stop;
        REQUIRE (duskstudio::midi::emitTransportStopReset (stop, 0));
        probe.run (&stop);
        REQUIRE_THAT (probe.heldNotes(), WithinAbs (1.0 / 16.0, 1.0e-6));
        REQUIRE_THAT (probe.noteOffsSeen(), WithinAbs (1024.0, 1.0e-6));
        SECTION ("continuous processing") {}
        SECTION ("reactivation preserves pending releases")
        {
            std::string error;
            REQUIRE (probe.slot.reactivate (44100.0, kBlock, error));
        }
        probe.run (nullptr);
        REQUIRE_THAT (probe.heldNotes(), WithinAbs (1.0 / 16.0, 1.0e-6));
        REQUIRE_THAT (probe.noteOffsSeen(), WithinAbs (2048.0, 1.0e-6));

        dusk::MidiBuffer incoming;
        addMidi (incoming, 0x90, 62, 100);
        probe.run (&incoming);
        REQUIRE_THAT (probe.heldNotes(), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.noteOffsSeen(), WithinAbs (2049.0, 1.0e-6));
        probe.run (&incoming);
        REQUIRE_THAT (probe.heldNotes(), WithinAbs (1.0 / 16.0, 1.0e-6));
        return;
    }

    SECTION ("a flood of other notes between a note's start and its end")
    {
        dusk::MidiBuffer block;
        addMidiAt (block, 0x90, 60, 100, 0);
        for (int i = 0; i < kFlood; ++i)
            addMidiAt (block, 0x90, 61, 100, 1 + i * (kBlock - 2) / kFlood);
        addMidiAt (block, 0x80, 60, 0, kBlock - 1);
        probe.run (&block);
        REQUIRE_THAT (probe.heldNotes(), WithinAbs (1.0 / 16.0, 1.0e-6));   // 61 alone
    }

    SECTION ("a flood of key pressure between a note's start and its end")
    {
        dusk::MidiBuffer block;
        addMidiAt (block, 0x90, 60, 100, 0);
        for (int i = 0; i < kFlood; ++i)
            addMidiAt (block, 0xA0, 60, (std::uint8_t) (i % 128), 1 + i * (kBlock - 2) / kFlood);
        addMidiAt (block, 0x80, 60, 0, kBlock - 1);
        probe.run (&block);
        REQUIRE_THAT (probe.heldNotes(), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.noteOffsSeen(), WithinAbs (1.0, 1.0e-6));
    }

    SECTION ("more note-offs than the host can carry")
    {
        bool stopPacket = false;
        SECTION ("hanging-note fallback") {}
        SECTION ("Stop expression fallback") { stopPacket = true; }
        dusk::MidiBuffer start;
        addMidiAt (start, 0x90, 60, 100, 0);
        probe.run (&start);
        REQUIRE_THAT (probe.heldNotes(), WithinAbs (1.0 / 16.0, 1.0e-6));

        // Keys other than the held one, then its own note-off last.
        dusk::MidiBuffer block;
        if (stopPacket) REQUIRE (duskstudio::midi::emitTransportStopReset (block, 0));
        for (int i = 0; i < kFlood; ++i)
            addMidiAt (block, 0x80, (std::uint8_t) (61 + i % 60), 0, i * (kBlock - 1) / kFlood);
        addMidiAt (block, 0x80, 60, 0, kBlock - 1);
        probe.run (&block);
        REQUIRE_THAT (probe.heldNotes(), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (probe.noteOffsSeen(), WithinAbs (1.0, 1.0e-6));
    }
}

TEST_CASE ("a hosted VST3 block that resets and then plays a dense run keeps its notes",
           "[vst3][fixture][panic][midi][regression]")
{
    Vst3Probe probe;
    REQUIRE (probe.load());

    dusk::MidiBuffer before;
    addMidi (before, 0x90, 50, 100);
    addMidi (before, 0x90, 52, 100);
    probe.run (&before);
    REQUIRE_THAT (probe.heldNotes(), WithinAbs (2.0 / 16.0, 1.0e-6));

    // A seam: the engine's hanging reset, all notes off and all sound off on
    // every channel, then more short notes on one channel than half the
    // host's 1024-event list, and a note held on past the block. The whole
    // block fits the list.
    constexpr int kShortNotes = 400;
    dusk::MidiBuffer block;
    REQUIRE (duskstudio::midi::emitHangingReset (block, 0));
    for (int i = 0; i < kShortNotes; ++i)
    {
        const int at = 1 + i * (kBlock - 3) / kShortNotes;
        addMidiAt (block, 0x90, 61, 100, at);
        addMidiAt (block, 0x80, 61, 0, at);
    }
    addMidiAt (block, 0x90, 60, 100, kBlock - 1);
    probe.run (&block);
    REQUIRE_THAT (probe.heldNotes(), WithinAbs (1.0 / 16.0, 1.0e-6));

    // The one held is 60: the reset ended 50 and 52.
    dusk::MidiBuffer off;
    addMidi (off, 0x80, 60, 0);
    probe.run (&off);
    REQUIRE_THAT (probe.heldNotes(), WithinAbs (0.0, 1.0e-6));
}

TEST_CASE ("mapped VST3 parameters allocate no storage on their first populated block",
           "[vst3][fixture][midi][allocation]")
{
    namespace Probe = duskstudio::test::mappedvst3;
    Vst3Probe probe;
    REQUIRE (probe.load (Probe::kName, 128));
    REQUIRE (probe.slot.getInstance()->midiCcMappingCount() == 112);
    probe.slot.setParamValue (Probe::parameterId (15, Probe::Sustain), 0.75);

    dusk::MidiBuffer block;
    for (int channel = 0; channel < Probe::kChannels; ++channel)
        for (int point = 7; point >= 0; --point)
        {
            const int at = point * 7;
            addMidiAt (block, (std::uint8_t) (0xB0 | channel), 1, (std::uint8_t) (10 + point), at);
            const int bend = 1000 + point * 100;
            addMidiAt (block, (std::uint8_t) (0xE0 | channel), (std::uint8_t) (bend & 127),
                       (std::uint8_t) (bend >> 7), at);
            const std::array<std::uint8_t, 2> pressure { (std::uint8_t) (0xD0 | channel), (std::uint8_t) (20 + point) };
            REQUIRE (block.addEvent (pressure.data(), 2, at));
        }
    addMidiAt (block, 0xB0, 1, 99, 49);

    for (int pass = 0; pass < 2; ++pass)
    {
        std::size_t allocations = 0;
        {
            duskstudio::test::AllocationObserver observer;
            probe.run (&block);
            allocations = observer.count();
        }
        REQUIRE (allocations == 0);
        REQUIRE_THAT (probe.normalized (Probe::PointsSeen) * Probe::kCounterScale,
                      WithinAbs (pass == 0 ? 385.0 : 384.0, 1.0e-6));
        REQUIRE_THAT (probe.normalized (Probe::QueueErrors), WithinAbs (0.0, 1.0e-9));
        for (const auto id : { Probe::ModulationPoints, Probe::PitchPoints, Probe::PressurePoints })
            REQUIRE_THAT (probe.normalized (id) * Probe::kCounterScale, WithinAbs (8.0, 1.0e-6));
        for (const auto id : { Probe::ModulationOffset, Probe::PitchOffset, Probe::PressureOffset })
            REQUIRE_THAT (probe.normalized (id) * Probe::kCounterScale, WithinAbs (49.0, 1.0e-6));
        for (int channel = 0; channel < Probe::kChannels; ++channel)
        {
            REQUIRE_THAT (probe.normalized (Probe::parameterId (channel, Probe::Modulation)),
                          WithinAbs ((channel == 0 ? 99.0 : 17.0) / 127.0, 1.0e-9));
            REQUIRE_THAT (probe.normalized (Probe::parameterId (channel, Probe::PitchBend)), WithinAbs (1700.0 / 16383.0, 1.0e-9));
            REQUIRE_THAT (probe.normalized (Probe::parameterId (channel, Probe::Pressure)), WithinAbs (27.0 / 127.0, 1.0e-9));
        }
        REQUIRE_THAT (probe.normalized (Probe::parameterId (15, Probe::Sustain)), WithinAbs (0.75, 1.0e-9));
    }
    probe.run (nullptr);
    REQUIRE_THAT (probe.normalized (Probe::PointsSeen), WithinAbs (0.0, 1.0e-9));
}

TEST_CASE ("a refused mapped VST3 panic releases notes immediately and retries expression",
           "[vst3][fixture][panic][midi][allocation]")
{
    namespace Probe = duskstudio::test::mappedvst3;
    Vst3Probe probe;
    REQUIRE (probe.load (Probe::kName, 128));
    dusk::MidiBuffer start;
    addMidi (start, 0x90, 60, 100);
    REQUIRE_THAT (probe.run (&start), WithinAbs (0.1, 1.0e-6));

    dusk::MidiBuffer block;
    addMidi (block, 0xB0, 123, 0);
    std::size_t points = 1;
    const auto capacity = duskstudio::vst3::detail::kParameterPointCapacity;
    for (int at = 0; at < 127 && points < capacity; ++at)
        for (int channel = 0; channel < Probe::kChannels && points < capacity; ++channel)
            for (std::size_t ctrl = Probe::Sustain; ctrl < Probe::kControllers.size() && points < capacity; ++ctrl)
            {
                if (at == 0 && channel == 0 && ctrl == Probe::AllNotesOff) continue;
                const auto status = (std::uint8_t) ((ctrl == Probe::PitchBend ? 0xE0 : ctrl == Probe::Pressure ? 0xD0 : 0xB0) | channel);
                const std::array<std::uint8_t, 3> bytes {
                    status, (std::uint8_t) (ctrl == Probe::PitchBend || ctrl == Probe::Pressure ? 0 : Probe::kControllers[ctrl]),
                    (std::uint8_t) (ctrl == Probe::PitchBend ? 64 : 0)
                };
                REQUIRE (block.addEvent (bytes.data(), ctrl == Probe::Pressure ? 2 : 3, at));
                ++points;
            }
    REQUIRE (points == capacity);
    addMidiAt (block, 0xB0, 120, 0, 127);
    addMidiAt (block, 0x90, 61, 100, 127);
    std::size_t allocations = 0;
    {
        duskstudio::test::AllocationObserver observer;
        probe.run (&block);
        allocations = observer.count();
    }
    REQUIRE (allocations == 0);
    REQUIRE_THAT (probe.noteOffsSeen(), WithinAbs (1.0, 1.0e-6));
    REQUIRE_THAT (probe.heldNotes(), WithinAbs (0.0, 1.0e-6));
    REQUIRE_THAT (probe.normalized (Probe::PointsSeen) * Probe::kCounterScale, WithinAbs ((double) capacity, 1.0e-6));
    REQUIRE_THAT (probe.normalized (Probe::QueueErrors), WithinAbs (0.0, 1.0e-9));

    bool retryWithOnset = false;
    SECTION ("deferred reset needs no MIDI input") {}
    SECTION ("new onsets wait until the deferred reset completes") { retryWithOnset = true; }
    {
        duskstudio::test::AllocationObserver observer;
        probe.run (retryWithOnset ? &start : nullptr);
        allocations = observer.count();
    }
    REQUIRE (allocations == 0);
    REQUIRE_THAT (probe.heldNotes(), WithinAbs (0.0, 1.0e-6));
    REQUIRE_THAT (probe.normalized (Probe::PointsSeen) * Probe::kCounterScale, WithinAbs (6.0, 1.0e-6));
    REQUIRE_THAT (probe.normalized (Probe::QueueErrors), WithinAbs (0.0, 1.0e-9));
    REQUIRE_THAT (probe.run (&start), WithinAbs (0.1, 1.0e-6));
    REQUIRE_THAT (probe.heldNotes(), WithinAbs (1.0 / 16.0, 1.0e-6));
}
#endif // DUSKSTUDIO_HAS_NATIVE_VST3
