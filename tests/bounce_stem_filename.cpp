// Unit tests for BounceEngine::stemOutputFile.
//
// End-to-end stems rendering is exercised manually in Phase 4 tri-OS
// smoke (record a few tracks, bounce stems, check per-track WAVs).
// This test pins the filename derivation rules so a future refactor
// can't silently change how stems are named on disk.

#include <catch2/catch_test_macros.hpp>

#include "engine/BounceEngine.h"

#include <cmath>
#include <filesystem>
#include <string>

using duskstudio::BounceEngine;

TEST_CASE ("stemOutputFile builds <dir>/<base>_<NN>_<safe>.wav", "[bounce][stems]")
{
    const auto directory = std::filesystem::u8path (u8"stems-\u00e9");
    const auto base = directory / "mix.wav";

    SECTION ("track index is 1-based + zero-padded to two digits")
    {
        REQUIRE (BounceEngine::stemOutputFile (base, 0, "kick").filename().u8string()
                  == "mix_01_kick.wav");
        REQUIRE (BounceEngine::stemOutputFile (base, 8, "vox").filename().u8string()
                  == "mix_09_vox.wav");
        REQUIRE (BounceEngine::stemOutputFile (base, 23, "synth").filename().u8string()
                  == "mix_24_synth.wav");
    }

    SECTION ("default track name (numeric string matching index) falls back to 'track'")
    {
        // Tracks fresh out of a new session have name == String(idx+1).
        REQUIRE (BounceEngine::stemOutputFile (base, 4, "5").filename().u8string()
                  == "mix_05_track.wav");
        REQUIRE (BounceEngine::stemOutputFile (base, 0, "").filename().u8string()
                  == "mix_01_track.wav");
        REQUIRE (BounceEngine::stemOutputFile (base, 11, "   ").filename().u8string()
                  == "mix_12_track.wav");
    }

    SECTION ("illegal filename characters are scrubbed")
    {
        const auto file = BounceEngine::stemOutputFile (base, 2, "lead/\\:\"#@,;<>*^|?synth");
        REQUIRE (file.filename().u8string() == "mix_03_leadsynth.wav");
    }

    SECTION ("a long Unicode name keeps whole characters and a short suffix")
    {
        std::string name;
        std::string head;
        for (int i = 0; i < 130; ++i)
        {
            name += u8"\u00e9";
            if (i < 123) head += u8"\u00e9";
        }
        const auto file = BounceEngine::stemOutputFile (base, 0, name + ".take");
        REQUIRE (file.filename().u8string() == "mix_01_" + head + ".take.wav");
        const auto longSuffix = BounceEngine::stemOutputFile (base, 0, name + ".12345678901");
        REQUIRE (longSuffix.filename().u8string() == "mix_01_" + head + u8"\u00e9\u00e9\u00e9\u00e9\u00e9.wav");
    }

    SECTION ("a leading dot on an extensionless base is preserved")
    {
        const auto file = BounceEngine::stemOutputFile (directory / ".mix", 0, "kick");
        REQUIRE (file.filename().u8string() == ".mix_01_kick.wav");
    }

    SECTION ("stem path lives next to the base file")
    {
        const auto f = BounceEngine::stemOutputFile (base, 0, "kick");
        REQUIRE (f.parent_path() == directory);
    }

    SECTION ("an .mp3 base still yields .wav stems")
    {
        // start() forces Format::Wav for Stems mode, so the stem extension must
        // not follow an MP3 master bounce — that would write WAV data into a
        // .mp3-named file and break sample-accurate re-import alignment.
        const auto mp3Base = directory / "master.mp3";
        REQUIRE (BounceEngine::stemOutputFile (mp3Base, 0, "kick").filename().u8string()
                  == "master_01_kick.wav");
    }
}

TEST_CASE ("namedStemOutputFile builds <dir>/<base>_<tag>_<safe>.wav", "[bounce][stems]")
{
    const auto directory = std::filesystem::u8path (u8"stems-\u00e9");
    const auto base = directory / "mix.wav";

    REQUIRE (BounceEngine::namedStemOutputFile (base, "bus1", "Rhythm").filename().u8string()
              == "mix_bus1_Rhythm.wav");
    REQUIRE (BounceEngine::namedStemOutputFile (base, "aux3", "Plate  ").filename().u8string()
              == "mix_aux3_Plate.wav");

    SECTION ("empty or all-whitespace names fall back to the tag alone")
    {
        REQUIRE (BounceEngine::namedStemOutputFile (base, "aux2", "").filename().u8string()
                  == "mix_aux2.wav");
        REQUIRE (BounceEngine::namedStemOutputFile (base, "bus4", "   ").filename().u8string()
                  == "mix_bus4.wav");
    }
}

// MANUAL "Exporting the master": the three presets the mastering stage's
// Export menu offers, and what each hands the render.
TEST_CASE ("masterExportPreset maps each mastering export preset to its render settings", "[bounce][mastering]")
{
    SECTION ("1: WAV 24-bit at the session rate")
    {
        const auto p = BounceEngine::masterExportPreset (1);
        CHECK (p.format == BounceEngine::Format::Wav);
        CHECK_FALSE (p.sampleRate > 0.0);
        CHECK (p.wavBitDepth == 24);
        CHECK (std::string (p.extension) == "wav");
    }
    SECTION ("2: WAV 16-bit at 44.1 kHz, the dithered CD preset")
    {
        const auto p = BounceEngine::masterExportPreset (2);
        CHECK (p.format == BounceEngine::Format::Wav);
        CHECK (std::lround (p.sampleRate) == 44100);
        CHECK (p.wavBitDepth == 16);
        CHECK (std::string (p.extension) == "wav");
    }
    SECTION ("3: MP3 at 320 kbps and the session rate")
    {
        const auto p = BounceEngine::masterExportPreset (3);
        CHECK (p.format == BounceEngine::Format::Mp3);
        CHECK (p.mp3Kbps == 320);
        CHECK_FALSE (p.sampleRate > 0.0);
        CHECK (std::string (p.extension) == "mp3");
    }
}
