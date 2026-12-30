#pragma once

#include "../../session/Session.h"

#include <cstdint>
#include <filesystem>
#include <optional>

namespace duskstudio::scenario
{
class ScenarioContext;

// Load a mono region through the session reader using the case's scratch directory.
std::optional<AudioRegion> loadMonoFixtureRegion (ScenarioContext& ctx,
                                                  const std::filesystem::path& audio,
                                                  std::int64_t frames);
} // namespace duskstudio::scenario
