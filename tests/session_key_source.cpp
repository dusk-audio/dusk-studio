#include <catch2/catch_test_macros.hpp>

#include "TestTempDirectory.h"
#include "session/Session.h"
#include "session/SessionSerializer.h"
#include "session/TrackMove.h"

#include <juce_core/juce_core.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace duskstudio;

// A strip or bus compressor keyed from another track (the external
// sidechain): the session API the console's chooser calls refuses a loop, and
// the choice is saved, survives a move of either track and falls back to the
// compressor's own input when its source goes.
namespace
{
constexpr int kNone = ChannelStripParams::kNoKeySource;

int keyOf (const Session& s, int track) { return s.track (track).strip.compKeySource.load(); }
int busKeyOf (const Session& s, int bus) { return s.bus (bus).strip.compKeySource.load(); }

std::string readText (const std::filesystem::path& path)
{
    std::ifstream in (path, std::ios::binary);
    return { std::istreambuf_iterator<char> (in), std::istreambuf_iterator<char>() };
}

void writeText (const std::filesystem::path& path, const std::string& text)
{
    std::ofstream out (path, std::ios::binary | std::ios::trunc);
    out << text;
}
} // namespace

TEST_CASE ("Key source: a loop cannot be made, directly or down a chain", "[session][sidechain]")
{
    Session s;
    CHECK_FALSE (s.setTrackKeySource (3, 3));
    CHECK_FALSE (s.setTrackKeySource (3, Session::kNumTracks));
    CHECK_FALSE (s.setTrackKeySource (3, -2));
    CHECK_FALSE (s.setTrackKeySource (-1, 2));
    CHECK_FALSE (s.setTrackKeySource (Session::kNumTracks, 2));
    CHECK (keyOf (s, 3) == kNone);

    REQUIRE (s.setTrackKeySource (1, 0));
    CHECK_FALSE (s.canKeyTrackFrom (0, 1));
    CHECK_FALSE (s.setTrackKeySource (0, 1));
    CHECK (keyOf (s, 0) == kNone);

    // 0 keys 1 keys 2 keys 3: none of them may take its key from below it.
    REQUIRE (s.setTrackKeySource (2, 1));
    REQUIRE (s.setTrackKeySource (3, 2));
    for (int downstream : { 1, 2, 3 })
    {
        CAPTURE (downstream);
        CHECK_FALSE (s.canKeyTrackFrom (0, downstream));
        CHECK_FALSE (s.setTrackKeySource (0, downstream));
    }
    CHECK_FALSE (s.setTrackKeySource (1, 3));
    CHECK (keyOf (s, 0) == kNone);
    CHECK (keyOf (s, 1) == 0);

    // Branches and other chains are no loops.
    CHECK (s.setTrackKeySource (4, 1));
    CHECK (s.setTrackKeySource (5, 3));
    CHECK (s.setTrackKeySource (0, 7));
    CHECK (s.canKeyTrackFrom (7, 8));
    CHECK_FALSE (s.canKeyTrackFrom (7, 5));

    // Back to its own input is always allowed, and frees the chain.
    CHECK (s.setTrackKeySource (1, kNone));
    CHECK (s.setTrackKeySource (0, 3));

    // A bus keys from any track; there is no loop through a bus.
    CHECK (s.setBusKeySource (0, 0));
    CHECK (s.setBusKeySource (3, Session::kNumTracks - 1));
    CHECK_FALSE (s.setBusKeySource (1, Session::kNumTracks));
    CHECK_FALSE (s.setBusKeySource (Session::kNumBuses, 0));
    CHECK (busKeyOf (s, 1) == kNone);
    CHECK (s.setBusKeySource (0, kNone));
    CHECK (busKeyOf (s, 0) == kNone);
}

TEST_CASE ("Key source: saved and loaded, and recovered from an autosave", "[session][sidechain][serializer]")
{
    test::TempDirectory dir ("dusk-key-source-");
    Session a;
    REQUIRE (a.setTrackKeySource (4, 0));
    REQUIRE (a.setTrackKeySource (9, 4));
    REQUIRE (a.setBusKeySource (2, 9));
    a.track (4).strip.compKeyListen.store (true);
    a.bus (2).strip.compKeyListen.store (true);

    const auto expectKeys = [] (const Session& s)
    {
        CHECK (keyOf (s, 4) == 0);
        CHECK (keyOf (s, 9) == 4);
        CHECK (busKeyOf (s, 2) == 9);
        CHECK (s.track (4).strip.compKeyListen.load());
        CHECK_FALSE (s.track (9).strip.compKeyListen.load());
        CHECK (s.bus (2).strip.compKeyListen.load());
        for (int t = 0; t < Session::kNumTracks; ++t)
            if (t != 4 && t != 9) CHECK (keyOf (s, t) == kNone);
        for (int b = 0; b < Session::kNumBuses; ++b)
            if (b != 2) CHECK (busKeyOf (s, b) == kNone);
    };

    SECTION ("save and load")
    {
        const auto target = dir.path() / "session.json";
        REQUIRE (SessionSerializer::save (a, target));
        Session b;
        // Loading takes over a live session: what it held goes.
        REQUIRE (b.setTrackKeySource (1, 2));
        REQUIRE (b.setBusKeySource (0, 5));
        b.track (1).strip.compKeyListen.store (true);
        REQUIRE (SessionSerializer::load (b, target));
        expectKeys (b);
        CHECK_FALSE (b.track (1).strip.compKeyListen.load());
    }
    SECTION ("an autosave written and recovered")
    {
        const auto autosave = dir.path() / "session.json.autosave";
        REQUIRE (SessionSerializer::writeAtomic (juce::File (juce::String (autosave.u8string())),
                                                 SessionSerializer::serialize (a)));
        Session b;
        REQUIRE (SessionSerializer::load (b, autosave));
        expectKeys (b);
    }
}

TEST_CASE ("Key source: a session saved before it loads every compressor keyed from itself",
           "[session][sidechain][serializer]")
{
    test::TempDirectory dir ("dusk-key-source-old-");
    const auto target = dir.path() / "session.json";
    {
        Session plain;
        REQUIRE (SessionSerializer::save (plain, target));
    }
    auto text = readText (target);
    // The older file has neither key anywhere.
    for (const std::string key : { "\"key_source\"", "\"key_listen\"" })
        for (auto at = text.find (key); at != std::string::npos; at = text.find (key))
        {
            const auto end = text.find_first_of (",}", at);
            REQUIRE (end != std::string::npos);
            text.erase (at, end - at + (text[end] == ',' ? 1 : 0));
        }
    REQUIRE (text.find ("key_source") == std::string::npos);
    writeText (target, text);

    Session live;
    REQUIRE (live.setTrackKeySource (6, 2));
    REQUIRE (live.setBusKeySource (1, 6));
    live.track (6).strip.compKeyListen.store (true);
    live.bus (1).strip.compKeyListen.store (true);
    REQUIRE (SessionSerializer::load (live, target));
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        CHECK (keyOf (live, t) == kNone);
        CHECK_FALSE (live.track (t).strip.compKeyListen.load());
    }
    for (int b = 0; b < Session::kNumBuses; ++b)
    {
        CHECK (busKeyOf (live, b) == kNone);
        CHECK_FALSE (live.bus (b).strip.compKeyListen.load());
    }
}

TEST_CASE ("Key source: a file's bad sources and loops load as none", "[session][sidechain][serializer]")
{
    test::TempDirectory dir ("dusk-key-source-bad-");
    const auto target = dir.path() / "session.json";
    {
        Session s;
        REQUIRE (s.setTrackKeySource (10, 11));
        REQUIRE (s.setTrackKeySource (12, 10));
        REQUIRE (SessionSerializer::save (s, target));
    }
    // Hand edits: a source past the tracks, a track keyed from itself, a
    // fraction, and 11 keyed from 12, which closes 10 -> 11 -> 12 -> 10.
    auto text = readText (target);
    int slot = 0;
    std::size_t at = 0;
    while ((at = text.find ("\"key_source\"", at)) != std::string::npos)
    {
        const auto colon = text.find (':', at);
        const auto end = text.find_first_of (",}", colon);
        std::string value;
        switch (slot)
        {
            case 0:  value = "99"; break;
            case 1:  value = "1"; break;
            case 2:  value = "1.5"; break;
            case 11: value = "12"; break;
            default: value = ""; break;
        }
        if (! value.empty())
            text.replace (colon + 1, end - colon - 1, value);
        at = colon;
        ++slot;
    }
    REQUIRE (slot >= Session::kNumTracks);
    writeText (target, text);

    Session s;
    REQUIRE (SessionSerializer::load (s, target));
    CHECK (keyOf (s, 0) == kNone);
    CHECK (keyOf (s, 1) == kNone);
    CHECK (keyOf (s, 2) == kNone);
    CHECK (keyOf (s, 10) == kNone);
    CHECK (keyOf (s, 11) == kNone);
    CHECK (keyOf (s, 12) == kNone);
    for (int t = 0; t < Session::kNumTracks; ++t)
        CHECK (keyOf (s, t) == kNone);
}

TEST_CASE ("Key source: follows its tracks through a move, and goes with a deleted source",
           "[session][sidechain]")
{
    Session s;
    REQUIRE (s.setTrackKeySource (5, 2));   // a keyed strip and its source
    REQUIRE (s.setTrackKeySource (7, 5));   // down a chain
    REQUIRE (s.setBusKeySource (1, 2));
    s.track (5).strip.compKeyListen.store (true);

    SECTION ("the source moves")
    {
        // Track 2 to slot 9: the tracks from 3 to 9 close up by one.
        const auto plan = planBlockMove ({ 2 }, 10);
        REQUIRE (s.permuteTracks (plan));
        CHECK (keyOf (s, plan.oldToNew[5]) == 9);
        CHECK (keyOf (s, plan.oldToNew[7]) == plan.oldToNew[5]);
        CHECK (busKeyOf (s, 1) == 9);
        CHECK (s.track (plan.oldToNew[5]).strip.compKeyListen.load());
        CHECK (keyOf (s, 9) == kNone);
    }
    SECTION ("the keyed strip moves")
    {
        const auto plan = planBlockMove ({ 5 }, 0);
        REQUIRE (s.permuteTracks (plan));
        CHECK (keyOf (s, 0) == plan.oldToNew[2]);
        CHECK (keyOf (s, plan.oldToNew[7]) == 0);
        CHECK (s.track (0).strip.compKeyListen.load());
        // Undone, everything is where it was.
        REQUIRE (s.permuteTracks (invertTrackMove (plan)));
        CHECK (keyOf (s, 5) == 2);
        CHECK (keyOf (s, 7) == 5);
        CHECK (busKeyOf (s, 1) == 2);
    }
    SECTION ("the source is deleted")
    {
        s.dropKeySource (2);
        CHECK (keyOf (s, 5) == kNone);
        CHECK (keyOf (s, 7) == 5);
        CHECK (busKeyOf (s, 1) == kNone);
        s.dropKeySource (5);
        CHECK (keyOf (s, 7) == kNone);
    }
}
