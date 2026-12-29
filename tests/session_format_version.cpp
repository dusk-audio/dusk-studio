#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "session/Session.h"
#include "session/SessionSerializer.h"

#if DUSKSTUDIO_HAS_DUSK_DSP
 #include <dsp/FourKEQDSP.hpp>
#endif

#include <juce_core/juce_core.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

namespace
{
juce::File makeTempSessionDir()
{
    auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                  .getChildFile ("dusk-studio-version-"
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

// Format-version contract:
//   * Manual save writes "version": kFormatVersion.
//   * Load rejects sessions whose version is HIGHER than the build's
//     kFormatVersion — newer Dusk Studio can read older sessions (via the
//     migrateSession switch) but older Dusk Studio must refuse newer ones
//     rather than silent-drop new fields the build doesn't understand.
//   * Missing "version" key (pre-versioning saves) is treated as v1 so
//     those files run through every migration step once one exists.

TEST_CASE ("SessionSerializer rejects future-version sessions",
           "[session][serializer][version]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    writeRaw (target, R"({"version":9999,"tempo":120.0})");

    Session s;
    REQUIRE_FALSE (SessionSerializer::load (s, target));

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer accepts session with missing version (legacy)",
           "[session][serializer][version]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    // No "version" property — emulates a pre-versioning save (Dusk Studio
    // wrote files without the key before the format-version contract
    // landed). Must succeed and parse the rest of the document.
    writeRaw (target, R"({"tempo":98.5,"tracks":[{"name":"Legacy"}]})");

    Session s;
    REQUIRE (SessionSerializer::load (s, target));

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer round-trip preserves version field",
           "[session][serializer][version]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    Session a;
    REQUIRE (SessionSerializer::save (a, target));

    // Manual JSON parse — the version field is implementation-internal
    // (no public getter on Session) so we read straight from disk.
    auto root = juce::JSON::parse (target);
    REQUIRE (root.isObject());
    REQUIRE (root.hasProperty ("version"));
    REQUIRE ((int) root["version"] == 19);

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer stamps the current version on a session carrying built-ins",
           "[session][serializer][version][builtin]")
{
    using duskstudio::HardwareInsertParams;
    using duskstudio::MidiBinding;
    using duskstudio::MidiBindingTarget;
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    static constexpr int kLastReleasedReaderMaxVersion = 11; // Dusk Studio 0.16

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    auto savedPtr = std::make_unique<Session>();
    savedPtr->track (2).builtinUnitId      = "dusk.builtin.sunset";
    savedPtr->track (2).builtinStateBase64 = "dHJhY2stcGF0Y2g=";
    savedPtr->auxLane (1).builtinUnitId[0]      = "dusk.builtin.utility";
    savedPtr->auxLane (1).builtinStateBase64[0] = "YXV4LXBhdGNo";
    savedPtr->track (2).hardwareInsert.savedSelection = HardwareInsertParams::Selection::Hardware;
    savedPtr->auxLane (1).hardwareInserts[0].savedSelection = HardwareInsertParams::Selection::Empty;
    savedPtr->midiBindings.mutate ([] (std::vector<MidiBinding>& bindings)
    {
        MidiBinding b;
        b.target = MidiBindingTarget::TrackPluginParamBank;
        b.targetIndex = 2;
        b.paramIndex = 8;
        b.bankParamIndices[0] = 15;
        b.bankParamIndices[1] = -1;
        bindings = { b };
    });
    REQUIRE (SessionSerializer::save (*savedPtr, target));

    const auto root = nlohmann::json::parse (
        target.loadFileAsString().toStdString(), nullptr, false);
    REQUIRE (root.is_object());
    REQUIRE (root["version"].get<int>() == 19);
    REQUIRE (root["version"].get<int>() > kLastReleasedReaderMaxVersion);

    auto loadedPtr = std::make_unique<Session>();
    REQUIRE (SessionSerializer::load (*loadedPtr, target));
    CHECK (loadedPtr->track (2).builtinUnitId == "dusk.builtin.sunset");
    CHECK (loadedPtr->track (2).builtinStateBase64 == "dHJhY2stcGF0Y2g=");
    CHECK (loadedPtr->auxLane (1).builtinUnitId[0] == "dusk.builtin.utility");
    CHECK (loadedPtr->auxLane (1).builtinStateBase64[0] == "YXV4LXBhdGNo");
    CHECK (loadedPtr->track (2).hardwareInsert.savedSelection == HardwareInsertParams::Selection::Hardware);
    CHECK (loadedPtr->auxLane (1).hardwareInserts[0].savedSelection == HardwareInsertParams::Selection::Empty);
    const auto& bindings = loadedPtr->midiBindings.current();
    REQUIRE (bindings.size() == 1);
    CHECK (bindings.front().paramIndexForBank (0) == 15);
    CHECK (bindings.front().paramIndexForBank (1) == -1);
    CHECK (bindings.front().paramIndexForBank (2) == 8);

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer refuses a future session before touching the live model",
           "[session][serializer][version]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    // One version above this build's format, carrying values the loader would
    // otherwise write into the live Session.
    writeRaw (target,
              R"({"version":20,"tempo":76.0,)"
              R"("tracks":[{"name":"From the future","builtin_id":"dusk.builtin.utility"}]})");

    auto livePtr = std::make_unique<Session>();
    Session& live = *livePtr;
    live.tempoBpm.store (131.0f, std::memory_order_relaxed);
    live.track (0).name = "Still mine";
    live.track (0).builtinUnitId = "dusk.builtin.sunset";
    live.missingAudioFilesAfterLoad.push_back ("keep-me.wav");

    REQUIRE_FALSE (SessionSerializer::load (live, target));

    CHECK_THAT (live.tempoBpm.load (std::memory_order_relaxed),
                Catch::Matchers::WithinAbs (131.0, 1e-6));
    CHECK (live.track (0).name == "Still mine");
    CHECK (live.track (0).builtinUnitId == "dusk.builtin.sunset");
    CHECK (live.missingAudioFilesAfterLoad.size() == 1);

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer explains rejected loads and clears stale errors", "[session][serializer][version]")
{
    using namespace duskstudio;
    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");
    const auto path = std::filesystem::u8path (target.getFullPathName().toStdString());
    auto live = std::make_unique<Session>();
    live->track (0).name = "Keep this session";
    SessionLoadError error { SessionLoadFailure::NewerVersion, 999, 999 };

    CHECK_FALSE (SessionSerializer::load (*live, path, &error));
    CHECK (error.failure == SessionLoadFailure::FileUnavailable);
    CHECK (error.fileVersion == 0);
    CHECK (error.supportedVersion == 19);
    CHECK (live->track (0).name == "Keep this session");
    CHECK_FALSE (SessionSerializer::isFromNewerVersion (path));

    writeRaw (target, "not JSON");
    CHECK_FALSE (SessionSerializer::isFromNewerVersion (path));
    CHECK_FALSE (SessionSerializer::load (*live, target, &error));
    CHECK (error.failure == SessionLoadFailure::InvalidJson);
    CHECK (error.fileVersion == 0);
    CHECK (live->track (0).name == "Keep this session");

    writeRaw (target, R"({"version":20,"tracks":[{"name":"Future"}]})");
    CHECK (SessionSerializer::isFromNewerVersion (path));
    CHECK_FALSE (SessionSerializer::load (*live, path, &error));
    CHECK (error.failure == SessionLoadFailure::NewerVersion);
    CHECK (error.fileVersion == 20);
    CHECK (error.supportedVersion == 19);
    CHECK (live->track (0).name == "Keep this session");

    writeRaw (target, R"({"version":0,"tracks":[{"name":"Unsupported migration"}]})");
    CHECK_FALSE (SessionSerializer::load (*live, target, &error));
    CHECK (error.failure == SessionLoadFailure::MigrationFailed);
    CHECK (error.fileVersion == 0);
    CHECK (error.supportedVersion == 19);
    CHECK (live->track (0).name == "Keep this session");

    writeRaw (target, R"({"version":11,"tracks":[{"name":"Loaded"}]})");
    CHECK_FALSE (SessionSerializer::isFromNewerVersion (path));
    REQUIRE (SessionSerializer::load (*live, target, &error));
    CHECK (error.failure == SessionLoadFailure::None);
    CHECK (error.fileVersion == 11);
    CHECK (error.supportedVersion == 19);
    CHECK (live->track (0).name == "Loaded");

    live->track (0).hardwareInsert.savedSelection = HardwareInsertParams::Selection::Hardware;
    std::ofstream { path } << R"({"version":18,"tracks":[{"hardware_insert":{"enabled":true}}],)"
                            R"("transport":{"midi_bindings":[{"target":140,"target_idx":0,"param_idx":8}]}})";
    REQUIRE (SessionSerializer::load (*live, path, &error));
    CHECK (error.fileVersion == 18);
    CHECK (live->track (0).hardwareInsert.savedSelection == HardwareInsertParams::Selection::Automatic);
    CHECK (live->track (0).hardwareInsert.enabled.load());
    const auto& bindings = live->midiBindings.current();
    REQUIRE (bindings.size() == 1);
    for (int bank = 0; bank < Session::kNumBanks; ++bank)
        CHECK (bindings.front().paramIndexForBank (bank) == 8);
    dir.deleteRecursively();
}

// Windows' permissions() only sets the read-only attribute, which never stops a
// read, so there the case could only ever skip.
#if ! defined(_WIN32)
TEST_CASE ("SessionSerializer reports a session.json it cannot read as unavailable, not damaged",
           "[session][serializer][version][permission-fixture]")
{
    using namespace duskstudio;
    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");
    const auto path = std::filesystem::u8path (target.getFullPathName().toStdString());
    writeRaw (target, R"({"version":11,"tracks":[{"name":"Locked"}]})");
    std::filesystem::permissions (path, std::filesystem::perms::none);
    const bool readable = std::ifstream (path).is_open();
    auto live = std::make_unique<Session>();
    SessionLoadError error;
    const bool loaded = SessionSerializer::load (*live, path, &error);
    std::filesystem::permissions (path, std::filesystem::perms::owner_all);
    dir.deleteRecursively();
    if (readable) SKIP ("file permissions do not stop this process reading");

    CHECK_FALSE (loaded);
    CHECK (error.failure == SessionLoadFailure::FileUnavailable);
}
#endif

TEST_CASE ("SessionSerializer loads an unchanged format-10 file written by released 0.15.1", "[session][serializer][version]")
{
    using namespace duskstudio;
    using Catch::Matchers::WithinAbs;
    const auto fixture = std::filesystem::u8path (DUSKSTUDIO_SOURCE_DIR)
        / "tests/fixtures/sessions/v0.15.1-format10.json";
    std::ifstream input (fixture, std::ios::binary);
    REQUIRE (input.is_open());
    const auto original = nlohmann::json::parse (input);
    REQUIRE (original["version"].get<int>() == 10);
    REQUIRE (original["tracks"].size() == 24);
    REQUIRE_FALSE (original["mastering"].contains ("phase_bands"));
    REQUIRE_FALSE (original["mastering"].contains ("phase_q"));
    REQUIRE_FALSE (original["mastering"].contains ("phase_averaging_ms"));
    REQUIRE_FALSE (original["mastering"].contains ("phase_enabled"));

    auto loaded = std::make_unique<Session>();
    loaded->mastering().phase.bands.store (64);
    loaded->mastering().phase.q.store (8.0f);
    loaded->mastering().phase.averagingMs.store (5000.0f);
    loaded->mastering().phase.enabled.store (false);
    SessionLoadError error;
    REQUIRE (SessionSerializer::load (*loaded, fixture, &error));
    REQUIRE (error.failure == SessionLoadFailure::None);
    CHECK (error.fileVersion == 10);
    CHECK_THAT (loaded->sessionSampleRate, WithinAbs (48000.0, 1.0e-6));
    CHECK_THAT (loaded->track (0).strip.faderDb.load(), WithinAbs (-3.0f, 1.0e-6f));
    CHECK (loaded->mastering().phase.bands.load() == 16);
    CHECK_THAT (loaded->mastering().phase.q.load(), WithinAbs (2.0f, 1.0e-6f));
    CHECK_THAT (loaded->mastering().phase.averagingMs.load(), WithinAbs (500.0f, 1.0e-6f));
    CHECK (loaded->mastering().phase.enabled.load());
    CHECK_FALSE (loaded->mastering().eqEnabled.load());
    CHECK_FALSE (loaded->mastering().compEnabled.load());
    CHECK (loaded->mastering().limiterEnabled.load());
    const auto saved = nlohmann::json::parse (SessionSerializer::serialize (*loaded).toStdString());
    CHECK (saved["version"].get<int>() == 19);
    CHECK_THAT (saved["tracks"][0]["fader_db"].get<float>(), WithinAbs (-3.0f, 1.0e-6f));
    CHECK_THAT (saved["session_sample_rate"].get<double>(), WithinAbs (48000.0, 1.0e-6));

#if DUSKSTUDIO_HAS_DUSK_DSP
    // Format 10 stored the Hz each band played, here the defaults of the day in
    // Brown. Each band loads at the marking whose band the dial law plays
    // there; no Brown HF marking reaches an 8 kHz corner, so HF rests on the
    // top of its knob.
    using EQ = duskaudio::FourKEQDSP;
    const auto& strip = loaded->track (0).strip;
    struct Band { const char* key; float marking, hz; EQ::Band band; bool bell; };
    const Band bands[] {
        { "lf", strip.lfFreq.load(),  100.0f, EQ::Band::LF, false },
        { "lm", strip.lmFreq.load(),  600.0f, EQ::Band::LM, true },
        { "hm", strip.hmFreq.load(), 2000.0f, EQ::Band::HM, true },
    };
    for (const auto& b : bands)
    {
        CAPTURE (b.key, b.marking);
        REQUIRE_THAT (original["tracks"][0]["eq"][b.key]["freq"].get<float>(), WithinAbs (b.hz, 0.0f));
        const float played = EQ::calibratedEqFrequency (b.marking, EQ::kEqReferenceGainDb, b.band, false, b.bell);
        const float asked = EQ::calibratedEqFrequencyForHz (b.hz, EQ::kEqReferenceGainDb, b.band, false, b.bell);
        CHECK_THAT (played, Catch::Matchers::WithinRel (asked, 1.0e-4f));
        CHECK_FALSE (saved["tracks"][0]["eq"][b.key].contains ("freq_dial"));
    }
    CHECK (EQ::hzForCalibratedEqControl (ChannelStripParams::kHfFreqMax, EQ::Band::HF, false, false) < 8000.0f);
    CHECK_THAT (strip.hfFreq.load(), WithinAbs (ChannelStripParams::kHfFreqMax, 0.0f));
#endif
}
