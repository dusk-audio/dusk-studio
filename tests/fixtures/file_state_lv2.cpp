#include <lv2/atom/atom.h>
#include <lv2/core/lv2.h>
#include <lv2/state/state.h>
#include <lv2/urid/urid.h>

#include "Lv2UiLifetimeProbe.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>

namespace
{
constexpr const char* kPluginUri = "urn:duskstudio:test:file-state";
constexpr const char* kControlPluginUri = "urn:duskstudio:test:control-state";
constexpr const char* kRefusedPathPluginUri = "urn:duskstudio:test:refused-paths";
constexpr const char* kRefusalReportName = "probe/refusals.txt";
constexpr const char* kPathKey = "urn:duskstudio:test:file-state#path";
constexpr const char* kPayload = "dusk-lv2-file-state-v1";
constexpr const char* kRestorePayload = "dusk-lv2-restore-make-path-v1";
// With this payload the state has these two files as well, and each save names them in the
// other order than the one before.
constexpr const char* kTwoSamplesPayload = "dusk-lv2-two-samples";
struct Sample { const char* key; const char* name; const char* contents; };
constexpr Sample kSamples[] { { "urn:duskstudio:test:file-state#sampleA", "A/sample.wav", "bank A" },
                              { "urn:duskstudio:test:file-state#sampleB", "B/sample.wav", "bank B" } };

std::mutex lifetimeMutex;
std::unordered_map<void*, std::uint64_t> liveInstances;
std::uint64_t nextInstanceSerial = 1;
std::uint64_t uiCleanupCount = 0;
std::uint64_t staleUiCleanupCount = 0;

std::uint64_t instanceSerial (void* instance)
{
    const std::lock_guard<std::mutex> lock (lifetimeMutex);
    const auto found = liveInstances.find (instance);
    return found != liveInstances.end() ? found->second : 0;
}

void recordUiCleanup (void* instance, std::uint64_t serial)
{
    const std::lock_guard<std::mutex> lock (lifetimeMutex);
    ++uiCleanupCount;
    const auto found = liveInstances.find (instance);
    if (serial == 0 || found == liveInstances.end() || found->second != serial)
        ++staleUiCleanupCount;
}

const duskstudio::test::Lv2UiLifetimeProbe uiLifetimeProbe {
    &instanceSerial, &recordUiCleanup,
    [] { const std::lock_guard<std::mutex> lock (lifetimeMutex); return uiCleanupCount; },
    [] { const std::lock_guard<std::mutex> lock (lifetimeMutex); return staleUiCleanupCount; }
};

template <typename T>
const T* feature (const LV2_Feature* const* features, const char* uri)
{
    if (features == nullptr) return nullptr;
    for (size_t i = 0; features[i] != nullptr; ++i)
        if (std::strcmp (features[i]->URI, uri) == 0)
            return static_cast<const T*> (features[i]->data);
    return nullptr;
}

struct Instance
{
    LV2_URID_Map* map = nullptr;
    float* inL = nullptr;
    float* inR = nullptr;
    float* outL = nullptr;
    float* outR = nullptr;
    float* gain = nullptr;
    const LV2_Atom_Sequence* controlIn = nullptr;
    LV2_Atom_Sequence* controlOut = nullptr;
    LV2_URID atomSequence = 0;
    std::string restoredPath;
    bool restoredReadable = false;
    std::string samplePaths[2];
    bool secondSampleFirst = false;
};

LV2_Handle instantiate (const LV2_Descriptor*, double sampleRate, const char*,
                        const LV2_Feature* const* features)
{
    if (sampleRate <= 0.0) return nullptr;
    auto* map = const_cast<LV2_URID_Map*> (feature<LV2_URID_Map> (features, LV2_URID__map));
    if (map == nullptr) return nullptr;
    auto* self = new Instance;
    self->map = map;
    self->atomSequence = map->map (map->handle, LV2_ATOM__Sequence);
    {
        const std::lock_guard<std::mutex> lock (lifetimeMutex);
        liveInstances.emplace (self, nextInstanceSerial++);
    }
    return self;
}

void connectPort (LV2_Handle instance, uint32_t port, void* data)
{
    auto& self = *static_cast<Instance*> (instance);
    switch (port)
    {
        case 0: self.inL = static_cast<float*> (data); break;
        case 1: self.inR = static_cast<float*> (data); break;
        case 2: self.outL = static_cast<float*> (data); break;
        case 3: self.outR = static_cast<float*> (data); break;
        case 4: self.gain = static_cast<float*> (data); break;
        case 5: self.controlIn = static_cast<const LV2_Atom_Sequence*> (data); break;
        case 6: self.controlOut = static_cast<LV2_Atom_Sequence*> (data); break;
        default: break;
    }
}

void connectControlPort (LV2_Handle instance, uint32_t port, void* data)
{
    // The control-state descriptor shares the audio and gain ports only. Its
    // ports 5-8 are controls, not the Atom ports used by the file-state plugin.
    if (port <= 4) connectPort (instance, port, data);
}

void run (LV2_Handle instance, uint32_t frames)
{
    auto& self = *static_cast<Instance*> (instance);
    for (uint32_t i = 0; i < frames; ++i)
    {
        if (self.outL != nullptr)
            self.outL[i] = self.restoredReadable && self.inL != nullptr ? self.inL[i] : 0.0f;
        if (self.outR != nullptr)
            self.outR[i] = self.restoredReadable && self.inR != nullptr ? self.inR[i] : 0.0f;
    }

    // Output Atom ports arrive as capacity-bearing chunks. Each run must turn
    // that buffer into a valid sequence even when the fixture has no events.
    if (self.controlOut != nullptr)
    {
        self.controlOut->atom.type = self.atomSequence;
        self.controlOut->atom.size = sizeof (LV2_Atom_Sequence_Body);
        self.controlOut->body.unit = 0;
        self.controlOut->body.pad = 0;
    }
}

void cleanup (LV2_Handle instance)
{
    {
        const std::lock_guard<std::mutex> lock (lifetimeMutex);
        liveInstances.erase (instance);
    }
    delete static_cast<Instance*> (instance);
}

LV2_State_Status save (LV2_Handle instance, LV2_State_Store_Function store,
                       LV2_State_Handle handle, uint32_t,
                       const LV2_Feature* const* features)
{
    auto& self = *static_cast<Instance*> (instance);
    const auto* mapPath = feature<LV2_State_Map_Path> (features, LV2_STATE__mapPath);
    const auto* makePath = feature<LV2_State_Make_Path> (features, LV2_STATE__makePath);
    const auto* freePath = feature<LV2_State_Free_Path> (features, LV2_STATE__freePath);
    if (mapPath == nullptr || freePath == nullptr)
        return LV2_STATE_ERR_NO_FEATURE;

    std::string absolute = self.restoredPath;
    char* made = nullptr;
    if (absolute.empty())
    {
        if (makePath == nullptr) return LV2_STATE_ERR_NO_FEATURE;
        made = makePath->path (makePath->handle, "payload.txt");
        if (made == nullptr) return LV2_STATE_ERR_UNKNOWN;
        absolute = made;
        std::ofstream output (absolute, std::ios::binary | std::ios::trunc);
        output << kPayload;
        if (! output)
        {
            freePath->free_path (freePath->handle, made);
            return LV2_STATE_ERR_UNKNOWN;
        }
    }

    const LV2_URID type = self.map->map (self.map->handle, LV2_ATOM__Path);
    const auto storePath = [&] (const char* key, const std::string& path)
    {
        char* abstract = mapPath->abstract_path (mapPath->handle, path.c_str());
        if (abstract == nullptr) return LV2_STATE_ERR_UNKNOWN;
        const auto status = store (handle, self.map->map (self.map->handle, key), abstract,
                                   std::strlen (abstract) + 1, type,
                                   LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE);
        freePath->free_path (freePath->handle, abstract);
        return status;
    };
    auto status = storePath (kPathKey, absolute);
    if (made != nullptr) freePath->free_path (freePath->handle, made);
    for (int turn = 0; turn < 2 && status == LV2_STATE_SUCCESS && ! self.samplePaths[0].empty(); ++turn)
    {
        const int sample = self.secondSampleFirst ? 1 - turn : turn;
        status = storePath (kSamples[sample].key, self.samplePaths[sample]);
    }
    self.secondSampleFirst = ! self.secondSampleFirst;
    return status;
}

LV2_State_Status restore (LV2_Handle instance, LV2_State_Retrieve_Function retrieve,
                          LV2_State_Handle handle, uint32_t,
                          const LV2_Feature* const* features)
{
    auto& self = *static_cast<Instance*> (instance);
    const auto* mapPath = feature<LV2_State_Map_Path> (features, LV2_STATE__mapPath);
    const auto* makePath = feature<LV2_State_Make_Path> (features, LV2_STATE__makePath);
    const auto* freePath = feature<LV2_State_Free_Path> (features, LV2_STATE__freePath);
    if (mapPath == nullptr || makePath == nullptr || freePath == nullptr)
        return LV2_STATE_ERR_NO_FEATURE;

    size_t size = 0;
    uint32_t type = 0;
    uint32_t flags = 0;
    const LV2_URID key = self.map->map (self.map->handle, kPathKey);
    const void* value = retrieve (handle, key, &size, &type, &flags);
    if (value == nullptr || size == 0
        || type != self.map->map (self.map->handle, LV2_ATOM__Path))
        return LV2_STATE_ERR_BAD_TYPE;

    char* absolute = mapPath->absolute_path (
        mapPath->handle, static_cast<const char*> (value));
    if (absolute == nullptr) return LV2_STATE_ERR_UNKNOWN;
    self.restoredPath = absolute;
    freePath->free_path (freePath->handle, absolute);

    std::ifstream input (self.restoredPath, std::ios::binary);
    std::string payload ((std::istreambuf_iterator<char> (input)),
                         std::istreambuf_iterator<char>());
    self.restoredReadable = input.is_open() && payload == kPayload;
    if (payload == "dusk-lv2-two-banks")
    {
        // Either bank can sound on its own. Restore asks for both each time.
        for (const auto* name : { "A/sample.wav", "B/sample.wav" })
        {
            char* sample = mapPath->absolute_path (mapPath->handle, name);
            if (sample == nullptr) return LV2_STATE_ERR_UNKNOWN;
            if (std::ifstream (sample, std::ios::binary).is_open()) self.restoredReadable = true;
            freePath->free_path (freePath->handle, sample);
        }
    }
    if (payload == kTwoSamplesPayload)
    {
        self.restoredReadable = true;
        for (int i = 0; i < 2; ++i)
        {
            const void* saved = retrieve (handle, self.map->map (self.map->handle, kSamples[i].key), &size, &type, &flags);
            char* sample = mapPath->absolute_path (
                mapPath->handle, saved != nullptr ? static_cast<const char*> (saved) : kSamples[i].name);
            if (sample == nullptr) return LV2_STATE_ERR_UNKNOWN;
            self.samplePaths[i] = sample;
            freePath->free_path (freePath->handle, sample);
            std::ifstream file (self.samplePaths[i], std::ios::binary);
            const std::string contents ((std::istreambuf_iterator<char> (file)), std::istreambuf_iterator<char>());
            if (contents != kSamples[i].contents) self.restoredReadable = false;
        }
    }
    if (! self.restoredReadable) return LV2_STATE_ERR_UNKNOWN;

    char* restorePath = makePath->path (makePath->handle, "restore/payload.txt");
    if (restorePath == nullptr) return LV2_STATE_ERR_UNKNOWN;
    std::ofstream output (restorePath, std::ios::binary | std::ios::trunc);
    output << kRestorePayload;
    const bool wroteRestorePayload = static_cast<bool> (output);
    freePath->free_path (freePath->handle, restorePath);
    return wroteRestorePayload ? LV2_STATE_SUCCESS : LV2_STATE_ERR_UNKNOWN;
}

// Probes what the host hands back for state paths it refuses. Real plugins pass
// these straight to fopen, so the answer has to be a path rather than NULL. It
// lives on its own descriptor because a refusal fails the whole restore, and it
// reports the strings through a file so the test can check them against a state
// root the plugin never learns.
LV2_State_Status restoreRefusals (LV2_Handle, LV2_State_Retrieve_Function,
                                  LV2_State_Handle, uint32_t,
                                  const LV2_Feature* const* features)
{
    const auto* mapPath = feature<LV2_State_Map_Path> (features, LV2_STATE__mapPath);
    const auto* makePath = feature<LV2_State_Make_Path> (features, LV2_STATE__makePath);
    const auto* freePath = feature<LV2_State_Free_Path> (features, LV2_STATE__freePath);
    if (mapPath == nullptr || makePath == nullptr || freePath == nullptr)
        return LV2_STATE_ERR_NO_FEATURE;

    char* report = makePath->path (makePath->handle, kRefusalReportName);
    if (report == nullptr) return LV2_STATE_ERR_UNKNOWN;
    std::ofstream out (report, std::ios::binary | std::ios::trunc);
    freePath->free_path (freePath->handle, report);

    const char* const refusals[] = { "../outside.bin", "" };
    for (const char* refusal : refusals)
    {
        char* mapped = mapPath->absolute_path (mapPath->handle, refusal);
        out << (mapped != nullptr ? mapped : "<null>") << '\n';
        if (mapped != nullptr) freePath->free_path (freePath->handle, mapped);
    }
    for (const char* refusal : refusals)
    {
        char* made = makePath->path (makePath->handle, refusal);
        out << (made != nullptr ? made : "<null>") << '\n';
        if (made != nullptr) freePath->free_path (freePath->handle, made);
    }
    return out ? LV2_STATE_SUCCESS : LV2_STATE_ERR_UNKNOWN;
}

LV2_State_Status saveNothing (LV2_Handle, LV2_State_Store_Function, LV2_State_Handle,
                              uint32_t, const LV2_Feature* const*)
{
    return LV2_STATE_SUCCESS;
}

const LV2_State_Interface stateInterface { &save, &restore };
const LV2_State_Interface refusalInterface { &saveNothing, &restoreRefusals };

const void* extensionData (const char* uri)
{
    if (std::strcmp (uri, duskstudio::test::kLv2UiLifetimeProbeUri) == 0)
        return &uiLifetimeProbe;
    return std::strcmp (uri, LV2_STATE__interface) == 0 ? &stateInterface : nullptr;
}

const void* refusalExtensionData (const char* uri)
{
    return std::strcmp (uri, LV2_STATE__interface) == 0 ? &refusalInterface : nullptr;
}

const LV2_Descriptor fileStateDescriptor {
    kPluginUri, &instantiate, &connectPort, nullptr, &run, nullptr, &cleanup,
    &extensionData
};

const LV2_Descriptor controlStateDescriptor {
    kControlPluginUri, &instantiate, &connectControlPort, nullptr, &run, nullptr, &cleanup,
    nullptr
};

const LV2_Descriptor refusedPathDescriptor {
    kRefusedPathPluginUri, &instantiate, &connectControlPort, nullptr, &run, nullptr,
    &cleanup, &refusalExtensionData
};
}

extern "C" LV2_SYMBOL_EXPORT
const LV2_Descriptor* lv2_descriptor (uint32_t index)
{
    if (index == 0) return &fileStateDescriptor;
    if (index == 1) return &controlStateDescriptor;
    if (index == 2) return &refusedPathDescriptor;
    return nullptr;
}
