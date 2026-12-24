#pragma once

#include <filesystem>
#include <stdexcept>

#if defined (_WIN32)
 #include <cstdlib>
#endif

namespace duskstudio::test
{
// Makes link lead to the folder target: a junction on Windows, which any account
// may create, and a symbolic link elsewhere.
inline void linkFolder (std::filesystem::path target, std::filesystem::path link)
{
   #if defined (_WIN32)
    const auto command = L"mklink /J \"" + link.make_preferred().native() + L"\" \""
                       + target.make_preferred().native() + L"\" >nul";
    if (_wsystem (command.c_str()) != 0) throw std::runtime_error ("could not create a junction");
   #else
    std::filesystem::create_directory_symlink (target, link);
   #endif
}
} // namespace duskstudio::test
