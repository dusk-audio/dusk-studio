#include "AriaBank.h"

#include "../../foundation/Fs.h"

#include <pugixml.hpp>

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

bool matchingPath (const fs::path& program, const fs::path& loaded)
{
   #if defined(_WIN32) || defined(__APPLE__)
    return dusk::text::toLowerCaseLatin (program.generic_u8string())
        == dusk::text::toLowerCaseLatin (loaded.generic_u8string());
   #else
    return program == loaded;
   #endif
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

    for (const auto& node : root.children ("AriaProgram"))
    {
        AriaProgram program;
        program.sfzFile = AriaBank::resolveResource (bank.bankDir, node.child ("AriaElement").attribute ("path").value());
        if (program.sfzFile.empty())
            continue;
        program.name = node.attribute ("name").value();
        program.guiFile = AriaBank::resolveResource (bank.bankDir, node.attribute ("gui").value());
        if (bank.selectedIndex < 0 && matchingPath (program.sfzFile, loaded))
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
