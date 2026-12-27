#include <clap/clap.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace
{
constexpr const char* kPluginId = "studio.dusk.test.latency";
constexpr const char* kFeatures[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
                                      CLAP_PLUGIN_FEATURE_STEREO, nullptr };

constexpr clap_id kLookAheadId       = 7;
constexpr clap_id kAskInActivateId   = 8;
constexpr clap_id kAskEveryBlockId   = 9;
constexpr clap_id kRefuseActivateId  = 10;
constexpr clap_id kActivationsId     = 11;
constexpr clap_id kFailBlocksId      = 12;
constexpr clap_id kRingOnId          = 13;

const clap_plugin_descriptor_t kDescriptor {
    CLAP_VERSION_INIT,
    kPluginId,
    "Dusk latency fixture",
    "Dusk Studio",
    "https://dusk.audio",
    "",
    "",
    "1.0.0",
    "A look-ahead in samples that changes the latency the way CLAP allows: by restart; "
    "a tone while a note is held",
    kFeatures
};

// A look-ahead limiter in miniature. Its latency may only change inside
// activate(), so a new look-ahead set while it runs is held until the host
// restarts it, and process() asks for that restart.
//
// Four switches make it misbehave the ways a host has to survive: asking for
// a restart from inside activate(), asking on every block, refusing to
// activate again, and returning an error for some blocks: the ones that sound
// (1), the silent ones (2), or the ones that sound with neither input nor a new
// note (3). A read-only counter reports how often activate() ran.
//
// It also takes notes, so it can stand as a MIDI track's instrument whose
// latency moves while the transport rolls: while any key is held it adds a
// square wave to its output, from the sample the note-on lands on to the
// sample of the note-off, so a note left hanging keeps the track sounding.
// Ringing on, it adds the wave from the block after its first input too, as a
// reverb with no end would (1), or with no input at all (2).
struct Instance
{
    clap_plugin_t plugin {};
    const clap_host_t* host = nullptr;
    double lookAhead = 0.0;
    uint32_t activeLatency = 0;
    bool restartWanted = false;
    bool askInActivate = false;
    bool askEveryBlock = false;
    bool refuseActivate = false;
    int failBlocks = 0;
    int ringOn = 0;
    bool ringing = false;
    uint32_t activations = 0;
    bool held[128] {};
    uint32_t heldCount = 0;
    uint32_t tonePhase = 0;
};

struct ParamRow
{
    clap_id id;
    const char* name;
    double maxValue;
    bool readOnly;
};

constexpr ParamRow kParamRows[] = {
    { kLookAheadId,      "Look-ahead",        4096.0,     false },
    { kAskInActivateId,  "Ask in activate",   1.0,        false },
    { kAskEveryBlockId,  "Ask every block",   1.0,        false },
    { kRefuseActivateId, "Refuse activation", 1.0,        false },
    { kActivationsId,    "Activations",       1000000.0,  true  },
    { kFailBlocksId,     "Fail blocks",       3.0,        false },
    { kRingOnId,         "Ring on",           2.0,        false },
};
constexpr uint32_t kNumParams = sizeof (kParamRows) / sizeof (kParamRows[0]);

Instance& self (const clap_plugin_t* plugin)
{
    return *static_cast<Instance*> (plugin->plugin_data);
}

uint32_t CLAP_ABI audioPortCount (const clap_plugin_t*, bool) { return 1; }

bool CLAP_ABI audioPortGet (const clap_plugin_t*, uint32_t index, bool isInput,
                            clap_audio_port_info_t* info)
{
    if (index != 0 || info == nullptr) return false;
    *info = {};
    info->id = 0;
    std::snprintf (info->name, sizeof (info->name), "%s", isInput ? "Input" : "Output");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}

const clap_plugin_audio_ports_t kAudioPorts { audioPortCount, audioPortGet };

uint32_t CLAP_ABI notePortCount (const clap_plugin_t*, bool isInput) { return isInput ? 1 : 0; }

bool CLAP_ABI notePortGet (const clap_plugin_t*, uint32_t index, bool isInput,
                           clap_note_port_info_t* info)
{
    if (! isInput || index != 0 || info == nullptr) return false;
    *info = {};
    info->id = 0;
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP;
    info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    std::snprintf (info->name, sizeof (info->name), "%s", "Notes");
    return true;
}

const clap_plugin_note_ports_t kNotePorts { notePortCount, notePortGet };

uint32_t CLAP_ABI latencyGet (const clap_plugin_t* plugin)
{
    return self (plugin).activeLatency;
}

const clap_plugin_latency_t kLatency { latencyGet };

uint32_t CLAP_ABI paramCount (const clap_plugin_t*) { return kNumParams; }

bool CLAP_ABI paramGetInfo (const clap_plugin_t*, uint32_t index, clap_param_info_t* info)
{
    if (index >= kNumParams || info == nullptr) return false;
    const auto& row = kParamRows[index];
    *info = {};
    info->id = row.id;
    info->flags = CLAP_PARAM_IS_STEPPED
                | (row.readOnly ? CLAP_PARAM_IS_READONLY : CLAP_PARAM_IS_AUTOMATABLE);
    std::snprintf (info->name, sizeof (info->name), "%s", row.name);
    std::snprintf (info->module, sizeof (info->module), "%s", "");
    info->min_value = 0.0;
    info->max_value = row.maxValue;
    info->default_value = 0.0;
    return true;
}

bool CLAP_ABI paramGetValue (const clap_plugin_t* plugin, clap_id id, double* out)
{
    if (out == nullptr) return false;
    const auto& instance = self (plugin);
    switch (id)
    {
        case kLookAheadId:      *out = instance.lookAhead; return true;
        case kAskInActivateId:  *out = instance.askInActivate ? 1.0 : 0.0; return true;
        case kAskEveryBlockId:  *out = instance.askEveryBlock ? 1.0 : 0.0; return true;
        case kRefuseActivateId: *out = instance.refuseActivate ? 1.0 : 0.0; return true;
        case kActivationsId:    *out = (double) instance.activations; return true;
        case kFailBlocksId:     *out = (double) instance.failBlocks; return true;
        case kRingOnId:         *out = (double) instance.ringOn; return true;
        default:                return false;
    }
}

bool CLAP_ABI paramValueToText (const clap_plugin_t*, clap_id, double value,
                                char* out, uint32_t size)
{
    if (out == nullptr || size == 0) return false;
    std::snprintf (out, size, "%.0f", value);
    return true;
}

bool CLAP_ABI paramTextToValue (const clap_plugin_t*, clap_id, const char* text, double* out)
{
    if (text == nullptr || out == nullptr) return false;
    *out = std::atof (text);
    return true;
}

void readInputEvents (Instance& instance, const clap_input_events_t* events)
{
    if (events == nullptr || events->size == nullptr || events->get == nullptr) return;
    const uint32_t count = events->size (events);
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* header = events->get (events, i);
        if (header == nullptr || header->space_id != CLAP_CORE_EVENT_SPACE_ID
            || header->type != CLAP_EVENT_PARAM_VALUE)
            continue;
        const auto* event = reinterpret_cast<const clap_event_param_value_t*> (header);
        const bool on = event->value >= 0.5;
        switch (event->param_id)
        {
            case kLookAheadId:
                instance.lookAhead = event->value;
                if ((uint32_t) event->value != instance.activeLatency)
                    instance.restartWanted = true;
                break;
            case kAskInActivateId:  instance.askInActivate  = on; break;
            case kAskEveryBlockId:  instance.askEveryBlock  = on; break;
            case kRefuseActivateId: instance.refuseActivate = on; break;
            case kFailBlocksId:     instance.failBlocks     = (int) event->value; break;
            case kRingOnId:         instance.ringOn         = (int) event->value; break;
            default: break;
        }
    }
}

void playNote (Instance& instance, const clap_event_header_t* header)
{
    if (header->space_id != CLAP_CORE_EVENT_SPACE_ID) return;
    const bool on = header->type == CLAP_EVENT_NOTE_ON;
    if (! on && header->type != CLAP_EVENT_NOTE_OFF && header->type != CLAP_EVENT_NOTE_CHOKE)
        return;
    const auto* note = reinterpret_cast<const clap_event_note_t*> (header);
    for (int key = 0; key < 128; ++key)
    {
        if (note->key >= 0 && note->key != key) continue;
        if (instance.held[key] == on) continue;
        instance.held[key] = on;
        if (on) ++instance.heldCount;
        else    --instance.heldCount;
    }
}

void requestRestart (const Instance& instance)
{
    if (instance.host != nullptr && instance.host->request_restart != nullptr)
        instance.host->request_restart (instance.host);
}

void askForRestart (Instance& instance)
{
    if (! instance.restartWanted && ! instance.askEveryBlock) return;
    instance.restartWanted = false;
    requestRestart (instance);
}

void CLAP_ABI paramFlush (const clap_plugin_t* plugin, const clap_input_events_t* in,
                          const clap_output_events_t*)
{
    auto& instance = self (plugin);
    readInputEvents (instance, in);
    askForRestart (instance);
}

const clap_plugin_params_t kParams {
    paramCount, paramGetInfo, paramGetValue, paramValueToText, paramTextToValue, paramFlush
};

bool CLAP_ABI pluginInit (const clap_plugin_t*) { return true; }
void CLAP_ABI pluginDestroy (const clap_plugin_t* plugin) { delete static_cast<Instance*> (plugin->plugin_data); }

bool CLAP_ABI pluginActivate (const clap_plugin_t* plugin, double, uint32_t, uint32_t)
{
    auto& instance = self (plugin);
    ++instance.activations;
    if (instance.askInActivate)
        requestRestart (instance);
    if (instance.refuseActivate)
        return false;
    const auto latency = (uint32_t) instance.lookAhead;
    if (latency == instance.activeLatency) return true;
    instance.activeLatency = latency;
    if (instance.host != nullptr && instance.host->get_extension != nullptr)
        if (const auto* hostLatency = static_cast<const clap_host_latency_t*> (
                instance.host->get_extension (instance.host, CLAP_EXT_LATENCY));
            hostLatency != nullptr && hostLatency->changed != nullptr)
            hostLatency->changed (instance.host);
    return true;
}

void CLAP_ABI pluginDeactivate (const clap_plugin_t*) {}
bool CLAP_ABI pluginStart (const clap_plugin_t*) { return true; }
void CLAP_ABI pluginStop (const clap_plugin_t*) {}
void CLAP_ABI pluginReset (const clap_plugin_t* plugin)
{
    auto& instance = self (plugin);
    for (auto& key : instance.held) key = false;
    instance.heldCount = 0;
    instance.ringing = false;
    instance.tonePhase = 0;
}

clap_process_status CLAP_ABI pluginProcess (const clap_plugin_t* plugin,
                                            const clap_process_t* process)
{
    if (process == nullptr || process->audio_inputs_count != 1
        || process->audio_outputs_count != 1
        || process->audio_inputs == nullptr || process->audio_outputs == nullptr)
        return CLAP_PROCESS_ERROR;

    const auto& in = process->audio_inputs[0];
    const auto& out = process->audio_outputs[0];
    if (in.channel_count != 2 || out.channel_count != 2
        || in.data32 == nullptr || out.data32 == nullptr
        || in.data32[0] == nullptr || in.data32[1] == nullptr
        || out.data32[0] == nullptr || out.data32[1] == nullptr)
        return CLAP_PROCESS_ERROR;

    auto& instance = self (plugin);
    readInputEvents (instance, process->in_events);

    // A square wave of 24-sample half-periods, 1 kHz at 48 kHz.
    static constexpr float kToneLevel = 0.25f;
    static constexpr uint32_t kHalfPeriod = 24;
    const auto* events = process->in_events;
    const uint32_t eventCount = events != nullptr && events->size != nullptr && events->get != nullptr
                              ? events->size (events) : 0;
    uint32_t nextEvent = 0;
    bool plays = false, given = false;
    for (uint32_t frame = 0; frame < process->frames_count; ++frame)
    {
        for (; nextEvent < eventCount; ++nextEvent)
        {
            const auto* header = events->get (events, nextEvent);
            if (header == nullptr) continue;
            if (header->time > frame) break;
            playNote (instance, header);
            given = given || header->type == CLAP_EVENT_NOTE_ON;
        }
        const bool sounds = instance.heldCount > 0 || instance.ringing;
        float tone = 0.0f;
        if (sounds)
            tone = (instance.tonePhase / kHalfPeriod) % 2 == 0 ? kToneLevel : -kToneLevel;
        instance.tonePhase = sounds ? instance.tonePhase + 1 : 0;
        for (uint32_t channel = 0; channel < 2; ++channel)
        {
            given = given || std::fabs (in.data32[channel][frame]) > 1.0e-6f;
            out.data32[channel][frame] = in.data32[channel][frame] + tone;
            plays = plays || out.data32[channel][frame] != 0.0f;
        }
    }
    for (; nextEvent < eventCount; ++nextEvent)
        if (const auto* header = events->get (events, nextEvent); header != nullptr)
            playNote (instance, header);

    instance.ringing = instance.ringOn == 2 || (instance.ringOn == 1 && (instance.ringing || given));

    // request_restart is [thread-safe], so the audio thread may ask directly.
    askForRestart (instance);
    const bool fails = instance.failBlocks == 1 ? plays
                     : instance.failBlocks == 2 ? ! plays
                     : instance.failBlocks == 3 && plays && ! given;
    return fails ? CLAP_PROCESS_ERROR : CLAP_PROCESS_CONTINUE;
}

const void* CLAP_ABI pluginExtension (const clap_plugin_t*, const char* id)
{
    if (std::strcmp (id, CLAP_EXT_AUDIO_PORTS) == 0) return &kAudioPorts;
    if (std::strcmp (id, CLAP_EXT_PARAMS) == 0) return &kParams;
    if (std::strcmp (id, CLAP_EXT_LATENCY) == 0) return &kLatency;
    if (std::strcmp (id, CLAP_EXT_NOTE_PORTS) == 0) return &kNotePorts;
    return nullptr;
}
void CLAP_ABI pluginMainThread (const clap_plugin_t*) {}

const clap_plugin_t* CLAP_ABI createPlugin (const clap_plugin_factory_t*,
                                            const clap_host_t* host,
                                            const char* pluginId)
{
    if (host == nullptr || pluginId == nullptr
        || ! clap_version_is_compatible (host->clap_version)
        || std::strcmp (pluginId, kPluginId) != 0)
        return nullptr;

    auto* instance = new (std::nothrow) Instance;
    if (instance == nullptr) return nullptr;
    instance->host = host;

    auto& plugin = instance->plugin;
    plugin.desc = &kDescriptor;
    plugin.plugin_data = instance;
    plugin.init = pluginInit;
    plugin.destroy = pluginDestroy;
    plugin.activate = pluginActivate;
    plugin.deactivate = pluginDeactivate;
    plugin.start_processing = pluginStart;
    plugin.stop_processing = pluginStop;
    plugin.reset = pluginReset;
    plugin.process = pluginProcess;
    plugin.get_extension = pluginExtension;
    plugin.on_main_thread = pluginMainThread;
    return &plugin;
}

uint32_t CLAP_ABI pluginCount (const clap_plugin_factory_t*) { return 1; }
const clap_plugin_descriptor_t* CLAP_ABI pluginDescriptor (const clap_plugin_factory_t*,
                                                           uint32_t index)
{
    return index == 0 ? &kDescriptor : nullptr;
}
const clap_plugin_factory_t kFactory { pluginCount, pluginDescriptor, createPlugin };

bool CLAP_ABI entryInit (const char*) { return true; }
void CLAP_ABI entryDeinit() {}
const void* CLAP_ABI entryFactory (const char* id)
{
    return std::strcmp (id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr;
}
} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    CLAP_VERSION_INIT, entryInit, entryDeinit, entryFactory
};
