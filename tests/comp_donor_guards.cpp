#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/builtin/DafPlugin.h"
#include "session/CompMigrationTables.h"
#include "session/CompParams.h"

#include <core/MultiCompFetStage.hpp>
#include <core/MultiCompParams.hpp>
#include <core/MultiCompVcaLaw.hpp>

#include <cstddef>
#include <string>

using Catch::Matchers::WithinAbs;

// The session stores Multi-Comp 2's parameters in the plug-in's host domain
// under its own symbols, and the format 11 migration lands old values on its
// laws. Both were copied from the donor so the session layer builds without
// it; these hold each copy the donor still publishes to it.

TEST_CASE ("Comp donor guard: every stored parameter has the plug-in's host range, default and type",
           "[compressor][session][donor]")
{
    const auto plugin = duskstudio::builtin::createMultiComp2 (0);
    REQUIRE (plugin != nullptr);
    const auto& descs = plugin->params();

    for (std::size_t i = 0; i < duskstudio::kCompParamCount; ++i)
    {
        const auto& spec = duskstudio::compParamSpec ((duskstudio::CompParamId) i);
        CAPTURE (spec.symbol);
        const duskstudio::builtin::DafParamDesc* desc = nullptr;
        for (const auto& d : descs)
            if (d.symbol == spec.symbol)
                desc = &d;
        REQUIRE (desc != nullptr);
        CHECK_FALSE (desc->isOutput);
        CHECK_THAT (desc->minValue, WithinAbs (spec.hostMin, 0.0f));
        CHECK_THAT (desc->maxValue, WithinAbs (spec.hostMax, 0.0f));
        // A tapered control's default is the plug-in's plainToHost of its
        // plain default, worked at run time through std::pow; the session
        // holds it as a literal, so the two may sit a float step apart.
        CHECK_THAT (desc->defaultValue, WithinAbs (spec.hostDefault, 2.0e-6f));
        CHECK (desc->isInteger == spec.integer);
    }
}

namespace mirror = duskstudio::legacycomp::mirror;

TEST_CASE ("Comp donor guard: the migration's copied tables equal Multi-Comp 2's", "[compressor][session][donor]")
{
    SECTION ("Opto Gain taper")
    {
        CHECK_THAT (mirror::kOptoGainSilentKnobMax, WithinAbs (duskaudio::kOptoGainSilentKnobMax, 0.0f));
        CHECK_THAT (mirror::kOptoGainMuteDb, WithinAbs (duskaudio::kOptoGainMuteDb, 0.0f));
        REQUIRE (mirror::kOptoGainTaper.size() == duskaudio::kOptoGainTaper.size());
        for (std::size_t i = 0; i < mirror::kOptoGainTaper.size(); ++i)
        {
            CAPTURE (i);
            CHECK_THAT (mirror::kOptoGainTaper[i].x, WithinAbs (duskaudio::kOptoGainTaper[i].knob, 0.0f));
            CHECK_THAT (mirror::kOptoGainTaper[i].y, WithinAbs (duskaudio::kOptoGainTaper[i].gainDb, 0.0f));
        }
    }

    SECTION ("FET BLACK pots")
    {
        using Voice = duskaudio::FetBlackVoice;
        REQUIRE (mirror::kFetInputRelativeDb.size() == Voice::kInput.size());
        REQUIRE (mirror::kFetOutputRelativeDb.size() == Voice::kOutput.size());
        for (std::size_t i = 0; i < mirror::kFetInputRelativeDb.size(); ++i)
        {
            CAPTURE (i);
            CHECK_THAT (mirror::kFetInputRelativeDb[i], WithinAbs (Voice::kInput[i], 0.0f));
            CHECK_THAT (mirror::kFetOutputRelativeDb[i], WithinAbs (Voice::kOutput[i], 0.0f));
        }
        // The donor counts 8.5 dB of the unit's gain behind the gain element that
        // the migration counts ahead of it. Together the two trims agree.
        CHECK_THAT (mirror::kFetInputTrimDb + mirror::kFetOutputTrimDb,
                    WithinAbs (Voice::kInputTrimDb + Voice::kOutputTrimDb, 0.02f));
    }

    SECTION ("VCA COMPRESSION law")
    {
        REQUIRE (mirror::kVcaCompressLaw.size() == duskaudio::vcaLaw::kCompressLaw.size());
        for (std::size_t i = 0; i < mirror::kVcaCompressLaw.size(); ++i)
        {
            CAPTURE (i);
            CHECK_THAT (mirror::kVcaCompressLaw[i].x, WithinAbs (duskaudio::vcaLaw::kCompressLaw[i].position, 0.0f));
            CHECK_THAT (mirror::kVcaCompressLaw[i].y, WithinAbs (duskaudio::vcaLaw::kCompressLaw[i].ratio, 0.0f));
        }
    }
}
