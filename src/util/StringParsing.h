#pragma once

#include "../foundation/Text.h"

#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>

namespace duskstudio
{
// Strict, full-string number parse - reject "123abc" / junk rather than taking a
// numeric prefix the way JUCE's String::getDoubleValue() does. Locale-INDEPENDENT:
// the classic locale forces '.' as the decimal point, so "127.6" parses the same
// on comma-decimal systems (fr_FR/de_DE) as on en_*.
// Not noexcept: the string + stream allocations can throw std::bad_alloc.
// operator>> itself doesn't throw - it sets failbit, which the check below
// handles - so parse failure stays exception-free.
inline bool parseFullFloat (std::string_view s, float& out)
{
    const auto t = dusk::text::trim (s);
    if (t.empty()) return false;
    std::istringstream ss (t);
    ss.imbue (std::locale::classic());
    float v {};
    ss >> v;
    if (ss.fail() || ! ss.eof() || ! std::isfinite (v)) return false;   // junk / partial / inf / nan
    out = v;
    return true;
}

inline bool parseFullDouble (std::string_view s, double& out)
{
    const auto t = dusk::text::trim (s);
    if (t.empty()) return false;
    std::istringstream ss (t);
    ss.imbue (std::locale::classic());
    double v {};
    ss >> v;
    if (ss.fail() || ! ss.eof() || ! std::isfinite (v)) return false;
    out = v;
    return true;
}

// A tempo as its readout and prompts show it: to a hundredth, without trailing zeros,
// and with the '.' the parsers above read.
inline std::string bpmText (double bpm)
{
    std::ostringstream ss;
    ss.imbue (std::locale::classic());
    ss << std::fixed << std::setprecision (2) << bpm;
    auto text = ss.str();
    text.erase (text.find_last_not_of ('0') + 1);
    if (text.back() == '.') text.pop_back();
    return text;
}
} // namespace duskstudio
