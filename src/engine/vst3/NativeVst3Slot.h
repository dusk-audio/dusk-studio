#pragma once

#include "Vst3Bundle.h"
#include "Vst3Instance.h"
#include "Vst3StandardHostReference.h"
#include "../hosting/NativeInsertSlot.h"

#include <cstdint>

namespace duskstudio::vst3
{
struct Vst3SlotTraits
{
    using Bundle   = Vst3Bundle;
    using Instance = Vst3Instance;
    static constexpr const char* bundleNoun = "module";

    static bool pickPlugin (const Vst3Bundle& b, const std::string& requestedId,
                            std::string& idOut, std::string& errorOut)
    {
        std::int32_t uid = 0, deprecatedUid = 0;
        if (standardhost::parseClassReference (requestedId, uid, deprecatedUid))
        {
            // As JUCE's host matched it: either of its hashes names the class.
            for (const auto& d : b.plugins())
                if (d.standardHostUid == uid || d.standardHostDeprecatedUid == deprecatedUid)
                { idOut = d.id; return true; }
            errorOut = "module no longer advertises the class this session saved";
            return false;
        }
        if (! requestedId.empty())
        {
            for (const auto& d : b.plugins())
                if (d.id == requestedId) { idOut = requestedId; return true; }
            errorOut = "module no longer advertises class '" + requestedId + "'";
            return false;
        }
        // First audio effect class; instruments need a source, not an insert.
        for (const auto& d : b.plugins())
            if (! d.isInstrument) { idOut = d.id; return true; }
        errorOut = "no effect class in module";
        return false;
    }
};

// VST3 insert slot - the shared NativeInsertSlot plus parameter forwarding
// (normalized values; mirrors NativeClapSlot's surface).
class NativeVst3Slot final : public hosting::NativeInsertSlot<Vst3SlotTraits>
{
public:
    // Parameters (message thread for read/enumerate; setParamValue is the control
    // entry - queued and applied on the next audio block). No-op / empty when unloaded.
    int paramCount() const noexcept { return instance != nullptr ? instance->paramCount() : 0; }
    const Vst3Instance::ParamInfo* paramInfo (int index) const noexcept
        { return instance != nullptr ? instance->paramInfo (index) : nullptr; }
    std::vector<std::optional<std::uint32_t>> legacyParameterOrder() const
        { return instance != nullptr ? instance->legacyParameterOrder()
                                     : std::vector<std::optional<std::uint32_t>> {}; }
    bool matchesLegacyBinding (const std::string& classReference, const std::string& version) const
    {
        std::string id, error;
        if (bundle == nullptr || classReference.empty() || version.empty()
            || ! Vst3SlotTraits::pickPlugin (*bundle, classReference, id, error) || id != getPluginId())
            return false;
        for (const auto& plugin : bundle->plugins())
            if (plugin.id == id)
                return plugin.version == version;
        return false;
    }
    void queueParamIdBinding (std::uint32_t id, const std::string& pluginClass, float frac) noexcept
    {
        if (id < kDirectBindingId && pluginClass == getPluginId())
            queueParamBinding (id | kDirectBindingId, frac);
    }
    bool getParamValue (uint32_t id, double& out) const
        { return instance != nullptr && instance->getParamValue (id, out); }
    void setParamValue (uint32_t id, double value)
        { if (instance != nullptr) instance->setParamValue (id, value); }
    // Message thread (engine drain timer); see Vst3Instance.
    void moveWaitingChanges()
        { if (instance != nullptr) instance->moveWaitingChanges(); }

    // MIDI Learn: the editor knob the user moved last (-1 = none).
    int lastTouchedParamIndex() const noexcept
        { return instance != nullptr ? instance->lastTouchedParamIndex() : -1; }

    // True once after the plugin signalled a latency change (see Vst3Instance).
    bool consumeLatencyChanged() noexcept
        { return instance != nullptr && instance->consumeLatencyChanged(); }

protected:
    // MIDI binding: VST3 parameters are normalized - the fraction maps directly.
    void applyParamBinding (uint32_t paramIndex, float frac) override
    {
        if ((paramIndex & kDirectBindingId) != 0)
        {
            const auto id = paramIndex & ~kDirectBindingId;
            for (int i = 0; i < paramCount(); ++i)
                if (const auto* p = paramInfo (i); p != nullptr && p->id == id)
                {
                    if (! p->isReadOnly) setParamValue (id, (double) frac);
                    break;
                }
            return;
        }
        const auto* p = paramInfo ((int) paramIndex);
        if (p == nullptr) return;
        setParamValue (p->id, (double) frac);
    }

private:
    // SDK ParamIDs use 31 bits, leaving the top bit to tag ID-addressed
    // writes in the same SPSC queue as the existing ordinal bindings.
    static constexpr std::uint32_t kDirectBindingId = 0x80000000u;
};
} // namespace duskstudio::vst3
