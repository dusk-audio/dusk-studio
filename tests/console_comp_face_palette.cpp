#include <catch2/catch_test_macros.hpp>

#include "ui/console/CompFacePalette.h"

#include <array>
#include <cstdint>
#include <string>

using namespace duskstudio;
using namespace duskstudio::console;

TEST_CASE ("Compressor face: header, controls, footer and gain reduction ladder stack inside the face",
           "[console][compface]")
{
    REQUIRE (kCompHeaderInsetY + kCompHeaderHeight <= kCompControlRowTop);
    REQUIRE (kCompControlRowTop + kCompControlRowHeight <= kCompFooterTop);
    REQUIRE (kCompFooterTop + kCompFooterHeight <= kCompBarTop);
    REQUIRE (kCompBarTop + kCompBarHeight <= kCompFaceHeight);

    // A knob's value text below the dial is one caption high.
    REQUIRE (kCompCaptionHeight + kCompDialHeight + kCompCaptionHeight <= kCompControlRowHeight);
}

TEST_CASE ("Compressor face: each face has its own title", "[console][compface]")
{
    struct Expected
    {
        CompressorFace face;
        const char* title;
    };
    const std::array<Expected, 4> faces { { { CompressorFace::opto, "OPTO" },
                                            { CompressorFace::fet, "FET" },
                                            { CompressorFace::vca, "VCA" },
                                            { CompressorFace::bus, "COMP" } } };
    for (const auto& expected : faces)
    {
        CAPTURE (expected.title);
        REQUIRE (std::string (compFaceTitle (expected.face)) == expected.title);
    }
}
