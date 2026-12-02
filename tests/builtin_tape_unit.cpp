#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/builtin/NativeBuiltinSlot.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// The built-in tape unit is Tape Machine 2, Dusk's own DAF plug-in, run in
// process: the same plug-in the master tape runs. A tape is not transparent by
// design, so the unity assertion goes through the plug-in's own Thru path, which
// is the setting that means "off the tape", delayed by the unit's latency. The unit took over the id of the
// knob tape unit it replaced, so a session saved with that unit restores into it.

using namespace duskstudio::builtin;
using Catch::Matchers::WithinAbs;

namespace
{
constexpr double kSampleRate = 48000.0;
constexpr int    kBlock      = 256;
constexpr int    kThruPath   = 3;
constexpr double kPi         = 3.14159265358979323846;   // M_PI is non-standard
constexpr const char* kUnitId = "dusk.builtin.tape";

int paramIndex (const NativeBuiltinSlot& slot, const char* id)
{
    for (int i = 0; i < slot.paramCount(); ++i)
        if (std::string (slot.paramInfo (i)->id) == id) return i;
    FAIL ("no parameter with id " << id);
    return -1;
}

void set (NativeBuiltinSlot& slot, const char* id, float value)
{
    slot.setParamValue (paramIndex (slot, id), value);
}

float get (const NativeBuiltinSlot& slot, const char* id)
{
    return slot.getParamValue (paramIndex (slot, id));
}

void loadTape (NativeBuiltinSlot& slot)
{
    std::string error;
    REQUIRE (slot.loadUnit (kUnitId, kSampleRate, kBlock, error));
    REQUIRE (error.empty());
}

void fillTone (std::vector<float>& l, std::vector<float>& r, int startSample)
{
    for (size_t i = 0; i < l.size(); ++i)
    {
        const double t = (double) (startSample + (int) i) / kSampleRate;
        const float v = (float) (0.4 * std::sin (2.0 * kPi * 440.0 * t));
        l[i] = v;
        r[i] = v * 0.9f;
    }
}

void runSilence (NativeBuiltinSlot& slot, int blocks)
{
    std::vector<float> l ((size_t) kBlock), r ((size_t) kBlock);
    for (int b = 0; b < blocks; ++b)
    {
        std::fill (l.begin(), l.end(), 0.0f);
        std::fill (r.begin(), r.end(), 0.0f);
        slot.processStereo (l.data(), r.data(), l.data(), r.data(), kBlock);
    }
}

std::vector<std::uint8_t> bytes (const std::string& text)
{
    return { text.begin(), text.end() };
}
} // namespace

TEST_CASE ("tape unit is registered and loads", "[builtin][tape]")
{
    const auto* unit = findUnit (kUnitId);
    REQUIRE (unit != nullptr);
    REQUIRE_FALSE (unit->isInstrument);
    REQUIRE (unit->createPlugin != nullptr);

    NativeBuiltinSlot slot;
    loadTape (slot);
    REQUIRE (slot.displayName() == "Tape Machine 2");
}

TEST_CASE ("tape unit turns silence into silence", "[builtin][tape]")
{
    NativeBuiltinSlot slot;
    loadTape (slot);

    std::vector<float> l ((size_t) kBlock, 0.0f), r ((size_t) kBlock, 0.0f);
    for (int b = 0; b < 64; ++b)
    {
        std::fill (l.begin(), l.end(), 0.0f);
        std::fill (r.begin(), r.end(), 0.0f);
        slot.processStereo (l.data(), r.data(), l.data(), r.data(), kBlock);
    }

    for (int i = 0; i < kBlock; ++i)
    {
        REQUIRE (std::isfinite (l[(size_t) i]));
        REQUIRE_THAT (l[(size_t) i], WithinAbs (0.0, 1e-7));
        REQUIRE_THAT (r[(size_t) i], WithinAbs (0.0, 1e-7));
    }
}

TEST_CASE ("tape unit on the Thru path is unity gain", "[builtin][tape]")
{
    // Thru hands back the input delayed by the latency the unit reports, so a
    // track switched to it stays in step with the rest of the mix.
    NativeBuiltinSlot slot;
    loadTape (slot);
    set (slot, "signalPath", (float) kThruPath);

    // Past the plug-in's own morph to the Thru path.
    static constexpr int kBlocks = 40;
    std::vector<float> inL, inR;
    std::vector<float> l ((size_t) kBlock), r ((size_t) kBlock);
    for (int b = 0; b < kBlocks; ++b)
    {
        fillTone (l, r, b * kBlock);
        inL.insert (inL.end(), l.begin(), l.end());
        inR.insert (inR.end(), r.begin(), r.end());
        slot.processStereo (l.data(), r.data(), l.data(), r.data(), kBlock);
    }

    const int latency = slot.getLatencySamples();
    REQUIRE (latency > 0);
    const size_t start = (size_t) ((kBlocks - 1) * kBlock);
    for (size_t i = 0; i < (size_t) kBlock; ++i)
    {
        REQUIRE_THAT (l[i], WithinAbs (inL[start + i - (size_t) latency], 1e-6));
        REQUIRE_THAT (r[i], WithinAbs (inR[start + i - (size_t) latency], 1e-6));
    }
}

TEST_CASE ("tape unit reports the same latency on every path", "[builtin][tape]")
{
    NativeBuiltinSlot slot;
    loadTape (slot);

    // Repro: the core's filter round trip, which plugin delay compensation has
    // to cover.
    runSilence (slot, 1);
    const int repro = slot.getLatencySamples();
    REQUIRE (repro == 87);

    // Sync, Input and Thru delay the input by as much, so a path change never
    // moves the track against the rest of the mix.
    for (const int path : { 1, 2, kThruPath })
    {
        INFO ("signal path " << path);
        set (slot, "signalPath", (float) path);
        runSilence (slot, 1);
        REQUIRE (slot.getLatencySamples() == repro);
    }

    slot.setBypassed (true);
    REQUIRE (slot.getLatencySamples() == 0);
}

TEST_CASE ("tape unit colours the signal on its normal path", "[builtin][tape]")
{
    NativeBuiltinSlot slot;
    loadTape (slot);
    set (slot, "inputGain", 8.0f);

    std::vector<float> l ((size_t) kBlock), r ((size_t) kBlock);
    for (int b = 0; b < 20; ++b)
    {
        fillTone (l, r, b * kBlock);
        slot.processStereo (l.data(), r.data(), l.data(), r.data(), kBlock);
    }

    fillTone (l, r, 20 * kBlock);
    const auto dry = l;
    slot.processStereo (l.data(), r.data(), l.data(), r.data(), kBlock);

    float worst = 0.0f;
    for (int i = 0; i < kBlock; ++i)
        worst = std::max (worst, std::abs (l[(size_t) i] - dry[(size_t) i]));
    REQUIRE (worst > 0.01f);
}

TEST_CASE ("tape unit state round-trips", "[builtin][tape]")
{
    NativeBuiltinSlot saver;
    loadTape (saver);
    set (saver, "inputGain", 4.5f);
    set (saver, "tapeSpeed", 3.0f);
    set (saver, "bias", 62.0f);
    set (saver, "reproHF", -2.5f);

    std::vector<std::uint8_t> blob;
    REQUIRE (saver.saveState (blob));

    NativeBuiltinSlot loader;
    loadTape (loader);
    REQUIRE (loader.loadState (blob));
    REQUIRE_THAT (get (loader, "inputGain"), WithinAbs (4.5, 1e-6));
    REQUIRE_THAT (get (loader, "tapeSpeed"), WithinAbs (3.0, 1e-6));
    REQUIRE_THAT (get (loader, "bias"),      WithinAbs (62.0, 1e-6));
    REQUIRE_THAT (get (loader, "reproHF"),   WithinAbs (-2.5, 1e-6));

    NativeBuiltinSlot delay;
    std::string error;
    REQUIRE (delay.loadUnit ("dusk.builtin.delay", kSampleRate, kBlock, error));
    REQUIRE_FALSE (delay.loadState (blob));
}

TEST_CASE ("tape unit restores a session saved with the knob tape unit", "[builtin][tape]")
{
    // The knob unit's blob: its own control ids, version 1.
    const auto legacy = bytes (
        R"({"id":"dusk.builtin.tape","version":1,"params":{)"
        R"("machine":1,"speed":2,"type":3,"signal_path":1,"eq_standard":1,)"
        R"("input":4.5,"bias":62,"calibration":2,"output":-3,"hpf":80,"lpf":12000,)"
        R"("wow":0,"flutter":1.5,"noise":12,"auto_cal":0,"auto_comp":0}})");

    NativeBuiltinSlot slot;
    loadTape (slot);
    set (slot, "headWidth", 0.0f);
    REQUIRE (slot.loadState (legacy));

    REQUIRE_THAT (get (slot, "tapeMachine"),   WithinAbs (1.0, 1e-6));
    REQUIRE_THAT (get (slot, "tapeSpeed"),     WithinAbs (2.0, 1e-6));
    REQUIRE_THAT (get (slot, "tapeType"),      WithinAbs (3.0, 1e-6));
    REQUIRE_THAT (get (slot, "signalPath"),    WithinAbs (1.0, 1e-6));
    REQUIRE_THAT (get (slot, "eqStandard"),    WithinAbs (1.0, 1e-6));
    REQUIRE_THAT (get (slot, "inputGain"),     WithinAbs (4.5, 1e-6));
    REQUIRE_THAT (get (slot, "bias"),          WithinAbs (62.0, 1e-6));
    REQUIRE_THAT (get (slot, "calibration"),   WithinAbs (2.0, 1e-6));
    REQUIRE_THAT (get (slot, "outputGain"),    WithinAbs (-3.0, 1e-6));
    REQUIRE_THAT (get (slot, "highpassFreq"),  WithinAbs (80.0, 1e-4));
    REQUIRE_THAT (get (slot, "lowpassFreq"),   WithinAbs (12000.0, 1e-3));
    REQUIRE_THAT (get (slot, "wowAmount"),     WithinAbs (0.0, 1e-6));
    REQUIRE_THAT (get (slot, "flutterAmount"), WithinAbs (1.5, 1e-6));
    REQUIRE_THAT (get (slot, "noiseAmount"),   WithinAbs (12.0, 1e-6));
    REQUIRE_THAT (get (slot, "autoCal"),       WithinAbs (0.0, 1e-6));
    REQUIRE_THAT (get (slot, "autoComp"),      WithinAbs (0.0, 1e-6));

    // A control the knob unit never had restores as the plug-in's default.
    REQUIRE_THAT (get (slot, "headWidth"), WithinAbs (1.0, 1e-6));
}

namespace
{
struct Render
{
    std::vector<float> left;
    double rms = 0.0;
};

// A steady tone through a freshly loaded tape, wow and flutter off so two
// instances given the same settings render the same samples.
Render renderTone (float amplitude, const std::vector<std::pair<const char*, float>>& settings)
{
    NativeBuiltinSlot slot;
    loadTape (slot);
    set (slot, "wowAmount", 0.0f);
    set (slot, "flutterAmount", 0.0f);
    for (const auto& [id, value] : settings)
        set (slot, id, value);

    static constexpr int warmBlocks = 60;
    static constexpr int measureBlocks = 20;
    Render render;
    double sum = 0.0;
    std::vector<float> l ((size_t) kBlock), r ((size_t) kBlock);
    for (int b = 0; b < warmBlocks + measureBlocks; ++b)
    {
        fillTone (l, r, b * kBlock);
        for (auto* channel : { &l, &r })
            for (auto& s : *channel) s *= amplitude / 0.4f;
        slot.processStereo (l.data(), r.data(), l.data(), r.data(), kBlock);
        if (b < warmBlocks) continue;
        for (float s : l) sum += (double) s * s;
        render.left.insert (render.left.end(), l.begin(), l.end());
    }
    render.rms = std::sqrt (sum / (double) (measureBlocks * kBlock));
    return render;
}

double dbOf (double rms, double reference)
{
    return 20.0 * std::log10 (std::max (rms, 1.0e-12) / std::max (reference, 1.0e-12));
}

float largestDifference (const Render& a, const Render& b)
{
    float worst = 0.0f;
    for (size_t i = 0; i < a.left.size(); ++i)
        worst = std::max (worst, std::abs (a.left[i] - b.left[i]));
    return worst;
}
} // namespace

TEST_CASE ("tape unit Auto cal sets the bias itself and ignores the Bias knob", "[builtin][tape]")
{
    const auto calibratedLow  = renderTone (0.4f, { { "autoCal", 1.0f }, { "bias", 10.0f } });
    const auto calibratedHigh = renderTone (0.4f, { { "autoCal", 1.0f }, { "bias", 90.0f } });
    CHECK (largestDifference (calibratedLow, calibratedHigh) < 1.0e-6f);

    const auto manualLow  = renderTone (0.4f, { { "autoCal", 0.0f }, { "bias", 10.0f } });
    const auto manualHigh = renderTone (0.4f, { { "autoCal", 0.0f }, { "bias", 90.0f } });
    CHECK (largestDifference (manualLow, manualHigh) > 1.0e-3f);
}

TEST_CASE ("tape unit Auto comp takes the drive back off the output and overrides Output", "[builtin][tape]")
{
    static constexpr float amplitude = 0.1f;
    static constexpr double driveDb = 10.0;
    static constexpr double toleranceDb = 0.05;
    const double dry = amplitude / std::sqrt (2.0);

    const auto flat   = renderTone (amplitude, { { "autoComp", 1.0f }, { "inputGain", 0.0f },
                                                 { "outputGain", -12.0f } });
    const auto driven = renderTone (amplitude, { { "autoComp", 1.0f }, { "inputGain", (float) driveDb },
                                                 { "outputGain", -12.0f } });
    const auto open   = renderTone (amplitude, { { "autoComp", 0.0f }, { "inputGain", 0.0f },
                                                 { "outputGain", 0.0f } });
    const auto hot    = renderTone (amplitude, { { "autoComp", 0.0f }, { "inputGain", (float) driveDb },
                                                 { "outputGain", 0.0f } });
    INFO ("Auto comp on: " << dbOf (flat.rms, dry) << " dB flat, " << dbOf (driven.rms, dry) << " dB driven; "
          "off: " << dbOf (open.rms, dry) << " dB flat, " << dbOf (hot.rms, dry) << " dB driven");
    CHECK_THAT (dbOf (flat.rms, dry), WithinAbs (0.0, 1.5));
    CHECK_THAT (dbOf (flat.rms, open.rms), WithinAbs (0.0, toleranceDb));
    CHECK_THAT (dbOf (driven.rms, hot.rms), WithinAbs (-driveDb, toleranceDb));

    const auto trimmed = renderTone (amplitude, { { "autoComp", 0.0f }, { "inputGain", 0.0f },
                                                  { "outputGain", -12.0f } });
    INFO ("Auto comp off: " << dbOf (trimmed.rms, open.rms) << " dB at -12 out");
    CHECK (dbOf (trimmed.rms, open.rms) < -9.0);
    CHECK (dbOf (hot.rms, dry) > 3.0);
}
