// H1 schema migration test. Exercises SessionSerializer::migrateSession
// directly (forward-declared below — non-static in the .cpp + lives in
// namespace duskstudio so tests can reach it without touching the
// header) AND end-to-end via SessionSerializer::load on a v1-tagged
// session JSON. Confirms:
//   1. migrateSession returns false + does not advance when asked to
//      migrate from an unknown lower version (safety branch).
//   2. migrateSession advances v1 → the current kFormatVersion on a
//      well-formed root object, and the "version" property on `root` is
//      bumped to match.
//   3. End-to-end: a v1-tagged session.json on disk loads cleanly,
//      Session deserialises, the round-trip save writes the current
//      kFormatVersion back out.
//
// These tests are the regression net for future kFormatVersion bumps:
// every migrator case added must keep test (2) green for its specific
// from-version and test (3) green for round-trip.

#include <catch2/catch_test_macros.hpp>

#include "session/Session.h"
#include "session/SessionSerializer.h"

#include <juce_core/juce_core.h>
#include <nlohmann/json.hpp>
#include <cmath>
#include <memory>
#include <string>

namespace duskstudio
{
// Forward-declare the in-cpp non-static migrator. The cpp drops `static`
// from this symbol specifically so tests can reach it without a header
// change (SessionSerializer.h stays untouched for source-compat).
bool migrateSession (nlohmann::json& root, int from);
} // namespace duskstudio

namespace
{
juce::File makeTempMigrationDir()
{
    auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                  .getChildFile ("dusk-studio-migration-"
                                    + juce::String (juce::Random::getSystemRandom().nextInt()));
    dir.createDirectory();
    return dir;
}

void writeRaw (const juce::File& target, const juce::String& contents)
{
    target.deleteFile();
    target.create();
    target.replaceWithText (contents);
}
} // namespace

TEST_CASE ("migrateSession safety branch: refuses unknown lower version",
           "[session][serializer][migration]")
{
    // Mock pre-versioning (v0) — no migrator case registered. The loop's
    // default branch must return false rather than spin forever.
    nlohmann::json root = { { "tempo", 120.0 } };

    const bool ok = duskstudio::migrateSession (root, 0);
    REQUIRE_FALSE (ok);

    // Root must be untouched on the safety-branch path — caller relies
    // on this to know the document is unsalvageable.
    REQUIRE (root.is_object());
    REQUIRE_FALSE (root.contains ("version"));
}

TEST_CASE ("migrateSession advances a mock v1 root to the current schema",
           "[session][serializer][migration]")
{
    // Mock v1 root with a stable field the migrator must preserve.
    nlohmann::json root = { { "version", 1 }, { "tempo", 98.5 } };

    const bool ok = duskstudio::migrateSession (root, 1);
    REQUIRE (ok);

    // version field must now match the current build's kFormatVersion.
    // We don't reach kFormatVersion symbolically from the test (it's
    // in an anonymous namespace inside the .cpp), so we check that EQ
    // frequencies in Hz own version 8; the original payload must survive
    // every step.
    REQUIRE (root.is_object());
    REQUIRE (root.contains ("version"));
    REQUIRE (root["version"].get<int>() == 15);
    REQUIRE (root.contains ("tempo"));
    REQUIRE (root["tempo"].get<double>() == 98.5);
}

TEST_CASE ("migrateSession carries v5 AUX-send bypass data to the current schema",
           "[session][serializer][migration][aux]")
{
    nlohmann::json root {
        { "version", 5 },
        { "tracks", nlohmann::json::array ({
            { { "name", "Aux source" }, { "aux_sends_bypassed", true } }
        }) }
    };

    auto migrated = root;
    REQUIRE (duskstudio::migrateSession (migrated, 5));
    REQUIRE (migrated["version"].get<int>() == 15);
    REQUIRE (migrated["tracks"][0]["aux_sends_bypassed"].get<bool>());

    const auto dir = makeTempMigrationDir();
    const auto target = dir.getChildFile ("session.json");
    writeRaw (target, root.dump());

    duskstudio::Session session;
    REQUIRE (duskstudio::SessionSerializer::load (session, target));
    REQUIRE (session.track (0).strip.auxSendsBypassed.load (std::memory_order_relaxed));
    REQUIRE (duskstudio::SessionSerializer::save (session, target));

    const auto saved = nlohmann::json::parse (
        target.loadFileAsString().toStdString(), nullptr, false);
    REQUIRE (saved["version"].get<int>() == 15);
    REQUIRE (saved["tracks"][0]["aux_sends_bypassed"].get<bool>());
    dir.deleteRecursively();
}

TEST_CASE ("migrateSession carries an ordinary v6 session to the current format",
           "[session][serializer][migration][builtin]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    // A v6 session predates built-in inserts, so the step is a pure version
    // advance: the loader already reads an absent builtin_id as "no built-in".
    nlohmann::json root {
        { "version", 6 },
        { "tempo", 108.0 },
        { "tracks", nlohmann::json::array ({
            { { "name", "Legacy strip" }, { "fader_db", -3.0 } }
        }) }
    };

    auto migrated = root;
    REQUIRE (duskstudio::migrateSession (migrated, 6));
    CHECK (migrated["version"].get<int>() == 15);
    CHECK (migrated["tracks"][0]["name"].get<std::string>() == "Legacy strip");
    CHECK_FALSE (migrated["tracks"][0].contains ("builtin_id"));

    const auto dir = makeTempMigrationDir();
    const auto target = dir.getChildFile ("session.json");
    writeRaw (target, root.dump());

    auto session = std::make_unique<Session>();
    REQUIRE (SessionSerializer::load (*session, target));
    CHECK (session->track (0).name == "Legacy strip");
    CHECK (session->track (0).builtinUnitId.empty());

    REQUIRE (SessionSerializer::save (*session, target));
    const auto saved = nlohmann::json::parse (
        target.loadFileAsString().toStdString(), nullptr, false);
    CHECK (saved["version"].get<int>() == 15);

    dir.deleteRecursively();
}

TEST_CASE ("migrateSession keeps a v7 session's EQ band dials as markings and rewrites only its filter frequencies",
           "[session][serializer][migration][eq]")
{
    // v7 -> v8 turns each stored EQ and filter dial position into the Hz it
    // played and keeps the position beside it as freq_dial. v11 -> v12 turns a
    // band's kept dial back into its frequency marking, which the strip plays
    // through the core's dial law, and drops it; a filter keeps its Hz and its
    // dial, which the strip plays until the frequency moves
    // (session_eq_dial_migration.cpp checks the values and the sound against
    // the core). A filter at OFF keeps its frequency and gets its dial too.
    // Everything else, gains, Qs and filter switches included, passes through.
    nlohmann::json root {
        { "version", 7 },
        { "tempo", 97.0 },
        { "tracks", nlohmann::json::array ({
            { { "name", "Dialled" },
              { "eq", { { "type", "brown" },
                        { "lf", { { "gain", 3.0 }, { "freq", 100.0 } } },
                        { "hm", { { "gain", -2.0 }, { "freq", 2000.0 }, { "q", 1.1 } } },
                        { "hf", { { "gain", 4.0 }, { "freq", 8000.0 } } } } },
              { "hpf", { { "enabled", true }, { "freq", 120.0 } } },
              { "lpf", { { "enabled", false }, { "freq", 20000.0 } } } },
            { { "name", "No EQ" }, { "lpf", { { "enabled", true }, { "freq", 8000.0 } } } },
            nullptr
        }) }
    };

    const auto original = root;
    REQUIRE (duskstudio::migrateSession (root, 7));
    CHECK (root["version"].get<int>() == 15);

    CHECK (root["tracks"][0]["hpf"]["freq"].get<double>() < 100.0);
    CHECK (root["tracks"][1]["lpf"]["freq"].get<double>() > 9000.0);

    auto expected = original;
    expected["version"] = 15;
    expected["tracks"][0]["hpf"]["freq"] = root["tracks"][0]["hpf"]["freq"];
    expected["tracks"][0]["hpf"]["freq_dial"] = 120.0;
    expected["tracks"][0]["lpf"]["freq_dial"] = 20000.0;
    expected["tracks"][1]["lpf"]["freq"] = root["tracks"][1]["lpf"]["freq"];
    expected["tracks"][1]["lpf"]["freq_dial"] = 8000.0;
    // v11 -> v12 gives every track its converted comp object
    // (session_comp_migration.cpp holds those values).
    for (std::size_t t = 0; t < 2; ++t)
        expected["tracks"][t]["comp"] = root["tracks"][t]["comp"];
    CHECK (root == expected);
}

TEST_CASE ("migrateSession carries a v8 session's LV2 state tags to the current format",
           "[session][serializer][migration]")
{
    // v8 -> v9 only advances the stamp: lv2_state_tag, which a moved track
    // carries, is what a v8 build would lose. With no regions, v9 -> v10 has no
    // take history to move, so the payload passes through but for the comp
    // object v11 -> v12 gives each track.
    nlohmann::json root {
        { "version", 8 },
        { "tracks", nlohmann::json::array ({
            { { "name", "Moved" }, { "lv2_state_tag", "track18" } },
            { { "name", "Stayed" } }
        }) }
    };
    auto expected = root;
    expected["version"] = 15;
    REQUIRE (duskstudio::migrateSession (root, 8));
    for (std::size_t t = 0; t < 2; ++t)
        expected["tracks"][t]["comp"] = root["tracks"][t]["comp"];
    CHECK (root == expected);
}

TEST_CASE ("Loading a v6 session clears built-ins the live session was holding",
           "[session][serializer][migration][builtin]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    // load() mutates the live Session, so a field that only newer files carry
    // has to reset when it is absent - otherwise the previous session's
    // built-in survives into a file that predates the key and reappears on the
    // next save.
    const auto dir = makeTempMigrationDir();
    const auto target = dir.getChildFile ("session.json");
    writeRaw (target,
              R"({"version":6,"tracks":[{"name":"No built-in"}],)"
              R"("aux_lanes":[{"name":"AUX 1","plugin_slots":[{}]}]})");

    auto livePtr = std::make_unique<Session>();
    Session& live = *livePtr;
    live.track (0).builtinUnitId      = "dusk.builtin.sunset";
    live.track (0).builtinStateBase64 = "c3RhbGUtcGF0Y2g=";
    live.auxLane (0).builtinUnitId[0]      = "dusk.builtin.utility";
    live.auxLane (0).builtinStateBase64[0] = "c3RhbGUtYXV4";

    REQUIRE (SessionSerializer::load (live, target));

    CHECK (live.track (0).builtinUnitId.empty());
    CHECK (live.track (0).builtinStateBase64.empty());
    CHECK (live.auxLane (0).builtinUnitId[0].empty());
    CHECK (live.auxLane (0).builtinStateBase64[0].empty());

    REQUIRE (SessionSerializer::save (live, target));
    const auto saved = nlohmann::json::parse (
        target.loadFileAsString().toStdString(), nullptr, false);
    CHECK (saved["version"].get<int>() == 15);
    CHECK_FALSE (saved["tracks"][0].contains ("builtin_id"));

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer loads a v1-tagged session file end-to-end",
           "[session][serializer][migration]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempMigrationDir();
    const auto target = dir.getChildFile ("session.json");

    // Hand-written v1 session — minimum surface to exercise the load +
    // migrate path. The loader sees fileVersion < kFormatVersion and
    // routes through migrateSession before Session deserialisation.
    writeRaw (target, R"({"version":1,"tempo":124.0,"tracks":[{"name":"v1-track"}]})");

    Session s;
    REQUIRE (SessionSerializer::load (s, target));

    // Save back + verify the file is now tagged with the current
    // kFormatVersion.
    REQUIRE (SessionSerializer::save (s, target));
    auto root = nlohmann::json::parse (target.loadFileAsString().toStdString(), nullptr, false);
    REQUIRE (root.is_object());
    REQUIRE (root.contains ("version"));
    REQUIRE (root["version"].get<int>() == 15);

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer migrates a v3 legacy plugin reference to a current save",
           "[session][serializer][migration][plugin-descriptor]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempMigrationDir();
    const auto target = dir.getChildFile ("session.json");
    const std::string legacyXml =
        R"(<PLUGIN name="Legacy Synth" descriptiveName="Legacy Synth" format="VST3" file="/plugins/Legacy.vst3" uid="1234" manufacturer="Dusk" version="1.0" isInstrument="1"/>)";
    nlohmann::json root {
        { "version", 3 },
        { "tracks", nlohmann::json::array ({
            { { "name", "Legacy" },
              { "plugin_desc_xml", legacyXml },
              { "plugin_state", "bGVnYWN5LXN0YXRl" } }
        }) }
    };
    writeRaw (target, root.dump());

    auto session = std::make_unique<Session>();
    auto policy = SessionSerializer::Vst3LoadPolicy::Preserve;
#if DUSKSTUDIO_HAS_NATIVE_VST3
    SECTION ("unconvertible state keeps its legacy reference even when migration is requested")
    {
        policy = SessionSerializer::Vst3LoadPolicy::MigrateLegacy;
    }
    SECTION ("reads the standard slot when migration is disabled") {}
#endif
    REQUIRE (SessionSerializer::load (*session, target, nullptr, policy));
    CHECK_FALSE (session->track (0).pluginDescriptor.has_value());
    CHECK (session->track (0).pluginLegacyDescriptionXml.toStdString() == legacyXml);
    CHECK (session->track (0).pluginStateBase64 == "bGVnYWN5LXN0YXRl");

    REQUIRE (SessionSerializer::save (*session, target));
    const auto saved = nlohmann::json::parse (
        target.loadFileAsString().toStdString(), nullptr, false);
    REQUIRE (saved.is_object());
    CHECK (saved["version"].get<int>() == 15);
    CHECK (saved["tracks"][0]["plugin_desc_xml"].get<std::string>() == legacyXml);
    CHECK (saved["tracks"][0]["plugin_state"].get<std::string>()
           == "bGVnYWN5LXN0YXRl");

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer round-trips active and historical take provenance",
           "[session][serializer][migration][take-provenance]")
{
    using duskstudio::AudioRegion;
    using duskstudio::AudioTake;
    using duskstudio::MidiRegion;
    using duskstudio::MidiTakeRef;
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempMigrationDir();
    const auto target = dir.getChildFile ("session.json");
    auto source = std::make_unique<Session>();

    AudioRegion audio;
    audio.lengthInSamples = 4096;
    audio.sourceOffset = 32;
    audio.provenance = { 101, 2, true };
    source->track (0).regions.push_back (audio);
    AudioTake priorAudio;
    priorAudio.id = source->allocateTakeId();
    priorAudio.lengthInSamples = 2048;
    priorAudio.sourceOffset = 64;
    priorAudio.provenance = { 102, 3, false };
    source->track (0).takes.push_back (priorAudio);

    MidiRegion midi;
    midi.lengthInSamples = 8192;
    midi.lengthInTicks = 1920;
    midi.provenance = { 103, 4, false };
    MidiTakeRef priorMidi;
    priorMidi.lengthInTicks = 960;
    priorMidi.provenance = { 104, 5, true };
    midi.previousTakes.push_back (priorMidi);
    source->track (1).midiRegions.mutate (
        [&] (auto& regions) { regions.push_back (midi); });

    REQUIRE (SessionSerializer::save (*source, target));
    const auto saved = nlohmann::json::parse (
        target.loadFileAsString().toStdString(), nullptr, false);
    REQUIRE (saved["version"].get<int>() == 15);
    const auto& savedAudio = saved["tracks"][0]["regions"][0];
    CHECK (savedAudio["take_provenance"]["captured_at_ms"].get<std::int64_t>() == 101);
    CHECK (savedAudio["take_provenance"]["loop_pass"].get<int>() == 2);
    CHECK (savedAudio["take_provenance"]["partial"].get<bool>());
    CHECK_FALSE (savedAudio.contains ("previous_takes"));
    const auto& savedPriorAudio = saved["tracks"][0]["takes"][0];
    CHECK (savedPriorAudio["take_provenance"]["captured_at_ms"].get<std::int64_t>() == 102);
    CHECK (savedPriorAudio["take_provenance"]["loop_pass"].get<int>() == 3);
    CHECK_FALSE (savedPriorAudio["take_provenance"].contains ("partial"));
    const auto& savedMidi = saved["tracks"][1]["midi_regions"][0];
    CHECK (savedMidi["take_provenance"]["captured_at_ms"].get<std::int64_t>() == 103);
    CHECK (savedMidi["take_provenance"]["loop_pass"].get<int>() == 4);
    CHECK_FALSE (savedMidi["take_provenance"].contains ("partial"));
    const auto& savedPriorMidi = savedMidi["previous_takes"][0];
    CHECK (savedPriorMidi["take_provenance"]["captured_at_ms"].get<std::int64_t>() == 104);
    CHECK (savedPriorMidi["take_provenance"]["loop_pass"].get<int>() == 5);
    CHECK (savedPriorMidi["take_provenance"]["partial"].get<bool>());

    auto loaded = std::make_unique<Session>();
    REQUIRE (SessionSerializer::load (*loaded, target));
    const auto& loadedAudio = loaded->track (0).regions[0];
    CHECK (loadedAudio.provenance.capturedAtMs == 101);
    CHECK (loadedAudio.provenance.loopPassOrdinal == 2);
    CHECK (loadedAudio.provenance.partialPass);
    const auto& loadedTakes = loaded->track (0).takes;
    REQUIRE (loadedTakes.size() == 1);
    CHECK (loadedTakes[0].provenance.capturedAtMs == 102);
    CHECK (loadedTakes[0].provenance.loopPassOrdinal == 3);
    CHECK_FALSE (loadedTakes[0].provenance.partialPass);
    const auto& loadedMidi = loaded->track (1).midiRegions.current()[0];
    CHECK (loadedMidi.provenance.capturedAtMs == 103);
    CHECK (loadedMidi.provenance.loopPassOrdinal == 4);
    CHECK_FALSE (loadedMidi.provenance.partialPass);
    REQUIRE (loadedMidi.previousTakes.size() == 1);
    CHECK (loadedMidi.previousTakes[0].provenance.capturedAtMs == 104);
    CHECK (loadedMidi.previousTakes[0].provenance.loopPassOrdinal == 5);
    CHECK (loadedMidi.previousTakes[0].provenance.partialPass);

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer gives legacy v4 takes default provenance",
           "[session][serializer][migration][take-provenance]")
{
    using duskstudio::AudioRegion;
    using duskstudio::MidiRegion;
    using duskstudio::MidiTakeRef;
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempMigrationDir();
    const auto target = dir.getChildFile ("session.json");
    auto source = std::make_unique<Session>();

    AudioRegion audio;
    audio.lengthInSamples = 256;
    source->track (0).regions.push_back (audio);
    MidiRegion midi;
    midi.lengthInSamples = 512;
    midi.lengthInTicks = 120;
    midi.previousTakes.push_back (MidiTakeRef {});
    source->track (1).midiRegions.mutate (
        [&] (auto& regions) { regions.push_back (midi); });

    REQUIRE (SessionSerializer::save (*source, target));
    auto legacy = nlohmann::json::parse (
        target.loadFileAsString().toStdString(), nullptr, false);
    REQUIRE_FALSE (legacy["tracks"][0]["regions"][0].contains ("take_provenance"));
    legacy["tracks"][0]["regions"][0]["file"] = "audio/live.wav";
    legacy["tracks"][0]["regions"][0]["previous_takes"] = nlohmann::json::array ({
        { { "file", "audio/prior.wav" }, { "length", 128 } } });
    REQUIRE_FALSE (legacy["tracks"][1]["midi_regions"][0].contains ("take_provenance"));
    REQUIRE_FALSE (legacy["tracks"][1]["midi_regions"][0]["previous_takes"][0]
                       .contains ("take_provenance"));
    legacy["version"] = 4;
    writeRaw (target, legacy.dump());

    auto loaded = std::make_unique<Session>();
    REQUIRE (SessionSerializer::load (*loaded, target));
    const auto& loadedAudio = loaded->track (0).regions[0];
    CHECK (loadedAudio.provenance.capturedAtMs == 0);
    CHECK (loadedAudio.provenance.loopPassOrdinal == 0);
    CHECK_FALSE (loadedAudio.provenance.partialPass);
    const auto& loadedTakes = loaded->track (0).takes;
    REQUIRE (loadedTakes.size() == 2);
    for (const auto& take : loadedTakes)
    {
        CHECK (take.provenance.capturedAtMs == 0);
        CHECK (take.provenance.loopPassOrdinal == 0);
        CHECK_FALSE (take.provenance.partialPass);
    }
    const auto& loadedMidi = loaded->track (1).midiRegions.current()[0];
    CHECK (loadedMidi.provenance.capturedAtMs == 0);
    CHECK (loadedMidi.provenance.loopPassOrdinal == 0);
    CHECK_FALSE (loadedMidi.provenance.partialPass);
    REQUIRE (loadedMidi.previousTakes.size() == 1);
    CHECK (loadedMidi.previousTakes[0].provenance.capturedAtMs == 0);
    CHECK (loadedMidi.previousTakes[0].provenance.loopPassOrdinal == 0);
    CHECK_FALSE (loadedMidi.previousTakes[0].provenance.partialPass);

    legacy["tracks"][0]["regions"][0]["take_provenance"] = {
        { "captured_at_ms", -12 }, { "loop_pass", -4 }, { "partial", true }
    };
    writeRaw (target, legacy.dump());
    auto clamped = std::make_unique<Session>();
    REQUIRE (SessionSerializer::load (*clamped, target));
    const auto& clampedProvenance = clamped->track (0).regions[0].provenance;
    CHECK (clampedProvenance.capturedAtMs == 0);
    CHECK (clampedProvenance.loopPassOrdinal == 0);
    CHECK (clampedProvenance.partialPass);

    REQUIRE (SessionSerializer::save (*clamped, target));
    const auto upgraded = nlohmann::json::parse (
        target.loadFileAsString().toStdString(), nullptr, false);
    CHECK (upgraded["version"].get<int>() == 15);

    dir.deleteRecursively();
}

// Written as text, and nested far past what any thread's stack holds one frame
// per level for: the v9 -> v10 step copies a region's take_provenance onto the
// take it makes. The loader takes a slot nested past its depth bound as the
// default whole.
TEST_CASE ("A v9 track whose take provenance nests past the depth bound loads as the default track",
           "[session][serializer][migration][take-provenance]")
{
    static constexpr std::size_t kDepth = 400000;
    const auto text = R"({"version":9,"tracks":[{"name":"Deep","regions":[{"file":"audio/a.wav","length":64,)"
                      R"("take_provenance":{"captured_at_ms":5,"loop_pass":)"
                    + std::string (kDepth, '[') + std::string (kDepth, ']')
                    + R"(}}]},{"name":"Kept"}]})";

    const auto dir = makeTempMigrationDir();
    const auto target = dir.getChildFile ("session.json");
    writeRaw (target, juce::String (text));

    auto session = std::make_unique<duskstudio::Session>();
    session->track (0).name = "Stale";
    REQUIRE (duskstudio::SessionSerializer::load (*session, target));

    const auto defaults = std::make_unique<duskstudio::Session>();
    CHECK (session->track (0).name == defaults->track (0).name);
    CHECK (session->track (0).regions.empty());
    CHECK (session->track (0).takes.empty());
    CHECK (session->track (1).name == "Kept");

    dir.deleteRecursively();
}

TEST_CASE ("Take payload helpers keep provenance attached to MIDI takes",
           "[session][take-provenance]")
{
    using namespace duskstudio;

    MidiRegion midi;
    midi.lengthInTicks = 960;
    midi.notes.push_back ({ 1, 60, 100, 0, 240 });
    midi.provenance = { 300, 3, false };

    MidiTakeRef priorMidi;
    priorMidi.lengthInTicks = 480;
    priorMidi.notes.push_back ({ 1, 48, 90, 0, 120 });
    priorMidi.provenance = { 400, 4, true };

    swapMidiTakePayload (midi, priorMidi);
    CHECK (midi.lengthInTicks == 480);
    REQUIRE (midi.notes.size() == 1);
    CHECK (midi.notes[0].noteNumber == 48);
    CHECK (midi.provenance.loopPassOrdinal == 4);
    CHECK (midi.provenance.partialPass);
    CHECK (priorMidi.lengthInTicks == 960);
    REQUIRE (priorMidi.notes.size() == 1);
    CHECK (priorMidi.notes[0].noteNumber == 60);
    CHECK (priorMidi.provenance.capturedAtMs == 300);

    const auto copiedMidi = makeMidiTakeRef (midi);
    MidiRegion restoredMidi;
    applyMidiTakeRef (restoredMidi, copiedMidi);
    CHECK (restoredMidi.lengthInTicks == 480);
    CHECK (restoredMidi.provenance.capturedAtMs == 400);
}
