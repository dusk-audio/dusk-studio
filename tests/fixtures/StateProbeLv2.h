#pragma once

#include <cstdint>

// Shared between the state-probe LV2 fixture and the tests that drive it.
namespace duskstudio::test::stateprobelv2
{
constexpr const char* kPluginUri = "urn:duskstudio:test:state-probe";
constexpr const char* kLevelUri = "urn:duskstudio:test:state-probe#level";
constexpr const char* kGainUri = "urn:duskstudio:test:state-probe#gain";
constexpr const char* kAnnounceUri = "urn:duskstudio:test:state-probe#Announce";
constexpr const char* kWhatUri = "urn:duskstudio:test:state-probe#what";
constexpr const char* kOwnStateUri = "urn:duskstudio:test:state-probe#KeyValueState";

constexpr std::uint32_t kGainPort = 4;
constexpr std::uint32_t kMeterPort = 5;
constexpr float kDefaultGain = 0.25f;
constexpr float kAnnouncedLevel = 0.9f;
constexpr float kAnnouncedGain = 0.6f;
constexpr float kSecondGain = 0.8f;

// The Announce object's #what value: what the plug-in sends back.
enum Announcement : std::int32_t
{
    StateChanged = 1,
    ChangeLevel = 2,
    RepeatLevel = 3,
    MoveGain = 4,
    MoveGainTwice = 5,    // in one run, to kAnnouncedGain and on to kSecondGain
    KeepMovingGain = 6,   // between the two, in every run until its port brings a third
    ReportGain = 7,       // as the level: the gain it has, whatever its port says
    ReportPresets = 8     // as the level: how many presets it has taken, -1 once a wait of its own timed out
};
} // namespace duskstudio::test::stateprobelv2
