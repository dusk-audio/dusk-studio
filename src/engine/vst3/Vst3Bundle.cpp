#include "Vst3Bundle.h"

#include <public.sdk/source/vst/hosting/module.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>

#include <algorithm>

namespace duskstudio::vst3
{
namespace
{
// JUCE's getHashForRange. Each element widens the way JUCE's did, so a signed
// char of the raw id sign-extends exactly as it did there.
template <typename Range>
std::int32_t standardHostHash (const Range& range) noexcept
{
    std::uint32_t value = 0;
    for (const auto& item : range)
        value = value * 31 + (std::uint32_t) item;
    return (std::int32_t) value;
}
} // namespace

struct Vst3Bundle::Impl
{
    VST3::Hosting::Module::Ptr module;
};

Vst3Bundle::Vst3Bundle() : impl (std::make_unique<Impl>()) {}
Vst3Bundle::~Vst3Bundle() { unload(); }

bool Vst3Bundle::isLoaded() const noexcept { return impl->module != nullptr; }
void* Vst3Bundle::module() const noexcept { return impl->module.get(); }

bool Vst3Bundle::load (const std::string& path, std::string& errorOut)
{
    unload();

    std::string err;
    auto mod = VST3::Hosting::Module::create (path, err);
    if (! mod)
    {
        errorOut = err.empty() ? ("failed to load module: " + path) : err;
        return false;
    }

    descriptors.clear();
    for (const auto& ci : mod->getFactory().classInfos())
    {
        // Only audio-effect classes are hostable plugins; the factory also lists
        // controller / service classes that don't stand alone.
        if (ci.category() != kVstAudioEffectClass)
            continue;

        PluginDesc d;
        d.id            = ci.ID().toString();
        d.name          = ci.name();
        d.vendor        = ci.vendor();
        d.version       = ci.version();
        d.subCategories = ci.subCategoriesString();
        const auto& subs = ci.subCategories();
        d.isInstrument = std::find (subs.begin(), subs.end(), "Instrument") != subs.end();
        const auto& tuid = ci.ID().data();
        const Steinberg::FUID fuid (tuid);
        const Steinberg::uint32 canonical[] = { fuid.getLong1(), fuid.getLong2(),
                                                fuid.getLong3(), fuid.getLong4() };
        d.standardHostUid = standardHostHash (canonical);
        d.standardHostDeprecatedUid = standardHostHash (tuid);
        descriptors.push_back (std::move (d));
    }

    if (descriptors.empty())
    {
        errorOut = "no audio-effect classes in module: " + path;
        return false;   // module Ptr goes out of scope -> unloaded
    }

    impl->module = std::move (mod);
    modulePath   = path;
    return true;
}

void Vst3Bundle::unload()
{
    impl->module.reset();
    descriptors.clear();
    modulePath.clear();
}
} // namespace duskstudio::vst3
