// A VST3 the standard (JUCE) host saved reopens in the native VST3 host: the
// class it named by JUCE's hashes resolves in the module, its JUCE-written
// state restores, and the standard host refuses VST3 altogether.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <juce_audio_processors/juce_audio_processors.h>

#include "engine/PluginManager.h"
#include "engine/PluginSlot.h"
#include "engine/vst3/NativeVst3Slot.h"
#include "engine/vst3/Vst3Bundle.h"
#include "engine/vst3/Vst3Instance.h"
#include "engine/vst3/Vst3StandardHostState.h"
#include "fixtures/MappedVst3Probe.h"
#include "foundation/Base64.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
namespace standardhost = duskstudio::vst3::standardhost;
namespace stateblob = duskstudio::vst3::stateblob;
using Catch::Matchers::WithinAbs;
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint32_t kSplitStateGain = 200;

// JUCE's hash of the Every-CC instrument's class id, as its VST3 host stored it.
constexpr std::int32_t kEveryCcStandardHostUid = -426199743;

// JUCE's deprecated hash runs over the factory's TUID bytes as they lie on this
// platform: COM order on Windows, each char widened with the platform's sign.
std::int32_t everyCcDeprecatedUid()
{
    static constexpr std::uint32_t words[] = { 0x4E1B9C27, 0x7A3F4C85, 0xB6D20E91, 0x5C8A13F4 };
    const auto byte = [] (int word, int shift) { return (char) ((words[word] >> shift) & 0xff); };
   #if defined(_WIN32)
    const char tuid[16] = { byte (0, 0), byte (0, 8), byte (0, 16), byte (0, 24),
                            byte (1, 16), byte (1, 24), byte (1, 0), byte (1, 8),
                            byte (2, 24), byte (2, 16), byte (2, 8), byte (2, 0),
                            byte (3, 24), byte (3, 16), byte (3, 8), byte (3, 0) };
   #else
    const char tuid[16] = { byte (0, 24), byte (0, 16), byte (0, 8), byte (0, 0),
                            byte (1, 24), byte (1, 16), byte (1, 8), byte (1, 0),
                            byte (2, 24), byte (2, 16), byte (2, 8), byte (2, 0),
                            byte (3, 24), byte (3, 16), byte (3, 8), byte (3, 0) };
   #endif
    std::uint32_t value = 0;
    for (const char c : tuid) value = value * 31 + (std::uint32_t) c;
    return (std::int32_t) value;
}

const duskstudio::vst3::PluginDesc& everyCcClass (const duskstudio::vst3::Vst3Bundle& bundle)
{
    for (const auto& plugin : bundle.plugins())
        if (plugin.name == duskstudio::test::everyccvst3::kName) return plugin;
    FAIL ("the panic probe module lost its Every-CC class");
    return bundle.plugins().front();
}

Bytes standardHostState (const stateblob::Streams& streams, bool controllerOnly)
{
    juce::XmlElement state ("VST3PluginState");
    if (! controllerOnly)
        state.createNewChildElement ("IComponent")
            ->addTextElement (juce::MemoryBlock (streams.component, streams.componentSize).toBase64Encoding());
    state.createNewChildElement ("IEditController")
        ->addTextElement (juce::MemoryBlock (streams.controller, streams.controllerSize).toBase64Encoding());
    juce::MemoryBlock block;
    juce::AudioProcessor::copyXmlToBinary (state, block);
    const auto* data = static_cast<const std::uint8_t*> (block.getData());
    return Bytes (data, data + block.getSize());
}

double gainAfterLoading (const Bytes& state)
{
    duskstudio::vst3::Vst3Bundle bundle;
    duskstudio::vst3::Vst3Instance instance;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_SPLIT_STATE_VST3_FIXTURE_PATH, error));
    REQUIRE (instance.create (bundle, bundle.plugins().front().id, error));
    REQUIRE (instance.activate (48000.0, 64, error));
    REQUIRE (instance.loadState (state));
    double gain = -1.0;
    REQUIRE (instance.getParamValue (kSplitStateGain, gain));
    return gain;
}
} // namespace

TEST_CASE ("Vst3Bundle gives each class the ids JUCE's VST3 host gave it", "[vst3][bundle][standardhost]")
{
    duskstudio::vst3::Vst3Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_PANIC_PROBE_VST3_FIXTURE_PATH, error));
    const auto& everyCc = everyCcClass (bundle);
    CHECK (everyCc.standardHostUid == kEveryCcStandardHostUid);
    CHECK (everyCc.standardHostDeprecatedUid == everyCcDeprecatedUid());
    for (const auto& plugin : bundle.plugins())
        if (plugin.id != everyCc.id)
            CHECK (plugin.standardHostUid != everyCc.standardHostUid);
}

TEST_CASE ("A migrated VST3 reference loads the class the standard host had", "[vst3][slot][standardhost]")
{
    duskstudio::vst3::Vst3Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_PANIC_PROBE_VST3_FIXTURE_PATH, error));
    const auto expectedId = everyCcClass (bundle).id;
    const auto fixture = std::filesystem::u8path (DUSKSTUDIO_PANIC_PROBE_VST3_FIXTURE_PATH);

    duskstudio::vst3::NativeVst3Slot slot;
    SECTION ("by JUCE's hash of the id in its canonical order")
    {
        REQUIRE (slot.load (fixture, 48000.0, 64, error, standardhost::classReference (kEveryCcStandardHostUid, 0)));
        CHECK (slot.getPluginId() == expectedId);
        CHECK (slot.isLoadedInstrument());
    }
    SECTION ("by JUCE's older hash alone")
    {
        REQUIRE (slot.load (fixture, 48000.0, 64, error, standardhost::classReference (0, everyCcDeprecatedUid())));
        CHECK (slot.getPluginId() == expectedId);
    }
    SECTION ("a class the module no longer has")
    {
        CHECK_FALSE (slot.load (fixture, 48000.0, 64, error, standardhost::classReference (1, 1)));
        CHECK (error.find ("class this session saved") != std::string::npos);
        CHECK_FALSE (slot.isLoaded());
    }
}

TEST_CASE ("A VST3 state the standard host saved restores in the native host", "[vst3][standardhost][state]")
{
    duskstudio::vst3::Vst3Bundle bundle;
    duskstudio::vst3::Vst3Instance edited;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_SPLIT_STATE_VST3_FIXTURE_PATH, error));
    REQUIRE (edited.create (bundle, bundle.plugins().front().id, error));
    REQUIRE (edited.activate (48000.0, 64, error));
    edited.setParamValue (kSplitStateGain, 0.8);
    REQUIRE (edited.flushPendingWrites());
    Bytes native;
    REQUIRE (edited.saveState (native));
    stateblob::Streams streams;
    REQUIRE (stateblob::unpack (native, streams));
    REQUIRE (streams.controllerSize > 0);

    duskstudio::PluginDescriptor descriptor;
    descriptor.formatName = "VST3";
    descriptor.backend = duskstudio::PluginBackend::JuceLegacy;
    descriptor.location = DUSKSTUDIO_SPLIT_STATE_VST3_FIXTURE_PATH;
    const auto migrate = [&descriptor, &streams] (bool controllerOnly)
    {
        const auto standard = standardHostState (streams, controllerOnly);
        const auto text = juce::MemoryBlock (standard.data(), standard.size()).toBase64Encoding().toStdString();
        standardhost::NativeReference moved;
        REQUIRE (standardhost::migrate (descriptor, text, moved));
        return dusk::base64::decode (moved.stateBase64.data(), moved.stateBase64.size());
    };

    SECTION ("component and controller")
    {
        const auto restored = migrate (false);
        CHECK (restored == native);
        CHECK_THAT (gainAfterLoading (restored), WithinAbs (0.8, 1e-6));
    }

    SECTION ("controller only")
    {
        CHECK_THAT (gainAfterLoading (migrate (true)), WithinAbs (0.8, 1e-6));
    }
}

TEST_CASE ("The standard host refuses VST3 where the native host runs it", "[plugin][slot][vst3][regression]")
{
    const auto missing = juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("dusk-standard-host-refuses.vst3");
    duskstudio::PluginDescriptor descriptor;
    descriptor.name = "Refused";
    descriptor.formatName = "VST3";
    descriptor.location = missing.getFullPathName().toStdString();
    const juce::String state = "c2F2ZWQtc3RhdGU=";

    duskstudio::PluginManager manager;
    duskstudio::PluginSlot slot;
    slot.setManager (manager);
    slot.prepareToPlay (48000.0, 64);
    REQUIRE_FALSE (manager.standardHostRunsVst3());
    const juce::String refusal = "VST3 plug-ins load through Dusk Studio's own VST3 host";

    juce::String error;
    CHECK_FALSE (slot.loadFromFile (missing, error));
    CHECK (error == refusal);

    error.clear();
    CHECK_FALSE (slot.loadFromDescriptor (descriptor, error));
    CHECK (error == refusal);

    bool completed = false, succeeded = true;
    juce::String asyncError;
    slot.loadFromDescriptorAsync (descriptor, [&] (bool ok, juce::String err)
    {
        completed = true;
        succeeded = ok;
        asyncError = err;
    });
    CHECK (completed);
    CHECK_FALSE (succeeded);
    CHECK (asyncError == refusal);
    CHECK_FALSE (slot.isAsyncLoadPending());

    // A restore keeps the reference and its bytes for the next save.
    error.clear();
    CHECK_FALSE (slot.restoreFromSavedState (descriptor, {}, state, error));
    CHECK (error.startsWith (refusal));
    CHECK (slot.isOffline());
    REQUIRE (slot.getDescriptorForSave (0).has_value());
    CHECK (*slot.getDescriptorForSave (0) == descriptor);
    CHECK (slot.getStateBase64ForSave (0) == state);
    CHECK_FALSE (slot.isLoaded());

    // Tests that drive the standard host through VST3 fixtures reach the loader.
    manager.allowStandardHostVst3ForTests (true);
    error.clear();
    CHECK_FALSE (slot.loadFromDescriptor (descriptor, error));
    CHECK (error.isNotEmpty());
    CHECK_FALSE (error.startsWith (refusal));
}
