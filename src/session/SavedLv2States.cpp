#include "SavedLv2States.h"

#include "SessionBackups.h"
#include "../engine/LegacyStateBase64.h"
#include "../engine/lv2/Lv2StatePaths.h"
#include "../foundation/Fs.h"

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
    return { reinterpret_cast<const char*> (bytes.data()), bytes.size() };
}

// Adds the LV2 states a session file names. It is searched for the key rather
// than parsed, because a save reads every backup for these strings alone. False
// when the file is there and cannot be read.
bool addStatesOf (const std::filesystem::path& sessionFile, StateHashes& states)
{
    std::vector<std::uint8_t> bytes;
    if (lv2::statepaths::readStateFile (sessionFile, bytes) == lv2::statepaths::StateFileRead::failed)
        return false;

    static constexpr std::string_view key = "\"native_lv2_state\"";
    static constexpr std::string_view space = " \t\r\n";
    const auto text = textOf (bytes);
    for (auto at = text.find (key); at != std::string_view::npos; at = text.find (key, at))
    {
        at = text.find_first_not_of (space, at + key.size());
        if (at == std::string_view::npos || text[at] != ':') continue;
        at = text.find_first_not_of (space, at + 1);
        if (at == std::string_view::npos || text[at] != '"') continue;
        const auto end = text.find ('"', ++at);
        if (end == std::string_view::npos) break;
        const auto state = decodeStoredStateBase64 (std::string (text.substr (at, end - at)));
        states.insert (std::hash<std::string_view> {} (textOf (state.bytes)));
        at = end;
    }
    return true;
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

    auto copies = sessionbackups::all (sessionDir, ec);
    if (ec) return;
    copies.push_back (sessionDir / "session.json");
    copies.push_back (sessionDir / "session.json.autosave");

    StateHashes named;
    for (const auto& copy : copies)
        if (! addStatesOf (copy, named)) return;

    for (const auto& slot : slots)
        lv2::statepaths::dropKeptGenerations (slot, [&named] (const std::vector<std::uint8_t>& state)
        {
            return named.count (std::hash<std::string_view> {} (textOf (state))) != 0;
        });
}

std::filesystem::path otherSessionHolding (const std::filesystem::path& sessionDir, const std::string& slotTag)
{
    std::error_code ec;
    const auto slot = sessionDir / "state" / "lv2" / slotTag;
    if (dusk::fs::linkedFolderBelow (sessionDir, slot, ec).empty()) return {};
    const auto slots = std::filesystem::weakly_canonical (slot, ec).parent_path();
    if (ec || slots.filename() != "lv2" || slots.parent_path().filename() != "state") return {};

    auto owner = slots.parent_path().parent_path();
    if (std::filesystem::equivalent (owner, sessionDir, ec)) return {};
    for (const auto* name : { "session.json", "session.json.autosave" })
        if (std::filesystem::exists (owner / name, ec)) return owner;
    return {};
}
} // namespace duskstudio::savedlv2states
