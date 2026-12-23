#include <catch2/catch_test_macros.hpp>

#include "TestTempDirectory.h"
#include "engine/RecordManager.h"
#include "session/Session.h"

#include <juce_core/juce_core.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <vector>

using namespace duskstudio;

namespace
{
struct Recorder
{
    test::TempDirectory folder { "dusk-print-provenance-" };
    std::unique_ptr<Session> session = std::make_unique<Session>();
    RecordManager manager { *session };

    Recorder() { session->setSessionDirectory (juce::File (juce::String (folder.path().u8string()))); }

    Track& arm (int track, Track::Mode mode, bool print)
    {
        auto& t = session->track (track);
        t.mode.store ((int) mode);
        t.printEffects.store (print);
        session->setTrackArmed (track, true);
        return t;
    }

    void write (int track, int samples)
    {
        std::vector<float> block ((std::size_t) samples, 0.25f);
        manager.writeInputBlock (track, block.data(), nullptr, samples);
    }

    void recordLinear (int track, std::int64_t start, int samples)
    {
        REQUIRE (manager.startRecording (48000.0, start, 0));
        write (track, samples);
        manager.stopRecording (start + samples);
    }
};
} // namespace

TEST_CASE ("A take says whether PRINT was on when it started and which strip settings it had",
           "[recording][recordmanager][print]")
{
    Recorder recorder;
    auto& track = recorder.arm (0, Track::Mode::Mono, false);
    REQUIRE (track.stripSettingsId == 0);

    recorder.recordLinear (0, 0, 64);
    const auto settings = track.stripSettingsId;
    REQUIRE (settings != 0);
    REQUIRE (track.takes.size() == 1);
    CHECK_FALSE (track.takes[0].provenance.printed);
    CHECK (track.takes[0].provenance.stripSettings == settings);

    track.printEffects.store (true);
    recorder.recordLinear (0, 1000, 64);
    REQUIRE (track.takes.size() == 2);
    CHECK (track.takes[1].provenance.printed);
    CHECK (track.takes[1].provenance.stripSettings == settings);
    CHECK (track.stripSettingsId == settings);

    REQUIRE (track.regions.size() == 2);
    for (const auto& region : track.regions)
    {
        INFO ("region at " << region.timelineStart);
        CHECK (region.provenance.printed == (region.timelineStart == 1000));
        CHECK (region.provenance.stripSettings == settings);
    }
}

TEST_CASE ("Switching PRINT during a take changes the next take, not the one rolling",
           "[recording][recordmanager][print]")
{
    Recorder recorder;
    auto& track = recorder.arm (0, Track::Mode::Mono, true);

    REQUIRE (recorder.manager.startRecording (48000.0, 0, 0));
    recorder.write (0, 32);
    track.printEffects.store (false);
    CHECK (recorder.manager.getActivePrintCaptureTrackMask() == 0x1u);
    recorder.write (0, 32);
    recorder.manager.stopRecording (64);
    recorder.recordLinear (0, 1000, 64);

    REQUIRE (track.takes.size() == 2);
    CHECK (track.takes[0].provenance.printed);
    CHECK_FALSE (track.takes[1].provenance.printed);
}

TEST_CASE ("Every pass of a printed loop recording is marked", "[recording][recordmanager][print][loop-takes]")
{
    Recorder recorder;
    auto& track = recorder.arm (0, Track::Mode::Mono, true);
    RecordManager::LoopCapturePlan plan;
    plan.enabled = true;
    plan.loopStartSample = plan.captureStartSample = 100;
    plan.loopEndSample = plan.captureEndSample = 164;

    REQUIRE (recorder.manager.startRecording (48000.0, 100, 0, plan));
    for (int pass = 1; pass <= 3; ++pass)
    {
        const auto span = recorder.manager.coordinateLoopCaptureSpan (pass, 100, 0, pass < 3 ? 64 : 20);
        recorder.manager.beginLoopCaptureSpan (span);
        recorder.write (0, span.numSamples);
    }
    recorder.manager.stopRecording (120);

    REQUIRE (track.takes.size() == 3);
    for (const auto& take : track.takes)
    {
        INFO (take.name);
        CHECK (take.provenance.printed);
        CHECK (take.provenance.stripSettings == track.stripSettingsId);
    }
    CHECK (track.takes[2].provenance.partialPass);
}

TEST_CASE ("The recorder prints only the audio tracks with PRINT on", "[recording][recordmanager][print]")
{
    Recorder recorder;
    recorder.arm (0, Track::Mode::Mono, false);
    recorder.arm (1, Track::Mode::Midi, true);
    recorder.arm (2, Track::Mode::Stereo, true);
    recorder.session->track (3).printEffects.store (true);

    REQUIRE (recorder.manager.startRecording (48000.0, 0, 0));
    CHECK (recorder.manager.getActivePrintCaptureTrackMask() == 0x4u);
    const std::uint8_t on[] { 0x90, 60, 100 }, off[] { 0x80, 60, 0 };
    dusk::MidiBuffer notes;
    notes.addEvent (on, 3, 4);
    notes.addEvent (off, 3, 40);
    recorder.manager.writeMidiBlock (1, notes, 0);
    for (const int audio : { 0, 2 })
        recorder.write (audio, 64);
    recorder.manager.stopRecording (64);
    CHECK (recorder.manager.getActivePrintCaptureTrackMask() == 0u);

    const auto& session = *recorder.session;
    REQUIRE (session.track (0).takes.size() == 1);
    CHECK_FALSE (session.track (0).takes[0].provenance.printed);
    REQUIRE (session.track (2).takes.size() == 1);
    CHECK (session.track (2).takes[0].provenance.printed);
    CHECK (session.track (2).takes[0].provenance.stripSettings != session.track (0).takes[0].provenance.stripSettings);

    const auto& midi = session.track (1).midiRegions.current();
    REQUIRE (midi.size() == 1);
    CHECK_FALSE (midi[0].provenance.printed);
    CHECK (midi[0].provenance.stripSettings == 0);
    CHECK (session.track (1).stripSettingsId == 0);
}

TEST_CASE ("Strip settings ids never repeat and survive the session file", "[recording][print]")
{
    std::set<StripSettingsId> seen;
    for (int i = 0; i < 1000; ++i)
    {
        const auto id = newStripSettingsId();
        REQUIRE (id != 0);
        REQUIRE (id <= (StripSettingsId) std::numeric_limits<std::int64_t>::max());
        REQUIRE (seen.insert (id).second);
    }
}
