#pragma once

#include <filesystem>
#include <string>

// An older generation of an LV2 plug-in's state that has files in it stays in
// state/lv2 (see Lv2StatePaths.h) for as long as session.json, its autosave or a
// backup names it, so each of them opens with the files it was saved with.
namespace duskstudio::savedlv2states
{
// After a save: removes the older generations that none of them names. One that
// cannot be read might name any, so then all of them stay until a later save.
void dropUnnamed (const std::filesystem::path& sessionDir);

// The session whose state folder a link makes this one use for the slot, empty
// when the slot's folder is the session's own. A link that leads to a folder no
// session holds, such as one on a larger drive, is its own too.
std::filesystem::path otherSessionHolding (const std::filesystem::path& sessionDir, const std::string& slotTag);
} // namespace duskstudio::savedlv2states
