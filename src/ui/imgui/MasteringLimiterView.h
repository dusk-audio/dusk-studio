#pragma once

#include "DuskPanelWindow.h"

#include <memory>

namespace duskstudio
{
struct MasteringParams;
class BrickwallLimiter;
} // namespace duskstudio

namespace duskstudio::imgui
{
std::unique_ptr<DuskPanelView> makeMasteringLimiterView (MasteringParams& params,
                                                         BrickwallLimiter& limiter);
} // namespace duskstudio::imgui
