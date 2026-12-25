#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/MidiReplace.h"

#include <algorithm>
#include <cstdlib>
#include <optional>

using namespace duskstudio;
using Catch::Matchers::WithinAbs;

namespace
{
// At 960 Hz and 120 BPM a tick is one sample.
constexpr double kRate = 960.0;
constexpr float kBpm = 120.0f;
constexpr int kBend = 128, kProgram = 129;

MidiCc control (int number, int value, std::int64_t atTick)
{
    MidiCc c;
    c.kind = number == kBend ? MidiCc::Kind::PitchBend
           : number == kProgram ? MidiCc::Kind::ProgramChange : MidiCc::Kind::ControlChange;
    c.controller = number < kBend ? number : 0;
    c.value = value;
    c.atTick = atTick;
    return c;
}

MidiRegion region (std::int64_t start, std::int64_t length, std::vector<MidiNote> notes, std::vector<MidiCc> controls = {})
{
    MidiRegion r;
    r.timelineStart = start;
    r.lengthInSamples = length;
    r.lengthInTicks = length;
    r.notes = std::move (notes);
    r.ccs = std::move (controls);
    return r;
}

void place (std::vector<MidiRegion>& regions, MidiRegion take)
{
    const auto covered = take.lengthInSamples;
    placeMidiTake (regions, std::move (take), covered, 8, nullptr, kRate, kBpm);
}

// The value a lane is set to on `tick`, the last one where there are several.
std::optional<int> setAt (const std::vector<MidiCc>& controls, int number, std::int64_t tick)
{
    const auto lane = control (number, 0, 0).laneKey();
    std::optional<int> value;
    for (const auto& c : controls)
        if (c.laneKey() == lane && c.atTick == tick) value = c.value;
    return value;
}

int eventsOf (const std::vector<MidiCc>& controls, int number)
{
    const auto lane = control (number, 0, 0).laneKey();
    return (int) std::count_if (controls.begin(), controls.end(), [lane] (const MidiCc& c) { return c.laneKey() == lane; });
}
} // namespace

TEST_CASE ("A MIDI take inside a longer region keeps the notes before and after it", "[recording][midi][replace]")
{
    auto old = region (100, 800, { { 1, 60, 90, 50, 100 }, { 1, 62, 91, 250, 100 }, { 1, 64, 92, 600, 100 },
                                   { 1, 65, 93, 100, 600 } });
    old.label = "Lead";
    old.muted = old.locked = true;
    old.provenance = { 7, 0, false };
    std::vector<MidiRegion> regions { old };
    place (regions, region (300, 300, { { 1, 72, 100, 10, 20 } }));

    REQUIRE (regions.size() == 3);
    const auto& before = regions[0];
    const auto& after = regions[1];
    const auto& take = regions[2];
    CHECK (before.timelineStart == 100);
    CHECK (before.lengthInSamples == 200);
    CHECK (before.lengthInTicks == 200);
    CHECK (before.notes == std::vector<MidiNote> { { 1, 60, 90, 50, 100 }, { 1, 65, 93, 100, 100 } });
    CHECK (after.timelineStart == 600);
    CHECK (after.lengthInSamples == 300);
    CHECK (after.lengthInTicks == 300);
    CHECK (after.notes == std::vector<MidiNote> { { 1, 64, 92, 100, 100 }, { 1, 65, 93, 0, 200 } });
    for (const auto* part : { &before, &after })
    {
        CHECK (part->label == "Lead");
        CHECK ((part->muted && part->locked));
        CHECK (part->provenance.capturedAtMs == 7);
        CHECK (part->previousTakes.empty());
    }

    CHECK (take.timelineStart == 300);
    CHECK (take.notes == std::vector<MidiNote> { { 1, 72, 100, 10, 20 } });
    REQUIRE (take.previousTakes.size() == 1);
    CHECK (take.previousTakes[0].lengthInTicks == 300);
    CHECK (take.previousTakes[0].provenance.capturedAtMs == 7);
    CHECK (take.previousTakes[0].notes == std::vector<MidiNote> { { 1, 62, 91, 50, 100 }, { 1, 65, 93, 0, 300 } });
}

TEST_CASE ("A MIDI take over one end of a region cuts only that end off", "[recording][midi][replace]")
{
    const auto old = region (100, 800, { { 1, 60, 90, 50, 100 }, { 1, 64, 92, 600, 150 } });
    std::vector<MidiRegion> regions { old };

    SECTION ("the start")
    {
        place (regions, region (50, 250, { { 1, 72, 100, 0, 20 } }));
        REQUIRE (regions.size() == 2);
        CHECK (regions[0].timelineStart == 300);
        CHECK (regions[0].lengthInSamples == 600);
        CHECK (regions[0].notes == std::vector<MidiNote> { { 1, 64, 92, 400, 150 } });
        REQUIRE (regions[1].previousTakes.size() == 1);
        CHECK (regions[1].previousTakes[0].lengthInTicks == 250);
        CHECK (regions[1].previousTakes[0].notes == std::vector<MidiNote> { { 1, 60, 90, 100, 100 } });
    }
    SECTION ("the end")
    {
        place (regions, region (650, 400, { { 1, 72, 100, 0, 20 } }));
        REQUIRE (regions.size() == 2);
        CHECK (regions[0].timelineStart == 100);
        CHECK (regions[0].lengthInSamples == 550);
        CHECK (regions[0].notes == std::vector<MidiNote> { { 1, 60, 90, 50, 100 } });
        REQUIRE (regions[1].previousTakes.size() == 1);
        CHECK (regions[1].previousTakes[0].lengthInTicks == 400);
        CHECK (regions[1].previousTakes[0].notes == std::vector<MidiNote> { { 1, 64, 92, 50, 150 } });
    }
}

TEST_CASE ("Controllers held across a MIDI punch end at it and are back after it", "[recording][midi][replace][cc]")
{
    std::vector<MidiRegion> regions { region (0, 800, { { 1, 60, 90, 0, 100 }, { 1, 64, 92, 600, 100 } },
        { control (kProgram, 5, 0), control (7, 90, 10), control (kBend, 12000, 50), control (64, 127, 100),
          control (1, 40, 150), control (1, 0, 180), control (74, 33, 300), control (64, 0, 700) }) };
    place (regions, region (200, 300, { { 1, 72, 100, 0, 20 } }, { control (1, 90, 20), control (11, 50, 30), control (10, 12, 40) }));

    REQUIRE (regions.size() == 3);
    const auto& before = regions[0].ccs;
    CHECK (setAt (before, 64, 199) == 0);
    CHECK (setAt (before, kBend, 199) == 8192);
    CHECK (eventsOf (before, 1) == 2);
    CHECK (eventsOf (before, 7) == 1);
    CHECK (eventsOf (before, kProgram) == 1);

    const auto& after = regions[1].ccs;
    CHECK (setAt (after, 64, 0) == 127);
    CHECK (setAt (after, kBend, 0) == 12000);
    CHECK (setAt (after, 7, 0) == 90);
    CHECK (setAt (after, kProgram, 0) == 5);
    CHECK (setAt (after, 74, 0) == 33);
    CHECK (setAt (after, 1, 0) == 0);
    CHECK (setAt (after, 64, 200) == 0);
    CHECK (eventsOf (after, 11) == 0);

    const auto& take = regions[2];
    CHECK (setAt (take.ccs, 1, 299) == 0);
    CHECK (setAt (take.ccs, 11, 299) == 127);
    CHECK (eventsOf (take.ccs, 10) == 1);

    REQUIRE (take.previousTakes.size() == 1);
    const auto& covered = take.previousTakes[0].ccs;
    CHECK (setAt (covered, 64, 0) == 127);
    CHECK (setAt (covered, kBend, 0) == 12000);
    CHECK (setAt (covered, 74, 100) == 33);
    CHECK (setAt (covered, 64, 299) == 0);
}

TEST_CASE ("A controller set or reset at the punch-out is not put back over it", "[recording][midi][replace][cc]")
{
    std::vector<MidiRegion> regions { region (0, 800, { { 1, 64, 92, 600, 100 } },
        { control (64, 127, 10), control (1, 70, 10), control (121, 0, 50), control (11, 40, 100), control (11, 90, 500) }) };
    place (regions, region (200, 300, { { 1, 72, 100, 0, 20 } }));

    REQUIRE (regions.size() == 3);
    const auto& after = regions[1].ccs;
    CHECK (eventsOf (after, 64) == 0);
    CHECK (eventsOf (after, 1) == 0);
    CHECK (eventsOf (after, 121) == 0);
    CHECK (eventsOf (after, 11) == 1);
    CHECK (setAt (after, 11, 0) == 90);
}

TEST_CASE ("A MIDI take over whole regions keeps each as a take where it played", "[recording][midi][replace]")
{
    std::vector<MidiRegion> regions { region (100, 50, {}), region (200, 100, { { 1, 60, 90, 10, 30 } }),
                                      region (900, 100, { { 1, 61, 90, 0, 10 } }) };
    regions[1].provenance = { 4, 0, false };
    MidiTakeRef deeper;
    deeper.lengthInTicks = 80;
    deeper.notes.push_back ({ 1, 59, 80, 70, 10 });
    regions[1].previousTakes.push_back (deeper);
    place (regions, region (50, 400, { { 1, 72, 100, 0, 20 } }, { control (1, 90, 20) }));

    REQUIRE (regions.size() == 2);
    CHECK (regions[0].timelineStart == 900);
    const auto& take = regions[1];
    CHECK (eventsOf (take.ccs, 1) == 1);
    REQUIRE (take.previousTakes.size() == 3);
    for (const auto& earlier : take.previousTakes) CHECK (earlier.lengthInTicks == 400);
    CHECK (take.previousTakes[0].notes.empty());
    CHECK (take.previousTakes[1].provenance.capturedAtMs == 4);
    CHECK (take.previousTakes[1].notes == std::vector<MidiNote> { { 1, 60, 90, 160, 30 } });
    CHECK (take.previousTakes[2].notes == std::vector<MidiNote> { { 1, 59, 80, 220, 10 } });
}

TEST_CASE ("The rest of a region where nothing plays goes with the part a take covers", "[recording][midi][replace]")
{
    std::vector<MidiRegion> regions { region (0, 800, { { 1, 60, 90, 0, 100 } }, { control (7, 90, 10) }) };
    place (regions, region (0, 700, { { 1, 72, 100, 0, 20 } }, { control (1, 90, 20) }));

    REQUIRE (regions.size() == 1);
    CHECK (eventsOf (regions[0].ccs, 1) == 1);
    REQUIRE (regions[0].previousTakes.size() == 1);
    CHECK (regions[0].previousTakes[0].notes.size() == 1);
}

TEST_CASE ("Earlier takes are cut with their region, and the new one keeps the newest", "[recording][midi][replace]")
{
    auto old = region (0, 800, { { 1, 60, 90, 0, 800 } });
    for (int i = 0; i < 8; ++i)
    {
        MidiTakeRef take;
        take.lengthInTicks = i == 0 ? 250 : 800;
        take.notes.push_back ({ 1, 40 + i, 80, 0, take.lengthInTicks });
        old.previousTakes.push_back (take);
    }
    std::vector<MidiRegion> regions { old };
    auto take = region (200, 300, { { 1, 72, 100, 0, 20 } });
    take.previousTakes.push_back (makeMidiTakeRef (take));
    place (regions, take);

    REQUIRE (regions.size() == 3);
    CHECK (regions[0].previousTakes.size() == 8);
    CHECK (regions[0].previousTakes[0].notes == std::vector<MidiNote> { { 1, 40, 80, 0, 200 } });
    REQUIRE (regions[1].previousTakes.size() == 7);
    CHECK (regions[1].previousTakes[0].notes == std::vector<MidiNote> { { 1, 41, 80, 0, 300 } });
    const auto& earlier = regions[2].previousTakes;
    REQUIRE (earlier.size() == 8);
    CHECK (earlier[0].notes.front().noteNumber == 72);
    CHECK (earlier[1].notes == std::vector<MidiNote> { { 1, 60, 90, 0, 300 } });
    CHECK (earlier[2].notes == std::vector<MidiNote> { { 1, 40, 80, 0, 50 } });
    CHECK (earlier[7].notes.front().noteNumber == 45);
}

TEST_CASE ("A MIDI punch leaves the notes around it on their beats", "[recording][midi][replace][tempo]")
{
    static constexpr double kSampleRate = 48000.0;
    TempoMap changes;
    changes.setPoints ({ { 0, 97.3f }, { 151000, 141.7f }, { 260000, 66.6f } });
    for (const bool mapped : { false, true })
    {
        const TempoMap* map = mapped ? &changes : nullptr;
        const auto sampleOf = [&] (std::int64_t tick)
        { return mapped ? changes.ticksToSamples (tick, kSampleRate) : ticksToSamples (tick, kSampleRate, 97.3f); };
        static constexpr std::int64_t kBeat = kMidiTicksPerQuarter, kBeats = 16, kFirst = 5, kLast = 9;

        MidiRegion old;
        old.timelineStart = sampleOf (kBeat);
        old.lengthInTicks = kBeats * kBeat;
        old.lengthInSamples = sampleOf ((kBeats + 1) * kBeat) - old.timelineStart;
        for (int beat = 0; beat < (int) kBeats; ++beat)
            old.notes.push_back ({ 1, 40 + beat, 90, beat * kBeat, kBeat });
        std::vector<MidiRegion> regions { old };

        MidiRegion take;
        take.timelineStart = sampleOf ((kFirst + 1) * kBeat);
        take.lengthInTicks = (kLast - kFirst) * kBeat;
        take.lengthInSamples = sampleOf ((kLast + 1) * kBeat) - take.timelineStart;
        take.notes.push_back ({ 1, 90, 100, 0, kBeat });
        placeMidiTake (regions, take, take.lengthInSamples, 8, map, kSampleRate, 97.3f);

        INFO ((mapped ? "with a tempo map" : "at one tempo"));
        REQUIRE (regions.size() == 3);
        const auto check = [&] (const MidiRegion& part, std::size_t firstBeat, std::size_t count)
        {
            REQUIRE (part.notes.size() == count);
            const auto start = mapped ? changes.samplesToTicks (part.timelineStart, kSampleRate) : 0;
            for (std::size_t i = 0; i < count; ++i)
            {
                const auto& note = part.notes[i];
                CHECK (note.noteNumber == 40 + (int) (firstBeat + i));
                CHECK (note.lengthInTicks == kBeat);
                const auto at = mapped ? changes.ticksToSamples (start + note.startTick, kSampleRate)
                                       : part.timelineStart + ticksToSamples (note.startTick, kSampleRate, 97.3f);
                CHECK_THAT ((double) at, WithinAbs ((double) sampleOf ((std::int64_t) (firstBeat + i + 1) * kBeat), 1.0));
            }
        };
        check (regions[0], 0, kFirst);
        check (regions[1], kLast, kBeats - kLast);
        CHECK (regions[0].timelineStart + regions[0].lengthInSamples == take.timelineStart);
        CHECK (regions[1].timelineStart == take.timelineStart + take.lengthInSamples);
        CHECK (regions[1].timelineStart + regions[1].lengthInSamples == old.timelineStart + old.lengthInSamples);
        REQUIRE (regions[2].previousTakes.size() == 1);
        CHECK (regions[2].previousTakes[0].notes.size() == kLast - kFirst);
        CHECK (regions[2].previousTakes[0].notes.front().startTick == 0);
    }
}

TEST_CASE ("An earlier take longer than its region keeps its end under a new take", "[recording][midi][replace]")
{
    auto old = region (100, 300, { { 1, 60, 90, 0, 50 } });
    MidiTakeRef longer;
    longer.lengthInTicks = 800;
    longer.notes = { { 1, 40, 80, 20, 30 }, { 1, 41, 80, 600, 50 } };
    longer.ccs = { control (1, 90, 700) };
    old.previousTakes.push_back (longer);
    std::vector<MidiRegion> regions { old };

    SECTION ("the whole region is recorded over")
    {
        place (regions, region (100, 300, { { 1, 72, 100, 0, 20 } }));
        REQUIRE (regions.size() == 1);
        REQUIRE (regions[0].previousTakes.size() == 2);
        CHECK (regions[0].previousTakes[0].lengthInTicks == 300);
        CHECK (regions[0].previousTakes[1].lengthInTicks == 800);
        CHECK (regions[0].previousTakes[1].notes == longer.notes);
        CHECK (setAt (regions[0].previousTakes[1].ccs, 1, 700) == 90);
    }
    SECTION ("its last part is recorded over")
    {
        place (regions, region (200, 300, { { 1, 72, 100, 0, 20 } }));
        REQUIRE (regions.size() == 2);
        CHECK (regions[0].previousTakes[0].notes == std::vector<MidiNote> { { 1, 40, 80, 20, 30 } });
        const auto& earlier = regions[1].previousTakes;
        REQUIRE (earlier.size() == 1);
        CHECK (earlier[0].lengthInTicks == 700);
        CHECK (earlier[0].notes == std::vector<MidiNote> { { 1, 41, 80, 500, 50 } });
    }
    SECTION ("the region goes on after the take")
    {
        place (regions, region (100, 200, { { 1, 72, 100, 0, 20 } }));
        REQUIRE (regions.size() == 2);
        CHECK (regions[0].timelineStart == 300);
        CHECK (regions[0].previousTakes[0].notes == std::vector<MidiNote> { { 1, 41, 80, 400, 50 } });
        const auto& earlier = regions[1].previousTakes;
        REQUIRE (earlier.size() == 2);
        CHECK (earlier[1].lengthInTicks == 200);
        CHECK (earlier[1].notes == std::vector<MidiNote> { { 1, 40, 80, 20, 30 } });
    }
}

// At 48 kHz and 120 BPM a tick is 50 samples, and a take can start and end on
// any of them.
TEST_CASE ("No event at the edge of a MIDI take is lost wherever in a tick the take falls", "[recording][midi][replace]")
{
    static constexpr double kSampleRate = 48000.0;
    static constexpr std::int64_t kTick = 50, kFirst = 480, kLast = 680, kLength = 960;
    TempoMap constant, changes;
    constant.setPoints ({ { 0, kBpm } });
    changes.setPoints ({ { 0, kBpm }, { 26000, 97.3f }, { 32000, 151.0f } });

    MidiRegion old = region (0, kLength, {});
    MidiTakeRef earlier;
    earlier.lengthInTicks = kLength;
    for (std::int64_t tick = 0; tick < kLength; ++tick)
        if (std::abs (tick - kFirst) < 4 || std::abs (tick - kLast) < 4)
        {
            const auto key = (int) (tick % 128);
            old.notes.push_back ({ 1, key, 90, tick, 1 });
            earlier.notes.push_back ({ 1, key, 80, tick, 1 });
            old.ccs.push_back (control (20 + key % 8, key, tick));
        }
    old.previousTakes.push_back (earlier);

    for (const TempoMap* map : { (const TempoMap*) nullptr, (const TempoMap*) &constant, (const TempoMap*) &changes })
    {
        const auto sampleOf = [&] (std::int64_t tick)
        { return map != nullptr ? map->ticksToSamples (tick, kSampleRate) : ticksToSamples (tick, kSampleRate, kBpm); };
        old.lengthInSamples = sampleOf (kLength);
        for (std::int64_t startsIn = 0; startsIn < kTick; startsIn += 5)
            for (std::int64_t endsIn = 0; endsIn < kTick; endsIn += 5)
            {
                MidiRegion take;
                take.timelineStart = sampleOf (kFirst) + startsIn;
                take.lengthInSamples = sampleOf (kLast) + endsIn - take.timelineStart;
                take.lengthInTicks = map != nullptr
                    ? map->samplesToTicks (sampleOf (kLast) + endsIn, kSampleRate) - map->samplesToTicks (take.timelineStart, kSampleRate)
                    : samplesToTicks (take.lengthInSamples, kSampleRate, kBpm);
                take.notes.push_back ({ 1, 1, 100, 0, 1 });
                std::vector<MidiRegion> regions { old };
                placeMidiTake (regions, take, take.lengthInSamples, 8, map, kSampleRate, kBpm);

                INFO ("start + " << startsIn << ", end + " << endsIn << (map == nullptr ? "" : map == &constant ? ", one tempo" : ", tempo changes"));
                REQUIRE (regions.size() == 3);
                const auto& history = regions[2].previousTakes;
                REQUIRE (history.size() == 2);
                const auto notesIn = [] (const MidiTakeRef& t)
                {
                    for (const auto& note : t.notes)
                        CHECK ((note.startTick >= 0 && note.lengthInTicks == 1 && note.startTick < t.lengthInTicks));
                    return t.notes.size();
                };
                CHECK (notesIn (makeMidiTakeRef (regions[0])) + notesIn (makeMidiTakeRef (regions[1]))
                       + notesIn (history[0]) == old.notes.size());
                CHECK (notesIn (regions[0].previousTakes.at (0)) + notesIn (regions[1].previousTakes.at (0))
                       + notesIn (history[1]) == earlier.notes.size());
            }
    }
}

// Tick 0 of a region is played to the nearest tick of the tempo map, which can be
// after the region's own start and the end of the take over it.
TEST_CASE ("An earlier take keeps its end when a take covers none of its region's ticks", "[recording][midi][replace][tempo]")
{
    static constexpr double kSampleRate = 48000.0;
    static constexpr std::int64_t kTick = 50, kOnTick = 48000;
    TempoMap map;
    map.setPoints ({ { 0, kBpm } });
    for (std::int64_t startsIn = 0; startsIn < kTick; ++startsIn)
        for (std::int64_t covered = 1; covered < 2 * kTick; ++covered)
        {
            auto old = region (kOnTick + startsIn, 300, { { 1, 60, 90, 20, 10 } });
            old.lengthInSamples = 300 * kTick;
            MidiTakeRef earlier;
            earlier.lengthInTicks = 800;
            earlier.notes.push_back ({ 1, 41, 80, 600, 50 });
            old.previousTakes.push_back (earlier);

            const auto end = old.timelineStart + covered;
            auto take = region (0, map.samplesToTicks (end, kSampleRate), { { 1, 72, 90, 10, 20 } });
            take.lengthInSamples = end;
            std::vector<MidiRegion> regions { old };
            placeMidiTake (regions, take, end, 8, &map, kSampleRate, kBpm);

            int found = 0;
            for (const auto& placed : regions)
                for (const auto& before : placed.previousTakes)
                    found += (int) std::count_if (before.notes.begin(), before.notes.end(),
                                                  [] (const MidiNote& note) { return note.noteNumber == 41; });
            INFO ("start + " << startsIn << ", covered " << covered);
            CHECK (found == 1);
        }
}
