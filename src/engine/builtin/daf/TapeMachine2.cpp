#include "DafExporterBridge.hpp"

#include "TapeMachineAccess.hpp"

#include <cmath>

namespace duskstudio::builtin
{
std::unique_ptr<DafPlugin> createTapeMachine2()
{
    return std::make_unique<DAF_NAMESPACE::ExporterBridge>();
}

std::array<float, 2> tapeMachineInputVu (const DafPlugin& tape) noexcept
{
    const auto* bridge = dynamic_cast<const DAF_NAMESPACE::ExporterBridge*> (&tape);
    void* instance = bridge != nullptr ? bridge->instancePointer() : nullptr;
    if (instance == nullptr)
        return {};

    const auto level = [instance] (auto read)
    {
        const float value = read != nullptr ? read (instance) : 0.0f;
        return value > 0.0f && std::isfinite (value) ? value : 0.0f;
    };
    return { level (tapeMachineGetInVuL), level (tapeMachineGetInVuR) };
}
} // namespace duskstudio::builtin
