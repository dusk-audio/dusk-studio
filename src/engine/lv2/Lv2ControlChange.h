#pragma once

#include <cstdint>

namespace duskstudio::lv2
{
// The KXStudio control-input-port-change-request ABI is an LV2 extension
// outside the core headers. Plug-ins may request changes only during run().
struct ControlChangeRequest
{
    static constexpr const char* kUri = "http://kx.studio/ns/lv2ext/control-input-port-change-request";
    enum Status { success = 0, declined = 1, invalidPort = 2 };

    void* handle;
    Status (*requestChange) (void*, std::uint32_t, float);
};
} // namespace duskstudio::lv2
