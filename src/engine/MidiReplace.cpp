#include "MidiReplace.h"

#include "MidiTimelineSchedule.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <utility>

namespace duskstudio
{
namespace
{
using midischedule::RegionClock;

// Where a controller rests, for the ones Reset All Controllers returns.
std::optional<int> restingValue (const MidiCc& control) noexcept
{
    switch (control.kind)
    {
        case MidiCc::Kind::PitchBend:       return 8192;
        case MidiCc::Kind::ChannelPressure:
        case MidiCc::Kind::PolyPressure:    return 0;
        case MidiCc::Kind::ProgramChange:   return std::nullopt;
        case MidiCc::Kind::ControlChange:   break;
    }
    if (control.controller == 1 || (control.controller >= 64 && control.controller <= 69)) return 0;
    if (control.controller == 11) return 127;
    return std::nullopt;
}

// What each controller stands at just before `tick`, by lane.
std::map<int, MidiCc> controllersBefore (std::vector<MidiCc> events, std::int64_t tick)
{
    static constexpr int kFirstModeMessage = 120, kResetAllControllers = 121;
    std::stable_sort (events.begin(), events.end(),
                      [] (const MidiCc& a, const MidiCc& b) { return a.atTick < b.atTick; });
    std::map<int, MidiCc> held;
    for (const auto& event : events)
    {
        if (event.atTick >= tick) break;
        if (event.kind != MidiCc::Kind::ControlChange || event.controller < kFirstModeMessage)
            held[event.laneKey()] = event;
        else if (event.controller == kResetAllControllers)
            for (auto it = held.begin(); it != held.end();)
                it = it->second.channel == event.channel && restingValue (it->second)
                   ? held.erase (it) : std::next (it);
    }
    return held;
}

bool playsIn (const MidiTakeRef& take, std::int64_t from, std::int64_t to)
{
    return from < to
        && (std::any_of (take.notes.begin(), take.notes.end(), [from, to] (const MidiNote& note)
            {
                return note.startTick < to
                    && (note.startTick >= from || note.startTick + note.lengthInTicks > from);
            })
            || std::any_of (take.ccs.begin(), take.ccs.end(), [from, to] (const MidiCc& control)
            {
                return control.atTick >= from && control.atTick < to;
            }));
}

// The ticks [from, to) of a take. A note under way at `from` sounds again there
// and the controllers stand as they did; where the take goes on past `to`, it
// lets go of what it holds.
MidiTakeRef slice (const MidiTakeRef& take, std::int64_t from, std::int64_t to)
{
    MidiTakeRef part;
    part.lengthInTicks = to - from;
    part.provenance = take.provenance;
    for (auto note : take.notes)
    {
        const auto end = note.startTick + note.lengthInTicks;
        if (note.startTick >= to || (note.startTick < from && end <= from)) continue;
        const auto start = std::max (note.startTick, from);
        if (note.lengthInTicks > 0) note.lengthInTicks = std::min (end, to) - start;
        note.startTick = start - from;
        part.notes.push_back (note);
    }

    auto standing = controllersBefore (take.ccs, from);
    for (const auto& control : take.ccs)
        if (control.atTick == from) standing.erase (control.laneKey());
    for (auto& entry : standing)
    {
        entry.second.atTick = 0;
        part.ccs.push_back (entry.second);
    }
    for (auto control : take.ccs)
        if (control.atTick >= from && control.atTick < to)
        {
            control.atTick -= from;
            part.ccs.push_back (control);
        }
    if (to < take.lengthInTicks) returnControllers (part.ccs, part.lengthInTicks);
    return part;
}

// The ticks [from, to) of a region, with its earlier takes cut the same way, or
// none when nothing plays there. The part that plays the region out runs to the
// end of each take, which can be past the region's. Where it sits is the caller's
// to set.
std::optional<MidiRegion> partOf (const MidiRegion& region, std::int64_t from, std::int64_t to, bool playsOut)
{
    const auto playing = makeMidiTakeRef (region);
    bool plays = playsIn (playing, from, to);
    auto part = region;
    applyMidiTakeRef (part, slice (playing, from, to));
    part.previousTakes.clear();
    for (const auto& take : region.previousTakes)
    {
        const auto takeTo = playsOut ? take.lengthInTicks : std::min (to, take.lengthInTicks);
        if (! playsIn (take, from, takeTo)) continue;
        part.previousTakes.push_back (slice (take, from, takeTo));
        plays = true;
    }
    if (! plays) return std::nullopt;
    return part;
}

// The first of a region's ticks that does not start before `sample`, or its
// length when they all do.
std::int64_t firstTickFrom (const RegionClock& clock, std::int64_t lengthInTicks, std::int64_t sample)
{
    std::int64_t low = 0, high = std::max<std::int64_t> (0, lengthInTicks);
    while (low < high)
    {
        const auto middle = low + (high - low) / 2;
        if (clock.at (middle) < sample) low = middle + 1;
        else                            high = middle;
    }
    return low;
}
} // namespace

void returnControllers (std::vector<MidiCc>& events, std::int64_t lengthInTicks)
{
    for (const auto& entry : controllersBefore (events, lengthInTicks))
    {
        auto control = entry.second;
        const auto rest = restingValue (control);
        if (! rest || control.value == *rest) continue;
        control.value = *rest;
        control.atTick = std::max<std::int64_t> (0, lengthInTicks - 1);
        events.push_back (control);
    }
}

void placeMidiTake (std::vector<MidiRegion>& regions, MidiRegion take, std::int64_t coveredSamples,
                    int maxEarlierTakes, const TempoMap* map, double sampleRate, float bpm)
{
    const auto start = take.timelineStart;
    const auto end = start + coveredSamples;
    const RegionClock takeClock (map, sampleRate, bpm, start);
    auto coveredTicks = take.lengthInTicks;
    for (const auto& pass : take.previousTakes)
        coveredTicks = std::max (coveredTicks, pass.lengthInTicks);

    std::vector<MidiRegion> kept;
    bool playsOnAfter = false;
    for (auto& region : regions)
    {
        const RegionClock clock (map, sampleRate, bpm, region.timelineStart);
        const auto regionEnd = midischedule::regionEnd (placementOf (region), clock);
        if (regionEnd <= start || region.timelineStart >= end)
        {
            kept.push_back (std::move (region));
            continue;
        }

        // Both cuts fall on a tick, so a part starts and ends where its events do.
        const auto length = region.lengthInTicks;
        auto before = firstTickFrom (clock, length, start);
        if (before > 0 && clock.at (before) > start) --before;
        const auto after = firstTickFrom (clock, length, end);

        const auto keep = [&] (std::int64_t from, std::int64_t to, std::int64_t partStart, std::int64_t partEnd,
                               bool playsOut)
        {
            if (from >= to) return false;
            auto part = partOf (region, from, to, playsOut);
            if (! part) return false;
            part->timelineStart = partStart;
            part->lengthInSamples = partEnd - partStart;
            kept.push_back (std::move (*part));
            return true;
        };
        const bool keptBefore = keep (0, before, region.timelineStart, clock.at (before), false);
        const bool keptAfter = keep (after, length, clock.at (after), regionEnd, true);
        playsOnAfter = playsOnAfter || keptAfter;

        // A take covers from the tick the part before it ends on, so between the
        // two every event is in one of them. The offset is rounded, which can put
        // the events at either end a tick outside the take: they move onto it.
        const auto offset = takeClock.tickAt (region.timelineStart);
        const auto keepCovered = [&] (const MidiTakeRef& earlier)
        {
            const auto from = before;
            auto to = firstTickFrom (clock, earlier.lengthInTicks, end);
            MidiTakeRef covered;
            covered.lengthInTicks = coveredTicks;
            // An earlier take can play on after the region has ended. With no part
            // after the take to hold that, it stays whole here.
            if (! keptAfter && playsIn (earlier, to, earlier.lengthInTicks))
            {
                to = earlier.lengthInTicks;
                covered.lengthInTicks = std::max (coveredTicks, to + offset);
            }
            covered.provenance = earlier.provenance;
            if (playsIn (earlier, from, to))
            {
                auto part = slice (earlier, from, to);
                const auto last = std::max<std::int64_t> (0, covered.lengthInTicks - 1);
                for (auto& note : part.notes)
                {
                    const auto noteEnd = note.startTick + note.lengthInTicks + from + offset;
                    note.startTick = std::clamp<std::int64_t> (note.startTick + from + offset, 0, last);
                    if (note.lengthInTicks > 0)
                        note.lengthInTicks = std::max<std::int64_t> (1, std::min (noteEnd, last + 1) - note.startTick);
                }
                for (auto& control : part.ccs)
                    control.atTick = std::clamp<std::int64_t> (control.atTick + from + offset, 0, last);
                covered.notes = std::move (part.notes);
                covered.ccs = std::move (part.ccs);
            }
            else if (keptBefore || keptAfter) return;
            take.previousTakes.push_back (std::move (covered));
        };
        keepCovered (makeMidiTakeRef (region));
        for (const auto& earlier : region.previousTakes) keepCovered (earlier);
    }
    if ((int) take.previousTakes.size() > maxEarlierTakes)
        take.previousTakes.resize ((std::size_t) maxEarlierTakes);
    if (playsOnAfter) returnControllers (take.ccs, take.lengthInTicks);
    kept.push_back (std::move (take));
    regions = std::move (kept);
}
} // namespace duskstudio
