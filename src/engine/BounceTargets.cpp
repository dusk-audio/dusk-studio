#include "BounceEngine.h"
#include "../foundation/Fs.h"

#include <system_error>

namespace duskstudio
{
bool BounceEngine::isFileThere (const std::filesystem::path& file)
{
    std::error_code ignored;
    return std::filesystem::is_regular_file (dusk::fs::nativeIOPath (file), ignored);
}

std::vector<BounceEngine::StemDestination> BounceEngine::collectStemTargets (const Session& session,
                                                                             const std::filesystem::path& base)
{
    std::vector<StemDestination> targets;
    visitStemRoutes (session, [&] (StemTarget::Kind kind, int index, const std::string& tag, const std::string& name)
    {
        auto file = kind == StemTarget::Kind::Track ? stemOutputFile (base, index, name)
                                                    : namedStemOutputFile (base, tag, name);
        const bool replaces = isFileThere (file);
        targets.push_back ({ kind, index, std::move (file), replaces });
    });
    return targets;
}
} // namespace duskstudio
