#pragma once

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

// String helpers over std::string (UTF-8 bytes), replicating the JUCE String
// methods this codebase actually uses so call sites can drop juce_core. ASCII
// case/whitespace semantics match JUCE (which treats any byte <= ' ' as
// whitespace and folds case locale-independently over A-Z / a-z).
namespace dusk::text
{
inline char lowerAscii (char c) noexcept
{
    return (c >= 'A' && c <= 'Z') ? char (c - 'A' + 'a') : c;
}

inline char upperAscii (char c) noexcept
{
    return (c >= 'a' && c <= 'z') ? char (c - 'a' + 'A') : c;
}

inline std::string toLowerCase (std::string s)
{
    for (auto& c : s) c = lowerAscii (c);
    return s;
}

inline std::string toUpperCase (std::string s)
{
    for (auto& c : s) c = upperAscii (c);
    return s;
}

// Case over ASCII, Latin-1 Supplement and Latin Extended-A, one character for one;
// sharp s (U+00DF), every other script and malformed bytes stay as they are.
inline char32_t lowerLatin (char32_t c) noexcept
{
    if (c < 0x80) return static_cast<char32_t> (lowerAscii (static_cast<char> (c)));
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 0x20;
    if (c == 0x130) return U'i';
    if (c == 0x178) return 0xFF;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) return c | 1u;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return (c & 1u) != 0 ? c + 1 : c;
    return c;
}

inline char32_t upperLatin (char32_t c) noexcept
{
    if (c < 0x80) return static_cast<char32_t> (upperAscii (static_cast<char> (c)));
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 0x20;
    if (c == 0xFF) return 0x178;
    if (c == 0x131) return U'I';
    if (c == 0x17F) return U'S';
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) return c & ~char32_t (1);
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return (c & 1u) != 0 ? c : c - 1;
    return c;
}

template <typename Map>
std::string mapLatinCase (std::string_view s, Map map)
{
    std::string out;
    out.reserve (s.size());
    for (std::size_t i = 0; i < s.size();)
    {
        const auto lead = static_cast<unsigned char> (s[i]);
        if (lead < 0x80)
        {
            out += static_cast<char> (map (lead));
            ++i;
            continue;
        }
        const auto next = i + 1 < s.size() ? static_cast<unsigned char> (s[i + 1]) : 0u;
        const char32_t code = static_cast<char32_t> (((lead & 0x1Fu) << 6) | (next & 0x3Fu));
        if ((lead & 0xE0u) == 0xC0u && (next & 0xC0u) == 0x80u && code >= 0x80)
        {
            const char32_t mapped = map (code);
            if (mapped < 0x80)
                out += static_cast<char> (mapped);
            else
            {
                out += static_cast<char> (0xC0u | (mapped >> 6));
                out += static_cast<char> (0x80u | (mapped & 0x3Fu));
            }
            i += 2;
            continue;
        }
        out += s[i];
        ++i;
    }
    return out;
}

inline std::string toLowerCaseLatin (std::string_view s) { return mapLatinCase (s, lowerLatin); }
inline std::string toUpperCaseLatin (std::string_view s) { return mapLatinCase (s, upperLatin); }

inline bool contains (std::string_view s, std::string_view sub) noexcept
{
    return s.find (sub) != std::string_view::npos;
}

inline bool containsIgnoreCase (std::string_view s, std::string_view sub)
{
    return contains (toLowerCase (std::string (s)), toLowerCase (std::string (sub)));
}

inline bool startsWith (std::string_view s, std::string_view p) noexcept
{
    return s.size() >= p.size() && s.compare (0, p.size(), p) == 0;
}

inline bool endsWith (std::string_view s, std::string_view p) noexcept
{
    return s.size() >= p.size() && s.compare (s.size() - p.size(), p.size(), p) == 0;
}

inline int indexOf (std::string_view s, std::string_view sub) noexcept
{
    const auto p = s.find (sub);
    return p == std::string_view::npos ? -1 : (int) p;
}

// JUCE trims any byte <= ' ' from both ends.
inline std::string trim (std::string_view s)
{
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char) s[a] <= ' ') ++a;
    while (b > a && (unsigned char) s[b - 1] <= ' ') --b;
    return std::string (s.substr (a, b - a));
}

// JUCE clamps: start < 0 -> 0; end clamped to [start, len]; start past end -> "".
inline std::string substring (std::string_view s, int start, int end)
{
    const int len = (int) s.size();
    start = std::clamp (start, 0, len);
    end   = std::clamp (end, start, len);
    return std::string (s.substr ((size_t) start, (size_t) (end - start)));
}

inline std::string substring (std::string_view s, int start)
{
    return substring (s, start, (int) s.size());
}

inline std::string dropLastCharacters (std::string_view s, int n)
{
    n = std::clamp (n, 0, (int) s.size());
    return std::string (s.substr (0, s.size() - (size_t) n));
}

inline std::string upToFirstOccurrenceOf (std::string_view s, std::string_view sub, bool includeSub)
{
    const auto p = s.find (sub);
    if (p == std::string_view::npos) return std::string (s);
    return std::string (s.substr (0, p + (includeSub ? sub.size() : 0)));
}

inline std::string upToLastOccurrenceOf (std::string_view s, std::string_view sub, bool includeSub)
{
    const auto p = s.rfind (sub);
    if (p == std::string_view::npos) return std::string (s);
    return std::string (s.substr (0, p + (includeSub ? sub.size() : 0)));
}

// Not-found behaviour follows JUCE, which is asymmetric here: fromFirst returns
// empty, fromLast returns the whole string.
inline std::string fromFirstOccurrenceOf (std::string_view s, std::string_view sub, bool includeSub)
{
    const auto p = s.find (sub);
    if (p == std::string_view::npos) return {};
    return std::string (s.substr (p + (includeSub ? 0 : sub.size())));
}

inline std::string fromLastOccurrenceOf (std::string_view s, std::string_view sub, bool includeSub)
{
    const auto p = s.rfind (sub);
    if (p == std::string_view::npos) return std::string (s);
    return std::string (s.substr (p + (includeSub ? 0 : sub.size())));
}

inline std::string replace (std::string_view s, std::string_view from, std::string_view to)
{
    if (from.empty()) return std::string (s);
    std::string out;
    size_t i = 0;
    for (;;)
    {
        const auto p = s.find (from, i);
        if (p == std::string_view::npos) { out.append (s.substr (i)); break; }
        out.append (s.substr (i, p - i));
        out.append (to);
        i = p + from.size();
    }
    return out;
}

inline std::string retainCharacters (std::string_view s, std::string_view allowed)
{
    std::string out;
    for (char c : s)
        if (allowed.find (c) != std::string_view::npos) out += c;
    return out;
}

inline std::string paddedLeft (std::string_view s, char padChar, int minLength)
{
    if ((int) s.size() >= minLength) return std::string (s);
    return std::string ((size_t) minLength - s.size(), padChar) + std::string (s);
}

// strtol/strtod skip leading whitespace and parse the leading number, matching
// JUCE's "read a value from the front, 0 if none" contract.
inline int getIntValue (const std::string& s) noexcept
{
    return (int) std::strtol (s.c_str(), nullptr, 10);
}

inline double getDoubleValue (const std::string& s) noexcept
{
    return std::strtod (s.c_str(), nullptr);
}

inline float getFloatValue (const std::string& s) noexcept
{
    return (float) getDoubleValue (s);
}

inline std::string joinIntoString (const std::vector<std::string>& parts, std::string_view sep)
{
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i)
    {
        if (i != 0) out.append (sep);
        out.append (parts[i]);
    }
    return out;
}

inline std::vector<std::string> split (std::string_view s, char delim)
{
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); ++i)
        if (i == s.size() || s[i] == delim)
        {
            out.emplace_back (s.substr (start, i - start));
            start = i + 1;
        }
    return out;
}

// Narrow vsnprintf-based printf replacement for JUCE's String::formatted. Unlike
// that one (wide printf on MSVC, where %s reads char* as wchar_t*), %s with a
// char* argument is correct on every platform here.
#if defined(__GNUC__)
__attribute__((format (printf, 1, 2)))
#endif
inline std::string format (const char* fmt, ...)
{
    va_list args;
    va_start (args, fmt);

    char stackBuf[256];
    va_list argsCopy;
    va_copy (argsCopy, args);
    const int n = std::vsnprintf (stackBuf, sizeof (stackBuf), fmt, argsCopy);
    va_end (argsCopy);

    if (n < 0)
    {
        va_end (args);
        return {};
    }

    if ((size_t) n < sizeof (stackBuf))
    {
        va_end (args);
        return std::string (stackBuf, (size_t) n);
    }

    std::string heap ((size_t) n, '\0');
    std::vsnprintf (&heap[0], (size_t) n + 1, fmt, args);
    va_end (args);
    return heap;
}
} // namespace dusk::text
