#pragma once

// The master tape as the console tests stand it in for the engine.

#include "ui/console/ConsoleParameters.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace duskstudio::console::testing
{
// Tape Machine 2's strip parameters as the plug-in declares them, in an order of
// their own, with a bypass and a meter among them.
enum TapeIndex
{
    kBypass,
    kMachine,
    kSpeed,
    kInput,
    kBias,
    kAutoCal,
    kOutput,
    kAutoComp,
    kVuL,
    kTapeCount
};

inline std::vector<builtin::DafParamDesc> tapeParams()
{
    const auto param = [] (const char* symbol, float lo, float hi, float def, const char* unit = "")
    {
        builtin::DafParamDesc d;
        d.symbol = symbol;
        d.minValue = lo;
        d.maxValue = hi;
        d.defaultValue = def;
        d.unit = unit;
        return d;
    };
    std::vector<builtin::DafParamDesc> params (kTapeCount);
    params[kBypass] = param ("daf_bypass", 0.0f, 1.0f, 0.0f);
    params[kMachine] = param ("tapeMachine", 0.0f, 1.0f, 0.0f);
    params[kMachine].enumValues = { 0.0f, 1.0f };
    params[kMachine].enumLabels = { "Swiss", "American" };
    params[kSpeed] = param ("tapeSpeed", 0.0f, 3.0f, 1.0f);
    params[kSpeed].enumValues = { 0.0f, 1.0f, 2.0f, 3.0f };
    params[kSpeed].enumLabels = { "7.5 IPS", "15 IPS", "30 IPS", "3.75 IPS" };
    params[kInput] = param ("inputGain", -12.0f, 12.0f, 0.0f, "dB");
    params[kBias] = param ("bias", 0.0f, 100.0f, 50.0f, "%");
    params[kAutoCal] = param ("autoCal", 0.0f, 1.0f, 1.0f);
    params[kOutput] = param ("outputGain", -12.0f, 12.0f, 0.0f, "dB");
    params[kAutoComp] = param ("autoComp", 0.0f, 1.0f, 1.0f);
    params[kVuL] = param ("vuL", 0.0f, 1.0f, 0.0f);
    params[kVuL].isOutput = true;
    return params;
}

// A binding over a plain store, standing in for the engine's MasterTape.
struct FakeTape
{
    std::shared_ptr<std::array<float, kTapeCount>> values = std::make_shared<std::array<float, kTapeCount>>();
    TapeBinding binding = bindTape (tapeParams());

    FakeTape()
    {
        for (int i = 0; i < kTapeCount; ++i)
            (*values)[(size_t) i] = binding.params[(size_t) i].defaultValue;
        binding.read = [v = values] (const MasterBusParams&, int index) { return (*v)[(size_t) index]; };
        binding.write = [v = values] (MasterBusParams&, int index, float value) { (*v)[(size_t) index] = value; };
        binding.text = [] (int, float value)
        {
            char out[32];
            std::snprintf (out, sizeof out, "%.1f dB", (double) value);
            return std::string (out);
        };
        binding.parse = [] (int, const std::string& text, float& value)
        {
            char* end = nullptr;
            value = std::strtof (text.c_str(), &end);
            return end != text.c_str();
        };
    }

    float& operator[] (int index) { return (*values)[(size_t) index]; }
};
} // namespace duskstudio::console::testing
