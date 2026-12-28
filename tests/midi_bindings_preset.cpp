#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "session/MidiBindings.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace duskstudio;

namespace
{
MidiBinding binding (MidiBindingTrigger trigger, int channel, int data,
                     MidiBindingTarget target, int index = 0)
{
    MidiBinding b;
    b.trigger = trigger;
    b.channel = channel;
    b.dataNumber = data;
    b.target = target;
    b.targetIndex = index;
    return b;
}

// Every target the binding menus offer. A target that exports but does not
// import is a binding the user silently loses on the way back in.
const std::vector<MidiBindingTarget>& allTargets()
{
    static const std::vector<MidiBindingTarget> targets {
        MidiBindingTarget::TransportPlay,
        MidiBindingTarget::TransportStop,
        MidiBindingTarget::TransportRecord,
        MidiBindingTarget::TransportToggle,
        MidiBindingTarget::TrackFader,
        MidiBindingTarget::TrackPan,
        MidiBindingTarget::TrackMute,
        MidiBindingTarget::TrackSolo,
        MidiBindingTarget::TrackArm,
        MidiBindingTarget::TrackAuxSend,
        MidiBindingTarget::TrackHpfFreq,
        MidiBindingTarget::TrackEqGain,
        MidiBindingTarget::TrackEqFreq,
        MidiBindingTarget::TrackEqQ,
        MidiBindingTarget::TrackCompThresh,
        MidiBindingTarget::TrackCompMakeup,
        MidiBindingTarget::TrackPluginParam,
        MidiBindingTarget::TrackFaderBank,
        MidiBindingTarget::TrackPanBank,
        MidiBindingTarget::TrackMuteBank,
        MidiBindingTarget::TrackSoloBank,
        MidiBindingTarget::TrackArmBank,
        MidiBindingTarget::TrackAuxSendBank,
        MidiBindingTarget::TrackHpfFreqBank,
        MidiBindingTarget::TrackEqGainBank,
        MidiBindingTarget::TrackEqFreqBank,
        MidiBindingTarget::TrackEqQBank,
        MidiBindingTarget::TrackCompThreshBank,
        MidiBindingTarget::TrackCompMakeupBank,
        MidiBindingTarget::TrackPluginParamBank,
        MidiBindingTarget::BusFader,
        MidiBindingTarget::BusPan,
        MidiBindingTarget::BusMute,
        MidiBindingTarget::BusSolo,
        MidiBindingTarget::BusHpfFreq,
        MidiBindingTarget::AuxLaneFader,
        MidiBindingTarget::AuxLaneMute,
        MidiBindingTarget::AuxPluginParam,
        MidiBindingTarget::MasterFader,
        MidiBindingTarget::TrackEqEnabled,
        MidiBindingTarget::TrackCompEnabled,
        MidiBindingTarget::TrackInsertBypass,
        MidiBindingTarget::TrackAuxSendPrePost,
        MidiBindingTarget::BusEqGain,
        MidiBindingTarget::MasterEqLfBoost,
        MidiBindingTarget::MasterEqHfBoost,
        MidiBindingTarget::MasterCompThresh,
        MidiBindingTarget::MasterCompMakeup,
        MidiBindingTarget::MasterCompRatio,
    };
    return targets;
}
} // namespace

// Export writes the panel's bindings to a .json preset and import reads them
// back, so a controller setup can move between sessions intact.
TEST_CASE ("MIDI bindings preset round-trips every field", "[midi][bindings]")
{
    std::vector<MidiBinding> binds {
        binding (MidiBindingTrigger::CC, 3, 23, MidiBindingTarget::TrackFader, 7),
        binding (MidiBindingTrigger::Note, 0, 60, MidiBindingTarget::TrackMute, 2),
        binding (MidiBindingTrigger::PitchBend, 5, 0, MidiBindingTarget::MasterFader),
        binding (MidiBindingTrigger::MmcCommand, 0, 2, MidiBindingTarget::TransportPlay),
        binding (MidiBindingTrigger::CC, 1, 24, MidiBindingTarget::TrackPluginParam, 4),
        binding (MidiBindingTrigger::CC, 2, 25, MidiBindingTarget::AuxPluginParam, 2),
        binding (MidiBindingTrigger::CC, 2, 26, MidiBindingTarget::TrackPluginParamBank, 4),
        binding (MidiBindingTrigger::CC, 2, 27, MidiBindingTarget::TrackPluginParamBank, 0),
    };
    binds[1].buttonMode = MidiButtonMode::Toggle;
    binds[0].paramIndex = 4;
    binds[4].vst3Parameter = Vst3BindingParameter { "A1B2", {}, 100003u };
    binds[5].paramIndex = 8;
    binds[5].vst3Parameter = Vst3BindingParameter { "standard-vst3:123:456", "1.0.0", std::nullopt };
    binds[6].vst3BankParameters[0] = Vst3BindingParameter { "AB12", {}, 100001u };
    binds[6].vst3BankParameters[2] = Vst3BindingParameter { "EF56", {}, 100005u };
    binds[7].paramIndex = 8;
    binds[7].bankParamIndices[0] = 15;
    binds[7].bankParamIndices[1] = -1;

    const auto preset = serializeBindingsPreset (binds);
    REQUIRE (nlohmann::json::parse (preset).at ("format_version") == 4);
    const auto restored = deserializeBindingsPreset (preset);
    REQUIRE (restored.has_value());
    REQUIRE (restored->size() == binds.size());
    for (size_t i = 0; i < binds.size(); ++i)
    {
        CHECK (restored->at (i).trigger == binds[i].trigger);
        CHECK (restored->at (i).channel == binds[i].channel);
        CHECK (restored->at (i).dataNumber == binds[i].dataNumber);
        CHECK (restored->at (i).target == binds[i].target);
        CHECK (restored->at (i).targetIndex == binds[i].targetIndex);
        CHECK (restored->at (i).paramIndex == binds[i].paramIndex);
        CHECK (restored->at (i).bankParamIndices == binds[i].bankParamIndices);
        CHECK (restored->at (i).buttonMode == binds[i].buttonMode);
        const auto& selector = restored->at (i).vst3Parameter;
        CHECK (selector.has_value() == binds[i].vst3Parameter.has_value());
        if (selector && binds[i].vst3Parameter)
        {
            CHECK (selector->classReference == binds[i].vst3Parameter->classReference);
            CHECK (selector->legacyVersion == binds[i].vst3Parameter->legacyVersion);
            CHECK (selector->id == binds[i].vst3Parameter->id);
        }
    }
    const auto& banks = restored->at (6).vst3BankParameters;
    REQUIRE (banks[0]);
    CHECK (banks[0]->classReference == "AB12");
    CHECK (banks[0]->id == 100001u);
    CHECK_FALSE (banks[1]);
    REQUIRE (banks[2]);
    CHECK (banks[2]->classReference == "EF56");
    CHECK (banks[2]->id == 100005u);
}

// The manual says every target in the list can be bound. One that import drops
// would take the user's binding with it.
TEST_CASE ("MIDI bindings preset round-trips every available target", "[midi][bindings]")
{
    std::vector<MidiBinding> binds;
    for (auto target : allTargets())
        binds.push_back (binding (MidiBindingTrigger::CC, 1, 20, target, 1));

    const auto restored = deserializeBindingsPreset (serializeBindingsPreset (binds));
    REQUIRE (restored.has_value());
    REQUIRE (restored->size() == binds.size());
    for (size_t i = 0; i < binds.size(); ++i)
        CHECK (restored->at (i).target == binds[i].target);
}

// An unreadable import is reported rather than applied, and the report has to
// tell an empty preset (clear all) apart from a broken file.
TEST_CASE ("MIDI bindings import separates a broken preset from an empty one",
           "[midi][bindings]")
{
    SECTION ("not JSON at all")
    {
        CHECK_FALSE (deserializeBindingsPreset ("not json").has_value());
    }
    SECTION ("JSON, but not an object")
    {
        CHECK_FALSE (deserializeBindingsPreset ("[1, 2, 3]").has_value());
    }
    SECTION ("an object from some other schema")
    {
        CHECK_FALSE (deserializeBindingsPreset ("{\"format_version\":1}").has_value());
        CHECK_FALSE (deserializeBindingsPreset (
            "{\"format_version\":1,\"bindings\":\"nope\"}").has_value());
    }
    SECTION ("earlier formats use the same parameter in every bank")
    {
        for (int version : { 1, 2, 3 })
        {
            const auto preset = deserializeBindingsPreset (
                R"({"format_version":)" + std::to_string (version)
                + R"(,"bindings":[{"target":140,"target_idx":0,"param_idx":8}]})");
            REQUIRE (preset);
            REQUIRE (preset->size() == 1);
            for (int bank = 0; bank < SessionLayout::kNumBanks; ++bank)
                CHECK (preset->front().paramIndexForBank (bank) == 8);
        }
    }
    SECTION ("a version this build cannot read")
    {
        // Same keys can mean something else in a later format, so a file that
        // does not name this one is refused rather than half-read.
        CHECK_FALSE (deserializeBindingsPreset (
            R"({"format_version": 5, "bindings": []})").has_value());
        CHECK_FALSE (deserializeBindingsPreset (
            R"({"format_version": "1", "bindings": []})").has_value());
        CHECK_FALSE (deserializeBindingsPreset (R"({"bindings": []})").has_value());
    }
    SECTION ("a well-formed preset with no bindings clears them all")
    {
        const auto empty = deserializeBindingsPreset (
            serializeBindingsPreset (std::vector<MidiBinding> {}));
        REQUIRE (empty.has_value());
        CHECK (empty->empty());
    }
}

// A preset written by a later version can name a target this build has never
// heard of. That entry is dropped; the rest of the file still loads.
TEST_CASE ("MIDI bindings import keeps the entries it understands", "[midi][bindings]")
{
    const std::string json = R"({
      "format_version": 1,
      "bindings": [
        {"channel": 1, "data": 20, "trigger": 0, "target": 100, "target_idx": 3},
        {"channel": 1, "data": 21, "trigger": 0, "target": 9999, "target_idx": 0},
        "a string where an object should be",
        {"channel": 1, "data": 22, "trigger": 0, "target": 0, "target_idx": 0},
        {"channel": 1, "data": 23, "trigger": 0, "target": 200, "target_idx": 0}
      ]
    })";

    const auto restored = deserializeBindingsPreset (json);
    REQUIRE (restored.has_value());
    // The unknown target, the non-object and the None target are all dropped.
    REQUIRE (restored->size() == 2);
    CHECK (restored->at (0).target == MidiBindingTarget::TrackFader);
    CHECK (restored->at (0).targetIndex == 3);
    CHECK (restored->at (1).target == MidiBindingTarget::MasterFader);
}

// Out-of-range numbers in a hand-edited file are clamped, not trusted.
TEST_CASE ("MIDI bindings import clamps a hand-edited preset", "[midi][bindings]")
{
    const std::string json = R"({
      "format_version": 1,
      "bindings": [
        {"channel": 99, "data": 300, "trigger": 77, "target": 100,
         "target_idx": 1, "button_mode": 42}
      ]
    })";

    const auto restored = deserializeBindingsPreset (json);
    REQUIRE (restored.has_value());
    REQUIRE (restored->size() == 1);
    const auto& b = restored->front();
    CHECK (b.channel == 16);
    CHECK (b.dataNumber == 127);
    CHECK (b.trigger == MidiBindingTrigger::CC);
    CHECK (b.buttonMode == MidiButtonMode::Toggle);
    CHECK (b.isValid());
}

// A target index past its range is not a binding anyone could have made in the
// app, and a bank-relative one has the active bank added to it before the
// dispatch bounds-checks anything. Those entries never reach the vector.
TEST_CASE ("MIDI bindings import drops an out-of-range target index", "[midi][bindings]")
{
    auto importOne = [] (int target, int idx)
    {
        return deserializeBindingsPreset (
            R"({"format_version":1,"bindings":[{"channel":1,"data":20,"trigger":0,)"
            "\"target\":" + std::to_string (target) + ",\"target_idx\":"
            + std::to_string (idx) + "}]}");
    };

    SECTION ("past the track count")
    {
        const auto restored = importOne ((int) MidiBindingTarget::TrackFader,
                                         SessionLayout::kNumTracks);
        REQUIRE (restored.has_value());
        CHECK (restored->empty());
    }
    SECTION ("past the bus count")
    {
        const auto restored = importOne ((int) MidiBindingTarget::BusMute,
                                         SessionLayout::kNumBuses);
        REQUIRE (restored.has_value());
        CHECK (restored->empty());
    }
    SECTION ("a bank position that would overflow the bank offset")
    {
        const auto restored = importOne ((int) MidiBindingTarget::TrackFaderBank,
                                         2147483647);
        REQUIRE (restored.has_value());
        CHECK (restored->empty());
    }
    SECTION ("negative")
    {
        const auto restored = importOne ((int) MidiBindingTarget::TrackPan, -1);
        REQUIRE (restored.has_value());
        CHECK (restored->empty());
    }
    SECTION ("the last legal index of each range still imports")
    {
        for (auto target : allTargets())
        {
            const auto restored = importOne ((int) target, maxTargetIndexFor (target));
            REQUIRE (restored.has_value());
            CHECK (restored->size() == 1);
        }
    }
}

// A plugin parameter id from a hand-edited file is clamped, not handed to the
// host as written.
TEST_CASE ("MIDI bindings import clamps the plugin parameter index", "[midi][bindings]")
{
    const auto restored = deserializeBindingsPreset (
        R"({"format_version":1,"bindings":[{"channel":1,"data":20,"trigger":0,
            "target":110,"target_idx":2,"param_idx":99999999}]})");
    REQUIRE (restored.has_value());
    REQUIRE (restored->size() == 1);
    CHECK (restored->front().paramIndex == kMaxBindingParamIndex);
}

TEST_CASE ("MIDI controller presets retain source banks and response curves", "[midi][bindings]")
{
    const auto parsed = deserializeBindingsPreset (R"({"format_version":3,"bindings":[{
        "trigger":0,"channel":1,"data":7,"target":100,"target_idx":8,
        "controller":{"input":"port-A","bank_channel":15,"bank":1,"curve":[[0,0],[64,0.75],[127,1]]}
    }]})");
    REQUIRE (parsed);
    const auto restored = deserializeBindingsPreset (serializeBindingsPreset (*parsed));
    REQUIRE (restored);
    REQUIRE (restored->size() == 1);
    const auto& b = restored->front();
    REQUIRE (b.controller);
    CHECK (b.controller->input == "port-A");
    CHECK (b.controller->bankChannel == 15);
    CHECK (b.controller->bank == 1);
    CHECK_THAT (b.controller->map (32), Catch::Matchers::WithinAbs (0.375, 1e-6));
    CHECK (bindingSourceText (b).find ("Bank 1") != std::string::npos);
}

TEST_CASE ("Malformed controller filters cannot turn into unrestricted MIDI bindings", "[midi][bindings]")
{
    for (const auto* fields : { R"("bank":1)", R"("bank_channel":0,"bank":1)",
                                R"("bank_channel":15,"bank":128)", R"("input":4)", R"("inpt":"port")",
                                R"("curve":[[0,0],[0,1]])", R"("curve":[[0,0],[127,1.01]])" })
    {
        const std::string preset = R"({"format_version":3,"bindings":[{
            "trigger":0,"channel":1,"data":7,"target":100,"controller":{)";
        CHECK_FALSE (deserializeBindingsPreset (preset + fields + "}}]}"));
    }
}

TEST_CASE ("DP-24 preset addresses 24 independent strips and the stereo master", "[midi][bindings]")
{
    std::ifstream file (DUSKSTUDIO_SOURCE_DIR "/presets/midi/TASCAM DP-24.json");
    REQUIRE (file);
    const std::string json { std::istreambuf_iterator<char> (file), {} };
    const auto bindings = deserializeBindingsPreset (json);
    REQUIRE (bindings);
    REQUIRE (bindings->size() == 49);
    for (int t = 0; t < 24; ++t)
    {
        for (int i = 0; i < 2; ++i)
        {
            const auto& b = bindings->at (static_cast<std::size_t> (t * 2 + i));
            REQUIRE (b.controller);
            CHECK (b.controller->bankChannel == 15);
            CHECK (b.controller->bank == t / 8);
            CHECK (b.channel == t % 8 + 1);
            CHECK (b.dataNumber == (i == 0 ? 7 : 10));
            CHECK (b.target == (i == 0 ? MidiBindingTarget::TrackFader : MidiBindingTarget::TrackPan));
            CHECK (b.targetIndex == t);
            const auto& cc = *b.controller;
            if (i == 0)
            {
                CHECK_THAT (cc.map (105) * 102 - 90, Catch::Matchers::WithinAbs (0, 1e-4));
                CHECK_THAT (cc.map (127) * 102 - 90, Catch::Matchers::WithinAbs (6, 1e-4));
            }
            else
                CHECK_THAT (cc.map (64), Catch::Matchers::WithinAbs (0.5, 1e-6));
        }
    }
    const auto& master = bindings->back();
    REQUIRE (master.controller);
    CHECK (master.controller->bankChannel == 0);
    CHECK (master.channel == 16);
    CHECK (master.dataNumber == 7);
    CHECK (master.target == MidiBindingTarget::MasterFader);
    CHECK_THAT (master.controller->map (127) * 102 - 90, Catch::Matchers::WithinAbs (0, 1e-4));
}
