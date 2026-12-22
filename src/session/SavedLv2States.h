#pragma once

#include <filesystem>

// An older generation of an LV2 plug-in's state that has files in it stays in
// state/lv2 (see Lv2StatePaths.h) for as long as session.json, its autosave or a
// backup names it, so each of them opens with the files it was saved with.
namespace duskstudio::savedlv2states
{
// After a save: removes the older generations that none of them names. One that
// cannot be read might name any, so then all of them stay until a later save.
void dropUnnamed (const std::filesystem::path& sessionDir);
} // namespace duskstudio::savedlv2states
