#include "MultiCompStage.h"
#include "../engine/builtin/DafPlugin.h"
#include "../foundation/Text.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

namespace duskstudio
{
namespace
{
// DAF's symbol for a parameter designated as the plug-in's bypass.
constexpr const char* kBypassSymbol        = "daf_bypass";
constexpr const char* kModeSymbol          = "mode";
constexpr const char* kGainReductionSymbol = "gr_meter";
constexpr const char* kKeyEnableSymbol     = "sidechain_enable";
constexpr const char* kListenSymbol        = "global_sidechain_listen";
constexpr const char* kBandGainReductionSymbols[kCompBandCount] = { "gr_low", "gr_lowmid", "gr_highmid", "gr_high" };

// Multi-Comp 2's modes (its duskaudio::MultiCompMode): Opto, FET Black and VCA
// are the strip's three, Bus is the console bus compressor, 7 the multiband.
constexpr int kStripModeCount = 3;
constexpr int kOptoMode       = 0;
constexpr int kFetMode        = 1;
constexpr int kVcaMode        = 2;
constexpr int kBusMode        = 3;
constexpr int kMultibandMode  = 7;

constexpr float kReleasedDb = 0.01f;

// The silence each mode runs once released before its owner may rest it,
// measured on the next phrase against the plug-in run on through a minute of
// silence after loud phrases of 8 to 60 dB of reduction. After these, Opto
// leaves at most 0.004 dB, the VCA (its detector down at its floor) nothing
// and the Bus 0.001 dB. FET BLACK's slow populations let go with a time
// constant of about four seconds, under a reduction already let go: resting
// as it releases left up to 1.6 dB (5 dB at +20 dB Input, 1100 ms Release);
// after 16 s, at most 0.035 dB at its default Input and 0.13 dB at that
// extreme. The multiband, which nothing rests, takes the Bus's.
double restSettleSecondsFor (int mode) noexcept
{
    switch (mode)
    {
        case kOptoMode: return 1.0;
        case kFetMode:  return 16.0;
        case kVcaMode:  return 1.0;
        default:        break;
    }
    return 2.0;
}

std::uint32_t faceMaskFor (CompStage kind) noexcept
{
    switch (kind)
    {
        case CompStage::Strip:     return 0x07u;
        case CompStage::Bus:       return 1u << kBusMode;
        case CompStage::Multiband: break;
    }
    return 1u << kMultibandMode;
}

bool sameBits (float a, float b) noexcept
{
    std::uint32_t x = 0, y = 0;
    std::memcpy (&x, &a, sizeof x);
    std::memcpy (&y, &b, sizeof y);
    return x == y;
}

constexpr float kUnsent = std::numeric_limits<float>::quiet_NaN();

std::size_t nearestEnum (const builtin::DafParamDesc& desc, float value) noexcept
{
    std::size_t nearest = 0;
    for (std::size_t i = 1; i < desc.enumValues.size(); ++i)
        if (std::abs (desc.enumValues[i] - value) < std::abs (desc.enumValues[nearest] - value))
            nearest = i;
    return nearest;
}

// A value whose text Multi-Comp 2 leaves to its host, printed as the plug-in's
// own settings drawer prints one: a switch or stepped control by its label,
// otherwise no decimals for a bare number or a percentage and one with any
// other unit, the unit after a space.
std::string hostText (const builtin::DafParamDesc& desc, float value)
{
    if (! desc.enumValues.empty())
    {
        const auto i = nearestEnum (desc, value);
        return i < desc.enumLabels.size() ? desc.enumLabels[i] : std::string();
    }
    const int decimals = desc.unit.empty() || desc.unit == "%" ? 0 : 1;
    const float scale = decimals == 0 ? 1.0f : 10.0f;
    const float shown = std::abs (value * scale) < 0.5f ? 0.0f : value;   // no "-0.0"
    char number[32] {};
    std::snprintf (number, sizeof number, "%.*f", decimals, (double) shown);
    return desc.unit.empty() ? std::string (number) : std::string (number) + " " + desc.unit;
}

// What hostText writes, a label or a number with or without the unit.
bool hostValueFromText (const builtin::DafParamDesc& desc, const std::string& raw, float& value)
{
    const auto text = dusk::text::trim (raw);
    if (text.empty()) return false;
    const auto lower = dusk::text::toLowerCase (text);
    for (std::size_t i = 0; i < desc.enumLabels.size() && i < desc.enumValues.size(); ++i)
        if (dusk::text::toLowerCase (desc.enumLabels[i]) == lower)
        {
            value = desc.enumValues[i];
            return true;
        }
    const char* begin = text.c_str();
    char* end = nullptr;
    const double parsed = std::strtod (begin, &end);
    if (end == begin || ! std::isfinite (parsed)) return false;
    const auto unit = dusk::text::toLowerCase (dusk::text::trim (end));
    if (! unit.empty() && unit != dusk::text::toLowerCase (desc.unit)) return false;
    value = desc.enumValues.empty() ? (float) parsed
                                    : desc.enumValues[nearestEnum (desc, (float) parsed)];
    return true;
}
} // namespace

struct MultiCompStage::Impl
{
    explicit Impl (CompStage k)
        : kind (k), plugin (builtin::createMultiComp2 (faceMaskFor (k))),
          instance (builtin::multiComp2Instance (*plugin))
    {
    }

    struct Bound
    {
        std::uint32_t index;
        CompParamId   id;
        float         pushed;
    };

    CompStage kind;
    std::unique_ptr<builtin::DafPlugin> plugin;
    // The plug-in object, resolved here so that reset() on the audio thread
    // is a plain call.
    void* instance = nullptr;

    // The kind's parameters, each with its plug-in index and the value it
    // last received (NaN forces the next push).
    std::array<Bound, kCompParamCount> bound {};
    std::size_t boundCount = 0;

    // By plug-in index: the CompParams field behind it, or -1.
    std::vector<int> idByIndex;

    int modeIndex = -1, bypassIndex = -1, grIndex = -1;
    int keyEnableIndex = -1, listenIndex = -1;
    std::array<int, kCompBandCount> bandGrIndex { -1, -1, -1, -1 };
    float pushedMode = kUnsent, pushedBypass = kUnsent;
    float pushedKeyEnable = kUnsent, pushedListen = kUnsent;
    // The plug-in's own bypass as the last push asked for it.
    float wantBypass = 0.0f;
    // The editor seeds the audio thread has taken into account.
    std::uint32_t seedsSeen = 0;
    const char* unresolved = nullptr;

    int channels = 2;
    int keyChannels = 0;
    int maxBlock = 0;
    int latency = 0;
    double sampleRate = 48000.0;
    bool prepared = false;
    // The stage has run since it was last at rest.
    bool held = false;

    float modeFor (int stripMode) const noexcept
    {
        switch (kind)
        {
            case CompStage::Strip:     return (float) std::clamp (stripMode, 0, kStripModeCount - 1);
            case CompStage::Bus:       return (float) kBusMode;
            case CompStage::Multiband: break;
        }
        return (float) kMultibandMode;
    }

    void send (int index, float value, float& last) noexcept
    {
        if (index >= 0 && ! sameBits (value, last))
        {
            last = value;
            plugin->setParameterValue ((std::uint32_t) index, value);
        }
    }

    int indexOf (CompParamId id) const noexcept
    {
        for (std::size_t i = 0; i < boundCount; ++i)
            if (bound[i].id == id)
                return (int) bound[i].index;
        return -1;
    }

    void forgetValues() noexcept
    {
        for (std::size_t i = 0; i < boundCount; ++i)
            bound[i].pushed = kUnsent;
        pushedMode = kUnsent;
    }

    // Before the plug-in runs from rest or goes back to it: an editor's seed
    // may have left its BYPASS showing in the plug-in's own bypass.
    void restoreBypass() noexcept
    {
        if (bypassIndex < 0) return;
        pushedBypass = wantBypass;
        plugin->setParameterValue ((std::uint32_t) bypassIndex, wantBypass);
    }

    void run (const float* L, const float* R, float* outL, float* outR,
              const float* keyL, const float* keyR, int numSamples) noexcept
    {
        const float* inputs[4] = { L, R, keyL, keyR };
        float* outputs[2] = { outL, outR };
        plugin->run (inputs, outputs, (std::uint32_t) numSamples, nullptr, 0);
    }
};

MultiCompStage::MultiCompStage (CompStage kind) : impl (std::make_unique<Impl> (kind))
{
    const auto& descs = impl->plugin->params();
    impl->idByIndex.assign (descs.size(), -1);

    const auto find = [&descs] (const char* symbol) -> int
    {
        for (std::size_t i = 0; i < descs.size(); ++i)
            if (descs[i].symbol == symbol)
                return (int) i;
        return -1;
    };
    const auto resolve = [this, &find] (const char* symbol) -> int
    {
        const int index = find (symbol);
        if (index < 0 && impl->unresolved == nullptr)
            impl->unresolved = symbol;
        return index;
    };

    for (const auto id : compStageParams (kind))
    {
        const int index = resolve (compParamSpec (id).symbol);
        if (index < 0) continue;
        impl->bound[impl->boundCount++] = { (std::uint32_t) index, id, kUnsent };
        impl->idByIndex[(std::size_t) index] = (int) id;
    }
    impl->modeIndex   = resolve (kModeSymbol);
    impl->bypassIndex = resolve (kBypassSymbol);
    impl->grIndex     = resolve (kGainReductionSymbol);
    impl->keyEnableIndex = resolve (kKeyEnableSymbol);
    impl->listenIndex    = resolve (kListenSymbol);
    if (kind == CompStage::Multiband)
        for (int band = 0; band < kCompBandCount; ++band)
            impl->bandGrIndex[(std::size_t) band] = resolve (kBandGainReductionSymbols[band]);

    // A symbol the plug-in lacks would leave its session value unplayed.
    assert (impl->unresolved == nullptr);
    assert (impl->instance != nullptr);
}

MultiCompStage::~MultiCompStage() = default;

void MultiCompStage::prepare (double sampleRate, int blockSize, int channels)
{
    auto& plugin = *impl->plugin;
    const int bs = std::max (1, blockSize);

    plugin.deactivate();
    impl->channels = channels == 1 ? 1 : 2;
    impl->keyChannels = impl->kind == CompStage::Multiband ? 0 : 2;
    builtin::setMultiComp2Layout (impl->instance, impl->channels, impl->keyChannels);

    // A fixed mode is in place before the plug-in prepares, so its first block
    // runs it from rest, and so is its own bypass, which an editor's seed may
    // have left showing the engage switch.
    if (impl->modeIndex >= 0 && impl->kind != CompStage::Strip)
        plugin.setParameterValue ((std::uint32_t) impl->modeIndex, impl->modeFor (0));
    if (impl->bypassIndex >= 0)
        plugin.setParameterValue ((std::uint32_t) impl->bypassIndex, impl->wantBypass);

    plugin.activate (sampleRate, bs);
    impl->latency = std::max (0, plugin.latencySamples());
    impl->maxBlock = bs;
    impl->sampleRate = std::isfinite (sampleRate) && sampleRate > 0.0 ? sampleRate : 48000.0;
    impl->held = false;
    impl->prepared = true;
    impl->forgetValues();
    impl->pushedBypass = kUnsent;
    impl->pushedKeyEnable = kUnsent;
    impl->pushedListen = kUnsent;
}

int MultiCompStage::latencySamples() const noexcept
{
    return impl->latency;
}

void MultiCompStage::pushParameters (const CompParams& comp, bool enabled, int stripMode,
                                     bool listen) noexcept
{
    auto& s = *impl;
    const float bypass = enabled ? 0.0f : 1.0f;
    s.wantBypass = bypass;
    // A seed went into the plug-in behind this record of what was pushed, so
    // everything goes again. The seed's BYPASS stays while the plug-in is at
    // rest: process() restores the plug-in's own before it runs.
    if (const auto seeds = editorSeeds.load (std::memory_order_acquire); seeds != s.seedsSeen)
    {
        s.seedsSeen = seeds;
        s.forgetValues();
        s.pushedBypass = s.held ? kUnsent : bypass;
    }
    for (std::size_t i = 0; i < s.boundCount; ++i)
    {
        auto& b = s.bound[i];
        s.send ((int) b.index, comp.get (b.id), b.pushed);
    }
    s.send (s.modeIndex, s.modeFor (stripMode), s.pushedMode);
    s.send (s.bypassIndex, bypass, s.pushedBypass);
    s.send (s.listenIndex, listen ? 1.0f : 0.0f, s.pushedListen);
}

void MultiCompStage::process (float* L, float* R, int numSamples) noexcept
{
    processKeyed (L, R, nullptr, nullptr, numSamples);
}

void MultiCompStage::processKeyed (float* L, float* R, const float* keyL, const float* keyR,
                                   int numSamples) noexcept
{
    auto& s = *impl;
    if (numSamples <= 0 || ! s.prepared || L == nullptr) return;
    assert (s.channels == 1 || R != nullptr);
    if (s.channels == 2 && R == nullptr) return;
    if (s.keyChannels == 0) keyL = nullptr;
    if (keyL == nullptr) keyR = nullptr;
    else if (keyR == nullptr) keyR = keyL;
    s.send (s.keyEnableIndex, keyL != nullptr ? 1.0f : 0.0f, s.pushedKeyEnable);

    if (! s.held)
    {
        s.held = true;
        s.restoreBypass();
    }
    // The plug-in reads every input sample before it writes that output
    // sample, so in place is contractual. A block over the prepared size runs
    // in prepared-size parts.
    for (int offset = 0; offset < numSamples; offset += s.maxBlock)
    {
        const int n = std::min (s.maxBlock, numSamples - offset);
        float* l = L + offset;
        float* r = s.channels == 2 ? R + offset : nullptr;
        s.run (l, r, l, r, keyL != nullptr ? keyL + offset : nullptr,
               keyR != nullptr ? keyR + offset : nullptr, n);
    }
}

void MultiCompStage::reset() noexcept
{
    auto& s = *impl;
    if (! s.held || ! s.prepared) return;
    s.held = false;
    // The rest the reset leaves starts from the plug-in's bypass as it is.
    s.restoreBypass();
    builtin::resetMultiComp2 (s.instance);
}

float MultiCompStage::gainReductionDb() const noexcept
{
    if (impl->grIndex < 0) return 0.0f;
    return impl->plugin->getParameterValue ((std::uint32_t) impl->grIndex);
}

bool MultiCompStage::released() const noexcept
{
    return gainReductionDb() >= -kReleasedDb;
}

int MultiCompStage::restSettleSamples() const noexcept
{
    const auto& s = *impl;
    const int mode = std::isfinite (s.pushedMode) ? (int) s.pushedMode : (int) s.modeFor (kFetMode);
    return (int) std::ceil (restSettleSecondsFor (mode) * s.sampleRate);
}

bool MultiCompStage::settingsMoved (const CompParams& comp, int stripMode, bool listen) const noexcept
{
    const auto& s = *impl;
    for (std::size_t i = 0; i < s.boundCount; ++i)
        if (! sameBits (comp.get (s.bound[i].id), s.bound[i].pushed))
            return true;
    if (s.listenIndex >= 0 && ! sameBits (listen ? 1.0f : 0.0f, s.pushedListen))
        return true;
    return s.modeIndex >= 0 && ! sameBits (s.modeFor (stripMode), s.pushedMode);
}

bool MultiCompStage::keyedLastBlock() const noexcept
{
    return sameBits (impl->pushedKeyEnable, 1.0f);
}

float MultiCompStage::busFadePosition() const noexcept
{
    return builtin::multiComp2BusFadePosition (impl->instance);
}

bool MultiCompStage::busFadeTravelling (bool fadeOn) const noexcept
{
    if (impl->kind != CompStage::Bus) return false;
    const float position = busFadePosition();
    return fadeOn ? position < 1.0f : position > 0.0f;
}

float MultiCompStage::bandGainReductionDb (int band) const noexcept
{
    if (band < 0 || band >= kCompBandCount) return 0.0f;
    const int index = impl->bandGrIndex[(std::size_t) band];
    return index < 0 ? 0.0f : impl->plugin->getParameterValue ((std::uint32_t) index);
}

builtin::DafPlugin& MultiCompStage::plugin() noexcept
{
    return *impl->plugin;
}

void MultiCompStage::setEditorButton (const builtin::MultiComp2HostButton* button) noexcept
{
    builtin::setMultiComp2HostButton (impl->instance, button);
}

std::string MultiCompStage::valueText (CompParamId id, float value) const
{
    const int index = impl->indexOf (id);
    if (index < 0) return {};
    char text[64] {};
    if (impl->plugin->getParameterValueText ((std::uint32_t) index, value, text, (std::uint32_t) sizeof text))
        return text;
    return hostText (impl->plugin->params()[(std::size_t) index], value);
}

std::string MultiCompStage::stepsText (CompParamId id, const char* separator) const
{
    if (impl->indexOf (id) < 0) return {};
    const auto& spec = compParamSpec (id);
    std::vector<std::string> steps;
    if (spec.integer)
        for (float v = spec.hostMin; v <= spec.hostMax; v += 1.0f)
            steps.push_back (valueText (id, v));
    else
        steps = { valueText (id, spec.hostMin), valueText (id, spec.hostMax) };
    return dusk::text::joinIntoString (steps, separator != nullptr ? separator : "");
}

bool MultiCompStage::valueFromText (CompParamId id, const std::string& text, float& value) const
{
    const int index = impl->indexOf (id);
    if (index < 0) return false;
    const auto& plugin = *impl->plugin;
    const auto& desc = plugin.params()[(std::size_t) index];
    // A parameter the plug-in prints itself reads only as the plug-in reads
    // it: its readout is not its host value, so a bare number cannot stand in.
    char probe[64] {};
    const bool ownText = plugin.getParameterValueText ((std::uint32_t) index, desc.defaultValue,
                                                       probe, (std::uint32_t) sizeof probe);
    float parsed = 0.0f;
    const auto typed = dusk::text::trim (text);
    const bool read = ownText ? plugin.getParameterValueFromText ((std::uint32_t) index, typed.c_str(), parsed)
                              : hostValueFromText (desc, typed, parsed);
    if (! read) return false;
    if (! std::isfinite (parsed)) return false;
    value = clampCompParam (id, parsed);
    return true;
}

CompStage MultiCompStage::kind() const noexcept
{
    return impl->kind;
}

const char* MultiCompStage::unresolvedSymbol() const noexcept
{
    return impl->unresolved;
}

float MultiCompStage::sessionValue (const CompParams& comp, bool engaged, int stripMode,
                                    int index) const noexcept
{
    const auto& s = *impl;
    if (index < 0 || index >= (int) s.idByIndex.size())
        return 0.0f;
    if (index == s.bypassIndex)
        return engaged ? 0.0f : 1.0f;
    if (index == s.modeIndex)
        return s.modeFor (stripMode);
    if (const int id = s.idByIndex[(std::size_t) index]; id >= 0)
        return comp.get ((CompParamId) id);
    return s.plugin->getParameterValue ((std::uint32_t) index);
}

void MultiCompStage::setSessionValue (CompParams& comp, std::atomic<bool>& engaged,
                                      std::atomic<int>* stripMode, int index, float value) const noexcept
{
    const auto& s = *impl;
    if (index < 0 || index >= (int) s.idByIndex.size() || ! std::isfinite (value))
        return;
    if (index == s.bypassIndex)
    {
        engaged.store (value < 0.5f, std::memory_order_relaxed);
        return;
    }
    if (index == s.modeIndex)
    {
        const long mode = std::lround (value);
        if (s.kind == CompStage::Strip && stripMode != nullptr && mode >= 0 && mode < kStripModeCount)
            stripMode->store ((int) mode, std::memory_order_relaxed);
        return;
    }
    if (const int id = s.idByIndex[(std::size_t) index]; id >= 0)
        comp.set ((CompParamId) id, value);
}

bool MultiCompStage::isEngageParam (int index) const noexcept
{
    return index >= 0 && index == impl->bypassIndex;
}

bool MultiCompStage::isModeParam (int index) const noexcept
{
    return index >= 0 && index == impl->modeIndex;
}

std::optional<CompParamId> MultiCompStage::sessionParam (int index) const noexcept
{
    if (index < 0 || index >= (int) impl->idByIndex.size()) return std::nullopt;
    const int id = impl->idByIndex[(std::size_t) index];
    if (id < 0) return std::nullopt;
    return (CompParamId) id;
}

void MultiCompStage::setEditorOpen (bool open) noexcept
{
    editorsOpen.fetch_add (open ? 1 : -1, std::memory_order_relaxed);
}

void MultiCompStage::seedEditor (const CompParams& comp, bool engaged, int stripMode) noexcept
{
    // Only what the constructor resolved is read here, and only the plug-in's
    // parameters are written: none of the audio thread's own state.
    const auto& s = *impl;
    auto& plugin = *s.plugin;
    for (std::size_t i = 0; i < s.boundCount; ++i)
        plugin.setParameterValue (s.bound[i].index, comp.get (s.bound[i].id));
    if (s.modeIndex >= 0)
        plugin.setParameterValue ((std::uint32_t) s.modeIndex, s.modeFor (stripMode));
    if (s.bypassIndex >= 0)
        plugin.setParameterValue ((std::uint32_t) s.bypassIndex, engaged ? 0.0f : 1.0f);
    editorSeeds.fetch_add (1, std::memory_order_release);
}

float MultiCompStage::editorReading (int index) const noexcept
{
    if (index < 0 || index >= (int) impl->idByIndex.size()) return 0.0f;
    return builtin::multiComp2EditorValue (impl->instance, (std::uint32_t) index);
}
} // namespace duskstudio
