// Native LV2 state revisions and Save-time capture of queued patch messages,
// driven through the state-probe fixture.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/hosting/InsertAdapter.h"
#include "engine/lv2/Lv2Bundle.h"
#include "engine/lv2/Lv2Instance.h"
#include "engine/lv2/NativeLv2Slot.h"
#include "fixtures/StateProbeLv2.h"

#include <lv2/atom/forge.h>
#include <lv2/core/lv2.h>
#include <lv2/patch/patch.h>
#include <lv2/urid/urid.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace
{
namespace Probe = duskstudio::test::stateprobelv2;
using Catch::Matchers::WithinAbs;

constexpr int kFrames = 32;

struct Lv2Probe
{
    Lv2Probe()
    {
        REQUIRE (bundle.load (DUSKSTUDIO_STATE_PROBE_LV2_FIXTURE_PATH, error));
        REQUIRE (instance.create (bundle, Probe::kPluginUri, error));
        REQUIRE (instance.activate (48000.0, kFrames, error));
        adapter.prepare (instance.portLayout(), kFrames);
        map = static_cast<LV2_URID_Map*> (
            static_cast<const LV2_Feature*> (instance.uridMapFeature())->data);
        for (int i = 0; i < instance.paramCount(); ++i)
            if (instance.paramInfo (i)->isPatchProperty) levelId = instance.paramInfo (i)->id;
        REQUIRE (levelId != 0);
    }

    void process() { adapter.process (instance, left.data(), right.data(), kFrames); }
    // Blocks that wait for the plug-in's worker, as those of a render do.
    void play (int blocks)
    {
        for (int block = 0; block < blocks; ++block)
            adapter.process (instance, left.data(), right.data(), kFrames, nullptr, nullptr, nullptr, nullptr, true);
        instance.drainPatchFeedback();
    }
    // Blocks of an insert that plays, which wait for nothing, until the plug-in has
    // taken so many presets, and then some.
    void playLive (int presets)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (10);
        double taken = 0.0;
        while (taken >= 0.0 && taken < presets && std::chrono::steady_clock::now() < deadline)
        {
            send (announce (Probe::ReportPresets));
            process();
            instance.drainPatchFeedback();
            taken = level();
            std::this_thread::sleep_for (std::chrono::microseconds (100));
        }
        REQUIRE_THAT (taken, WithinAbs (presets, 1e-7));
        for (int block = 0; block < 16; ++block) process();
        instance.drainPatchFeedback();
    }
    std::uint64_t revision() const { return instance.stateRevision(); }
    double level() const
    {
        double value = -1.0;
        REQUIRE (instance.getParamValue (levelId, value));
        return value;
    }
    double gain() const
    {
        double value = -1.0;
        REQUIRE (instance.getParamValue (Probe::kGainPort, value));
        return value;
    }
    // The gain the plug-in has, which a run may be yet to bring it.
    double pluginGain()
    {
        send (announce (Probe::ReportGain));
        play (1);
        return level();
    }
    LV2_URID urid (const char* uri) const { return map->map (map->handle, uri); }

    std::vector<std::uint8_t> object (LV2_URID type, const std::function<void (LV2_Atom_Forge&)>& body = {}) const
    {
        std::array<std::uint8_t, 256> buffer {};
        LV2_Atom_Forge forge;
        lv2_atom_forge_init (&forge, map);
        lv2_atom_forge_set_buffer (&forge, buffer.data(), buffer.size());
        LV2_Atom_Forge_Frame frame;
        lv2_atom_forge_object (&forge, &frame, 0, type);
        if (body) body (forge);
        lv2_atom_forge_pop (&forge, &frame);
        const auto* atom = reinterpret_cast<const LV2_Atom*> (buffer.data());
        return { buffer.begin(), buffer.begin() + (std::ptrdiff_t) (sizeof (LV2_Atom) + atom->size) };
    }
    std::vector<std::uint8_t> patchSet (float value) const
    {
        return object (urid (LV2_PATCH__Set), [&] (LV2_Atom_Forge& forge)
        {
            lv2_atom_forge_key (&forge, urid (LV2_PATCH__property));
            lv2_atom_forge_urid (&forge, urid (Probe::kLevelUri));
            lv2_atom_forge_key (&forge, urid (LV2_PATCH__value));
            lv2_atom_forge_float (&forge, value);
        });
    }
    std::vector<std::uint8_t> announce (Probe::Announcement what) const
    {
        return object (urid (Probe::kAnnounceUri), [&] (LV2_Atom_Forge& forge)
        {
            lv2_atom_forge_key (&forge, urid (Probe::kWhatUri));
            lv2_atom_forge_int (&forge, what);
        });
    }
    void sendPreset (char digit, std::size_t bytes = 2119, const char* key = "parameters")
    {
        std::vector<std::uint8_t> message (bytes, 'x');
        const LV2_Atom atom { (std::uint32_t) (bytes - sizeof (LV2_Atom)), urid (presetType) };
        std::memcpy (message.data(), &atom, sizeof (atom));
        std::memcpy (message.data() + sizeof (atom), key, std::strlen (key) + 1);
        message[bytes - 2] = (std::uint8_t) digit;
        message.back() = 0;
        send (message);
    }
    void send (const std::vector<std::uint8_t>& atom)
    {
        instance.forwardUiAtomEvent (atom.data(), (std::uint32_t) atom.size());
    }

    duskstudio::lv2::Lv2Bundle bundle;
    duskstudio::lv2::Lv2Instance instance;
    duskstudio::hosting::InsertAdapter adapter;
    std::string error;
    LV2_URID_Map* map = nullptr;
    const char* presetType = "urn:daf:KeyValueState";
    std::uint32_t levelId = 0;
    std::array<float, kFrames> left {}, right {};
};

// The level a saved blob carries, read back from a fresh plug-in.
double restoredLevel (const std::vector<std::uint8_t>& blob)
{
    Lv2Probe restored;
    REQUIRE (restored.instance.loadState (blob));
    restored.instance.requestPatchParameterValuesForUi();
    restored.process();
    restored.instance.drainPatchFeedback();
    return restored.level();
}
} // namespace

TEST_CASE ("Lv2Instance revisions follow persistent edits from the host, the UI and the plug-in",
           "[lv2][instance][state]")
{
    Lv2Probe probe;
    probe.process();
    probe.instance.drainPatchFeedback();

    SECTION ("input control writes count when they change the value")
    {
        const auto before = probe.revision();
        probe.instance.setControlPortValueFromUi (Probe::kMeterPort, 1.0f);
        probe.instance.setControlPortValueFromUi (Probe::kGainPort, Probe::kDefaultGain);
        probe.instance.setParamValue (Probe::kGainPort, Probe::kDefaultGain);
        CHECK (probe.revision() == before);
        probe.instance.setControlPortValueFromUi (Probe::kGainPort, 0.5f);
        const auto fromUi = probe.revision();
        CHECK (fromUi > before);
        probe.instance.setParamValue (Probe::kGainPort, 0.5);
        CHECK (probe.revision() == fromUi);
        probe.instance.setParamValue (Probe::kGainPort, 0.75);
        const auto fromHost = probe.revision();
        CHECK (fromHost > fromUi);
        probe.process();
        CHECK (probe.revision() == fromHost);
        CHECK_THAT (probe.gain(), WithinAbs (0.75, 1e-7));
    }

    SECTION ("patch writes count; requests, echoes and repeated values do not")
    {
        const auto before = probe.revision();
        probe.instance.setParamValue (probe.levelId, 0.0);
        CHECK (probe.revision() == before);
        probe.instance.setParamValue (probe.levelId, 0.3);
        const auto written = probe.revision();
        CHECK (written > before);
        probe.process();
        probe.instance.drainPatchFeedback();
        const auto applied = probe.revision();
        CHECK (applied >= written);
        probe.send (probe.object (probe.urid (LV2_PATCH__Get)));
        probe.send (probe.patchSet (0.3f));
        CHECK (probe.revision() == applied);
        probe.process();
        probe.instance.drainPatchFeedback();
        CHECK (probe.revision() == applied);
        probe.send (probe.patchSet (0.4f));
        const auto fromUi = probe.revision();
        CHECK (fromUi > applied);
        CHECK_THAT (probe.level(), WithinAbs (0.4, 1e-7));
    }

    SECTION ("the plug-in's own announcements count")
    {
        const auto before = probe.revision();
        probe.send (probe.announce (Probe::StateChanged));
        CHECK (probe.revision() == before);
        probe.process();
        const auto announced = probe.revision();
        CHECK (announced > before);
        probe.instance.drainPatchFeedback();
        probe.send (probe.announce (Probe::RepeatLevel));
        probe.process();
        probe.instance.drainPatchFeedback();
        CHECK (probe.revision() == announced);
        probe.send (probe.announce (Probe::ChangeLevel));
        probe.process();
        probe.instance.drainPatchFeedback();
        CHECK (probe.revision() > announced);
        CHECK_THAT (probe.level(), WithinAbs (Probe::kAnnouncedLevel, 1e-7));
        const auto changed = probe.revision();
        probe.send (probe.announce (Probe::MoveGain));
        CHECK (probe.revision() == changed);
        probe.process();
        CHECK (probe.revision() > changed);
        CHECK_THAT (probe.gain(), WithinAbs (Probe::kAnnouncedGain, 1e-7));
        probe.instance.setControlPortValueFromUi (Probe::kGainPort, 0.1f);
        probe.send (probe.announce (Probe::MoveGainTwice));
        probe.process();
        CHECK_THAT (probe.gain(), WithinAbs (Probe::kSecondGain, 1e-7));
    }

    SECTION ("capture and reactivation keep the revision; a restore counts once")
    {
        static constexpr float kSmallGain = 0.01f;
        probe.instance.setParamValue (probe.levelId, 0.6);
        probe.instance.setParamValue (Probe::kGainPort, kSmallGain);
        probe.process();
        probe.instance.drainPatchFeedback();
        std::vector<std::uint8_t> saved;
        const auto before = probe.revision();
        REQUIRE (probe.instance.saveState (saved));
        CHECK (probe.revision() == before);
        REQUIRE (probe.instance.reactivate (96000.0, kFrames, probe.error));
        probe.process();
        probe.instance.drainPatchFeedback();
        CHECK (probe.revision() == before);

        Lv2Probe restored;
        const auto fresh = restored.revision();
        CHECK_FALSE (restored.instance.loadState ({}));
        CHECK (restored.revision() == fresh);
        REQUIRE (restored.instance.loadState (saved));
        const auto loaded = restored.revision();
        CHECK (loaded > fresh);
        restored.process();
        restored.instance.drainPatchFeedback();
        CHECK (restored.revision() == loaded);
        CHECK_THAT (restored.level(), WithinAbs (0.6, 1e-7));
        // The plug-in answered the restore with the value as it rounds it.
        CHECK (restored.gain() > kSmallGain);
        restored.send (restored.announce (Probe::MoveGain));
        restored.process();
        CHECK (restored.revision() > loaded);
    }
}

TEST_CASE ("Lv2Instance flushes queued patch messages into the state Save captures",
           "[lv2][instance][state][regression]")
{
    Lv2Probe probe;
    probe.process();
    probe.instance.drainPatchFeedback();

    SECTION ("a host patch write")
    {
        probe.instance.setParamValue (probe.levelId, 0.7);
        const auto queued = probe.revision();
        REQUIRE (probe.instance.flushPendingWrites());
        const auto flushed = probe.revision();
        CHECK (flushed >= queued);
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK (probe.revision() == flushed);
        CHECK_THAT (restoredLevel (saved), WithinAbs (0.7, 1e-7));
        probe.process();
        probe.instance.drainPatchFeedback();
        CHECK (probe.revision() == flushed);
    }

    SECTION ("a patch message from the plug-in's editor")
    {
        probe.send (probe.patchSet (0.4f));
        REQUIRE (probe.instance.flushPendingWrites());
        std::vector<std::uint8_t> saved;
        REQUIRE (probe.instance.saveState (saved));
        CHECK_THAT (restoredLevel (saved), WithinAbs (0.4, 1e-7));
    }

    SECTION ("a change the plug-in announces during the flush is counted before the capture")
    {
        probe.send (probe.announce (Probe::ChangeLevel));
        const auto before = probe.revision();
        REQUIRE (probe.instance.flushPendingWrites());
        const auto flushed = probe.revision();
        CHECK (flushed > before);
        CHECK_THAT (probe.level(), WithinAbs (Probe::kAnnouncedLevel, 1e-7));
        probe.process();
        probe.instance.drainPatchFeedback();
        CHECK (probe.revision() == flushed);
    }

    SECTION ("nothing queued")
    {
        const auto before = probe.revision();
        REQUIRE (probe.instance.flushPendingWrites());
        CHECK (probe.revision() == before);
    }
}

// A bypassed or sleeping insert runs no blocks while its editor goes on sending,
// far more than the ring between the threads holds.
TEST_CASE ("LV2 edits that outrun the blocks reach the plug-in and the save",
           "[lv2][instance][state][regression]")
{
    const bool played = GENERATE (false, true);
    CAPTURE (played);
    Lv2Probe probe;
    probe.process();
    probe.instance.drainPatchFeedback();
    static constexpr int kMoves = 1000;
    for (int i = 0; i <= kMoves; ++i)
        probe.send (probe.patchSet (0.8f * (float) i / (float) kMoves));
    float expected = 0.8f;
    SECTION ("a long drag") {}
    SECTION ("another kind of message behind it")
    {
        probe.send (probe.announce (Probe::ChangeLevel));
        expected = Probe::kAnnouncedLevel;
    }
    SECTION ("a MIDI-bound control behind that")
    {
        probe.send (probe.announce (Probe::ChangeLevel));
        probe.instance.setParamValue (probe.levelId, 0.3);
        expected = 0.3f;
    }
    if (played)
    {
        // The engine's timer comes round between the blocks.
        for (int block = 0; block < 4; ++block)
        {
            probe.process();
            probe.instance.drainPatchFeedback();
        }
    }
    else
        REQUIRE (probe.instance.flushPendingWrites());
    CHECK_THAT (probe.level(), WithinAbs (expected, 1e-7));
    std::vector<std::uint8_t> saved;
    REQUIRE (probe.instance.saveState (saved));
    CHECK_THAT (restoredLevel (saved), WithinAbs (expected, 1e-7));
}

TEST_CASE ("LV2 editor presets reach the worker and survive an immediate save",
           "[lv2][instance][state][regression]")
{
    // DAF editors and the DPF ones it descends from send the same message under
    // their own names, or under one the plug-in has chosen.
    const auto [presetType, opening] = GENERATE (table<const char*, const char*> (
        { { "urn:daf:KeyValueState", "__daf_ui_data__" }, { "urn:distrho:KeyValueState", "__dpf_ui_data__" },
          { Probe::kOwnStateUri, "__daf_ui_data__" } }));
    CAPTURE (presetType);
    Lv2Probe probe;
    probe.presetType = presetType;
    probe.instance.setControlPortValueFromUi (Probe::kGainPort, 0.1f);
    probe.process();
    probe.instance.drainPatchFeedback();
    const auto before = probe.revision();
    probe.sendPreset ('0', 32, opening);
    CHECK (probe.revision() == before);
    probe.sendPreset ('7');
    CHECK (probe.revision() > before);
    float expected = 0.7f;
    bool restarted = false;
    SECTION ("save before the first audio block") {}
    SECTION ("save just after a live block") { probe.process(); }
    SECTION ("restart for rendering before any live block")
    {
        REQUIRE (probe.instance.reactivate (96000.0, kFrames, probe.error));
        restarted = true;
    }
    SECTION ("save with one the worker takes two steps for")
    {
        probe.sendPreset ('4', 32, "staged");
        expected = 0.4f;
    }
    SECTION ("a burst exceeds the control port and the worker ring")
    {
        probe.sendPreset ('3', 40000);
        probe.sendPreset ('8', 40000);
        expected = 0.8f;
    }
    SECTION ("play a burst across multiple blocks")
    {
        probe.sendPreset ('3', 40000);
        probe.sendPreset ('8', 40000);
        probe.process();
        probe.process();
        expected = 0.8f;
    }
    if (! restarted)
        REQUIRE (probe.instance.flushPendingWrites());
    std::vector<std::uint8_t> saved;
    REQUIRE (probe.instance.saveState (saved));
    CHECK_THAT (restoredLevel (saved), WithinAbs (expected, 1e-7));
    Lv2Probe reopened;
    REQUIRE (reopened.instance.loadState (saved));
    CHECK_THAT (reopened.gain(), WithinAbs (expected, 1e-7));
}

// What the user sets while an insert is bypassed or asleep reaches the plug-in all
// at once, or not until it is saved.
TEST_CASE ("An LV2 plug-in ends with the gain the user set last, from the knob or a preset",
           "[lv2][instance][state][regression][ipc]")
{
    // [ipc]: the live blocks run against the plug-in's worker thread, so it runs serially.
    static constexpr float kStart = 0.01f;
    static constexpr double kRounding = 1.0 / 128.0;   // the plug-in's, of a gain this small
    // k5 turns the knob to 0.5, kd to its default and kb back to where it was. p7 is
    // a preset with a gain of 0.7, P7 one that two of are too much for a block, r7 one
    // the plug-in takes from its worker's reply, and x a state without a gain. s saves.
    const auto [edits, expected] = GENERATE (table<std::string, float> (
        { { "k5", 0.5f }, { "kd", Probe::kDefaultGain }, { "p7", 0.7f }, { "k5 p7", 0.7f }, { "p7 k5", 0.5f },
          { "p7 kb", kStart }, { "p7 s kb", kStart }, { "k5 s kb", kStart }, { "p7 k5 x", 0.5f }, { "p7 kb x", kStart },
          { "p7 k5 p3", 0.3f }, { "p7 k6 p3 k5", 0.5f }, { "p7 p3", 0.3f }, { "p7 p3 k5", 0.5f }, { "p7 p3 k7", 0.7f },
          { "p7 p3 kb", kStart }, { "P7 P3", 0.3f }, { "k5 r7", 0.7f }, { "r7 k5", 0.5f }, { "r7 kb", kStart },
          { "r7 r3", 0.3f }, { "r7 r3 kb", kStart } }));
    enum class Taken { ByBlocks, Live, BySave, ByRestart };
    const auto taken = GENERATE (Taken::ByBlocks, Taken::Live, Taken::BySave, Taken::ByRestart);
    const bool played = GENERATE (true, false);
    CAPTURE (edits, (int) taken, played);

    std::vector<std::uint8_t> saved;
    {
        Lv2Probe first;
        first.instance.setControlPortValueFromUi (Probe::kGainPort, kStart);
        REQUIRE (first.instance.flushPendingWrites());
        REQUIRE (first.instance.saveState (saved));
    }
    Lv2Probe probe;
    REQUIRE (probe.instance.loadState (saved));
    if (played) probe.play (4);
    const auto start = (float) probe.gain();
    int presets = 0;
    for (std::size_t at = 0; at < edits.size(); at = std::min (edits.find (' ', at), edits.size() - 1) + 1)
    {
        const char kind = edits[at], value = at + 1 < edits.size() ? edits[at + 1] : ' ';
        if (kind == 'k')
            probe.instance.setControlPortValueFromUi (Probe::kGainPort,
                value == 'b' ? start : value == 'd' ? Probe::kDefaultGain : (float) (value - '0') / 10.0f);
        if (kind == 'p' || kind == 'P')
            probe.sendPreset (value, kind == 'P' ? 40000 : 2119, taken == Taken::Live ? "between" : "worker");
        if (kind == 'r') probe.sendPreset (value);
        presets += kind == 'p' || kind == 'P' || kind == 'r';
        if (kind == 'x') probe.sendPreset ('9', 32, "other");
        if (kind == 's') REQUIRE (probe.instance.flushPendingWrites());
    }

    if (taken == Taken::ByBlocks) probe.play (16);
    if (taken == Taken::Live) probe.playLive (presets);
    if (taken == Taken::BySave) REQUIRE (probe.instance.flushPendingWrites());
    if (taken == Taken::ByRestart) REQUIRE (probe.instance.reactivate (96000.0, kFrames, probe.error));
    REQUIRE (probe.instance.saveState (saved));
    CHECK_THAT (probe.gain(), WithinAbs (expected, kRounding));
    CHECK_THAT (probe.pluginGain(), WithinAbs (expected, kRounding));
    // Nothing goes on moving it.
    probe.play (4);
    const auto settled = probe.revision();
    probe.play (4);
    CHECK (probe.revision() == settled);
    CHECK_THAT (probe.gain(), WithinAbs (expected, kRounding));

    Lv2Probe reopened;
    REQUIRE (reopened.instance.loadState (saved));
    CHECK_THAT (reopened.pluginGain(), WithinAbs (expected, kRounding));
    reopened.play (4);
    CHECK_THAT (reopened.gain(), WithinAbs (expected, kRounding));
}

TEST_CASE ("An LV2 plug-in that moves its control in every run still sees the user's",
           "[lv2][instance][state][regression]")
{
    const bool byBlocks = GENERATE (true, false);
    CAPTURE (byBlocks);
    Lv2Probe probe;
    probe.send (probe.announce (Probe::KeepMovingGain));
    probe.play (4);
    REQUIRE (probe.gain() > 0.5);
    probe.instance.setControlPortValueFromUi (Probe::kGainPort, 0.1f);
    if (byBlocks) probe.play (4);
    else REQUIRE (probe.instance.flushPendingWrites());
    CHECK_THAT (probe.gain(), WithinAbs (0.1, 1e-7));
    CHECK_THAT (probe.pluginGain(), WithinAbs (0.1, 1e-7));
}

TEST_CASE ("NativeLv2Slot flushes bindings and bypassed edits before a capture",
           "[lv2][slot][state][regression]")
{
    duskstudio::lv2::NativeLv2Slot slot;
    std::string error;
    REQUIRE (slot.load (std::filesystem::u8path (DUSKSTUDIO_STATE_PROBE_LV2_FIXTURE_PATH),
                        48000.0, kFrames, error));
    int levelIndex = -1;
    for (int i = 0; i < slot.paramCount(); ++i)
        if (slot.paramInfo (i)->isPatchProperty) levelIndex = i;
    REQUIRE (levelIndex >= 0);

    SECTION ("a MIDI-binding write still in the slot's queue")
    {
        slot.queueParamBinding ((std::uint32_t) levelIndex, 0.5f);
        const auto before = slot.stateRevision();
        REQUIRE (slot.flushPendingWrites());
        CHECK (slot.stateRevision() > before);
        std::vector<std::uint8_t> saved;
        REQUIRE (slot.saveState (saved));
        CHECK_THAT (restoredLevel (saved), WithinAbs (0.5, 1e-6));
    }

    SECTION ("an edit made while the slot is bypassed")
    {
        slot.setBypassed (true);
        slot.setParamValue (slot.paramInfo (levelIndex)->id, 0.2);
        std::array<float, kFrames> left {}, right {};
        slot.processStereo (left.data(), right.data(), left.data(), right.data(), kFrames);
        REQUIRE (slot.flushPendingWrites());
        std::vector<std::uint8_t> saved;
        REQUIRE (slot.saveState (saved));
        CHECK_THAT (restoredLevel (saved), WithinAbs (0.2, 1e-7));
    }
}
