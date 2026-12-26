#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/MidiPanic.h"
#include "engine/audiofile/FileWriter.h"
#include "engine/multisample/NativeMultisampleSlot.h"
#include "TestTempDirectory.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if ! defined(_WIN32)
 #include <fcntl.h>
 #include <sys/stat.h>
 #include <unistd.h>
#endif

namespace
{
std::filesystem::path createUniqueTempDirectory()
{
    std::random_device random;
    for (int attempt = 0; attempt < 16; ++attempt)
    {
        const auto nonce = (std::uint64_t (random()) << 32) ^ std::uint64_t (random());
        const auto candidate = std::filesystem::temp_directory_path()
                             / ("dusk-multisample-slot-" + std::to_string (nonce));
        std::error_code error;
        if (std::filesystem::create_directory (candidate, error))
            return candidate;
    }
    return {};
}

struct ScopedPathCleanup
{
    std::filesystem::path path;
    ~ScopedPathCleanup()
    {
        std::error_code ignored;
        std::filesystem::remove_all (path, ignored);
    }
};

bool writeLongSample (const std::filesystem::path& path, double sampleRate, int frames)
{
    // A constant level, so the end of a note is as loud as its start.
    const std::vector<float> samples ((std::size_t) frames, 0.1f);
    dusk::audio::WriteSpec spec;
    spec.sampleRate = sampleRate;
    spec.numChannels = 1;
    spec.bitsPerSample = 16;
    auto writer = dusk::audio::FileWriter::create (path, spec);
    return writer != nullptr && writer->writeInterleaved (samples.data(), (std::int64_t) samples.size());
}

float peakAfterNoteOn (duskstudio::NativeMultisampleSlot& slot, int blockSize)
{
    std::vector<float> left ((std::size_t) blockSize), right ((std::size_t) blockSize);
    dusk::MidiBuffer noteOn;
    noteOn.reserveBytes (64);
    const std::uint8_t down[] { 0x90, 60, 100 };
    REQUIRE (noteOn.addEvent (down, 3, 0));
    float peak = 0.0f;
    for (int block = 0; block < 8; ++block)
    {
        std::fill (left.begin(), left.end(), 0.0f);
        std::fill (right.begin(), right.end(), 0.0f);
        slot.processStereo (left.data(), right.data(), left.data(), right.data(), blockSize,
                            block == 0 ? &noteOn : nullptr);
        for (std::size_t i = 0; i < left.size(); ++i)
            peak = std::max ({ peak, std::abs (left[i]), std::abs (right[i]) });
    }
    return peak;
}

// The instrument `text` makes, in a slot of its own.
class PlayingSlot
{
public:
    static constexpr double sampleRate = 48000.0;
    static constexpr int blockSize = 256;
    using Message = std::array<std::uint8_t, 3>;

    PlayingSlot (const std::filesystem::path& soundfont, const std::string& text)
    {
        {
            std::ofstream file (soundfont);
            file << text;
            REQUIRE (file.good());
        }
        std::string error;
        auto primed = duskstudio::NativeMultisampleSlot::prime (soundfont, sampleRate, blockSize, error);
        INFO (error);
        REQUIRE (primed);
        REQUIRE (slot.commit (primed, blockSize));
        slot.setOfflineRender (true, nullptr);
        midi.reserveBytes (2048);
    }

    duskstudio::NativeMultisampleSlot* operator->() noexcept { return &slot; }
    duskstudio::DuskMultisampleProcessor& instrument() { return *slot.getInstance(); }

    // The peak of the few blocks that start with these messages.
    float play (std::initializer_list<Message> messages, bool behindAStop = false)
    {
        midi.clear();
        if (behindAStop) REQUIRE (duskstudio::midi::emitTransportStopReset (midi, 0));
        for (const auto& message : messages) REQUIRE (midi.addEvent (message.data(), 3, 0));
        std::vector<float> left ((std::size_t) blockSize), right ((std::size_t) blockSize);
        float peak = 0.0f;
        for (int block = 0; block < 8; ++block)
        {
            std::fill (left.begin(), left.end(), 0.0f);
            std::fill (right.begin(), right.end(), 0.0f);
            slot.processStereo (left.data(), right.data(), left.data(), right.data(), blockSize,
                                block == 0 ? &midi : nullptr);
            for (const float sample : left) peak = std::max (peak, std::abs (sample));
        }
        return peak;
    }

private:
    duskstudio::NativeMultisampleSlot slot;
    dusk::MidiBuffer midi;
};

constexpr float kAudible = 1.0e-3f;

PlayingSlot::Message down (int key) { return { 0x90, (std::uint8_t) key, 100 }; }
PlayingSlot::Message up (int key) { return { 0x80, (std::uint8_t) key, 0 }; }
} // namespace

// Every soundfont the app loads while audio runs arrives through prime() and
// commit(), so a commit alone has to bring the slot online, with no load() or
// reactivate() before it to publish the frame limit.
TEST_CASE ("A soundfont committed into a fresh multisample slot plays its first note",
           "[multisample][slot]")
{
    const ScopedPathCleanup cleanup { createUniqueTempDirectory() };
    REQUIRE_FALSE (cleanup.path.empty());
    const auto soundfont = cleanup.path / "commit.sfz";
    {
        std::ofstream file (soundfont);
        file << "<region> key=60 sample=*sine\n";
        REQUIRE (file.good());
    }

    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 256;
    std::string error;
    auto primed = duskstudio::NativeMultisampleSlot::prime (soundfont, sampleRate, blockSize, error);
    INFO (error);
    REQUIRE (primed);

    duskstudio::NativeMultisampleSlot slot;
    REQUIRE (slot.commit (primed, blockSize));
    REQUIRE (slot.isLoaded());
    CHECK (peakAfterNoteOn (slot, blockSize) > 1.0e-3f);
}

// An offline render asks for blocks faster than the disk delivers samples.
// sfizz keeps the start of each sample in memory and reads the rest while it
// plays, and a voice that gets past the start too early ends there. Every note
// below plays a sample for the first time, four octaves up, which takes it past
// the loaded start within its first block.
TEST_CASE ("An offline render plays a soundfont's samples to their end", "[multisample][slot]")
{
    const ScopedPathCleanup cleanup { createUniqueTempDirectory() };
    REQUIRE_FALSE (cleanup.path.empty());

    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 1024;
    constexpr int firstKey = 48;
    constexpr int numNotes = 8;
    constexpr int blocksPerNote = 24;
    constexpr int speed = 16;

    std::string instrument = "<global> loop_mode=one_shot transpose=48\n";
    for (int note = 0; note < numNotes; ++note)
    {
        const auto name = std::to_string (note) + ".wav";
        REQUIRE (writeLongSample (cleanup.path / name, sampleRate, blockSize * blocksPerNote * speed));
        instrument += "<region> key=" + std::to_string (firstKey + note) + " sample=" + name + "\n";
    }
    const auto soundfont = cleanup.path / "tails.sfz";
    {
        std::ofstream file (soundfont);
        file << instrument;
        REQUIRE (file.good());
    }

    std::string error;
    auto primed = duskstudio::NativeMultisampleSlot::prime (soundfont, sampleRate, blockSize, error);
    INFO (error);
    REQUIRE (primed);
    REQUIRE (primed.instance->getNumRegions() == numNotes);
    duskstudio::NativeMultisampleSlot slot;
    REQUIRE (slot.commit (primed, blockSize));
    slot.setOfflineRender (true, nullptr);

    std::vector<float> left ((std::size_t) blockSize), right ((std::size_t) blockSize);
    int cutShort = 0;
    for (int note = 0; note < numNotes; ++note)
    {
        dusk::MidiBuffer noteOn;
        noteOn.reserveBytes (64);
        const std::uint8_t down[] { 0x90, (std::uint8_t) (firstKey + note), 127 };
        REQUIRE (noteOn.addEvent (down, 3, 0));
        float early = 0.0f, late = 0.0f;
        for (int block = 0; block < blocksPerNote + 4; ++block)
        {
            std::fill (left.begin(), left.end(), 0.0f);
            std::fill (right.begin(), right.end(), 0.0f);
            slot.processStereo (left.data(), right.data(), left.data(), right.data(), blockSize,
                                block == 0 ? &noteOn : nullptr);
            if (block == 0) early = left[(std::size_t) blockSize / 4];
            if (block == blocksPerNote - 2) late = left.back();
        }
        REQUIRE (early > 0.01f);
        if (std::abs (late - early) > 0.01f * early) ++cutShort;
    }
    CHECK (cutShort == 0);
}

// The engine prepares every slot again before a render and after it.
TEST_CASE ("A soundfont that is prepared again stops what it was playing", "[multisample][slot]")
{
    const ScopedPathCleanup cleanup { createUniqueTempDirectory() };
    REQUIRE_FALSE (cleanup.path.empty());

    static constexpr double sampleRate = 48000.0;
    static constexpr int blockSize = 1024;
    REQUIRE (writeLongSample (cleanup.path / "held.wav", sampleRate, blockSize * 64));
    const auto soundfont = cleanup.path / "held.sfz";
    {
        std::ofstream file (soundfont);
        file << "<region> key=60 sample=held.wav\n";
        REQUIRE (file.good());
    }
    std::string error;
    auto primed = duskstudio::NativeMultisampleSlot::prime (soundfont, sampleRate, blockSize, error);
    INFO (error);
    REQUIRE (primed);
    duskstudio::NativeMultisampleSlot slot;
    REQUIRE (slot.commit (primed, blockSize));
    slot.setOfflineRender (true, nullptr);
    REQUIRE (peakAfterNoteOn (slot, blockSize) > 1.0e-3f);

    REQUIRE (slot.reactivate (sampleRate, blockSize, error));
    std::vector<float> left ((std::size_t) blockSize), right ((std::size_t) blockSize);
    slot.processStereo (left.data(), right.data(), left.data(), right.data(), blockSize, nullptr);
    const auto isLoud = [] (float x) { return std::abs (x) > 0.0f; };
    CHECK (std::none_of (left.begin(), left.end(), isLoud));
    CHECK (std::none_of (right.begin(), right.end(), isLoud));

    CHECK (peakAfterNoteOn (slot, blockSize) > 1.0e-3f);
}

TEST_CASE ("A key held when a soundfont is prepared again or a render starts is not down for the notes after",
           "[multisample][slot]")
{
    const duskstudio::test::TempDirectory folder ("dusk-multisample-held-key");
    PlayingSlot slot (folder.path() / "held.sfz",
                      "<region> key=60 trigger=first sample=*sine\n"
                      "<region> key=62 trigger=legato sample=*sine\n"
                      "<region> key=64 sw_lokey=30 sw_hikey=31 sw_down=30 sample=*sine\n"
                      "<region> key=66 sw_lokey=40 sw_hikey=41 sw_last=41 sample=*sine\n");
    REQUIRE (slot.play ({ down (66) }) < kAudible);
    slot.play ({ up (66), down (41) });
    slot.play ({ up (41), down (30) });
    REQUIRE (slot.play ({ down (60) }) < kAudible);
    REQUIRE (slot.play ({ up (60), down (62) }) > kAudible);
    REQUIRE (slot.play ({ up (62), down (64) }) > kAudible);

    SECTION ("prepared again")
    {
        std::string error;
        REQUIRE (slot->reactivate (PlayingSlot::sampleRate, PlayingSlot::blockSize, error));
    }
    SECTION ("a realtime render, which prepares nothing")
    {
        slot.instrument().startRender();
    }
    CHECK (slot.play ({}) < kAudible);
    CHECK (slot.play ({ down (62) }) < kAudible);
    CHECK (slot.play ({ up (62), down (64) }) < kAudible);
    CHECK (slot.play ({ up (64), down (60) }) > kAudible);
    // The keyswitch pressed last goes on choosing the articulation.
    CHECK (slot.play ({ up (60), down (66) }) > kAudible);
}

// Stop sends every channel a controller reset, which means the player's
// controllers and not the knobs of the instrument's own panel. A knob that comes
// back from the reset must not start the regions that turning it starts.
TEST_CASE ("The knobs of a soundfont keep their settings through a Stop", "[multisample][slot]")
{
    const duskstudio::test::TempDirectory folder ("dusk-multisample-knobs");
    PlayingSlot slot (folder.path() / "knobs.sfz",
                      "<control> set_cc20=0 set_cc11=127\n"
                      "<region> key=60 sample=*sine amplitude_oncc20=100\n"
                      "<region> key=62 sample=*sine amplitude_oncc11=100\n"
                      "<region> hikey=-1 sample=*sine on_locc21=1 on_hicc21=127\n");
    REQUIRE (slot.play ({ down (60) }) < kAudible);
    slot.instrument().setHDCC (20, 1.0f);
    REQUIRE (slot.play ({ up (60), down (60) }) > kAudible);
    slot.play ({ up (60) });
    REQUIRE (slot.play ({ { 0xB0, 11, 0 }, down (62) }) < kAudible);
    slot.instrument().setHDCC (21, 0.5f);
    REQUIRE (slot.play ({}) > kAudible);

    SECTION ("for a note behind it in the same block")
    {
        CHECK (slot.play ({ down (60) }, true) > kAudible);
    }
    SECTION ("for a note in a later one")
    {
        CHECK (slot.play ({}, true) < kAudible);
        CHECK (slot.play ({ down (60) }) > kAudible);
    }
    SECTION ("while a controller goes back to its own default")
    {
        CHECK (slot.play ({ down (62) }, true) > kAudible);
    }
}

// The message thread takes the sampler to itself for a change like this one. A live
// block then passes in silence, which in a file would be a note that never sounds.
TEST_CASE ("An offline render loses no note to a change made to its soundfont", "[multisample][slot]")
{
    const duskstudio::test::TempDirectory folder ("dusk-multisample-busy");
    PlayingSlot slot (folder.path() / "busy.sfz", "<region> key=60 sample=*sine\n");
    static constexpr int kChanges = 20;
    std::atomic<int> changes { 0 };
    std::thread messageThread ([&]
    {
        // Another count each time: setting the one it has takes the sampler no time.
        for (int change = 0; change < kChanges; ++change)
        {
            slot.instrument().setPolyphony (change % 2 == 0 ? 128 : 256);
            changes.store (change + 1, std::memory_order_release);
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        }
    });
    int notes = 0, silent = 0;
    while (changes.load (std::memory_order_acquire) < kChanges)
    {
        ++notes;
        if (slot.play ({ up (60), down (60) }) < kAudible) ++silent;
    }
    messageThread.join();
    INFO (notes << " notes");
    CHECK (notes > 0);
    CHECK (silent == 0);
}

// The soundfont loads and plays what it has. A note that needs the rest is one a
// render cannot give, until the user has agreed to go without it.
TEST_CASE ("A soundfont loaded without one of its samples counts the notes that need it", "[multisample][slot]")
{
    const duskstudio::test::TempDirectory folder ("dusk-multisample-missing");
    REQUIRE (writeLongSample (folder.path() / "here.wav", PlayingSlot::sampleRate, 4096));
    PlayingSlot slot (folder.path() / "partial.sfz",
                      "<region> key=60 sample=here.wav\n<region> key=62 sample=gone.wav\n");
    auto& instrument = slot.instrument();
    const auto failsOn = [&] (int key)
    {
        slot.play ({ up (key), down (key) });
        return instrument.takeFailedSampleReads();
    };
    CHECK (instrument.getNumRegions() == 1);
    CHECK (instrument.getMissingFiles() == std::vector<std::string> { "gone.wav" });
    CHECK (instrument.getLastLoadError() == "1 file could not be loaded: gone.wav");
    CHECK (failsOn (60) == 0);
    CHECK (failsOn (62) == 1);

    instrument.playWithoutMissingFiles();
    CHECK (instrument.getMissingFiles().empty());
    CHECK (failsOn (62) == 0);

    // The answer was about the soundfont as it was loaded then, also when no
    // block has come to apply it.
    std::string error;
    REQUIRE (instrument.reloadCurrentFile (error));
    CHECK (failsOn (62) == 1);
    instrument.playWithoutMissingFiles();
    REQUIRE (instrument.reloadCurrentFile (error));
    CHECK (instrument.getMissingFiles().size() == 1);
    CHECK (failsOn (62) == 1);

    REQUIRE (writeLongSample (folder.path() / "gone.wav", PlayingSlot::sampleRate, 4096));
    REQUIRE (instrument.reloadCurrentFile (error));
    CHECK (instrument.getNumRegions() == 2);
    CHECK (instrument.getMissingFiles().empty());
    CHECK (instrument.getLastLoadError().empty());
    CHECK (failsOn (62) == 0);
    CHECK (slot.play ({ up (62), down (62) }) > kAudible);
}

// With the file of a sample gone, a note gets no further than the start sfizz
// has in memory. The render that plays it has to hear about that.
TEST_CASE ("A sample that cannot be read in an offline render is counted", "[multisample][slot]")
{
    const ScopedPathCleanup cleanup { createUniqueTempDirectory() };
    REQUIRE_FALSE (cleanup.path.empty());

    static constexpr double sampleRate = 48000.0;
    static constexpr int blockSize = 1024;
    const auto sample = cleanup.path / "gone.wav";
    REQUIRE (writeLongSample (sample, sampleRate, blockSize * 256));
    const auto soundfont = cleanup.path / "gone.sfz";
    {
        std::ofstream file (soundfont);
        file << "<region> key=60 loop_mode=one_shot sample=gone.wav\n";
        REQUIRE (file.good());
    }
    std::string error;
    auto primed = duskstudio::NativeMultisampleSlot::prime (soundfont, sampleRate, blockSize, error);
    INFO (error);
    REQUIRE (primed);
    duskstudio::NativeMultisampleSlot slot;
    REQUIRE (slot.commit (primed, blockSize));
    slot.setOfflineRender (true, nullptr);
    const auto away = cleanup.path / "away.wav";
    std::filesystem::rename (sample, away);

    CHECK (peakAfterNoteOn (slot, blockSize) > 0.0f);
    CHECK (slot.getInstance()->takeFailedSampleReads() == 1);

    std::filesystem::rename (away, sample);
    CHECK (peakAfterNoteOn (slot, blockSize) > 0.0f);
    CHECK (slot.getInstance()->takeFailedSampleReads() == 0);

    slot.getInstance()->clearLoadedFile();
    duskstudio::MultisampleBundle bundle;
    REQUIRE (bundle.load (soundfont.u8string(), error));
    REQUIRE (slot.getInstance()->create (bundle, {}, error, false));
    std::filesystem::rename (sample, away);
    CHECK (peakAfterNoteOn (slot, blockSize) > 0.0f);
    CHECK (slot.getInstance()->takeFailedSampleReads() == 1);
}

// A live note whose read fails after the last live block is not the render's to
// report, and one the render plays itself still is.
TEST_CASE ("A read that failed before a render is not counted by it", "[multisample][slot][ipc]")
{
    const duskstudio::test::TempDirectory folder ("dusk-multisample-late-read");

    static constexpr double sampleRate = 48000.0;
    static constexpr int blockSize = 64;
    REQUIRE (writeLongSample (folder.path() / "gone.wav", sampleRate, 262144));
    const auto soundfont = folder.path() / "gone.sfz";
    {
        std::ofstream file (soundfont);
        file << "<region> key=60 loop_mode=one_shot sample=gone.wav\n";
        REQUIRE (file.good());
    }
    std::string error;
    auto primed = duskstudio::NativeMultisampleSlot::prime (soundfont, sampleRate, blockSize, error);
    INFO (error);
    REQUIRE (primed);
    duskstudio::NativeMultisampleSlot slot;
    REQUIRE (slot.commit (primed, blockSize));
    std::filesystem::remove (folder.path() / "gone.wav");

    std::vector<float> left ((std::size_t) blockSize), right ((std::size_t) blockSize);
    dusk::MidiBuffer noteOn;
    noteOn.reserveBytes (64);
    const std::uint8_t down[] { 0x90, 60, 100 };
    REQUIRE (noteOn.addEvent (down, 3, 0));
    const auto play = [&] (const dusk::MidiBuffer* events)
    {
        slot.processStereo (left.data(), right.data(), left.data(), right.data(), blockSize, events);
        return slot.getInstance()->takeFailedSampleReads();
    };
    const auto counted = play (&noteOn);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (10);
    while (slot.getInstance()->synthFailedReadsForTest() == 0 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
    REQUIRE (slot.getInstance()->synthFailedReadsForTest() == 1);

    slot.setOfflineRender (true, nullptr);
    SECTION ("without a render's claim the next block counts it")
    {
        CHECK (counted + play (nullptr) == 1);
    }
    SECTION ("after a render's claim the next block leaves it out")
    {
        // Counted by a block and left with the instrument, as a muted track does
        slot.processStereo (left.data(), right.data(), left.data(), right.data(), blockSize, nullptr);
        slot.getInstance()->startRender();
        CHECK (play (nullptr) == 0);
        CHECK (play (&noteOn) == 1);
    }
}

#if ! defined(_WIN32)
// Once the start of the sample is loaded a pipe takes the file's place. As long
// as this test holds it open, the read of the rest gets neither data nor an end,
// like one from a drive that stopped answering.
TEST_CASE ("A read that hangs holds up neither a cancelled render nor the unloading of its soundfont",
           "[multisample][slot][ipc]")
{
    const ScopedPathCleanup cleanup { createUniqueTempDirectory() };
    REQUIRE_FALSE (cleanup.path.empty());

    static constexpr double sampleRate = 48000.0;
    static constexpr int blockSize = 1024;
    const auto sample = cleanup.path / "stuck.wav";
    REQUIRE (writeLongSample (sample, sampleRate, blockSize * 256));
    const auto soundfont = cleanup.path / "stuck.sfz";
    {
        std::ofstream file (soundfont);
        file << "<region> key=60 loop_mode=one_shot sample=stuck.wav\n";
        REQUIRE (file.good());
    }

    std::string error;
    auto primed = duskstudio::NativeMultisampleSlot::prime (soundfont, sampleRate, blockSize, error);
    INFO (error);
    REQUIRE (primed);
    REQUIRE (primed.instance->getNumRegions() == 1);
    duskstudio::NativeMultisampleSlot slot;
    REQUIRE (slot.commit (primed, blockSize));

    std::filesystem::remove (sample);
    REQUIRE (mkfifo (sample.c_str(), 0600) == 0);
    const int pipe = open (sample.c_str(), O_RDWR);
    REQUIRE (pipe >= 0);

    std::atomic<bool> cancelled { false }, ended { false };
    slot.setOfflineRender (true, &cancelled);
    std::thread render ([&slot, &ended]
    {
        std::vector<float> left ((std::size_t) blockSize), right ((std::size_t) blockSize);
        dusk::MidiBuffer noteOn;
        noteOn.reserveBytes (64);
        const std::uint8_t down[] { 0x90, 60, 127 };
        noteOn.addEvent (down, 3, 0);
        slot.processStereo (left.data(), right.data(), left.data(), right.data(), blockSize, &noteOn);
        ended.store (true, std::memory_order_release);
    });
    const auto endsWithin = [&ended] (std::chrono::milliseconds limit)
    {
        const auto deadline = std::chrono::steady_clock::now() + limit;
        while (! ended.load (std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for (std::chrono::milliseconds (5));
        return ended.load (std::memory_order_acquire);
    };
    const bool waited = ! endsWithin (std::chrono::milliseconds (200));
    cancelled.store (true, std::memory_order_relaxed);
    const bool endedOnCancel = endsWithin (std::chrono::seconds (10));

    // The read hangs until the pipe closes. Clear and Unload would wait for it on
    // this thread, which is the UI's, so give them the pipe's end after a while.
    std::atomic<bool> unloaded { false };
    std::atomic<bool> gaveUp { false };
    if (! endedOnCancel) close (pipe);
    render.join();
    std::thread rescue ([&]
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (10);
        while (! unloaded.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for (std::chrono::milliseconds (5));
        gaveUp.store (! unloaded.load());
        std::filesystem::remove (sample);
        if (endedOnCancel) close (pipe);
    });
    std::string pathAfterClear = "not cleared";
    SECTION ("Clear")
    {
        slot.getInstance()->clearLoadedFile();
        pathAfterClear = slot.getInstance()->getLoadedPathSnapshot();
        unloaded.store (true);
        rescue.join();
        slot.setOfflineRender (false, nullptr);
        CHECK_THAT (peakAfterNoteOn (slot, blockSize), Catch::Matchers::WithinAbs (0.0, 1.0e-9));
        std::string reloadError;
        std::ofstream (soundfont) << "<region> key=60 sample=*sine\n";
        duskstudio::MultisampleBundle bundle;
        REQUIRE (bundle.load (soundfont.u8string(), reloadError));
        CHECK (slot.getInstance()->create (bundle, {}, reloadError, false));
        CHECK (peakAfterNoteOn (slot, blockSize) > 1.0e-3f);
    }
    SECTION ("Unload")
    {
        slot.unload();
        pathAfterClear.clear();
        unloaded.store (true);
        rescue.join();
    }
    // sfizz frees the synth on a thread that outlives neither the read nor this test.
    const auto freed = std::chrono::steady_clock::now() + std::chrono::seconds (10);
    while (duskstudio::DuskMultisampleProcessor::synthsBeingFreedForTest() > 0
           && std::chrono::steady_clock::now() < freed)
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
    CHECK (waited);
    CHECK (endedOnCancel);
    CHECK_FALSE (gaveUp.load());
    CHECK (pathAfterClear.empty());
    CHECK (duskstudio::DuskMultisampleProcessor::synthsBeingFreedForTest() == 0);
}

TEST_CASE ("Soundfonts whose reads hang are freed on only a few threads", "[multisample][slot][ipc]")
{
    using duskstudio::DuskMultisampleProcessor;
    const ScopedPathCleanup cleanup { createUniqueTempDirectory() };
    REQUIRE_FALSE (cleanup.path.empty());

    static constexpr double sampleRate = 48000.0;
    static constexpr int blockSize = 1024;
    static constexpr int numSlots = DuskMultisampleProcessor::kMaxSynthFreeingThreads + 3;
    const auto sample = cleanup.path / "stuck.wav";
    REQUIRE (writeLongSample (sample, sampleRate, blockSize * 256));
    const auto soundfont = cleanup.path / "stuck.sfz";
    std::ofstream (soundfont) << "<region> key=60 loop_mode=one_shot sample=stuck.wav\n";

    std::vector<std::unique_ptr<duskstudio::NativeMultisampleSlot>> slots;
    for (int i = 0; i < numSlots; ++i)
    {
        std::string error;
        auto primed = duskstudio::NativeMultisampleSlot::prime (soundfont, sampleRate, blockSize, error);
        INFO (error);
        REQUIRE (primed);
        slots.push_back (std::make_unique<duskstudio::NativeMultisampleSlot>());
        REQUIRE (slots.back()->commit (primed, blockSize));
    }

    std::filesystem::remove (sample);
    REQUIRE (mkfifo (sample.c_str(), 0600) == 0);
    const int pipe = open (sample.c_str(), O_RDWR);
    REQUIRE (pipe >= 0);

    // sfizz shares its reading threads between synths, and those that find none
    // free wait just as long for the read they queued.
    for (auto& slot : slots) peakAfterNoteOn (*slot, blockSize);
    std::this_thread::sleep_for (std::chrono::milliseconds (100));
    std::vector<std::chrono::steady_clock::duration> unloads;
    for (auto& slot : slots)
    {
        const auto start = std::chrono::steady_clock::now();
        slot->unload();
        unloads.push_back (std::chrono::steady_clock::now() - start);
    }
    const int held = DuskMultisampleProcessor::synthsBeingFreedForTest();
    const int threads = DuskMultisampleProcessor::synthFreeingThreadsForTest();

    close (pipe);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (10);
    while ((DuskMultisampleProcessor::synthsBeingFreedForTest() > 0
            || DuskMultisampleProcessor::synthFreeingThreadsForTest() > 0)
           && std::chrono::steady_clock::now() < deadline)
    {
        // macOS 27 ends the reads of only some of the threads waiting on a pipe
        // when its last writer closes. Another that comes and goes ends more.
        const int again = open (sample.c_str(), O_WRONLY | O_NONBLOCK);
        if (again >= 0) close (again);
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
    }

    CHECK (held > DuskMultisampleProcessor::kMaxSynthFreeingThreads);
    CHECK (threads == DuskMultisampleProcessor::kMaxSynthFreeingThreads);
    // An unload waits 250 ms for its thread, and not at all without one.
    for (std::size_t i = DuskMultisampleProcessor::kMaxSynthFreeingThreads; i < unloads.size(); ++i)
    {
        CAPTURE (i);
        CHECK (unloads[i] < std::chrono::milliseconds (250));
    }
    CHECK (DuskMultisampleProcessor::synthsBeingFreedForTest() == 0);
    CHECK (DuskMultisampleProcessor::synthFreeingThreadsForTest() == 0);
}
#endif
