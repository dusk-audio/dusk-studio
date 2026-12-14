#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio
{
// Parses a Plogue ARIA bank manifest (e.g. "Swirly Drums.bank.xml") that
// sits next to an .sfz file. The manifest lists one or more programs,
// each pairing a Sforzando-style GUI XML with the .sfz it drives.
//
// We only consume the subset of the ARIA bank format that affects UI
// loading - <AriaProgram name=".." gui="path/to/GUI.xml"><AriaElement
// path="Programs/Foo.sfz"/></AriaProgram>. <Define>, scripts, key
// authentication etc. are ignored.
struct AriaProgram
{
    std::string name;
    std::filesystem::path sfzFile;
    std::filesystem::path guiFile;
};

struct AriaBank
{
    std::filesystem::path bankFile;
    std::filesystem::path bankDir;
    std::string bankName;
    std::string vendor;
    std::vector<AriaProgram> programs;
    // Index into programs[] whose sfzFile matches the .sfz the caller
    // loaded, or -1 if not found. Set by tryLoadFromSfz when it locates
    // the bank for a given file.
    int                      selectedIndex { -1 };

    static std::filesystem::path resolveResource (const std::filesystem::path& base, const std::string& name);

    // Search from sfzFile's directory upward (up to a few levels) for a
    // *.bank.xml file. Returns nullopt if none is found or the file
    // can't be parsed. The matching program is preselected when the
    // input .sfz path is listed in the bank.
    static std::optional<AriaBank> tryLoadFromSfz (const std::filesystem::path& sfzFile);
};
} // namespace duskstudio
