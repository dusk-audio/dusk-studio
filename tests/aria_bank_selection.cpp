#include <catch2/catch_test_macros.hpp>

#include "engine/multisample/AriaBank.h"
#include "TestTempDirectory.h"

TEST_CASE ("AriaBank preselects the program that owns the loaded SFZ",
           "[multisample][aria]")
{
    const duskstudio::test::TempDirectory temp ("dusk-aria-select");
    const auto programs = temp.path() / "Programs";
    REQUIRE (std::filesystem::create_directory (programs));

    const auto sfz = programs / "Grand.sfz";
    REQUIRE (dusk::fs::writeStringToFile (sfz, "<region> key=60 sample=*sine\n"));
    REQUIRE (dusk::fs::writeStringToFile (temp.path() / "Test.bank.xml",
        "<?xml version=\"1.0\"?>\n"
        "<AriaBank name=\"Test\" vendor=\"Dusk\">\n"
        "  <AriaProgram name=\"Grand\" gui=\"GUI/Grand.xml\">\n"
        "    <AriaElement path=\"Programs/Grand.sfz\"/>\n"
        "  </AriaProgram>\n"
        "</AriaBank>\n"));

    REQUIRE (dusk::fs::writeStringToFile (programs / "Other.bank.xml",
        R"(<AriaBank><AriaProgram name="Other"><AriaElement path="Other.sfz"/></AriaProgram></AriaBank>)"));
    const auto bank = duskstudio::AriaBank::tryLoadFromSfz (sfz);
    REQUIRE (bank.has_value());
    REQUIRE (bank->programs.size() == 1);
    REQUIRE (bank->selectedIndex == 0);
    REQUIRE (bank->programs.front().guiFile == temp.path() / "GUI" / "Grand.xml");
   #if ! defined(_WIN32)
    REQUIRE (duskstudio::AriaBank::resolveResource (programs, "~/Pictures/Knob.png")
             == dusk::fs::userHomeDir() / "Pictures" / "Knob.png");
   #endif

   #if defined(_WIN32) || defined(__APPLE__)
    const auto shouted = programs / "GRAND.SFZ";
    if (std::filesystem::exists (shouted))
    {
        const auto reopened = duskstudio::AriaBank::tryLoadFromSfz (shouted);
        REQUIRE (reopened.has_value());
        REQUIRE (reopened->selectedIndex == 0);
    }
   #endif
}
