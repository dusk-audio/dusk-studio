#pragma once

#include "../session/Session.h"

#include <cstdint>
#include <vector>

namespace duskstudio
{
// Ends a take with nothing held: a pedal, bend, pressure, mod wheel or
// expression it leaves moved goes back on its last tick. The other controllers
// have no value to go back to and stay.
void returnControllers (std::vector<MidiCc>& events, std::int64_t lengthInTicks);

// Puts a recorded take on its track in place of what was recorded over, the
// `coveredSamples` from the take's start on. A region that reaches past either
// end keeps its part there, and what was covered becomes earlier takes of the
// new region, at most `maxEarlierTakes` with the ones it brings. An earlier take
// longer than the region it is in keeps its end, in the part after the new take
// or, when there is none, in the new region's take. The new region goes in last.
// `map` is null at a constant tempo.
void placeMidiTake (std::vector<MidiRegion>& regions, MidiRegion take, std::int64_t coveredSamples,
                    int maxEarlierTakes, const TempoMap* map, double sampleRate, float bpm);
} // namespace duskstudio
