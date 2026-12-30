#include "SavedLv2States.h"

#include "SessionBackups.h"
#include "../engine/LegacyStateBase64.h"
#include "../engine/lv2/Lv2StatePaths.h"
#include "../foundation/Fs.h"
#include "../foundation/Json.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <vector>

namespace duskstudio::savedlv2states
{
namespace
{
using StateHashes = std::unordered_set<std::size_t>;

std::string_view textOf (const std::vector<std::uint8_t>& bytes)
{
    if (bytes.empty()) return {};
    return { reinterpret_cast<const char*> (bytes.data()), bytes.size() };
}

// A save scans every backup. Stream the JSON so escaped keys and values are
// decoded without building a complete session tree for each copy.
struct StateScan
{
    StateHashes& states;
    bool expectingState = false;

    bool key (std::string& name)
    {
        expectingState = name == "native_lv2_state";
        return true;
    }

    bool string (std::string& value)
    {
        if (! expectingState) return true;
        expectingState = false;
        const auto state = decodeStoredStateBase64 (value);
        if (state.unreadable) return false;
        states.insert (std::hash<std::string_view> {} (textOf (state.bytes)));
        return true;
    }

    bool null() const { return ! expectingState; }
    bool boolean (bool) const { return ! expectingState; }
    bool number_integer (std::int64_t) const { return ! expectingState; }
    bool number_unsigned (std::uint64_t) const { return ! expectingState; }
    bool number_float (double, const std::string&) const { return ! expectingState; }
    bool binary (dusk::json::Json::binary_t&) const { return ! expectingState; }
    bool start_object (std::size_t) const { return ! expectingState; }
    bool start_array (std::size_t) const { return ! expectingState; }
    bool end_object() const { return true; }
    bool end_array() const { return true; }
    bool parse_error (std::size_t, const std::string&, const dusk::json::Json::exception&) const { return false; }
};

bool addStatesOf (const std::filesystem::path& sessionFile, StateHashes& states)
{
    std::vector<std::uint8_t> bytes;
    if (lv2::statepaths::readStateFile (sessionFile, bytes) != lv2::statepaths::StateFileRead::read)
        return false;

    StateScan scan { states };
    return dusk::json::Json::sax_parse (bytes, &scan);
}
} // namespace

void dropUnnamed (const std::filesystem::path& sessionDir)
{
    std::error_code ec;
    const auto root = sessionDir / "state" / "lv2";
    if (! dusk::fs::linkedFolderBelow (sessionDir, root, ec).empty()) return;
    std::vector<std::filesystem::path> slots;
    std::filesystem::directory_iterator it (root, ec);
    const std::filesystem::directory_iterator end;
    for (; ! ec && it != end; it.increment (ec))
    {
        std::error_code notListed;
        if (! dusk::fs::linkedFolderBelow (root, it->path(), notListed).empty()) continue;
        if (! lv2::statepaths::keptGenerations (it->path(), notListed).empty())
            slots.push_back (it->path());
    }
    if (slots.empty()) return;

    const auto copies = sessionbackups::savedCopies (sessionDir, ec);
    if (ec) return;

    StateHashes named;
    for (const auto& copy : copies)
        if (! addStatesOf (copy, named)) return;

    for (const auto& slot : slots)
        lv2::statepaths::dropKeptGenerations (slot, [&named] (const std::vector<std::uint8_t>& state)
        {
            return named.count (std::hash<std::string_view> {} (textOf (state))) != 0;
        });
}
} // namespace duskstudio::savedlv2states
