#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "session/Session.h"
#include "ui/console/ValueText.h"

#include <string>

using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;

TEST_CASE ("Value text: the fader reads -INF at the mute threshold and parses it back", "[console][valuetext]")
{
    CHECK (valuetext::fader (-4.2) == "-4.2 dB");
    CHECK (valuetext::fader (0.0) == "0.0 dB");
    CHECK (valuetext::fader (6.0) == "6.0 dB");
    CHECK (valuetext::fader (ChannelStripParams::kFaderInfThreshDb) == "-INF dB");
    CHECK (valuetext::fader (-96.0) == "-INF dB");

    CHECK_THAT (valuetext::faderFromText ("-INF"), WithinAbs (ChannelStripParams::kFaderMinDb, 1.0e-9));
    CHECK_THAT (valuetext::faderFromText ("-inf dB"), WithinAbs (ChannelStripParams::kFaderMinDb, 1.0e-9));
    CHECK_THAT (valuetext::faderFromText ("-4.2"), WithinAbs (-4.2, 1.0e-9));
    CHECK_THAT (valuetext::faderFromText (" +3 dB"), WithinAbs (3.0, 1.0e-9));
    CHECK_THAT (valuetext::faderFromText ("-12.5dB"), WithinAbs (-12.5, 1.0e-9));
}

TEST_CASE ("Value text: a strip's fader readout shows the level alone, and infinity once off", "[console][valuetext]")
{
    CHECK (valuetext::faderReadout (-4.2) == "-4.2");
    CHECK (valuetext::faderReadout (0.0) == "0.0");
    CHECK (valuetext::faderReadout (12.0) == "12.0");
    CHECK (valuetext::faderReadout (-89.9) == "-89.9");
    CHECK (valuetext::faderReadout (-89.95) == "\xe2\x88\x9e");
    CHECK (valuetext::faderReadout (ChannelStripParams::kFaderMinDb) == "\xe2\x88\x9e");

    SECTION ("typed text sets the level it names")
    {
        CHECK_THAT (valuetext::typedFader ("-6").value_or (99.0), WithinAbs (-6.0, 1.0e-9));
        CHECK_THAT (valuetext::typedFader ("+3 dB").value_or (99.0), WithinAbs (3.0, 1.0e-9));
        CHECK_THAT (valuetext::typedFader ("-INF").value_or (99.0), WithinAbs (ChannelStripParams::kFaderMinDb, 1.0e-9));
    }
    SECTION ("text that names no level sets nothing, the infinity sign left as it was among it")
    {
        CHECK_FALSE (valuetext::typedFader ("\xe2\x88\x9e").has_value());
        CHECK_FALSE (valuetext::typedFader ("loud").has_value());
        CHECK_FALSE (valuetext::typedFader ("").has_value());
    }
}

TEST_CASE ("Value text: pan reads C, L and R, and parses them back", "[console][valuetext]")
{
    CHECK (valuetext::pan (0.0) == "C");
    CHECK (valuetext::pan (0.004) == "C");
    CHECK (valuetext::pan (-0.42) == "L42");
    CHECK (valuetext::pan (0.42) == "R42");
    CHECK (valuetext::pan (-1.0) == "L100");

    CHECK_THAT (valuetext::panFromText ("C").value_or (9.0), WithinAbs (0.0, 1.0e-9));
    CHECK_THAT (valuetext::panFromText ("centre").value_or (9.0), WithinAbs (0.0, 1.0e-9));
    CHECK_THAT (valuetext::panFromText ("L42").value_or (9.0), WithinAbs (-0.42, 1.0e-9));
    CHECK_THAT (valuetext::panFromText ("r 42").value_or (9.0), WithinAbs (0.42, 1.0e-9));
    CHECK_THAT (valuetext::panFromText ("42L").value_or (9.0), WithinAbs (-0.42, 1.0e-9));
    CHECK_THAT (valuetext::panFromText ("L150").value_or (9.0), WithinAbs (-1.0, 1.0e-9));
    CHECK_THAT (valuetext::panFromText ("-0.42").value_or (9.0), WithinAbs (-0.42, 1.0e-9));
    CHECK_FALSE (valuetext::panFromText ("left").has_value());
}

TEST_CASE ("Value text: filters read OFF and kilohertz, and parse both", "[console][valuetext]")
{
    CHECK (valuetext::filter (false, 120.0, 120.0, 20.0, 300.0) == "OFF");
    CHECK (valuetext::filter (true, 120.0, 120.0, 20.0, 300.0) == "120");
    CHECK (valuetext::filter (true, 8000.0, 8000.0, 3000.0, 20000.0) == "8k");
    CHECK (valuetext::filter (true, 12340.0, 12340.0, 3000.0, 20000.0) == "12.3k");
    // A converted session's filter past the knob's stop reads what it plays.
    CHECK (valuetext::filter (true, 20.0, 15.0, 20.0, 300.0) == "15");

    CHECK_THAT (valuetext::frequencyFromText ("OFF", 20.0), WithinAbs (20.0, 1.0e-9));
    CHECK_THAT (valuetext::frequencyFromText ("8k", 20.0), WithinAbs (8000.0, 1.0e-9));
    CHECK_THAT (valuetext::frequencyFromText ("8 kHz", 20.0), WithinAbs (8000.0, 1.0e-9));
    CHECK_THAT (valuetext::frequencyFromText ("1.2k", 20.0), WithinAbs (1200.0, 1.0e-9));
    CHECK_THAT (valuetext::frequencyFromText ("250 Hz", 20.0), WithinAbs (250.0, 1.0e-9));
}

TEST_CASE ("Value text: sends read OFF at the bottom stop and parse a signed level", "[console][valuetext]")
{
    CHECK (valuetext::send (ChannelStripParams::kAuxSendOffDb) == "OFF");
    CHECK (valuetext::send (-60.0) == "OFF");
    CHECK (valuetext::send (-59.9) == "-59.9 dB");
    CHECK (valuetext::send (-12.0) == "-12.0 dB");
    CHECK (valuetext::send (3.0) == "3.0 dB");

    CHECK_THAT (valuetext::sendFromText ("+3 dB"), WithinAbs (3.0, 1.0e-9));
    CHECK_THAT (valuetext::sendFromText ("OFF"), WithinAbs (-60.0, 1.0e-9));
    CHECK_THAT (valuetext::sendFromText ("-12"), WithinAbs (-12.0, 1.0e-9));
}

TEST_CASE ("Value text: EQ band gain drops a whole dB's decimal", "[console][valuetext]")
{
    CHECK (valuetext::bandGain (3.0) == "+3");
    CHECK (valuetext::bandGain (0.0) == "0");
    CHECK (valuetext::bandGain (-2.0) == "-2");
    CHECK (valuetext::bandGain (-1.5) == "-1.5");
}

TEST_CASE ("Value text: the FET ratio reads and parses 4:1 to All", "[console][valuetext]")
{
    CHECK (valuetext::fetRatio (0) == "4:1");
    CHECK (valuetext::fetRatio (3) == "20:1");
    CHECK (valuetext::fetRatio (4) == "All");

    CHECK (valuetext::fetRatioFromText ("4:1") == 0);
    CHECK (valuetext::fetRatioFromText ("8:1") == 1);
    CHECK (valuetext::fetRatioFromText (" 12 : 1 ") == 2);
    CHECK (valuetext::fetRatioFromText ("20 to 1") == 3);
    CHECK (valuetext::fetRatioFromText ("ALL") == 4);
    CHECK (valuetext::fetRatioFromText ("0") == 0);
    CHECK_FALSE (valuetext::fetRatioFromText ("6:1").has_value());
}

TEST_CASE ("Value text: compressor controls read the plug-in's own text", "[console][valuetext]")
{
    valuetext::CompText engine;
    engine.text = [] (CompStage, CompParamId, float value) { return std::to_string ((int) value) + " ms"; };
    engine.parse = [] (CompStage, CompParamId, const std::string& text, float& value)
    {
        if (text != "five") return false;
        value = 5.0f;
        return true;
    };
    CHECK (valuetext::comp (engine, CompStage::Strip, CompParamId::FetAttack, 3.0f) == "3 ms");
    CHECK (valuetext::compFromText (engine, CompStage::Strip, CompParamId::FetAttack, "five") == 5.0f);
    CHECK_FALSE (valuetext::compFromText (engine, CompStage::Strip, CompParamId::FetAttack, "4").has_value());
    // The ratio buttons parse even where the plug-in's text does not.
    CHECK (valuetext::compFromText (engine, CompStage::Strip, CompParamId::FetRatio, "8:1") == 1.0f);

    const valuetext::CompText none;
    CHECK (valuetext::comp (none, CompStage::Strip, CompParamId::FetRatio, 0.0f) == "4:1");
    CHECK (valuetext::compFromText (none, CompStage::Strip, CompParamId::FetOutput, "+2.5") == 2.5f);
}
