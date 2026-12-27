#include <catch2/catch_test_macros.hpp>

#include "engine/multisample/Sf2ToSfz.h"
#include "foundation/Text.h"
#include "TestTempDirectory.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#if defined (__linux__)
 #include <dlfcn.h>
#endif

namespace
{
juce::File freshTempDir()
{
    auto d = juce::File::getSpecialLocation(juce::File::tempDirectory)
                 .getChildFile("DuskStudioTest")
                 .getChildFile("sf2_" + juce::String::toHexString(
                     juce::Random::getSystemRandom().nextInt64()));
    d.createDirectory();
    return d;
}

// Little-endian SF2 assembly, same shape as the builder in
// sf2_reader_parse.cpp, parameterised on the tuning / loop generators the
// converter has to translate. Kept local so the two test TUs stay independent.
struct Sf2Buf
{
    std::vector<std::uint8_t> b;
    void u8   (std::uint8_t v)  { b.push_back(v); }
    void u16  (std::uint16_t v) { u8((std::uint8_t) (v & 0xFF)); u8((std::uint8_t) (v >> 8)); }
    void s16  (int v)           { u16((std::uint16_t) (std::int16_t) v); }
    void u32  (std::uint32_t v) { for (int i = 0; i < 4; ++i) u8((std::uint8_t) (v >> (8 * i))); }
    void id   (const char* s)   { for (int i = 0; i < 4; ++i) u8((std::uint8_t) s[i]); }
    void name (const char* s)
    {
        char n[20] {};
        std::memcpy (n, s, std::min (sizeof (n), std::strlen (s)));
        for (int i = 0; i < 20; ++i) u8((std::uint8_t) n[i]);
    }
    void raw  (const std::vector<std::uint8_t>& x) { b.insert(b.end(), x.begin(), x.end()); }
};

void sf2Chunk (Sf2Buf& out, const char* cid, const std::vector<std::uint8_t>& body)
{
    out.id(cid);
    out.u32((std::uint32_t) body.size());
    out.raw(body);
    if (body.size() & 1) out.u8(0);
}

struct TuningOpts
{
    int coarseTune      { 0 };   // igen 51, semitones
    int fineTune        { 0 };   // igen 52, cents
    int sampleModes     { 0 };   // igen 54
    int pitchCorrection { 0 };   // shdr, cents
    std::vector<std::pair<int, int>> instrumentGens {};
    std::vector<std::pair<int, int>> presetGens     {};
};

constexpr std::uint32_t kPastTheData = 0x7fffffffU;

std::vector<std::uint8_t> tunedSf2 (const TuningOpts& o, int numSamples = 1, std::uint32_t firstSampleEnd = 100)
{
    Sf2Buf phdr;
    phdr.name("pre0"); phdr.u16(0); phdr.u16(0); phdr.u16(0); phdr.u32(0); phdr.u32(0); phdr.u32(0);
    phdr.name("EOP");  phdr.u16(0); phdr.u16(0); phdr.u16(1); phdr.u32(0); phdr.u32(0); phdr.u32(0);

    Sf2Buf pbag; pbag.u16(0); pbag.u16(0);
    pbag.u16(static_cast<std::uint16_t> (o.presetGens.size() + 1)); pbag.u16(0);
    Sf2Buf pgen;
    for (const auto& [gen, amount] : o.presetGens) { pgen.u16(static_cast<std::uint16_t> (gen)); pgen.s16(amount); }
    pgen.u16(41); pgen.u16(0);   // 41 = instrument

    Sf2Buf inst;
    inst.name("inst0"); inst.u16(0);
    inst.name("EOI");   inst.u16(static_cast<std::uint16_t> (numSamples));

    Sf2Buf ibag;
    Sf2Buf igen;
    Sf2Buf shdr;
    const auto gensPerZone = static_cast<int> (o.instrumentGens.size()) + 5;
    for (int sample = 0; sample < numSamples; ++sample)
    {
        ibag.u16(static_cast<std::uint16_t> (sample * gensPerZone)); ibag.u16(0);
        igen.u16(43); igen.u16(0x7F00);
        for (const auto& [gen, amount] : o.instrumentGens) { igen.u16(static_cast<std::uint16_t> (gen)); igen.s16(amount); }
        igen.u16(51); igen.s16(o.coarseTune);
        igen.u16(52); igen.s16(o.fineTune);
        igen.u16(54); igen.s16(o.sampleModes);
        igen.u16(53); igen.u16(static_cast<std::uint16_t> (sample));
        shdr.name(("samp" + std::to_string (sample)).c_str());
        shdr.u32(static_cast<std::uint32_t> (sample * 100));
        shdr.u32(sample == 0 ? firstSampleEnd : static_cast<std::uint32_t> ((sample + 1) * 100));
        shdr.u32(static_cast<std::uint32_t> (sample * 100 + 10));
        shdr.u32(static_cast<std::uint32_t> (sample * 100 + 90));
        shdr.u32(44100); shdr.u8(60); shdr.u8((std::uint8_t) (std::int8_t) o.pitchCorrection);
        shdr.u16(0); shdr.u16(1);
    }
    ibag.u16(static_cast<std::uint16_t> (numSamples * gensPerZone)); ibag.u16(0);
    shdr.name("EOS");  shdr.u32(0); shdr.u32(0); shdr.u32(0); shdr.u32(0);
    shdr.u32(0);     shdr.u8(0);  shdr.u8(0); shdr.u16(0); shdr.u16(0);

    Sf2Buf pdta; pdta.id("pdta");
    sf2Chunk(pdta, "phdr", phdr.b); sf2Chunk(pdta, "pbag", pbag.b); sf2Chunk(pdta, "pgen", pgen.b);
    sf2Chunk(pdta, "inst", inst.b); sf2Chunk(pdta, "ibag", ibag.b); sf2Chunk(pdta, "igen", igen.b);
    sf2Chunk(pdta, "shdr", shdr.b);

    Sf2Buf sdta; sdta.id("sdta");
    sf2Chunk(sdta, "smpl", std::vector<std::uint8_t> (static_cast<std::size_t> (numSamples) * 200, 0));

    Sf2Buf content; content.id("sfbk");
    sf2Chunk(content, "LIST", sdta.b);
    sf2Chunk(content, "LIST", pdta.b);

    Sf2Buf file; file.id("RIFF"); file.u32((std::uint32_t) content.b.size()); file.raw(content.b);
    return file.b;
}

// Convert a synthesised SF2 and hand back just the SFZ text, cleaning up the
// temp file + extracted WAVs.
std::string convertTuned (const TuningOpts& o)
{
    const auto bytes = tunedSf2(o);
    auto sf2 = juce::File::createTempFile(".sf2");
    {
        std::ofstream os (std::filesystem::u8path(sf2.getFullPathName().toStdString()),
                          std::ios::binary);
        os.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize) bytes.size());
    }

    auto dir  = freshTempDir();
    auto conv = duskstudio::convertSf2Preset(sf2, 0, dir);
    sf2.deleteFile();
    dir.deleteRecursively();

    REQUIRE(conv.ok);
    REQUIRE(dusk::text::contains(conv.sfzText, "<region>"));
    return conv.sfzText;
}
}

TEST_CASE("Sf2ToSfz: creates the sample directory and reports when it cannot", "[sf2conv]")
{
    const auto bytes = tunedSf2({});
    auto sf2 = juce::File::createTempFile(".sf2");
    {
        std::ofstream os (std::filesystem::u8path(sf2.getFullPathName().toStdString()),
                          std::ios::binary);
        os.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize) bytes.size());
    }

    SECTION("a missing parent is created along with the directory")
    {
        auto parent = freshTempDir();
        parent.deleteRecursively();
        auto dir = parent.getChildFile("nested").getChildFile("out");
        auto conv = duskstudio::convertSf2Preset(sf2, 0, dir);
        REQUIRE(conv.ok);
        REQUIRE(dir.isDirectory());
        parent.deleteRecursively();
    }

    SECTION("a directory that cannot exist fails with a message, not later")
    {
        auto file = freshTempDir().getChildFile("blocker");
        REQUIRE(file.replaceWithText("x"));
        auto conv = duskstudio::convertSf2Preset(sf2, 0, file.getChildFile("out"));
        REQUIRE_FALSE(conv.ok);
        REQUIRE(dusk::text::contains(conv.error, "sample directory"));
        file.getParentDirectory().deleteRecursively();
    }

    sf2.deleteFile();
}

TEST_CASE("Sf2ToSfz: missing file fails cleanly", "[sf2conv]")
{
    auto dir = freshTempDir();
    auto conv = duskstudio::convertSf2Preset(juce::File("/no/such.sf2"), 0, dir);
    REQUIRE_FALSE(conv.ok);
    REQUIRE_FALSE(conv.error.empty());
    dir.deleteRecursively();
}

// SFZ tune is +/-100 cents, but sample pitchCorrection + instrument fine tune +
// preset fine tune sum to as much as +/-325, so the whole semitones have to
// reach the region through transpose or the excess is silently lost.
TEST_CASE("Sf2ToSfz: folds whole semitones out of the combined fine tune", "[sf2conv]")
{
    SECTION("positive correction past a semitone")
    {
        // 1 semitone coarse + (190 + 60) cents = transpose 3, tune 50.
        const auto sfz = convertTuned({ /*coarse*/ 1, /*fine*/ 190, /*modes*/ 0,
                                        /*pitchCorrection*/ 60 });
        REQUIRE(dusk::text::contains(sfz, "transpose=3 tune=50"));
    }

    SECTION("negative correction past a semitone")
    {
        const auto sfz = convertTuned({ 0, -190, 0, -60 });
        REQUIRE(dusk::text::contains(sfz, "transpose=-2 tune=-50"));
    }

    SECTION("sub-semitone correction stays in tune alone")
    {
        const auto sfz = convertTuned({ 0, 30, 0, 12 });
        REQUIRE(dusk::text::contains(sfz, "tune=42"));
        REQUIRE_FALSE(dusk::text::contains(sfz, "transpose="));
    }

    SECTION("exact semitones leave no tune opcode")
    {
        const auto sfz = convertTuned({ 0, 200, 0, 0 });
        REQUIRE(dusk::text::contains(sfz, "transpose=2"));
        REQUIRE_FALSE(dusk::text::contains(sfz, "tune="));
    }
}

// sampleModes 3 is "loop until release, then play the tail"; loop_continuous
// would leave those release tails looping forever.
TEST_CASE("Sf2ToSfz: maps the SF2 loop modes onto their SFZ equivalents", "[sf2conv]")
{
    SECTION("sampleModes 1 loops forever")
    {
        const auto sfz = convertTuned({ 0, 0, 1, 0 });
        REQUIRE(dusk::text::contains(sfz, "loop_mode=loop_continuous"));
        REQUIRE(dusk::text::contains(sfz, "loop_start=10"));
        REQUIRE(dusk::text::contains(sfz, "loop_end=89"));
    }

    SECTION("sampleModes 3 loops until release")
    {
        const auto sfz = convertTuned({ 0, 0, 3, 0 });
        REQUIRE(dusk::text::contains(sfz, "loop_mode=loop_sustain"));
        REQUIRE_FALSE(dusk::text::contains(sfz, "loop_continuous"));
    }

    SECTION("sampleModes 0 does not loop")
    {
        const auto sfz = convertTuned({ 0, 0, 0, 0 });
        REQUIRE_FALSE(dusk::text::contains(sfz, "loop_mode="));
    }
}

// The engine starts a filter that has no cutoff at 0 Hz, which leaves next to
// nothing of the note.
TEST_CASE("Sf2ToSfz: never writes a resonance without its cutoff", "[sf2conv]")
{
    static constexpr int kFilterFc = 8;   // absolute cents
    static constexpr int kFilterQ  = 9;   // centibels
    TuningOpts opts;

    SECTION("a preset gives a filter that is wide open a resonance")
    {
        opts.instrumentGens = { { kFilterFc, 13508 } };
        opts.presetGens     = { { kFilterQ, 60 } };
        REQUIRE(dusk::text::contains(convertTuned(opts), " cutoff=20000.0 fil_type=lpf_2p resonance=6.00"));
    }

    SECTION("an instrument gives a resonance and leaves the cutoff at its default")
    {
        opts.instrumentGens = { { kFilterQ, 60 } };
        REQUIRE(dusk::text::contains(convertTuned(opts), " cutoff=19912.6 fil_type=lpf_2p resonance=6.00"));
    }

    SECTION("a filter that is wide open and has no resonance is left out")
    {
        opts.instrumentGens = { { kFilterFc, 13508 }, { kFilterQ, 0 } };
        const auto sfz = convertTuned(opts);
        REQUIRE_FALSE(dusk::text::contains(sfz, "cutoff="));
        REQUIRE_FALSE(dusk::text::contains(sfz, "fil_type="));
        REQUIRE_FALSE(dusk::text::contains(sfz, "resonance="));
    }

    SECTION("a filter without a resonance keeps its cutoff alone")
    {
        opts.instrumentGens = { { kFilterFc, 9600 } };
        opts.presetGens     = { { kFilterFc, 1200 } };
        const auto sfz = convertTuned(opts);
        REQUIRE(dusk::text::contains(sfz, " cutoff=4186.1 fil_type=lpf_2p"));
        REQUIRE_FALSE(dusk::text::contains(sfz, "resonance="));
    }
}

TEST_CASE ("Sf2ToSfz separates malformed sample bounds from extraction finalization errors", "[sf2conv][finalization]")
{
    duskstudio::test::TempDirectory temp ("dusk-sf2-finalization");
    const auto input = temp.path() / "fixture.sf2";
    const auto putInput = [&] (std::uint32_t firstSampleEnd)
    {
        const auto bytes = tunedSf2 ({}, 2, firstSampleEnd);
        std::ofstream stream (input, std::ios::binary | std::ios::trunc);
        stream.write (reinterpret_cast<const char*> (bytes.data()), static_cast<std::streamsize> (bytes.size()));
        REQUIRE (stream.good());
    };
    const auto file = [&] (const std::filesystem::path& path)
    { return juce::File (path.u8string().c_str()); };
    putInput (100);
    const auto normal = duskstudio::convertSf2Preset (file (input), 0, file (temp.path() / "normal"));
    REQUIRE (normal.ok);
    CHECK (normal.sfzText.find ("sample=s0_samp0.wav") != std::string::npos);
    CHECK (normal.sfzText.find ("sample=s1_samp1.wav") != std::string::npos);

    // Its region stays and names a sample that is not there, for the engine to report.
    putInput (kPastTheData);
    const auto malformed = duskstudio::convertSf2Preset (file (input), 0, file (temp.path() / "malformed"));
    REQUIRE (malformed.ok);
    CHECK (malformed.sfzText.find ("sample=samp0 ") != std::string::npos);
    CHECK (malformed.sfzText.find ("sample=s1_samp1.wav") != std::string::npos);
    CHECK_FALSE (std::filesystem::exists (temp.path() / "malformed" / "samp0"));

    putInput (0);
    const auto empty = duskstudio::convertSf2Preset (file (input), 0, file (temp.path() / "empty"));
    REQUIRE (empty.ok);
    CHECK (empty.sfzText.find ("samp0") == std::string::npos);
    CHECK (empty.sfzText.find ("sample=s1_samp1.wav") != std::string::npos);
    putInput (100);

   #if defined (__linux__)
    const auto arm = reinterpret_cast<void (*) (int, const char*)> (dlsym (RTLD_DEFAULT, "dusk_audiofile_arm"));
    const auto hits = reinterpret_cast<int (*)()> (dlsym (RTLD_DEFAULT, "dusk_audiofile_hits"));
    const auto disarm = reinterpret_cast<void (*)()> (dlsym (RTLD_DEFAULT, "dusk_audiofile_disarm"));
    if (arm == nullptr || hits == nullptr || disarm == nullptr)
    {
        WARN ("native finalization fault variations require the private preload fixture");
        return;
    }
    struct FaultScope
    {
        void (*disarm)();
        ~FaultScope() { disarm(); }
    } fault { disarm };
    for (const int index : { 0, 1 })
    {
        const auto directory = temp.path() / ("failed-" + std::to_string (index));
        const auto name = "s" + std::to_string (index) + "_samp" + std::to_string (index) + ".wav";
        const auto output = directory / name;
        arm (3, output.c_str());
        const auto converted = duskstudio::convertSf2Preset (file (input), 0, file (directory));
        const int injected = hits();
        disarm();
        CHECK (injected == 1);
        CHECK_FALSE (converted.ok);
        CHECK (converted.sfzText.empty());
        CHECK (converted.error.find ("samp" + std::to_string (index)) != std::string::npos);
        CHECK_FALSE (std::filesystem::exists (output));
    }
   #endif
}

TEST_CASE("Sf2ToSfz: converts a preset to SFZ regions and the WAVs they name", "[sf2conv]")
{
    const auto bytes = tunedSf2({}, 2);
    duskstudio::test::TempDirectory temp ("dusk-sf2-convert");
    const auto bankPath = temp.path() / "bank.sf2";
    {
        std::ofstream os (bankPath, std::ios::binary);
        os.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize) bytes.size());
    }
    const juce::File bank { juce::String::fromUTF8(bankPath.u8string().c_str()) };
    const juce::File dir { juce::String::fromUTF8((temp.path() / "samples").u8string().c_str()) };

    const auto conv = duskstudio::convertSf2Preset(bank, 0, dir);
    REQUIRE(conv.ok);
    REQUIRE(conv.error.empty());
    REQUIRE(conv.presetName == "pre0");

    // One region per sample zone, each with its key range, root key and a
    // sample= name that is a WAV in the sample directory.
    std::vector<std::string> named;
    for (std::size_t at = conv.sfzText.find("<region>"); at != std::string::npos;
         at = conv.sfzText.find("<region>", at + 1))
    {
        const auto end = std::min(conv.sfzText.find("<region>", at + 1), conv.sfzText.size());
        const auto region = conv.sfzText.substr(at, end - at);
        CHECK(dusk::text::contains(region, "lokey=0 hikey=127"));
        CHECK(dusk::text::contains(region, "pitch_keycenter=60"));
        const auto sample = region.find("sample=");
        REQUIRE(sample != std::string::npos);
        const auto rest = region.substr(sample + 7);
        named.push_back(dusk::text::trim(rest.substr(0, rest.find_first_of(" \n"))));
    }
    REQUIRE(named.size() == 2);
    CHECK(named[0] != named[1]);
    for (const auto& name : named)
        CHECK(dir.getChildFile(name).existsAsFile());
    CHECK(dir.findChildFiles(juce::File::findFiles, false, "*.wav").size() == 2);
}
