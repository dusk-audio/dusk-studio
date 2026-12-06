#include "ValueText.h"

#include "ConsoleParameters.h"
#include "../AuxSendText.h"
#include "../../foundation/Text.h"
#include "../../session/Session.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace duskstudio::console::valuetext
{
namespace
{
// Where the readout turns to the infinity sign: the level that would print as -90.0.
constexpr double kFaderReadoutOffDb = -89.95;

std::string lower (const std::string& text)
{
    return dusk::text::toLowerCase (dusk::text::trim (text));
}

// The leading characters that can belong to a number, as JUCE's
// initialSectionContainingOnly ("0123456789.,-") keeps them.
std::string numericPrefix (const std::string& text)
{
    std::size_t end = 0;
    while (end < text.size() && (std::isdigit ((unsigned char) text[end]) != 0 || text[end] == '.'
                                 || text[end] == ',' || text[end] == '-'))
        ++end;
    return text.substr (0, end);
}

std::string withoutLeadingPlus (std::string text)
{
    text = dusk::text::trim (text);
    while (! text.empty() && text.front() == '+')
        text = dusk::text::trim (text.substr (1));
    return text;
}

bool parseNumber (const std::string& text, double& value)
{
    const char* begin = text.c_str();
    char* end = nullptr;
    value = std::strtod (begin, &end);
    return end != begin && std::isfinite (value);
}
} // namespace

std::string fader (double db)
{
    if (db <= ChannelStripParams::kFaderInfThreshDb) return "-INF dB";
    return dusk::text::format ("%.1f dB", db);
}

double faderFromText (const std::string& text)
{
    const auto trimmed = lower (text);
    if (trimmed == "-inf" || trimmed == "-inf db")
        return ChannelStripParams::kFaderMinDb;
    return dusk::text::getDoubleValue (numericPrefix (withoutLeadingPlus (text)));
}

std::string faderReadout (double db)
{
    if (db <= kFaderReadoutOffDb) return "\xe2\x88\x9e";
    return dusk::text::format ("%.1f", db);
}

std::optional<double> typedFader (const std::string& text)
{
    const auto trimmed = lower (text);
    if (trimmed != "-inf" && trimmed != "-inf db"
        && std::none_of (text.begin(), text.end(), [] (char c) { return std::isdigit (static_cast<unsigned char> (c)) != 0; }))
        return std::nullopt;
    return faderFromText (text);
}

std::string pan (double value)
{
    if (std::abs (value) < 0.01) return "C";
    const int percent = (int) std::round (std::abs (value) * 100.0);
    return (value < 0.0 ? "L" : "R") + std::to_string (percent);
}

std::optional<double> panFromText (const std::string& text)
{
    auto t = lower (text);
    if (t == "c" || t == "centre" || t == "center") return 0.0;
    int sign = 0;
    if (! t.empty() && (t.front() == 'l' || t.front() == 'r'))
    {
        sign = t.front() == 'l' ? -1 : 1;
        t = dusk::text::trim (t.substr (1));
    }
    else if (! t.empty() && (t.back() == 'l' || t.back() == 'r'))
    {
        sign = t.back() == 'l' ? -1 : 1;
        t = dusk::text::trim (t.substr (0, t.size() - 1));
    }
    double number = 0.0;
    if (! parseNumber (t, number)) return std::nullopt;
    // L and R count percent; a bare number is pan's own -1..1.
    const double value = sign != 0 ? sign * std::abs (number) / 100.0 : number;
    return std::clamp (value, -1.0, 1.0);
}

std::string frequency (double hz)
{
    if (hz >= 1000.0)
    {
        const double khz = hz / 1000.0;
        if (std::abs (khz - std::round (khz)) < 0.05)
            return dusk::text::format ("%dk", (int) std::round (khz));
        return dusk::text::format ("%.1fk", khz);
    }
    return dusk::text::format ("%d", (int) std::round (hz));
}

std::string filter (bool enabled, double knobHz, double heldHz, double minHz, double maxHz)
{
    if (! enabled) return "OFF";
    const bool held = (knobHz <= minHz && heldHz < minHz) || (knobHz >= maxHz && heldHz > maxHz);
    return frequency (held ? heldHz : knobHz);
}

double frequencyFromText (const std::string& text, double offHz)
{
    auto t = lower (text);
    if (t == "off") return offHz;
    if (dusk::text::endsWith (t, "hz")) t = dusk::text::trim (t.substr (0, t.size() - 2));
    const bool khz = ! t.empty() && t.back() == 'k';
    if (khz) t.pop_back();
    return dusk::text::getDoubleValue (t) * (khz ? 1000.0 : 1.0);
}

std::string masterEqFrequency (double hz)
{
    const int whole = (int) std::lround (hz);
    return whole >= 1000 ? std::to_string (whole / 1000) + "k" : std::to_string (whole) + " Hz";
}

std::string bandGain (double db)
{
    const double rounded = std::round (db);
    if (std::abs (db - rounded) < 0.05)
    {
        const int whole = (int) rounded;
        return dusk::text::format (whole > 0 ? "+%d" : "%d", whole);
    }
    return dusk::text::format ("%.1f", db);
}

std::string send (double db)
{
    return auxSendValueText (db);
}

double sendFromText (const std::string& text)
{
    return auxSendFromText (text);
}

namespace
{
constexpr std::array<const char*, 5> kFetRatios { "4:1", "8:1", "12:1", "20:1", "All" };
} // namespace

std::string fetRatio (int index)
{
    return kFetRatios[(std::size_t) std::clamp (index, 0, (int) kFetRatios.size() - 1)];
}

std::optional<int> fetRatioFromText (const std::string& text)
{
    auto t = lower (text);
    for (std::size_t i = 0; i < kFetRatios.size(); ++i)
        if (t == lower (kFetRatios[i])) return (int) i;
    if (t == "all buttons" || t == "all-buttons-in") return 4;
    // "4", "8 to 1", "8 : 1": the first number names the ratio.
    double number = 0.0;
    if (! parseNumber (t, number)) return std::nullopt;
    for (std::size_t i = 0; i + 1 < kFetRatios.size(); ++i)
        if (std::abs (number - std::atof (kFetRatios[i])) < 0.5) return (int) i;
    // Otherwise a button index, as the control's own value reads.
    if (number >= 0.0 && number <= 3.0 && std::abs (number - std::round (number)) < 1.0e-6)
        return (int) std::round (number);
    return std::nullopt;
}

std::string comp (const CompText& source, CompStage stage, CompParamId id, float value)
{
    if (source.text) return source.text (stage, id, value);
    if (id == CompParamId::FetRatio) return fetRatio ((int) std::lround (value));
    return dusk::text::format ("%.2f", (double) value);
}

std::optional<float> compFromText (const CompText& source, CompStage stage, CompParamId id, const std::string& text)
{
    float value = 0.0f;
    if (source.parse && source.parse (stage, id, text, value)) return value;
    if (id == CompParamId::FetRatio)
    {
        if (const auto index = fetRatioFromText (text)) return (float) *index;
        return std::nullopt;
    }
    double number = 0.0;
    if (source.parse || ! parseNumber (withoutLeadingPlus (text), number)) return std::nullopt;
    return (float) number;
}

std::string tapeDial (const TapeBinding& tape, int index, bool automaticBias, float value)
{
    const auto* param = tape.param (index);
    if (param == nullptr) return {};
    if (index == tape.bias)
    {
        if (automaticBias) return "AUTO";
        const int offset = (int) std::lround (value - param->defaultValue);
        return (offset > 0 ? "+" : "") + std::to_string (offset) + "%";
    }
    if (tape.text)
    {
        auto text = tape.text (index, value);
        if (! text.empty()) return text;
    }
    return dusk::text::format ("%.1f %s", (double) value, param->unit.c_str());
}

std::optional<float> tapeDialFromText (const TapeBinding& tape, int index, const std::string& text)
{
    const auto* param = tape.param (index);
    if (param == nullptr) return std::nullopt;
    const bool bias = index == tape.bias;
    float parsed = 0.0f;
    if (! bias && tape.parse && tape.parse (index, text, parsed) && std::isfinite (parsed))
        return std::clamp (parsed, param->minValue, param->maxValue);
    const auto trimmed = dusk::text::trim (text);
    char* end = nullptr;
    const double number = std::strtod (trimmed.c_str(), &end);
    if (end == trimmed.c_str() || ! std::isfinite (number)) return std::nullopt;
    return std::clamp ((float) number + (bias ? param->defaultValue : 0.0f), param->minValue, param->maxValue);
}

std::string tapeSpeed (const TapeBinding& tape, float stored, bool american)
{
    const int choice = tape.speedChoice (stored);
    const int fallback = tape.defaultSpeedChoice();
    if (! american && tape.slowSpeed (choice) && fallback >= 0) return tape.speedLabel (fallback) + "*";
    return tape.speedLabel (choice);
}
} // namespace duskstudio::console::valuetext
