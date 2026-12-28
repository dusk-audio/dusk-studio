#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "TestTempDirectory.h"
#include "engine/hosting/InsertAdapter.h"
#include "engine/lv2/Lv2Bundle.h"
#include "engine/lv2/Lv2Instance.h"
#include "engine/lv2/Lv2StatePaths.h"
#include "engine/lv2/Lv2UiParameterSync.h"

#include <lv2/atom/forge.h>
#include <lv2/core/lv2.h>
#include <lv2/patch/patch.h>
#include <lv2/urid/urid.h>

#include <filesystem>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

namespace
{
namespace fs = std::filesystem;
constexpr const char* kPluginUri = "urn:duskstudio:test:file-state";
constexpr const char* kControlPluginUri = "urn:duskstudio:test:control-state";
constexpr const char* kRefusedPathPluginUri = "urn:duskstudio:test:refused-paths";
constexpr const char* kPayload = "dusk-lv2-file-state-v1";
constexpr const char* kRestorePayload = "dusk-lv2-restore-make-path-v1";

using TempDirectory = duskstudio::test::TempDirectory;

std::string readFile (const fs::path& path)
{
    std::ifstream input (path, std::ios::binary);
    return { std::istreambuf_iterator<char> (input),
             std::istreambuf_iterator<char>() };
}

struct PortValueMutation
{
    std::string symbol;
    std::string replacement;
};

bool replacePortValue (std::vector<uint8_t>& blob, const PortValueMutation& mutation)
{
    std::string state (blob.begin(), blob.end());
    std::string symbolMarker = "lv2:symbol \"";
    symbolMarker.append (mutation.symbol).append ("\"");
    const auto symbolPos = state.find (symbolMarker);
    if (symbolPos == std::string::npos) return false;
    const std::string valueMarker = "pset:value ";
    const auto markerPos = state.find (valueMarker, symbolPos);
    if (markerPos == std::string::npos) return false;
    const auto valueBegin = markerPos + valueMarker.size();
    const auto valueEnd = state.find_first_of (" \t\r\n;]", valueBegin);
    if (valueEnd == std::string::npos) return false;
    state.replace (valueBegin, valueEnd - valueBegin, mutation.replacement);
    blob.assign (state.begin(), state.end());
    return true;
}

const duskstudio::lv2::Lv2Instance::ParamInfo* findParam (
    const duskstudio::lv2::Lv2Instance& instance, const std::string& name)
{
    for (int i = 0; i < instance.paramCount(); ++i)
        if (const auto* param = instance.paramInfo (i);
            param != nullptr && param->name == name)
            return param;
    return nullptr;
}

double paramValue (const duskstudio::lv2::Lv2Instance& instance,
                   const std::string& name)
{
    const auto* param = findParam (instance, name);
    if (param == nullptr)
    {
        std::string message = "missing LV2 parameter: ";
        throw std::runtime_error (message.append (name));
    }
    double value = 0.0;
    if (! instance.getParamValue (param->id, value))
    {
        std::string message = "unreadable LV2 parameter: ";
        throw std::runtime_error (message.append (name));
    }
    return value;
}

void start (duskstudio::lv2::Lv2Instance& instance, const duskstudio::lv2::Lv2Bundle& bundle,
            const fs::path& stateDir, const char* plugin = kPluginUri)
{
    std::string error;
    instance.setStateDirectory (stateDir);
    REQUIRE (instance.create (bundle, plugin, error));
    REQUIRE (instance.activate (48000.0, 32, error));
}

std::vector<uint8_t> saveWithGain (duskstudio::lv2::Lv2Instance& instance, double gain)
{
    const auto* param = findParam (instance, "Gain");
    REQUIRE (param != nullptr);
    instance.setParamValue (param->id, gain);
    std::vector<uint8_t> blob;
    REQUIRE (instance.saveState (blob));
    return blob;
}

// What a plug-in's own editor sends for a file the user picks in it.
void pickInEditor (duskstudio::lv2::Lv2Instance& instance, const fs::path& file)
{
    auto* map = static_cast<LV2_URID_Map*> (static_cast<const LV2_Feature*> (instance.uridMapFeature())->data);
    const auto urid = [map] (const char* uri) { return map->map (map->handle, uri); };
    alignas (8) std::array<std::uint8_t, 4096> message {};
    LV2_Atom_Forge forge;
    lv2_atom_forge_init (&forge, map);
    lv2_atom_forge_set_buffer (&forge, message.data(), message.size());
    LV2_Atom_Forge_Frame frame;
    lv2_atom_forge_object (&forge, &frame, 0, urid (LV2_PATCH__Set));
    lv2_atom_forge_key (&forge, urid (LV2_PATCH__property));
    lv2_atom_forge_urid (&forge, urid ("urn:duskstudio:test:file"));
    lv2_atom_forge_key (&forge, urid (LV2_PATCH__value));
    const auto name = file.u8string();
    REQUIRE (lv2_atom_forge_path (&forge, name.c_str(), (std::uint32_t) name.size()) != 0);
    lv2_atom_forge_pop (&forge, &frame);
    const auto* atom = reinterpret_cast<const LV2_Atom*> (message.data());
    instance.forwardUiAtomEvent (atom, (std::uint32_t) sizeof (LV2_Atom) + atom->size);
}

void requireRestoredAudio (duskstudio::lv2::Lv2Instance& instance)
{
    constexpr int frames = 32;
    duskstudio::hosting::InsertAdapter adapter;
    adapter.prepare (instance.portLayout(), frames);
    std::vector<float> left ((size_t) frames, 0.25f);
    std::vector<float> right ((size_t) frames, -0.5f);
    adapter.process (instance, left.data(), right.data(), frames);
    REQUIRE_THAT (left.front(), Catch::Matchers::WithinAbs (0.25f, 1.0e-7f));
    REQUIRE_THAT (right.front(), Catch::Matchers::WithinAbs (-0.5f, 1.0e-7f));
}
}

TEST_CASE ("LV2 file-backed state survives consecutive save and restore generations",
           "[lv2][state][integration][regression][issue-357][issue-388]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto stateDir = temp.path() / "state";

    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    duskstudio::lv2::Lv2Instance first;
    first.setStateDirectory (stateDir);
    REQUIRE (first.create (bundle, kPluginUri, error));
    REQUIRE (first.activate (48000.0, 32, error));
    std::vector<uint8_t> firstBlob;
    REQUIRE (first.saveState (firstBlob));
    REQUIRE (readFile (stateDir / "cur" / "payload.txt") == kPayload);
    REQUIRE (std::string (firstBlob.begin(), firstBlob.end())
                 .find (stateDir.u8string()) == std::string::npos);

    // What a clone and its undo restore from. A copy that cannot be made is not
    // taken for a state without files.
    using duskstudio::lv2::Lv2Instance;
    const auto clone = temp.path() / "clone", taken = temp.path() / "taken";
    fs::create_directories (clone);
    std::ofstream (taken) << "a file, not a folder";
    auto snapshot = firstBlob;
    std::vector<uint8_t> unknown { 'x' };
    CHECK_FALSE (Lv2Instance::copyStateFiles (stateDir, snapshot, taken));
    CHECK (Lv2Instance::copyStateFiles (temp.path() / "none", snapshot, clone));
    CHECK (Lv2Instance::copyStateFiles (stateDir, unknown, clone));
    CHECK_FALSE (fs::exists (clone / "cur"));
    CHECK (Lv2Instance::copyStateFiles (stateDir, snapshot, clone));
    CHECK (readFile (clone / "cur" / "payload.txt") == kPayload);

    // Simulate a crash after cur/ moved to prev/ with a complete but
    // uncommitted next/. loadState must select the generation matching the
    // session blob before mapPath resolves any file-backed paths.
    fs::rename (stateDir / "cur", stateDir / "prev");
    fs::copy (stateDir / "prev", stateDir / "next", fs::copy_options::recursive);
    std::ofstream (stateDir / "next" / duskstudio::lv2::statepaths::kStateFileName,
                   std::ios::binary | std::ios::trunc) << "uncommitted";
    std::ofstream (stateDir / "next" / duskstudio::lv2::statepaths::kReadyMarkerName,
                   std::ios::binary | std::ios::trunc) << "ready\n";

    duskstudio::lv2::Lv2Instance second;
    second.setStateDirectory (stateDir);
    REQUIRE (second.create (bundle, kPluginUri, error));
    REQUIRE (second.activate (48000.0, 32, error));
    REQUIRE (second.loadState (firstBlob));
    REQUIRE (readFile (stateDir / "cur" / duskstudio::lv2::statepaths::kStateFileName)
             == std::string (firstBlob.begin(), firstBlob.end()));
    REQUIRE (readFile (stateDir / "cur" / "restore" / "payload.txt")
             == kRestorePayload);
    REQUIRE_FALSE (fs::exists (stateDir / "next"));
    requireRestoredAudio (second);

    const auto stateBeforeReactivate = readFile (
        stateDir / "cur" / duskstudio::lv2::statepaths::kStateFileName);
    REQUIRE (second.reactivate (48000.0, 64, error));
    REQUIRE (readFile (stateDir / "cur"
                       / duskstudio::lv2::statepaths::kStateFileName)
             == stateBeforeReactivate);
    REQUIRE_FALSE (fs::exists (stateDir / "prev"));
    requireRestoredAudio (second);

    std::vector<uint8_t> secondBlob;
    REQUIRE (second.saveState (secondBlob));
    REQUIRE (readFile (stateDir / "cur" / "payload.txt") == kPayload);
    REQUIRE (readFile (stateDir / "prev" / "payload.txt") == kPayload);
    REQUIRE (std::string (secondBlob.begin(), secondBlob.end())
                 .find (stateDir.u8string()) == std::string::npos);

    // cur/ is scratch for the restored instance. Lilv's stable copy directory
    // must contain only one preserved copy after another save, instead of
    // duplicating an unchanged sample bank into every generation.
    size_t payloadCopies = 0;
    for (const auto& entry : fs::recursive_directory_iterator (stateDir / "copy"))
        if (entry.is_regular_file() && readFile (entry.path()) == kPayload)
            ++payloadCopies;
    REQUIRE (payloadCopies == 1);
    std::ofstream (stateDir / "copy" / "orphan.bin", std::ios::binary) << "orphan";
    duskstudio::lv2::statepaths::pruneUnreferencedSharedFiles (stateDir);
    REQUIRE_FALSE (fs::exists (stateDir / "copy" / "orphan.bin"));
    REQUIRE (readFile (stateDir / "cur" / "payload.txt") == kPayload);

    const auto relocatedStateDir = temp.path() / "relocated-state";
    fs::copy (stateDir, relocatedStateDir,
              fs::copy_options::recursive | fs::copy_options::copy_symlinks);
    first.deactivate();
    second.deactivate();
    fs::remove_all (stateDir);

    duskstudio::lv2::Lv2Instance third;
    third.setStateDirectory (relocatedStateDir);
    REQUIRE (third.create (bundle, kPluginUri, error));
    REQUIRE (third.activate (48000.0, 32, error));
    REQUIRE (third.loadState (secondBlob));
    REQUIRE (readFile (relocatedStateDir / "cur" / "restore" / "payload.txt")
             == kRestorePayload);
    requireRestoredAudio (third);
}

TEST_CASE ("LV2 file-backed save replaces an incomplete staging generation",
           "[lv2][state][integration][regression][issue-357]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto stateDir = temp.path() / "state";
    fs::create_directories (stateDir / "next");
    std::ofstream (stateDir / "next" / "recovery.bin", std::ios::binary)
        << "recoverable";

    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    duskstudio::lv2::Lv2Instance instance;
    instance.setStateDirectory (stateDir);
    REQUIRE (instance.create (bundle, kPluginUri, error));
    REQUIRE (instance.activate (48000.0, 32, error));
    REQUIRE_FALSE (instance.loadState ({}));
    std::vector<uint8_t> blob { 1 };
    REQUIRE (instance.saveState (blob));
    REQUIRE_FALSE (blob.empty());
    REQUIRE_FALSE (fs::exists (stateDir / "cur" / "recovery.bin"));
    REQUIRE (readFile (stateDir / "cur" / "payload.txt") == kPayload);
}

TEST_CASE ("LV2 restore takes the generation an interrupted rotation set aside and keeps the newer ones",
           "[lv2][state][integration][regression][issue-357][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto stateDir = temp.path() / "state";

    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    duskstudio::lv2::Lv2Instance source;
    source.setStateDirectory (stateDir);
    REQUIRE (source.create (bundle, kPluginUri, error));
    REQUIRE (source.activate (48000.0, 32, error));
    std::vector<uint8_t> carriedBlob;
    REQUIRE (source.saveState (carriedBlob));

    // Only prev.old matches the carried session blob, with a newer cur/ and
    // prev/ both present.
    fs::copy (stateDir / "cur", stateDir / "prev.old", fs::copy_options::recursive);
    fs::copy (stateDir / "cur", stateDir / "prev", fs::copy_options::recursive);
    std::ofstream (stateDir / "cur" / duskstudio::lv2::statepaths::kStateFileName,
                   std::ios::binary | std::ios::trunc) << "new current";
    std::ofstream (stateDir / "prev" / duskstudio::lv2::statepaths::kStateFileName,
                   std::ios::binary | std::ios::trunc) << "new previous";

    duskstudio::lv2::Lv2Instance restored;
    restored.setStateDirectory (stateDir);
    REQUIRE (restored.create (bundle, kPluginUri, error));
    REQUIRE (restored.activate (48000.0, 32, error));
    REQUIRE (restored.loadState (carriedBlob));
    REQUIRE (restored.missingStateFiles().empty());
    requireRestoredAudio (restored);

    std::vector<uint8_t> replacement;
    REQUIRE (restored.saveState (replacement));
    REQUIRE_FALSE (fs::exists (stateDir / "next"));
    for (const auto* newer : { "new current", "new previous" })
    {
        INFO (newer);
        std::error_code ec;
        REQUIRE (duskstudio::lv2::statepaths::recoverGeneration (stateDir, newer, ec));
        REQUIRE (readFile (stateDir / "cur" / "payload.txt") == kPayload);
    }
}

TEST_CASE ("LV2 state from any earlier save restores with its settings and files",
           "[lv2][state][integration][regression][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto stateDir = temp.path() / "state";
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    static constexpr double gains[] { 0.125, 0.25, 0.5, 0.75 };
    std::vector<std::vector<uint8_t>> saves;
    duskstudio::lv2::Lv2Instance source;
    start (source, bundle, stateDir);
    for (const double gain : gains) saves.push_back (saveWithGain (source, gain));
    source.deactivate();

    // Oldest first, each saved again the way opening a backup does, then the
    // newest: the walk of a user who looks for the right backup.
    for (const std::size_t save : { 0u, 2u, 1u, 3u, 0u })
    {
        INFO ("save " << save);
        duskstudio::lv2::Lv2Instance restored;
        start (restored, bundle, stateDir);
        REQUIRE (restored.loadState (saves[save]));
        CHECK (restored.missingStateFiles().empty());
        CHECK_THAT (paramValue (restored, "Gain"), Catch::Matchers::WithinAbs (gains[save], 1.0e-6));
        requireRestoredAudio (restored);
        std::vector<uint8_t> again;
        REQUIRE (restored.saveState (again));
    }
}

TEST_CASE ("LV2 state whose files are gone restores its settings and names the files",
           "[lv2][state][integration][regression][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto stateDir = temp.path() / "state";
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    duskstudio::lv2::Lv2Instance source;
    start (source, bundle, stateDir);
    const auto older = saveWithGain (source, 0.5);
    const auto external = fs::canonical (temp.path()) / "samples" / "hall.wav";
    std::vector<std::string> expected { "payload.txt" };

    SECTION ("the whole state folder is gone")
    {
        source.deactivate();
        fs::remove_all (stateDir);
    }
    SECTION ("only the older generation is gone, and the current one has a file of that name")
    {
        (void) saveWithGain (source, 0.75);
        source.deactivate();
        fs::remove_all (stateDir / "prev");
    }
    SECTION ("the file is gone from the generation")
    {
        source.deactivate();
        fs::remove (stateDir / "cur" / "payload.txt");
    }
    SECTION ("the file was the user's own, and is gone from where it was")
    {
        source.deactivate();
        fs::create_directories (stateDir / "link");
        fs::create_symlink (external, stateDir / "link" / "hall.wav");
        fs::remove (stateDir / "cur" / "payload.txt");
        fs::create_symlink ("../link/hall.wav", stateDir / "cur" / "payload.txt");
        expected = { external.u8string() };
    }

    std::vector<uint8_t> saved;
    {
        duskstudio::lv2::Lv2Instance restored;
        start (restored, bundle, stateDir);
        REQUIRE (restored.loadState (older));
        CHECK (restored.missingStateFiles() == expected);
        CHECK_THAT (paramValue (restored, "Gain"), Catch::Matchers::WithinAbs (0.5, 1.0e-6));

        // Opening a backup saves the session at once.
        REQUIRE (restored.saveState (saved));
    }

    const auto reopen = [&] (const std::vector<std::string>& missing)
    {
        duskstudio::lv2::Lv2Instance reopened;
        start (reopened, bundle, stateDir);
        REQUIRE (reopened.loadState (saved));
        CHECK (reopened.missingStateFiles() == missing);
        CHECK_THAT (paramValue (reopened, "Gain"), Catch::Matchers::WithinAbs (0.5, 1.0e-6));
        if (missing.empty()) requireRestoredAudio (reopened);
    };
    reopen (expected);

    // The user's own file is found again once it is back, on a drive that was
    // not plugged in for example, though the session was saved without it.
    if (expected.front() == external.u8string())
    {
        fs::create_directories (external.parent_path());
        std::ofstream (external, std::ios::binary) << kPayload;
        reopen ({});

        // The plug-in reads it again when it is started again, for a render or
        // another sample rate, and it can have gone by then.
        duskstudio::lv2::Lv2Instance running;
        start (running, bundle, stateDir);
        REQUIRE (running.loadState (saved));
        fs::remove (external);
        REQUIRE (running.reactivate (44100.0, 64, error));
        CHECK (running.missingStateFiles() == expected);
        CHECK_THAT (paramValue (running, "Gain"), Catch::Matchers::WithinAbs (0.5, 1.0e-6));

        std::ofstream (external, std::ios::binary) << kPayload;
        REQUIRE (running.reactivate (48000.0, 64, error));
        CHECK (running.missingStateFiles().empty());
        requireRestoredAudio (running);

        // One that was missing and has been put back can go again before that, which
        // has to show as well.
        for (const bool picked : { false, true })
        {
            INFO ((picked ? "picked in the editor" : "there when the session is saved"));
            fs::remove (external);
            duskstudio::lv2::Lv2Instance back;
            start (back, bundle, stateDir);
            REQUIRE (back.loadState (saved));
            REQUIRE (back.missingStateFiles() == expected);
            std::ofstream (external, std::ios::binary) << kPayload;
            CHECK (back.missingStateFiles() == expected);
            if (picked) pickInEditor (back, external);
            else REQUIRE (back.saveState (saved));
            CHECK (back.missingStateFiles().empty());
        }
    }
}

// A render stops over a file that has gone since, which it tells by the name.
TEST_CASE ("LV2 state file that is missing keeps its name wherever the session goes",
           "[lv2][state][integration][regression]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto slot = fs::path ("state") / "lv2" / "track01";
    const auto original = temp.path() / "original";
    const auto session = temp.path() / "session";
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    std::vector<uint8_t> saved;
    {
        duskstudio::lv2::Lv2Instance source;
        start (source, bundle, original / slot);
        saved = saveWithGain (source, 0.25);
    }
    fs::remove (original / slot / "cur" / "payload.txt");
    fs::create_directories (session);

    auto opened = original;
    SECTION ("in its own folder") {}
    SECTION ("in another session's, reached by a link")
    {
        std::ofstream (original / "session.json") << "{}";
        fs::create_directory_symlink (original / "state", session / "state");
        opened = session;
    }

    const std::vector<std::string> missing { "payload.txt" };
    duskstudio::lv2::Lv2Instance restored;
    start (restored, bundle, opened / slot);
    REQUIRE (restored.loadState (saved));
    CHECK (restored.missingStateFiles() == missing);
    REQUIRE (restored.reactivate (44100.0, 64, error));
    CHECK (restored.missingStateFiles() == missing);

    // What Save As does.
    restored.setStateDirectory (temp.path() / "own" / slot);
    REQUIRE (restored.saveState (saved));
    REQUIRE (restored.reactivate (48000.0, 64, error));
    CHECK (restored.missingStateFiles() == missing);
}

namespace
{
// Every entry below a folder by its path there, a link with its target and a file with its bytes.
std::vector<std::string> contentsOf (const fs::path& folder)
{
    std::vector<std::string> contents;
    for (const auto& entry : fs::recursive_directory_iterator (folder))
    {
        auto line = entry.path().lexically_relative (folder).generic_u8string();
        if (entry.is_symlink()) line += " -> " + fs::read_symlink (entry.path()).u8string();
        else if (! entry.is_directory()) line += " = " + readFile (entry.path());
        contents.push_back (std::move (line));
    }
    std::sort (contents.begin(), contents.end());
    return contents;
}

// The state a session saved, restored after everything else it could have been linked to is gone.
void requireRestoresAlone (const duskstudio::lv2::Lv2Bundle& bundle, const fs::path& stateDir,
                           const std::vector<uint8_t>& state, double gain)
{
    duskstudio::lv2::Lv2Instance reopened;
    start (reopened, bundle, stateDir);
    REQUIRE (reopened.loadState (state));
    CHECK (reopened.missingStateFiles().empty());
    CHECK_THAT (paramValue (reopened, "Gain"), Catch::Matchers::WithinAbs (gain, 1.0e-6));
    requireRestoredAudio (reopened);
}
} // namespace

TEST_CASE ("LV2 state in another session's folder restores without changing anything there",
           "[lv2][state][integration][regression]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto slot = fs::path ("state") / "lv2" / "track01";
    const auto other = temp.path() / "other";
    const auto session = temp.path() / "session";
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    std::vector<uint8_t> older;
    {
        duskstudio::lv2::Lv2Instance source;
        start (source, bundle, other / slot);
        older = saveWithGain (source, 0.25);
        (void) saveWithGain (source, 0.5);
    }
    std::ofstream (other / "session.json") << "{}";
    fs::create_directories (other / slot / "next");
    std::ofstream (other / slot / "next" / "recording.txt") << "being saved";
    fs::create_directories (session);
    fs::create_directory_symlink (other / "state", session / "state");
    const auto before = contentsOf (other);

    std::vector<uint8_t> saved;
    {
        duskstudio::lv2::Lv2Instance restored;
        start (restored, bundle, session / slot);
        REQUIRE (restored.loadState (older));
        CHECK (restored.missingStateFiles().empty());
        CHECK_THAT (paramValue (restored, "Gain"), Catch::Matchers::WithinAbs (0.25, 1.0e-6));
        requireRestoredAudio (restored);
        REQUIRE (restored.reactivate (44100.0, 64, error));
        requireRestoredAudio (restored);
        CHECK_FALSE (restored.saveState (saved));
        CHECK (contentsOf (other) == before);

        // What Save As does, and the save after it.
        restored.setStateDirectory (temp.path() / "own" / slot);
        REQUIRE (restored.saveState (saved));
        REQUIRE (restored.saveState (saved));
        CHECK (contentsOf (other) == before);
    }
    fs::remove_all (other);
    requireRestoresAlone (bundle, temp.path() / "own" / slot, saved, 0.25);
}

TEST_CASE ("LV2 state saved into a new folder needs nothing in the one before",
           "[lv2][state][integration][regression]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto slot = fs::path ("state") / "lv2" / "track01";
    const auto original = temp.path() / "original";
    const auto own = temp.path() / "own";
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    // A file the plug-in wrote is in cur/ after one save, and in lilv's store
    // after a save by an instance that restored it.
    std::vector<uint8_t> saved;
    {
        duskstudio::lv2::Lv2Instance source;
        start (source, bundle, original / slot);
        saved = saveWithGain (source, 0.25);
    }
    SECTION ("the file is in the generation") {}
    SECTION ("the file is in the store")
    {
        duskstudio::lv2::Lv2Instance again;
        start (again, bundle, original / slot);
        REQUIRE (again.loadState (saved));
        saved = saveWithGain (again, 0.25);
        REQUIRE (fs::is_symlink (original / slot / "cur" / "payload.txt"));
    }

    duskstudio::lv2::Lv2Instance moved;
    start (moved, bundle, original / slot);
    REQUIRE (moved.loadState (saved));
    moved.setStateDirectory (own / slot);
    (void) saveWithGain (moved, 0.5);
    const auto copies = contentsOf (own / slot / "copy");
    saved = saveWithGain (moved, 0.75);
    CHECK (contentsOf (own / slot / "copy") == copies);

    SECTION ("the folder before goes once the session is closed")
    {
        fs::remove_all (original);
    }
    SECTION ("the folder before goes while the session is open")
    {
        fs::remove_all (original);
        for (int save = 0; save < 3; ++save) saved = saveWithGain (moved, 0.75);
    }
    moved.deactivate();
    requireRestoresAlone (bundle, own / slot, saved, 0.75);
}

TEST_CASE ("LV2 state has the file a restored plug-in keeps after any number of saves",
           "[lv2][state][integration][regression]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto stateDir = temp.path() / "state" / "lv2" / "track01";
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));
    std::vector<uint8_t> state;
    const auto reopen = [&] (int saves)
    {
        duskstudio::lv2::Lv2Instance instance;
        start (instance, bundle, stateDir);
        REQUIRE (instance.loadState (state));
        REQUIRE (instance.missingStateFiles().empty());
        requireRestoredAudio (instance);
        for (int save = 0; save < saves; ++save) state = saveWithGain (instance, 0.25);
    };
    const auto record = [&]
    {
        duskstudio::lv2::Lv2Instance instance;
        start (instance, bundle, stateDir);
        state = saveWithGain (instance, 0.25);
    };

    record();
    SECTION ("a file it wrote") {}
    SECTION ("a file it wrote again, beside the one of an earlier save")
    {
        reopen (1);
        // The same size and another time, by which lilv takes it for a new one.
        fs::last_write_time (stateDir / "copy" / "payload.txt",
                             fs::file_time_type::clock::now() - std::chrono::hours (1));
        record();
    }
    SECTION ("a file whose name in the store has a number for an extension")
    {
        reopen (1);
        fs::rename (stateDir / "copy" / "payload.txt", stateDir / "copy" / "payload.txt.2");
        fs::remove (stateDir / "cur" / "payload.txt");
        fs::create_symlink ("../copy/payload.txt.2", stateDir / "cur" / "payload.txt");
    }
    SECTION ("two files of one name from different folders, saved in changing order")
    {
        std::ofstream (stateDir / "cur" / "payload.txt", std::ios::binary) << "dusk-lv2-two-samples";
        for (const auto& [folder, contents] : { std::pair { "A", "bank A" }, std::pair { "B", "bank B" } })
        {
            fs::create_directories (stateDir / "cur" / folder);
            std::ofstream (stateDir / "cur" / folder / "sample.wav", std::ios::binary) << contents;
        }
    }

    reopen (4);
    const auto once = contentsOf (stateDir / "copy");
    reopen (3);
    CHECK (contentsOf (stateDir / "copy") == once);
    for (const auto& file : fs::directory_iterator (stateDir / "copy"))
        CHECK ((file.is_directory() || file.path().extension() == ".txt" || file.path().extension() == ".wav"));
    reopen (0);
}

TEST_CASE ("LV2 state of a duplicated track needs nothing in the first one's folder",
           "[lv2][state][integration][regression]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto slots = temp.path() / "state" / "lv2";
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));
    std::vector<uint8_t> state;
    {
        duskstudio::lv2::Lv2Instance source;
        start (source, bundle, slots / "track01");
        state = saveWithGain (source, 0.25);
    }

    duskstudio::lv2::Lv2Instance first, second;
    start (first, bundle, slots / "track01");
    REQUIRE (first.loadState (state));
    // Without a folder the state names the file where the first track has it.
    first.setStateDirectory ({});
    REQUIRE (first.saveState (state));
    first.setStateDirectory (slots / "track01");
    start (second, bundle, slots / "track02");
    REQUIRE (second.loadState (state));

    SECTION ("the first one keeps its file") {}
    SECTION ("the first one has another file of that name by the next save")
    {
        std::ofstream (slots / "track01" / "cur" / "payload.txt", std::ios::binary) << "another take";
    }
    std::vector<uint8_t> saved;
    REQUIRE (first.saveState (saved));
    REQUIRE (second.saveState (saved));
    first.deactivate();
    second.deactivate();
    fs::remove_all (slots / "track01");
    requireRestoresAlone (bundle, slots / "track02", saved, 0.25);
}

TEST_CASE ("LV2 state whose file cannot be copied out of another slot's folder is refused",
           "[lv2][state][integration][regression]")
{
    if (::geteuid() == 0) SKIP ("root reads a file whatever its permissions are");
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto slots = temp.path() / "state" / "lv2";
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));
    duskstudio::lv2::Lv2Instance first, second;
    start (first, bundle, slots / "track01");
    auto state = saveWithGain (first, 0.25);
    REQUIRE (first.loadState (state));
    first.setStateDirectory ({});
    REQUIRE (first.saveState (state));

    const auto file = slots / "track01" / "cur" / "payload.txt";
    fs::permissions (file, fs::perms::none);
    start (second, bundle, slots / "track02");
    CHECK_FALSE (second.loadState (state));
    std::vector<uint8_t> saved;
    CHECK_FALSE (second.saveState (saved));

    fs::permissions (file, fs::perms::owner_all);
    REQUIRE (second.loadState (state));
    requireRestoredAudio (second);
    CHECK (second.saveState (saved));
}

TEST_CASE ("LV2 restore hands out the user's own file by its own path",
           "[lv2][state][integration][regression]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto stateDir = temp.path() / "state";
    const auto file = stateDir / "cur" / "payload.txt";
    const auto samples = temp.path() / "samples";
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));
    std::vector<uint8_t> state;
    {
        duskstudio::lv2::Lv2Instance source;
        start (source, bundle, stateDir);
        state = saveWithGain (source, 0.25);
    }
    fs::create_directories (samples);
    std::ofstream (samples / "kick.wav", std::ios::binary) << kPayload;
    std::ofstream (samples / "other.wav", std::ios::binary) << "another sample";
    fs::remove (file);
    fs::create_symlink (samples / "kick.wav", file);

    duskstudio::lv2::Lv2Instance restored;
    start (restored, bundle, stateDir);
    REQUIRE (restored.loadState (state));
    // As a save does that names another of the plug-in's files so.
    fs::remove (file);
    fs::create_symlink (samples / "other.wav", file);
    std::vector<uint8_t> saved;
    REQUIRE (restored.saveState (saved));
    restored.deactivate();
    requireRestoresAlone (bundle, stateDir, saved, 0.25);
}

TEST_CASE ("LV2 state without files restores whatever the state folder holds",
           "[lv2][state][integration][regression][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto stateDir = temp.path() / "state";
    const auto stateFile = stateDir / "cur" / duskstudio::lv2::statepaths::kStateFileName;
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    duskstudio::lv2::Lv2Instance source;
    start (source, bundle, stateDir, kControlPluginUri);
    const auto older = saveWithGain (source, 0.5);
    for (const double gain : { 0.625, 0.75, 0.875 }) (void) saveWithGain (source, gain);
    source.deactivate();

    SECTION ("three newer saves") {}
    SECTION ("nothing, because the folder is gone") { fs::remove_all (stateDir); }
    SECTION ("a generation that cannot be read")
    {
        fs::remove (stateFile);
        fs::create_directories (stateFile);
    }

    duskstudio::lv2::Lv2Instance restored;
    start (restored, bundle, stateDir, kControlPluginUri);
    REQUIRE (restored.loadState (older));
    CHECK (restored.missingStateFiles().empty());
    CHECK_THAT (paramValue (restored, "Gain"), Catch::Matchers::WithinAbs (0.5, 1.0e-6));
}

TEST_CASE ("LV2 restore leaves cur alone when its state.ttl cannot be read",
           "[lv2][state][integration][regression]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto stateDir = temp.path() / "state";
    const auto cur = stateDir / "cur";
    const auto stateFile = cur / duskstudio::lv2::statepaths::kStateFileName;

    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    duskstudio::lv2::Lv2Instance source;
    source.setStateDirectory (stateDir);
    REQUIRE (source.create (bundle, kPluginUri, error));
    REQUIRE (source.activate (48000.0, 32, error));
    std::vector<uint8_t> blob;
    REQUIRE (source.saveState (blob));
    source.deactivate();

    SECTION ("a directory in its place")
    {
        fs::remove (stateFile);
        fs::create_directories (stateFile / "inside");
    }

    SECTION ("a file without read permission")
    {
        fs::permissions (stateFile, fs::perms::none);
        if (std::ifstream (stateFile, std::ios::binary).is_open())
        {
            fs::permissions (stateFile, fs::perms::owner_read | fs::perms::owner_write);
            SKIP ("this user reads files without read permission");
        }
    }

    const auto snapshot = [&cur]
    {
        std::vector<std::pair<std::string, fs::file_type>> entries;
        for (const auto& entry : fs::recursive_directory_iterator (cur))
            entries.emplace_back (entry.path().lexically_relative (cur).generic_string(),
                                  entry.symlink_status().type());
        std::sort (entries.begin(), entries.end());
        return entries;
    };
    const auto before = snapshot();
    const auto stateFileType = fs::symlink_status (stateFile).type();
    const auto stateFileTime = fs::last_write_time (stateFile);

    duskstudio::lv2::Lv2Instance restored;
    restored.setStateDirectory (stateDir);
    REQUIRE (restored.create (bundle, kPluginUri, error));
    REQUIRE (restored.activate (48000.0, 32, error));
    REQUIRE_FALSE (restored.loadState (blob));
    std::vector<uint8_t> replacement { 1, 2, 3 };
    REQUIRE_FALSE (restored.saveState (replacement));
    REQUIRE (replacement.empty());

    CHECK (snapshot() == before);
    CHECK (fs::symlink_status (stateFile).type() == stateFileType);
    // libc++ uses a 128-bit file clock that Catch2 cannot stringify.
    CHECK ((fs::last_write_time (stateFile) == stateFileTime));
    fs::permissions (stateFile, fs::perms::owner_all);
}

TEST_CASE ("LV2 patch parameters are exposed in a stable order",
           "[lv2][params][regression][issue-355]")
{
    // Parameter INDEX is the identity MIDI bindings persist, so it has to mean
    // the same parameter on the next launch. lilv defines no iteration order for
    // the property collection, and the fixture declares its two properties in the
    // reverse of their URI order to catch a host that just takes what it is given.
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    duskstudio::lv2::Lv2Instance instance;
    REQUIRE (instance.create (bundle, kPluginUri, error));
    REQUIRE (instance.activate (48000.0, 32, error));

    std::vector<std::string> names;
    for (int i = 0; i < instance.paramCount(); ++i)
        if (const auto* p = instance.paramInfo (i); p != nullptr && p->isPatchProperty)
            names.push_back (p->name);

    auto sorted = names;
    std::sort (sorted.begin(), sorted.end());
    REQUIRE (names.size() == 12);
    REQUIRE (names == sorted);
}

TEST_CASE ("LV2 control-state restore rejects or normalizes corrupt values",
           "[lv2][state][regression][issue-387]")
{
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    duskstudio::lv2::Lv2Instance source;
    REQUIRE (source.create (bundle, kControlPluginUri, error));
    REQUIRE (source.activate (48000.0, 32, error));
    std::vector<uint8_t> cleanState;
    REQUIRE (source.saveState (cleanState));

    SECTION ("finite bounded values clamp and discrete ports normalize")
    {
        auto corruptState = cleanState;
        REQUIRE (replacePortValue (corruptState, { "gain", "\"1e100\"^^xsd:double" }));
        REQUIRE (replacePortValue (corruptState, { "toggle", "\"0.25\"^^xsd:float" }));
        REQUIRE (replacePortValue (corruptState, { "integer", "\"3.6\"^^xsd:float" }));
        REQUIRE (replacePortValue (corruptState, { "enumeration", "\"3.6\"^^xsd:float" }));

        duskstudio::lv2::Lv2Instance restored;
        REQUIRE (restored.create (bundle, kControlPluginUri, error));
        REQUIRE (restored.activate (48000.0, 32, error));
        REQUIRE (restored.loadState (corruptState));
        CHECK_THAT (paramValue (restored, "Gain"),
                    Catch::Matchers::WithinAbs (1.0, 1.0e-7));
        CHECK_THAT (paramValue (restored, "Toggle"),
                    Catch::Matchers::WithinAbs (1.0, 1.0e-7));
        CHECK_THAT (paramValue (restored, "Integer"),
                    Catch::Matchers::WithinAbs (4.0, 1.0e-7));
        CHECK_THAT (paramValue (restored, "Enumeration"),
                    Catch::Matchers::WithinAbs (4.0, 1.0e-7));
    }

    SECTION ("finite unbounded values survive save and restore")
    {
        const auto* unbounded = findParam (source, "Unbounded");
        REQUIRE (unbounded != nullptr);
        source.setParamValue (unbounded->id, 0.75);
        std::vector<uint8_t> unboundedState;
        REQUIRE (source.saveState (unboundedState));

        duskstudio::lv2::Lv2Instance restored;
        REQUIRE (restored.create (bundle, kControlPluginUri, error));
        REQUIRE (restored.activate (48000.0, 32, error));
        REQUIRE (restored.loadState (unboundedState));
        CHECK_THAT (paramValue (restored, "Unbounded"),
                    Catch::Matchers::WithinAbs (0.75, 1.0e-7));
    }

    SECTION ("NaN and infinity cannot publish a non-finite or out-of-range value")
    {
        duskstudio::lv2::Lv2Instance restored;
        REQUIRE (restored.create (bundle, kControlPluginUri, error));
        REQUIRE (restored.activate (48000.0, 32, error));
        const auto* gain = findParam (restored, "Gain");
        REQUIRE (gain != nullptr);
        restored.setParamValue (gain->id, 0.75);

        auto nanState = cleanState;
        REQUIRE (replacePortValue (nanState, { "gain", "\"NaN\"^^xsd:float" }));
        REQUIRE (restored.loadState (nanState));
        const double afterNan = paramValue (restored, "Gain");
        CHECK (std::isfinite (afterNan));
        CHECK (afterNan >= 0.0);
        CHECK (afterNan <= 1.0);

        auto infinityState = cleanState;
        REQUIRE (replacePortValue (infinityState, { "gain", "\"INF\"^^xsd:float" }));
        REQUIRE (restored.loadState (infinityState));
        const double afterInfinity = paramValue (restored, "Gain");
        CHECK (std::isfinite (afterInfinity));
        CHECK (afterInfinity >= 0.0);
        CHECK (afterInfinity <= 1.0);
    }
}

TEST_CASE ("LV2 editor events carry current control and patch values",
           "[lv2][editor][regression][issue-355]")
{
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    duskstudio::lv2::Lv2Instance instance;
    REQUIRE (instance.create (bundle, kPluginUri, error));
    REQUIRE (instance.activate (48000.0, 32, error));
    REQUIRE (instance.uiParameterEventCount() == instance.paramCount());

    int controlIndex = -1;
    int patchIndex = -1;
    for (int i = 0; i < instance.paramCount(); ++i)
    {
        const auto* param = instance.paramInfo (i);
        if (param != nullptr && param->isPatchProperty)
            patchIndex = i;
        else if (param != nullptr)
            controlIndex = i;
    }
    REQUIRE (controlIndex >= 0);
    REQUIRE (patchIndex >= 0);

    const auto* control = instance.paramInfo (controlIndex);
    instance.setParamValue (control->id, 0.75);
    duskstudio::lv2::Lv2Instance::UiParameterEvent event;
    REQUIRE (instance.currentUiParameterEvent (controlIndex, event));
    REQUIRE (event.portIndex == control->id);
    REQUIRE (event.protocol == 0);
    REQUIRE (event.sizeBytes == sizeof (float));
    float controlValue = 0.0f;
    std::memcpy (&controlValue, event.data.data(), sizeof (controlValue));
    REQUIRE_THAT (controlValue, Catch::Matchers::WithinAbs (0.75f, 1.0e-7f));

    const auto* patch = instance.paramInfo (patchIndex);
    instance.setParamValue (patch->id, 0.625);
    REQUIRE (instance.currentUiParameterEvent (patchIndex, event));
    REQUIRE (event.portIndex == 6);
    REQUIRE (event.protocol == instance.uiEventTransferUrid());
    REQUIRE (event.sizeBytes > sizeof (float));
    REQUIRE_THAT (event.value, Catch::Matchers::WithinAbs (0.625f, 1.0e-7f));

    duskstudio::lv2::Lv2UiParameterSync sync;
    std::vector<duskstudio::lv2::Lv2Instance::UiParameterEvent> sent;
    auto capture = [&sent] (const auto& uiEvent) { sent.push_back (uiEvent); };

    sync.sendCurrentValues (instance, true, capture);
    REQUIRE (sent.size() == (size_t) instance.uiParameterEventCount());
    sent.clear();
    sync.sendCurrentValues (instance, false, capture);
    REQUIRE (sent.empty());

    instance.setParamValue (control->id, 0.5);
    sync.sendCurrentValues (instance, false, capture);
    REQUIRE (sent.size() == 1);
    REQUIRE (sent.front().portIndex == control->id);
    sent.clear();

    instance.setParamValue (patch->id, 0.375);
    sync.sendCurrentValues (instance, false, capture);
    REQUIRE (sent.size() == 1);
    REQUIRE (sent.front().protocol == instance.uiEventTransferUrid());
}

TEST_CASE ("LV2 refused state paths stay inside the state root and fail the restore",
           "[lv2][state][integration][regression][issue-458]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto stateDir = temp.path() / "state";
    const auto canonicalState =
        duskstudio::lv2::statepaths::normalizeStateDirectory (stateDir);

    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    duskstudio::lv2::Lv2Instance source;
    source.setStateDirectory (stateDir);
    REQUIRE (source.create (bundle, kRefusedPathPluginUri, error));
    REQUIRE (source.activate (48000.0, 32, error));
    std::vector<uint8_t> blob;
    REQUIRE (source.saveState (blob));

    duskstudio::lv2::Lv2Instance restored;
    restored.setStateDirectory (stateDir);
    REQUIRE (restored.create (bundle, kRefusedPathPluginUri, error));
    REQUIRE (restored.activate (48000.0, 32, error));
    REQUIRE_FALSE (restored.loadState (blob));

    std::ifstream report (stateDir / "cur" / "probe" / "refusals.txt");
    std::vector<std::string> refused;
    for (std::string line; std::getline (report, line);) refused.push_back (line);
    REQUIRE (refused.size() == 4);
    for (const auto& path : refused)
    {
        INFO ("refused path: " << path);
        REQUIRE (fs::path (path).is_absolute());
        REQUIRE (duskstudio::lv2::statepaths::isWithin (canonicalState, fs::path (path)));
        REQUIRE_FALSE (fs::exists (fs::path (path)));
    }

    // A refused restore left the instance at its defaults, so it must not be
    // able to publish those over the generation the session still carries.
    std::vector<uint8_t> replacement { 1, 2, 3 };
    REQUIRE_FALSE (restored.saveState (replacement));
}

TEST_CASE ("LV2 blob-only restore resolves file paths inside cur",
           "[lv2][state][integration][regression][issue-458]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto stateDir = temp.path() / "state";

    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));

    duskstudio::lv2::Lv2Instance source;
    source.setStateDirectory (stateDir);
    REQUIRE (source.create (bundle, kPluginUri, error));
    REQUIRE (source.activate (48000.0, 32, error));
    std::vector<uint8_t> blob;
    REQUIRE (source.saveState (blob));
    source.deactivate();

    // A session from before generation management: the plugin's files sit in
    // cur/, the blob is the only manifest and no generation matches its bytes.
    const auto legacyDir = temp.path() / "legacy";
    fs::create_directories (legacyDir / "cur");
    fs::copy_file (stateDir / "cur" / "payload.txt", legacyDir / "cur" / "payload.txt");

    duskstudio::lv2::Lv2Instance restored;
    restored.setStateDirectory (legacyDir);
    REQUIRE (restored.create (bundle, kPluginUri, error));
    REQUIRE (restored.activate (48000.0, 32, error));
    REQUIRE (restored.loadState (blob));

    // Adopted into cur/, so lilv parses it with a state directory of its own and
    // the blob's relative paths cannot resolve anywhere else.
    REQUIRE (readFile (legacyDir / "cur" / duskstudio::lv2::statepaths::kStateFileName)
             == std::string (blob.begin(), blob.end()));
    REQUIRE (readFile (legacyDir / "cur" / "restore" / "payload.txt") == kRestorePayload);
    requireRestoredAudio (restored);
}

TEST_CASE ("An offline LV2 clone uses its own file even when both tracks saved the same name",
           "[lv2][state][integration][regression]")
{
    TempDirectory temp ("dusk-lv2-file-state-integration-");
    const auto slots = temp.path() / "state" / "lv2";
    const auto source = slots / "track01", target = slots / "track02";
    duskstudio::lv2::Lv2Bundle bundle;
    std::string error;
    REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));
    std::vector<uint8_t> state, previous;
    for (const auto& slot : { source, target })
    {
        std::vector<uint8_t> first;
        {
            duskstudio::lv2::Lv2Instance fresh;
            start (fresh, bundle, slot);
            first = saveWithGain (fresh, 0.25);
        }
        duskstudio::lv2::Lv2Instance again;
        start (again, bundle, slot);
        REQUIRE (again.loadState (first));
        if (slot == target)
            std::ofstream (slot / "cur" / "payload.txt", std::ios::binary) << "another take";
        auto saved = saveWithGain (again, 0.25);
        if (slot == source) state = saved;
        else previous = saved;
    }
    SECTION ("the slots each have a copy store") {}
    SECTION ("the state predates file stamps")
    {
        using namespace duskstudio::lv2::statepaths;
        REQUIRE (stampedWithFiles (readFile (source / "cur" / kStateFileName)));
        state.resize (state.size() - kFilesStampSize);
        fs::resize_file (source / "cur" / kStateFileName, state.size());
    }
    const auto copy = temp.path() / "snapshot";
    REQUIRE (duskstudio::lv2::Lv2Instance::copyStateFiles (source, state, copy));
    REQUIRE (state != previous);
    REQUIRE (readFile (copy / "cur/payload.txt") == kPayload);
    REQUIRE (readFile (target / "cur/payload.txt") == "another take");
    REQUIRE (duskstudio::lv2::Lv2Instance::keepStateFiles (copy, target));
    auto duplicate = state;
    REQUIRE (duskstudio::lv2::Lv2Instance::copyStateFiles (target, duplicate, temp.path() / "second"));
    CHECK (duplicate == state);
    duskstudio::lv2::Lv2Instance cloned;
    start (cloned, bundle, target);
    const bool restored = cloned.loadState (state);
    CHECK (readFile (target / "cur/payload.txt") == kPayload);
    REQUIRE (restored);
    requireRestoredAudio (cloned);

    // A backup still has the destination's old state.
    std::error_code ec;
    REQUIRE (duskstudio::lv2::statepaths::recoverGeneration (
        target, std::string (previous.begin(), previous.end()), ec));
    CHECK (readFile (target / "cur/payload.txt") == "another take");
}
