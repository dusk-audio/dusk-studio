#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "foundation/Base64.h"
#include "session/Session.h"
#include "session/SessionSerializer.h"

#include <juce_core/juce_core.h>
#include <nlohmann/json.hpp>

using Catch::Matchers::WithinAbs;

namespace
{
juce::File makeTempSessionDir()
{
    auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                  .getChildFile ("dusk-studio-session-round-trip-"
                                    + juce::String (juce::Random::getSystemRandom().nextInt()));
    dir.createDirectory();
    return dir;
}
} // namespace

// Round-trip safety net for SessionSerializer. A real Patreon user opens
// a session, mutates a handful of audible parameters, saves, reloads —
// expects every parameter to come back exactly. Without this regression
// guard, a JSON-key rename or a missed field in serialise/deserialise
// silently zeros user data on next load.
TEST_CASE ("SessionSerializer round-trip preserves transport + per-track state",
           "[session][serializer]")
{
    using duskstudio::Session;
    using duskstudio::Track;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    Session a;
    a.tempoBpm.store (137.0f, std::memory_order_relaxed);

    auto& t0 = a.track (0);
    t0.name = "Kick";
    t0.mode.store ((int) Track::Mode::Mono, std::memory_order_relaxed);
    a.setTrackArmed (0, true);
    t0.strip.faderDb.store (-3.5f, std::memory_order_relaxed);
    t0.strip.pan.store (-0.25f, std::memory_order_relaxed);

    auto& t1 = a.track (1);
    t1.name = "Bass DI";
    t1.mode.store ((int) Track::Mode::Stereo, std::memory_order_relaxed);
    t1.strip.faderDb.store (1.5f, std::memory_order_relaxed);
    t1.strip.hpfFreq.store (80.0f, std::memory_order_relaxed);
    t1.strip.lfGainDb.store (2.0f, std::memory_order_relaxed);
    t1.strip.insertBypassed.store (true, std::memory_order_relaxed);
    t1.strip.auxSendsBypassed.store (true, std::memory_order_relaxed);

    auto& t2 = a.track (2);
    t2.name = "Vocal";
    t2.mode.store ((int) Track::Mode::Midi, std::memory_order_relaxed);
    t2.midiChannel.store (5, std::memory_order_relaxed);

    a.tempoMap.setPoints ({ { 0, 120.0f }, { 96000, 90.0f } });

    REQUIRE (SessionSerializer::save (a, target));
    REQUIRE (target.existsAsFile());

    Session b;
    REQUIRE (SessionSerializer::load (b, target));

    REQUIRE_THAT (b.tempoBpm.load (std::memory_order_relaxed),
                  WithinAbs (137.0f, 1e-4f));

    REQUIRE (b.tempoMap.points().size() == 2);
    REQUIRE (b.tempoMap.points()[0].timelineSamples == 0);
    REQUIRE_THAT (b.tempoMap.points()[0].bpm, WithinAbs (120.0f, 1e-4f));
    REQUIRE (b.tempoMap.points()[1].timelineSamples == 96000);
    REQUIRE_THAT (b.tempoMap.points()[1].bpm, WithinAbs (90.0f, 1e-4f));

    REQUIRE (b.track (0).name == "Kick");
    REQUIRE (b.track (0).mode.load (std::memory_order_relaxed) == (int) Track::Mode::Mono);
    // recordArmed is a per-take volatile flag; SessionSerializer
    // intentionally drops it on save (a session opens with no tracks
    // armed by default). No assertion here.
    REQUIRE_THAT (b.track (0).strip.faderDb.load (std::memory_order_relaxed),
                  WithinAbs (-3.5f, 1e-4f));
    REQUIRE_THAT (b.track (0).strip.pan.load (std::memory_order_relaxed),
                  WithinAbs (-0.25f, 1e-4f));

    REQUIRE (b.track (1).name == "Bass DI");
    REQUIRE (b.track (1).mode.load (std::memory_order_relaxed) == (int) Track::Mode::Stereo);
    REQUIRE_THAT (b.track (1).strip.faderDb.load (std::memory_order_relaxed),
                  WithinAbs (1.5f, 1e-4f));
    REQUIRE_THAT (b.track (1).strip.hpfFreq.load (std::memory_order_relaxed),
                  WithinAbs (80.0f, 1e-3f));
    REQUIRE_THAT (b.track (1).strip.lfGainDb.load (std::memory_order_relaxed),
                  WithinAbs (2.0f, 1e-4f));
    REQUIRE (b.track (1).strip.insertBypassed.load (std::memory_order_relaxed));
    REQUIRE_FALSE (b.track (0).strip.insertBypassed.load (std::memory_order_relaxed));
    REQUIRE (b.track (1).strip.auxSendsBypassed.load (std::memory_order_relaxed));
    REQUIRE_FALSE (b.track (0).strip.auxSendsBypassed.load (std::memory_order_relaxed));

    REQUIRE (b.track (2).name == "Vocal");
    REQUIRE (b.track (2).mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi);
    REQUIRE (b.track (2).midiChannel.load (std::memory_order_relaxed) == 5);

    dir.deleteRecursively();
}

// The MTC settings were written by the Audio Settings panel but never
// serialized, so chase / emit / frame rate reset on every reload. Absent keys
// must reset to the model default rather than inherit the previous session's.
TEST_CASE ("SessionSerializer round-trips the MTC sync settings",
           "[session][serializer][sync]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                        .getChildFile ("dusk-mtc-"
                                         + juce::String (juce::Random::getSystemRandom().nextInt()));
    dir.createDirectory();
    const struct ScopedDir { juce::File d; ~ScopedDir() { d.deleteRecursively(); } } scopedDir { dir };
    const auto target = dir.getChildFile ("session.json");

    Session a;
    a.setSessionDirectory (dir);
    a.externalTimeCodeChasesTransport.store (true, std::memory_order_relaxed);
    a.syncOutputEmitTimeCode.store (true, std::memory_order_relaxed);
    a.syncOutputTimeCodeFrameRate.store (2, std::memory_order_relaxed);
    REQUIRE (SessionSerializer::save (a, target));

    Session b;
    b.setSessionDirectory (dir);
    REQUIRE (SessionSerializer::load (b, target));
    REQUIRE (b.externalTimeCodeChasesTransport.load (std::memory_order_relaxed));
    REQUIRE (b.syncOutputEmitTimeCode.load (std::memory_order_relaxed));
    REQUIRE (b.syncOutputTimeCodeFrameRate.load (std::memory_order_relaxed) == 2);

    // A session predating the keys resets to the defaults, not the live values.
    REQUIRE (target.replaceWithText (R"({"version":3,"transport":{}})"));
    REQUIRE (SessionSerializer::load (b, target));
    REQUIRE_FALSE (b.externalTimeCodeChasesTransport.load (std::memory_order_relaxed));
    REQUIRE_FALSE (b.syncOutputEmitTimeCode.load (std::memory_order_relaxed));
    REQUIRE (b.syncOutputTimeCodeFrameRate.load (std::memory_order_relaxed) == 3);
}

// The seven MIDI Sync settings travel with the session. A file that predates
// any of them has to land on the defaults: inheriting the sync source of
// whatever session was open before would have the new one chasing a master it
// never named.
TEST_CASE ("SessionSerializer round-trips the clock sync settings",
           "[session][serializer][sync]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                        .getChildFile ("dusk-clocksync-"
                                         + juce::String (juce::Random::getSystemRandom().nextInt()));
    dir.createDirectory();
    const struct ScopedDir { juce::File d; ~ScopedDir() { d.deleteRecursively(); } } scopedDir { dir };
    const auto target = dir.getChildFile ("session.json");

    Session a;
    a.setSessionDirectory (dir);
    a.syncSourceInputIdentifier = "drum-machine-out";
    a.externalSyncFollowsTempo.store (false, std::memory_order_relaxed);
    a.externalSyncChasesTransport.store (true, std::memory_order_relaxed);
    a.syncOutputIdentifier = "slave-in";
    a.syncOutputEmitClock.store (true, std::memory_order_relaxed);
    REQUIRE (SessionSerializer::save (a, target));

    Session b;
    b.setSessionDirectory (dir);
    REQUIRE (SessionSerializer::load (b, target));
    CHECK (b.syncSourceInputIdentifier == "drum-machine-out");
    CHECK_FALSE (b.externalSyncFollowsTempo.load (std::memory_order_relaxed));
    CHECK (b.externalSyncChasesTransport.load (std::memory_order_relaxed));
    CHECK (b.syncOutputIdentifier == "slave-in");
    CHECK (b.syncOutputEmitClock.load (std::memory_order_relaxed));

    REQUIRE (target.replaceWithText (R"({"version":3,"transport":{}})"));
    REQUIRE (SessionSerializer::load (b, target));
    CHECK (b.syncSourceInputIdentifier.isEmpty());
    CHECK (b.externalSyncFollowsTempo.load (std::memory_order_relaxed));
    CHECK_FALSE (b.externalSyncChasesTransport.load (std::memory_order_relaxed));
    CHECK (b.syncOutputIdentifier.isEmpty());
    CHECK_FALSE (b.syncOutputEmitClock.load (std::memory_order_relaxed));
}

// A track's MIDI ports are saved by the identifier the device layer gives them and
// resolved back to an index once the devices are listed.
TEST_CASE ("SessionSerializer round-trips a track's MIDI port identifiers", "[session][serializer][midi]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const struct ScopedDir { juce::File d; ~ScopedDir() { d.deleteRecursively(); } } scopedDir { dir };
    const auto target = dir.getChildFile ("session.json");

    Session a;
    a.setSessionDirectory (dir);
    a.track (3).midiInputIdentifier = "alsa:Keystation 49:0";
    a.track (3).midiInputIndex.store (4, std::memory_order_relaxed);
    a.track (3).midiOutputIdentifier = "alsa:TR-8S MIDI 1";
    a.track (3).midiOutputIndex.store (1, std::memory_order_relaxed);
    REQUIRE (SessionSerializer::save (a, target));

    const auto document = nlohmann::json::parse (target.loadFileAsString().toStdString());
    const auto& saved = document.at ("tracks").at (3);
    CHECK (saved.at ("midi_input_id") == "alsa:Keystation 49:0");
    CHECK (saved.at ("midi_input_idx") == 4);
    CHECK (saved.at ("midi_output_id") == "alsa:TR-8S MIDI 1");
    CHECK (saved.at ("midi_output_idx") == 1);
    CHECK (document.at ("tracks").at (0).at ("midi_input_id") == "");

    Session b;
    b.setSessionDirectory (dir);
    REQUIRE (SessionSerializer::load (b, target));
    CHECK (b.track (3).midiInputIdentifier == "alsa:Keystation 49:0");
    CHECK (b.track (3).midiOutputIdentifier == "alsa:TR-8S MIDI 1");
    // The identifier wins over the saved index, which the device list resolves later.
    CHECK (b.track (3).midiInputIndex.load (std::memory_order_relaxed) == -1);
    CHECK (b.track (3).midiOutputIndex.load (std::memory_order_relaxed) == -1);
    CHECK (b.track (0).midiInputIdentifier.empty());
    CHECK (b.track (0).midiOutputIdentifier.empty());
}

TEST_CASE ("SessionSerializer save is atomic - tmp file gone after success",
           "[session][serializer]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    Session a;
    a.tempoBpm.store (90.0f, std::memory_order_relaxed);
    REQUIRE (SessionSerializer::save (a, target));

    // The atomic-save pattern writes to <target>.tmp then renames into
    // place. After a successful save the tmp must NOT linger — a stale
    // tmp from a prior incomplete save could fool a recovery script.
    REQUIRE (target.existsAsFile());
    REQUIRE_FALSE (dir.getChildFile ("session.json.tmp").exists());

    dir.deleteRecursively();
}

// Native CLAP aux slots persist as a path + base64 state pair, parallel to the
// JUCE plugin pair. The picker (3c) and engine restore consume these; this guards
// the serializer format so the data survives a save/reload before that lands.
TEST_CASE ("SessionSerializer round-trips an aux native-CLAP slot", "[session][serializer][clap]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    // Encoded the way AudioEngine::publishPluginStateForSave writes it, so the
    // stored string is checked against the decoder the restore path uses instead
    // of only against itself.
    const std::vector<std::uint8_t> state { 0x00, 0x01, 0xfe, 0xff, 0x7f, 0x80, 0x2b, 0x2f };
    const auto encoded = juce::Base64::toBase64 (state.data(), state.size());

    Session a;
    auto& lane = a.auxLane (1);
    lane.nativeClapPath[0]        = "/home/user/.clap/DuskVerb.clap";
    lane.nativeClapPluginId[0]    = "com.dusk.duskverb";
    lane.nativeClapStateBase64[0] = encoded;
    REQUIRE (SessionSerializer::save (a, target));

    Session b;
    REQUIRE (SessionSerializer::load (b, target));
    REQUIRE (b.auxLane (1).nativeClapPath[0]        == "/home/user/.clap/DuskVerb.clap");
    REQUIRE (b.auxLane (1).nativeClapPluginId[0]    == "com.dusk.duskverb");

    const auto& stored = b.auxLane (1).nativeClapStateBase64[0];
    REQUIRE (stored == encoded);
    REQUIRE (dusk::base64::decode (stored.toRawUTF8(), stored.getNumBytesAsUTF8()) == state);

    // A lane with no native CLAP stays empty (keys omitted on write).
    REQUIRE (b.auxLane (0).nativeClapPath[0].isEmpty());
    REQUIRE (b.auxLane (0).nativeClapStateBase64[0].isEmpty());

    dir.deleteRecursively();
}

// Same guard for the native-LV2 pair, on both a track and an aux slot.
TEST_CASE ("SessionSerializer round-trips native-LV2 slots", "[session][serializer][lv2]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    Session a;
    a.track (2).nativeLv2Path         = "/home/user/.lv2/SilkVerb.lv2";
    a.track (2).nativeLv2PluginId     = "https://dusk.audio/silkverb";
    a.track (2).nativeLv2StateBase64  = "TFYyU1RBVEVibG9i";
    auto& lane = a.auxLane (1);
    lane.nativeLv2Path[0]        = "/usr/lib64/lv2/a-comp.lv2";
    lane.nativeLv2StateBase64[0] = "TFYyU1RBVEVibG9i";
    REQUIRE (SessionSerializer::save (a, target));

    Session b;
    REQUIRE (SessionSerializer::load (b, target));
    REQUIRE (b.track (2).nativeLv2Path        == "/home/user/.lv2/SilkVerb.lv2");
    REQUIRE (b.track (2).nativeLv2PluginId    == "https://dusk.audio/silkverb");
    REQUIRE (b.track (2).nativeLv2StateBase64 == "TFYyU1RBVEVibG9i");
    REQUIRE (b.auxLane (1).nativeLv2Path[0]        == "/usr/lib64/lv2/a-comp.lv2");
    REQUIRE (b.auxLane (1).nativeLv2StateBase64[0] == "TFYyU1RBVEVibG9i");

    // Untouched slots stay empty (keys omitted on write).
    REQUIRE (b.track (0).nativeLv2Path.empty());
    REQUIRE (b.auxLane (0).nativeLv2Path[0].empty());

    dir.deleteRecursively();
}

// Same guard for the native-VST3 pair, on both a track and an aux slot.
TEST_CASE ("SessionSerializer round-trips native-VST3 slots", "[session][serializer][vst3]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    Session a;
    a.track (2).nativeVst3Path        = "/home/user/.vst3/SilkVerb.vst3";
    a.track (2).nativeVst3PluginId    = "ABCDEF0123456789ABCDEF0123456789";
    a.track (2).nativeVst3StateBase64 = "VlNUM1NUQVRFYmxvYg==";
    auto& lane = a.auxLane (1);
    lane.nativeVst3Path[0]        = "/usr/lib/vst3/DuskVerb.vst3";
    lane.nativeVst3StateBase64[0] = "VlNUM1NUQVRFYmxvYg==";
    REQUIRE (SessionSerializer::save (a, target));

    Session b;
    REQUIRE (SessionSerializer::load (b, target));
    REQUIRE (b.track (2).nativeVst3Path        == "/home/user/.vst3/SilkVerb.vst3");
    REQUIRE (b.track (2).nativeVst3PluginId    == "ABCDEF0123456789ABCDEF0123456789");
    REQUIRE (b.track (2).nativeVst3StateBase64 == "VlNUM1NUQVRFYmxvYg==");
    REQUIRE (b.auxLane (1).nativeVst3Path[0]        == "/usr/lib/vst3/DuskVerb.vst3");
    REQUIRE (b.auxLane (1).nativeVst3StateBase64[0] == "VlNUM1NUQVRFYmxvYg==");

    // Untouched slots stay empty (keys omitted on write).
    REQUIRE (b.track (0).nativeVst3Path.empty());
    REQUIRE (b.auxLane (0).nativeVst3Path[0].isEmpty());

    dir.deleteRecursively();
}

// Audio Units use their stable type/subtype/manufacturer identifier in place
// of a filesystem path.  Keep the keys additive on both channel and aux slots.
TEST_CASE ("SessionSerializer round-trips native-AU slots", "[session][serializer][au]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    Session a;
    a.track (2).nativeAuIdentifier = "AudioUnit:Effects/aufx,dely,appl";
    a.track (2).nativeAuStateBase64 = "QVVTVEFURWJsb2I=";
    auto& lane = a.auxLane (1);
    lane.nativeAuIdentifier[0] = "AudioUnit:Effects/aufx,lpas,appl";
    lane.nativeAuStateBase64[0] = "QVVTVEFURWJsb2I=";
    REQUIRE (SessionSerializer::save (a, target));

    Session b;
    REQUIRE (SessionSerializer::load (b, target));
    REQUIRE (b.track (2).nativeAuIdentifier == "AudioUnit:Effects/aufx,dely,appl");
    REQUIRE (b.track (2).nativeAuStateBase64 == "QVVTVEFURWJsb2I=");
    REQUIRE (b.auxLane (1).nativeAuIdentifier[0] == "AudioUnit:Effects/aufx,lpas,appl");
    REQUIRE (b.auxLane (1).nativeAuStateBase64[0] == "QVVTVEFURWJsb2I=");

    REQUIRE (b.track (0).nativeAuIdentifier.isEmpty());
    REQUIRE (b.auxLane (0).nativeAuIdentifier[0].isEmpty());

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer round-trips native multisample references",
           "[session][serializer][multisample]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    Session source;
    source.track (3).nativeMultisamplePath = "/banks/portable/full-range.sfz";
    source.track (3).nativeMultisampleStateBase64 = "bXVsdGlzYW1wbGU=";
    REQUIRE (SessionSerializer::save (source, target));

    Session restored;
    REQUIRE (SessionSerializer::load (restored, target));
    CHECK (restored.track (3).nativeMultisamplePath
           == "/banks/portable/full-range.sfz");
    CHECK (restored.track (3).nativeMultisampleStateBase64
           == "bXVsdGlzYW1wbGU=");

    dir.deleteRecursively();
}

// The canonical session sample rate must survive save/load, reset to 0 when
// absent (legacy file), and reject garbage — the load UI keys the device-
// switch / mismatch warning off it.
TEST_CASE ("SessionSerializer round-trips the session sample rate", "[session][serializer]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    Session a;
    a.sessionSampleRate = 44100.0;
    REQUIRE (SessionSerializer::save (a, target));

    Session b;
    b.sessionSampleRate = 96000.0;   // must be overwritten, not inherited
    REQUIRE (SessionSerializer::load (b, target));
    REQUIRE (b.sessionSampleRate == 44100.0);

    // Legacy file without the key resets to 0 (adopt-device-rate signal).
    target.replaceWithText (R"({"version":3,"tracks":[],"buses":[],"aux_lanes":[]})");
    REQUIRE (SessionSerializer::load (b, target));
    REQUIRE (b.sessionSampleRate == 0.0);

    // Out-of-range / non-finite values are rejected.
    target.replaceWithText (R"({"version":3,"session_sample_rate":1e40,"tracks":[],"buses":[],"aux_lanes":[]})");
    REQUIRE (SessionSerializer::load (b, target));
    REQUIRE (b.sessionSampleRate == 0.0);

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer round-trips structured plugin descriptors and legacy fallback",
           "[session][serializer][plugin-descriptor]")
{
    using duskstudio::PluginBackend;
    using duskstudio::PluginDescriptor;
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    PluginDescriptor descriptor;
    descriptor.name = "Offline Synth";
    descriptor.manufacturer = "Dusk";
    descriptor.formatName = "FutureFormat";
    descriptor.backend = PluginBackend::JuceLegacy;
    descriptor.location = "/missing/Offline.future";
    descriptor.pluginId = "inner.plugin";
    descriptor.uniqueId = 1234;
    descriptor.deprecatedUid = 4321;
    descriptor.numInputChannels = 0;
    descriptor.numOutputChannels = 2;
    descriptor.lastFileModificationMs = 987654321;
    descriptor.lastInfoUpdateMs = 123456789;
    descriptor.isInstrument = true;
    descriptor.hasSharedContainer = true;
    descriptor.hasAraExtension = true;

    auto source = std::make_unique<Session>();
    source->track (0).pluginDescriptor = descriptor;
    source->track (0).pluginStateBase64 = "c3RhdGU=";
    source->auxLane (0).pluginDescriptor[0] = descriptor;
    source->auxLane (0).pluginStateBase64[0] = "YXV4";
    source->track (1).pluginLegacyDescriptionXml = "<BROKEN legacy=\"keep me\"";
    source->track (1).pluginStateBase64 = "bGVnYWN5";

    REQUIRE (SessionSerializer::save (*source, target));
    const auto saved = target.loadFileAsString();
    CHECK (saved.contains ("\"plugin_descriptor\""));
    CHECK_FALSE (saved.contains ("Offline.future\\ninner.plugin"));

    auto restored = std::make_unique<Session>();
    REQUIRE (SessionSerializer::load (*restored, target));
    REQUIRE (restored->track (0).pluginDescriptor.has_value());
    CHECK (*restored->track (0).pluginDescriptor == descriptor);
    CHECK (restored->track (0).pluginStateBase64 == "c3RhdGU=");
    REQUIRE (restored->auxLane (0).pluginDescriptor[0].has_value());
    CHECK (*restored->auxLane (0).pluginDescriptor[0] == descriptor);
    CHECK (restored->auxLane (0).pluginStateBase64[0] == "YXV4");
    CHECK_FALSE (restored->track (1).pluginDescriptor.has_value());
    CHECK (restored->track (1).pluginLegacyDescriptionXml
           == "<BROKEN legacy=\"keep me\"");
    CHECK (restored->track (1).pluginStateBase64 == "bGVnYWN5");

    dir.deleteRecursively();
}

TEST_CASE ("SessionSerializer preserves XML fallback for rejected structured descriptors",
           "[session][serializer][plugin-descriptor]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");
    const juce::String trackFallback ("<PLUGIN name=\"track fallback\"/>");
    const juce::String auxFallback ("<PLUGIN name=\"aux fallback\"/>");

    auto source = std::make_unique<Session>();
    source->track (0).pluginLegacyDescriptionXml = trackFallback;
    source->auxLane (0).pluginLegacyDescriptionXml[0] = auxFallback;
    REQUIRE (SessionSerializer::save (*source, target));

    auto document = nlohmann::json::parse (
        target.loadFileAsString().toStdString());
    const auto rejected = nlohmann::json {
        { "version", 1 },
        { "backend", "native" },
        { "unique_id", "not an integer" }
    };
    document["tracks"][0]["plugin_descriptor"] = rejected;
    document["aux_lanes"][0]["plugin_slots"][0]["plugin_descriptor"] = rejected;
    REQUIRE (target.replaceWithText (document.dump()));

    auto restored = std::make_unique<Session>();
    REQUIRE (SessionSerializer::load (*restored, target));
    CHECK_FALSE (restored->track (0).pluginDescriptor.has_value());
    CHECK (restored->track (0).pluginLegacyDescriptionXml == trackFallback);
    CHECK_FALSE (restored->auxLane (0).pluginDescriptor[0].has_value());
    CHECK (restored->auxLane (0).pluginLegacyDescriptionXml[0] == auxFallback);

    dir.deleteRecursively();
}

// The manual lists markers, MIDI bindings and fader-group membership among the
// things a session holds. Each has its own serialiser branch, so each is its
// own way to lose user work on the next load.
TEST_CASE ("SessionSerializer round-trips markers, bindings and fader groups",
           "[session][serializer]")
{
    using duskstudio::MidiBinding;
    using duskstudio::MidiBindingTarget;
    using duskstudio::MidiBindingTrigger;
    using duskstudio::MidiButtonMode;
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    Session a;
    a.addMarker (48000, "Verse");
    a.addMarker (96000, "Chorus");
    a.getMarkers()[1].colour = juce::Colour (0xff20c0a0);

    MidiBinding fader;
    fader.channel = 3;
    fader.dataNumber = 22;
    fader.trigger = MidiBindingTrigger::CC;
    fader.target = MidiBindingTarget::TrackFader;
    fader.targetIndex = 5;
    fader.controller = duskstudio::MidiControllerSource { "port", 14, 2, { { 0, 0.0f }, { 127, 0.8f } } };
    MidiBinding mute;
    mute.channel = 0;
    mute.dataNumber = 41;
    mute.trigger = MidiBindingTrigger::Note;
    mute.target = MidiBindingTarget::TrackMute;
    mute.targetIndex = 2;
    mute.buttonMode = MidiButtonMode::Toggle;
    a.midiBindings.publish (std::make_unique<std::vector<MidiBinding>> (
        std::vector<MidiBinding> { fader, mute }));

    a.track (0).strip.faderGroupId.store (4);
    a.track (7).strip.faderGroupId.store (4);
    a.track (8).strip.faderGroupId.store (4);
    a.track (16).strip.faderGroupId.store (4);
    a.track (15).strip.faderGroupId.store (8);
    a.track (23).strip.faderGroupId.store (8);

    REQUIRE (SessionSerializer::save (a, target));
    auto b = std::make_unique<Session>();
    REQUIRE (SessionSerializer::load (*b, target));

    REQUIRE (b->getMarkers().size() == 2);
    CHECK (b->getMarkers()[0].name == "Verse");
    CHECK (b->getMarkers()[0].timelineSamples == 48000);
    CHECK (b->getMarkers()[1].name == "Chorus");
    CHECK (b->getMarkers()[1].timelineSamples == 96000);
    CHECK (b->getMarkers()[1].colour == juce::Colour (0xff20c0a0));

    const auto& bindings = b->midiBindings.current();
    REQUIRE (bindings.size() == 2);
    CHECK (bindings[0].channel == 3);
    CHECK (bindings[0].dataNumber == 22);
    CHECK (bindings[0].trigger == MidiBindingTrigger::CC);
    CHECK (bindings[0].target == MidiBindingTarget::TrackFader);
    CHECK (bindings[0].targetIndex == 5);
    REQUIRE (bindings[0].controller);
    CHECK (bindings[0].controller->input == "port");
    CHECK (bindings[0].controller->bankChannel == 14);
    CHECK (bindings[0].controller->bank == 2);
    CHECK_THAT (bindings[0].controller->map (127), WithinAbs (0.8, 1e-6));
    CHECK_FALSE (bindings[1].controller);
    CHECK (bindings[1].dataNumber == 41);
    CHECK (bindings[1].trigger == MidiBindingTrigger::Note);
    CHECK (bindings[1].target == MidiBindingTarget::TrackMute);
    CHECK (bindings[1].targetIndex == 2);
    CHECK (bindings[1].buttonMode == MidiButtonMode::Toggle);

    CHECK (b->track (0).strip.faderGroupId.load() == 4);
    CHECK (b->track (7).strip.faderGroupId.load() == 4);
    CHECK (b->track (8).strip.faderGroupId.load() == 4);
    CHECK (b->track (16).strip.faderGroupId.load() == 4);
    CHECK (b->track (15).strip.faderGroupId.load() == 8);
    CHECK (b->track (23).strip.faderGroupId.load() == 8);
    CHECK (b->track (1).strip.faderGroupId.load() == 0);

    b->track (8).strip.faderGroupId.store (0);
    REQUIRE (SessionSerializer::save (*b, target));
    REQUIRE (SessionSerializer::load (a, target));
    CHECK (a.track (8).strip.faderGroupId.load() == 0);
    CHECK (a.track (16).strip.faderGroupId.load() == 4);
    CHECK (a.track (23).strip.faderGroupId.load() == 8);

    dir.deleteRecursively();
}

// Every region field the manual promises: fades and their auto flag, gain,
// label, colour, mute, lock and the take it came from.
TEST_CASE ("SessionSerializer round-trips every region field", "[session][serializer]")
{
    using duskstudio::AudioRegion;
    using duskstudio::Session;
    using duskstudio::SessionSerializer;
    using duskstudio::AudioTake;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    Session a;
    a.setSessionDirectory (dir);
    AudioRegion region;
    region.file = dir.getChildFile ("audio").getChildFile ("take01.wav");
    region.timelineStart = 12000;
    region.lengthInSamples = 48000;
    region.sourceOffset = 2400;
    region.numChannels = 2;
    region.fadeInSamples = 480;
    region.fadeOutSamples = 960;
    region.fadeInAuto = true;
    region.gainDb = -3.5f;
    region.customColour = juce::Colour (0xff804020);
    region.label = "Chorus double";
    region.muted = true;
    region.locked = true;
    AudioTake take;
    take.id = a.allocateTakeId();
    take.file = region.file;
    take.lengthInSamples = 96000;
    region.takeId = take.id;
    a.track (3).takes.push_back (take);
    a.track (3).regions.push_back (region);

    REQUIRE (SessionSerializer::save (a, target));
    auto b = std::make_unique<Session>();
    b->setSessionDirectory (dir);
    REQUIRE (SessionSerializer::load (*b, target));

    REQUIRE (b->track (3).regions.size() == 1);
    const auto& r = b->track (3).regions[0];
    CHECK (r.file.getFileName() == "take01.wav");
    CHECK (r.timelineStart == 12000);
    CHECK (r.lengthInSamples == 48000);
    CHECK (r.sourceOffset == 2400);
    CHECK (r.numChannels == 2);
    CHECK (r.fadeInSamples == 480);
    CHECK (r.fadeOutSamples == 960);
    CHECK (r.fadeInAuto);
    CHECK_FALSE (r.fadeOutAuto);
    CHECK_THAT (r.gainDb, WithinAbs (-3.5f, 1.0e-6f));
    CHECK (r.customColour == juce::Colour (0xff804020));
    CHECK (r.label == "Chorus double");
    CHECK (r.muted);
    CHECK (r.locked);
    REQUIRE (b->track (3).takes.size() == 1);
    CHECK (r.takeId == b->track (3).takes[0].id);
    CHECK (r.takeId != 0);

    dir.deleteRecursively();
}

// A save that cannot write says so and leaves the session it was handed alone,
// which is what lets the alert offer Save As on a still-complete session.
TEST_CASE ("SessionSerializer save failure keeps the session and its temporary copy",
           "[session][serializer]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    // A non-empty directory where the session file belongs: the atomic replace
    // cannot put a file over it on any platform, and unlike an empty one it
    // cannot be cleared out of the way either.
    const auto target = dir.getChildFile ("session.json");
    REQUIRE (target.createDirectory());
    REQUIRE (target.getChildFile ("keep.txt").replaceWithText ("keep"));

    Session a;
    a.tempoBpm.store (132.0f);
    a.track (2).strip.faderDb.store (-7.5f);
    a.addMarker (24000, "Intro");

    CHECK_FALSE (SessionSerializer::save (a, target));
    CHECK_FALSE (target.existsAsFile());
    // The temporary stays on purpose when the replace fails: it is a complete,
    // fsynced copy of what the save was asked to write.
    const auto kept = dir.getChildFile ("session.json.tmp");
    REQUIRE (kept.existsAsFile());
    CHECK (kept.loadFileAsString().contains ("\"markers\""));
    CHECK_THAT (a.tempoBpm.load(), WithinAbs (132.0f, 1.0e-6f));
    CHECK_THAT (a.track (2).strip.faderDb.load(), WithinAbs (-7.5f, 1.0e-6f));
    REQUIRE (a.getMarkers().size() == 1);
    CHECK (a.getMarkers()[0].name == "Intro");

    dir.deleteRecursively();
}

// The mixer half of what a session holds: bus and master parameters, and each
// aux lane's name, colour and return.
TEST_CASE ("SessionSerializer round-trips the mixer", "[session][serializer]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    Session a;
    auto& bus = a.bus (1).strip;
    bus.faderDb.store (-4.5f);
    bus.pan.store (0.3f);
    bus.mute.store (true);
    bus.eqEnabled.store (true);
    bus.eqLfGainDb.store (6.0f);
    bus.eqMidGainDb.store (-2.5f);
    bus.eqHfGainDb.store (3.5f);
    bus.hpfEnabled.store (true);
    bus.hpfFreq.store (140.0f);
    bus.compEnabled.store (true);
    bus.comp.set (duskstudio::CompParamId::BusThreshold, -12.0f);

    auto& master = a.master();
    master.faderDb.store (-1.5f);
    master.monoSum.store (true);
    master.tapeEnabled.store (true);
    master.eqEnabled.store (true);
    master.eqLfBoost.store (4.0f);
    master.eqHfBoostFreq.store (12000.0f);
    master.compEnabled.store (true);

    auto& aux = a.auxLane (2);
    aux.name = "Plate";
    aux.colour = 0xff3050b0u;
    aux.params.returnLevelDb.store (-6.0f);
    aux.params.mute.store (true);
    aux.params.outputPair.store (3);

    REQUIRE (SessionSerializer::save (a, target));
    auto b = std::make_unique<Session>();
    REQUIRE (SessionSerializer::load (*b, target));

    const auto& busB = b->bus (1).strip;
    CHECK_THAT (busB.faderDb.load(), WithinAbs (-4.5f, 1.0e-6f));
    CHECK_THAT (busB.pan.load(), WithinAbs (0.3f, 1.0e-6f));
    CHECK (busB.mute.load());
    CHECK (busB.eqEnabled.load());
    CHECK_THAT (busB.eqLfGainDb.load(), WithinAbs (6.0f, 1.0e-6f));
    CHECK_THAT (busB.eqMidGainDb.load(), WithinAbs (-2.5f, 1.0e-6f));
    CHECK_THAT (busB.eqHfGainDb.load(), WithinAbs (3.5f, 1.0e-6f));
    CHECK (busB.hpfEnabled.load());
    CHECK_THAT (busB.hpfFreq.load(), WithinAbs (140.0f, 1.0e-6f));
    CHECK (busB.compEnabled.load());
    CHECK_THAT (busB.comp.get (duskstudio::CompParamId::BusThreshold), WithinAbs (-12.0f, 1.0e-6f));

    const auto& masterB = b->master();
    CHECK_THAT (masterB.faderDb.load(), WithinAbs (-1.5f, 1.0e-6f));
    CHECK (masterB.monoSum.load());
    CHECK (masterB.tapeEnabled.load());
    CHECK (masterB.eqEnabled.load());
    CHECK_THAT (masterB.eqLfBoost.load(), WithinAbs (4.0f, 1.0e-6f));
    CHECK_THAT (masterB.eqHfBoostFreq.load(), WithinAbs (12000.0f, 1.0e-6f));
    CHECK (masterB.compEnabled.load());

    const auto& auxB = b->auxLane (2);
    CHECK (auxB.name == "Plate");
    CHECK (auxB.colour == 0xff3050b0u);
    CHECK_THAT (auxB.params.returnLevelDb.load(), WithinAbs (-6.0f, 1.0e-6f));
    CHECK (auxB.params.mute.load());
    CHECK (auxB.params.outputPair.load() == 3);

    dir.deleteRecursively();
}

// Sessions saved before the bus highpass carry no key for it. They load with it
// off at 20 Hz, whatever the previously open session had, so their low end is
// what it was.
TEST_CASE ("SessionSerializer loads a bus without highpass keys with the highpass off",
           "[session][serializer]")
{
    using duskstudio::Session;
    using duskstudio::SessionSerializer;

    const auto dir = makeTempSessionDir();
    const auto target = dir.getChildFile ("session.json");

    REQUIRE (SessionSerializer::save (Session {}, target));
    auto document = nlohmann::json::parse (target.loadFileAsString().toStdString());
    for (auto& bus : document["buses"])
    {
        REQUIRE (bus.contains ("hpf_enabled"));
        bus.erase ("hpf_enabled");
        bus.erase ("hpf_freq");
    }
    REQUIRE (target.replaceWithText (document.dump()));

    auto loaded = std::make_unique<Session>();
    for (int i = 0; i < Session::kNumBuses; ++i)
    {
        loaded->bus (i).strip.hpfEnabled.store (true);
        loaded->bus (i).strip.hpfFreq.store (900.0f);
    }
    REQUIRE (SessionSerializer::load (*loaded, target));
    for (int i = 0; i < Session::kNumBuses; ++i)
    {
        CAPTURE (i);
        CHECK_FALSE (loaded->bus (i).strip.hpfEnabled.load());
        CHECK_THAT (loaded->bus (i).strip.hpfFreq.load(), WithinAbs (20.0f, 1.0e-6f));
    }

    dir.deleteRecursively();
}
