// Sessions saved while a VST3 ran in the standard (JUCE) host move onto the
// native VST3 host's keys. The standard-host blobs here are written by JUCE
// itself, the way its VST3 host's getStateInformation writes them, so the
// reading is held to the real format rather than to a copy of it.

#include <catch2/catch_test_macros.hpp>

#include <juce_audio_processors/juce_audio_processors.h>

#include "engine/vst3/Vst3StandardHostState.h"
#include "foundation/Base64.h"

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace
{
namespace standardhost = duskstudio::vst3::standardhost;
namespace stateblob = duskstudio::vst3::stateblob;
using duskstudio::PluginBackend;
using duskstudio::PluginDescriptor;
using Bytes = std::vector<std::uint8_t>;

Bytes bytesOf (std::string_view text) { return Bytes (text.begin(), text.end()); }

Bytes everyByte()
{
    Bytes all;
    for (int value = 0; value < 256; ++value) all.push_back ((std::uint8_t) value);
    return all;
}

// What JUCE's VST3 host saves: a VST3PluginState element holding each stream
// its plug-in gave in MemoryBlock base64, through copyXmlToBinary.
Bytes standardHostState (const Bytes* component, const Bytes* controller)
{
    juce::XmlElement state ("VST3PluginState");
    if (component != nullptr)
        state.createNewChildElement ("IComponent")
            ->addTextElement (juce::MemoryBlock (component->data(), component->size()).toBase64Encoding());
    if (controller != nullptr)
        state.createNewChildElement ("IEditController")
            ->addTextElement (juce::MemoryBlock (controller->data(), controller->size()).toBase64Encoding());
    juce::MemoryBlock block;
    juce::AudioProcessor::copyXmlToBinary (state, block);
    const auto* data = static_cast<const std::uint8_t*> (block.getData());
    return Bytes (data, data + block.getSize());
}

// The plugin_state text the standard slot saved for those bytes.
std::string sessionText (const Bytes& state)
{
    return juce::MemoryBlock (state.data(), state.size()).toBase64Encoding().toStdString();
}

Bytes componentOf (const Bytes& native)
{
    stateblob::Streams streams;
    REQUIRE (stateblob::unpack (native, streams));
    return Bytes (streams.component, streams.component + streams.componentSize);
}

Bytes controllerOf (const Bytes& native)
{
    stateblob::Streams streams;
    REQUIRE (stateblob::unpack (native, streams));
    return Bytes (streams.controller, streams.controller + streams.controllerSize);
}

PluginDescriptor standardVst3()
{
    PluginDescriptor descriptor;
    descriptor.name = "Saved Synth";
    descriptor.formatName = "VST3";
    descriptor.backend = PluginBackend::JuceLegacy;
    descriptor.location = "/plugins/Saved Synth.vst3";
    descriptor.uniqueId = -426199743;
    descriptor.deprecatedUid = 1234567;
    return descriptor;
}
} // namespace

TEST_CASE ("A standard-host VST3 state becomes the native host's blob stream for stream",
           "[vst3][standardhost][state]")
{
    const auto component = everyByte();
    const auto controller = bytesOf ("controller-private \x01\x02\xfe\xff data");

    SECTION ("both streams")
    {
        Bytes native;
        REQUIRE (standardhost::stateToNative (standardHostState (&component, &controller), native));
        REQUIRE (native.size() >= 4);
        CHECK (Bytes (native.begin(), native.begin() + 4) == bytesOf ("DV31"));
        CHECK (componentOf (native) == component);
        CHECK (controllerOf (native) == controller);
    }

    SECTION ("a plug-in whose controller kept no state of its own")
    {
        Bytes native;
        REQUIRE (standardhost::stateToNative (standardHostState (&component, nullptr), native));
        CHECK (componentOf (native) == component);
        CHECK (controllerOf (native).empty());
    }

    SECTION ("a component that wrote no bytes still restores, as JUCE restored it")
    {
        const Bytes none;
        Bytes native;
        REQUIRE (standardhost::stateToNative (standardHostState (&none, &controller), native));
        CHECK (componentOf (native).empty());
        CHECK (controllerOf (native) == controller);
    }

    SECTION ("no component stream keeps the controller state")
    {
        Bytes native { 1, 2, 3 };
        REQUIRE (standardhost::stateToNative (standardHostState (nullptr, &controller), native));
        stateblob::Streams streams;
        REQUIRE (stateblob::unpack (native, streams));
        CHECK_FALSE (streams.hasComponent);
        CHECK (controllerOf (native) == controller);
    }

    SECTION ("an empty controller stream still belongs to the controller")
    {
        const Bytes empty;
        Bytes native;
        REQUIRE (standardhost::stateToNative (standardHostState (nullptr, &empty), native));
        stateblob::Streams streams;
        REQUIRE (stateblob::unpack (native, streams));
        CHECK_FALSE (streams.hasComponent);
        CHECK (streams.controllerSize == 0);
    }

    SECTION ("a state document with neither stream")
    {
        Bytes native { 1, 2, 3 };
        REQUIRE (standardhost::stateToNative (standardHostState (nullptr, nullptr), native));
        CHECK (native.empty());
    }

    SECTION ("no state at all")
    {
        Bytes native { 1, 2, 3 };
        REQUIRE (standardhost::stateToNative ({}, native));
        CHECK (native.empty());
    }
}

TEST_CASE ("Bytes JUCE's VST3 host could not have written are not converted",
           "[vst3][standardhost][state]")
{
    const auto component = everyByte();
    const auto valid = standardHostState (&component, nullptr);
    Bytes native;

    SECTION ("another plug-in format's state")
    {
        juce::XmlElement other ("PARAMETERS");
        other.setAttribute ("gain", 0.5);
        juce::MemoryBlock block;
        juce::AudioProcessor::copyXmlToBinary (other, block);
        const auto* data = static_cast<const std::uint8_t*> (block.getData());
        CHECK_FALSE (standardhost::stateToNative (Bytes (data, data + block.getSize()), native));
    }

    SECTION ("a root whose name only starts like the expected name")
    {
        juce::XmlElement other ("VST3PluginStateUnknown");
        juce::MemoryBlock block;
        juce::AudioProcessor::copyXmlToBinary (other, block);
        const auto* data = static_cast<const std::uint8_t*> (block.getData());
        CHECK_FALSE (standardhost::stateToNative (Bytes (data, data + block.getSize()), native));
    }

    SECTION ("raw bytes")
    {
        CHECK_FALSE (standardhost::stateToNative (bytesOf ("not a JUCE state at all"), native));
        CHECK_FALSE (standardhost::stateToNative (Bytes (valid.begin(), valid.begin() + 8), native));
    }

    SECTION ("bytes outside the declared XML envelope")
    {
        auto extended = valid;
        extended.push_back (1);
        auto unterminated = valid;
        unterminated.pop_back();
        CHECK_FALSE (standardhost::stateToNative (extended, native));
        CHECK_FALSE (standardhost::stateToNative (unterminated, native));
    }

    SECTION ("a stream that is not MemoryBlock base64")
    {
        auto broken = valid;
        const std::string text (broken.begin(), broken.end());
        const auto at = text.find ("<IComponent>") + std::string ("<IComponent>").size();
        broken[at] = '!';
        CHECK_FALSE (standardhost::stateToNative (broken, native));
    }

    SECTION ("an element that never closes")
    {
        auto cut = valid;
        const std::string text (cut.begin(), cut.end());
        cut.resize (text.find ("</IComponent>"));
        CHECK_FALSE (standardhost::stateToNative (cut, native));
    }
}

TEST_CASE ("A standard-host VST3 slot moves to the native keys with its state",
           "[vst3][standardhost][session]")
{
    const auto component = everyByte();
    const auto controller = bytesOf ("ctrl");
    const auto state = standardHostState (&component, &controller);
    const auto descriptor = standardVst3();

    standardhost::NativeReference moved;
    REQUIRE (standardhost::migrate (descriptor, sessionText (state), moved));
    CHECK (moved.path == descriptor.location);
    std::int32_t uid = 0, deprecatedUid = 0;
    REQUIRE (standardhost::parseClassReference (moved.pluginId, uid, deprecatedUid));
    CHECK (uid == descriptor.uniqueId);
    CHECK (deprecatedUid == descriptor.deprecatedUid);
    const auto native = dusk::base64::decode (moved.stateBase64.data(), moved.stateBase64.size());
    CHECK (componentOf (native) == component);
    CHECK (controllerOf (native) == controller);

    SECTION ("legacy descriptor XML preserves escaped path, version and class hashes")
    {
        const auto legacy = standardhost::readLegacyDescriptor (
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<PLUGIN name=\"Test\" format=\"VST3\" version=\"1.2&amp;3\" "
            "file=\"/plugins/&#x1f3b9; &amp; &quot;test&quot;.vst3\" uniqueId=\"80000001\" uid=\"1234\"/>\n");
        REQUIRE (legacy);
        CHECK (legacy->location == "/plugins/\xf0\x9f\x8e\xb9 & \"test\".vst3");
        CHECK (legacy->version == "1.2&3");
        CHECK (legacy->uniqueId == std::numeric_limits<std::int32_t>::min() + 1);
        CHECK (legacy->deprecatedUid == 0x1234);
        standardhost::NativeReference fromXml;
        REQUIRE (standardhost::migrate (*legacy, sessionText (state), fromXml));
        CHECK (fromXml.path == legacy->location);
        CHECK (fromXml.stateBase64 == moved.stateBase64);
    }

    SECTION ("a legacy picker reference already names a native class")
    {
        CHECK_FALSE (standardhost::readLegacyDescriptor (
            "<PLUGIN format='VST3' file='/plugins/Synth.vst3&#10;0123456789abcdef' uid='1234'/>"));
    }

    SECTION ("older XML without a uniqueId uses the deprecated hash")
    {
        const auto legacy = standardhost::readLegacyDescriptor (
            "<PLUGIN format='VST3' file='/plugins/Synth.vst3' uid='ffffffff'></PLUGIN>");
        REQUIRE (legacy);
        CHECK (legacy->uniqueId == 0);
        CHECK (legacy->deprecatedUid == -1);
    }

    SECTION ("state a session holds in RFC 4648 base64 reads the same")
    {
        standardhost::NativeReference again;
        REQUIRE (standardhost::migrate (descriptor, dusk::base64::encode (state.data(), state.size()), again));
        CHECK (again.stateBase64 == moved.stateBase64);
    }

    SECTION ("a location naming the module inside the bundle moves to the bundle")
    {
        auto inner = descriptor;
        inner.location = "/plugins/Saved Synth.vst3/Contents/x86_64-linux/Saved Synth.so";
        standardhost::NativeReference fromInner;
        REQUIRE (standardhost::migrate (inner, sessionText (state), fromInner));
        CHECK (fromInner.path == "/plugins/Saved Synth.vst3");
    }

    SECTION ("a plug-in that saved nothing moves with no state")
    {
        for (const auto& empty : { std::string(), sessionText ({}) })
        {
            standardhost::NativeReference bare;
            REQUIRE (standardhost::migrate (descriptor, empty, bare));
            CHECK (bare.stateBase64.empty());
            CHECK (bare.path == descriptor.location);
        }
    }
}

TEST_CASE ("A slot that cannot move keeps its standard-host reference untouched",
           "[vst3][standardhost][session]")
{
    const auto component = everyByte();
    const auto text = sessionText (standardHostState (&component, nullptr));
    standardhost::NativeReference untouched { "path", "id", "state" };
    const auto unchanged = [&untouched]
    {
        return untouched.path == "path" && untouched.pluginId == "id" && untouched.stateBase64 == "state";
    };

    auto descriptor = standardVst3();
    SECTION ("malformed or unrelated legacy descriptors are rejected")
    {
        for (const auto* xml : { "<PLUGIN format='VST3' file='/test.vst3'",
                                 "<PLUGIN format='VST3' file='/test.vst3'>",
                                 "<PLUGIN format='VST3' file='/test.vst3' uid='try' />",
                                 "<PLUGIN format='LV2' file='urn:other' />" })
            CHECK_FALSE (standardhost::readLegacyDescriptor (xml));
    }
    SECTION ("unreadable session text")
    {
        CHECK_FALSE (standardhost::migrate (descriptor, "12.not-legacy-base64!", untouched));
        CHECK (unchanged());
    }
    SECTION ("a state that is not JUCE's VST3 state")
    {
        const auto other = bytesOf ("opaque");
        CHECK_FALSE (standardhost::migrate (descriptor, sessionText (other), untouched));
        CHECK (unchanged());
    }
    SECTION ("another format")
    {
        descriptor.formatName = "LV2";
        CHECK_FALSE (standardhost::migrate (descriptor, text, untouched));
        CHECK (unchanged());
    }
    SECTION ("a native row")
    {
        descriptor.backend = PluginBackend::Native;
        CHECK_FALSE (standardhost::migrate (descriptor, text, untouched));
        CHECK (unchanged());
    }
    SECTION ("no location")
    {
        descriptor.location.clear();
        CHECK_FALSE (standardhost::migrate (descriptor, text, untouched));
        CHECK (unchanged());
    }
}

TEST_CASE ("A migrated VST3 names its class by JUCE's two hashes",
           "[vst3][standardhost][session]")
{
    static constexpr auto lowest = std::numeric_limits<std::int32_t>::min();
    static constexpr auto highest = std::numeric_limits<std::int32_t>::max();
    for (const auto& ids : { std::pair<std::int32_t, std::int32_t> { 0, 0 },
                             { -426199743, 7 }, { lowest, highest }, { highest, lowest } })
    {
        std::int32_t uid = 1, deprecatedUid = 1;
        REQUIRE (standardhost::parseClassReference (standardhost::classReference (ids.first, ids.second),
                                                    uid, deprecatedUid));
        CHECK (uid == ids.first);
        CHECK (deprecatedUid == ids.second);
    }

    for (const char* text : { "", "standard-vst3:", "standard-vst3:1", "standard-vst3:1:",
                              "standard-vst3::1", "standard-vst3:a:1", "standard-vst3:1:2:3",
                              "standard-vst3:2147483648:0", "standard-vst3:-:0",
                              "4E1B9C277A3F4C85B6D20E915C8A13F4" })
    {
        std::int32_t uid = 0, deprecatedUid = 0;
        CHECK_FALSE (standardhost::parseClassReference (text, uid, deprecatedUid));
    }
}
