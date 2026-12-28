#pragma once

#include <vector>

namespace duskstudio
{
class AudioEngine;
struct MidiBinding;

// Presets use current parameter indices. Pending legacy restores still
// expect the indices from the saved session until the first device starts.
bool canTransferMidiBindingsPreset (const AudioEngine& engine, const std::vector<MidiBinding>& bindings);

// The insert follows the strip, while MIDI bindings stay at their row numbers.
bool trackMoveNeedsBindingMigration (const AudioEngine& engine, int stripIndex, int from, int to);
}
