#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "TestTempDirectory.h"
#include "session/SessionSerializer.h"
#include "session/StripSettingsFields.h"
#include "session/TrackMove.h"

#include <nlohmann/json.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <fstream>

using namespace duskstudio;
using Catch::Matchers::WithinAbs;

// A track's settings, phase to compressor, as one set of values, and the two
// sets a track has once its takes were recorded with PRINT: the ones it records
// with, which those takes hold, and the ones it is mixed with.
namespace
{
constexpr int kNone = ChannelStripParams::kNoKeySource;
constexpr StripSettingsId kRecording = 41;
constexpr StripSettingsId kMixing = 42;
constexpr StripSettingsId kElsewhere = 43;

struct Count
{
    int fields = 0;
    template <typename... Args> void value (Args&&...) { ++fields; }
    template <typename... Args> void atomic (Args&&...) { ++fields; }
    template <typename... Args> void dial (Args&&...) { ++fields; }
};

// Moves the field numbered `at` off the value it has.
struct Move
{
    int at = 0;
    int field = 0;

    void moved (bool& v) { v = ! v; }
    void moved (int& v) { v += 1; }
    void moved (float& v) { v = std::isfinite (v) ? v + 1.0f : 3.0f; }
    void moved (std::uint64_t& v) { v += 1; }
    void moved (std::array<int, 3>& v) { v[1] += 1; }

    template <typename T> void value (T& v, const T&) { if (field++ == at) moved (v); }
    template <typename T> void atomic (T& v, const T&, std::memory_order = {}) { if (field++ == at) moved (v); }
    void dial (std::uint64_t& v, const std::uint64_t&) { if (field++ == at) moved (v); }
};

int fieldCount()
{
    StripSettings set;
    Count count;
    eachStripSetting (set, set, count);
    return count.fields;
}

StripSettings withFieldMoved (StripSettings set, int at)
{
    Move move;
    move.at = at;
    eachStripSetting (set, set, move);
    return set;
}

AudioRegion regionOf (bool printed, StripSettingsId settings)
{
    AudioRegion r;
    r.lengthInSamples = 1000;
    r.provenance.printed = printed;
    r.provenance.stripSettings = settings;
    return r;
}

// Settings no two of which a test could mistake for the other's or a new strip's.
void dialRecording (ChannelStripParams& strip)
{
    strip.gateEnabled = true;
    strip.lfGainDb = 6.0f;
    strip.eqEnabled = true;
    strip.compEnabled = true;
    strip.compMode = 1;
}
void dialMixing (ChannelStripParams& strip)
{
    strip.phaseInvert = true;
    strip.lfGainDb = -3.0f;
    strip.eqEnabled = true;
    strip.compMode = 2;
}

struct TwoSets
{
    Session session;
    Track& track { session.track (2) };

    TwoSets()
    {
        dialRecording (track.strip);
        track.stripSettingsId = kRecording;
        track.regions = { regionOf (true, kRecording), regionOf (true, kRecording) };
        REQUIRE_FALSE (track.sortSettings());
        REQUIRE (track.settingsAside.has_value());
    }
    void mix()
    {
        REQUIRE (track.putSettingsOnStrip (false));
        dialMixing (track.strip);
    }
};

nlohmann::json saved (const Session& session)
{
    return nlohmann::json::parse (SessionSerializer::serialize (session).toStdString());
}

bool load (Session& session, const nlohmann::json& root)
{
    const test::TempDirectory folder ("dusk-strip-settings");
    const auto file = folder.path() / "session.json";
    std::ofstream (file) << root.dump();
    return SessionSerializer::load (session, file);
}
} // namespace

TEST_CASE ("The strip's button is PRINT where the next recording can use it, and FREEZE elsewhere",
           "[session][strip-settings]")
{
    Session session;
    auto& track = session.track (4);
    CHECK_FALSE (track.printButtonFreezes());
    track.printEffects = true;
    CHECK_FALSE (track.armedToPrint());
    track.recordArmed = true;
    CHECK_FALSE (track.printButtonFreezes());
    CHECK (track.armedToPrint());

    track.regions = { regionOf (true, kRecording) };
    CHECK_FALSE (track.printButtonFreezes());
    CHECK (track.armedToPrint());
    track.recordArmed = false;
    CHECK (track.printButtonFreezes());
    CHECK_FALSE (track.armedToPrint());

    track.recordArmed = true;
    SECTION ("a frozen track")
    {
        track.frozen = true;
        CHECK (track.printButtonFreezes());
        CHECK_FALSE (track.armedToPrint());
    }
    SECTION ("a MIDI track")
    {
        track.mode = (int) Track::Mode::Midi;
        CHECK (track.printButtonFreezes());
        CHECK_FALSE (track.armedToPrint());
        track.regions.clear();
        CHECK (track.printButtonFreezes());
    }
}

TEST_CASE ("The settings a track records with have an id of their own on or off the strip",
           "[session][strip-settings]")
{
    Session session;
    auto& single = session.track (0);
    const auto given = single.recordingSettingsId();
    CHECK (given != 0);
    CHECK (single.stripSettingsId == given);
    CHECK (single.recordingSettingsId() == given);

    TwoSets t;
    CHECK (t.track.recordingSettingsId() == kRecording);
    REQUIRE (t.track.putSettingsOnStrip (false));
    CHECK (t.track.recordingSettingsId() == kRecording);
    CHECK (t.track.stripSettingsId == 0);
}

TEST_CASE ("A set of channel settings takes every setting off a strip and puts it on another",
           "[session][strip-settings]")
{
    const int fields = fieldCount();
    REQUIRE (fields > 200);
    for (int at = 0; at < fields; ++at)
    {
        INFO ("field " << at);
        const auto set = withFieldMoved (StripSettings {}, at);
        CHECK_FALSE (set.sameAs (StripSettings {}));

        ChannelStripParams strip;
        strip.faderDb = -4.0f;
        set.putOn (strip);
        CHECK (StripSettings (strip).sameAs (set));
        CHECK_THAT (strip.faderDb.load(), WithinAbs (-4.0f, 1e-6f));
    }
}

TEST_CASE ("A clean set is a new strip's with the insert bypassed", "[session][strip-settings]")
{
    const ChannelStripParams strip;
    CHECK (StripSettings {}.sameAs (StripSettings (strip)));
    CHECK_FALSE (StripSettings::clean().sameAs (StripSettings (strip)));
    CHECK (StripSettings::clean().insertBypassed);
    CHECK (StripSettings::clean().id == 0);

    auto unbypassed = StripSettings::clean();
    unbypassed.insertBypassed = false;
    CHECK (unbypassed.sameAs (StripSettings {}));
}

TEST_CASE ("A track gets a second set of settings once all it plays was printed through its own",
           "[session][strip-settings]")
{
    Session session;
    auto& track = session.track (3);
    dialRecording (track.strip);
    track.stripSettingsId = kRecording;
    const StripSettings before (track.strip);

    SECTION ("every take printed through the strip")
    {
        track.regions = { regionOf (true, kRecording), regionOf (true, kRecording) };
        CHECK_FALSE (track.sortSettings());
        REQUIRE (track.settingsAside.has_value());
        CHECK (track.settingsAside->sameAs (StripSettings::clean()));
        CHECK (track.settingsAside->id == 0);
        CHECK (track.recordingSettingsOnStrip);
        CHECK (track.stripSettingsId == kRecording);
    }
    SECTION ("a dry take among them")
    {
        track.regions = { regionOf (true, kRecording), regionOf (false, kRecording) };
        CHECK_FALSE (track.sortSettings());
        CHECK_FALSE (track.settingsAside.has_value());
    }
    SECTION ("a take another track printed")
    {
        track.regions = { regionOf (true, kRecording), regionOf (true, kElsewhere) };
        CHECK_FALSE (track.sortSettings());
        CHECK_FALSE (track.settingsAside.has_value());
    }
    SECTION ("a take that does not say what printed it")
    {
        track.stripSettingsId = 0;
        track.regions = { regionOf (true, 0) };
        CHECK_FALSE (track.sortSettings());
        CHECK_FALSE (track.settingsAside.has_value());
    }
    SECTION ("no takes at all")
    {
        CHECK_FALSE (track.sortSettings());
        CHECK_FALSE (track.settingsAside.has_value());
    }
    SECTION ("a MIDI track")
    {
        track.mode = (int) Track::Mode::Midi;
        track.regions = { regionOf (true, kRecording) };
        CHECK_FALSE (track.sortSettings());
        CHECK_FALSE (track.settingsAside.has_value());
    }
    CHECK (StripSettings (track.strip).sameAs (before));
}

TEST_CASE ("The settings to record with and to mix with change places on the strip, and nothing else moves",
           "[session][strip-settings]")
{
    TwoSets t;
    auto& track = t.track;
    const StripSettings recording (track.strip);
    track.strip.faderDb = -7.0f;
    track.strip.auxSendDb[1] = -12.0f;

    CHECK_FALSE (track.putSettingsOnStrip (true));
    REQUIRE (track.putSettingsOnStrip (false));
    CHECK (StripSettings (track.strip).sameAs (StripSettings::clean()));
    CHECK (track.stripSettingsId == 0);
    CHECK (track.settingsAside->sameAs (recording));
    CHECK (track.settingsAside->id == kRecording);
    CHECK_FALSE (track.recordingSettingsOnStrip);
    CHECK_FALSE (track.putSettingsOnStrip (false));

    dialMixing (track.strip);
    track.stripSettingsId = kMixing;
    const StripSettings mixing (track.strip);

    REQUIRE (track.putSettingsOnStrip (true));
    CHECK (StripSettings (track.strip).sameAs (recording));
    CHECK (track.stripSettingsId == kRecording);
    CHECK (track.settingsAside->sameAs (mixing));
    CHECK (track.settingsAside->id == kMixing);

    CHECK_THAT (track.strip.faderDb.load(), WithinAbs (-7.0f, 1e-6f));
    CHECK_THAT (track.strip.auxSendDb[1].load(), WithinAbs (-12.0f, 1e-6f));

    Session other;
    CHECK_FALSE (other.track (0).putSettingsOnStrip (true));
    CHECK_FALSE (other.track (0).putSettingsOnStrip (false));
}

TEST_CASE ("A track is left with the settings it records with once nothing needs the others",
           "[session][strip-settings]")
{
    TwoSets t;
    auto& track = t.track;
    const StripSettings recording (track.strip);
    const bool mixingOnStrip = GENERATE (false, true);
    CAPTURE (mixingOnStrip);

    SECTION ("the takes are gone and nothing was mixed")
    {
        if (mixingOnStrip) REQUIRE (track.putSettingsOnStrip (false));
        track.regions.clear();
        CHECK (track.sortSettings() == mixingOnStrip);
        CHECK_FALSE (track.settingsAside.has_value());
        CHECK_FALSE (track.recordingSettingsOnStrip);
        CHECK (StripSettings (track.strip).sameAs (recording));
        CHECK (track.stripSettingsId == kRecording);
    }
    SECTION ("an undo brought back a dry take made with them")
    {
        if (mixingOnStrip) REQUIRE (track.putSettingsOnStrip (false));
        track.regions = { regionOf (false, kRecording) };
        CHECK (track.sortSettings() == mixingOnStrip);
        CHECK_FALSE (track.settingsAside.has_value());
        CHECK (StripSettings (track.strip).sameAs (recording));
    }
    SECTION ("the takes are gone, but the track was mixed")
    {
        t.mix();
        const StripSettings mixing (track.strip);
        if (! mixingOnStrip) REQUIRE (track.putSettingsOnStrip (true));
        track.regions.clear();
        CHECK_FALSE (track.sortSettings());
        REQUIRE (track.settingsAside.has_value());
        CHECK (StripSettings (track.strip).sameAs (mixingOnStrip ? mixing : recording));
        CHECK (track.settingsAside->sameAs (mixingOnStrip ? recording : mixing));
    }
    SECTION ("a dry take made with the mixing settings joined the printed ones")
    {
        if (mixingOnStrip) REQUIRE (track.putSettingsOnStrip (false));
        track.regions = { regionOf (true, kRecording), regionOf (false, kMixing) };
        CHECK_FALSE (track.sortSettings());
        CHECK (track.settingsAside.has_value());
    }
}

TEST_CASE ("The EQ's colour is held back only while printed takes are all that plays through the mixing settings",
           "[session][strip-settings]")
{
    TwoSets t;
    auto& track = t.track;
    const auto heldBack = [&track] { return track.strip.printedTakesOnly.load(); };
    CHECK_FALSE (heldBack());
    REQUIRE (track.putSettingsOnStrip (false));
    CHECK (heldBack());

    track.regions.push_back (regionOf (false, kMixing));
    track.sortSettings();
    CHECK_FALSE (heldBack());
    track.regions.back() = regionOf (true, kElsewhere);
    track.sortSettings();
    CHECK (heldBack());

    REQUIRE (track.putSettingsOnStrip (true));
    CHECK_FALSE (heldBack());
    REQUIRE (track.putSettingsOnStrip (false));
    CHECK (heldBack());
    track.mode = (int) Track::Mode::Midi;
    track.sortSettings();
    CHECK_FALSE (heldBack());
}

TEST_CASE ("An insert picked by hand is switched in where it was picked and stays out of the other settings",
           "[session][strip-settings]")
{
    TwoSets t;
    auto& track = t.track;
    REQUIRE_FALSE (track.strip.insertBypassed.load());

    SECTION ("picked to mix with")
    {
        REQUIRE (track.putSettingsOnStrip (false));
        track.engagePickedInsert();
        CHECK_FALSE (track.strip.insertBypassed.load());
        REQUIRE (track.putSettingsOnStrip (true));
        CHECK (track.strip.insertBypassed.load());
    }
    SECTION ("picked to record with")
    {
        track.strip.insertBypassed = true;
        track.settingsAside->insertBypassed = false;
        track.engagePickedInsert();
        CHECK_FALSE (track.strip.insertBypassed.load());
        CHECK (track.settingsAside->insertBypassed);
    }
}

TEST_CASE ("Only an armed audio track with PRINT on is set up to print", "[session][strip-settings]")
{
    Session session;
    auto& track = session.track (0);
    CHECK_FALSE (track.armedToPrint());
    track.recordArmed = true;
    CHECK_FALSE (track.armedToPrint());
    track.printEffects = true;
    CHECK (track.armedToPrint());
    track.mode = (int) Track::Mode::Stereo;
    CHECK (track.armedToPrint());

    SECTION ("a MIDI track")   { track.mode = (int) Track::Mode::Midi; }
    SECTION ("a frozen track") { track.frozen = true; }
    SECTION ("disarmed")       { track.recordArmed = false; }
    CHECK_FALSE (track.armedToPrint());
}

TEST_CASE ("Key source: the settings a track keeps aside count too", "[session][strip-settings][sidechain]")
{
    Session session;
    const auto keep = [&session] (int track, int source)
    {
        StripSettings set;
        set.compKeySource = source;
        session.track (track).settingsAside = set;
    };
    const auto keyOf = [&session] (int track) { return session.track (track).strip.compKeySource.load(); };
    const auto keyAside = [&session] (int track) { return session.track (track).settingsAside->compKeySource; };

    SECTION ("a loop that would close with them on the strip is refused")
    {
        keep (1, 2);
        CHECK_FALSE (session.canKeyTrackFrom (2, 1));
        CHECK_FALSE (session.setTrackKeySource (2, 1));
        REQUIRE (session.setTrackKeySource (3, 1));
        CHECK_FALSE (session.canKeyTrackFrom (2, 3));
        CHECK (session.canKeyTrackFrom (2, 5));
        CHECK (session.canKeyTrackFrom (1, 5));
        CHECK_FALSE (session.canKeyTrackFrom (1, 3));
    }
    SECTION ("a loop a file closes through them falls back to the strip's own input")
    {
        keep (1, 2);
        session.track (2).strip.compKeySource = 1;
        keep (4, 99);
        keep (5, 0);
        CHECK (session.repairKeySources() == 3);
        CHECK (keyAside (1) == kNone);
        CHECK (keyOf (2) == kNone);
        CHECK (keyAside (4) == kNone);
        CHECK (keyAside (5) == 0);
        CHECK (session.repairKeySources() == 0);
    }
    SECTION ("they follow their source through a move")
    {
        keep (5, 2);
        const auto plan = planBlockMove ({ 2 }, 10);
        REQUIRE (session.permuteTracks (plan));
        REQUIRE (session.track (plan.oldToNew[5]).settingsAside.has_value());
        CHECK (keyAside (plan.oldToNew[5]) == 9);
    }
}

TEST_CASE ("A session file holds both sets of a track's settings, whichever is on the strip",
           "[session][strip-settings][serializer]")
{
    TwoSets t;
    auto& track = t.track;
    t.mix();
    track.stripSettingsId = kMixing;
    const StripSettings mixing (track.strip);
    const auto recording = *track.settingsAside;
    const auto mixingOnStrip = saved (t.session);

    REQUIRE (track.putSettingsOnStrip (true));
    track.takesAroundStrip = true;
    CHECK (saved (t.session) == mixingOnStrip);

    const auto& object = mixingOnStrip["tracks"][2];
    CHECK (object["strip_settings_id"].get<StripSettingsId>() == kMixing);
    CHECK (object["recording_settings"]["strip_settings_id"].get<StripSettingsId>() == kRecording);
    CHECK_FALSE (mixingOnStrip["tracks"][3].contains ("recording_settings"));

    // A live session: what its tracks held goes.
    Session loaded;
    loaded.track (3).settingsAside = recording;
    loaded.track (3).recordingSettingsOnStrip = true;
    loaded.track (3).takesAroundStrip = true;
    loaded.track (2).recordingSettingsOnStrip = true;
    REQUIRE (load (loaded, mixingOnStrip));

    const auto& read = loaded.track (2);
    CHECK (StripSettings (read.strip).sameAs (mixing));
    CHECK (read.stripSettingsId == kMixing);
    REQUIRE (read.settingsAside.has_value());
    CHECK (read.settingsAside->sameAs (recording));
    CHECK (read.settingsAside->id == kRecording);
    CHECK_FALSE (read.recordingSettingsOnStrip);
    CHECK_FALSE (loaded.track (3).settingsAside.has_value());
    CHECK_FALSE (loaded.track (3).recordingSettingsOnStrip);
    CHECK_FALSE (loaded.track (3).takesAroundStrip);
    CHECK (saved (loaded)["tracks"][2] == object);
}

TEST_CASE ("Recording settings a file cuts short or damages load as a new strip's",
           "[session][strip-settings][serializer]")
{
    TwoSets t;
    t.mix();
    auto root = saved (t.session);
    auto& object = root["tracks"][2]["recording_settings"];

    SECTION ("most of it missing")
    {
        object = nlohmann::json::parse (R"({ "strip_settings_id": 41, "eq": { "lf": { "gain": 6.0 } } })");
        Session loaded;
        REQUIRE (load (loaded, root));
        REQUIRE (loaded.track (2).settingsAside.has_value());
        StripSettings expected;
        expected.lfGainDb = 6.0f;
        CHECK (loaded.track (2).settingsAside->sameAs (expected));
        CHECK (loaded.track (2).settingsAside->id == kRecording);
    }
    SECTION ("a value out of its range")
    {
        object["eq"]["lf"]["gain"] = 400.0;
        object["comp"]["key_source"] = 2;
        Session loaded;
        REQUIRE (load (loaded, root));
        REQUIRE (loaded.track (2).settingsAside.has_value());
        CHECK_THAT (loaded.track (2).settingsAside->lfGainDb, WithinAbs (ChannelStripParams::kBandGainMax, 1e-6f));
        CHECK (loaded.track (2).settingsAside->compKeySource == kNone);
    }
    SECTION ("not an object")
    {
        object = 5;
        Session loaded;
        REQUIRE (load (loaded, root));
        CHECK_FALSE (loaded.track (2).settingsAside.has_value());
    }
}
