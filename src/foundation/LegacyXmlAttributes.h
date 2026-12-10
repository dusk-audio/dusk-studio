#pragma once

#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace dusk::legacyxml
{
namespace detail
{
inline void appendUtf8 (std::string& out, long cp)
{
    if (cp < 0) return;
    if (cp <= 0x7F)        out += (char) cp;
    else if (cp <= 0x7FF)  { out += (char) (0xC0 | (cp >> 6));  out += (char) (0x80 | (cp & 0x3F)); }
    else if (cp <= 0xFFFF) { out += (char) (0xE0 | (cp >> 12)); out += (char) (0x80 | ((cp >> 6) & 0x3F)); out += (char) (0x80 | (cp & 0x3F)); }
    else if (cp <= 0x10FFFF)
    {
        out += (char) (0xF0 | (cp >> 18));
        out += (char) (0x80 | ((cp >> 12) & 0x3F));
        out += (char) (0x80 | ((cp >> 6) & 0x3F));
        out += (char) (0x80 | (cp & 0x3F));
    }
}

inline bool iequals (const std::string& a, const char* b)
{
    std::size_t i = 0;
    for (; i < a.size() && b[i] != 0; ++i)
        if (std::tolower ((unsigned char) a[i]) != std::tolower ((unsigned char) b[i])) return false;
    return i == a.size() && b[i] == 0;
}

// Decode the five standard XML entities + decimal/hex numeric references, exactly
// as JUCE's XmlDocument::readEntity does. Unknown entities and a stray '&' are left
// verbatim (an unterminated '&' can't be an entity).
inline std::string decodeXmlEntities (const std::string& in)
{
    std::string out;
    out.reserve (in.size());
    for (std::size_t i = 0; i < in.size(); )
    {
        if (in[i] != '&') { out += in[i]; ++i; continue; }

        const std::size_t semi = in.find (';', i + 1);
        if (semi == std::string::npos) { out += in[i]; ++i; continue; }

        const std::string ent = in.substr (i + 1, semi - (i + 1));
        if      (iequals (ent, "amp"))  out += '&';
        else if (iequals (ent, "quot")) out += '"';
        else if (iequals (ent, "apos")) out += '\'';
        else if (iequals (ent, "lt"))   out += '<';
        else if (iequals (ent, "gt"))   out += '>';
        else if (! ent.empty() && ent[0] == '#')
        {
            const long cp = (ent.size() >= 2 && (ent[1] == 'x' || ent[1] == 'X'))
                          ? std::strtol (ent.c_str() + 2, nullptr, 16)
                          : std::strtol (ent.c_str() + 1, nullptr, 10);
            appendUtf8 (out, cp);
        }
        else { out += '&'; out += ent; out += ';'; }   // unknown entity: leave literal

        i = semi + 1;
    }
    return out;
}

} // namespace detail

struct RootAttributes
{
    std::map<std::string, std::string> values;
    std::size_t endOfAttributes = 0;
};

// Read only the root start tag of a legacy settings document. Callers can use
// endOfAttributes to validate the closing syntax their own format writes.
inline std::optional<RootAttributes> readRootAttributes (const std::string& s, std::string_view expectedTag)
{
    const std::size_t n = s.size();
    std::size_t i = 0;
    std::string tag;

    while (i < n)
    {
        while (i < n && s[i] != '<') ++i;
        if (i >= n) return std::nullopt;
        ++i;

        if (i < n && s[i] == '?')
        {
            const std::size_t e = s.find ("?>", i);
            if (e == std::string::npos) return std::nullopt;
            i = e + 2; continue;
        }
        if (i < n && s[i] == '!')
        {
            const std::size_t e = s.find ('>', i);
            if (e == std::string::npos) return std::nullopt;
            i = e + 1; continue;
        }

        const std::size_t ts = i;
        while (i < n && ! std::isspace ((unsigned char) s[i]) && s[i] != '>' && s[i] != '/') ++i;
        tag = s.substr (ts, i - ts);
        break;
    }
    if (tag != expectedTag) return std::nullopt;

    RootAttributes root;
    while (i < n)
    {
        while (i < n && std::isspace ((unsigned char) s[i])) ++i;
        if (i >= n) return std::nullopt;
        if (s[i] == '>' || s[i] == '/') break;

        const std::size_t ns = i;
        while (i < n && s[i] != '=' && ! std::isspace ((unsigned char) s[i]) && s[i] != '>' && s[i] != '/') ++i;
        const std::string name = s.substr (ns, i - ns);

        while (i < n && std::isspace ((unsigned char) s[i])) ++i;
        if (i >= n || s[i] != '=') return std::nullopt;
        ++i;
        while (i < n && std::isspace ((unsigned char) s[i])) ++i;
        if (i >= n || (s[i] != '"' && s[i] != '\'')) return std::nullopt;

        const char quote = s[i++];
        const std::size_t vs = i;
        while (i < n && s[i] != quote) ++i;
        if (i >= n) return std::nullopt;
        const std::string raw = s.substr (vs, i - vs);
        ++i;

        if (! name.empty()) root.values[name] = detail::decodeXmlEntities (raw);
    }

    root.endOfAttributes = i;
    return root;
}
} // namespace dusk::legacyxml
