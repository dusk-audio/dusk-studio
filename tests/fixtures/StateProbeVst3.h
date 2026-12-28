#pragma once

#include <cstdint>

// Shared between the state-probe VST3 fixture and the tests that drive it.
namespace duskstudio::test::stateprobevst3
{
constexpr std::uint32_t kGain = 1;
constexpr std::uint32_t kMeter = 2;
constexpr std::uint32_t kFlushes = 3;
constexpr std::uint32_t kQueueErrors = 4;
constexpr std::uint32_t kActivations = 5;
constexpr std::uint32_t kRefuseFlushes = 6;   // set: process() rejects a zero-sample call
constexpr std::uint32_t kStateAnswer = 7;     // what getState() answers instead of giving the state
constexpr std::uint32_t kLateGain = 8;        // set: the gain the editor sends while process() rejects a call
constexpr std::uint32_t kKnob = 9;            // set: the gain turned to this in the editor
constexpr std::uint32_t kPreset = 10;         // set: a preset with this gain, picked in the editor
constexpr std::uint32_t kBehind = 11;         // set: the controller has the host's gain only once process() does
constexpr std::uint32_t kEditorState = 12;    // what getEditorState() answers: kEditorStateGiven gives one
constexpr std::uint32_t kMeanwhile = 13;      // set: the gain the editor sends while the host next reads or sets it
constexpr std::uint32_t kLatency = 14;        // reported with a new latency, which the controller announces when it hears of it
constexpr std::uint32_t kGainsHeard = 15;     // how often the host has set the controller's gain
constexpr std::uint32_t kAnnounce = 16;       // set: process() announces new values in a zero-sample call
constexpr std::uint32_t kStubborn = 17;       // set: the editor answers every gain it hears of with a full one
constexpr std::uint32_t kNextAnswer = 18;     // the kStateAnswer that instances made from now on start with
constexpr std::uint32_t kQuarters = 19;       // set: the controller has the gain only to the nearest quarter
constexpr std::uint32_t kProgram = 20;        // reported with the gain of the program the processor changed to
constexpr std::uint32_t kGroupA1 = 0x10001;
constexpr std::uint32_t kGroupB1 = 0x10002;
constexpr std::uint32_t kGroupA2 = 0x10003;
constexpr std::uint32_t kUndeclared = 99;

constexpr double kDefaultGain = 0.5;
constexpr double kReportedGain = 0.75;
constexpr double kHighestGain = 0.95;         // the processor goes no higher, and reports where it stopped
constexpr double kCounterScale = 1000.0;

constexpr double kAnswerNotImplemented = 1.0 / 3.0;
constexpr double kAnswerFalse = 2.0 / 3.0;
constexpr double kAnswerError = 1.0;

constexpr double kEditorStateNone = 0.0;
constexpr double kEditorStateGiven = 1.0 / 3.0;
constexpr double kEditorStateFalse = 2.0 / 3.0;
constexpr double kEditorStateError = 1.0;

// The first input sample selects what the processor reports for the block.
constexpr float kReportGain = 0.5f;
constexpr float kReportUndeclared = 0.25f;
constexpr float kReportEmptyQueue = 0.125f;
constexpr float kReportLatency = 0.03125f;
constexpr std::uint32_t kNewLatency = 64;
constexpr float kReportProgram = 0.015625f;   // the gain and the program
constexpr float kReportThenPreset = 0.0078125f;   // the gain, and before the processor announces it another thread picks a preset
constexpr double kPresetMeanwhile = 0.2;
// Or has it reject the block.
constexpr float kRefuseBlock = 0.0625f;

// The MIDI controller the plug-in maps to its gain.
constexpr int kMappedChannel = 15;
constexpr int kMappedController = 20;
} // namespace duskstudio::test::stateprobevst3
