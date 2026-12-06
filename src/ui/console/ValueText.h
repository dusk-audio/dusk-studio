#pragma once

#include <functional>
#include <optional>
#include <string>

#include "../../session/CompParams.h"

namespace duskstudio::console { struct TapeBinding; }

// What the console's controls read as text, and what typed text sets them to.
// The display strings are the JUCE console's, so a screen reader, a scenario or
// a value typed into a readout reads and writes the same either way.
namespace duskstudio::console::valuetext
{
// "-4.2 dB", and "-INF dB" at or below the -90 dB mute threshold.
std::string fader (double db);
// "-INF" or "-INF dB" in any case is the bottom of the fader; otherwise the
// number, an optional leading '+' and any unit after it.
double faderFromText (const std::string& text);
// What a strip's fader readout shows: "-4.2", and the infinity sign once the
// fader is off.
std::string faderReadout (double db);
// The level typed into a fader readout, as faderFromText reads it; nothing for
// text that names no level, such as the readout's infinity sign left as it was.
std::optional<double> typedFader (const std::string& text);

// "C", "L42", "R42".
std::string pan (double value);
// C, L42, R42 or 42L in any case; otherwise the number as pan's own -1..1.
std::optional<double> panFromText (const std::string& text);

// "250", "1.2k", "8k".
std::string frequency (double hz);
// A filter reads OFF while its switch is off, otherwise what it plays: a
// converted older session can hold it past the knob's end stop.
std::string filter (bool enabled, double knobHz, double heldHz, double minHz, double maxHz);
// "8k", "8 kHz", "250 Hz" or "250"; OFF is offHz.
double frequencyFromText (const std::string& text, double offHz);

// A master Tube EQ step: "60 Hz", "8k".
std::string masterEqFrequency (double hz);

// "+3", "0", "-2", or "-1.5" between whole dB.
std::string bandGain (double db);

// "OFF" at the send's bottom stop, otherwise "-12.0 dB".
std::string send (double db);
// OFF, or a level with an optional '+' and unit ("+3 dB").
double sendFromText (const std::string& text);

// The FET ratio buttons, 0 to 4: "4:1", "8:1", "12:1", "20:1", "All".
std::string fetRatio (int index);
std::optional<int> fetRatioFromText (const std::string& text);

// A compressor control reads the plug-in's own text, as the engine renders it.
// Without a source the number stands.
struct CompText
{
    std::function<std::string (CompStage stage, CompParamId id, float value)> text;
    std::function<bool (CompStage stage, CompParamId id, const std::string& text, float& value)> parse;
};

std::string comp (const CompText& source, CompStage stage, CompParamId id, float value);
std::optional<float> compFromText (const CompText& source, CompStage stage, CompParamId id, const std::string& text);

// A master tape dial: the plug-in's own text, and the bias as its offset from the
// plug-in's default, "AUTO" while AUTO BIAS is on. Empty for an index the binding
// does not hold.
std::string tapeDial (const TapeBinding& tape, int index, bool automaticBias, float value);
// The plug-in's reading of typed text, or the number, a bias as an offset; clamped
// to the dial's range. Nullopt when the text holds no value.
std::optional<float> tapeDialFromText (const TapeBinding& tape, int index, const std::string& text);
// The speed list's label; the Swiss deck runs a stored 3.75 at its default speed
// and reads "15*".
std::string tapeSpeed (const TapeBinding& tape, float stored, bool american);
} // namespace duskstudio::console::valuetext
