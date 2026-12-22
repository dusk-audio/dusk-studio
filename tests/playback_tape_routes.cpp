#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "TestTempDirectory.h"
#include "engine/PlaybackEngine.h"
#include "engine/Transport.h"
#include "engine/audiofile/FileWriter.h"
#include "foundation/Decibels.h"
#include "session/Session.h"

#include <cmath>
#include <filesystem>
#include <memory>
#include <utility>
#include <vector>

using namespace duskstudio;
using Catch::Matchers::WithinAbs;

namespace
{
constexpr int kFrames = 8192;
constexpr int kMaxBlock = 4096;
constexpr int kTrack = 2;
constexpr float kDryLevel = 0.5f;
constexpr float kPrintLevel = 0.25f;
// What every buffer holds before a read, so a pair left alone can be told from
// one filled with silence.
constexpr float kUnread = 99.0f;
constexpr StripSettingsId kStrip = 41;
constexpr StripSettingsId kOtherStrip = 42;

using Routes = PlaybackEngine::Routes;

void requireRoutes (Routes routes, bool chain, bool tape)
{
    CHECK (routes.chain == chain);
    CHECK (routes.tape == tape);
}

void requireLevel (const std::vector<float>& samples, int from, int to, float level, double tolerance = 1e-6)
{
    REQUIRE (to <= (int) samples.size());
    for (int i = from; i < to; ++i)
    {
        INFO ("sample " << i);
        REQUIRE_THAT (samples[(size_t) i], WithinAbs (level, tolerance));
    }
}

void requireLevel (const std::vector<float>& samples, float level, double tolerance = 1e-6)
{
    requireLevel (samples, 0, (int) samples.size(), level, tolerance);
}

void requireSum (const std::vector<float>& a, const std::vector<float>& b, const std::vector<float>& whole)
{
    REQUIRE (a.size() == whole.size());
    REQUIRE (b.size() == whole.size());
    for (size_t i = 0; i < whole.size(); ++i)
    {
        INFO ("sample " << i);
        REQUIRE_THAT (a[i] + b[i], WithinAbs (whole[i], 1e-6));
    }
}

struct Block
{
    explicit Block (int frames)
        : chainL ((size_t) frames, kUnread), chainR (chainL), tapeL (chainL), tapeR (chainL) {}

    std::vector<float> chainL, chainR, tapeL, tapeR;
    Routes routes;
};

enum class Width { Mono, Stereo };

// A session with one track's strip named kStrip, and readers that fill as they
// are built.
struct Rig
{
    test::TempDirectory dir { "dusk-tape-routes-" };
    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    PlaybackEngine engine { *session };
    juce::File dryFile = write ("dry.wav", { kDryLevel });
    juce::File printFile = write ("print.wav", { kPrintLevel });

    Rig()
    {
        session->setSessionDirectory (dryFile.getParentDirectory().getParentDirectory());
        track().stripSettingsId = kStrip;
        engine.bindTransport (transport);
        engine.setSynchronousReadersForTest (true);
        engine.prepare (kMaxBlock);
    }

    ~Rig() { engine.stopPlayback(); }

    Track& track() { return session->track (kTrack); }

    // One constant level per channel.
    juce::File write (const char* name, const std::vector<float>& levels) const
    {
        const auto path = dir.path() / "audio" / name;
        std::filesystem::create_directories (path.parent_path());
        const int channelCount = (int) levels.size();
        auto writer = dusk::audio::FileWriter::create (path, { 48000.0, channelCount, 32 });
        REQUIRE (writer != nullptr);
        std::vector<std::vector<float>> samples;
        std::vector<const float*> channels;
        for (const float level : levels)
            samples.emplace_back ((size_t) kFrames, level);
        for (const auto& channel : samples)
            channels.push_back (channel.data());
        REQUIRE (writer->write (channels.data(), channelCount, kFrames));
        writer.reset();
        return juce::File (juce::String::fromUTF8 (path.u8string().c_str()));
    }

    AudioRegion dry (std::int64_t start, std::int64_t length) const
    {
        AudioRegion r;
        r.file = dryFile;
        r.timelineStart = start;
        r.lengthInSamples = length;
        r.provenance.stripSettings = kStrip;
        return r;
    }

    AudioRegion printed (std::int64_t start, std::int64_t length, StripSettingsId name = kStrip) const
    {
        AudioRegion r;
        r.file = printFile;
        r.timelineStart = start;
        r.lengthInSamples = length;
        r.provenance.printed = true;
        r.provenance.stripSettings = name;
        return r;
    }

    void start (std::vector<AudioRegion> regions,
                PlaybackEngine::Audition audition = PlaybackEngine::Audition::Ignore)
    {
        track().regions = std::move (regions);
        engine.preparePlayback (audition);
    }

    // The track's streams rebuilt and handed over with the playhead at `playhead`.
    void rebuildAt (std::int64_t playhead)
    {
        transport.setPlayhead (playhead);
        engine.refreshTrackPlayback (kTrack, PlaybackEngine::Audition::Honour);
        engine.service();
    }

    Block read (std::int64_t playhead, int frames, Width width = Width::Stereo,
                std::int64_t loopStart = -1, std::int64_t loopEnd = -1)
    {
        Block block (frames);
        const bool stereo = width == Width::Stereo;
        block.routes = engine.readForTrack (kTrack, playhead, block.chainL.data(),
                                            stereo ? block.chainR.data() : nullptr, frames, loopStart, loopEnd,
                                            block.tapeL.data(), stereo ? block.tapeR.data() : nullptr);
        return block;
    }

    Block readOnePair (std::int64_t playhead, int frames, std::int64_t loopStart = -1, std::int64_t loopEnd = -1)
    {
        Block block (frames);
        block.routes = engine.readForTrack (kTrack, playhead, block.chainL.data(), block.chainR.data(), frames,
                                            loopStart, loopEnd);
        return block;
    }
};
} // namespace

TEST_CASE ("A printed region plays on the tape return and a dry one on the same track through the chain",
           "[playback][tape-routes]")
{
    Rig rig;
    rig.start ({ rig.dry (0, 1024), rig.printed (1024, 1024) });

    const auto block = rig.read (0, 2048);

    requireRoutes (block.routes, true, true);
    for (const auto* chain : { &block.chainL, &block.chainR })
    {
        requireLevel (*chain, 0, 1024, kDryLevel);
        requireLevel (*chain, 1024, 2048, 0.0f);
    }
    for (const auto* tape : { &block.tapeL, &block.tapeR })
    {
        requireLevel (*tape, 0, 1024, 0.0f);
        requireLevel (*tape, 1024, 2048, kPrintLevel);
    }
}

TEST_CASE ("A region the strip's own settings did not print plays through the chain",
           "[playback][tape-routes]")
{
    Rig rig;
    auto region = rig.printed (0, kFrames);
    SECTION ("It was printed through other settings") { region.provenance.stripSettings = kOtherStrip; }
    SECTION ("It does not say which settings printed it") { region.provenance.stripSettings = 0; }
    SECTION ("The strip's settings have no name yet") { rig.track().stripSettingsId = 0; }
    SECTION ("Neither the region nor the strip names its settings")
    {
        region.provenance.stripSettings = 0;
        rig.track().stripSettingsId = 0;
    }
    SECTION ("It was recorded dry through the strip's settings") { region.provenance.printed = false; }
    rig.start ({ region });

    const auto block = rig.read (0, 512);

    requireRoutes (block.routes, true, false);
    requireLevel (block.chainL, kPrintLevel);
    requireLevel (block.chainR, kPrintLevel);
}

TEST_CASE ("Everything a track plays goes to the tape return while its strip is set up to print",
           "[playback][tape-routes]")
{
    Rig rig;
    rig.track().takesAroundStrip = true;
    rig.start ({ rig.dry (0, 1024), rig.printed (1024, 1024, kOtherStrip), rig.printed (2048, 1024) });

    const auto block = rig.read (0, 3072);

    requireRoutes (block.routes, false, true);
    requireLevel (block.tapeL, 0, 1024, kDryLevel);
    requireLevel (block.tapeL, 1024, 3072, kPrintLevel);
    requireLevel (block.chainL, 0.0f);
}

TEST_CASE ("The routes of a read are the ones the track's streams report without one",
           "[playback][tape-routes]")
{
    Rig rig;
    bool chain = false, tape = false;
    std::vector<AudioRegion> regions;
    SECTION ("A dry region")
    {
        regions = { rig.dry (0, kFrames) };
        chain = true;
    }
    SECTION ("A printed region")
    {
        regions = { rig.printed (0, kFrames) };
        tape = true;
    }
    SECTION ("One of each")
    {
        regions = { rig.dry (0, 1024), rig.printed (1024, 1024) };
        chain = tape = true;
    }
    SECTION ("One of each, neither under the playhead")
    {
        regions = { rig.dry (4000, 100), rig.printed (5000, 100) };
        chain = tape = true;
    }
    SECTION ("A muted printed region")
    {
        regions = { rig.printed (0, kFrames) };
        regions.front().muted = true;
        tape = true;
    }
    rig.start (std::move (regions));

    requireRoutes (rig.engine.routesRt (kTrack, true), chain, tape);
    requireRoutes (rig.read (0, 512).routes, chain, tape);
    requireRoutes (rig.engine.routesRt (kTrack, true), chain, tape);
}

TEST_CASE ("A track with nothing to play has no route and reads as silence",
           "[playback][tape-routes]")
{
    Rig rig;
    SECTION ("It has no regions") { rig.start ({}); }
    SECTION ("Its regions' files are gone")
    {
        auto dry = rig.dry (0, kFrames);
        auto printed = rig.printed (0, kFrames);
        dry.file = printed.file = rig.dryFile.getSiblingFile ("gone.wav");
        rig.start ({ dry, printed });
    }
    SECTION ("Playback has not started") { rig.track().regions = { rig.dry (0, 1024), rig.printed (1024, 1024) }; }
    SECTION ("Playback has stopped")
    {
        rig.start ({ rig.dry (0, 1024), rig.printed (1024, 1024) });
        requireRoutes (rig.read (0, 512).routes, true, true);
        rig.engine.stopPlayback();
    }

    const auto block = rig.read (0, 512);

    requireRoutes (block.routes, false, false);
    requireRoutes (rig.engine.routesRt (kTrack, true), false, false);
    requireRoutes (rig.readOnePair (0, 512).routes, false, false);
    requireLevel (block.chainL, 0.0f);
    requireLevel (block.chainR, 0.0f);
    requireLevel (block.tapeL, kUnread, 0.0);
    requireLevel (block.tapeR, kUnread, 0.0);
}

TEST_CASE ("The tape pair is written only when the read says tape", "[playback][tape-routes]")
{
    Rig rig;
    SECTION ("A track of dry regions leaves it alone")
    {
        rig.start ({ rig.dry (0, kFrames) });
        const auto block = rig.read (0, 512);
        requireRoutes (block.routes, true, false);
        requireLevel (block.tapeL, kUnread, 0.0);
        requireLevel (block.tapeR, kUnread, 0.0);
    }
    SECTION ("A printed region the block does not reach clears it")
    {
        rig.start ({ rig.dry (0, 1024), rig.printed (4096, 1024) });
        const auto block = rig.read (0, 512);
        requireRoutes (block.routes, true, true);
        requireLevel (block.tapeL, 0.0f);
        requireLevel (block.tapeR, 0.0f);
    }
}

TEST_CASE ("Without a tape pair every region sums into the chain pair", "[playback][tape-routes]")
{
    Rig rig;
    SECTION ("A dry and a printed region")
    {
        rig.start ({ rig.dry (0, 1024), rig.printed (1024, 1024) });
        const auto block = rig.readOnePair (0, 3072);
        requireRoutes (block.routes, true, false);
        for (const auto* chain : { &block.chainL, &block.chainR })
        {
            requireLevel (*chain, 0, 1024, kDryLevel);
            requireLevel (*chain, 1024, 2048, kPrintLevel);
            requireLevel (*chain, 2048, 3072, 0.0f);
        }
    }
    SECTION ("A printed region alone")
    {
        rig.start ({ rig.printed (0, kFrames) });
        const auto block = rig.readOnePair (0, 512);
        requireRoutes (block.routes, true, false);
        requireLevel (block.chainL, kPrintLevel);
        requireLevel (block.chainR, kPrintLevel);
    }
}

TEST_CASE ("A region's gain and fades follow it to either pair", "[playback][tape-routes]")
{
    static constexpr int kLength = 1024, kFade = 256;
    Rig rig;
    auto dry = rig.dry (0, kLength);
    auto printed = rig.printed (kLength, kLength);
    dry.gainDb = -6.0f;
    printed.gainDb = 6.0f;
    for (auto* region : { &dry, &printed })
        region->fadeInSamples = region->fadeOutSamples = kFade;
    rig.start ({ dry, printed });

    const auto block = rig.read (0, 2 * kLength);
    const auto whole = rig.readOnePair (0, 2 * kLength);

    const auto requireShape = [] (const std::vector<float>& samples, int start, float level)
    {
        CHECK_THAT (samples[(size_t) start], WithinAbs (0.0f, 1e-6));
        CHECK_THAT (samples[(size_t) (start + kFade / 4)], WithinAbs (level * 0.25f, 1e-5));
        CHECK_THAT (samples[(size_t) (start + kLength / 2)], WithinAbs (level, 1e-5));
        CHECK_THAT (samples[(size_t) (start + kLength - kFade / 4)], WithinAbs (level * 0.25f, 1e-5));
    };
    requireShape (block.chainL, 0, kDryLevel * dusk::audio::decibelsToGain (-6.0f, -60.0f));
    requireShape (block.tapeL, kLength, kPrintLevel * dusk::audio::decibelsToGain (6.0f, -60.0f));
    requireLevel (block.chainL, kLength, 2 * kLength, 0.0f);
    requireLevel (block.tapeL, 0, kLength, 0.0f);
    requireSum (block.chainL, block.tapeL, whole.chainL);
    requireSum (block.chainR, block.tapeR, whole.chainR);
}

TEST_CASE ("A muted region is silent on its own pair alone", "[playback][tape-routes]")
{
    Rig rig;
    rig.start ({ rig.dry (0, 256), rig.printed (256, 256) });
    auto& regions = rig.track().regions;
    float dryLevel = kDryLevel, printLevel = kPrintLevel;
    SECTION ("The dry one, muted before Play")
    {
        regions[0].muted = true;
        rig.engine.preparePlayback();
        dryLevel = 0.0f;
    }
    SECTION ("The printed one, muted before Play")
    {
        regions[1].muted = true;
        rig.engine.preparePlayback();
        printLevel = 0.0f;
    }
    SECTION ("The printed one, muted while playing")
    {
        regions[1].muted = true;
        rig.engine.refreshLiveRegionParams();
        printLevel = 0.0f;
    }

    const auto block = rig.read (0, 512);

    requireRoutes (block.routes, true, true);
    requireLevel (block.chainL, 0, 256, dryLevel);
    requireLevel (block.chainL, 256, 512, 0.0f);
    requireLevel (block.tapeL, 0, 256, 0.0f);
    requireLevel (block.tapeL, 256, 512, printLevel);
    requireSum (block.chainL, block.tapeL, rig.readOnePair (0, 512).chainL);
}

TEST_CASE ("A dry and a printed region that overlap crossfade across the two pairs",
           "[playback][tape-routes]")
{
    // The second region starts 256 samples before the first ends.
    static constexpr int kSecond = 768, kOverlap = 256, kEnd = 1792;
    Rig rig;
    bool dryFirst = true;
    SECTION ("The dry one comes first") {}
    SECTION ("The printed one comes first") { dryFirst = false; }
    if (dryFirst)
        rig.start ({ rig.dry (0, 1024), rig.printed (kSecond, 1024) });
    else
        rig.start ({ rig.printed (0, 1024), rig.dry (kSecond, 1024) });

    const auto block = rig.read (0, 2048);
    const auto whole = rig.readOnePair (0, 2048);

    const auto& first  = dryFirst ? block.chainL : block.tapeL;
    const auto& second = dryFirst ? block.tapeL : block.chainL;
    const float firstLevel  = dryFirst ? kDryLevel : kPrintLevel;
    const float secondLevel = dryFirst ? kPrintLevel : kDryLevel;
    const float equalPower = std::sqrt (0.5f);
    requireLevel (first, 0, kSecond, firstLevel);
    CHECK_THAT (first[(size_t) (kSecond + kOverlap / 2)], WithinAbs (firstLevel * equalPower, 1e-5));
    requireLevel (first, kSecond + kOverlap, 2048, 0.0f);
    requireLevel (second, 0, kSecond + 1, 0.0f);
    CHECK_THAT (second[(size_t) (kSecond + kOverlap / 2)], WithinAbs (secondLevel * equalPower, 1e-5));
    requireLevel (second, kSecond + kOverlap, kEnd, secondLevel);
    requireSum (block.chainL, block.tapeL, whole.chainL);
    requireSum (block.chainR, block.tapeR, whole.chainR);
}

TEST_CASE ("Mono and stereo regions fill mono and stereo pairs alike on both routes",
           "[playback][tape-routes]")
{
    static constexpr float kRightLevel = -0.125f;
    Rig rig;
    auto dry = rig.dry (0, 256);
    auto printed = rig.printed (256, 256);
    float dryRight = kDryLevel, printRight = kPrintLevel;
    SECTION ("Mono regions play on both sides") {}
    SECTION ("A stereo printed region keeps its sides apart")
    {
        printed.file = rig.write ("print-stereo.wav", { kPrintLevel, kRightLevel });
        printed.numChannels = 2;
        printRight = kRightLevel;
    }
    SECTION ("A stereo dry region keeps its sides apart")
    {
        dry.file = rig.write ("dry-stereo.wav", { kDryLevel, kRightLevel });
        dry.numChannels = 2;
        dryRight = kRightLevel;
    }
    rig.start ({ dry, printed });

    for (const auto width : { Width::Stereo, Width::Mono })
    {
        INFO ((width == Width::Stereo ? "stereo read" : "mono read"));
        const auto block = rig.read (0, 512, width);
        requireRoutes (block.routes, true, true);
        requireLevel (block.chainL, 0, 256, kDryLevel);
        requireLevel (block.chainL, 256, 512, 0.0f);
        requireLevel (block.tapeL, 0, 256, 0.0f);
        requireLevel (block.tapeL, 256, 512, kPrintLevel);
        if (width == Width::Mono)
        {
            requireLevel (block.chainR, kUnread, 0.0);
            requireLevel (block.tapeR, kUnread, 0.0);
            continue;
        }
        requireLevel (block.chainR, 0, 256, dryRight);
        requireLevel (block.chainR, 256, 512, 0.0f);
        requireLevel (block.tapeR, 0, 256, 0.0f);
        requireLevel (block.tapeR, 256, 512, printRight);
    }
}

TEST_CASE ("A loop seam inside the block fades both pairs", "[playback][tape-routes][loop]")
{
    static constexpr int kLoopStart = 1000, kMiddle = 2000, kLoopEnd = 3000, kSeam = 128, kFade = 64;
    static constexpr float kPi = 3.14159265358979f;
    Rig rig;
    bool tapeIntoSeam = true;
    SECTION ("The tape pair fades out into it and the chain pair in from it") {}
    SECTION ("The chain pair fades out into it and the tape pair in from it") { tapeIntoSeam = false; }
    if (tapeIntoSeam)
        rig.start ({ rig.dry (kLoopStart, kMiddle - kLoopStart), rig.printed (kMiddle, kLoopEnd - kMiddle) });
    else
        rig.start ({ rig.printed (kLoopStart, kMiddle - kLoopStart), rig.dry (kMiddle, kLoopEnd - kMiddle) });

    const auto block = rig.read (kLoopEnd - kSeam, 2 * kSeam, Width::Stereo, kLoopStart, kLoopEnd);
    const auto whole = rig.readOnePair (kLoopEnd - kSeam, 2 * kSeam, kLoopStart, kLoopEnd);

    requireRoutes (block.routes, true, true);
    const float intoLevel = tapeIntoSeam ? kPrintLevel : kDryLevel;
    const float fromLevel = tapeIntoSeam ? kDryLevel : kPrintLevel;
    const auto requireSeam = [&] (const std::vector<float>& into, const std::vector<float>& from)
    {
        requireLevel (into, 0, kSeam - kFade, intoLevel);
        requireLevel (into, kSeam, 2 * kSeam, 0.0f);
        requireLevel (from, 0, kSeam + 1, 0.0f);
        requireLevel (from, kSeam + kFade, 2 * kSeam, fromLevel);
        for (int i = 1; i < kFade; ++i)
        {
            INFO (i << " samples from the seam");
            const float gain = 0.5f - 0.5f * std::cos (kPi * (float) i / (float) kFade);
            REQUIRE_THAT (into[(size_t) (kSeam - i)], WithinAbs (intoLevel * gain, 1e-5));
            REQUIRE_THAT (from[(size_t) (kSeam + i)], WithinAbs (fromLevel * gain, 1e-5));
        }
    };
    if (tapeIntoSeam)
    {
        requireSeam (block.tapeL, block.chainL);
        requireSeam (block.tapeR, block.chainR);
    }
    else
    {
        requireSeam (block.chainL, block.tapeL);
        requireSeam (block.chainR, block.tapeR);
    }
    requireSum (block.chainL, block.tapeL, whole.chainL);
    requireSum (block.chainR, block.tapeR, whole.chainR);
}

TEST_CASE ("A region whose route changes while playing crosses between the pairs at a constant sum",
           "[playback][tape-routes][live-swap]")
{
    // The 512-sample fade ends inside the third block.
    static constexpr int kBlock = 200, kFade = 512, kBlocks = 4;
    Rig rig;
    bool toChain = true;
    SECTION ("A printed region turns dry") {}
    SECTION ("A dry region turns printed") { toChain = false; }
    rig.track().stripSettingsId = toChain ? kStrip : kOtherStrip;
    rig.start ({ rig.printed (0, kFrames) });
    requireRoutes (rig.read (0, kBlock).routes, ! toChain, toChain);

    rig.track().stripSettingsId = toChain ? kOtherStrip : kStrip;
    rig.rebuildAt (kBlock);

    std::vector<float> leaving, arriving;
    for (int b = 0; b < kBlocks; ++b)
    {
        INFO ("block " << b);
        const auto before = rig.engine.routesRt (kTrack, true);
        const auto block = rig.read ((b + 1) * kBlock, kBlock);
        const bool fading = b * kBlock < kFade;
        requireRoutes (block.routes, fading || toChain, fading || ! toChain);
        // The first read is the one that takes the rebuild up.
        if (b > 0) requireRoutes (before, block.routes.chain, block.routes.tape);
        if (! fading)
        {
            requireLevel (toChain ? block.chainL : block.tapeL, kPrintLevel);
            requireLevel (toChain ? block.tapeL : block.chainL, toChain ? kUnread : 0.0f);
            continue;
        }
        for (const auto& [chain, tape] : { std::pair { &block.chainL, &block.tapeL },
                                           std::pair { &block.chainR, &block.tapeR } })
            requireSum (*chain, *tape, std::vector<float> ((size_t) kBlock, kPrintLevel));
        const auto& from = toChain ? block.tapeL : block.chainL;
        const auto& to   = toChain ? block.chainL : block.tapeL;
        leaving.insert (leaving.end(), from.begin(), from.end());
        arriving.insert (arriving.end(), to.begin(), to.end());
    }

    REQUIRE ((int) leaving.size() == 3 * kBlock);
    CHECK_THAT (leaving.front(), WithinAbs (kPrintLevel, 1e-6));
    CHECK_THAT (arriving.front(), WithinAbs (0.0f, 1e-6));
    CHECK_THAT (leaving[kFade / 2], WithinAbs (kPrintLevel * 0.5f, 1e-5));
    CHECK_THAT (arriving[kFade / 2], WithinAbs (kPrintLevel * 0.5f, 1e-5));
    requireLevel (leaving, kFade, 3 * kBlock, 0.0f);
    requireLevel (arriving, kFade, 3 * kBlock, kPrintLevel);
}

TEST_CASE ("A route change is not heard by a read without a tape pair",
           "[playback][tape-routes][live-swap]")
{
    Rig rig;
    rig.start ({ rig.printed (0, kFrames) });
    rig.track().stripSettingsId = kOtherStrip;
    rig.rebuildAt (0);

    const auto block = rig.readOnePair (0, 1024);

    requireRoutes (block.routes, true, false);
    requireLevel (block.chainL, kPrintLevel);
    requireLevel (block.chainR, kPrintLevel);
}

TEST_CASE ("A printed region removed while playing fades out on the tape return",
           "[playback][tape-routes][live-swap]")
{
    static constexpr int kFade = 512;
    Rig rig;
    rig.start ({ rig.printed (0, kFrames) });
    rig.track().regions.clear();
    rig.rebuildAt (0);

    const auto fading = rig.read (0, 1024);
    requireRoutes (fading.routes, false, true);
    requireLevel (fading.chainL, 0.0f);
    CHECK_THAT (fading.tapeL.front(), WithinAbs (kPrintLevel, 1e-6));
    CHECK_THAT (fading.tapeL[kFade / 2], WithinAbs (kPrintLevel * 0.5f, 1e-5));
    requireLevel (fading.tapeL, kFade, 1024, 0.0f);

    requireRoutes (rig.engine.routesRt (kTrack, true), false, false);
    requireRoutes (rig.read (1024, 512).routes, false, false);
}

TEST_CASE ("A block that plays nothing of a track takes its rebuild at once",
           "[playback][tape-routes][live-swap]")
{
    static constexpr int kFrom = 1024;
    Rig rig;

    SECTION ("where the block leaves the track unheard")
    {
        rig.start ({ rig.dry (0, kFrames) });
        (void) rig.read (0, 256);
        rig.track().regions = { rig.printed (0, kFrames) };
        rig.rebuildAt (kFrom);

        requireRoutes (rig.engine.routesRt (kTrack, true), true, false);
        CHECK (rig.engine.hasPendingWork());
        requireRoutes (rig.engine.routesRt (kTrack, false), false, true);
        const auto block = rig.read (kFrom, 256);
        requireRoutes (block.routes, false, true);
        requireLevel (block.tapeL, kPrintLevel);
        requireLevel (block.chainL, 0.0f);
    }
    SECTION ("where the track had nothing to play")
    {
        rig.start ({});
        rig.track().regions = { rig.dry (0, kFrames) };
        rig.rebuildAt (kFrom);
        requireRoutes (rig.engine.routesRt (kTrack, true), true, false);
        requireLevel (rig.read (kFrom, 256).chainL, kDryLevel);
    }
    SECTION ("in the middle of the fade to the one before it")
    {
        rig.start ({ rig.dry (0, kFrames) });
        rig.track().regions = { rig.printed (0, kFrames) };
        rig.rebuildAt (kFrom);
        requireRoutes (rig.read (kFrom, 32).routes, true, true);
        rig.track().regions.clear();
        rig.rebuildAt (kFrom + 32);
        requireRoutes (rig.engine.routesRt (kTrack, false), false, false);
        requireLevel (rig.read (kFrom + 32, 256).chainL, 0.0f);
    }

    rig.engine.service();
    CHECK_FALSE (rig.engine.hasPendingWork());
}

TEST_CASE ("A track counts as feeding its strip's chain until the last stream that does has faded out",
           "[playback][tape-routes][live-swap]")
{
    static constexpr int kBlock = 256, kFade = 512;
    Rig rig;
    const auto feeds = [&rig] { return rig.engine.feedsChain (kTrack); };
    rig.start ({ rig.dry (0, kFrames) });
    CHECK_FALSE (feeds());
    (void) rig.read (0, kBlock);
    CHECK (feeds());

    SECTION ("through the fade to the tape return")
    {
        rig.track().takesAroundStrip = true;
        rig.rebuildAt (kBlock);
        for (int at = 0; at < kFade; at += kBlock)
        {
            CHECK (feeds());
            (void) rig.read (kBlock + at, kBlock);
        }
        CHECK (feeds());
        (void) rig.read (kBlock + kFade, kBlock);
        CHECK_FALSE (feeds());

        rig.track().takesAroundStrip = false;
        rig.rebuildAt (2 * kBlock + kFade);
        (void) rig.read (2 * kBlock + kFade, kBlock);
        CHECK (feeds());
    }
    SECTION ("until a block that leaves the track unheard takes the change at once")
    {
        rig.track().takesAroundStrip = true;
        rig.rebuildAt (kBlock);
        (void) rig.engine.routesRt (kTrack, false);
        CHECK_FALSE (feeds());
    }
    SECTION ("until playback stops")
    {
        rig.engine.stopPlayback();
        CHECK_FALSE (feeds());
    }
}

TEST_CASE ("A frozen track plays its frozen file through the chain route only",
           "[playback][tape-routes]")
{
    static constexpr float kFrozenLevel = 0.75f;
    Rig rig;
    // Printed through the strip's settings in every respect, so only the freeze
    // keeps it off the tape return.
    rig.track().frozenRegion = rig.printed (0, kFrames);
    rig.track().frozenRegion.file = rig.write ("frozen.wav", { kFrozenLevel });
    rig.track().frozen.store (true);
    rig.start ({ rig.printed (0, kFrames) });

    const auto block = rig.read (0, 512);

    requireRoutes (block.routes, true, false);
    requireRoutes (rig.engine.routesRt (kTrack, true), true, false);
    requireLevel (block.chainL, kFrozenLevel);
    requireLevel (block.chainR, kFrozenLevel);
    requireLevel (block.tapeL, kUnread, 0.0);
    requireLevel (block.tapeR, kUnread, 0.0);
}

TEST_CASE ("An auditioned take plays on its own route, not on the one of the regions it stands in for",
           "[playback][tape-routes][take]")
{
    static constexpr TakeId kTake = 7;
    Rig rig;
    AudioTake take;
    take.id = kTake;
    take.lengthInSamples = kFrames;
    take.provenance.stripSettings = kStrip;
    bool takePrinted = true;
    SECTION ("A printed take over a dry region") {}
    SECTION ("A dry take over a printed region") { takePrinted = false; }
    take.file = takePrinted ? rig.printFile : rig.dryFile;
    take.provenance.printed = takePrinted;
    rig.track().takes = { take };
    rig.session->takeAudition = { kTrack, kTake };
    rig.start ({ takePrinted ? rig.dry (0, kFrames) : rig.printed (0, kFrames) },
               PlaybackEngine::Audition::Honour);

    const auto block = rig.read (0, 512);

    requireRoutes (block.routes, ! takePrinted, takePrinted);
    requireLevel (block.chainL, takePrinted ? 0.0f : kDryLevel);
    requireLevel (block.tapeL, takePrinted ? kPrintLevel : kUnread);
}

TEST_CASE ("Reading the same block twice gives the same routes and audio", "[playback][tape-routes]")
{
    Rig rig;
    auto dry = rig.dry (0, 1024);
    dry.fadeInSamples = 300;
    rig.start ({ dry, rig.printed (768, 1024) });

    const auto first = rig.read (100, 1500);
    const auto second = rig.read (100, 1500);

    requireRoutes (second.routes, first.routes.chain, first.routes.tape);
    for (const auto channel : { &Block::chainL, &Block::chainR, &Block::tapeL, &Block::tapeR })
        for (size_t i = 0; i < (first.*channel).size(); ++i)
        {
            INFO ("sample " << i);
            REQUIRE_THAT ((second.*channel)[i], WithinAbs ((first.*channel)[i], 0.0));
        }
}
