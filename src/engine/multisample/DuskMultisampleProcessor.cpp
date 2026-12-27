#include "DuskMultisampleProcessor.h"
#include "AriaBank.h"
#include "Sf2ToSfz.h"
#include "Sf2PresetSort.h"
#include "../../foundation/Fs.h"
#include "../../foundation/MessageThread.h"
#include "../../foundation/RtAttributes.h"
#include "../../foundation/ScopedNoDenormals.h"

#include <juce_data_structures/juce_data_structures.h>
#include <sfizz.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace duskstudio
{
namespace
{
constexpr auto kSf2PresetFallbackMessage =
    "SF2 preset could not be loaded; using preset 0";

bool isRenderCancelled (void* flag)
{
    return static_cast<const std::atomic<bool>*> (flag)->load (std::memory_order_relaxed);
}

sfizz_synth_t* createSynth()
{
    auto* synth = sfizz_create_synth();
    if (synth == nullptr) return nullptr;
    // Offline blocks run in sfizz's freewheeling mode, which has interpolation
    // settings of its own. Give it the live ones: a render should differ from
    // playback in waiting for the disk, not in how the instrument sounds.
    sfizz_set_sample_quality (synth, SFIZZ_PROCESS_FREEWHEELING,
                              sfizz_get_sample_quality (synth, SFIZZ_PROCESS_LIVE));
    sfizz_set_oscillator_quality (synth, SFIZZ_PROCESS_FREEWHEELING,
                                  sfizz_get_oscillator_quality (synth, SFIZZ_PROCESS_LIVE));
    return synth;
}

void deleteSampleFolder (const std::filesystem::path& folder)
{
    std::error_code ignored;
    if (! folder.empty()) std::filesystem::remove_all (dusk::fs::nativeIOPath (folder), ignored);
}

// Frees synths, and then deletes the folders of samples made for them. sfizz waits,
// for as long as it takes, for reads it has going, and one from a drive that stopped
// answering may never end. That wait gets a thread of its own, which the caller,
// usually the UI, gives up on after a moment. Only a few may hang like that at once;
// what comes after them keeps its memory until one of them is done.
class SynthRetirer
{
public:
    void retire (sfizz_synth_t* synth, std::filesystem::path sampleFolder)
    {
        if (synth == nullptr && sampleFolder.empty()) return;
        const auto released = std::make_shared<std::atomic<bool>> (false);
        {
            const std::lock_guard<std::mutex> lock (mutex);
            waiting.push_back ({ synth, std::move (sampleFolder), released });
            ++held;
            if (threads == DuskMultisampleProcessor::kMaxSynthFreeingThreads) return;
            try
            {
                std::thread ([this] { work(); }).detach();
                ++threads;
            }
            catch (const std::system_error&)
            {
                // Freeing it here could hang the caller. A running thread or the
                // next one started takes it.
                return;
            }
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds (250);
        while (! released->load (std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
    }

    int numHeld() const    { const std::lock_guard<std::mutex> lock (mutex); return held; }
    int numThreads() const { const std::lock_guard<std::mutex> lock (mutex); return threads; }

private:
    struct Retired
    {
        sfizz_synth_t* synth;
        std::filesystem::path sampleFolder;
        std::shared_ptr<std::atomic<bool>> released;
    };

    void work()
    {
        for (;;)
        {
            Retired next;
            {
                const std::lock_guard<std::mutex> lock (mutex);
                if (waiting.empty())
                {
                    --threads;
                    return;
                }
                next = std::move (waiting.front());
                waiting.pop_front();
            }
            if (next.synth != nullptr) sfizz_free (next.synth);
            deleteSampleFolder (next.sampleFolder);
            next.released->store (true, std::memory_order_release);
            const std::lock_guard<std::mutex> lock (mutex);
            --held;
        }
    }

    mutable std::mutex mutex;
    std::deque<Retired> waiting;
    int held = 0, threads = 0;
};

// Never destroyed: a thread that hangs outlives every static object.
SynthRetirer& synthRetirer()
{
    static auto& retirer = *new SynthRetirer;
    return retirer;
}
}

#if defined(DUSKSTUDIO_TESTS)
int DuskMultisampleProcessor::synthsBeingFreedForTest() noexcept
{
    return synthRetirer().numHeld();
}

int DuskMultisampleProcessor::synthFreeingThreadsForTest() noexcept
{
    return synthRetirer().numThreads();
}
#endif

struct DuskMultisampleProcessor::Impl
{
    sfizz_synth_t* synth { nullptr };

    // SF2 playback: convert the SoundFont to SFZ + extracted WAVs and
    // run it through the sfizz engine (no fluidsynth dependency). This
    // dir holds the extracted samples for the currently loaded SF2;
    // deleted on reload / clear / destruction.
    std::filesystem::path sf2TempDir;
};

DuskMultisampleProcessor::DuskMultisampleProcessor()
    : impl (std::make_unique<Impl>())
{
    using hosting::BusInfo;
    // Instrument port shape: no audio input, stereo output, one MIDI-in event
    // bus. isInstrument is what routes the strip's MIDI here instead of audio.
    layout.outputs.push_back ({ BusInfo::Kind::Audio, BusInfo::Direction::Output,
                                BusInfo::Role::Main, 2, true, false, "Output" });
    layout.inputs.push_back ({ BusInfo::Kind::Event, BusInfo::Direction::Input,
                               BusInfo::Role::Main, 0, true, true, "MIDI In" });
    layout.mainOutIndex = 0;
    layout.eventInIndex = 0;
    layout.isInstrument = true;

    impl->synth = createSynth();
    // sfizz allocates per-voice state lazily on activate(), so the ctor is
    // cheap.
    // Match sfizz's initial gain so the first render applies our requested volume.
    if (impl->synth != nullptr) lastAppliedVolDb = sfizz_get_volume (impl->synth);

    // -1 = "CC never set by the UI" so widgets fall back to their own
    // default instead of snapping to 0.
    for (auto& c : ccCache)
        c.store (-1.0f, std::memory_order_relaxed);
}

void DuskMultisampleProcessor::setHDCC (int cc, float normValue)
{
    if (cc < 0 || cc >= kNumHdcc) return;
    const float v = std::clamp (normValue, 0.0f, 1.0f);
    ccCache[(size_t) cc].store (v, std::memory_order_relaxed);

    // Release-flag after the store so the audio thread's acquire-exchange
    // cannot see the bit without the value that set it.
    ccDirty[(size_t) (cc / 64)].fetch_or (1ull << (cc % 64), std::memory_order_release);
}

float DuskMultisampleProcessor::getHDCC (int cc) const noexcept
{
    if (cc < 0 || cc >= kNumHdcc) return -1.0f;
    return ccCache[(size_t) cc].load (std::memory_order_relaxed);
}

std::filesystem::path DuskMultisampleProcessor::getControlImagePath() const
{
    const auto path = getLoadedPathSnapshot();
    if (path.empty() || isLoadPending() || impl == nullptr || impl->synth == nullptr)
        return {};

    // Round-trip the '/image' OSC query through a transient sfizz client.
    // The reply arrives synchronously in the receive callback.
    std::string rel;
    auto* client = sfizz_create_client (&rel);
    sfizz_set_receive_callback (client,
        [] (void* data, int, const char* /*path*/, const char* sig, const sfizz_arg_t* args)
        {
            if (data != nullptr && sig != nullptr && sig[0] == 's'
                && args != nullptr && args[0].s != nullptr)
                *static_cast<std::string*> (data) = args[0].s;
        });
    {
        // sfizz documents send_message as an RT-thread call; serialise it
        // against sfizz_render_block (which dry-passes on this lock) instead
        // of racing the audio thread from here on the message thread.
        const std::lock_guard<dusk::SpinLock> lock (sfizzLock);
        sfizz_send_message (impl->synth, client, 0, "/image", "", nullptr);
    }
    sfizz_delete_client (client);

    if (rel.empty()) return {};
    std::replace (rel.begin(), rel.end(), '\\', '/');
    return AriaBank::resolveResource (std::filesystem::u8path (path).parent_path(), rel);
}

std::vector<std::pair<int, std::string>> DuskMultisampleProcessor::getControlCcLabels() const
{
    std::vector<std::pair<int, std::string>> out;
    if (isLoadPending() || impl == nullptr || impl->synth == nullptr) return out;
    const unsigned n = sfizz_get_num_cc_labels (impl->synth);
    out.reserve (n);
    for (unsigned i = 0; i < n; ++i)
    {
        const int cc = sfizz_get_cc_label_number (impl->synth, (int) i);
        const char* t = sfizz_get_cc_label_text (impl->synth, (int) i);
        if (cc >= 0 && t != nullptr)
            out.emplace_back (cc, t);
    }
    return out;
}

DuskMultisampleProcessor::~DuskMultisampleProcessor()
{
    // Wait for any in-flight background load before freeing the synth it uses;
    // the load jobs dereference impl->synth.
    loadPool.removeAllJobs (false, -1);
    if (impl != nullptr)
        synthRetirer().retire (impl->synth, impl->sf2TempDir);
}

void DuskMultisampleProcessor::publishLoadedState (const juce::String& path,
                                                    int presetIndex)
{
    const std::lock_guard<std::mutex> lock (loadedPathLock);
    loadedPathShared = path.toStdString();
    persistedSf2PresetIndex = presetIndex;
}

std::pair<std::string, int> DuskMultisampleProcessor::getPersistedStateSnapshot() const
{
    const std::lock_guard<std::mutex> lock (loadedPathLock);
    return { loadedPathShared, persistedSf2PresetIndex };
}

std::string DuskMultisampleProcessor::getLoadedPathSnapshot() const
{
    return getPersistedStateSnapshot().first;
}

void DuskMultisampleProcessor::cancelPendingLoads()
{
    loadPool.removeAllJobs (true, -1);
    // A job discarded before it ran never posts its completion callback, so the
    // flag would stay set and every later load would bail as already-in-progress.
    // The bump disowns the completion already posted by a job that WAS running.
    loadGeneration.fetch_add (1, std::memory_order_acq_rel);
    loadPending.store (false, std::memory_order_release);
}

void DuskMultisampleProcessor::drainPendingLoadsForReplacement()
{
    if (! replacementLoader)
    {
        cancelPendingLoads();
        return;
    }
    // An accepted engine replacement still owns this occupant's completion.
    // Its local jobs must finish before the swap, without cancelling that bridge.
    loadPool.removeAllJobs (true, -1);
}

bool DuskMultisampleProcessor::create (const MultisampleBundle& bundle,
                                        const std::string&,
                                        std::string& errorOut,
                                        bool preserveExistingError)
{
    const auto retainedError = lastLoadError;
    const juce::File file (juce::String::fromUTF8 (bundle.getFile().u8string().c_str()));
    std::string err;
    const bool ok = file.getFileExtension().toLowerCase() == ".sf2"
                        ? loadSf2File (file, err)
                        : loadSfzFile (file, err);
    if (! ok) errorOut = err;
    else if (preserveExistingError && ! retainedError.empty())
        lastLoadError = retainedError;
    return ok;
}

bool DuskMultisampleProcessor::activate (double sampleRate, int maxBlockFrames,
                                          std::string& errorOut)
{
    if (sampleRate <= 0.0 || maxBlockFrames <= 0)
    {
        errorOut = "invalid activation spec";
        return false;
    }
    {
        // Both setters reallocate sfizz's voice buffers - hold the render lock
        // so processBlock dry-passes instead of racing them. The block-size
        // publish lives in here too: the audio thread reads it under the same
        // lock, so it can never see a size sfizz has not been resized to yet.
        const std::lock_guard<dusk::SpinLock> lock (sfizzLock);
        if (impl == nullptr || impl->synth == nullptr)
        {
            errorOut = "sfizz synth not initialised";
            return false;
        }
        currentSampleRate = sampleRate;
        // A render starts without what was playing live, and playback after it without
        // the last notes of the render.
        sfizz_all_sound_off (impl->synth);
        sfizz_set_sample_rate (impl->synth, (float) sampleRate);
        sfizz_set_samples_per_block (impl->synth, maxBlockFrames);
        currentBlockSize.store (maxBlockFrames, std::memory_order_release);
    }
    active.store (true, std::memory_order_release);
    return true;
}

void DuskMultisampleProcessor::deactivate()
{
    // sfizz keeps its voice state allocated across a deactivate - a subsequent
    // activate reuses the buffers, so only the gate flips.
    active.store (false, std::memory_order_release);
}

bool DuskMultisampleProcessor::reactivate (double sampleRate, int maxBlockFrames,
                                            std::string& errorOut)
{
    return activate (sampleRate, maxBlockFrames, errorOut);
}

int DuskMultisampleProcessor::getNumRegions() const noexcept
{
    // A background load is mutating the synth off-thread - don't read it.
    if (isLoadPending() || impl == nullptr || impl->synth == nullptr) return 0;
    return sfizz_get_num_playable_regions (impl->synth);
}

std::string DuskMultisampleProcessor::noteMissingFiles()
{
    missingFiles.clear();
    leaveMissingFilesOut.store (false, std::memory_order_relaxed);
    const auto count = (int) sfizz_get_num_missing_files (impl->synth);
    for (int i = 0; i < count; ++i)
        missingFiles.emplace_back (sfizz_get_missing_file_name (impl->synth, i));
    if (missingFiles.empty()) return {};
    return std::to_string (count) + (count == 1 ? " file" : " files") + " could not be loaded: " + nameFiles (missingFiles);
}

std::string DuskMultisampleProcessor::nameFiles (const std::vector<std::string>& files)
{
    static constexpr std::size_t kNamed = 3;
    std::string text;
    for (std::size_t i = 0; i < std::min (files.size(), kNamed); ++i)
        text += (i > 0 ? ", " : "") + files[i];
    if (files.size() > kNamed) text += " and " + std::to_string (files.size() - kNamed) + " more";
    return text;
}

std::vector<std::string> DuskMultisampleProcessor::getMissingFiles() const
{
    if (isLoadPending()) return {};
    return missingFiles;
}

void DuskMultisampleProcessor::playWithoutMissingFiles()
{
    if (isLoadPending()) return;
    missingFiles.clear();
    leaveMissingFilesOut.store (true, std::memory_order_release);
}

bool DuskMultisampleProcessor::reloadCurrentFile (std::string& errorMessage)
{
    if (loadedFilePath.isEmpty())
    {
        errorMessage = "No file loaded";
        return false;
    }
    const juce::File f (loadedFilePath);
    if (f.getFileExtension().toLowerCase() != ".sf2")
        return loadSfzFile (f, errorMessage);

    const int presetToRestore = getPersistedStateSnapshot().second;
    return loadSf2File (f, errorMessage, presetToRestore);
}

#if defined(DUSKSTUDIO_TESTS)
unsigned DuskMultisampleProcessor::synthFailedReadsForTest() const noexcept
{
    return sfizz_get_num_failed_sample_loads (impl->synth);
}
#endif

void DuskMultisampleProcessor::clearRuntimeState (bool preservePresetMetadata)
{
    if (impl != nullptr)
    {
        // Emptying the synth would wait for the reads it has going, so a new one
        // takes its place, set up as the old one was.
        auto* replaced = createSynth();
        {
            const std::lock_guard<dusk::SpinLock> lock (sfizzLock);
            if (replaced == nullptr)
            {
                if (impl->synth != nullptr) sfizz_load_string (impl->synth, "", "");
            }
            else
            {
                if (currentSampleRate > 0.0)
                {
                    sfizz_set_sample_rate (replaced, (float) currentSampleRate);
                    sfizz_set_samples_per_block (replaced, currentBlockSize.load (std::memory_order_relaxed));
                }
                sfizz_set_num_voices (replaced, overrides.polyphony.load (std::memory_order_relaxed));
                lastAppliedVolDb = sfizz_get_volume (replaced);
                lastAppliedTuneCents = 0.0f;
                synthFailedReads = 0;
                std::swap (impl->synth, replaced);
            }
            missingFiles.clear();
            leaveMissingFilesOut.store (false, std::memory_order_relaxed);
        }
        synthRetirer().retire (replaced, std::exchange (impl->sf2TempDir, {}));
    }
    if (! preservePresetMetadata)
    {
        const juce::ScopedLock sl (sf2PresetsLock);
        sf2Presets.clear();
    }
    sf2PresetIndex.store (-1, std::memory_order_relaxed);
    runtimeLoaded.store (false, std::memory_order_release);
}

void DuskMultisampleProcessor::clearLoadedFile()
{
    clearRuntimeState();
    loadedFilePath.clear();
    publishLoadedState ({}, -1);
    lastLoadError.clear();
}

bool DuskMultisampleProcessor::loadSf2File (const juce::File& sf2,
                                              std::string& errorMessage,
                                              int initialPresetIndex)
{
    if (impl == nullptr || impl->synth == nullptr)
    {
        errorMessage = "Internal: processor not initialised";
        return false;
    }
    const auto path = sf2.getFullPathName().toStdString();
    if (! sf2.existsAsFile())
    {
        errorMessage = "File does not exist: " + path;
        lastLoadError = errorMessage;
        return false;
    }

    // Cache display metadata without disturbing source indices. SF2 does not
    // require PHDR records to be ordered, while the source index is persisted
    // in sessions and passed to the converter. Build it in temporary storage
    // so the requested load is published and clamped against the new file's
    // metadata rather than the previously loaded SF2's list.
    std::vector<Sf2PresetInfo> candidates;
    if (auto parsed = readSf2 (std::filesystem::u8path (path)); parsed.ok)
    {
        candidates.reserve (parsed.presets.size());
        for (size_t i = 0; i < parsed.presets.size(); ++i)
        {
            const auto& p = parsed.presets[i];
            candidates.push_back ({ p.name, (int) i, (int) p.bank, (int) p.preset });
        }
        sortSf2PresetsForDisplay (candidates);
    }

    const int presetCount = (int) candidates.size();
    const bool requestedPresetInRange = initialPresetIndex >= 0
                                          && initialPresetIndex < presetCount;
    int presetToLoad = requestedPresetInRange ? initialPresetIndex : 0;
    bool usedPresetFallback = initialPresetIndex > 0 && ! requestedPresetInRange;
    if (! applySf2Preset (sf2, presetToLoad, errorMessage, false))
    {
        // Conversion failures leave the current instrument intact. Do not
        // replace a working preset with preset 0 unless the failed attempt
        // actually cleared the runtime and recovery is required.
        if (presetToLoad == 0 || hasLoadedRuntime())
            return false;
        presetToLoad = 0;
        usedPresetFallback = true;
        errorMessage.clear();
        if (! applySf2Preset (sf2, presetToLoad, errorMessage, false))
            return false;
    }

    {
        const juce::ScopedLock sl (sf2PresetsLock);
        sf2Presets = std::move (candidates);
    }
    // applySf2Preset cannot clamp against the new metadata before it is
    // committed, so publish the already-clamped source index afterwards.
    sf2PresetIndex.store (presetToLoad, std::memory_order_relaxed);
    loadedFilePath = sf2.getFullPathName();
    publishLoadedState (loadedFilePath, presetToLoad);
    if (usedPresetFallback)
        lastLoadError = kSf2PresetFallbackMessage;
    return true;
}

bool DuskMultisampleProcessor::loadSf2Preset (int presetIndex,
                                                std::string& errorMessage)
{
    if (loadedFilePath.isEmpty()
        || juce::File (loadedFilePath).getFileExtension().toLowerCase() != ".sf2")
    {
        errorMessage = "No SF2 loaded";
        return false;
    }
    const auto file = juce::File (loadedFilePath);
    if (applySf2Preset (file, presetIndex, errorMessage))
        return true;
    // A conversion failure occurs before sfizz is touched, so retain the
    // working preset. Retry preset 0 only after a destructive load failure.
    if (presetIndex == 0 || hasLoadedRuntime())
        return false;

    const auto requestedPresetError = errorMessage;
    errorMessage.clear();
    if (applySf2Preset (file, 0, errorMessage))
    {
        lastLoadError = kSf2PresetFallbackMessage;
        return true;
    }
    if (errorMessage.empty())
        errorMessage = requestedPresetError;
    return false;
}

DuskMultisampleProcessor::ReplacementCompletion
DuskMultisampleProcessor::makeLoadCompletion (LoadCompletion onDone)
{
    const auto generation = loadGeneration.load (std::memory_order_acquire);
    juce::WeakReference<DuskMultisampleProcessor> weak (this);
    return [weak, generation, onDone = std::move (onDone)] (bool ok, std::string error)
    {
        auto* self = weak.get();
        if (self == nullptr || self->loadGeneration.load (std::memory_order_acquire) != generation)
            return;
        self->loadPending.store (false, std::memory_order_release);
        if (! ok) self->lastLoadError = error;
        if (onDone) onDone (ok, std::move (error));
    };
}

void DuskMultisampleProcessor::loadFileAsync (const juce::File& file, LoadCompletion onDone)
{
    if (loadPending.exchange (true, std::memory_order_acq_rel))
    {
        if (onDone) onDone (false, "A load is already in progress");
        return;
    }
    auto completion = makeLoadCompletion (std::move (onDone));
    if (replacementLoader)
    {
        replacementLoader (std::filesystem::u8path (file.getFullPathName().toStdString()),
                            -1, std::move (completion));
        return;
    }
    loadPool.addJob ([this, file, completion = std::move (completion)]
    {
        std::string err;
        const bool ok = file.getFileExtension().toLowerCase() == ".sf2"
                            ? loadSf2File (file, err)
                            : loadSfzFile (file, err);
        dusk::callAsync ([completion, ok, error = err]
        {
            completion (ok, error);
        });
    });
}

void DuskMultisampleProcessor::loadSf2PresetAsync (int presetIndex, LoadCompletion onDone)
{
    if (loadPending.exchange (true, std::memory_order_acq_rel))
    {
        if (onDone) onDone (false, "A load is already in progress");
        return;
    }
    auto completion = makeLoadCompletion (std::move (onDone));
    if (replacementLoader)
    {
        replacementLoader (std::filesystem::u8path (getLoadedPathSnapshot()),
                            presetIndex, std::move (completion));
        return;
    }
    loadPool.addJob ([this, presetIndex, completion = std::move (completion)]
    {
        std::string err;
        const bool ok = loadSf2Preset (presetIndex, err);
        dusk::callAsync ([completion, ok, error = err]
        {
            completion (ok, error);
        });
    });
}

bool DuskMultisampleProcessor::applySf2Preset (const juce::File& sf2,
                                                 int presetIndex,
                                                 std::string& errorMessage,
                                                 bool publishState)
{
    // Native SF2 -> SFZ: convert one preset into an SFZ body plus a dir
    // of extracted WAVs, then load it through sfizz. No fluidsynth.
    auto newDir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                      .getChildFile ("DuskStudio")
                      .getChildFile ("sf2_" + juce::String::toHexString (
                          juce::Random::getSystemRandom().nextInt64()));

    auto conv = convertSf2Preset (sf2, presetIndex, newDir);
    if (! conv.ok)
    {
        errorMessage = conv.error;
        lastLoadError = errorMessage;
        newDir.deleteRecursively();
        return false;
    }

    // sfizz roots relative sample= names at the SFZ path's parent dir,
    // so point the virtual SFZ inside the temp dir holding the WAVs.
    const auto virtualSfz = newDir.getChildFile ("preset.sfz");
    const auto body       = conv.sfzText;
    const auto pathStr    = virtualSfz.getFullPathName().toStdString();
    // Only the sfizz call itself is serialised against processBlock - the
    // expensive conversion above runs unlocked so the audio thread keeps
    // rendering during it.
    bool loaded = false;
    int regions = 0;
    std::string missing;
    const bool preservePresetMetadata = publishState;
    {
        const std::lock_guard<dusk::SpinLock> lock (sfizzLock);
        loaded = sfizz_load_string (impl->synth, pathStr.c_str(), body.c_str());
        if (loaded)
        {
            regions = sfizz_get_num_playable_regions (impl->synth);
            missing = noteMissingFiles();
        }
    }
    if (! loaded)
    {
        errorMessage = "sfizz rejected the converted SF2 preset";
        newDir.deleteRecursively();
        clearRuntimeState (preservePresetMetadata);
        lastLoadError = errorMessage;
        return false;
    }
    if (regions == 0)
    {
        errorMessage = "Converted SF2 preset contains no playable regions";
        newDir.deleteRecursively();
        // sfizz accepted the SFZ text but has nothing to play for it, so its old
        // instrument is already gone. Clear its runtime and temp samples while
        // leaving the persisted retry snapshot untouched; direct preset
        // switches also preserve the cached preset list.
        clearRuntimeState (preservePresetMetadata);
        lastLoadError = errorMessage;
        return false;
    }
    runtimeLoaded.store (true, std::memory_order_release);

    // New sample set is live - drop the previous load's temp dir.
    deleteSampleFolder (std::exchange (impl->sf2TempDir, std::filesystem::u8path (newDir.getFullPathName().toStdString())));

    if (publishState)
    {
        int presetCount;
        {
            const juce::ScopedLock sl (sf2PresetsLock);
            presetCount = (int) sf2Presets.size();
        }
        const int appliedPresetIndex = presetCount > 0
                                         ? std::clamp (presetIndex, 0, presetCount - 1)
                                         : std::max (0, presetIndex);
        sf2PresetIndex.store (appliedPresetIndex, std::memory_order_relaxed);
        loadedFilePath = sf2.getFullPathName();
        publishLoadedState (loadedFilePath, appliedPresetIndex);
    }
    lastLoadError = missing;
    return true;
}

void DuskMultisampleProcessor::setPolyphony (int newPolyphony)
{
    // Message/loader-thread entry point - never the audio thread.
    const int clamped = std::clamp (newPolyphony, 1, 256);
    overrides.polyphony.store (clamped, std::memory_order_relaxed);
    if (impl != nullptr)
    {
        // sfizz_set_num_voices is marked OFF (not callable while RT
        // functions run) - hold the render lock so processBlock dry-passes
        // for the duration instead of racing it.
        const std::lock_guard<dusk::SpinLock> lock (sfizzLock);
        if (impl->synth == nullptr) return;
        sfizz_set_num_voices (impl->synth, clamped);
        lastAppliedPolyphony = clamped;
    }
}

bool DuskMultisampleProcessor::loadSfzFile (const juce::File& sfz,
                                              std::string& errorMessage)
{
    if (impl == nullptr || impl->synth == nullptr)
    {
        errorMessage = "Internal: sfizz synth not initialised";
        return false;
    }
    const auto path = sfz.getFullPathName().toStdString();
    const auto file = std::filesystem::u8path (path);
    const auto ioPath = dusk::fs::nativeIOPath (file);
    std::error_code fileError;
    if (! std::filesystem::is_regular_file (ioPath, fileError))
    {
        errorMessage = "File does not exist: " + path;
        lastLoadError = errorMessage;
        return false;
    }
    bool ok = false;
    int regions = 0;
    std::string missing;
    {
        const std::lock_guard<dusk::SpinLock> lock (sfizzLock);
        ok = sfizz_load_file (impl->synth, path.c_str());
        regions = sfizz_get_num_playable_regions (impl->synth);
        missing = noteMissingFiles();
    }
    // Once an SFZ attempt reaches sfizz, stale SF2 choices no longer describe
    // its runtime. Both destructive failure paths discard that cached list,
    // while the retained path and preset index remain available for Retry.
    if (! ok)
    {
        errorMessage = "sfizz_load_file failed for " + file.filename().u8string()
                     + (missing.empty() ? "" : " - " + missing);
        clearRuntimeState();
        lastLoadError = errorMessage;
        return false;
    }
    // sfizz reports success however many regions it has no sample for, so a load
    // with nothing to play is a silent instrument. Name the real problem instead
    // of leaving the user with a loaded slot that makes no sound.
    if (regions == 0)
    {
        errorMessage = "No playable regions in " + file.filename().u8string()
                     + " - its sample files were not found next to it";
        clearRuntimeState();
        lastLoadError = errorMessage;
        return false;
    }
    // Drop any SF2-extracted temp samples - this slot is now a plain
    // SFZ load and the previous SF2's WAVs are no longer referenced.
    deleteSampleFolder (std::exchange (impl->sf2TempDir, {}));
    // Clear SF2 preset state - an SFZ load has no presets, and leaving
    // the previous SF2's list around would show a stale program switcher.
    {
        const juce::ScopedLock sl (sf2PresetsLock);
        sf2Presets.clear();
    }
    sf2PresetIndex.store (-1, std::memory_order_relaxed);
    runtimeLoaded.store (true, std::memory_order_release);
    loadedFilePath = sfz.getFullPathName();
    publishLoadedState (loadedFilePath, -1);
    lastLoadError = missing;
    return true;
}

void DuskMultisampleProcessor::processBlock (const hosting::PortBuffers& io) noexcept
{
    dusk::audio::ScopedNoDenormals noDenormals;
    const int numSamples = io.numFrames;
    blockFailed = true;
    // The adapter pre-clears the output scratch, so every bail here is silence.
    if (numSamples <= 0) return;
    if (io.mainOut == nullptr || io.mainOutChannels < 2) return;
    // Acquire-load the gate FIRST: it is what publishes everything activate()
    // wrote, currentBlockSize included.
    if (! active.load (std::memory_order_acquire)) return;
    if (impl == nullptr) return;

    // Loads mutate the sfizz synth from the loader thread; a live block passes
    // in silence instead of racing them (PluginSlot's prepare<->process
    // pattern), and one of an offline render waits. The message-thread mutators
    // take this lock blocking.
    const auto renderLock = dusk::lockForBlock (sfizzLock, io.offlineRender, io.renderCancelled);
    if (! renderLock || impl->synth == nullptr) return;

    // Under the render lock: sfizz is sized for the activate() block size and a
    // longer block would run past its scratch.
    if (numSamples > currentBlockSize.load (std::memory_order_acquire)) return;
    blockFailed = false;

    if (renderStarts.exchange (false, std::memory_order_acquire))
    {
        sfizz_all_sound_off (impl->synth);
        synthFailedReads = sfizz_get_num_failed_sample_loads (impl->synth);
        failedSampleReads.store (0, std::memory_order_relaxed);
    }
    if (leaveMissingFilesOut.exchange (false, std::memory_order_acquire))
        sfizz_ignore_missing_files (impl->synth);

    // Apply RT-safe override drift before MIDI dispatch. Each
    // setter is a no-op when the cached "last applied" equals the
    // current atom. sfizz documents sfizz_set_volume + sfizz_set_
    // tuning_frequency as RT functions (safe from processBlock);
    // sfizz_set_num_voices is marked OFF and CANNOT be called here -
    // it's invoked from the message thread via setPolyphony().
    {
        const float vol = overrides.masterVolDb.load (std::memory_order_relaxed);
        if (vol != lastAppliedVolDb)
        {
            sfizz_set_volume (impl->synth, vol);
            lastAppliedVolDb = vol;
        }
        const float tune = overrides.masterTuneCents.load (std::memory_order_relaxed);
        if (tune != lastAppliedTuneCents)
        {
            // sfizz tunes via absolute Hz of A4. Convert cents offset
            // from 440 Hz to Hz: f = 440 * 2^(cents/1200).
            const float a4 = 440.0f * std::pow (2.0f, tune / 1200.0f);
            sfizz_set_tuning_frequency (impl->synth, a4);
            lastAppliedTuneCents = tune;
        }
    }

    // Push UI-driven CC changes (ARIA custom-UI knobs/faders) flagged by
    // setHDCC on the message thread. sfizz_hold_hdcc is the RT-side entry
    // point; delay 0 applies at block start. A controller reset, as Stop sends,
    // then leaves the knob where it is. Bits left set by a block that bailed
    // early are picked up by the next one.
    for (size_t w = 0; w < ccDirty.size(); ++w)
    {
        auto bits = ccDirty[w].exchange (0, std::memory_order_acquire);
        for (int b = 0; bits != 0; ++b, bits >>= 1)
        {
            if ((bits & 1ull) == 0) continue;
            const size_t cc = w * 64 + (size_t) b;
            const float value = ccCache[cc].load (std::memory_order_relaxed);
            sfizz_hold_hdcc (impl->synth, 0, (int) cc, value);
           #if defined(DUSKSTUDIO_TESTS)
            if (hdccDispatchObserver != nullptr)
                hdccDispatchObserver (hdccDispatchObserverContext, (int) cc, value);
           #endif
        }
    }

    // Dispatch incoming MIDI events to sfizz. sfizz batches them against the
    // current block; delays are sample offsets within the block. dusk::MidiBuffer
    // is a byte-level container, so the status nibble is decoded inline - no
    // message objects, no scratch buffer, no allocation.
    if (io.midiIn != nullptr)
    {
        for (const auto meta : *io.midiIn)
        {
            const auto* d = meta.data;
            if (d == nullptr || meta.numBytes < 2) continue;
            const int delay = std::clamp (meta.samplePosition, 0, numSamples - 1);
            const int d1 = d[1] & 0x7F;
            const int d2 = meta.numBytes > 2 ? (d[2] & 0x7F) : 0;
            switch (d[0] & 0xF0)
            {
                case 0x90:
                    if (d2 > 0)
                    {
                        sfizz_send_note_on (impl->synth, delay, d1, d2);
                        break;
                    }
                    // Note-on at velocity 0 is a note-off.
                    [[fallthrough]];
                case 0x80:
                    sfizz_send_note_off (impl->synth, delay, d1, d2);
                    break;
                case 0xB0:
                    sfizz_send_cc (impl->synth, delay, d1, d2);
                    break;
                case 0xE0:
                    // sfizz normalises against +/-8191, so the wheel must arrive
                    // 0-centred - a raw 0..16383 value pins it full sharp.
                    sfizz_send_pitch_wheel (impl->synth, delay, ((d2 << 7) | d1) - 8192);
                    break;
                case 0xD0:
                    sfizz_send_channel_aftertouch (impl->synth, delay, d1);
                    break;
                default:
                    break;
            }
        }
    }

    // Render. sfizz wants float** with 2 channels for the default stereo
    // output layout; the adapter hands us exactly that.
    float* chans[2] = { io.mainOut[0], io.mainOut[1] };

    // sfizz keeps only the start of each sample in memory. An offline render
    // outruns the disk, and a voice that gets past the start before the rest is
    // read ends there, so in freewheeling mode sfizz first waits for the files.
    // Every block goes by its own flags, so a device block never waits, and
    // cancelling the render ends a wait.
    if (io.offlineRender)
    {
        const dusk::rt::ScopedBlockingAllowed offline { "offline render: waits for samples still being read from disk" };
        sfizz_set_freewheeling_interrupt (impl->synth,
                                          io.renderCancelled != nullptr ? isRenderCancelled : nullptr,
                                          const_cast<std::atomic<bool>*> (io.renderCancelled));
        sfizz_enable_freewheeling (impl->synth);
        sfizz_render_block (impl->synth, chans, 2, numSamples);
    }
    else
    {
        sfizz_disable_freewheeling (impl->synth);
        sfizz_render_block (impl->synth, chans, 2, numSamples);
    }
    const auto failed = sfizz_get_num_failed_sample_loads (impl->synth);
    failedSampleReads.fetch_add (failed - std::exchange (synthFailedReads, failed), std::memory_order_relaxed);
}

bool DuskMultisampleProcessor::saveState (std::vector<uint8_t>& out) const
{
    const auto persistedState = getPersistedStateSnapshot();
    juce::ValueTree state ("DuskMultisample");
    state.setProperty ("file", juce::String::fromUTF8 (persistedState.first.c_str()),
                        nullptr);
    state.setProperty ("masterVolDb",
                        overrides.masterVolDb.load (std::memory_order_relaxed),
                        nullptr);
    state.setProperty ("masterTuneCents",
                        overrides.masterTuneCents.load (std::memory_order_relaxed),
                        nullptr);
    state.setProperty ("polyphony",
                        overrides.polyphony.load (std::memory_order_relaxed),
                        nullptr);
    state.setProperty ("sf2Preset", persistedState.second, nullptr);

    // Persist any CC the UI has set (custom-UI knob/fader positions).
    // Only non-default (>= 0) entries are written so the blob stays
    // small. Each is a <cc n=".." v=".."/> child.
    juce::ValueTree ccTree ("cc");
    for (int i = 0; i < kNumHdcc; ++i)
    {
        const float v = ccCache[(size_t) i].load (std::memory_order_relaxed);
        if (v >= 0.0f)
        {
            juce::ValueTree e ("c");
            e.setProperty ("n", i, nullptr);
            e.setProperty ("v", v, nullptr);
            ccTree.appendChild (e, nullptr);
        }
    }
    if (ccTree.getNumChildren() > 0)
        state.appendChild (ccTree, nullptr);

    juce::MemoryOutputStream stream;
    state.writeToStream (stream);
    const auto* bytes = static_cast<const uint8_t*> (stream.getData());
    out.assign (bytes, bytes + stream.getDataSize());
    return true;
}

bool DuskMultisampleProcessor::loadState (const std::vector<uint8_t>& in)
{
    return loadStateImpl (in, nullptr);
}

bool DuskMultisampleProcessor::loadStateWithResolvedFile (const std::vector<uint8_t>& in,
                                                        const std::filesystem::path& resolvedFile)
{
    return loadStateImpl (in, &resolvedFile);
}

bool DuskMultisampleProcessor::loadStateImpl (const std::vector<uint8_t>& in,
                                            const std::filesystem::path* resolvedFile)
{
    if (in.empty()) return false;
    juce::MemoryInputStream stream (in.data(), in.size(), false);
    const auto state = juce::ValueTree::readFromStream (stream);
    if (! state.isValid()) return false;

    auto path = state.getProperty ("file").toString();
    if (resolvedFile != nullptr) path = resolvedFile->u8string().c_str();
    // Skip the re-load when a caller already loaded this exact file. Loading a
    // soundfont is the single most expensive thing this plugin does (~1.5s of
    // sample decode); doing it twice per restored instance is pure waste.
    bool fileLoadOk = true;
    bool presetRestoredByFileLoad = false;
    if (path.isNotEmpty()
        && (path != loadedFilePath || ! runtimeLoaded.load (std::memory_order_acquire)))
    {
        const auto file = juce::File (path);
        const auto ext = file.getFileExtension().toLowerCase();
        const int requestedPreset = state.hasProperty ("sf2Preset")
                                      ? (int) state.getProperty ("sf2Preset")
                                      : 0;
        std::string err;
        const bool ok = (ext == ".sf2") ? loadSf2File (file, err, requestedPreset)
                                        : loadSfzFile (file, err);
        presetRestoredByFileLoad = ok && ext == ".sf2";
        if (! ok)
        {
            // Non-fatal: keep any retained reference so the user can retry or
            // pick a replacement. lastLoadError surfaces the reason.
            lastLoadError = err;
            fileLoadOk = false;
        }
    }

    if (state.hasProperty ("masterVolDb"))
        overrides.masterVolDb.store (
            std::clamp ((float) state.getProperty ("masterVolDb"), -60.0f, 12.0f),
            std::memory_order_relaxed);
    if (state.hasProperty ("masterTuneCents"))
        overrides.masterTuneCents.store (
            std::clamp ((float) state.getProperty ("masterTuneCents"), -100.0f, 100.0f),
            std::memory_order_relaxed);
    if (state.hasProperty ("polyphony"))
        setPolyphony (std::clamp ((int) state.getProperty ("polyphony"), 1, 256));

    // Restore the SF2 preset selection (no-op for SFZ). A new SF2 path loaded
    // the requested preset directly above; this handles callers that already
    // loaded the same file at a different preset.
    // Skipped when a load failed. When the saved and active indices match,
    // avoid a redundant conversion.
    if (fileLoadOk && ! presetRestoredByFileLoad && state.hasProperty ("sf2Preset"))
    {
        const int idx = (int) state.getProperty ("sf2Preset");
        int presetCount;
        {
            const juce::ScopedLock sl (sf2PresetsLock);
            presetCount = (int) sf2Presets.size();
        }
        const int activePreset = sf2PresetIndex.load (std::memory_order_relaxed);
        const bool savedPresetOutOfRange = presetCount > 0
                                             && idx >= presetCount;
        const int presetToRestore = presetCount > 0
                                      ? (idx >= 0 && idx < presetCount ? idx : 0)
                                      : -1;
        if (presetToRestore >= 0 && presetToRestore != activePreset)
        {
            std::string err;
            if (loadSf2Preset (presetToRestore, err))
            {
                if (savedPresetOutOfRange)
                    lastLoadError = kSf2PresetFallbackMessage;
            }
            else
            {
                lastLoadError = err.empty() ? "Failed to restore the saved SF2 preset" : err;
            }
        }
        else if (savedPresetOutOfRange)
        {
            lastLoadError = kSf2PresetFallbackMessage;
        }
    }

    // Restore custom-UI CC positions. Re-applies through setHDCC so the
    // values reach sfizz on the next audio block + the cache is correct
    // for the editor's widget read-back.
    if (auto ccTree = state.getChildWithName ("cc"); ccTree.isValid())
    {
        for (int i = 0; i < ccTree.getNumChildren(); ++i)
        {
            const auto e = ccTree.getChild (i);
            setHDCC ((int) e.getProperty ("n"), (float) e.getProperty ("v"));
        }
    }
    // A syntactically valid state restores best-effort: missing files and
    // unusable presets remain soft failures surfaced through lastLoadError.
    return true;
}
} // namespace duskstudio
