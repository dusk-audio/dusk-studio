#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/multisample/AriaBank.h"
#include "engine/multisample/AriaGui.h"
#include "TestTempDirectory.h"

namespace
{
std::optional<duskstudio::AriaGuiDoc> parseGui (std::string_view contents)
{
    const duskstudio::test::TempDirectory temp ("dusk-aria-gui");
    const auto file = temp.path() / "Skin.xml";
    REQUIRE (dusk::fs::writeStringToFile (file, contents));
    return duskstudio::AriaGuiDoc::parse (file);
}

void checkBounds (const duskstudio::AriaBounds& bounds, int x, int y, int width, int height)
{
    REQUIRE (bounds.x == x);
    REQUIRE (bounds.y == y);
    REQUIRE (bounds.width == width);
    REQUIRE (bounds.height == height);
}
}

TEST_CASE("AriaGui: parses GUI root + StaticImage + StaticText", "[aria_gui]")
{
    const auto xml = R"(<GUI w="800" h="400">
        <StaticImage x="0" y="0" w="800" h="400" image="bg.png" transparent="0" />
        <StaticText x="10" y="12" w="60" h="20" text="Hello"
                    color_text="#FFCC00FF" transparent="1" />
    </GUI>)";

    const auto docOpt = parseGui (xml);
    REQUIRE(docOpt.has_value());

    auto& d = *docOpt;
    REQUIRE(d.width  == 800);
    REQUIRE(d.height == 400);
    REQUIRE(d.widgets.size() == 2);

    REQUIRE(d.widgets[0].kind == duskstudio::AriaWidgetKind::StaticImage);
    REQUIRE(d.widgets[0].image == "bg.png");
    REQUIRE_FALSE(d.widgets[0].transparent);
    REQUIRE(d.widgets[0].bounds.width  == 800);
    REQUIRE(d.widgets[0].bounds.height == 400);

    REQUIRE(d.widgets[1].kind == duskstudio::AriaWidgetKind::StaticText);
    REQUIRE(d.widgets[1].text == "Hello");
    REQUIRE(d.widgets[1].textColour == 0xFFFFCC00u);
    REQUIRE(d.widgets[1].transparent);
}

TEST_CASE("AriaGui: crowded captions keep separate space above their controls", "[aria_gui][regression]")
{
    const auto doc = parseGui (R"(<GUI w="775" h="335">
        <StaticText x="252" y="25" w="50" h="20" text="Snap" />
        <StaticText x="282" y="25" w="50" h="20" text="Punch" />
        <StaticText x="312" y="25" w="50" h="20" text="Epic" />
        <StaticText x="342" y="25" w="50" h="20" text="Length" />
        <StaticText x="192" y="9" w="50" h="20" text="SNARE" />
        <StaticText x="252" y="112" w="50" h="18" text="Tune" />
        <StaticText x="280" y="25" w="0" h="20" text="Hidden" />
        <Slider param="83" x="264" y="41" w="12" h="69" />
        <StaticImage x="0" y="0" w="773" h="333" image="bg.png" />
        <StaticText x="450" y="25" w="60" h="20" text="Wide" />
        <StaticText x="512" y="25" w="8" h="20" text="I" />
    </GUI>)");
    REQUIRE(doc.has_value());
    REQUIRE(doc->width == 775);
    REQUIRE(doc->height == 335);
    REQUIRE(doc->widgets.size() == 11);

    for (size_t i = 0; i < 4; ++i)
    {
        const auto& bounds = doc->widgets[i].bounds;
        REQUIRE(bounds.x + bounds.width / 2 == 277 + (int) i * 30);
        REQUIRE(bounds.y == 25);
        REQUIRE(bounds.height == 20);
        REQUIRE(bounds.width == 28);
        if (i > 0)
            REQUIRE (doc->widgets[i - 1].bounds.x + doc->widgets[i - 1].bounds.width <= bounds.x);
    }
    checkBounds (doc->widgets[4].bounds, 192, 9, 50, 20);
    checkBounds (doc->widgets[5].bounds, 252, 112, 50, 18);
    REQUIRE(doc->widgets[6].bounds.isEmpty());
    checkBounds (doc->widgets[7].bounds, 264, 41, 12, 69);
    REQUIRE(doc->widgets[7].paramCC == 83);
    checkBounds (doc->widgets[8].bounds, 0, 0, 773, 333);
    checkBounds (doc->widgets[9].bounds, 450, 25, 60, 20);
    checkBounds (doc->widgets[10].bounds, 512, 25, 8, 20);
}

TEST_CASE("AriaGui: parses Slider with filmstrip handle/bg + orientation",
          "[aria_gui]")
{
    const auto xml = R"(<GUI w="200" h="100">
        <Slider param="38" x="21" y="28" w="12" h="69"
                orientation="vertical"
                image_handle="fader_handle.png" image_bg="fader_slot_69.png" />
        <Slider param="42" x="10" y="50" w="100" h="12"
                orientation="horizontal" />
    </GUI>)";

    const auto docOpt = parseGui (xml);
    REQUIRE(docOpt.has_value());
    auto& d = *docOpt;

    REQUIRE(d.widgets.size() == 2);
    REQUIRE(d.widgets[0].kind        == duskstudio::AriaWidgetKind::Slider);
    REQUIRE(d.widgets[0].paramCC     == 38);
    REQUIRE(d.widgets[0].orient      == duskstudio::AriaOrientation::Vertical);
    REQUIRE(d.widgets[0].imageHandle == "fader_handle.png");
    REQUIRE(d.widgets[0].imageBg     == "fader_slot_69.png");

    REQUIRE(d.widgets[1].orient == duskstudio::AriaOrientation::Horizontal);
}

TEST_CASE("AriaGui: parses Knob with filmstrip image + frame count",
          "[aria_gui]")
{
    const auto xml = R"(<GUI w="200" h="100">
        <Knob param="40" x="14" y="110" image="Drum_knob.png" frames="128" />
        <Knob param="41" x="54" y="110" image="Drum_knob.png" frames="64"  />
    </GUI>)";

    const auto docOpt = parseGui (xml);
    REQUIRE(docOpt.has_value());
    auto& d = *docOpt;

    REQUIRE(d.widgets.size() == 2);
    REQUIRE(d.widgets[0].kind    == duskstudio::AriaWidgetKind::Knob);
    REQUIRE(d.widgets[0].paramCC == 40);
    REQUIRE(d.widgets[0].image   == "Drum_knob.png");
    REQUIRE(d.widgets[0].frames  == 128);
    REQUIRE(d.widgets[1].frames  == 64);
}

TEST_CASE("AriaGui: parses OptionMenu + nested OptionItem children",
          "[aria_gui]")
{
    // Sforzando-style OptionItem uses `name=` for display + `value=`
    // as a normalized float 0..1. Older fixtures (and a few non-ARIA
    // libraries) may still write `text=` - the parser accepts either.
    const auto xml = R"(<GUI w="200" h="100">
        <OptionMenu param="100" x="10" y="20" w="80" h="20">
            <OptionItem name="Off"      value="0"     />
            <OptionItem name="Moderate" value="0.5"   />
            <OptionItem text="Heavy"    value="1"     />
        </OptionMenu>
    </GUI>)";

    const auto docOpt = parseGui (xml);
    REQUIRE(docOpt.has_value());
    auto& d = *docOpt;

    REQUIRE(d.widgets.size() == 1);
    REQUIRE(d.widgets[0].kind           == duskstudio::AriaWidgetKind::OptionMenu);
    REQUIRE(d.widgets[0].paramCC        == 100);
    REQUIRE(d.widgets[0].options.size() == 3);
    REQUIRE(d.widgets[0].options[0].text  == "Off");
    REQUIRE_THAT (d.widgets[0].options[0].value, Catch::Matchers::WithinAbs (0.0f, 1e-6f));
    REQUIRE(d.widgets[0].options[1].text  == "Moderate");
    REQUIRE_THAT (d.widgets[0].options[1].value, Catch::Matchers::WithinAbs (0.5f, 1e-6f));
    REQUIRE(d.widgets[0].options[2].text  == "Heavy");  // text= fallback
    REQUIRE_THAT (d.widgets[0].options[2].value, Catch::Matchers::WithinAbs (1.0f, 1e-6f));
}

TEST_CASE("AriaGui: parses CommandButton with launch_url command",
          "[aria_gui]")
{
    const auto xml = R"(<GUI w="200" h="100">
        <CommandButton command="launch_url"
                       data0="http://www.example.com/"
                       x="17" y="58" w="78" h="60" image="btn.png" />
    </GUI>)";

    const auto docOpt = parseGui (xml);
    REQUIRE(docOpt.has_value());

    auto& w = docOpt->widgets.at(0);
    REQUIRE(w.kind    == duskstudio::AriaWidgetKind::CommandButton);
    REQUIRE(w.command == "launch_url");
    REQUIRE(w.data0   == "http://www.example.com/");
    REQUIRE(w.image   == "btn.png");
}

TEST_CASE("AriaGui: unknown tags survive as Unknown widget for placeholder",
          "[aria_gui]")
{
    const auto xml = R"(<GUI w="100" h="100">
        <FrobnicateNozzle x="0" y="0" w="50" h="50" />
    </GUI>)";

    const auto docOpt = parseGui (xml);
    REQUIRE(docOpt.has_value());
    auto& d = *docOpt;

    REQUIRE(d.widgets.size() == 1);
    REQUIRE(d.widgets[0].kind    == duskstudio::AriaWidgetKind::Unknown);
    REQUIRE(d.widgets[0].tagName == "FrobnicateNozzle");
}

TEST_CASE("AriaGui: invalid root or missing dimensions returns nullopt",
          "[aria_gui]")
{
    SECTION("non-GUI root")
    {
        REQUIRE_FALSE (parseGui ("<NotGui w=\"100\" h=\"100\" />").has_value());
    }
    SECTION("missing w/h")
    {
        REQUIRE_FALSE (parseGui ("<GUI />").has_value());
    }
    SECTION("unrenderable dimensions")
    {
        REQUIRE_FALSE (parseGui ("<GUI w=\"2147483647\" h=\"100\" />").has_value());
        REQUIRE_FALSE (parseGui ("<GUI w=\"100\" h=\"2147483647\" />").has_value());
        REQUIRE (parseGui ("<GUI w=\"4096\" h=\"2160\" />").has_value());
    }
    SECTION("non-existent file")
    {
        const duskstudio::test::TempDirectory temp ("dusk-aria-gui-missing");
        REQUIRE_FALSE (duskstudio::AriaGuiDoc::parse (temp.path() / "missing.xml").has_value());
    }
}

TEST_CASE("AriaBank: parses programs + resolves sfz / gui paths against bank dir",
          "[aria_bank]")
{
    // Lay out a minimal Swirly-shaped tree in a temp dir:
    //   tmp/Pack.bank.xml
    //   tmp/Programs/A.sfz
    //   tmp/Programs/B.sfz
    //   tmp/GUI/A.xml
    const duskstudio::test::TempDirectory temp ("dusk-aria-bank");
    const auto& root = temp.path();
    const auto programsDir = root / "Programs";
    const auto guiDir = root / "GUI";
    REQUIRE (std::filesystem::create_directory (programsDir));
    REQUIRE (std::filesystem::create_directory (guiDir));

    const auto sfzA = programsDir / "A.sfz";
    const auto sfzB = programsDir / "B.sfz";
    const auto guiA = guiDir / "A.xml";
    REQUIRE (dusk::fs::writeStringToFile (sfzA, "// A"));
    REQUIRE (dusk::fs::writeStringToFile (sfzB, "// B"));
    REQUIRE (dusk::fs::writeStringToFile (guiA, "<GUI w=\"100\" h=\"100\" />"));

    const auto bankFile = root / "Pack.bank.xml";
    REQUIRE (dusk::fs::writeStringToFile (bankFile, R"(<?xml version="1.0"?>
    <Key>example</Key>
    <AriaBank name="Test" vendor="Acme">
        <AriaProgram name="Prog A" gui="GUI/A.xml">
            <AriaElement path="Programs/A.sfz" />
        </AriaProgram>
        <AriaProgram name="Alias"><AriaElement path="Programs/./A.sfz" /></AriaProgram>
        <AriaProgram name="Prog B" gui="GUI/B.xml">
            <AriaElement path="Programs/B.sfz" />
        </AriaProgram>
    </AriaBank>)"));

    auto bankOpt = duskstudio::AriaBank::tryLoadFromSfz(sfzB);
    REQUIRE(bankOpt.has_value());
    auto& b = *bankOpt;
    REQUIRE(b.bankName == "Test");
    REQUIRE(b.vendor   == "Acme");
    REQUIRE(b.programs.size() == 2);
    REQUIRE(b.programs[0].name == "Prog A");
    REQUIRE(b.programs[0].sfzFile == sfzA);
    REQUIRE(b.programs[0].guiFile == guiA);
    REQUIRE(b.programs[1].sfzFile == sfzB);
    REQUIRE(b.selectedIndex == 1);

    const auto direct = duskstudio::AriaBank::tryLoadFromSfz (bankFile);
    REQUIRE (direct.has_value());
    REQUIRE (direct->programs.size() == 2);
    REQUIRE (direct->selectedIndex == -1);
}

TEST_CASE("AriaBank: returns nullopt when no *.bank.xml is found",
          "[aria_bank]")
{
    const duskstudio::test::TempDirectory temp ("dusk-aria-no-bank");
    const auto folder = temp.path() / "a" / "b" / "c" / "d";
    REQUIRE (std::filesystem::create_directories (folder));
    const auto sfz = folder / "lonely.sfz";
    REQUIRE (dusk::fs::writeStringToFile (sfz, "// no bank manifest in this tree"));
    REQUIRE_FALSE (duskstudio::AriaBank::tryLoadFromSfz (sfz).has_value());
}
