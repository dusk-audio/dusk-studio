#include "BounceEngine.h"

namespace duskstudio
{
std::vector<BounceEngine::StemDestination> BounceEngine::collectStemTargets (const Session& session,
                                                                             const std::filesystem::path& base)
{
    std::vector<StemDestination> targets;
    visitStemRoutes (session, [&] (StemTarget::Kind kind, int index, const std::string& tag, const std::string& name)
    {
        auto file = kind == StemTarget::Kind::Track ? stemOutputFile (base, index, name)
                                                    : namedStemOutputFile (base, tag, name);
        targets.push_back ({ RenderDestination (std::move (file)), kind, index });
    });
    return targets;
}
} // namespace duskstudio
