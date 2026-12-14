#include "AriaBank.h"

#include "../../foundation/Fs.h"

#include <pugixml.hpp>

#include <set>
#include <utility>

namespace duskstudio
{
std::filesystem::path AriaBank::resolveResource (const std::filesystem::path& base, const std::string& name)
{
    if (name.empty()) return {};
   #if ! defined(_WIN32)
    if (name.front() == '~') return dusk::fs::resolveSessionPluginPath (name);
   #endif
    return (base / std::filesystem::u8path (name)).lexically_normal();
}

namespace
{
namespace fs = std::filesystem;

fs::path comparisonPath (const fs::path& path)
{
   #if defined(__APPLE__)
    // macOS volumes can differ in case sensitivity. Resolve once, outside the set comparator.
    std::error_code error;
    auto resolved = fs::canonical (path, error);
    if (! error) return resolved;
   #endif
    return path;
}

int comparePaths (const fs::path& a, const fs::path& b)
{
   #if defined(_WIN32)
    const int order = CompareStringOrdinal (a.c_str(), -1, b.c_str(), -1, TRUE);
    if (order != 0) return order - CSTR_EQUAL;
   #endif
    return a.compare (b);
}

std::optional<AriaBank> parseBank (const fs::path& bankFile, const fs::path& loaded)
{
    // ARIA manifests can place <Key> and <AriaBank> next to each other.
    pugi::xml_document xml;
    if (! xml.load_file (dusk::fs::nativeIOPath (bankFile).c_str(),
                         pugi::parse_default | pugi::parse_fragment))
        return std::nullopt;

    const auto root = xml.child ("AriaBank");
    if (! root)
        return std::nullopt;

    AriaBank bank;
    bank.bankFile = bankFile;
    bank.bankDir  = bankFile.parent_path();
    bank.bankName = root.attribute ("name").value();
    bank.vendor   = root.attribute ("vendor").value();

    // The sampler restores by SFZ path, so the first declaration owns its name and skin.
    const auto less = [] (const fs::path& a, const fs::path& b) { return comparePaths (a, b) < 0; };
    std::set<fs::path, decltype (less)> seen (less);
    const auto loadedPath = comparisonPath (loaded);
    for (const auto& node : root.children ("AriaProgram"))
    {
        AriaProgram program;
        program.sfzFile = AriaBank::resolveResource (bank.bankDir, node.child ("AriaElement").attribute ("path").value());
        if (program.sfzFile.empty()) continue;
        const auto [path, inserted] = seen.insert (comparisonPath (program.sfzFile));
        if (! inserted) continue;
        program.name = node.attribute ("name").value();
        program.guiFile = AriaBank::resolveResource (bank.bankDir, node.attribute ("gui").value());
        if (comparePaths (*path, loadedPath) == 0)
            bank.selectedIndex = static_cast<int> (bank.programs.size());
        bank.programs.push_back (std::move (program));
    }

    return bank;
}
}

std::optional<AriaBank> AriaBank::tryLoadFromSfz (const std::filesystem::path& sfzFile)
{
    std::error_code error;
    const auto loaded = fs::absolute (sfzFile, error).lexically_normal();
    if (error || ! fs::is_regular_file (dusk::fs::nativeIOPath (loaded), error))
        return std::nullopt;
    if (dusk::fs::matchesWildcard (loaded.filename().u8string(), "*.bank.xml"))
        return parseBank (loaded, loaded);

    auto dir = loaded.parent_path();
    for (int level = 0; level < 4 && ! dir.empty(); ++level)
    {
        for (const auto& file : dusk::fs::findChildFiles (dusk::fs::nativeIOPath (dir), "*.bank.xml", false))
            if (auto bank = parseBank (dir / file.filename(), loaded); bank && bank->selectedIndex >= 0)
                return bank;
        const auto parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }
    return std::nullopt;
}
} // namespace duskstudio
