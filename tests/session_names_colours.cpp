#include <catch2/catch_test_macros.hpp>

#include "TestTempDirectory.h"
#include "foundation/Argb.h"
#include "foundation/UndoManager.h"
#include "session/ParamEditAction.h"
#include "session/Session.h"
#include "session/SessionSerializer.h"

#include <juce_graphics/juce_graphics.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <string>

using namespace duskstudio;

namespace
{
const std::string kCjk = "\xe9\xbc\x93\xe7\xbb\x84 \xe3\x83\x89\xe3\x83\xa9\xe3\x83\xa0";          // Chinese, Japanese
const std::string kHebrew = "\xd7\xa9\xd7\x99\xd7\xa8\xd7\x94 1";                                 // RTL with a digit
const std::string kArabic = "\xd8\xb5\xd9\x88\xd8\xaa \xd8\xb1\xd8\xa6\xd9\x8a\xd8\xb3\xd9\x8a"; // RTL
const std::string kMixed = "Vox \xd7\x90 \xf0\x9f\x8e\xa4";                                       // LTR, RTL, emoji

nlohmann::json readJson (const std::filesystem::path& file)
{
    std::ifstream in (file);
    return nlohmann::json::parse (in);
}

void writeText (const std::filesystem::path& file, const std::string& text)
{
    std::ofstream out (file, std::ios::binary);
    out << text;
}
} // namespace

TEST_CASE ("Track, bus and aux lane names and colours survive save and load", "[session][serializer][names]")
{
    const test::TempDirectory dir ("dusk-names-colours");
    const auto file = dir.path() / "session.json";

    Session saved;
    saved.track (0).name = kCjk;
    saved.track (0).colour = 0xff112233u;
    saved.track (1).name = kHebrew;
    saved.track (1).colour = 0x80a0b0c0u;
    saved.track (23).name = kMixed;
    saved.track (23).colour = 0x00000000u;
    saved.bus (2).name = kArabic;
    saved.bus (2).colour = 0xfffedcbau;
    saved.auxLane (3).name = kMixed;
    saved.auxLane (3).colour = 0xff0000ffu;
    REQUIRE (SessionSerializer::save (saved, file));

    Session loaded;
    REQUIRE (SessionSerializer::load (loaded, file));
    CHECK (loaded.track (0).name == kCjk);
    CHECK (loaded.track (0).colour == 0xff112233u);
    CHECK (loaded.track (1).name == kHebrew);
    CHECK (loaded.track (1).colour == 0x80a0b0c0u);
    CHECK (loaded.track (23).name == kMixed);
    CHECK (loaded.track (23).colour == 0x00000000u);
    CHECK (loaded.bus (2).name == kArabic);
    CHECK (loaded.bus (2).colour == 0xfffedcbau);
    CHECK (loaded.auxLane (3).name == kMixed);
    CHECK (loaded.auxLane (3).colour == 0xff0000ffu);
}

TEST_CASE ("Names and colours keep their JSON keys, text and colour encoding", "[session][serializer][names]")
{
    const test::TempDirectory dir ("dusk-names-colours-json");
    const auto file = dir.path() / "session.json";

    Session session;
    session.track (0).name = kCjk;
    session.track (0).colour = 0xff6090d0u;
    session.track (1).colour = 0x000a0b0cu;
    session.bus (0).name = kHebrew;
    session.bus (0).colour = 0xffabcdefu;
    session.auxLane (0).name = kArabic;
    session.auxLane (0).colour = 0x12345678u;
    REQUIRE (SessionSerializer::save (session, file));

    const auto json = readJson (file);
    const auto& track = json.at ("tracks").at (0);
    CHECK (track.at ("name").get<std::string>() == kCjk);
    CHECK (track.at ("colour").get<std::string>() == "ff6090d0");
    CHECK (json.at ("tracks").at (1).at ("colour").get<std::string>() == "000a0b0c");
    CHECK (json.at ("buses").at (0).at ("name").get<std::string>() == kHebrew);
    CHECK (json.at ("buses").at (0).at ("colour").get<std::string>() == "ffabcdef");
    CHECK (json.at ("aux_lanes").at (0).at ("name").get<std::string>() == kArabic);
    CHECK (json.at ("aux_lanes").at (0).at ("colour").get<std::string>() == "12345678");

    // The text JUCE's toHexString wrote for the same words before the switch.
    for (const std::uint32_t argb : { 0xff6090d0u, 0x000a0b0cu, 0xffabcdefu, 0x12345678u })
    {
        const auto juceText = juce::String::toHexString ((int) argb).paddedLeft ('0', 8).toStdString();
        CAPTURE (juceText);
        CHECK (json.dump().find ("\"" + juceText + "\"") != std::string::npos);
    }
}

TEST_CASE ("Colours load the way earlier sessions were read", "[session][serializer][names]")
{
    const test::TempDirectory dir ("dusk-names-colours-read");
    const auto file = dir.path() / "session.json";

    for (const std::string text : { "AABBCCDD", "ff8040", "FF8040", "00000000", "1a2B3c4D" })
    {
        writeText (file, R"({"version":3,"tracks":[{"name":"T","colour":")" + text + R"("}],)"
                         R"("buses":[{"colour":")" + text + R"("}],"aux_lanes":[{"colour":")" + text + R"("}]})");
        Session session;
        REQUIRE (SessionSerializer::load (session, file));
        const auto expected = (std::uint32_t) juce::String (text).getHexValue64();
        CAPTURE (text);
        CHECK (session.track (0).colour == expected);
        CHECK (session.bus (0).colour == expected);
        CHECK (session.auxLane (0).colour == expected);
    }
}

TEST_CASE ("Default strip colours match JUCE's fromHSV", "[session][names]")
{
    const Session session;
    for (int i = 0; i < Session::kNumTracks; ++i)
    {
        const float hue = static_cast<float> (i) / static_cast<float> (Session::kNumTracks);
        CHECK (session.track (i).colour == juce::Colour::fromHSV (hue, 0.45f, 0.75f, 1.0f).getARGB());
    }
    for (int i = 0; i < Session::kNumBuses; ++i)
        CHECK (session.bus (i).colour
               == juce::Colour::fromHSV (0.55f + static_cast<float> (i) * 0.07f, 0.35f, 0.72f, 1.0f).getARGB());
    for (int i = 0; i < Session::kNumAuxLanes; ++i)
        CHECK (session.auxLane (i).colour
               == juce::Colour::fromHSV (0.78f + static_cast<float> (i) * 0.05f, 0.40f, 0.78f, 1.0f).getARGB());

    for (int h = -4; h <= 40; ++h)
        for (const float s : { -0.1f, 0.0f, 0.3f, 0.45f, 1.0f, 1.2f })
            for (const float v : { 0.0f, 0.5f, 0.75f, 1.0f, 1.3f })
                for (const float a : { 0.0f, 0.5f, 1.0f })
                {
                    const float hue = (float) h / 36.0f;
                    CAPTURE (hue, s, v, a);
                    CHECK (dusk::argb::fromHsv (hue, s, v, a) == juce::Colour::fromHSV (hue, s, v, a).getARGB());
                }
}

TEST_CASE ("Scaled and brightened colours match JUCE's", "[session][names]")
{
    const std::array<std::uint32_t, 6> levels { 0, 37, 96, 128, 208, 255 };
    for (const auto r : levels)
        for (const auto g : levels)
            for (const auto b : levels)
                for (const float amount : { 0.0f, 0.2f, 0.3f, 0.55f, 0.65f, 0.85f, 1.0f, 1.4f })
                {
                    const std::uint32_t mine = 0x80000000u | (r << 16) | (g << 8) | b;
                    const juce::Colour theirs (mine);
                    CAPTURE (mine, amount);
                    CHECK (dusk::argb::scaleHsv (mine, amount, 1.0f) == theirs.withMultipliedSaturation (amount).getARGB());
                    CHECK (dusk::argb::scaleHsv (mine, 1.0f, amount) == theirs.withMultipliedBrightness (amount).getARGB());
                    CHECK (dusk::argb::brighter (mine, amount) == theirs.brighter (amount).getARGB());
                    const float alpha = std::min (amount, 1.0f);
                    CHECK (dusk::argb::withAlpha (mine, alpha) == theirs.withAlpha (alpha).getARGB());
                }
}

TEST_CASE ("Undo of a rename or recolour restores the old name and colour", "[session][undo][names]")
{
    Session session;
    dusk::UndoManager undo;
    const auto rename = [&] (std::string& field, std::string to)
    {
        undo.beginNewTransaction ("Track name");
        undo.perform (new ParamEditAction ([&field, to] { field = to; }, [&field, from = field] { field = from; }));
    };
    const auto recolour = [&] (std::uint32_t& field, std::uint32_t to)
    {
        undo.beginNewTransaction ("Track colour");
        undo.perform (new ParamEditAction ([&field, to] { field = to; }, [&field, from = field] { field = from; }));
    };

    const auto trackName = session.track (4).name;
    const auto trackColour = session.track (4).colour;
    const auto busName = session.bus (1).name;
    const auto laneColour = session.auxLane (2).colour;

    rename (session.track (4).name, kCjk);
    recolour (session.track (4).colour, 0xff102030u);
    rename (session.bus (1).name, kHebrew);
    recolour (session.auxLane (2).colour, 0x00000000u);
    rename (session.track (4).name, kArabic);
    REQUIRE (session.track (4).name == kArabic);

    REQUIRE (undo.undo());
    CHECK (session.track (4).name == kCjk);
    REQUIRE (undo.undo());
    CHECK (session.auxLane (2).colour == laneColour);
    REQUIRE (undo.undo());
    CHECK (session.bus (1).name == busName);
    REQUIRE (undo.undo());
    CHECK (session.track (4).colour == trackColour);
    REQUIRE (undo.undo());
    CHECK (session.track (4).name == trackName);

    REQUIRE (undo.redo());
    CHECK (session.track (4).name == kCjk);
}
