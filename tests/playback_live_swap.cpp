#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "TestTempDirectory.h"
#include "engine/PlaybackEngine.h"
#include "engine/Transport.h"
#include "engine/audiofile/FileWriter.h"
#include "foundation/Decibels.h"
#include "session/Session.h"

#include <filesystem>
#include <memory>
#include <vector>

using namespace duskstudio;
using Catch::Matchers::WithinAbs;

#if defined(__has_feature)
 #if __has_feature(address_sanitizer)
  #define DUSK_TEST_LSAN 1
 #endif
#endif
#if defined(__SANITIZE_ADDRESS__)
 #define DUSK_TEST_LSAN 1
#endif
#ifdef DUSK_TEST_LSAN
 #include <sanitizer/lsan_interface.h>
#endif

namespace
{
constexpr int kFrames = 8192;
constexpr int kBlock = 256;
constexpr int kTrack = 2;
constexpr float kLevelA = 0.5f;
constexpr float kLevelB = -0.25f;
constexpr float kLevelC = 0.25f;

juce::File writeConstantMono (const std::filesystem::path& dir, const char* name, float level,
                              int frames = kFrames)
{
    const auto path = dir / "audio" / name;
    std::filesystem::create_directories (path.parent_path());
    auto writer = dusk::audio::FileWriter::create (path, { 48000.0, 1, 32 });
    REQUIRE (writer != nullptr);
    const std::vector<float> samples ((std::size_t) frames, level);
    const float* channels[] { samples.data() };
    REQUIRE (writer->write (channels, 1, frames));
    writer.reset();
    return juce::File (juce::String::fromUTF8 (path.u8string().c_str()));
}

AudioRegion wholeRegion (const juce::File& file, int frames = kFrames)
{
    AudioRegion r;
    r.file = file;
    r.lengthInSamples = frames;
    return r;
}

// A session whose track plays file A, rolling, with readers that fill as they are
// built so a rebuild is ready the moment it is made.
struct Rig
{
    test::TempDirectory dir { "dusk-live-swap-" };
    int frames;
    juce::File a = writeConstantMono (dir.path(), "a.wav", kLevelA, frames);
    juce::File b = writeConstantMono (dir.path(), "b.wav", kLevelB, frames);
    juce::File c = writeConstantMono (dir.path(), "c.wav", kLevelC, frames);
    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    PlaybackEngine engine { *session };
    std::int64_t playhead = 0;

    Rig (int frameCount = kFrames, std::int64_t start = 0, bool looping = false)
        : frames (frameCount), playhead (start)
    {
        session->setSessionDirectory (a.getParentDirectory().getParentDirectory());
        session->track (kTrack).regions = { wholeRegion (a, frames) };
        transport.setPlayhead (start);
        transport.setLoopRange (1000, frames - 1000);
        transport.setLoopEnabled (looping);
        engine.bindTransport (transport);
        engine.setSynchronousReadersForTest (true);
        engine.prepare (kBlock);
        engine.preparePlayback();
    }

    ~Rig() { engine.stopPlayback(); }

    // The next `blocks` blocks from the playhead, as the audio thread reads them.
    std::vector<float> play (int blocks)
    {
        std::vector<float> out ((std::size_t) (blocks * kBlock));
        for (int i = 0; i < blocks; ++i)
        {
            transport.setPlayhead (playhead);
            engine.readForTrack (kTrack, playhead, out.data() + i * kBlock, nullptr, kBlock);
            playhead += kBlock;
        }
        return out;
    }

    // One action of an edit: the track now plays `file`, rebuilt but not handed over.
    void rebuildOnly (const juce::File& file)
    {
        transport.setPlayhead (playhead);
        session->track (kTrack).regions = { wholeRegion (file, frames) };
        engine.refreshTrackPlayback (kTrack, PlaybackEngine::Audition::Honour);
    }

    // A whole edit: rebuilt, then serviced as the message loop does once the edit is done.
    void rebuildWith (const juce::File& file)
    {
        rebuildOnly (file);
        engine.service();
    }
};

// The first sample of the fade is the old audio, the last the new, and between
// them each sample lies between the two, moving one way only.
void requireFade (const std::vector<float>& out, std::size_t at, float from, float to)
{
    constexpr std::size_t fade = 512;
    REQUIRE (out.size() >= at + fade + 1);
    CHECK_THAT (out[at], WithinAbs (from, 1e-4));
    CHECK_THAT (out[at + fade / 2], WithinAbs ((from + to) * 0.5f, 1e-3));
    CHECK_THAT (out[at + fade], WithinAbs (to, 1e-4));
    for (std::size_t i = at + 1; i <= at + fade; ++i)
    {
        INFO ("sample " << i);
        REQUIRE ((to < from ? out[i] <= out[i - 1] + 1e-6f : out[i] >= out[i - 1] - 1e-6f));
    }
}
} // namespace

TEST_CASE ("A track rebuilt while playing crossfades from its old audio to its new",
           "[playback][live-swap]")
{
    enum class Probe { Ordinary, Pin, Large, StalePosition, StaleSerial };
    Probe probe = Probe::Ordinary;
    bool loopRefresh = false, jointCoverage = false;
    SECTION ("A ready rebuild waits until the locate block releases its stream pin") { probe = Probe::Pin; }
    SECTION ("A large callback adopts a complete rebuilt window") { probe = Probe::Large; }
    SECTION ("A stale rebuild preserves old audio after a position change") { probe = Probe::StalePosition; }
    SECTION ("A stale rebuild preserves old audio after only a locate serial change") { probe = Probe::StaleSerial; }
    SECTION ("A region switches files") {}
    SECTION ("A loop-cache refresh reloads a changed source") { loopRefresh = true; }
    SECTION ("The old cache and reader jointly cover a fade") { jointCoverage = true; }
    if (probe == Probe::Pin)
    {
        Rig rig (128000, 1000);
        rig.engine.prepare (1024);
        rig.engine.preparePlayback();
        rig.rebuildWith (rig.b);
        REQUIRE (rig.engine.locateReadyRt (1000, kBlock, -1, -1));
        rig.engine.finishLocateBlockRt (1000, true);
        std::vector<float> out (1024);
        rig.engine.readForTrack (kTrack, 1000, out.data(), nullptr, kBlock);
        for (int n = 0; n < kBlock; ++n)
            REQUIRE_THAT (out[(size_t) n], WithinAbs (kLevelA, 1e-4));
        rig.engine.finishLocateBlockRt (1000, false);
        rig.engine.readForTrack (kTrack, 1000, out.data(), nullptr, (int) out.size());
        requireFade (out, 0, kLevelA, kLevelB);
        CHECK_THAT (out.back(), WithinAbs (kLevelB, 1e-4));
        return;
    }
    if (probe == Probe::Large)
    {
        Rig rig (128000, 1000);
        rig.engine.prepare (16384);
        rig.engine.preparePlayback();
        rig.rebuildWith (rig.b);
        std::vector<float> out (16384);
        rig.engine.readForTrack (kTrack, 1000, out.data(), nullptr, (int) out.size());
        requireFade (out, 0, kLevelA, kLevelB);
        CHECK_THAT (out.back(), WithinAbs (kLevelB, 1e-4));
        return;
    }
    if (probe == Probe::StalePosition || probe == Probe::StaleSerial)
    {
        const std::int64_t target = probe == Probe::StaleSerial ? 1000 : 20000;
        Rig rig (240000, 1000);
        rig.rebuildWith (rig.b);
        rig.transport.commitLocate (target);
        rig.engine.primeAt (target);
        std::vector<float> out (kBlock);
        REQUIRE (rig.engine.locateReadyRt (target, kBlock, -1, -1));
        rig.engine.finishLocateBlockRt (target, true);
        rig.engine.readForTrack (kTrack, target, out.data(), nullptr, kBlock);
        CHECK_THAT (out.back(), WithinAbs (kLevelA, 1e-4));
        rig.engine.finishLocateBlockRt (target, false);
        rig.engine.readForTrack (kTrack, target, out.data(), nullptr, kBlock);
        CHECK_THAT (out.front(), WithinAbs (kLevelA, 1e-4));
        CHECK_THAT (out.back(), WithinAbs (kLevelA, 1e-4));
        const auto rebuilds = rig.engine.rebuildCount();
        rig.engine.service();
        REQUIRE (rig.engine.rebuildCount() == rebuilds + 1);
        rig.engine.readForTrack (kTrack, target, out.data(), nullptr, kBlock);
        CHECK_THAT (out.front(), WithinAbs (kLevelA, 1e-4));
        rig.engine.readForTrack (kTrack, target + kBlock, out.data(), nullptr, kBlock);
        rig.engine.readForTrack (kTrack, target + 2 * kBlock, out.data(), nullptr, kBlock);
        CHECK_THAT (out.front(), WithinAbs (kLevelB, 1e-4));
        CHECK_THAT (out.back(), WithinAbs (kLevelB, 1e-4));
        return;
    }
    Rig rig (jointCoverage ? 128000 : kFrames, jointCoverage ? 33700 : 0, jointCoverage);
    const auto before = rig.play (1);
    CHECK_THAT (before.front(), WithinAbs (kLevelA, 1e-4));
    const int streams = PlaybackEngine::liveStreamCountForTest();

    if (jointCoverage) rig.playhead = 33640;
    if (loopRefresh)
    {
        writeConstantMono (rig.dir.path(), "a.wav", kLevelB);
        rig.transport.setLoopRange (1000, 6000);
        rig.transport.setLoopEnabled (true);
        rig.transport.setPlayhead (rig.playhead);
        rig.engine.beginAudioBlock (rig.playhead, 1000, 6000);
        rig.engine.service();
    }
    else
        rig.rebuildWith (rig.b);
    const auto out = rig.play (4);
    requireFade (out, 0, kLevelA, kLevelB);
    CHECK_THAT (out.back(), WithinAbs (kLevelB, 1e-4));

    // The old streams went back to the message thread, which frees them.
    rig.engine.service();
    CHECK (PlaybackEngine::liveStreamCountForTest() == streams);
}

TEST_CASE ("A rebuild that lands during a fade waits for the fade to finish",
           "[playback][live-swap]")
{
    Rig rig;
    rig.play (1);
    rig.rebuildWith (rig.b);
    auto out = rig.play (1);
    rig.rebuildWith (rig.c);
    const auto more = rig.play (5);
    out.insert (out.end(), more.begin(), more.end());

    requireFade (out, 0, kLevelA, kLevelB);
    requireFade (out, 512, kLevelB, kLevelC);
    CHECK_THAT (out.back(), WithinAbs (kLevelC, 1e-4));
}

TEST_CASE ("A rebuild the audio thread has not taken yet gives way to a newer one",
           "[playback][live-swap]")
{
    Rig rig;
    rig.play (1);
    const int streams = PlaybackEngine::liveStreamCountForTest();
    rig.rebuildWith (rig.b);
    rig.rebuildWith (rig.c);
    CHECK (PlaybackEngine::liveStreamCountForTest() == streams + 1);

    const auto out = rig.play (4);
    requireFade (out, 0, kLevelA, kLevelC);
}

TEST_CASE ("The audio thread never takes a rebuild made part-way through an edit",
           "[playback][live-swap]")
{
    Rig rig;
    rig.play (1);
    const auto swaps = rig.engine.swapCount();

    // Two actions of one edit, with the audio thread running blocks between them
    // as it can while the message thread is still inside the edit.
    rig.rebuildOnly (rig.b);
    const auto between = rig.play (2);
    rig.rebuildOnly (rig.c);
    rig.engine.service();
    const auto out = rig.play (4);

    for (std::size_t i = 0; i < between.size(); ++i)
    {
        INFO ("sample " << i);
        REQUIRE_THAT (between[i], WithinAbs (kLevelA, 1e-4));
    }
    requireFade (out, 0, kLevelA, kLevelC);
    CHECK (rig.engine.swapCount() == swaps + 1);
}

TEST_CASE ("A gain change on a track whose rebuild is waiting is heard at once and through the handover",
           "[playback][live-swap]")
{
    Rig rig;
    rig.play (1);
    rig.transport.setPlayhead (rig.playhead);
    const float gain = dusk::audio::decibelsToGain (-6.0f, -60.0f);
    SECTION ("The edit was made before the rebuild was built")
    {
        rig.session->track (kTrack).regions.front().gainDb = -6.0f;
        rig.engine.refreshTrackPlayback (kTrack, PlaybackEngine::Audition::Honour);
    }
    SECTION ("The edit was made while the rebuild waited")
    {
        rig.engine.refreshTrackPlayback (kTrack, PlaybackEngine::Audition::Honour);
        rig.session->track (kTrack).regions.front().gainDb = -6.0f;
    }
    SECTION ("The edit was made after the rebuild was published, before the audio thread took it")
    {
        rig.engine.refreshTrackPlayback (kTrack, PlaybackEngine::Audition::Honour);
        rig.engine.service();
        rig.session->track (kTrack).regions.front().gainDb = -6.0f;
    }
    rig.engine.refreshLiveRegionParams();
    const auto waiting = rig.play (1);
    CHECK_THAT (waiting.front(), WithinAbs (kLevelA * gain, 1e-4));
    CHECK_THAT (waiting.back(), WithinAbs (kLevelA * gain, 1e-4));

    rig.engine.service();
    const auto out = rig.play (4);
    for (std::size_t i = 0; i < out.size(); ++i)
    {
        INFO ("sample " << i);
        REQUIRE_THAT (out[i], WithinAbs (kLevelA * gain, 1e-4));
    }
}

TEST_CASE ("A rebuild whose file stops reading hands over without waiting for it",
           "[playback][live-swap]")
{
    constexpr int kLong = 128000;
    test::TempDirectory dir { "dusk-live-swap-failing-" };
    const auto a = writeConstantMono (dir.path(), "a.wav", kLevelA, kLong);
    const auto b = writeConstantMono (dir.path(), "b.wav", kLevelB, kLong);
    const auto c = writeConstantMono (dir.path(), "c.wav", kLevelC, kLong);
    auto session = std::make_unique<Session>();
    session->setSessionDirectory (a.getParentDirectory().getParentDirectory());
    session->track (kTrack).regions = { wholeRegion (a, kLong) };
    Transport transport;
    // No fill workers: the test fills the readers when it chooses to.
    PlaybackEngine engine { *session, false };
    engine.bindTransport (transport);
    engine.prepare (kBlock);
    engine.preparePlayback();
    std::int64_t playhead = 0;
    const auto play = [&] (int blocks)
    {
        std::vector<float> out ((std::size_t) (blocks * kBlock));
        for (int i = 0; i < blocks; ++i)
        {
            transport.setPlayhead (playhead);
            engine.readForTrack (kTrack, playhead, out.data() + i * kBlock, nullptr, kBlock);
            playhead += kBlock;
        }
        return out;
    };
    const auto rebuildWith = [&] (const juce::File& file)
    {
        transport.setPlayhead (playhead);
        session->track (kTrack).regions = { wholeRegion (file, kLong) };
        engine.refreshTrackPlayback (kTrack, PlaybackEngine::Audition::Honour);
    };
    CHECK_THAT (play (1).front(), WithinAbs (kLevelA, 1e-4));

    SECTION ("A cold reader that reads keeps the old audio until it is warm")
    {
        engine.setRebuildFailureGraceForTest (std::chrono::milliseconds (0));
        rebuildWith (c);
        const auto swaps = engine.swapCount();
        engine.service();
        CHECK (engine.swapCount() == swaps);
        CHECK_THAT (play (1).back(), WithinAbs (kLevelA, 1e-4));
        while (engine.pumpReadersForTest()) {}
        engine.service();
        CHECK (engine.swapCount() == swaps + 1);
        requireFade (play (4), 0, kLevelA, kLevelC);
    }
    SECTION ("A reader whose reads fail stops holding the rebuild once the grace has passed")
    {
        rebuildWith (b);
        // The file is cut short after the rebuild opened it, as a pulled drive leaves it.
        const auto path = dir.path() / "audio" / "b.wav";
        const auto header = std::filesystem::file_size (path) - (std::uintmax_t) kLong * sizeof (float);
        std::filesystem::resize_file (path, header + 100 * sizeof (float));
        while (engine.pumpReadersForTest()) {}
        const auto swaps = engine.swapCount();
        engine.service();
        CHECK (engine.swapCount() == swaps);
        CHECK_THAT (play (1).back(), WithinAbs (kLevelA, 1e-4));

        engine.setRebuildFailureGraceForTest (std::chrono::milliseconds (0));
        engine.service();
        CHECK (engine.swapCount() == swaps + 1);
        const auto out = play (4);
        requireFade (out, 0, kLevelA, 0.0f);
        CHECK_THAT (out.back(), WithinAbs (0.0f, 1e-6));

        // The track takes gain edits again: the next rebuild hands over too.
        session->track (kTrack).regions = { wholeRegion (c, kLong) };
        session->track (kTrack).regions.front().gainDb = -6.0f;
        transport.setPlayhead (playhead);
        engine.refreshTrackPlayback (kTrack, PlaybackEngine::Audition::Honour);
        while (engine.pumpReadersForTest()) {}
        engine.service();
        CHECK (engine.swapCount() == swaps + 2);
        play (4);
        CHECK_THAT (play (1).back(), WithinAbs (kLevelC * dusk::audio::decibelsToGain (-6.0f, -60.0f), 1e-4));
    }
    engine.stopPlayback();
}

TEST_CASE ("A read says when a region's file gave it no audio", "[playback]")
{
    static constexpr int kLong = 128000;
    test::TempDirectory dir { "dusk-lost-audio-" };
    const auto kept = writeConstantMono (dir.path(), "kept.wav", kLevelA, kLong);
    const auto other = writeConstantMono (dir.path(), "other.wav", kLevelB, kLong);
    const auto otherPath = dir.path() / "audio" / "other.wav";
    const auto session = std::make_unique<Session>();
    session->setSessionDirectory (kept.getParentDirectory().getParentDirectory());
    auto& regions = session->track (kTrack).regions;
    regions = { wholeRegion (kept, 4000), wholeRegion (other, kLong) };
    regions.back().timelineStart = 5000;
    Transport transport;
    PlaybackEngine engine { *session, false };
    engine.bindTransport (transport);
    engine.prepare (kBlock);
    std::vector<float> out ((std::size_t) kBlock);
    const auto cutShortAt = [&] (std::int64_t playhead, std::int64_t loopStart = -1, std::int64_t loopEnd = -1)
    {
        engine.primeAt (playhead);
        return engine.readForTrack (kTrack, playhead, out.data(), nullptr, kBlock, loopStart, loopEnd).cutShort;
    };

    SECTION ("Files that read lose nothing, between regions and past their ends too")
    {
        engine.preparePlayback();
        for (const std::int64_t at : { 0, 3900, 4400, 4900, 5000, 60000, 132900, 200000 })
        {
            INFO ("at " << at);
            CHECK_FALSE (cutShortAt (at));
        }
    }
    SECTION ("A region that reaches past the end of its file is silent there and loses nothing")
    {
        regions.back().lengthInSamples = kLong + 48000;
        engine.preparePlayback();
        CHECK_FALSE (cutShortAt (5000 + kLong - 100));
        CHECK_FALSE (cutShortAt (5000 + kLong + 1000));
        CHECK_THAT (out.back(), WithinAbs (0.0f, 1e-6));
    }
    SECTION ("A region whose file is gone is lost wherever a block reaches it")
    {
        std::filesystem::remove (otherPath);
        engine.preparePlayback();
        CHECK_FALSE (cutShortAt (0));
        CHECK_FALSE (cutShortAt (5000 - kBlock));
        CHECK (cutShortAt (5001 - kBlock));
        CHECK (cutShortAt (60000));
        CHECK (cutShortAt (5000 + kLong - 1));
        CHECK_FALSE (cutShortAt (5000 + kLong));
    }
    SECTION ("A region whose file has no audio in it is lost as well")
    {
        writeConstantMono (dir.path(), "other.wav", kLevelB, 0);
        engine.preparePlayback();
        CHECK_FALSE (cutShortAt (5000 - kBlock));
        CHECK (cutShortAt (5000));
        CHECK (cutShortAt (60000));
    }
    SECTION ("A block that goes round a loop loses only what lies inside it")
    {
        std::filesystem::remove (otherPath);
        transport.setLoopEnabled (true);
        const auto cutShortRound = [&] (std::int64_t start, std::int64_t end)
        {
            transport.setLoopRange (start, end);
            engine.preparePlayback();
            return cutShortAt (end - 100, start, end);
        };
        CHECK_FALSE (cutShortRound (0, 3000));
        CHECK (cutShortRound (6000, 9000));
    }
    SECTION ("A track whose only region has no file still says so")
    {
        std::filesystem::remove (otherPath);
        regions.erase (regions.begin());
        engine.preparePlayback();
        CHECK_FALSE (cutShortAt (0));
        CHECK (cutShortAt (5000));
        CHECK_THAT (out.back(), WithinAbs (0.0f, 1e-6));
    }
    SECTION ("A muted region has nothing to lose")
    {
        std::filesystem::remove (otherPath);
        regions.back().muted = true;
        engine.preparePlayback();
        CHECK_FALSE (cutShortAt (60000));
    }
    SECTION ("A file that stops reading is lost from there on")
    {
        engine.preparePlayback();
        // Cut short after it was opened, as a pulled drive leaves it.
        const auto header = std::filesystem::file_size (otherPath) - (std::uintmax_t) kLong * sizeof (float);
        std::filesystem::resize_file (otherPath, header + 100 * sizeof (float));
        CHECK (cutShortAt (110000));
        CHECK_FALSE (cutShortAt (0));
    }
    engine.stopPlayback();
}

TEST_CASE ("A track rebuilt with nothing to play fades to silence", "[playback][live-swap]")
{
    Rig rig;
    rig.play (1);
    rig.session->track (kTrack).regions.clear();
    rig.engine.refreshTrackPlayback (kTrack, PlaybackEngine::Audition::Honour);
    rig.engine.service();
    const auto out = rig.play (4);
    requireFade (out, 0, kLevelA, 0.0f);
    CHECK_THAT (out.back(), WithinAbs (0.0f, 1e-6));
}

TEST_CASE ("A start cuts into a region only between its first sample and its end", "[playback]")
{
    Rig rig;
    rig.engine.stopPlayback();
    CHECK_FALSE (rig.engine.cutsIntoRegionRt (kTrack, 1500));

    auto& regions = rig.session->track (kTrack).regions;
    regions.clear();
    for (const std::int64_t start : { 1000, 1500, 4000 })
    {
        regions.push_back (wholeRegion (rig.a, 1000));
        regions.back().timelineStart = start;
    }
    regions.back().muted = true;
    rig.engine.preparePlayback();

    for (const std::int64_t position : { 0, 1000, 2500, 3999, 4500 })
        CHECK_FALSE (rig.engine.cutsIntoRegionRt (kTrack, position));
    for (const std::int64_t position : { 1001, 1500, 2000, 2499 })
        CHECK (rig.engine.cutsIntoRegionRt (kTrack, position));
    CHECK_FALSE (rig.engine.cutsIntoRegionRt (kTrack + 1, 1500));
}

TEST_CASE ("Every rebuild from the regions counts as a region edit", "[playback][live-swap]")
{
    Rig rig;
    const auto prepared = rig.session->regionEditCount();
    CHECK (prepared > 0);

    rig.play (1);
    rig.rebuildWith (rig.b);
    const auto rebuilt = rig.session->regionEditCount();
    CHECK (rebuilt > prepared);

    // Stopped, a rebuild builds nothing, and the next Play counts instead.
    rig.engine.stopPlayback();
    rig.rebuildWith (rig.c);
    CHECK (rig.session->regionEditCount() == rebuilt);
    rig.engine.preparePlayback();
    CHECK (rig.session->regionEditCount() > rebuilt);
}

TEST_CASE ("Stopping frees every stream a track holds, taken or waiting", "[playback][live-swap]")
{
    const int outside = PlaybackEngine::liveStreamCountForTest();
    Rig rig;
    rig.play (1);
    rig.rebuildWith (rig.b);
    rig.play (1);
    rig.rebuildWith (rig.c);
    rig.engine.stopPlayback();
    CHECK (PlaybackEngine::liveStreamCountForTest() == outside);

    // Stopped, a rebuild does nothing: Play builds the streams afresh.
    rig.rebuildWith (rig.a);
    CHECK (PlaybackEngine::liveStreamCountForTest() == outside);
}

TEST_CASE ("A stop whose drain gives up leaves no old rebuild to swap in", "[playback][live-swap]")
{
    // A drain that gives up leaks the streams the stuck read might still be
    // using; that leak is the design, so LeakSanitizer is told about it.
   #ifdef DUSK_TEST_LSAN
    __lsan::ScopedDisabler intendedLeak;
   #endif
    Rig rig;
    rig.play (1);
    rig.rebuildWith (rig.c);    // handed over, not yet taken
    rig.rebuildOnly (rig.b);    // built, not yet handed over

    rig.session->track (kTrack).regions = { wholeRegion (rig.a) };
    rig.engine.holdAudioReadForTest (true);
    rig.engine.preparePlayback();
    rig.engine.holdAudioReadForTest (false);

    rig.engine.service();
    const auto out = rig.play (4);
    for (std::size_t i = 0; i < out.size(); ++i)
    {
        INFO ("sample " << i);
        REQUIRE_THAT (out[i], WithinAbs (kLevelA, 1e-4));
    }
}
