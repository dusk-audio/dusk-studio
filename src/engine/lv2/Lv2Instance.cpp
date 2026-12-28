#include "Lv2Instance.h"
#include "Lv2Bundle.h"
#include "Lv2ControlChange.h"
#include "Lv2StatePaths.h"
#include "Lv2UridMap.h"
#include "Lv2Worker.h"
#include "../hosting/MidiFit.h"
#include "../../foundation/Fs.h"
#include "../../foundation/SpscIndexFifo.h"
#include "../../foundation/Text.h"

#include <lilv/lilv.h>
#include <lv2/core/lv2.h>
#include <lv2/atom/atom.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/options/options.h>
#include <lv2/parameters/parameters.h>
#include <lv2/port-props/port-props.h>
#include <lv2/atom/forge.h>
#include <lv2/atom/util.h>
#include <lv2/midi/midi.h>
#include <lv2/patch/patch.h>
#include <lv2/state/state.h>
#include <lv2/time/time.h>
#include <lv2/urid/urid.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace duskstudio::lv2
{
namespace
{
// Leave room for the sequence, transport position and stop/reset MIDI even
// when the editor sends the largest single message the worker can accept.
constexpr size_t kControlInBytes = Lv2Worker::kRingBytes + 4096;

// Bit for bit, so a write repeating the stored value is no edit.
bool sameValue (float a, float b) noexcept { return std::memcmp (&a, &b, sizeof a) == 0; }

// Every folder this program has had plug-ins' state files in. A plug-in keeps
// the paths it restored from when Save As moves the session on, and so do the
// states kept for Undo and handed to a duplicated track, so any instance can
// name a file in any of them. For the same reason the copies made of another
// session's or slot's files stay until the program ends. Message thread only.
class StateFolders
{
public:
    ~StateFolders()
    {
        std::error_code ignored;
        if (! copies.empty()) std::filesystem::remove_all (copies, ignored);
    }

    void add (const std::filesystem::path& stateDir)
    {
        if (! stateDir.empty()) slots.insert (statepaths::slotsFolder (stateDir));
    }

    bool hold (const std::filesystem::path& file) const
    {
        return std::any_of (slots.begin(), slots.end(),
                            [&file] (const auto& folder) { return statepaths::isWithin (folder, file); });
    }

    std::filesystem::path makeCopyFolder (std::error_code& ec)
    {
        if (! makeCopies (ec)) return {};
        auto folder = copies / std::to_string (++copyCount);
        std::filesystem::create_directory (folder, ec);
        return ec ? std::filesystem::path {} : folder;
    }

    bool isCopyFolder (const std::filesystem::path& folder) const
    {
        return ! copies.empty() && folder.parent_path() == copies;
    }

    // The path a plug-in is to keep for a file its state names in a slot's folder,
    // `own` being its own slot's. It saves by that path again, and shows it to the
    // user, while each save gives the names in cur/ to the files it has by then.
    // So the user's own file goes by its own path, one of its slot's by that in the
    // store, and one out of another slot's folder by that of a copy which nothing
    // writes to. A missing file stays the link that finds it again once it is back.
    // Empty when the copy cannot be made. `linked` goes to pathInStore.
    std::filesystem::path lastingPath (const std::filesystem::path& given, const std::filesystem::path& own,
                                       std::optional<std::set<std::filesystem::path>>& linked)
    {
        std::error_code ec;
        if (! hold (given)) return given;
        const auto file = statepaths::linkedFile (given);
        if (! std::filesystem::exists (file, ec)) return given;
        if (! hold (file)) return file;
        if ((! copies.empty() && statepaths::isWithin (copies, given))
            || ! std::filesystem::is_regular_file (file, ec))
            return given;
        if (statepaths::isWithin (own, given)) return statepaths::pathInStore (own, given, linked);
        if (! makeCopies (ec)) return {};
        const auto files = copies / "files";
        std::filesystem::create_directory (files, ec);
        auto copy = statepaths::storedCopy (file, files, ec);
        return ec ? std::filesystem::path {} : copy;
    }

private:
    bool makeCopies (std::error_code& ec)
    {
        ec.clear();
        if (! copies.empty()) return true;
        const auto root = dusk::fs::createUniqueTempDirectory ("dusk-lv2-state-", dusk::fs::tempDir(), &ec);
        if (root.empty()) return false;
        copies = statepaths::normalizeStateDirectory (root);
        slots.insert (copies);
        return true;
    }

    std::set<std::filesystem::path> slots;
    std::filesystem::path copies;
    int copyCount = 0;
};

StateFolders& stateFolders()
{
    static StateFolders folders;
    return folders;
}
} // namespace

struct Lv2Instance::Impl
{
    // Bumped whenever a LilvInstance is destroyed, so an embedded UI holding
    // instance-access handles can detect the swap.
    std::atomic<std::uint64_t> instanceEpoch { 0 };
    std::vector<std::weak_ptr<std::function<void()>>> editorReleaseHooks;

    // URID map/unmap host feature (see Lv2UridMap for the threading).
    Lv2UridMap     urids;
    LV2_URID_Map   mapFeature   {};
    LV2_URID_Unmap unmapFeature {};
    LV2_Feature    mapFeatureStruct     {};
    LV2_Feature    unmapFeatureStruct   {};
    LV2_Feature    optionsFeatureStruct {};
    LV2_Feature    boundedFeatureStruct {};
    ControlChangeRequest controlChange { this, &requestControlChange };
    LV2_Feature controlChangeFeature { ControlChangeRequest::kUri, &controlChange };
    std::vector<const LV2_Feature*> features;

    // Backing storage for the options feature. The plugin and its UI both keep
    // the array, and the UI outlives a reactivate, so it is built once at a
    // fixed address and activate() only refreshes the values.
    int32_t optMinBlock = 1, optMaxBlock = 0, optNominalBlock = 0;
    float   optSampleRate = 0.0f;
    std::array<LV2_Options_Option, 5> options {};

    Lv2Worker worker;

    static LV2_URID mapUri (LV2_URID_Map_Handle handle, const char* uri)
    {
        return static_cast<Impl*> (handle)->urids.map (uri);
    }
    static const char* unmapUri (LV2_URID_Unmap_Handle handle, LV2_URID urid)
    {
        return static_cast<Impl*> (handle)->urids.unmap (urid);
    }

    void buildUridFeatures()
    {
        mapFeature.handle   = this;  mapFeature.map     = &Impl::mapUri;
        unmapFeature.handle = this;  unmapFeature.unmap = &Impl::unmapUri;
        mapFeatureStruct   = { LV2_URID__map,   &mapFeature };
        unmapFeatureStruct = { LV2_URID__unmap, &unmapFeature };

        const LV2_URID kInt   = mapUri (this, LV2_ATOM__Int);
        const LV2_URID kFloat = mapUri (this, LV2_ATOM__Float);
        options = { {
            { LV2_OPTIONS_INSTANCE, 0, mapUri (this, LV2_BUF_SIZE__minBlockLength),     sizeof (int32_t), kInt,   &optMinBlock },
            { LV2_OPTIONS_INSTANCE, 0, mapUri (this, LV2_BUF_SIZE__maxBlockLength),     sizeof (int32_t), kInt,   &optMaxBlock },
            { LV2_OPTIONS_INSTANCE, 0, mapUri (this, LV2_BUF_SIZE__nominalBlockLength), sizeof (int32_t), kInt,   &optNominalBlock },
            { LV2_OPTIONS_INSTANCE, 0, mapUri (this, LV2_PARAMETERS__sampleRate),       sizeof (float),   kFloat, &optSampleRate },
            { LV2_OPTIONS_INSTANCE, 0, 0, 0, 0, nullptr },   // terminator
        } };
        optionsFeatureStruct = { LV2_OPTIONS__options, options.data() };
        boundedFeatureStruct = { LV2_BUF_SIZE__boundedBlockLength, nullptr };
        uridFloat  = mapUri (this, LV2_ATOM__Float);
        uridDouble = mapUri (this, LV2_ATOM__Double);
        uridInt    = mapUri (this, LV2_ATOM__Int);
        uridLong   = mapUri (this, LV2_ATOM__Long);
        uridObject        = mapUri (this, LV2_ATOM__Object);
        uridPatchGet      = mapUri (this, LV2_PATCH__Get);
        uridPatchSet      = mapUri (this, LV2_PATCH__Set);
        uridPatchProperty = mapUri (this, LV2_PATCH__property);
        uridPatchValue    = mapUri (this, LV2_PATCH__value);
        uridEventTransfer = mapUri (this, LV2_ATOM__eventTransfer);
        uridMidiEvent     = mapUri (this, LV2_MIDI__MidiEvent);
        uridPatchPut      = mapUri (this, LV2_PATCH__Put);
        uridPatchPatch    = mapUri (this, LV2_PATCH__Patch);
        uridPatchDelete   = mapUri (this, LV2_PATCH__Delete);
        uridPatchCopy     = mapUri (this, LV2_PATCH__Copy);
        uridPatchMove     = mapUri (this, LV2_PATCH__Move);
        uridStateChanged  = mapUri (this, LV2_STATE__StateChanged);
        uridPatchBody     = mapUri (this, LV2_PATCH__body);
        uridSequence      = mapUri (this, LV2_ATOM__Sequence);
        uridUridType      = mapUri (this, LV2_ATOM__URID);
        uridTimePosition = mapUri (this, LV2_TIME__Position);
        uridTimeFrame = mapUri (this, LV2_TIME__frame);
        uridTimeSpeed = mapUri (this, LV2_TIME__speed);
        uridTimeBeat = mapUri (this, LV2_TIME__beat);
        uridTimeBar = mapUri (this, LV2_TIME__bar);
        uridTimeBarBeat = mapUri (this, LV2_TIME__barBeat);
        uridTimeBeatUnit = mapUri (this, LV2_TIME__beatUnit);
        uridTimeBeatsPerBar = mapUri (this, LV2_TIME__beatsPerBar);
        uridTimeBeatsPerMinute = mapUri (this, LV2_TIME__beatsPerMinute);
        uridTimeFramesPerSecond = mapUri (this, LV2_TIME__framesPerSecond);
        lv2_atom_forge_init (&timeForge, &mapFeature);
    }
    LV2_URID uridFloat = 0, uridDouble = 0, uridInt = 0, uridLong = 0;
    LV2_URID uridObject = 0, uridPatchGet = 0, uridPatchSet = 0, uridPatchProperty = 0,
             uridPatchValue = 0, uridEventTransfer = 0, uridMidiEvent = 0,
             uridPatchPut = 0, uridPatchBody = 0, uridSequence = 0, uridUridType = 0;
    LV2_URID uridPatchPatch = 0, uridPatchDelete = 0, uridPatchCopy = 0, uridPatchMove = 0,
             uridStateChanged = 0;
    LV2_URID uridTimePosition = 0, uridTimeFrame = 0, uridTimeSpeed = 0,
             uridTimeBeat = 0, uridTimeBar = 0, uridTimeBarBeat = 0,
             uridTimeBeatUnit = 0, uridTimeBeatsPerBar = 0, uridTimeBeatsPerMinute = 0,
             uridTimeFramesPerSecond = 0;
    LV2_Atom_Forge timeForge {};

    // A patch message that edits the plug-in's state, rather than asking about it.
    bool isPatchEdit (LV2_URID otype) const noexcept
    {
        return otype == uridPatchSet || otype == uridPatchPut || otype == uridPatchPatch
            || otype == uridPatchDelete || otype == uridPatchCopy || otype == uridPatchMove;
    }

    static_assert (std::atomic<std::uint64_t>::is_always_lock_free,
                   "LV2 state revision must be lock-free");
    std::atomic<std::uint64_t> revision { 0 };
    void markStateChanged() noexcept { revision.fetch_add (1, std::memory_order_release); }

    // state:mapPath / state:makePath / state:freePath for file-backed state
    // Save side: lilv builds its own map/make-path from the directories we
    // hand lilv_state_new_from_instance. Restore side: the blob carries
    // ABSTRACT (cur/-relative) paths, so we supply the mapping back to
    // absolute ourselves. Returned strings are malloc'd - the plugin frees
    // them through freePathCb (or plain free()), per the state spec.
    std::filesystem::path stateDir;
    // A link can make stateDir another session's. Nothing is written there: a
    // restore works on a copy, and a save is refused.
    bool stateDirIsAnothers = false;
    // The folder whose cur/ a restore finds and makes files in: stateDir or that copy.
    std::filesystem::path restoreDir;
    // A failed restore leaves the instance at defaults. Refuse later snapshots
    // from that instance so an ignored restore error cannot rotate away the
    // carried file-backed generations with a default-state save.
    bool stateRestoreFailed = false;
    unsigned refusedPathSerial = 0;
    std::optional<std::set<std::filesystem::path>> linkedInStore;
    // Files the last restore asked for that are not there, named for the user.
    std::vector<std::string> missingStateFiles;
    // One of the user's that has been put back is news when it goes again. One the
    // session had itself goes by its path in the save, and only a restore finds it.
    void dropFilesThatAreBack()
    {
        const auto isBack = [] (const std::string& name)
        {
            const auto file = std::filesystem::u8path (name);
            std::error_code unknown;
            return file.is_absolute() && std::filesystem::exists (file, unknown);
        };
        missingStateFiles.erase (std::remove_if (missingStateFiles.begin(), missingStateFiles.end(), isBack),
                                 missingStateFiles.end());
    }

    // lv2/state.h documents no NULL return from the path callbacks, and plugins
    // fopen what they get back unchecked, so a refusal has to hand over a path
    // anyway. Nothing ever creates the reserved directory this name sits in, so
    // it cannot be opened for reading or created for writing, and it stays
    // inside the slot's state root.
    char* refusedStatePath()
    {
        stateRestoreFailed = true;
        auto root = restoreDir;
        if (root.empty())
        {
            std::error_code ec;
            root = std::filesystem::temp_directory_path (ec);
            if (ec) root = std::filesystem::path ("/");
        }
        const auto refused = root / ".dusk-refused"
                                  / std::to_string (++refusedPathSerial);
        return ::strdup (refused.u8string().c_str());
    }

    static char* absolutePathCb (LV2_State_Map_Path_Handle handle, const char* abstractPath)
    {
        auto* self = static_cast<Impl*> (handle);
        if (abstractPath == nullptr) return self->refusedStatePath();
        const auto absolute = statepaths::toAbsolute (self->restoreDir, abstractPath);
        // A refused blob value must not fall through as the relative string it
        // came in as: the plugin would resolve it against the process working
        // directory and read a file outside the session entirely.
        if (absolute.empty()) return self->refusedStatePath();
        auto& missing = self->missingStateFiles;
        auto name = statepaths::missingFileName (std::filesystem::u8path (absolute),
                                                 [] (const auto& file) { return stateFolders().hold (file); });
        if (! name.empty() && std::find (missing.begin(), missing.end(), name) == missing.end())
            missing.push_back (std::move (name));
        const auto lasting = stateFolders().lastingPath (std::filesystem::u8path (absolute), self->stateDir, self->linkedInStore);
        return lasting.empty() ? self->refusedStatePath() : ::strdup (lasting.u8string().c_str());
    }
    static char* abstractPathCb (LV2_State_Map_Path_Handle handle, const char* absolutePath)
    {
        if (absolutePath == nullptr) return nullptr;
        auto* self = static_cast<Impl*> (handle);
        return ::strdup (statepaths::toAbstract (self->restoreDir, absolutePath).c_str());
    }
    static char* makePathCb (LV2_State_Make_Path_Handle handle, const char* requestedPath)
    {
        auto* self = static_cast<Impl*> (handle);
        if (requestedPath == nullptr) return self->refusedStatePath();
        std::error_code ec;
        const auto path = statepaths::makeRestorePath (
            self->restoreDir, requestedPath, ec);
        return ec ? self->refusedStatePath() : ::strdup (path.u8string().c_str());
    }
    static void freePathCb (LV2_State_Free_Path_Handle, char* path) { ::free (path); }

    // Assemble the full feature list for instantiate: urid map/unmap + the block-size
    // and sample-rate options + boundedBlockLength + worker:schedule. Framework-
    // wrapped plugins REQUIRE options + boundedBlockLength, DAF-built ones the
    // worker as well, and refuse to instantiate without them.
    void assembleFeatures (double sr, int maxBlock)
    {
        optMinBlock = 1;
        optMaxBlock = maxBlock;
        optNominalBlock = maxBlock;
        optSampleRate = (float) sr;
        features = { &mapFeatureStruct, &unmapFeatureStruct,
                     &optionsFeatureStruct, &boundedFeatureStruct,
                     worker.scheduleFeature(), &controlChangeFeature, nullptr };
    }

    // lv2core's isLive, inPlaceBroken and hardRTCapable are properties, not
    // structs a host passes, and plug-ins list them as required features anyway:
    // this host runs in real time, never connects an input and an output port
    // to the same buffer, and needs nothing of a hard-RT-capable plug-in. The
    // state path features are passed to save and restore, where the state
    // extension uses them, rather than to instantiate.
    bool hostProvidesFeature (const char* uri) const
    {
        if (std::strcmp (uri, LV2_CORE__isLive) == 0
            || std::strcmp (uri, LV2_CORE__inPlaceBroken) == 0
            || std::strcmp (uri, LV2_CORE__hardRTCapable) == 0
            || std::strcmp (uri, LV2_STATE__mapPath) == 0
            || std::strcmp (uri, LV2_STATE__makePath) == 0
            || std::strcmp (uri, LV2_STATE__freePath) == 0)
            return true;
        for (const auto* f : features)
            if (f != nullptr && std::strcmp (f->URI, uri) == 0)
                return true;
        return false;
    }

    // The first required feature the host does not provide; empty when none.
    std::string firstMissingRequiredFeature() const
    {
        std::string missing;
        LilvNodes* required = lilv_plugin_get_required_features (plugin);
        if (required == nullptr) return missing;
        LILV_FOREACH (nodes, it, required)
        {
            const char* uri = lilv_node_as_uri (lilv_nodes_get (required, it));
            if (uri != nullptr && ! hostProvidesFeature (uri)) { missing = uri; break; }
        }
        lilv_nodes_free (required);
        return missing;
    }

    // plugin + instance
    LilvWorld*        world  = nullptr;   // owned by the bundle
    const LilvPlugin* plugin = nullptr;   // owned by the bundle's world
    LilvInstance*     instance = nullptr;
    bool   active = false;
    double sampleRate = 0.0;
    int    maxFrames = 0;
    std::atomic<int> latencySamples { 0 };

    hosting::PortLayout layout;

    // Port classification (indices into the plugin's port list).
    std::vector<uint32_t> audioInPorts, audioOutPorts, controlPorts, atomInPorts, atomOutPorts;
    // By port index: an input control port, the only kind a UI or the host writes.
    std::vector<uint8_t> inputControlPorts;
    std::vector<std::size_t> timeAtomInPositions;
    std::vector<uint32_t> otherPorts;   // CV / unclassified - LV2 requires every port connected
    int latencyPortIndex = -1;

    struct ControlRestoreInfo
    {
        float minValue = 0.0f, maxValue = 0.0f;
        bool hasUsableRange = false;
        bool toggled = false, integer = false, enumeration = false;
        std::vector<float> scalePoints;
    };
    // Snapshotted for every input control port, including designated/hidden
    // ports that are deliberately absent from the user parameter surface.
    std::vector<ControlRestoreInfo> controlRestoreInfo;

    // Per-port scratch backing otherPorts: maxFrames floats each, so an audio-rate
    // CV port can safely read silence or sink its output.
    std::vector<std::vector<float>> otherScratch;

    // Baseline audio-port buffers: every audio port is wired to these at activate()
    // so the LV2 every-port-connected invariant holds even if a caller supplies
    // fewer channels than the layout advertises; processBlock re-points the main
    // channels each block. Inputs share the silence, outputs share the sink.
    std::vector<float> audioSilence, audioSink;

    // Both the UI and a plug-in recalling a preset can change the value a
    // capture must see, even when a bypassed slot gets no more audio blocks.
    std::vector<std::atomic<float>> controlTargets;
    std::atomic<bool> controlsPending { false };

    // On the first run after a restore a DAF plug-in publishes its controls. They
    // are the ones saved, give or take what the text of the state and the steps
    // of the plug-in round off, so nobody has edited anything.
    bool answeringRestore = false;

    // How many presets had been sent when each input was last written: a preset
    // replaces what the user set before it and nothing they set after it.
    std::vector<std::atomic<std::uint64_t>> writtenAfter;
    std::uint64_t presetsQueued = 0;   // message thread

    // The rest of this belongs to whoever runs the plug-in: the audio thread, or
    // the message thread with no block in flight.
    std::uint64_t presetsDelivered = 0;

    // A preset changes the controls behind the ports. In the first run after its
    // worker is done with one, a DAF plug-in asks for the values it has now. On the
    // ports they would overwrite another preset that got in meanwhile, so they stay
    // off until the last one a run brought is answered for. The run after that shows
    // them, and until then the next preset waits. A restored state is answered the
    // same way.
    enum class Recall { settled, answered, working, delivered };
    Recall recall = Recall::settled;
    std::uint64_t recallWork = 0;   // Lv2Worker::requestsSoFar, the preset's included

    // By port index, for the inputs.
    struct Input
    {
        float has = 0.0f;     // its value in the plug-in since the last run
        float shown = 0.0f;   // what that run found on the port
    };
    std::vector<Input> inputs;
    bool portsWritten = false;   // since the last run

    bool needsRunFor (uint32_t port) const noexcept
    {
        return inputControlPorts[port] != 0
            && ! sameValue (inputs[port].has, controlTargets[port].load (std::memory_order_relaxed));
    }

    static ControlChangeRequest::Status requestControlChange (void* handle, uint32_t port, float value) noexcept
    {
        auto& self = *static_cast<Impl*> (handle);
        if (port >= self.controlTargets.size() || ! self.inputControlPorts[port])
            return ControlChangeRequest::invalidPort;
        double requested = value;
        if (! self.normalizeRestoredControlValue (port, requested))
            return ControlChangeRequest::declined;
        const auto wanted = (float) requested;
        float current = std::exchange (self.inputs[port].has, wanted);
        // The answer to a preset names every control, also one the user has moved
        // since they chose it.
        const bool movedSincePreset = self.recall == Recall::working && ! self.answeringRestore
            && self.writtenAfter[port].load (std::memory_order_relaxed) >= self.presetsDelivered;
        // Decline a request for an input the user moved since the plug-in had it
        // last. Theirs goes back to the plug-in, which has its own by now.
        if (movedSincePreset || ! self.controlTargets[port].compare_exchange_strong (current, wanted))
        {
            self.controlsPending.store (true, std::memory_order_release);
            return ControlChangeRequest::declined;
        }
        if (! sameValue (current, wanted))
        {
            self.controlsPending.store (true, std::memory_order_release);
            if (! self.answeringRestore) self.markStateChanged();
        }
        return ControlChangeRequest::success;
    }

    void runInstance (uint32_t numFrames) noexcept
    {
        if (portsWritten)
            for (const auto idx : controlPorts)
                if (inputControlPorts[idx] && ! sameValue (portValues[idx], inputs[idx].shown))
                    inputs[idx] = { portValues[idx], portValues[idx] };
        portsWritten = false;
        const bool answers = recall == Recall::working && worker.hasFinished (recallWork);
        worker.beginRun();
        lilv_instance_run (instance, numFrames);
        answeringRestore = false;
        if (recall == Recall::delivered)
        {
            recall = Recall::working;
            recallWork = worker.requestsSoFar();
        }
        else if (answers)
            recall = Recall::answered;
        else if (recall == Recall::answered)
            recall = Recall::settled;
    }

    // Input control ports + patch:writable float properties as a parameter
    // surface (MIDI bindings / MIDI Learn). Patch-property ids carry the high
    // bit so they can't collide with port indices.
    static constexpr uint32_t kPatchIdFlag = 0x80000000u;
    std::vector<ParamInfo> params;
    std::atomic<int64_t>   lastTouchedParam { -1 };   // index into params

    int paramIndexForId (uint32_t id) const noexcept
    {
        for (size_t i = 0; i < params.size(); ++i)
            if (params[i].id == id) return (int) i;
        return -1;
    }

    // Only the message thread grows or reuses a slot's storage. The audio
    // thread leaves an event at the front until it fits, in submission order.
    struct QueuedAtom
    {
        std::vector<uint8_t> data;
        bool changesState = false, isPreset = false;
        // The property a message gives a float, and where in it that value is.
        LV2_URID property = 0;
        std::ptrdiff_t valueAt = 0;

        size_t size() const noexcept { return sizeof (QueuedAtom) + data.size(); }
    };
    std::array<QueuedAtom, 256> atoms;
    dusk::SpscIndexFifo atomRing { (int) atoms.size() };

    // Message thread: what the ring has no room for. An editor goes on sending while
    // its insert is bypassed or asleep and runs no blocks. The limit keeps one that
    // sends all by itself from filling the memory.
    static constexpr size_t kMostWaitingBytes = 1u << 24;
    std::deque<QueuedAtom> waitingAtoms;
    size_t waitingBytes = 0;

    bool hasQueuedAtoms() const noexcept { return atomRing.getNumReady() != 0 || ! waitingAtoms.empty(); }

    void moveWaitingAtoms() noexcept
    {
        while (! waitingAtoms.empty())
        {
            int at, count, second, rest;
            atomRing.prepareToWrite (1, at, count, second, rest);
            if (count == 0) return;
            waitingBytes -= waitingAtoms.front().size();
            atoms[(size_t) at] = std::move (waitingAtoms.front());
            waitingAtoms.pop_front();
            atomRing.finishedWrite (1);
        }
    }

    // How the editor of a DAF or DPF plug-in sends a state, a whole preset for one:
    // the key and the value, each with its terminator. What comes before the type's
    // name is the plug-in's to choose. Message thread.
    bool isKeyValueState (LV2_URID type)
    {
        const char* uri = urids.unmap (type);
        return uri != nullptr && dusk::text::endsWith (uri, "KeyValueState");
    }

    struct PatchSet { LV2_URID property = 0; const float* value = nullptr; };

    // The property a message sets, 0 when it is not a patch:Set, and the value it
    // gives it if that is a float.
    PatchSet readPatchSet (const LV2_Atom* atom) const noexcept
    {
        PatchSet set;
        if (atom->type != uridObject || atom->size < sizeof (LV2_Atom_Object_Body)) return set;
        const auto* object = reinterpret_cast<const LV2_Atom_Object*> (atom);
        if (object->body.otype != uridPatchSet) return set;
        const LV2_Atom* property = nullptr;
        const LV2_Atom* value = nullptr;
        lv2_atom_object_get (object, uridPatchProperty, &property, uridPatchValue, &value, 0);
        if (property == nullptr || property->type != uridUridType) return set;
        set.property = reinterpret_cast<const LV2_Atom_URID*> (property)->body;
        if (value != nullptr && value->type == uridFloat)
            set.value = &reinterpret_cast<const LV2_Atom_Float*> (value)->body;
        return set;
    }

    // A knob moved on and on takes one place among the waiting messages: its newest
    // value replaces the one before, unless something other than a value came between.
    void replaceEarlierValue() noexcept
    {
        auto& newest = waitingAtoms.back();
        if (newest.property == 0) return;
        const auto at = newest.valueAt, rest = at + (std::ptrdiff_t) sizeof (float);
        const auto replaces = [&] (const QueuedAtom& earlier)
        {
            return earlier.property == newest.property && earlier.valueAt == at
                && earlier.data.size() == newest.data.size()
                && std::equal (newest.data.begin(), newest.data.begin() + at, earlier.data.begin())
                && std::equal (newest.data.begin() + rest, newest.data.end(), earlier.data.begin() + rest);
        };
        for (auto i = waitingAtoms.size() - 1; i-- > 0 && waitingAtoms[i].property != 0;)
        {
            if (! replaces (waitingAtoms[i])) continue;
            newest.changesState = newest.changesState || waitingAtoms[i].changesState;
            waitingBytes -= waitingAtoms[i].size();
            waitingAtoms.erase (waitingAtoms.begin() + (std::ptrdiff_t) i);
            return;
        }
    }

    bool queueAtom (const void* data, uint32_t size, bool changesState) noexcept
    {
        if (size == 0 || size > Lv2Worker::kRingBytes - sizeof (uint32_t)
            || waitingBytes >= kMostWaitingBytes)
            return false;
        const auto* bytes = static_cast<const uint8_t*> (data);
        const auto* atom = static_cast<const LV2_Atom*> (data);
        QueuedAtom message;
        message.changesState = changesState;
        message.isPreset = changesState && isKeyValueState (atom->type);
        if (const auto set = readPatchSet (atom); set.value != nullptr)
        {
            message.property = set.property;
            message.valueAt = reinterpret_cast<const uint8_t*> (set.value) - bytes;
        }
        try
        {
            message.data.assign (bytes, bytes + size);
            waitingAtoms.push_back (std::move (message));
        }
        catch (const std::bad_alloc&) { return false; }
        waitingBytes += waitingAtoms.back().size();
        if (waitingAtoms.back().isPreset) ++presetsQueued;
        replaceEarlierValue();
        moveWaitingAtoms();
        return true;
    }

    uint32_t forgePatchSet (LV2_URID property, float value,
                            uint8_t* data, size_t capacity) noexcept
    {
        LV2_Atom_Forge forge;
        lv2_atom_forge_init (&forge, &mapFeature);
        lv2_atom_forge_set_buffer (&forge, data, capacity);
        LV2_Atom_Forge_Frame frame;
        if (lv2_atom_forge_object (&forge, &frame, 0, uridPatchSet) == 0) return 0;
        lv2_atom_forge_key (&forge, uridPatchProperty);
        lv2_atom_forge_urid (&forge, property);
        lv2_atom_forge_key (&forge, uridPatchValue);
        lv2_atom_forge_float (&forge, value);
        lv2_atom_forge_pop (&forge, &frame);
        const auto* atom = reinterpret_cast<const LV2_Atom*> (data);
        const auto size = (uint32_t) sizeof (LV2_Atom) + atom->size;
        return size <= capacity ? size : 0;
    }

    uint32_t forgePatchGet (uint8_t* data, size_t capacity) noexcept
    {
        LV2_Atom_Forge forge;
        lv2_atom_forge_init (&forge, &mapFeature);
        lv2_atom_forge_set_buffer (&forge, data, capacity);
        LV2_Atom_Forge_Frame frame;
        if (lv2_atom_forge_object (&forge, &frame, 0, uridPatchGet) == 0) return 0;
        lv2_atom_forge_pop (&forge, &frame);
        const auto* atom = reinterpret_cast<const LV2_Atom*> (data);
        const auto size = (uint32_t) sizeof (LV2_Atom) + atom->size;
        return size <= capacity ? size : 0;
    }

    uint32_t forgeTimePosition (const dusk::TransportPosition& position,
                                uint8_t* data, size_t capacity) const noexcept
    {
        auto forge = timeForge;
        lv2_atom_forge_set_buffer (&forge, data, capacity);
        LV2_Atom_Forge_Frame frame;
        if (lv2_atom_forge_object (&forge, &frame, 0, uridTimePosition) == 0) return 0;
        lv2_atom_forge_key (&forge, uridTimeFrame);
        lv2_atom_forge_long (&forge, position.timeInSamples);
        lv2_atom_forge_key (&forge, uridTimeSpeed);
        lv2_atom_forge_float (&forge, position.isPlaying || position.isRecording ? 1.0f : 0.0f);
        if (std::isfinite (sampleRate) && sampleRate > 0.0
            && sampleRate <= (double) std::numeric_limits<float>::max())
        {
            lv2_atom_forge_key (&forge, uridTimeFramesPerSecond);
            lv2_atom_forge_float (&forge, (float) sampleRate);
        }
        if (position.timeSignatureNumerator > 0 && position.timeSignatureDenominator > 0)
        {
            const double beatScale = (double) position.timeSignatureDenominator / 4.0;
            const double beat = position.ppqPosition * beatScale;
            const double bar = std::floor (beat / (double) position.timeSignatureNumerator);
            if (std::isfinite (beat) && bar >= -9223372036854775808.0 && bar < 9223372036854775808.0)
            {
                lv2_atom_forge_key (&forge, uridTimeBeat);
                lv2_atom_forge_double (&forge, beat);
                lv2_atom_forge_key (&forge, uridTimeBar);
                lv2_atom_forge_long (&forge, (std::int64_t) bar);
                lv2_atom_forge_key (&forge, uridTimeBarBeat);
                lv2_atom_forge_float (&forge, (float) (beat - bar * (double) position.timeSignatureNumerator));
            }
            lv2_atom_forge_key (&forge, uridTimeBeatUnit);
            lv2_atom_forge_int (&forge, position.timeSignatureDenominator);
            lv2_atom_forge_key (&forge, uridTimeBeatsPerBar);
            lv2_atom_forge_float (&forge, (float) position.timeSignatureNumerator);
            const double tempo = position.bpm * beatScale;
            if (std::isfinite (tempo) && tempo > 0.0
                && tempo <= (double) std::numeric_limits<float>::max())
            {
                lv2_atom_forge_key (&forge, uridTimeBeatsPerMinute);
                lv2_atom_forge_float (&forge, (float) tempo);
            }
        }
        lv2_atom_forge_pop (&forge, &frame);
        const auto* atom = reinterpret_cast<const LV2_Atom*> (data);
        const auto size = (uint32_t) sizeof (LV2_Atom) + atom->size;
        return size <= capacity ? size : 0;
    }

    // Which atomInPorts entry takes injected events: the lv2:control-designated
    // port, else the first atom input.
    int controlAtomInPos = 0;
    // Mirrors it for the plugin's outgoing patch responses (-1 = no atom output).
    int controlAtomOutPos = -1;

    // Plugin -> host property feedback (audio-thread parse of the control atom
    // output, drained into patchShadow on the message thread). Size this once
    // from the declared float patch surface: one generic patch:Get may return
    // every property in a single patch:Put, so a fixed queue silently truncates
    // otherwise-valid large plug-ins. Many blocks run between two drains, each
    // able to echo a value, and an overflow drops the newest one and leaves the
    // read-back stale, so the queue also holds a burst of single reports.
    // answersRequest marks a value sent in the run that delivered a patch:Get:
    // a report of state, not a change to it.
    static constexpr size_t kPatchFeedbackBurst = 256;
    struct PatchFeedback { LV2_URID prop; float value; bool answersRequest; };
    class PatchFeedbackRing
    {
    public:
        void configure (size_t itemCapacity)
        {
            slots.assign (std::max<size_t> (2, itemCapacity + 1), {});
            writeIdx.store (0, std::memory_order_relaxed);
            readIdx.store (0, std::memory_order_relaxed);
        }

        bool push (const PatchFeedback& value) noexcept
        {
            const size_t capacity = slots.size();
            if (capacity < 2) return false;
            const size_t write = writeIdx.load (std::memory_order_relaxed);
            const size_t next = (write + 1) % capacity;
            if (next == readIdx.load (std::memory_order_acquire)) return false;
            slots[write] = value;
            writeIdx.store (next, std::memory_order_release);
            return true;
        }

        template <typename Fn>
        void drain (Fn&& fn) noexcept
        {
            const size_t capacity = slots.size();
            if (capacity < 2) return;
            size_t read = readIdx.load (std::memory_order_relaxed);
            const size_t write = writeIdx.load (std::memory_order_acquire);
            while (read != write)
            {
                fn (slots[read]);
                read = (read + 1) % capacity;
            }
            readIdx.store (read, std::memory_order_release);
        }

    private:
        std::vector<PatchFeedback> slots;
        std::atomic<size_t> writeIdx { 0 };
        std::atomic<size_t> readIdx { 0 };
    };

    PatchFeedbackRing patchOutRing;
    std::unordered_set<LV2_URID> patchPropertyUrids;
    std::atomic<uint32_t> patchFeedbackOverflows { 0 };
    std::atomic<bool> patchRefreshPending { false };
    std::atomic<bool> changeFeedbackDropped { false };

    void queuePatchFeedback (LV2_URID property, float value, bool answersRequest) noexcept
    {
        // A generic patch:Get may include readable or internal properties that
        // are not part of the host's declared parameter surface. They cannot
        // update a parameter and must not consume capacity reserved for one.
        if (patchPropertyUrids.find (property) == patchPropertyUrids.end()) return;
        if (! patchOutRing.push ({ property, value, answersRequest }))
        {
            patchFeedbackOverflows.fetch_add (1, std::memory_order_relaxed);
            if (! answersRequest)
                changeFeedbackDropped.store (true, std::memory_order_release);
            patchRefreshPending.store (true, std::memory_order_release);
        }
    }

    // Audio thread. Queue one patch:Set / patch:Put object's float properties.
    void queuePatchObject (const LV2_Atom_Object* obj, bool answersRequest) noexcept
    {
        if (const auto set = readPatchSet (&obj->atom); set.value != nullptr)
            queuePatchFeedback (set.property, *set.value, answersRequest);
        else if (obj->body.otype == uridPatchPut)
        {
            const LV2_Atom* bodyAtom = nullptr;
            lv2_atom_object_get (obj, uridPatchBody, &bodyAtom, 0);
            if (bodyAtom == nullptr || bodyAtom->type != uridObject) return;
            const auto* body = reinterpret_cast<const LV2_Atom_Object*> (bodyAtom);
            LV2_ATOM_OBJECT_FOREACH (body, p)
                if (p->value.type == uridFloat)
                    queuePatchFeedback (
                        p->key,
                        reinterpret_cast<const LV2_Atom_Float*> (&p->value)->body,
                        answersRequest);
        }
    }

    // The block runners below are shared by processBlock and the capture flush:
    // the audio thread, or the message thread with no block in flight.

    // DAF and DPF plug-ins take a control for moved when its port has changed since the
    // last run, by more than a float's epsilon. A value of the user's that was on the
    // port all along, while the plug-in went on to one of its own, would pass for
    // untouched. So would any after a restore, since nobody knows what the plug-in
    // compares the first run's ports with. Its own value goes there for one run then,
    // and the user's after it.
    void applyQueuedPortWrites() noexcept
    {
        if (! controlsPending.exchange (false, std::memory_order_acquire)) return;
        bool goesOn = false;
        for (const auto idx : controlPorts)
        {
            if (! inputControlPorts[idx]) continue;
            const auto [has, shown] = inputs[idx];
            const float target = controlTargets[idx].load (std::memory_order_relaxed);
            float next = target;
            if (sameValue (has, target))
            {
                if (recall >= Recall::working) next = shown;   // see Recall
            }
            else if (answeringRestore || (! sameValue (has, shown)
                                          && std::abs (shown - target) <= std::numeric_limits<float>::epsilon()))
                next = has;
            goesOn = goesOn || ! sameValue (next, target);
            portValues[idx] = next;
        }
        if (goesOn) controlsPending.store (true, std::memory_order_relaxed);
        portsWritten = true;
    }

    // How many of the queued presets the next run may bring. None while the last one
    // is unsettled, or a value the user set before them unseen: the plug-in reads its
    // ports after its messages, and could put that value on top of the preset. And
    // none past one the user has set a control after, whose answer comes first.
    std::uint64_t presetsForNextRun() const noexcept
    {
        if (recall != Recall::settled) return 0;
        auto last = std::numeric_limits<std::uint64_t>::max();
        for (const auto idx : controlPorts)
        {
            const auto after = writtenAfter[idx].load (std::memory_order_relaxed);
            if (after > presetsDelivered) last = std::min (last, after);
            else if (needsRunFor (idx)) return 0;
        }
        return last - presetsDelivered;
    }

    void resetAtomInputs() noexcept
    {
        for (size_t input = 0; input < atomInPorts.size(); ++input)
        {
            auto* sequence = reinterpret_cast<LV2_Atom_Sequence*> (atomBuffers[input].data());
            sequence->atom.type = uridSequence;
            sequence->atom.size = sizeof (LV2_Atom_Sequence_Body);
            sequence->body.unit = 0;
            sequence->body.pad = 0;
        }
    }

    std::vector<uint8_t>& controlInBuffer() noexcept { return atomBuffers[(size_t) controlAtomInPos]; }

    bool appendControlEvent (int64_t frames, uint32_t type, const uint8_t* data,
                             uint32_t size, size_t limit) noexcept
    {
        auto& buf = controlInBuffer();
        auto* seq = reinterpret_cast<LV2_Atom_Sequence*> (buf.data());
        const uint32_t padded = lv2_atom_pad_size ((uint32_t) sizeof (LV2_Atom_Event) + size);
        const uint32_t used   = (uint32_t) sizeof (LV2_Atom) + seq->atom.size;
        if (used + padded > limit) return false;
        auto* ev = reinterpret_cast<LV2_Atom_Event*> (buf.data() + used);
        ev->time.frames = frames;
        ev->body.size   = size;
        ev->body.type   = type;
        std::memcpy (ev + 1, data, size);
        seq->atom.size += padded;
        return true;
    }

    struct DeliveredAtoms { bool changesState = false, requestsValues = false, noRoom = false; };

    // The queued host and editor atoms open the block at frame 0, leaving
    // `reserved` bytes of the buffer free. noRoom: not even the first fits.
    DeliveredAtoms appendQueuedAtoms (size_t reserved) noexcept
    {
        DeliveredAtoms delivered;
        const size_t limit = controlInBuffer().size() - reserved;
        size_t workerRoom = worker.requestSpace();
        int at, count, second, rest;
        atomRing.prepareToRead ((int) atoms.size(), at, count, second, rest);
        int consumed = 0;
        std::uint64_t presets = 0, presetsAllowed = 0;
        for (; consumed < count + rest; ++consumed)
        {
            const auto& blob = atoms[(size_t) (consumed < count ? at + consumed : second + consumed - count)];
            if (blob.isPreset)
            {
                if (presets == 0) presetsAllowed = presetsForNextRun();
                if (presets == presetsAllowed) break;
            }
            const auto* atom = reinterpret_cast<const LV2_Atom*> (blob.data.data());
            const size_t request = sizeof (uint32_t) + blob.data.size();
            if (request > workerRoom || ! appendControlEvent (0, atom->type, blob.data.data() + sizeof (LV2_Atom),
                                                              atom->size, limit))
            {
                delivered.noRoom = consumed == 0;
                break;
            }
            workerRoom -= request;
            if (blob.isPreset) ++presets;
            delivered.changesState = delivered.changesState || blob.changesState;
            delivered.requestsValues = delivered.requestsValues
                || (atom->type == uridObject
                    && reinterpret_cast<const LV2_Atom_Object*> (atom)->body.otype == uridPatchGet);
        }
        if (consumed != 0) atomRing.finishedRead (consumed);
        if (presets != 0)
        {
            presetsDelivered += presets;
            recall = Recall::delivered;
        }
        return delivered;
    }

    // Re-advertise output-atom capacity before every run(): the plugin overwrites
    // atom->size with the bytes it wrote last block, so without this the buffer
    // reads as monotonically shrinking (never-recovering) capacity. Output atom
    // buffers follow the input ones in atomBuffers (inputs connected first).
    void readyAtomOutputs() noexcept
    {
        for (size_t i = atomInPorts.size(); i < atomBuffers.size(); ++i)
        {
            auto* atom = reinterpret_cast<LV2_Atom*> (atomBuffers[i].data());
            atom->type = atomChunkType;
            atom->size = (uint32_t) (atomBuffers[i].size() - sizeof (LV2_Atom));
        }
    }

    // After run(): stage the float properties the plug-in reports (its own UI,
    // a preset it loaded) for the message-thread read-back, and say whether it
    // announced a state change the host cannot otherwise see.
    bool collectPluginMessages (bool answeringRequest) noexcept
    {
        if (controlAtomOutPos < 0) return false;
        const auto& buf = atomBuffers[atomInPorts.size() + (size_t) controlAtomOutPos];
        const auto* seq = reinterpret_cast<const LV2_Atom_Sequence*> (buf.data());
        if (seq->atom.type != uridSequence) return false;
        bool stateChanged = false;
        LV2_ATOM_SEQUENCE_FOREACH (seq, ev)
        {
            if (ev->body.type != uridObject) continue;
            const auto* obj = reinterpret_cast<const LV2_Atom_Object*> (&ev->body);
            if (obj->body.otype == uridStateChanged)
                stateChanged = true;
            else
                queuePatchObject (obj, answeringRequest);
        }
        return stateChanged;
    }

    // Last host/UI-written value per patch property (message thread) - the
    // read-back source until patch:Put parsing exists.
    std::unordered_map<LV2_URID, float> patchShadow;

    // Persistent per-port float storage; control ports are connected to these once
    // and hold their (default) value across blocks. Sized to the port count.
    std::vector<float> portValues;
    float savedPortValue = 0.0f;   // getPortValue's, which lilv copies at once

    // One atom buffer per atom port: inputs first (empty sequences), then outputs
    // (chunk-capacity buffers). atomChunkType re-advertises output capacity per block.
    std::vector<std::vector<uint8_t>> atomBuffers;
    LV2_URID atomChunkType = 0;

    void releaseAttachedEditors()
    {
        auto hooks = std::exchange (editorReleaseHooks, {});
        for (const auto& registration : hooks)
            if (auto hook = registration.lock(); hook != nullptr && *hook)
                (*hook)();
    }

    void freeInstance()
    {
        releaseAttachedEditors();
        // The worker thread must be gone before the plugin it calls into, and a
        // request queued for this instance must never reach the next one.
        worker.stop();
        if (instance != nullptr)
        {
            if (active)
            {
                const Lv2Worker::HostCallScope hostCall (worker);
                lilv_instance_deactivate (instance);
            }
            worker.detach();
            lilv_instance_free (instance);
            instance = nullptr;
            // The instance an editor captured instance-access / data-access
            // handles from is gone; every teardown path has to mark that embed
            // stale, not just reactivate's.
            instanceEpoch.fetch_add (1, std::memory_order_release);
        }
        active = false;
    }

    // Filled at create(); lilv's state save/restore resolves every port by symbol,
    // so this lookup runs once per port per save - keep it O(1).
    std::unordered_map<std::string, uint32_t> portIndexBySymbol;

    int portIndexForSymbol (const char* symbol) const
    {
        if (symbol == nullptr) return -1;
        const auto it = portIndexBySymbol.find (symbol);
        return it != portIndexBySymbol.end() ? (int) it->second : -1;
    }

    bool normalizeRestoredControlValue (size_t index, double& value) const noexcept
    {
        if (index >= controlRestoreInfo.size() || ! std::isfinite (value)) return false;
        const auto& info = controlRestoreInfo[index];
        if (! info.hasUsableRange)
            return ! info.toggled && ! info.integer && ! info.enumeration;

        value = std::clamp (value, (double) info.minValue, (double) info.maxValue);
        if (info.toggled)
        {
            if (info.minValue > 0.0f || info.maxValue < 1.0f) return false;
            value = value > 0.0f ? 1.0f : 0.0f;
        }
        else if (info.enumeration)
        {
            if (info.scalePoints.empty()) return false;
            value = *std::min_element (
                info.scalePoints.begin(), info.scalePoints.end(),
                [value] (float a, float b)
                { return std::abs (a - value) < std::abs (b - value); });
        }
        else if (info.integer)
        {
            const double integerMin = std::ceil ((double) info.minValue);
            const double integerMax = std::floor ((double) info.maxValue);
            if (integerMin > integerMax) return false;
            value = std::clamp (std::round (value), integerMin, integerMax);
        }
        return true;
    }

    // lilv state callbacks (message thread; save/restore are fenced by the caller
    // when the instance is live, same contract as activate/deactivate).
    static const void* getPortValue (const char* symbol, void* userData,
                                     uint32_t* size, uint32_t* type)
    {
        auto* self = static_cast<Impl*> (userData);
        const int idx = self->portIndexForSymbol (symbol);
        if (idx < 0 || (size_t) idx >= self->portValues.size())
        { *size = 0; *type = 0; return nullptr; }
        *size = sizeof (float);
        *type = self->uridFloat;
        self->savedPortValue = self->inputControlPorts[(size_t) idx]
            ? self->controlTargets[(size_t) idx].load() : self->portValues[(size_t) idx];
        return &self->savedPortValue;
    }

    static void setPortValue (const char* symbol, void* userData,
                              const void* value, uint32_t size, uint32_t type)
    {
        auto* self = static_cast<Impl*> (userData);
        const int idx = self->portIndexForSymbol (symbol);
        if (idx < 0 || (size_t) idx >= self->portValues.size() || value == nullptr)
            return;

        // States written by other hosts may carry any numeric atom type.
        double v = 0.0;
        if      (type == self->uridFloat  && size >= sizeof (float))   v = (double) *static_cast<const float*> (value);
        else if (type == self->uridDouble && size >= sizeof (double))  v = *static_cast<const double*> (value);
        else if (type == self->uridInt    && size >= sizeof (int32_t)) v = (double) *static_cast<const int32_t*> (value);
        else if (type == self->uridLong   && size >= sizeof (int64_t)) v = (double) *static_cast<const int64_t*> (value);
        else return;
        if (! self->normalizeRestoredControlValue ((size_t) idx, v)) return;
        const auto restoredValue = (float) v;
        if (! std::isfinite (restoredValue)) return;
        self->portValues[(size_t) idx] = restoredValue;
        if (self->inputControlPorts[(size_t) idx])
        {
            self->controlTargets[(size_t) idx].store (restoredValue);
            self->inputs[(size_t) idx] = { restoredValue, restoredValue };
        }
    }
};

Lv2Instance::Lv2Instance() : impl (std::make_unique<Impl>()) { impl->buildUridFeatures(); }
Lv2Instance::~Lv2Instance() { impl->freeInstance(); }

const hosting::PortLayout& Lv2Instance::portLayout() const noexcept { return impl->layout; }
bool Lv2Instance::isActive() const noexcept { return impl->active; }
int  Lv2Instance::getLatencySamples() const noexcept { return impl->latencySamples.load (std::memory_order_relaxed); }

bool Lv2Instance::create (const Lv2Bundle& bundle, const std::string& uri, std::string& errorOut)
{
    impl->freeInstance();
    impl->stateRestoreFailed = false;
    impl->plugin = static_cast<const LilvPlugin*> (bundle.pluginByUri (uri));
    if (impl->plugin == nullptr) { errorOut = "plugin URI not found in bundle: " + uri; return false; }

    auto* world = static_cast<LilvWorld*> (bundle.world());
    impl->world = world;
    LilvNode* audioClass   = lilv_new_uri (world, LV2_CORE__AudioPort);
    LilvNode* controlClass = lilv_new_uri (world, LV2_CORE__ControlPort);
    LilvNode* inputClass   = lilv_new_uri (world, LV2_CORE__InputPort);
    LilvNode* atomClass    = lilv_new_uri (world, LV2_ATOM__AtomPort);
    LilvNode* timePosition = lilv_new_uri (world, LV2_TIME__Position);
    LilvNode* latencyDesig = lilv_new_uri (world, LV2_CORE__latency);
    const uint32_t numPorts = lilv_plugin_get_num_ports (impl->plugin);

    impl->audioInPorts.clear();  impl->audioOutPorts.clear();
    impl->controlPorts.clear();  impl->atomInPorts.clear(); impl->atomOutPorts.clear();
    impl->timeAtomInPositions.clear();
    impl->otherPorts.clear();
    impl->portIndexBySymbol.clear();
    impl->controlRestoreInfo.assign ((size_t) numPorts, {});
    impl->inputControlPorts.assign ((size_t) numPorts, 0);
    impl->controlTargets.clear();
    impl->latencyPortIndex = -1;

    for (uint32_t i = 0; i < numPorts; ++i)
    {
        const LilvPort* port = lilv_plugin_get_port_by_index (impl->plugin, i);
        const bool isInput = lilv_port_is_a (impl->plugin, port, inputClass);
        if (const LilvNode* sym = lilv_port_get_symbol (impl->plugin, port))
            impl->portIndexBySymbol.emplace (lilv_node_as_string (sym), i);

        if (lilv_port_is_a (impl->plugin, port, audioClass))
            (isInput ? impl->audioInPorts : impl->audioOutPorts).push_back (i);
        else if (lilv_port_is_a (impl->plugin, port, controlClass))
        {
            impl->controlPorts.push_back (i);
            impl->inputControlPorts[(size_t) i] = isInput ? 1 : 0;
        }
        else if (lilv_port_is_a (impl->plugin, port, atomClass))
        {
            if (isInput && lilv_port_supports_event (impl->plugin, port, timePosition))
                impl->timeAtomInPositions.push_back (impl->atomInPorts.size());
            (isInput ? impl->atomInPorts : impl->atomOutPorts).push_back (i);
        }
        else
            impl->otherPorts.push_back (i);   // CV / unknown -> scratch in activate()
    }

    // Input control ports double as the parameter surface (MIDI bindings /
    // MIDI Learn). Snapshot name + range + steppedness now so later reads
    // never touch lilv.
    impl->params.clear();
    impl->patchPropertyUrids.clear();
    impl->lastTouchedParam.store (-1, std::memory_order_relaxed);
    {
        LilvNode* toggledProp  = lilv_new_uri (world, LV2_CORE__toggled);
        LilvNode* integerProp  = lilv_new_uri (world, LV2_CORE__integer);
        LilvNode* enumProp     = lilv_new_uri (world, LV2_CORE__enumeration);
        LilvNode* designation  = lilv_new_uri (world, LV2_CORE_PREFIX "designation");
        LilvNode* notOnGuiProp = lilv_new_uri (world, LV2_PORT_PROPS_PREFIX "notOnGUI");
        for (uint32_t i : impl->controlPorts)
        {
            const LilvPort* port = lilv_plugin_get_port_by_index (impl->plugin, i);
            if (! lilv_port_is_a (impl->plugin, port, inputClass))
                continue;   // output control ports (meters, lv2:latency) aren't parameters

            auto& restore = impl->controlRestoreInfo[(size_t) i];
            float defaultValue = 0.0f;
            LilvNode* def = nullptr; LilvNode* mn = nullptr; LilvNode* mx = nullptr;
            lilv_port_get_range (impl->plugin, port, &def, &mn, &mx);
            if (mn  != nullptr) { restore.minValue = lilv_node_as_float (mn); lilv_node_free (mn); }
            if (mx  != nullptr) { restore.maxValue = lilv_node_as_float (mx); lilv_node_free (mx); }
            if (def != nullptr) { defaultValue = lilv_node_as_float (def);    lilv_node_free (def); }
            restore.hasUsableRange = std::isfinite (restore.minValue)
                                  && std::isfinite (restore.maxValue)
                                  && restore.minValue < restore.maxValue;
            restore.toggled = lilv_port_has_property (impl->plugin, port, toggledProp);
            restore.integer = lilv_port_has_property (impl->plugin, port, integerProp);
            restore.enumeration = lilv_port_has_property (impl->plugin, port, enumProp);
            if (restore.enumeration)
            {
                if (LilvScalePoints* points = lilv_port_get_scale_points (impl->plugin, port))
                {
                    LILV_FOREACH (scale_points, point, points)
                    {
                        const auto* scalePoint = lilv_scale_points_get (points, point);
                        const float v = lilv_node_as_float (
                            lilv_scale_point_get_value (scalePoint));
                        if (std::isfinite (v) && restore.hasUsableRange
                            && v >= restore.minValue && v <= restore.maxValue)
                            restore.scalePoints.push_back (v);
                    }
                    lilv_scale_points_free (points);
                    std::sort (restore.scalePoints.begin(), restore.scalePoints.end());
                    restore.scalePoints.erase (
                        std::unique (restore.scalePoints.begin(), restore.scalePoints.end()),
                        restore.scalePoints.end());
                }
            }

            // Designated ports (lv2:enabled, lv2:freeWheeling, time/transport
            // feeds) are host-managed, not user parameters; notOnGUI ports are
            // hidden by the plugin's own request. JUCE-wrapped LV2s expose ONLY
            // such ports - their real parameters ride atom patch messages, which
            // this surface doesn't cover (yet).
            if (LilvNodes* desig = lilv_port_get_value (impl->plugin, port, designation))
            {
                const bool designated = lilv_nodes_size (desig) > 0;
                lilv_nodes_free (desig);
                if (designated) continue;
            }
            if (lilv_port_has_property (impl->plugin, port, notOnGuiProp))
                continue;
            ParamInfo p;
            p.id = i;
            if (LilvNode* nm = lilv_port_get_name (impl->plugin, port))
            {
                p.name = lilv_node_as_string (nm);
                lilv_node_free (nm);
            }
            p.minValue = restore.minValue;
            p.maxValue = restore.maxValue;
            p.defaultValue = defaultValue;
            if (! (p.minValue < p.maxValue)) { p.minValue = 0.0f; p.maxValue = 1.0f; }
            p.stepped = restore.toggled || restore.integer || restore.enumeration;
            impl->params.push_back (std::move (p));
        }
        lilv_node_free (notOnGuiProp);

        // patch:writable float properties join the surface - JUCE-built LV2s
        // expose ALL their parameters this way (their control ports are only
        // the designated host-managed ones). Non-float ranges (paths, strings)
        // aren't parameters and are skipped.
        LilvNode* patchWritable = lilv_new_uri (world, LV2_PATCH__writable);
        LilvNode* rdfsLabel     = lilv_new_uri (world, "http://www.w3.org/2000/01/rdf-schema#label");
        LilvNode* rdfsRange     = lilv_new_uri (world, "http://www.w3.org/2000/01/rdf-schema#range");
        LilvNode* atomFloat     = lilv_new_uri (world, LV2_ATOM__Float);
        LilvNode* lv2Min        = lilv_new_uri (world, LV2_CORE__minimum);
        LilvNode* lv2Max        = lilv_new_uri (world, LV2_CORE__maximum);
        LilvNode* lv2Default    = lilv_new_uri (world, LV2_CORE__default);
        LilvNode* portPropPred  = lilv_new_uri (world, LV2_CORE_PREFIX "portProperty");
        if (LilvNodes* props = lilv_world_find_nodes (world,
                                   lilv_plugin_get_uri (impl->plugin), patchWritable, nullptr))
        {
            // lilv does not define an iteration order for a node collection, so the
            // properties come out in a different order per instance. Parameter INDEX
            // is what MIDI bindings persist and what the UI addresses, so collect
            // first and append sorted by property URI - stable across instances,
            // launches and machines.
            std::vector<std::pair<std::string, ParamInfo>> patchParams;
            LILV_FOREACH (nodes, it, props)
            {
                const LilvNode* prop = lilv_nodes_get (props, it);
                if (! lilv_node_is_uri (prop)) continue;
                LilvNode* range = lilv_world_get (world, prop, rdfsRange, nullptr);
                const bool isFloat = range != nullptr && lilv_node_equals (range, atomFloat);
                lilv_node_free (range);
                if (! isFloat) continue;

                ParamInfo p;
                p.id = Impl::kPatchIdFlag
                     | Impl::mapUri (impl.get(), lilv_node_as_uri (prop));
                p.isPatchProperty = true;
                if (LilvNode* nm = lilv_world_get (world, prop, rdfsLabel, nullptr))
                { p.name = lilv_node_as_string (nm); lilv_node_free (nm); }
                if (p.name.empty())
                    p.name = lilv_node_as_uri (prop);
                auto numberOf = [&] (const LilvNode* pred, float fallback)
                {
                    float v = fallback;
                    if (LilvNode* n = lilv_world_get (world, prop, pred, nullptr))
                    { v = lilv_node_as_float (n); lilv_node_free (n); }
                    return v;
                };
                p.minValue     = numberOf (lv2Min, 0.0f);
                p.maxValue     = numberOf (lv2Max, 1.0f);
                p.defaultValue = numberOf (lv2Default, p.minValue);
                if (! (p.minValue < p.maxValue)) { p.minValue = 0.0f; p.maxValue = 1.0f; }
                if (LilvNodes* pps = lilv_world_find_nodes (world, prop, portPropPred, nullptr))
                {
                    LILV_FOREACH (nodes, pit, pps)
                    {
                        const LilvNode* pp = lilv_nodes_get (pps, pit);
                        if (lilv_node_equals (pp, toggledProp)
                            || lilv_node_equals (pp, integerProp)
                            || lilv_node_equals (pp, enumProp))
                            p.stepped = true;
                    }
                    lilv_nodes_free (pps);
                }
                impl->patchShadow[p.id & ~Impl::kPatchIdFlag] = p.defaultValue;
                patchParams.emplace_back (lilv_node_as_uri (prop), std::move (p));
            }
            lilv_nodes_free (props);

            std::sort (patchParams.begin(), patchParams.end(),
                       [] (const auto& a, const auto& b) { return a.first < b.first; });
            for (auto& entry : patchParams)
                impl->params.push_back (std::move (entry.second));
        }
        lilv_node_free (patchWritable); lilv_node_free (rdfsLabel);
        lilv_node_free (rdfsRange);     lilv_node_free (atomFloat);
        lilv_node_free (lv2Min);        lilv_node_free (lv2Max);
        lilv_node_free (lv2Default);    lilv_node_free (portPropPred);
        lilv_node_free (toggledProp);
        lilv_node_free (integerProp);
        lilv_node_free (enumProp);
        lilv_node_free (designation);
    }

    size_t patchPropertyCount = 0;
    for (const auto& param : impl->params)
    {
        if (! param.isPatchProperty) continue;
        impl->patchPropertyUrids.insert (param.id & ~Impl::kPatchIdFlag);
        ++patchPropertyCount;
    }
    impl->patchOutRing.configure (patchPropertyCount == 0
        ? 0 : std::max (Impl::kPatchFeedbackBurst, patchPropertyCount * 2));
    impl->patchFeedbackOverflows.store (0, std::memory_order_relaxed);
    impl->patchRefreshPending.store (false, std::memory_order_relaxed);
    impl->changeFeedbackDropped.store (false, std::memory_order_relaxed);

    // Which atom input takes injected patch events: the lv2:control-designated
    // one, else the first.
    impl->controlAtomInPos = 0;
    {
        LilvNode* ctrlDesig  = lilv_new_uri (world, LV2_CORE_PREFIX "control");
        LilvNode* inputClass2 = lilv_new_uri (world, LV2_CORE__InputPort);
        if (const LilvPort* cp = lilv_plugin_get_port_by_designation (impl->plugin, inputClass2, ctrlDesig))
        {
            const uint32_t idx = lilv_port_get_index (impl->plugin, cp);
            for (size_t i = 0; i < impl->atomInPorts.size(); ++i)
                if (impl->atomInPorts[i] == idx) { impl->controlAtomInPos = (int) i; break; }
        }
        impl->controlAtomOutPos = impl->atomOutPorts.empty() ? -1 : 0;
        LilvNode* outputClass2 = lilv_new_uri (world, LV2_CORE__OutputPort);
        if (const LilvPort* cp = lilv_plugin_get_port_by_designation (impl->plugin, outputClass2, ctrlDesig))
        {
            const uint32_t idx = lilv_port_get_index (impl->plugin, cp);
            for (size_t i = 0; i < impl->atomOutPorts.size(); ++i)
                if (impl->atomOutPorts[i] == idx) { impl->controlAtomOutPos = (int) i; break; }
        }
        lilv_node_free (outputClass2);
        lilv_node_free (ctrlDesig);
        lilv_node_free (inputClass2);
    }

    // The port designated lv2:latency (an output control port) reports plugin
    // latency; read it after run() for PDC.
    LilvNode* outputClass = lilv_new_uri (world, LV2_CORE__OutputPort);
    if (const LilvPort* latPort = lilv_plugin_get_port_by_designation (impl->plugin, outputClass, latencyDesig))
        impl->latencyPortIndex = (int) lilv_port_get_index (impl->plugin, latPort);
    lilv_node_free (outputClass);

    // Build the host-agnostic layout the InsertAdapter reads.
    impl->layout = {};
    if (! impl->audioInPorts.empty())
    {
        hosting::BusInfo in;
        in.kind = hosting::BusInfo::Kind::Audio; in.dir = hosting::BusInfo::Direction::Input;
        in.role = hosting::BusInfo::Role::Main;  in.channelCount = (int) impl->audioInPorts.size();
        in.active = true; in.name = "Input";
        impl->layout.inputs.push_back (in);
        impl->layout.mainInIndex = 0;
    }
    if (! impl->atomInPorts.empty())
    {
        hosting::BusInfo ev;
        ev.kind = hosting::BusInfo::Kind::Event; ev.dir = hosting::BusInfo::Direction::Input;
        ev.role = hosting::BusInfo::Role::Main;  ev.carriesMidi = true; ev.active = true; ev.name = "Events";
        impl->layout.eventInIndex = (int) impl->layout.inputs.size();
        impl->layout.inputs.push_back (ev);
    }
    if (! impl->audioOutPorts.empty())
    {
        hosting::BusInfo out;
        out.kind = hosting::BusInfo::Kind::Audio; out.dir = hosting::BusInfo::Direction::Output;
        out.role = hosting::BusInfo::Role::Main;  out.channelCount = (int) impl->audioOutPorts.size();
        out.active = true; out.name = "Output";
        impl->layout.mainOutIndex = 0;
        impl->layout.outputs.push_back (out);
    }
    impl->layout.isInstrument = (impl->audioInPorts.empty()
                                 && ! impl->atomInPorts.empty()
                                 && ! impl->audioOutPorts.empty());

    lilv_node_free (audioClass);   lilv_node_free (controlClass);
    lilv_node_free (inputClass);   lilv_node_free (atomClass);
    lilv_node_free (timePosition);
    lilv_node_free (latencyDesig);
    return true;
}

bool Lv2Instance::activate (double sampleRate, int maxBlockFrames, std::string& errorOut)
{
    if (impl->plugin == nullptr) { errorOut = "not created"; return false; }
    if (impl->active) return true;

    impl->sampleRate = sampleRate;
    impl->maxFrames  = std::max (1, maxBlockFrames);

    impl->assembleFeatures (sampleRate, impl->maxFrames);   // options need the live SR/block
    // The LV2 core forbids instantiating a plugin whose required features the
    // host lacks, and the plugin's own refusal would only say "failed".
    if (const auto missing = impl->firstMissingRequiredFeature(); ! missing.empty())
    {
        errorOut = "requires the LV2 feature <" + missing + ">, which Dusk Studio does not provide";
        return false;
    }
    const Lv2Worker::HostCallScope hostCall (impl->worker);
    impl->worker.beginInstantiate();
    impl->instance = lilv_plugin_instantiate (impl->plugin, sampleRate, impl->features.data());
    if (impl->instance == nullptr)
    {
        impl->worker.detach();
        errorOut = "lilv_plugin_instantiate failed";
        return false;
    }

    const uint32_t numPorts = lilv_plugin_get_num_ports (impl->plugin);

    const bool firstActivation = impl->controlTargets.size() != numPorts;
    if (firstActivation)
    {
        impl->controlTargets = std::vector<std::atomic<float>> (numPorts);
        impl->writtenAfter = std::vector<std::atomic<std::uint64_t>> (numPorts);
    }
    impl->portValues.assign ((size_t) numPorts, 0.0f);
    impl->inputs.assign ((size_t) numPorts, {});
    impl->recall = Impl::Recall::settled;
    lilv_plugin_get_port_ranges_float (impl->plugin, nullptr, nullptr, impl->portValues.data());
    for (uint32_t idx : impl->controlPorts)
    {
        if (std::isnan (impl->portValues[idx])) impl->portValues[idx] = 0.0f;
        if (impl->inputControlPorts[idx])
        {
            if (firstActivation)
                impl->controlTargets[idx].store (impl->portValues[idx]);
            else
                impl->portValues[idx] = impl->controlTargets[idx].load();
            impl->inputs[idx] = { impl->portValues[idx], impl->portValues[idx] };
        }
        lilv_instance_connect_port (impl->instance, idx, &impl->portValues[(size_t) idx]);
    }

    // Atom ports: input gets an empty sequence, output a chunk-capacity buffer, so
    // an effect that declares them doesn't run against unconnected memory.
    const LV2_URID seqType   = Impl::mapUri (impl.get(), LV2_ATOM__Sequence);
    const LV2_URID chunkType = Impl::mapUri (impl.get(), LV2_ATOM__Chunk);
    impl->atomChunkType = chunkType;
    impl->atomBuffers.clear();
    auto connectAtom = [&] (uint32_t idx, bool input)
    {
        // The control input carries the block's MIDI after the staged patches:
        // room for a dense block, and a denser one keeps its releases
        // (MidiFit.h).
        const bool control = input && ! impl->atomInPorts.empty()
                          && idx == impl->atomInPorts[(size_t) impl->controlAtomInPos];
        const size_t kCap = control ? kControlInBytes : 8192;
        impl->atomBuffers.emplace_back (kCap, (uint8_t) 0);
        auto* buf = impl->atomBuffers.back().data();
        auto* atom = reinterpret_cast<LV2_Atom*> (buf);
        if (input)
        {
            auto* seq = reinterpret_cast<LV2_Atom_Sequence*> (buf);
            seq->atom.type = seqType;
            seq->atom.size = sizeof (LV2_Atom_Sequence_Body);   // empty: header only
            seq->body.unit = 0; seq->body.pad = 0;
        }
        else
        {
            atom->type = chunkType;
            atom->size = (uint32_t) (kCap - sizeof (LV2_Atom));   // advertise capacity
        }
        lilv_instance_connect_port (impl->instance, idx, buf);
    };
    for (uint32_t idx : impl->atomInPorts)  connectAtom (idx, true);
    for (uint32_t idx : impl->atomOutPorts) connectAtom (idx, false);

    // CV / unclassified ports: LV2 requires every port connected before run(), so
    // each gets its own block-sized scratch (silence in, sink out).
    impl->otherScratch.clear();
    impl->otherScratch.reserve (impl->otherPorts.size());
    for (uint32_t idx : impl->otherPorts)
    {
        impl->otherScratch.emplace_back ((size_t) impl->maxFrames, 0.0f);
        lilv_instance_connect_port (impl->instance, idx, impl->otherScratch.back().data());
    }

    // Baseline audio-port wiring (see Impl::audioSilence) - processBlock overrides
    // the main channels every block.
    impl->audioSilence.assign ((size_t) impl->maxFrames, 0.0f);
    impl->audioSink.assign ((size_t) impl->maxFrames, 0.0f);
    for (uint32_t idx : impl->audioInPorts)
        lilv_instance_connect_port (impl->instance, idx, impl->audioSilence.data());
    for (uint32_t idx : impl->audioOutPorts)
        lilv_instance_connect_port (impl->instance, idx, impl->audioSink.data());

    // Seed latency with the port default so getLatencySamples() is sane before the
    // first run() refreshes it.
    impl->latencySamples.store (impl->latencyPortIndex >= 0
                                  ? (int) impl->portValues[(size_t) impl->latencyPortIndex] : 0,
                                std::memory_order_relaxed);

    // After the ports are wired, so work scheduled from instantiate can run now.
    const auto* workerInterface = static_cast<const LV2_Worker_Interface*> (
        lilv_instance_get_extension_data (impl->instance, LV2_WORKER__interface));
    std::string workerError;
    if (! impl->worker.attach (lilv_instance_get_handle (impl->instance), workerInterface,
                               workerError))
    {
        impl->freeInstance();
        errorOut = workerError;
        return false;
    }

    lilv_instance_activate (impl->instance);
    impl->active = true;
    return true;
}

void Lv2Instance::deactivate() { impl->freeInstance(); }

bool Lv2Instance::reactivate (double sampleRate, int maxBlockFrames, std::string& errorOut)
{
    impl->releaseAttachedEditors();
    // LV2 fixes the sample rate at instantiate, so a rate/block change means a
    // fresh instance. Carry the state blob across when the plugin can serialize
    // (control ports + state:interface); fall back to the raw port values when it
    // can't. Deliver queued editor changes before the first rendered block.
    std::vector<uint8_t> blob;
    const bool carriedRestoreFailure = impl->stateRestoreFailed;
    // Work the plugin queued just before the restart (a state change from its
    // UI, say) has to land before the snapshot, or the new instance never sees it.
    if (impl->active && ! flushPendingWrites())
    {
        errorOut = "LV2 editor changes could not be applied before reactivation";
        return false;
    }
    impl->worker.finishQueuedWork();
    saveStateBlobOnly (blob);
    const std::vector<float> saved = impl->portValues;
    // freeInstance bumps the epoch before the rebuild, so a failed activate
    // still leaves the embed marked stale.
    impl->freeInstance();
    if (! activate (sampleRate, maxBlockFrames, errorOut)) return false;
    if (! blob.empty())
    {
        // This blob was just captured from the live instance, rather than read
        // from the persisted session. Its file paths already describe the
        // active cur/ generation, so do not require byte equality with the
        // older session blob stored there.
        bool restoreRan = false;
        if (! loadStateInternal (blob, false, restoreRan))
        {
            errorOut = "LV2 state restore failed after reactivation";
            return false;
        }
    }
    else if (saved.size() == impl->portValues.size())
    {
        for (uint32_t idx : impl->controlPorts)
            impl->portValues[(size_t) idx] = saved[(size_t) idx];
    }
    if (carriedRestoreFailure)
    {
        errorOut = "LV2 state remained unavailable after reactivation";
        return false;
    }
    return true;
}

void Lv2Instance::processBlock (const hosting::PortBuffers& io) noexcept
{
    const int numFrames = io.numFrames;

    auto clearOutputs = [&]
    {
        if (io.mainOut == nullptr || numFrames <= 0) return;
        for (int c = 0; c < io.mainOutChannels; ++c)
            if (io.mainOut[c] != nullptr)
                std::memset (io.mainOut[c], 0, sizeof (float) * (size_t) numFrames);
    };

    if (! impl->active || impl->instance == nullptr
        || numFrames <= 0 || numFrames > impl->maxFrames
        || io.mainOut == nullptr || io.mainOutChannels <= 0)
    {
        clearOutputs();
        return;
    }

    // Connect audio ports to the caller's buffers for this block. Extra plugin
    // channels beyond what the adapter supplies get silence (mainIn) or a scratch
    // sink; the adapter already sized to the negotiated counts.
    const int nin  = io.mainIn != nullptr
                       ? std::min (io.mainInChannels, (int) impl->audioInPorts.size()) : 0;
    const int nout = std::min (io.mainOutChannels, (int) impl->audioOutPorts.size());
    for (int c = 0; c < nin;  ++c)
        lilv_instance_connect_port (impl->instance, impl->audioInPorts[(size_t) c], io.mainIn[c]);
    for (int c = 0; c < nout; ++c)
        lilv_instance_connect_port (impl->instance, impl->audioOutPorts[(size_t) c], io.mainOut[c]);

    impl->resetAtomInputs();
    if (io.transport != nullptr && ! impl->timeAtomInPositions.empty())
    {
        alignas (8) std::array<uint8_t, 512> eventData {};
        auto* event = reinterpret_cast<LV2_Atom_Event*> (eventData.data());
        const auto size = impl->forgeTimePosition (*io.transport,
            eventData.data() + sizeof (event->time), eventData.size() - sizeof (event->time));
        if (size != 0)
            for (const auto input : impl->timeAtomInPositions)
            {
                auto& buf = impl->atomBuffers[input];
                auto* sequence = reinterpret_cast<LV2_Atom_Sequence*> (buf.data());
                lv2_atom_sequence_append_event (sequence,
                    (uint32_t) (buf.size() - sizeof (LV2_Atom)), event);
            }
    }

    // Frame-zero transport and patch objects precede MIDI at its sample offsets.
    Impl::DeliveredAtoms delivered;
    if (! impl->atomInPorts.empty())
    {
        auto& buf = impl->controlInBuffer();
        auto* seq = reinterpret_cast<LV2_Atom_Sequence*> (buf.data());
        const auto midiEventBytes = [] (const uint8_t*, int numBytes) -> size_t
        {
            return numBytes > 0 && numBytes <= 3
                       ? lv2_atom_pad_size ((uint32_t) sizeof (LV2_Atom_Event) + (uint32_t) numBytes)
                       : 0;
        };
        const size_t resetBytes = (size_t) midi::kTransportStopResetMessageCount * midiEventBytes (nullptr, 3);
        // UI atoms must not consume the transport reset's capacity.
        delivered = impl->appendQueuedAtoms (resetBytes);
        if (io.midiIn != nullptr)
            hosting::deliverWithinRoom (
                *io.midiIn, buf.size() - sizeof (LV2_Atom) - seq->atom.size, midiEventBytes,
                [&] (const uint8_t* data, int numBytes, int samplePosition)
                {
                    impl->appendControlEvent ((int64_t) samplePosition, impl->uridMidiEvent,
                                              data, (uint32_t) numBytes, buf.size());
                });
    }

    // Drain the UI's staged control-port writes (single consumer - this thread).
    impl->applyQueuedPortWrites();
    impl->readyAtomOutputs();

    impl->runInstance ((uint32_t) numFrames);
    impl->worker.finishRun (io.offlineRender, io.renderCancelled);

    // A queued edit counts again once run() has taken it, so a capture taken in
    // between does not leave it clean.
    if (impl->collectPluginMessages (delivered.requestsValues) || delivered.changesState)
        impl->markStateChanged();

    if (impl->latencyPortIndex >= 0)
        impl->latencySamples.store ((int) impl->portValues[(size_t) impl->latencyPortIndex],
                                    std::memory_order_relaxed);
}

void Lv2Instance::setStateDirectory (const std::filesystem::path& dir)
{
    impl->stateDir = statepaths::normalizeStateDirectory (dir);
    impl->stateDirIsAnothers = ! statepaths::otherSessionHolding (dir).empty();
    stateFolders().add (impl->stateDir);
}

std::filesystem::path Lv2Instance::makeStateCopyFolder()
{
    std::error_code ec;
    return stateFolders().makeCopyFolder (ec);
}

bool Lv2Instance::copyStateFiles (const std::filesystem::path& slotDir, std::vector<uint8_t>& state,
                                  const std::filesystem::path& copyDir)
{
    if (slotDir.empty() || state.empty()) return true;
    std::error_code ec;
    std::string_view text { reinterpret_cast<const char*> (state.data()), state.size() };
    if (! statepaths::borrowGeneration (statepaths::normalizeStateDirectory (slotDir), text, copyDir, ec))
        return ec == std::errc::state_not_recoverable;

    const auto generation = copyDir / "cur";
    if (! statepaths::holdsFiles (generation)) return true;
    // The snapshot has its own files now. A legacy state has no stamp yet,
    // and copying a copy must not append one more comment each time.
    if (statepaths::stampedWithFiles (text)) text.remove_suffix (statepaths::kFilesStampSize);
    const auto file = generation / statepaths::kStateFileName;
    std::filesystem::remove (file, ec);
    if (ec) return false;
    std::ofstream out (file, std::ios::binary);
    out << text;
    out.close();
    if (! out || ! statepaths::stampFiles (generation, ec, true)) return false;
    return statepaths::readStateFile (file, state) == statepaths::StateFileRead::read;
}

bool Lv2Instance::keepStateFiles (const std::filesystem::path& copyDir, const std::filesystem::path& slotDir)
{
    std::error_code ec;
    const auto generation = copyDir / "cur";
    if (! statepaths::holdsFiles (generation)) return true;
    if (slotDir.empty() || ! statepaths::otherSessionHolding (slotDir).empty()) return false;
    return statepaths::addKeptGeneration (statepaths::normalizeStateDirectory (slotDir), generation, ec);
}

void Lv2Instance::addEditorReleaseHook (std::weak_ptr<std::function<void()>> hook)
{
    auto& hooks = impl->editorReleaseHooks;
    hooks.erase (std::remove_if (hooks.begin(), hooks.end(),
                                [] (const auto& registered) { return registered.expired(); }),
                 hooks.end());
    hooks.push_back (std::move (hook));
}

bool Lv2Instance::saveStateBlobOnly (std::vector<uint8_t>& out) const
{
    out.clear();
    if (impl->instance == nullptr || impl->plugin == nullptr || impl->world == nullptr
        || impl->stateRestoreFailed)
        return false;

    LilvState* state = lilv_state_new_from_instance (
        impl->plugin, impl->instance, &impl->mapFeature,
        nullptr, nullptr, nullptr, nullptr,
        &Impl::getPortValue, impl.get(),
        LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE, impl->features.data());
    if (state == nullptr) return false;

    char* ttl = lilv_state_to_string (
        impl->world, &impl->mapFeature, &impl->unmapFeature,
        state, "urn:duskstudio:lv2state", nullptr);
    lilv_state_free (state);
    if (ttl == nullptr) return false;
    out.assign (ttl, ttl + std::strlen (ttl));
    lilv_free (ttl);
    return ! out.empty();
}

bool Lv2Instance::saveState (std::vector<uint8_t>& out) const
{
    if (impl->stateDir.empty()) return saveStateBlobOnly (out);

    out.clear();
    if (impl->instance == nullptr || impl->plugin == nullptr || impl->world == nullptr
        || impl->stateRestoreFailed || impl->stateDirIsAnothers)
        return false;

    // Snapshot control-port values + the plugin's state:interface blob (JUCE-
    // wrapped plugins keep everything there) into a lilv state, serialized as
    // Turtle. With a state directory set, lilv also snapshots FILE-BACKED
    // state (sample banks, IRs) into a fresh <dir>/next/ generation and emits
    // abstract paths in the Turtle. A successful serialization publishes next/
    // as cur/ below; without a directory, file-writing plugins keep only their
    // in-memory state (the pre-file-state behaviour, fine for effects).
    std::error_code ec;
    const auto transaction = statepaths::prepareNextGeneration (impl->stateDir, ec);
    // Never report a successful blob-only save for a slot configured with
    // file-backed state: that would silently stop carrying its external files
    // after a staging or recovery failure.
    if (transaction.next.empty()) return false;
    const auto& next = transaction.next;

    // A restored plugin refers to files in cur/. Lilv must consider that the
    // scratch generation so it preserves their bytes in the stable copy store,
    // then links the new generation to those copies.
    const auto copyDir = impl->stateDir / "copy";
    const auto linkDir = impl->stateDir / "link";
    std::filesystem::create_directories (copyDir, ec);
    if (! ec) std::filesystem::create_directories (linkDir, ec);
    if (ec)
    {
        statepaths::discardNextGeneration (impl->stateDir);
        return false;
    }
    const auto scratchPath = (impl->stateDir / "cur").u8string();
    const auto copyPath = copyDir.u8string();
    const auto linkPath = linkDir.u8string();
    const auto savePath = next.u8string();

    LilvState* state = lilv_state_new_from_instance (
        impl->plugin, impl->instance, &impl->mapFeature,
        scratchPath.c_str(), copyPath.c_str(), linkPath.c_str(), savePath.c_str(),
        &Impl::getPortValue, impl.get(),
        LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE, impl->features.data());
    if (state == nullptr)
    {
        statepaths::discardNextGeneration (impl->stateDir);
        return false;
    }

    std::vector<uint8_t> serialized;
    constexpr const char* stateFile = "state.ttl";
    const int saveResult = lilv_state_save (
        impl->world, &impl->mapFeature, &impl->unmapFeature, state,
        "urn:duskstudio:lv2state", savePath.c_str(), stateFile);
    lilv_state_free (state);
    statepaths::keepLinksToMissingFiles (impl->stateDir / "cur", next);
    const auto isState = [] (const auto& file) { return stateFolders().hold (file); };
    if (saveResult != 0
        || ! statepaths::copyFilesOfOtherFolders (impl->stateDir, isState, ec)
        || ! statepaths::stampFiles (next, ec, stateFolders().isCopyFolder (impl->stateDir)))
    {
        statepaths::discardNextGeneration (impl->stateDir);
        return false;
    }

    if (statepaths::readStateFile (next / stateFile, serialized)
            != statepaths::StateFileRead::read
        || serialized.empty())
    {
        statepaths::discardNextGeneration (impl->stateDir);
        return false;
    }

    // Only now that both the plugin snapshot and Turtle serialization succeeded
    // may the fresh files replace cur/. Until this point a restored plugin's
    // absolute cur/ paths remain valid throughout the save.
    if (! statepaths::commitNextGeneration (transaction, ec))
    {
        // commitNextGeneration may have moved cur aside before the publish or
        // rollback failed. Preserve the complete staged generation as recovery
        // data; the next prepare removes it only when cur exists.
        return false;
    }

    impl->dropFilesThatAreBack();
    out = std::move (serialized);
    return true;
}

bool Lv2Instance::loadState (const std::vector<uint8_t>& in)
{
    bool restoreRan = false;
    const bool accepted = loadStateInternal (in, true, restoreRan);
    // Even a rejected state may have reached the plug-in part way.
    if (restoreRan)
        impl->markStateChanged();
    // The plug-in's answer brings the patch read-back up to the restored values,
    // and arrives marked as a report rather than a change.
    if (accepted)
        requestPatchParameterValuesForUi();
    return accepted;
}

bool Lv2Instance::loadStateInternal (const std::vector<uint8_t>& in,
                                     bool recoverFileGeneration, bool& restoreRan)
{
    impl->missingStateFiles.clear();
    impl->linkedInStore.reset();
    if (impl->instance == nullptr || impl->world == nullptr || in.empty())
        return false;

    const std::string_view persistedState {
        reinterpret_cast<const char*> (in.data()), in.size() };
    LilvState* state = nullptr;
    bool filesGone = false;
    std::error_code recoveryError;
    bool useFolder = ! impl->stateDir.empty() && recoverFileGeneration;
    auto& dir = impl->restoreDir;
    dir = impl->stateDirIsAnothers ? stateFolders().makeCopyFolder (recoveryError) : impl->stateDir;
    const auto findGeneration = [&]
    {
        if (recoveryError) return false;
        return impl->stateDirIsAnothers
            ? statepaths::borrowGeneration (impl->stateDir, persistedState, dir, recoveryError)
            : statepaths::recoverGeneration (dir, persistedState, recoveryError);
    };
    if (useFolder && ! findGeneration())
    {
        // A state without files is all in the session, whatever the folder
        // holds. One whose files are gone still has its settings: it gets a cur/
        // of its own, where no other generation's files pass for them.
        useFolder = statepaths::mayNameFiles (persistedState);
        if (useFolder
            && (recoveryError != std::errc::state_not_recoverable
                || ! statepaths::makeRoomForGeneration (dir, recoveryError)))
        {
            impl->stateRestoreFailed = true;
            return false;
        }
    }
    if (useFolder)
    {
        // Reconciliation has just settled which generations survive, so this is
        // the one moment a full shared-store sweep is worth its walk. Saves
        // sweep only when they wrote a replacement revision.
        statepaths::pruneUnreferencedSharedFiles (dir);

        const auto cur = dir / "cur";
        const auto stateFile = cur / statepaths::kStateFileName;
        std::vector<uint8_t> saved;
        if (statepaths::readStateFile (stateFile, saved) == statepaths::StateFileRead::failed)
        {
            impl->stateRestoreFailed = true;
            return false;
        }

        // A blob predating generation management, or one whose generation is
        // gone, matches none. Adopt it into cur/ rather than leaving it to the
        // string parser, whose state carries no directory: any resolver reached
        // without the host's mapPath, lilv's own included, then resolves the
        // blob's relative paths against the process working directory. No cur/
        // reaches this point with a state.ttl these bytes do not match, so this
        // cannot overwrite a live generation.
        bool adopted = false;
        if (saved.empty())
        {
            std::error_code ec;
            std::filesystem::create_directories (cur, ec);
            if (! ec)
            {
                std::ofstream output (stateFile, std::ios::binary | std::ios::trunc);
                output.write (reinterpret_cast<const char*> (in.data()),
                              (std::streamsize) in.size());
                output.close();
                adopted = static_cast<bool> (output);
            }
            if (adopted)
            {
                statepaths::syncPathBestEffort (stateFile);
                statepaths::syncPathBestEffort (cur);
            }
        }

        if (adopted || saved == in)
        {
            LilvNode* subject = lilv_new_uri (impl->world, "urn:duskstudio:lv2state");
            state = lilv_state_new_from_file (
                impl->world, &impl->mapFeature, subject, stateFile.c_str());
            lilv_node_free (subject);
        }

        // An adopted blob lilv cannot parse from disk would otherwise stay as a
        // managed generation no future blob can ever match.
        if (state == nullptr && adopted)
        {
            std::error_code ignored;
            std::filesystem::remove (stateFile, ignored);
        }
        filesGone = statepaths::stampedWithFiles (persistedState) && ! statepaths::holdsFiles (cur);
    }

    // A blob carried across reactivation holds absolute paths and no state
    // directory is involved, so the filesystem-independent parser remains the
    // fallback for it and for genuinely blob-only slots.
    if (state == nullptr)
    {
        const std::string ttl (in.begin(), in.end());
        state = lilv_state_new_from_string (impl->world, &impl->mapFeature, ttl.c_str());
    }
    if (state == nullptr)
    {
        impl->stateRestoreFailed = true;
        return false;
    }

    // Restores control ports through setPortValue (the plugin reads portValues on
    // its next run()) and hands the state:interface blob to the plugin. Callers
    // fence the audio thread when the instance is live - same as activate().
    // mapPath/freePath resolve the blob's abstract file paths against the
    // slot's state directory. makePath lets restore create derived files in
    // cur/ without escaping the slot's state directory.
    LV2_State_Map_Path  mapPath  { impl.get(), &Impl::abstractPathCb, &Impl::absolutePathCb };
    LV2_State_Make_Path makePath { impl.get(), &Impl::makePathCb };
    LV2_State_Free_Path freePath { nullptr, &Impl::freePathCb };
    LV2_Feature mapPathFeat  { LV2_STATE__mapPath,  &mapPath };
    LV2_Feature makePathFeat { LV2_STATE__makePath, &makePath };
    LV2_Feature freePathFeat { LV2_STATE__freePath, &freePath };
    std::vector<const LV2_Feature*> feats;
    for (const auto* f : impl->features)
        if (f != nullptr) feats.push_back (f);
    feats.push_back (&mapPathFeat);
    feats.push_back (&makePathFeat);
    feats.push_back (&freePathFeat);
    feats.push_back (nullptr);

    // Cleared up front so a path the callbacks refuse during the restore is
    // still the answer this call reports.
    impl->stateRestoreFailed = false;
    {
        const Lv2Worker::HostCallScope hostCall (impl->worker);
        lilv_state_restore (state, impl->instance, &Impl::setPortValue, impl.get(),
                            0, feats.data());
    }
    impl->answeringRestore = true;
    impl->recall = Impl::Recall::working;
    impl->recallWork = 0;
    restoreRan = true;
    lilv_state_free (state);
    // Not every plug-in asks the host for the files it wants.
    if (filesGone && impl->missingStateFiles.empty())
        impl->missingStateFiles.push_back ("files saved with it");
    return ! impl->stateRestoreFailed;
}

const std::vector<std::string>& Lv2Instance::missingStateFiles() const noexcept
{
    return impl->missingStateFiles;
}

void*       Lv2Instance::lilvWorld()        const noexcept { return impl->world; }
const void* Lv2Instance::lilvPlugin()       const noexcept { return impl->plugin; }
void*       Lv2Instance::lilvInstance()     const noexcept { return impl->instance; }
std::uint64_t Lv2Instance::instanceEpoch()  const noexcept { return impl->instanceEpoch.load (std::memory_order_acquire); }
void*       Lv2Instance::uridMapFeature()   const noexcept { return &impl->mapFeatureStruct; }
void*       Lv2Instance::uridUnmapFeature() const noexcept { return &impl->unmapFeatureStruct; }
void*       Lv2Instance::optionsFeature()   const noexcept { return &impl->optionsFeatureStruct; }

void Lv2Instance::stopHelperThreads() noexcept { impl->worker.stop(); }

void Lv2Instance::setControlPortValue (uint32_t portIndex, float value) noexcept
{
    const auto idx = (size_t) portIndex;
    if (idx >= impl->controlTargets.size()
        || idx >= impl->inputControlPorts.size() || impl->inputControlPorts[idx] == 0)
        return;
    impl->writtenAfter[idx].store (impl->presetsQueued, std::memory_order_relaxed);
    if (! sameValue (impl->controlTargets[idx].exchange (value), value))
    {
        impl->controlsPending.store (true, std::memory_order_release);
        impl->markStateChanged();
    }
}

void Lv2Instance::setControlPortValueFromUi (uint32_t portIndex, float value) noexcept
{
    const int idx = impl->paramIndexForId (portIndex);
    if (idx >= 0)
        impl->lastTouchedParam.store ((int64_t) idx, std::memory_order_relaxed);
    setControlPortValue (portIndex, value);
}

int Lv2Instance::paramCount() const noexcept { return (int) impl->params.size(); }

const Lv2Instance::ParamInfo* Lv2Instance::paramInfo (int index) const noexcept
{
    return (index >= 0 && index < (int) impl->params.size())
             ? &impl->params[(size_t) index] : nullptr;
}

bool Lv2Instance::getParamValue (uint32_t paramId, double& out) const
{
    const int idx = impl->paramIndexForId (paramId);
    if (idx < 0) return false;
    if (impl->params[(size_t) idx].isPatchProperty)
    {
        const auto it = impl->patchShadow.find (paramId & ~Impl::kPatchIdFlag);
        if (it == impl->patchShadow.end()) return false;
        out = (double) it->second;
        return true;
    }
    const uint32_t portIndex = paramId;
    if (portIndex >= impl->controlTargets.size()) return false;
    out = (double) impl->controlTargets[portIndex].load();
    return true;
}

void Lv2Instance::setParamValue (uint32_t paramId, double value) noexcept
{
    const int idx = impl->paramIndexForId (paramId);
    if (idx < 0) return;
    const auto& p = impl->params[(size_t) idx];
    const float v = (float) std::clamp (value, (double) p.minValue, (double) p.maxValue);
    if (! p.isPatchProperty)
    {
        setControlPortValue (paramId, v);
        return;
    }

    const LV2_URID propUrid = paramId & ~Impl::kPatchIdFlag;
    alignas (8) uint8_t data[128] {};
    const auto size = impl->forgePatchSet (propUrid, v, data, sizeof (data));
    auto& known = impl->patchShadow[propUrid];
    const bool changesState = ! sameValue (known, v);
    // A dropped write never reaches the plug-in, so the read-back keeps its value.
    if (! impl->queueAtom (data, size, changesState))
        return;
    known = v;
    if (changesState)
        impl->markStateChanged();
}

void Lv2Instance::drainPatchFeedback()
{
    impl->moveWaitingAtoms();
    bool changed = false;
    impl->patchOutRing.drain ([this, &changed] (const Impl::PatchFeedback& f)
    {
        auto& known = impl->patchShadow[f.prop];
        if (! f.answersRequest && ! sameValue (known, f.value))
            changed = true;
        known = f.value;
    });

    // A dropped change may be one the refresh below would only report.
    if (impl->changeFeedbackDropped.exchange (false, std::memory_order_acq_rel))
        changed = true;
    if (changed)
        impl->markStateChanged();

    const auto overflows = impl->patchFeedbackOverflows.exchange (
        0, std::memory_order_acq_rel);
    if (overflows != 0)
        std::fprintf (stderr,
                      "[lv2] patch feedback overflow dropped %u value(s); requesting a full refresh\n",
                      overflows);

    if (impl->patchRefreshPending.exchange (false, std::memory_order_acq_rel))
        requestPatchParameterValuesForUi();
}

int Lv2Instance::lastTouchedParamIndex() const noexcept
{
    const auto idx = impl->lastTouchedParam.load (std::memory_order_relaxed);
    return (idx >= 0 && idx < (int64_t) impl->params.size()) ? (int) idx : -1;
}

uint32_t Lv2Instance::uiEventTransferUrid() const noexcept
{
    return impl->uridEventTransfer;
}

int Lv2Instance::uiParameterEventCount() const noexcept
{
    return (int) impl->params.size();
}

bool Lv2Instance::currentUiParameterEvent (int index, UiParameterEvent& out) const
{
    out = {};
    const auto* param = paramInfo (index);
    if (param == nullptr) return false;

    double value = 0.0;
    if (! getParamValue (param->id, value)) return false;
    out.value = (float) value;

    if (! param->isPatchProperty)
    {
        out.portIndex = param->id;
        out.sizeBytes = sizeof (float);
        std::memcpy (out.data.data(), &out.value, sizeof (out.value));
        return true;
    }

    if (impl->controlAtomOutPos < 0) return false;
    out.portIndex = impl->atomOutPorts[(size_t) impl->controlAtomOutPos];
    out.protocol = impl->uridEventTransfer;
    out.sizeBytes = impl->forgePatchSet (
        param->id & ~Impl::kPatchIdFlag, out.value, out.data.data(), out.data.size());
    return out.sizeBytes != 0;
}

void Lv2Instance::requestPatchParameterValuesForUi() noexcept
{
    if (impl->atomInPorts.empty()) return;
    if (std::none_of (impl->params.begin(), impl->params.end(),
                      [] (const ParamInfo& param) { return param.isPatchProperty; }))
        return;

    alignas (8) uint8_t data[128] {};
    const auto size = impl->forgePatchGet (data, sizeof (data));
    if (size != 0 && ! impl->queueAtom (data, size, false))
        impl->patchRefreshPending.store (true, std::memory_order_release);
}

void Lv2Instance::forwardUiAtomEvent (const void* atomData, uint32_t sizeBytes) noexcept
{
    if (atomData == nullptr || sizeBytes < sizeof (LV2_Atom)) return;
    const auto* atom = static_cast<const LV2_Atom*> (atomData);
    if (sizeof (LV2_Atom) + atom->size != sizeBytes) return;

    bool changesState = false;
    if (impl->isKeyValueState (atom->type))
    {
        const std::string_view body (static_cast<const char*> (atomData) + sizeof (LV2_Atom), atom->size);
        const auto separator = body.find ('\0');
        if (separator == std::string_view::npos || separator + 1 >= body.size() || body.back() != '\0') return;
        // An editor that opens asks for the current values over the same port.
        const auto key = body.substr (0, separator);
        changesState = key != "__daf_ui_data__" && key != "__dpf_ui_data__";
    }
    else if (atom->type == impl->uridObject)
    {
        if (sizeBytes < sizeof (LV2_Atom_Object)) return;
        const auto* obj = reinterpret_cast<const LV2_Atom_Object*> (atom);
        changesState = impl->isPatchEdit (obj->body.otype);
        if (const auto set = impl->readPatchSet (atom); set.property != 0)
        {
            const int idx = impl->paramIndexForId (Impl::kPatchIdFlag | set.property);
            if (idx >= 0)
                impl->lastTouchedParam.store ((int64_t) idx, std::memory_order_relaxed);
            if (set.value != nullptr)
            {
                const auto known = impl->patchShadow.find (set.property);
                changesState = known == impl->patchShadow.end() || ! sameValue (known->second, *set.value);
                impl->patchShadow[set.property] = *set.value;
            }
            else
            {
                // A file the user picks comes as its path.
                impl->dropFilesThatAreBack();
            }
        }
    }
    // Some editors also edit through instance access.
    if (changesState)
        impl->markStateChanged();
    if (! impl->atomInPorts.empty() && ! impl->queueAtom (atomData, sizeBytes, changesState))
        std::fprintf (stderr, "[lv2] could not queue %u-byte editor message\n", sizeBytes);
}

std::uint64_t Lv2Instance::stateRevision() const noexcept
{
    return impl->revision.load (std::memory_order_acquire);
}

bool Lv2Instance::flushPendingWrites()
{
    auto& d = *impl;
    // An inactive instance retains its queued editor messages for activation.
    if (d.instance == nullptr || ! d.active)
        return ! d.hasQueuedAtoms();
    d.worker.flushForSave();
    // A plug-in with a state of its own saves the controls as its last run left them.
    const bool savesState = lilv_instance_get_extension_data (d.instance, LV2_STATE__interface) != nullptr;
    const auto needsRun = [&d, savesState]
    {
        return (d.hasQueuedAtoms() && ! d.atomInPorts.empty())
            || (d.recall >= Impl::Recall::working && ! d.answeringRestore)
            || (savesState && std::any_of (d.controlPorts.begin(), d.controlPorts.end(),
                                           [&d] (uint32_t port) { return d.needsRunFor (port); }));
    };
    while (needsRun())
    {
        d.moveWaitingAtoms();
        // LV2 core allows run (0): the plug-in only updates its control outputs
        // and must not crash. Its audio ports still point at the last block's
        // buffers, so give it our own scratch instead.
        for (const auto idx : d.audioInPorts)
            lilv_instance_connect_port (d.instance, idx, d.audioSilence.data());
        for (const auto idx : d.audioOutPorts)
            lilv_instance_connect_port (d.instance, idx, d.audioSink.data());
        d.resetAtomInputs();
        Impl::DeliveredAtoms delivered;
        if (! d.atomInPorts.empty()) delivered = d.appendQueuedAtoms (0);
        if (delivered.noRoom) return false;
        d.applyQueuedPortWrites();
        d.readyAtomOutputs();
        d.runInstance (0);
        d.worker.finishRun (true);
        d.worker.flushForSave();
        if (d.collectPluginMessages (delivered.requestsValues) || delivered.changesState)
            d.markStateChanged();
    }
    drainPatchFeedback();
    return true;
}

int Lv2Instance::portIndexForSymbol (const char* symbol) const noexcept
{
    return impl->portIndexForSymbol (symbol);
}
} // namespace duskstudio::lv2
