#pragma once

#include "../../engine/multisample/AriaBank.h"
#include "../../foundation/Text.h"

namespace duskstudio
{
inline std::filesystem::path resolveSoundfontFile (const std::filesystem::path& file)
{
    if (! dusk::text::endsWith (dusk::text::toLowerCase (file.filename().u8string()), ".bank.xml"))
        return file;
    const auto bank = AriaBank::tryLoadFromSfz (file);
    return bank && ! bank->programs.empty() ? bank->programs.front().sfzFile : std::filesystem::path {};
}
} // namespace duskstudio
