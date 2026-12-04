#include <catch2/catch_test_macros.hpp>

#include "ui/console/CompFacePalette.h"

#include <array>
#include <cstdint>
#include <string>

using namespace duskstudio;
using namespace duskstudio::console;

TEST_CASE ("Compressor face: header, meter, controls and footer stack inside the face", "[console][compface]")
{
    REQUIRE (kCompHeaderInsetY + kCompHeaderHeight <= kCompMeterSlotTop);
    REQUIRE (kCompMeterSlotTop + kCompMeterSlotHeight <= kCompControlRowTop);
    REQUIRE (kCompControlRowTop + kCompControlRowHeight <= kCompFooterTop);
    REQUIRE (kCompFooterTop + kCompFooterHeight <= kCompFaceHeight);

    // A knob's value text below the dial is one caption high.
    REQUIRE (kCompCaptionHeight + kCompDialHeight + kCompCaptionHeight <= kCompControlRowHeight);

    REQUIRE (compMeterHeightForWidth (kCompMeterWidth) == kCompMeterHeight);
    REQUIRE (kCompMeterHeight <= kCompMeterSlotHeight);
    REQUIRE (compMeterHeightForWidth (kCompMeterWidth / 2) == kCompMeterHeight / 2);
}

TEST_CASE ("Compressor face: each face has its own title and opaque colours", "[console][compface]")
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
        const auto colours = compFaceColours (expected.face);
        CAPTURE (expected.title);
        REQUIRE (std::string (colours.title) == expected.title);
        for (const std::uint32_t colour : { colours.top, colours.bottom, colours.rim, colours.ink, colours.knob,
                                            colours.glassTop, colours.glassBottom, colours.scale, colours.needle })
            REQUIRE ((colour >> 24) == 0xffu);
    }
}
