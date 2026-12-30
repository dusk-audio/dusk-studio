#include "SessionSerializer.h"
#include "ChannelEqMarking.h"
#include "CompMigration.h"
#include "MidiBindingState.h"
#include "SessionBackups.h"
#include "TrackInsertReferences.h"
#include "../foundation/AtomicFile.h"
#include "../foundation/Fs.h"
#include "../foundation/Json.h"
#if DUSKSTUDIO_HAS_NATIVE_VST3
 #include "../engine/vst3/Vst3StandardHostState.h"
#endif
#include <nlohmann/json.hpp>
#if DUSKSTUDIO_HAS_DUSK_DSP
 #include <dsp/FourKEQDSP.hpp>
#endif
#include <limits>

#if JUCE_LINUX || JUCE_MAC
 #include <fcntl.h>
 #include <sys/stat.h>
 #include <unistd.h>
#elif JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace duskstudio
{
namespace json = ::dusk::json;

// maxTargetIndexFor lives next to the binding types, which can't see the
// session's counts, so it packs (track, aux) with its own lane constant.
static_assert (kPackedAuxLanes == Session::kNumAuxLanes
               && kPackedAuxLanes == ChannelStripParams::kNumAuxSends,
               "binding aux-lane packing must match the session's aux lanes");

namespace
{
// clamp with jlimit's argument order (lo, hi, value).
template <typename T>
inline T jlimit (T lo, T hi, T value) noexcept { return std::clamp (value, lo, std::max (lo, hi)); }

// Save path builds ordered_json so key order follows insertion order, keeping
// session.json diffs stable across saves.
using JObj = nlohmann::ordered_json;
using juce::File;
using juce::String;

inline std::string toStd (const String& s) { return s.toStdString(); }

void writeInsertSelection (JObj& hardware, HardwareInsertParams::Selection selection)
{
    if (selection == HardwareInsertParams::Selection::Hardware) hardware["selection"] = "hardware";
    if (selection == HardwareInsertParams::Selection::Plugin) hardware["selection"] = "plugin";
    if (selection == HardwareInsertParams::Selection::Empty) hardware["selection"] = "empty";
}

HardwareInsertParams::Selection readInsertSelection (const nlohmann::json& hardware)
{
    const auto choice = json::getString (hardware, "selection");
    if (choice == "hardware") return HardwareInsertParams::Selection::Hardware;
    if (choice == "plugin") return HardwareInsertParams::Selection::Plugin;
    if (choice == "empty") return HardwareInsertParams::Selection::Empty;
    return HardwareInsertParams::Selection::Automatic;
}

using Lv2ModelFields = std::array<std::string, 3>;

Lv2ModelFields lv2ModelFields (const Track& track)
{
    return { track.nativeLv2Path, track.nativeLv2PluginId, track.nativeLv2StateBase64 };
}

Lv2ModelFields lv2ModelFields (const AuxLane& lane, std::size_t slot)
{
    return { lane.nativeLv2Path[slot], lane.nativeLv2PluginId[slot],
             lane.nativeLv2StateBase64[slot] };
}

Lv2ModelFields lv2ModelFields (const nlohmann::json& obj)
{
    return { json::getString (obj, "native_lv2_path"), json::getString (obj, "native_lv2_plugin"),
             json::getString (obj, "native_lv2_state") };
}

void writeLv2ModelFields (JObj& obj, Lv2ModelFields fields)
{
    auto& [path, pluginId, state] = fields;
    obj["native_lv2_path"] = std::move (path);
    obj["native_lv2_plugin"] = std::move (pluginId);
    obj["native_lv2_state"] = std::move (state);
}

void restoreLv2ModelFields (Track& track, const Lv2ModelFields& fields)
{
    const auto& [path, pluginId, state] = fields;
    track.nativeLv2Path = path;
    track.nativeLv2PluginId = pluginId;
    track.nativeLv2StateBase64 = state;
}

void restoreLv2ModelFields (AuxLane& lane, std::size_t slot, const Lv2ModelFields& fields)
{
    const auto& [path, pluginId, state] = fields;
    lane.nativeLv2Path[slot] = path;
    lane.nativeLv2PluginId[slot] = pluginId;
    lane.nativeLv2StateBase64[slot] = state;
}

File fileFromPath (const std::filesystem::path& path)
{
    const auto utf8 = path.u8string();
    return File (String::fromUTF8 (utf8.c_str()));
}

inline JObj descriptorToObject (const PluginDescriptor& descriptor)
{
    return descriptor.toJsonObject();
}

inline std::optional<PluginDescriptor> descriptorFromObject (
    const nlohmann::json& value) noexcept
{
    PluginDescriptor descriptor;
    if (PluginDescriptor::fromJsonObject (value, descriptor))
        return descriptor;
    return std::nullopt;
}

#if DUSKSTUDIO_HAS_NATIVE_VST3
std::optional<Vst3BindingParameter> migrateLegacyVst3Slot (nlohmann::json& slot)
{
    if (! json::getString (slot, "native_vst3_path").empty()) return std::nullopt;

    auto descriptor = descriptorFromObject (json::child (slot, "plugin_descriptor"));
    const bool structuredDescriptor = descriptor.has_value();
    if (! descriptor)
        descriptor = vst3::standardhost::readLegacyDescriptor (json::getString (slot, "plugin_desc_xml"));

    vst3::standardhost::NativeReference moved;
    if (! descriptor || ! vst3::standardhost::migrate (*descriptor, json::getString (slot, "plugin_state"), moved))
        return std::nullopt;

    slot["native_vst3_path"] = std::move (moved.path);
    slot["native_vst3_plugin"] = moved.pluginId;
    slot["native_vst3_state"] = std::move (moved.stateBase64);
    // An invalid structured object still gets the loader's rejection diagnostic.
    if (structuredDescriptor)
        slot.erase ("plugin_descriptor");
    slot.erase ("plugin_desc_xml");
    slot.erase ("plugin_state");
    return Vst3BindingParameter { std::move (moved.pluginId), std::move (descriptor->version), std::nullopt };
}
#endif

// Bump whenever an older build could misread or silently discard meaningful
// data from a newer session. Optional fields that are safe to lose do not
// require a bump; persistent take provenance is not safe to lose on re-save.
// Loader rejects sessions with version > kFormatVersion (newer Dusk Studio
// can read older files via migrateSession; older Dusk Studio refusing
// newer files is safer than silently dropping fields).
constexpr int kFormatVersion = 19;

inline bool hasTakeProvenance (const TakeProvenance& provenance) noexcept
{
    return provenance.capturedAtMs > 0
        || provenance.loopPassOrdinal > 0
        || provenance.partialPass
        || provenance.printed
        || provenance.stripSettings != 0;
}

inline void addTakeProvenance (JObj& parent, const TakeProvenance& provenance)
{
    if (! hasTakeProvenance (provenance)) return;

    JObj value;
    if (provenance.capturedAtMs > 0)
        value["captured_at_ms"] = provenance.capturedAtMs;
    if (provenance.loopPassOrdinal > 0)
        value["loop_pass"] = provenance.loopPassOrdinal;
    if (provenance.partialPass)
        value["partial"] = true;
    if (provenance.printed)
        value["printed"] = true;
    if (provenance.stripSettings != 0)
        value["strip_settings"] = provenance.stripSettings;
    parent["take_provenance"] = std::move (value);
}

inline std::uint64_t parseId (const nlohmann::json& parent, const char* key) noexcept
{
    return (std::uint64_t) std::max ((std::int64_t) 0, json::getInt64 (parent, key, 0));
}

inline TakeProvenance parseTakeProvenance (const nlohmann::json& parent) noexcept
{
    const auto& value = json::child (parent, "take_provenance");
    TakeProvenance provenance;
    provenance.capturedAtMs = std::max (
        (std::int64_t) 0, json::getInt64 (value, "captured_at_ms", 0));
    provenance.loopPassOrdinal = std::max (
        0, json::getInt (value, "loop_pass", 0));
    provenance.partialPass = json::getBool (value, "partial", false);
    provenance.printed = json::getBool (value, "printed", false);
    provenance.stripSettings = parseId (value, "strip_settings");
    return provenance;
}

// Tape settings used to live in the master's plugin-state blob: base64 of
// JUCE's AudioProcessor::copyXmlToBinary container wrapped around the APVTS
// "Parameters" tree. The container is a uint32 LE magic, a uint32 LE text
// length, then the uncompressed single-line XML - parsed inline here so the
// session layer doesn't take a dependency on the plugin-hosting module just
// to read a format we only ever migrate away from.
inline std::unique_ptr<juce::XmlElement> parseProcessorStateBlob (const std::string& base64)
{
    juce::MemoryBlock mb;
    if (base64.empty() || ! mb.fromBase64Encoding (juce::String (base64)))
        return {};

    const auto size = mb.getSize();
    if (size <= 8) return {};

    const auto* bytes = static_cast<const std::uint8_t*> (mb.getData());
    const auto readLe32 = [bytes] (size_t at)
    {
        return (std::uint32_t) bytes[at]
             | ((std::uint32_t) bytes[at + 1] << 8)
             | ((std::uint32_t) bytes[at + 2] << 16)
             | ((std::uint32_t) bytes[at + 3] << 24);
    };
    if (readLe32 (0) != 0x21324356u) return {};

    const auto textLen = (size_t) readLe32 (4);
    if (textLen == 0) return {};

    return juce::parseXML (juce::String::fromUTF8 (
        reinterpret_cast<const char*> (bytes + 8),
        (int) std::min (textLen, size - 8)));
}

// One-way migration of that blob into TapeParams. Choice parameters store
// their index in the same "value" attribute floats use. The donor's dead
// "saturation" param and the engine-owned "oversampling" / "bypass" are
// deliberately not modelled and fall through. "noiseEnabled" is carried for
// Tape Machine 2's editor only: the core gates noise on the amount alone.
inline void migrateTapeStateBlob (const std::string& base64, TapeParams& t)
{
    const auto xml = parseProcessorStateBlob (base64);
    if (xml == nullptr) return;

    // Clamp before rounding: a hand-edited blob can carry a value far outside
    // int range, where std::lround is undefined.
    const auto storeInt = [] (std::atomic<int>& dst, float v, int hi)
    {
        dst.store ((int) std::lround (jlimit (0.0f, (float) hi, v)));
    };
    const auto storeFloat = [] (std::atomic<float>& dst, float v, float lo, float hi)
    {
        dst.store (jlimit (lo, hi, v));
    };

    for (auto* p : xml->getChildWithTagNameIterator ("PARAM"))
    {
        if (! p->hasAttribute ("value")) continue;
        const auto  id = p->getStringAttribute ("id");
        const float v  = (float) p->getDoubleAttribute ("value");
        if (! std::isfinite (v)) continue;

        if      (id == "tapeMachine")   storeInt   (t.machine,     v, 1);
        else if (id == "tapeSpeed")     storeInt   (t.speed,       v, 2);
        else if (id == "tapeType")      storeInt   (t.type,        v, 3);
        else if (id == "signalPath")    storeInt   (t.signalPath,  v, 3);
        else if (id == "eqStandard")    storeInt   (t.eqStandard,  v, 1);
        else if (id == "calibration")   storeInt   (t.calibration, v, 3);
        else if (id == "inputGain")     storeFloat (t.inputGainDb,  v, -12.0f, 12.0f);
        else if (id == "bias")          storeFloat (t.bias,         v, 0.0f, 100.0f);
        else if (id == "highpassFreq")  storeFloat (t.highpassHz,   v, 20.0f, 500.0f);
        else if (id == "lowpassFreq")   storeFloat (t.lowpassHz,    v, 3000.0f, 20000.0f);
        else if (id == "noiseAmount")   storeFloat (t.noiseAmount,  v, 0.0f, 100.0f);
        else if (id == "wowAmount")     storeFloat (t.wow,          v, 0.0f, 100.0f);
        else if (id == "flutterAmount") storeFloat (t.flutter,      v, 0.0f, 100.0f);
        else if (id == "outputGain")    storeFloat (t.outputGainDb, v, -12.0f, 12.0f);
        else if (id == "autoCal")       t.autoCal.store  (v >= 0.5f);
        else if (id == "autoComp")      t.autoComp.store (v >= 0.5f);
        else if (id == "noiseEnabled")  t.noiseEnabled.store (v >= 0.5f);
    }
}

// Finite-guard AND range-clamp in one step, for the mixer parameters that feed
// DSP directly. Clamping alone is not enough: a non-finite value passes through
// std::clamp unchanged (NaN compares false against both bounds), and the
// fallback covers the case where the value is not a number at all.
inline void storeFiniteClampedFloat (std::atomic<float>& dst,
                                     const nlohmann::json& src,
                                     float fallback, float minimum, float maximum) noexcept
{
    dst.store (std::clamp (json::finiteFloat (src, fallback), minimum, maximum),
               std::memory_order_relaxed);
}

// Same contract addressed by key, for the fields that are written unconditionally
// (an absent key resets to the fallback rather than retaining the live value).
inline void storeFiniteClampedFloat (std::atomic<float>& dst,
                                     const nlohmann::json& parent, const char* key,
                                     float fallback, float minimum, float maximum) noexcept
{
    dst.store (std::clamp (json::getFiniteFloat (parent, key, fallback), minimum, maximum),
               std::memory_order_relaxed);
}

// A compressor's key source: a track slot, or none for one absent, not a
// whole number or out of range.
int loadKeySource (const nlohmann::json& comp)
{
    static constexpr int kNone = ChannelStripParams::kNoKeySource;
    if (! json::has (comp, "key_source")) return kNone;
    const auto& v = comp["key_source"];
    if (! v.is_number_integer()) return kNone;
    const auto slot = v.get<std::int64_t>();
    return slot >= 0 && slot < Session::kNumTracks ? (int) slot : kNone;
}

// Every parameter the stage stores, under the plug-in's symbol and in its host
// domain.
void putCompParams (JObj& obj, const CompParams& comp, CompStage stage)
{
    for (const auto id : compStageParams (stage))
    {
        const auto& spec = compParamSpec (id);
        const float v = clampCompParam (id, comp.get (id));
        if (spec.integer) obj[spec.symbol] = (int) v;
        else              obj[spec.symbol] = v;
    }
}

// An absent value, or one that is not a finite number, takes the parameter's
// default, in every section: the object holds Multi-Comp 2's parameters, whose
// set grows with the plug-in, so a key a session lacks is one it never set.
void loadCompParams (CompParams& comp, CompStage stage, const nlohmann::json& obj)
{
    for (const auto id : compStageParams (stage))
    {
        const auto& spec = compParamSpec (id);
        comp.set (id, json::has (obj, spec.symbol) ? json::finiteFloat (obj[spec.symbol], spec.hostDefault)
                                                   : spec.hostDefault);
    }
}

// Parse one automation point from JSON, hardening every field against a
// hand-edited or truncated file: timeSamples >= 0 and recordedAtBPM finite.
// The lane evaluator's binary search assumes non-negative, sorted times, and
// no downstream retime math should ever see a non-finite anchor tempo. value
// is range-limited to [0, 1].
inline AutomationPoint parseAutomationPoint (const nlohmann::json& pv, double fallbackBpm) noexcept
{
    // The fallback itself must be strictly positive + finite - a 0/negative session
    // tempo would otherwise pass straight through as recordedAtBPM and break retime math.
    const float safeFallback = (std::isfinite (fallbackBpm) && fallbackBpm > 0.0) ? (float) fallbackBpm : 120.0f;
    AutomationPoint pt;
    // Validate finiteness AND int64 range BEFORE narrowing - casting a +inf or
    // out-of-range double (a hand-edited 1e40) to int64 is UB. 2^63 is exactly
    // representable as double; the strict upper bound rejects it. Non-finite /
    // negative / oversized time -> 0.
    const double rawT = json::getDouble (pv, "t", 0.0);
    pt.timeSamples   = (std::isfinite (rawT) && rawT > 0.0 && rawT < 9223372036854775808.0)
                           ? (std::int64_t) rawT : (std::int64_t) 0;
    // Guarded before the narrowing rather than after it: a NaN would slip
    // through jlimit unchanged (it compares false both ways) and a double past
    // float range is UB to cast at all. Both resolve to the fallback.
    pt.value         = jlimit (0.0f, 1.0f, json::getFiniteFloat (pv, "v", 0.0f));
    const float bpm  = json::getFiniteFloat (pv, "bpm", safeFallback);
    // A zero / negative bpm would break tempo-retime math (division by it).
    pt.recordedAtBPM = bpm > 0.0f ? bpm : safeFallback;
    return pt;
}

// A format-7 channel EQ dial's range for each frequency, indexed by
// ChannelStripParams::EqFreq. The v7 loader clamped a stored dial to it before
// the core played it, so the migrator does too, and a v8 file's "freq_dial"
// past it is not one the migrator kept.
struct V7DialRange { float lo, hi; };
constexpr V7DialRange kV7DialRanges[ChannelStripParams::kNumEqFreqs] {
    {   20.0f,   300.0f },   // HPF
    { 3000.0f, 20000.0f },   // LPF
    {   20.0f,   400.0f },   // LF
    {  100.0f,  4000.0f },   // LM
    {  600.0f, 13000.0f },   // HM
    { 1000.0f, 20000.0f },   // HF
};
constexpr const char* kFreqDialKey = "freq_dial";
// The voicing a kept dial plays in, "brown" or "black", which a switched
// track's own "type" is not.
constexpr const char* kFreqDialTypeKey = "freq_dial_type";

inline V7DialRange v7DialRange (ChannelStripParams::EqFreq f) noexcept
{
    return kV7DialRanges[(size_t) f];
}

#if DUSKSTUDIO_HAS_DUSK_DSP
// The frequency the v7 -> v8 migrator stores for a band or filter whose v7
// dial, clamped to kV7DialRanges, is dial: the Hz it played. A filter dial at
// the OFF end of its range stays as its frequency, and a filter that played
// past its OFF end stops a hertz short of it, so a filter that was on stays on
// and its knob still shows a frequency.
float hzForV7Dial (ChannelStripParams::EqFreq f, float dial, bool black) noexcept
{
    using EQ = duskaudio::FourKEQDSP;
    using EqFreq = ChannelStripParams::EqFreq;
    switch (f)
    {
        case EqFreq::Hpf:
        case EqFreq::Lpf:
        {
            const bool highPass = f == EqFreq::Hpf;
            const float off = highPass ? v7DialRange (f).lo : v7DialRange (f).hi;
            if (std::abs (dial - off) <= 0.5f) return dial;
            const float hz = EQ::hzForCalibratedFilterControl (dial, highPass, black);
            return highPass ? std::max (hz, ChannelStripParams::kHpfOffHz + 1.0f)
                            : std::min (hz, ChannelStripParams::kLpfOffHz - 1.0f);
        }
        case EqFreq::Lf: return EQ::hzForCalibratedEqControl (dial, EQ::Band::LF, black, false);
        case EqFreq::Lm: return EQ::hzForCalibratedEqControl (dial, EQ::Band::LM, black, true);
        case EqFreq::Hm: return EQ::hzForCalibratedEqControl (dial, EQ::Band::HM, black, true);
        case EqFreq::Hf: break;
    }
    return EQ::hzForCalibratedEqControl (dial, EQ::Band::HF, black, false);
}
#endif

// Whether dial, in voicing black, is the one the migrator kept beside the
// frequency hz a band or filter loaded with. Any other dial, hand-edited or
// mismatched, would play one frequency under a knob that shows another. The
// migrator's own output reloads bit for bit; the margin takes a different
// libm's last bits when a session moves between systems.
bool keptV7DialMatches (ChannelStripParams::EqFreq f, float dial, bool black, float hz) noexcept
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    const auto range = v7DialRange (f);
    if (! (dial >= range.lo && dial <= range.hi)) return false;   // NaN and 0 fail it too
    const float expected = hzForV7Dial (f, dial, black);
    return std::abs (hz - expected) <= 1.0e-5f * expected;
#else
    (void) f; (void) dial; (void) black; (void) hz;
    return false;
#endif
}

// Up to format 7 a channel EQ band's "freq", and the HPF's and LPF's, was a
// dial position of the 4K EQ core, clamped on load to kV7DialRanges; the
// core's measured dial law put the band or filter somewhere else. Rewrites each
// one as the exact Hz that position played, past the knob's range if that is
// where it played, and keeps the position as "freq_dial", which formats 8 to
// 11 played through the core's dial API until the frequency moved. A filter
// still does (LegacyEqDial; the loader holds an HPF past its knob,
// ChannelStripParams::kHpfHeldMaxHz); a band's dial becomes its marking again
// in the 11 -> 12 step (migrateStripEqBandsToMarkings).
bool migrateStripEqDialsToHz (nlohmann::json& root)
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    using EqFreq = ChannelStripParams::EqFreq;
    struct V7Band { const char* key; EqFreq freq; float fallback; };
    static constexpr V7Band kBands[] {
        { "lf", EqFreq::Lf,  100.0f },
        { "lm", EqFreq::Lm,  600.0f },
        { "hm", EqFreq::Hm, 2000.0f },
        { "hf", EqFreq::Hf, 8000.0f },
    };
    // A filter's off position is the end of its range, 20 Hz or 20 kHz, and
    // its fallback. Every filter keeps its dial: an HPF left switched on at
    // OFF played a filter too.
    struct V7Filter { const char* key; EqFreq freq; bool highPass; };
    static constexpr V7Filter kFilters[] {
        { "hpf", EqFreq::Hpf, true },
        { "lpf", EqFreq::Lpf, false },
    };

    const auto tracks = root.find ("tracks");
    if (tracks == root.end() || ! tracks->is_array()) return true;
    for (auto& track : *tracks)
    {
        if (! track.is_object()) continue;
        const auto eq = track.find ("eq");
        const bool hasEq = eq != track.end() && eq->is_object();
        const bool black = hasEq && json::getString (*eq, "type") == "black";
        for (const auto& b : kBands)
        {
            if (! hasEq) break;
            const auto band = eq->find (b.key);
            if (band == eq->end() || ! band->is_object()) continue;
            const auto range = v7DialRange (b.freq);
            const float dial = std::clamp (json::getFiniteFloat (*band, "freq", b.fallback),
                                           range.lo, range.hi);
            (*band)["freq"] = hzForV7Dial (b.freq, dial, black);
            (*band)[kFreqDialKey] = dial;
        }
        for (const auto& f : kFilters)
        {
            const auto filter = track.find (f.key);
            if (filter == track.end() || ! filter->is_object() || ! json::has (*filter, "freq")) continue;
            const auto range = v7DialRange (f.freq);
            const float off = f.highPass ? range.lo : range.hi;
            const float dial = std::clamp (json::getFiniteFloat (*filter, "freq", off), range.lo, range.hi);
            (*filter)["freq"] = hzForV7Dial (f.freq, dial, black);
            (*filter)[kFreqDialKey] = dial;
        }
    }
    return true;
#else
    (void) root;
    std::fprintf (stderr,
                  "[Dusk Studio/SessionSerializer] this build has no 4K EQ core to convert "
                  "a v7 session's EQ dial positions - refusing to load it\n");
    return false;
#endif
}

// Formats 8 to 11 stored a channel EQ band's "freq" as the Hz it played
// through the core's Hz API, with the format-7 dial a converted band still
// played beside it as "freq_dial". Format 12 stores the band's frequency
// marking, which the strip plays through the core's dial law as 4K EQ 2 does.
// A band still carrying the dial the v7 -> v8 step kept for its Hz in the
// track's voicing takes that dial; any other band, one whose dial a voicing
// switch suspended included, takes the marking that plays its Hz in the
// track's voicing. Both are held at the ends of the core's anchor table. The
// filters keep their Hz and their dials.
bool migrateStripEqBandsToMarkings (nlohmann::json& root)
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    using EQ = duskaudio::FourKEQDSP;
    using EqFreq = ChannelStripParams::EqFreq;
    struct Band { const char* key; EqFreq freq; EQ::Band band; };
    static constexpr Band kBands[] {
        { "lf", EqFreq::Lf, EQ::Band::LF },
        { "lm", EqFreq::Lm, EQ::Band::LM },
        { "hm", EqFreq::Hm, EQ::Band::HM },
        { "hf", EqFreq::Hf, EQ::Band::HF },
    };
    static constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

    const auto tracks = root.find ("tracks");
    if (tracks == root.end() || ! tracks->is_array()) return true;
    for (auto& track : *tracks)
    {
        if (! track.is_object()) continue;
        const auto eq = track.find ("eq");
        if (eq == track.end() || ! eq->is_object()) continue;
        const bool trackBlack = json::getString (*eq, "type") == "black";
        for (const auto& b : kBands)
        {
            const auto band = eq->find (b.key);
            if (band == eq->end() || ! band->is_object()) continue;
            const float dial = json::getFiniteFloat (*band, kFreqDialKey, kNaN);
            const auto type = json::getString (*band, kFreqDialTypeKey, trackBlack ? "black" : "brown");
            band->erase (kFreqDialKey);
            band->erase (kFreqDialTypeKey);
            const float hz = json::getFiniteFloat (*band, "freq", kNaN);
            if (std::isnan (hz)) continue;
            const bool dialBlack = type == "black";
            const bool kept = dialBlack == trackBlack && (dialBlack || type == "brown")
                           && keptV7DialMatches (b.freq, dial, dialBlack, hz);
            const float* anchors = EQ::frequencyControlAnchors (b.band);
            (*band)["freq"] = std::clamp (kept ? dial : channelEqMarkingForHz (b.freq, hz, trackBlack),
                                          anchors[0], anchors[EQ::kControlAnchorCount - 1]);
        }
    }
    return true;
#else
    (void) root;
    std::fprintf (stderr,
                  "[Dusk Studio/SessionSerializer] this build has no 4K EQ core to convert "
                  "a v11 session's EQ band frequencies - refusing to load it\n");
    return false;
#endif
}

// Up to format 8 an audio region carried the recordings it had displaced as
// previous_takes. Each distinct recording pass on a track - one file and loop
// pass - becomes one of the track's takes, spanning all of the file that any
// region or previous take used and sitting where the earliest of them put it
// that leaves the take inside the timeline, or at sample 0 when none does. The
// take is never cut short to fit, since a previous take may be the only thing
// still reaching that audio. A recorded region names its take by take_id; what
// it plays is left exactly as it was.
//
// A region starts or names a pass only when it has a capture time or a history,
// or when its file and loop pass are those of a pass the track already has.
// Format 8 stamped a capture time on loop passes only, so the two outer pieces
// of a plain recording with a punch inside it have neither, and only the
// history of the punch says their file was recorded here. A region of a file no
// history mentions, an import or a recording nothing replaced, gets no take.
//
// The takes are numbered oldest first. A history lists the newest displaced
// take first under the region playing the newest of all, so walking each one
// backwards meets its passes oldest first. Passes with a capture time are then
// ordered by it, and by loop pass within one loop recording, among the places
// they hold; a pass without one keeps its place.
void migrateAudioTakeHistoryToTrackTakes (nlohmann::json& root)
{
    const auto tracks = root.find ("tracks");
    if (tracks == root.end() || ! tracks->is_array()) return;

    constexpr auto kMaxSample = std::numeric_limits<std::int64_t>::max();
    TakeId lastId = 0;
    for (auto& track : *tracks)
    {
        if (! track.is_object()) continue;
        const auto regions = track.find ("regions");
        if (regions == track.end() || ! regions->is_array()) continue;

        struct Pass
        {
            std::string file;
            int loopPass = 0;
            std::int64_t capturedAtMs = 0;
            std::int64_t fileStart = 0, fileEnd = 0;
            // Timeline position of the file's first sample, per piece.
            std::vector<std::int64_t> origins;
            int numChannels = 1;
            nlohmann::json provenance;
        };
        std::vector<Pass> passes;
        std::vector<std::pair<nlohmann::json*, std::size_t>> regionPasses;
        std::vector<nlohmann::json*> unclaimed;

        const auto findPass = [&passes] (const std::string& file, int loopPass) -> std::optional<std::size_t>
        {
            for (std::size_t i = 0; i < passes.size(); ++i)
                if (passes[i].file == file && passes[i].loopPass == loopPass) return i;
            return std::nullopt;
        };

        const auto contribute = [&] (const nlohmann::json& source, std::int64_t timelineStart,
                                     int numChannels) -> std::optional<std::size_t>
        {
            auto file = json::getString (source, "file");
            if (file.empty()) return std::nullopt;
            const auto provenance = parseTakeProvenance (source);
            const auto offset = std::max ((std::int64_t) 0, json::getInt64 (source, "source_offset", 0));
            const auto length = std::max ((std::int64_t) 0, json::getInt64 (source, "length", 0));
            const auto end = offset > kMaxSample - length ? kMaxSample : offset + length;
            const auto origin = timelineStart - offset;

            if (const auto found = findPass (file, provenance.loopPassOrdinal))
            {
                auto& pass = passes[*found];
                pass.fileStart = std::min (pass.fileStart, offset);
                pass.fileEnd   = std::max (pass.fileEnd, end);
                pass.origins.push_back (origin);
                return found;
            }

            Pass pass;
            pass.file = std::move (file);
            pass.loopPass = provenance.loopPassOrdinal;
            pass.capturedAtMs = provenance.capturedAtMs;
            pass.fileStart = offset;
            pass.fileEnd = end;
            pass.origins.push_back (origin);
            pass.numChannels = numChannels;
            if (const auto it = source.find ("take_provenance"); it != source.end() && it->is_object())
                pass.provenance = *it;
            passes.push_back (std::move (pass));
            return passes.size() - 1;
        };

        for (auto& region : *regions)
        {
            if (! region.is_object()) continue;
            const auto& prior = json::array (region, "previous_takes");
            if (parseTakeProvenance (region).capturedAtMs != 0 || ! prior.empty())
            {
                const auto timelineStart = std::max ((std::int64_t) 0, json::getInt64 (region, "timeline_start", 0));
                const int numChannels = jlimit (1, 2, json::getInt (region, "num_channels", 1));
                for (auto take = prior.rbegin(); take != prior.rend(); ++take)
                    if (take->is_object())
                        contribute (*take, timelineStart, numChannels);
                if (const auto own = contribute (region, timelineStart, numChannels))
                    regionPasses.emplace_back (&region, *own);
            }
            else
            {
                unclaimed.push_back (&region);
            }
            region.erase ("previous_takes");
        }

        if (passes.empty()) continue;

        for (auto* region : unclaimed)
        {
            if (! findPass (json::getString (*region, "file"), parseTakeProvenance (*region).loopPassOrdinal))
                continue;
            const auto timelineStart = std::max ((std::int64_t) 0, json::getInt64 (*region, "timeline_start", 0));
            // The pass was started from another region's history, which had only
            // that region's channel count to go by; this one plays the file itself.
            const int numChannels = jlimit (1, 2, json::getInt (*region, "num_channels", 1));
            if (const auto own = contribute (*region, timelineStart, numChannels))
            {
                passes[*own].numChannels = numChannels;
                regionPasses.emplace_back (region, *own);
            }
        }

        std::vector<std::size_t> timedPlaces;
        for (std::size_t i = 0; i < passes.size(); ++i)
            if (passes[i].capturedAtMs != 0) timedPlaces.push_back (i);
        auto timed = timedPlaces;
        std::stable_sort (timed.begin(), timed.end(), [&passes] (std::size_t a, std::size_t b)
        {
            return std::make_pair (passes[a].capturedAtMs, passes[a].loopPass)
                 < std::make_pair (passes[b].capturedAtMs, passes[b].loopPass);
        });
        std::vector<std::size_t> order (passes.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        for (std::size_t k = 0; k < timedPlaces.size(); ++k)
            order[timedPlaces[k]] = timed[k];

        std::vector<TakeId> ids (passes.size());
        auto takes = nlohmann::json::array();
        for (std::size_t n = 0; n < order.size(); ++n)
        {
            const auto& pass = passes[order[n]];
            ids[order[n]] = ++lastId;
            const auto lowest = -pass.fileStart;
            auto origin = kMaxSample;
            for (const auto o : pass.origins)
                if (o >= lowest) origin = std::min (origin, o);
            if (origin == kMaxSample) origin = lowest;
            nlohmann::json take;
            take["id"]             = lastId;
            take["name"]           = "Take " + std::to_string (n + 1);
            take["file"]           = pass.file;
            take["timeline_start"] = origin + pass.fileStart;
            take["length"]         = pass.fileEnd - pass.fileStart;
            take["source_offset"]  = pass.fileStart;
            if (pass.numChannels != 1)
                take["num_channels"] = pass.numChannels;
            if (! pass.provenance.is_null())
                take["take_provenance"] = pass.provenance;
            takes.push_back (std::move (take));
        }
        for (const auto& [region, pass] : regionPasses)
            (*region)["take_id"] = ids[pass];
        track["takes"] = std::move (takes);
    }
}
} // namespace

std::string trackAudioUnitId (const Track& track)
{
    return toStd (track.nativeAuIdentifier);
}

void setTrackAudioUnitId (Track& track, const std::string& identifier)
{
    track.nativeAuIdentifier = identifier;
}

std::string trackSoundfontPath (const Track& track)
{
    return toStd (track.nativeMultisamplePath);
}

void setTrackSoundfontPath (Track& track, const std::string& path)
{
    track.nativeMultisamplePath = path;
}

// Forward-migrate `root` from a known older version to kFormatVersion
// by mutating in place. Add cases as the format evolves:
//   case 1: do_v1_to_v2 (root); ++v; break;
//   case 2: do_v2_to_v3 (root); ++v; break;
// Each case MUST do its own ++v before break - the loop relies on the
// case body advancing the version. Without it the loop would spin
// forever on the same version.
// Returns true on success, false if a step refuses to migrate.
//
// Non-static + lives in namespace duskstudio so the Catch2 suite can
// forward-declare + exercise the migration loop directly (see
// tests/session_schema_migration.cpp). H1 schema-test hook.
bool migrateSession (nlohmann::json& root, int from)
{
    int v = from;
    while (v < kFormatVersion)
    {
        const int before = v;
        switch (v)
        {
            case 1:
                // v1 -> v2: no field changes. v1 sessions are
                // forward-compatible with v2 readers because v2 didn't
                // add or remove any keys - it just claimed the version
                // marker as a forward-compat anchor so the migrator
                // loop has an actual case to exercise. Bumping the
                // version field is the only mutation; the rest of the
                // tree is identical. Future schema changes get their
                // case here.
                if (root.is_object())
                    root["version"] = 2;
                ++v;
                break;

            case 2:
                // v2 -> v3: region "file" / mastering "source_file" may now
                // be SESSION-RELATIVE (portable sessions). v2 files only
                // ever stored absolute paths, which resolvePortablePath
                // still handles, so the version stamp is the only mutation.
                // The bump exists so v2 readers (0.10.x) REFUSE v3 files
                // loudly instead of silently failing to resolve relative
                // paths they predate.
                if (root.is_object())
                    root["version"] = 3;
                ++v;
                break;

            case 3:
                // v3 -> v4: plugin references may now be stored as structured
                // plugin_descriptor objects. Existing v3 files keep their
                // plugin_desc_xml values and are converted by the host restore
                // boundary; stamping v4 makes pre-H4 readers refuse new
                // structured saves instead of silently dropping plugin slots.
                if (root.is_object())
                    root["version"] = 4;
                ++v;
                break;

            case 4:
                // v4 -> v5: audio and MIDI takes may now carry optional
                // capture provenance. Absent data is the all-default value,
                // so legacy payloads only need the version stamp advanced.
                if (root.is_object())
                    root["version"] = 5;
                ++v;
                break;

            case 5:
                // v5 -> v6: tracks may now carry a whole AUX-send bypass.
                // An absent field means engaged, so legacy payloads only need
                // the version stamp advanced. The bump prevents v5 builds
                // from silently dropping aux_sends_bypassed on re-save.
                if (root.is_object())
                    root["version"] = 6;
                ++v;
                break;

            case 6:
                // v6 -> v7: track inserts and AUX slots may now hold a
                // built-in unit (builtin_id + builtin_state). Absent means no
                // built-in, so legacy payloads only need the version stamp
                // advanced. The bump exists because v6 builds (up to the
                // released v0.13.2) have no built-in model at all: they accept
                // such a file, ignore both keys, and rebuild session.json from
                // their own model on the next save, erasing every built-in
                // identity and patch.
                if (root.is_object())
                    root["version"] = 7;
                ++v;
                break;

            case 7:
                // v7 -> v8: a channel EQ band's or filter's freq is now the Hz
                // it plays, where v7 stored the core's dial position (a Brown
                // HF dial at 8000 is a shelf with its corner at 2.7 kHz, a
                // Brown HPF at 80 is 3 dB down at 26 Hz). Each stored dial
                // becomes the Hz it played, for the knob, and is kept beside it
                // as freq_dial, which the strip plays until the frequency
                // moves, so the session keeps its sound exactly. The bump
                // exists because a v7 build would read the Hz as dial
                // positions and move every band and filter a v8 session sets.
                if (! migrateStripEqDialsToHz (root))
                    return false;
                if (root.is_object())
                    root["version"] = 8;
                ++v;
                break;

            case 8:
                // v8 -> v9: a moved track may carry lv2_state_tag, naming the
                // LV2 file-state directory it kept from its old slot. Absent
                // means the slot's own directory, so legacy payloads only need
                // the version stamp advanced. The bump exists because a v8
                // build would read a moved track's LV2 state from the slot's
                // directory, which holds a neighbour's files, and overwrite
                // them on the next save.
                if (root.is_object())
                    root["version"] = 9;
                ++v;
                break;

            case 9:
                // v9 -> v10: audio take history moves off the regions onto the
                // track. A region's previous_takes become track takes, and a
                // recorded region names its take by take_id; MIDI regions keep
                // their previous_takes. The bump exists because a v9 build
                // would drop every track take on re-save.
                if (root.is_object())
                {
                    migrateAudioTakeHistoryToTrackTakes (root);
                    root["version"] = 10;
                }
                ++v;
                break;

            case 10:
                // Tagged channel controls and managed SFZ identities cannot be
                // preserved by older readers when they save the session again.
                if (root.is_object()) root["version"] = 11;
                ++v;
                break;

            case 11:
                // v11 -> v12: every compressor holds Multi-Comp 2's parameters
                // under its symbols, in its host domain, in one comp object per
                // stage; the old cores' values are converted to the settings
                // that play closest to them. A channel EQ band's freq is now
                // its frequency marking, played through the core's dial law as
                // 4K EQ 2 plays it, where v11 stored the Hz it played. The bump
                // exists because a v11 build would read none of the compressor
                // settings and save its defaults over them, and would play
                // every band's marking as Hz.
                if (root.is_object())
                {
                    if (! migrateStripEqBandsToMarkings (root))
                        return false;
                    migrateCompressorsToFormat12 (root);
                    root["version"] = 12;
                }
                ++v;
                break;

            case 12:
                if (root.is_object()) root["version"] = 13;
                ++v;
                break;

            case 13:
                // The six matched filters keep their settings. The two
                // Digital-only bands from format 13 have no strip counterpart.
                if (root.is_object()) root["version"] = 14;
                ++v;
                break;

            case 14:
                // Migrated VST3 bindings can address stable parameter IDs.
                if (root.is_object()) root["version"] = 15;
                ++v;
                break;

            case 15:
                // Older readers clamp Digital to VCA. Keep any Digital keys already
                // present and let loadCompParams supply defaults for missing ones.
                if (root.is_object()) root["version"] = 16;
                ++v;
                break;

            case 16:
                // Earlier readers would apply a banked CC to every bank.
                // Old bindings have no controller filters or response curves.
                if (root.is_object()) root["version"] = 17;
                ++v;
                break;

            case 17:
                // Earlier readers drop the mark on a take recorded with PRINT.
                // Older files carry none, so their takes load unmarked.
                if (root.is_object()) root["version"] = 18;
                ++v;
                break;

            case 18:
                // Earlier readers infer the active insert and apply one
                // plug-in parameter number to every MIDI bank.
                if (root.is_object()) root["version"] = 19;
                ++v;
                break;

            default:
                std::fprintf (stderr,
                              "[Dusk Studio/SessionSerializer] no migrator from v%d to v%d\n",
                              v, v + 1);
                return false;
        }
        // Belt-and-suspenders against a future migrator that forgets
        // its ++v - would otherwise spin the loop forever.
        if (v == before)
        {
            std::fprintf (stderr,
                          "[Dusk Studio/SessionSerializer] migrator at v%d failed to advance "
                          "version - aborting to avoid infinite loop\n", v);
            return false;
        }
    }
    juce::ignoreUnused (root);
    return true;
}

namespace
{

// Force the kernel page cache for `path` out to physical storage. Without
// this, a system crash between the temp-file write and the rename below
// can leave a renamed-but-empty file: the rename metadata reaches disk
// before the data does.
//
//   Linux/macOS : open + fsync + close.
//   Windows     : FlushFileBuffers requires GENERIC_WRITE per MSDN
//                 ("the file handle must have the GENERIC_WRITE access
//                 right"). For the regular-file case we open WRITE;
//                 for directories (parent-dir fsync below) we open with
//                 GENERIC_READ + FILE_FLAG_BACKUP_SEMANTICS because
//                 GENERIC_WRITE on a directory handle fails ACCESS
//                 DENIED on NTFS. Directory flush is a best-effort no-op
//                 on NTFS - rename+file-flush carries the data-
//                 durability invariant.
void fsyncFile (const juce::File& path)
{
   #if JUCE_LINUX || JUCE_MAC
    const int fd = ::open (path.getFullPathName().toRawUTF8(), O_RDONLY);
    if (fd < 0) return;
    (void) ::fsync (fd);
    ::close (fd);
   #elif JUCE_WINDOWS
    const auto wide = path.getFullPathName().toWideCharPointer();
    const bool isDir = path.isDirectory();
    const DWORD access = isDir ? GENERIC_READ : GENERIC_WRITE;
    const DWORD flags  = isDir ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL;
    HANDLE h = ::CreateFileW (wide,
                                access,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr,
                                OPEN_EXISTING,
                                flags,
                                nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    (void) ::FlushFileBuffers (h);
    ::CloseHandle (h);
   #else
    (void) path;
   #endif
}

std::string argbToHex (std::uint32_t argb)
{
    char text[9] {};
    std::snprintf (text, sizeof (text), "%08x", static_cast<unsigned> (argb));
    return text;
}

// Every hex digit counts and anything else is skipped, so "#ff8040" and a stray
// space still read, and of more than eight digits the last eight win: the
// reading every session written so far was loaded with.
std::uint32_t hexToArgb (const std::string& s, std::uint32_t fallback)
{
    if (s.empty()) return fallback;
    std::uint64_t v = 0;
    for (const char c : s)
    {
        const int digit = c >= '0' && c <= '9' ? c - '0'
                        : c >= 'a' && c <= 'f' ? c - 'a' + 10
                        : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (digit >= 0) v = (v << 4) | static_cast<std::uint64_t> (digit);
    }
    return static_cast<std::uint32_t> (v);
}

// JSON key for each automation parameter. Stable across spec evolution -
// renames break sessions on round-trip. Add new params at the end of the
// enum AND here in the same order; never reuse a retired key.
static const char* automationParamKey (AutomationParam p) noexcept
{
    switch (p)
    {
        case AutomationParam::FaderDb:   return "fader_db";
        case AutomationParam::Pan:       return "pan";
        case AutomationParam::Mute:      return "mute";
        case AutomationParam::Solo:      return "solo";
        case AutomationParam::AuxSend1:  return "aux_send_1";
        case AutomationParam::AuxSend2:  return "aux_send_2";
        case AutomationParam::AuxSend3:  return "aux_send_3";
        case AutomationParam::AuxSend4:  return "aux_send_4";
        case AutomationParam::kCount:    break;
    }
    return "";
}

// Audio file paths are stored relative to the session directory whenever
// the file lives inside it (the normal case - RecordManager writes into
// <sessionDir>/audio). Absolute paths are kept for files referenced from
// outside the session folder. This keeps sessions portable across a
// rename, a copy to another machine, or the macOS<->Linux flow where the
// home prefix differs.
juce::String portablePath (const juce::File& f, const juce::File& sessionDir)
{
    if (f == juce::File()) return {};
    if (sessionDir != juce::File() && f.isAChildOf (sessionDir))
        // Canonical separator is '/' regardless of OS - Windows'
        // getRelativePathFrom returns backslashes, which a POSIX load
        // would treat as literal filename characters.
        return f.getRelativePathFrom (sessionDir).replaceCharacter ('\\', '/');
    return f.getFullPathName();
}

// Inverse of portablePath, with a recovery step: when the stored path
// (typically a stale absolute path from a moved/renamed session) doesn't
// exist, look for the same file name under <sessionDir>/audio before
// giving up. Unresolved paths are appended to `missing` so the UI can
// tell the user which files the session expected.
juce::File resolvePortablePath (const juce::String& stored,
                                const juce::File& sessionDir,
                                std::vector<juce::String>& missing)
{
    if (stored.isEmpty()) return {};

    // Recognise absolute paths cross-platform, not just for the running OS:
    // a leading '/' (POSIX absolute or UNC //server/...) and a Windows
    // drive-letter (C:/...) are all absolute even when juce::File::isAbsolutePath
    // reports false for the foreign form (e.g. "/home/..." on Windows, "C:/..."
    // on POSIX). This keeps re-root-by-name working for sessions moved between
    // operating systems instead of mis-joining the path under sessionDir.
    const auto normalised = stored.replaceCharacter ('\\', '/');
    const bool driveLetter = normalised.length() >= 3
                          && juce::CharacterFunctions::isLetter (normalised[0])
                          && normalised[1] == ':' && normalised[2] == '/';
    const bool isAbsolute = juce::File::isAbsolutePath (stored)
                         || driveLetter
                         || normalised.startsWith ("/");

    juce::File f;
    if (isAbsolute)
        f = juce::File (stored);
    else if (sessionDir != juce::File())
        // Normalise to '/' before resolving: a session saved by an older
        // Windows build stored backslash-relative paths, and getChildFile
        // on POSIX would treat those as part of the file name. Windows
        // accepts '/' natively, so this is a no-op there.
        f = sessionDir.getChildFile (stored.replaceCharacter ('\\', '/'));
    else
        return {};

    if (f.existsAsFile()) return f;

    // Re-root by file name, but only for paths that actually lived in a
    // session's audio folder: a relative "audio/..." (the canonical region
    // path) or an absolute path whose IMMEDIATE parent is audio/ (a moved/
    // renamed session). A relative path NOT under audio/ (e.g. a mastering
    // mixdown at the session root), and any absolute path where audio/ is not
    // the direct parent (external media that merely contains an audio/ segment),
    // must not silently remap to an unrelated same-named take - report missing.
    const auto fileName = normalised.fromLastOccurrenceOf ("/", false, false);
    const bool sessionLocal = normalised.startsWith ("audio/")
                           || (isAbsolute
                               && normalised.endsWith ("/audio/" + fileName));
    if (sessionLocal && sessionDir != juce::File() && fileName.isNotEmpty())
    {
        const auto byName = sessionDir.getChildFile ("audio").getChildFile (fileName);
        if (byName.existsAsFile()) return byName;
    }

    if (std::find (missing.begin(), missing.end(), stored) == missing.end())
        missing.push_back (stored);
    return f;
}

// One set of a channel's settings, under the name takes know it by.
void putStripSettings (JObj& obj, const ChannelStripParams& strip, StripSettingsId id)
{
    if (id != 0)
        obj["strip_settings_id"] = id;
    obj["phase_invert"] = strip.phaseInvert.load();
    if (strip.insertBypassed.load())
        obj["insert_bypassed"] = true;

    JObj gate;
    gate["enabled"]      = strip.gateEnabled.load (std::memory_order_acquire);
    gate["threshold_db"] = strip.gateThresholdDb.load (std::memory_order_relaxed);
    gate["attack_ms"]    = strip.gateAttackMs.load (std::memory_order_relaxed);
    gate["release_ms"]   = strip.gateReleaseMs.load (std::memory_order_relaxed);
    obj["gate"] = std::move (gate);

    const bool eqDigital = strip.eqDigitalMode.load (std::memory_order_acquire);
    const bool eqBlack = strip.eqBlackMode.load (std::memory_order_relaxed);
    // A filter's format-7 dial goes out while its frequency has not moved,
    // with the voicing it plays in: one a voicing switch suspended plays again
    // when the reopened session switches back (LegacyEqDial).
    auto writeFilterFreq = [] (JObj& o, const LegacyEqDial& dial, const std::atomic<float>& freq)
    {
        float hz = 0.0f;
        bool dialBlack = false;
        const float kept = dial.kept (freq, hz, dialBlack);
        o["freq"] = hz;
        if (kept > 0.0f)
        {
            o[kFreqDialKey] = kept;
            o[kFreqDialTypeKey] = dialBlack ? "black" : "brown";
        }
    };

    JObj hpf;
    hpf["enabled"] = strip.hpfEnabled.load();
    writeFilterFreq (hpf, strip.hpfDial, strip.hpfFreq);
    obj["hpf"] = std::move (hpf);

    JObj lpf;
    lpf["enabled"] = strip.lpfEnabled.load();
    writeFilterFreq (lpf, strip.lpfDial, strip.lpfFreq);
    obj["lpf"] = std::move (lpf);

    JObj eq;
    eq["enabled"] = strip.eqEnabled.load();
    eq["type"]    = eqBlack ? "black" : "brown";
    if (eqDigital) eq["digital"] = true;
    auto bandObj = [] (float gain, float freq, float q = -1.0f)
    {
        JObj b;
        b["gain"] = gain;
        b["freq"] = freq;
        if (q >= 0.0f) b["q"] = q;
        return b;
    };
    eq["lf"] = bandObj (strip.lfGainDb.load(), strip.lfFreq.load());
    if (strip.eqLfBell.load()) eq["lf"]["bell"] = true;
    eq["lm"] = bandObj (strip.lmGainDb.load(), strip.lmFreq.load(), strip.lmQ.load());
    eq["hm"] = bandObj (strip.hmGainDb.load(), strip.hmFreq.load(), strip.hmQ.load());
    eq["hf"] = bandObj (strip.hfGainDb.load(), strip.hfFreq.load());
    if (strip.eqHfBell.load()) eq["hf"]["bell"] = true;
    auto controls = JObj::object();
    const auto digitalValues = strip.digitalEq.snapshot();
    for (std::size_t i = 0; i < digitalValues.size(); ++i)
        if (std::isfinite (digitalValues[i]))
            controls[std::to_string (i)] = digitalValues[i];
    if (! controls.empty())
        eq["digital_controls"] = std::move (controls);
    const auto& presets = strip.digitalEq.presets;
    if (std::any_of (presets.begin(), presets.end(), [] (int i) { return i >= 0; }))
        eq["digital_presets"] = presets;
    obj["eq"] = std::move (eq);

    JObj comp;
    comp["enabled"]     = strip.compEnabled.load();
    comp["mode_picked"] = strip.compModePicked.load();
    comp["mode"]        = strip.compMode.load();
    comp["key_source"]  = strip.compKeySource.load();
    comp["key_listen"]  = strip.compKeyListen.load();
    putCompParams (comp, strip.comp, CompStage::Strip);
    obj["comp"] = std::move (comp);
}

JObj trackToObject (const Track& t, const juce::File& sessionDir)
{
    JObj obj;
    obj["name"]   = t.name;
    obj["colour"] = argbToHex (t.colour);

    if (t.pluginDescriptor.has_value())
        obj["plugin_descriptor"] = descriptorToObject (*t.pluginDescriptor);
    else if (t.pluginLegacyDescriptionXml.isNotEmpty())
        obj["plugin_desc_xml"] = toStd (t.pluginLegacyDescriptionXml);
    if (t.pluginStateBase64.isNotEmpty())
        obj["plugin_state"] = toStd (t.pluginStateBase64);
    if (! t.nativeClapPath.empty())
    {
        obj["native_clap_path"]   = t.nativeClapPath;
        obj["native_clap_plugin"] = t.nativeClapPluginId;
        obj["native_clap_state"]  = t.nativeClapStateBase64;
    }
    if (! t.nativeLv2Path.empty())
        writeLv2ModelFields (obj, lv2ModelFields (t));
    // Written whether or not an LV2 plug-in is loaded now: dropping it would
    // hand the slot's own directory to this track, which a moved neighbour's
    // kept tag may already name.
    if (! t.lv2StateTag.empty())
        obj["lv2_state_tag"] = t.lv2StateTag;
    if (! t.nativeVst3Path.empty())
    {
        obj["native_vst3_path"]   = t.nativeVst3Path;
        obj["native_vst3_plugin"] = t.nativeVst3PluginId;
        obj["native_vst3_state"]  = t.nativeVst3StateBase64;
    }
    if (const auto identifier = trackAudioUnitId (t); ! identifier.empty())
    {
        obj["native_au_identifier"] = identifier;
        obj["native_au_state"]      = t.nativeAuStateBase64;
    }
    if (const auto soundfont = trackSoundfontPath (t); ! soundfont.empty() || t.nativeMultisampleLocator)
    {
        obj["native_multisample_path"]  = soundfont;
        obj["native_multisample_state"] = t.nativeMultisampleStateBase64;
        if (t.nativeMultisampleLocator)
            obj["native_multisample_managed"] = sfz::locatorToJson (*t.nativeMultisampleLocator);
    }
    if (! t.builtinUnitId.empty())
    {
        obj["builtin_id"]    = t.builtinUnitId;
        obj["builtin_state"] = t.builtinStateBase64;
    }

    obj["fader_db"]     = t.strip.faderDb.load();
    obj["pan"]          = t.strip.pan.load();
    obj["mute"]         = t.strip.mute.load();
    obj["solo"]         = t.strip.solo.load();
    obj["fader_group"]    = t.strip.faderGroupId.load();
    obj["input_monitor"]  = t.inputMonitor.load();
    obj["print_effects"]  = t.printEffects.load();
    obj["input_source"]   = t.inputSource.load();
    obj["input_source_r"] = t.inputSourceR.load();
    // midi_input_idx is the legacy raw-int form (kept for back-compat
    // reading); midi_input_id is the stable identifier we resolve back to
    // an index on load. Older sessions without the id field fall through
    // to the int.
    obj["midi_input_idx"]  = t.midiInputIndex.load();
    obj["midi_input_id"]   = t.midiInputIdentifier;
    // External-MIDI-output side. Same shape as the input fields above.
    obj["midi_output_idx"] = t.midiOutputIndex.load();
    obj["midi_output_id"]  = t.midiOutputIdentifier;
    obj["midi_channel"]    = t.midiChannel.load();
    obj["track_mode"]      = t.mode.load();
    // Never write frozen=true without a restorable capture - a frozen flag with no
    // path would load as a locked track with no audio. Gate the flag on both, same
    // as the freeze fields below.
    const bool emitFrozen = t.frozen.load() && ! t.frozenAudioPath.isEmpty();
    obj["frozen"] = emitFrozen;
    // Only emit freeze fields when the track is actually frozen AND has a path -
    // a stale path left on a since-unfrozen (or reused) Session must not write
    // phantom freeze state that load() would then resurrect.
    if (emitFrozen)
    {
        obj["frozen_audio_path"] = toStd (portablePath (juce::File (t.frozenAudioPath), sessionDir));
        // Length + channels so load rebuilds frozenRegion without opening the
        // WAV (PlaybackEngine needs frozenRegion populated to play it back).
        obj["frozen_len"]      = (std::int64_t) t.frozenRegion.lengthInSamples;
        obj["frozen_channels"] = t.frozenRegion.numChannels;
        // Pre-freeze bypass so unfreeze-after-reload restores the user's setting.
        obj["frozen_plugin_bypass"] = t.frozenPluginBypass.load();
    }

    JObj buses = JObj::array();
    for (int i = 0; i < ChannelStripParams::kNumBuses; ++i)
        buses.push_back (t.strip.busAssign[(size_t) i].load());
    obj["bus_assign"] = std::move (buses);

    // Aux sends (continuous send level + pre/post-fader tap) - distinct
    // from busAssign which is the post-fader on/off routing toggle.
    obj["aux_sends_bypassed"] = t.strip.auxSendsBypassed.load();
    JObj auxLevels = JObj::array(), auxPrePost = JObj::array();
    for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
    {
        auxLevels .push_back ((double) t.strip.auxSendDb[(size_t) i].load());
        auxPrePost.push_back (         t.strip.auxSendPreFader[(size_t) i].load());
    }
    obj["aux_send_db"]        = std::move (auxLevels);
    obj["aux_send_pre_fader"] = std::move (auxPrePost);

    // The track's own keys hold the settings it is mixed with, and the ones it
    // records with, if it has both, go beside them, whichever are on the strip:
    // arming a track is not an edit of the session.
    std::optional<ChannelStripParams> aside;
    if (t.settingsAside)
        t.settingsAside->putOn (aside.emplace());
    const bool mixingAside = aside && t.recordingSettingsOnStrip;
    putStripSettings (obj, mixingAside ? *aside : t.strip,
                      mixingAside ? t.settingsAside->id : t.stripSettingsId);
    if (aside)
    {
        JObj recording;
        putStripSettings (recording, mixingAside ? t.strip : *aside,
                          mixingAside ? t.stripSettingsId : t.settingsAside->id);
        obj["recording_settings"] = std::move (recording);
    }

    // External hardware-insert state. The routing snapshot is read via
    // AtomicSnapshot::current() (message-thread side), the scalar knobs
    // via plain atomic loads. Persisting the fields here lets a saved
    // configuration survive a session reload regardless of whether the
    // strip's insertMode (Phase 3) is currently set to Hardware - if
    // the user flips back to Hardware later, the settings are restored.
    {
        JObj hwi;
        hwi["enabled"] = t.hardwareInsert.enabled.load();
        writeInsertSelection (hwi, t.hardwareInsert.savedSelection);
        const auto& routing = t.hardwareInsert.routing.current();
        hwi["output_ch_l"]     = routing.outputChL;
        hwi["output_ch_r"]     = routing.outputChR;
        hwi["input_ch_l"]      = routing.inputChL;
        hwi["input_ch_r"]      = routing.inputChR;
        hwi["latency_samples"] = routing.latencySamples;
        hwi["format"]          = routing.format;
        hwi["output_gain_db"]  = t.hardwareInsert.outputGainDb.load();
        hwi["input_gain_db"]   = t.hardwareInsert.inputGainDb .load();
        hwi["dry_wet"]         = t.hardwareInsert.dryWet      .load();
        obj["hardware_insert"] = std::move (hwi);
    }

    JObj regions = JObj::array();
    for (auto& r : t.regions)
    {
        JObj rObj;
        rObj["file"]           = toStd (portablePath (r.file, sessionDir));
        rObj["timeline_start"] = (std::int64_t) r.timelineStart;
        rObj["length"]         = (std::int64_t) r.lengthInSamples;
        rObj["source_offset"]  = (std::int64_t) r.sourceOffset;
        if (r.numChannels != 1)
            rObj["num_channels"] = r.numChannels;
        // Fade samples emitted only when non-zero so existing sessions
        // don't gain noise. PlaybackEngine treats absent fields as 0.
        if (r.fadeInSamples  > 0) rObj["fade_in"]  = (std::int64_t) r.fadeInSamples;
        if (r.fadeOutSamples > 0) rObj["fade_out"] = (std::int64_t) r.fadeOutSamples;
        // Fade shapes emit only when non-Linear so older sessions stay
        // diff-clean. Stored as the int enum value (0..4) matching FadeShape.
        if (r.fadeInShape  != FadeShape::Linear) rObj["fade_in_shape"]  = (int) r.fadeInShape;
        if (r.fadeOutShape != FadeShape::Linear) rObj["fade_out_shape"] = (int) r.fadeOutShape;
        if (r.fadeInAuto)  rObj["fade_in_auto"]  = true;
        if (r.fadeOutAuto) rObj["fade_out_auto"] = true;
        // Skip gain_db when at unity to keep older sessions diff-clean
        // and avoid bloating the JSON for unedited regions. Float
        // exact-zero comparison is fine because the field is set
        // either by a default-construct (0.0f) or by an explicit user
        // drag - no float-arithmetic accumulation path exists.
        if (r.gainDb != 0.0f) rObj["gain_db"] = (double) r.gainDb;
        // Custom colour - only when the user explicitly set one
        // (default-constructed is transparent = "use track colour").
        // Stored as an 8-digit ARGB hex string via Colour::toString().
        if (! r.customColour.isTransparent())
            rObj["custom_colour"] = toStd (r.customColour.toString());
        // Label - skip when empty so unedited regions stay diff-clean.
        if (r.label.isNotEmpty())
            rObj["label"] = toStd (r.label);
        if (r.muted)  rObj["muted"]  = true;
        if (r.locked) rObj["locked"] = true;
        addTakeProvenance (rObj, r.provenance);
        if (r.takeId != 0) rObj["take_id"] = r.takeId;
        if (const auto& from = r.reversedFrom)
        {
            JObj reversed;
            reversed["render"]        = toStd (portablePath (from->render, sessionDir));
            reversed["file"]          = toStd (portablePath (from->file, sessionDir));
            reversed["source_offset"] = (std::int64_t) from->sourceOffset;
            reversed["length"]        = (std::int64_t) from->lengthInSamples;
            if (from->takeId != 0) reversed["take_id"] = from->takeId;
            rObj["reversed_from"] = std::move (reversed);
        }

        regions.push_back (std::move (rObj));
    }
    obj["regions"] = std::move (regions);

    if (! t.takes.empty())
    {
        JObj takes = JObj::array();
        for (const auto& take : t.takes)
        {
            JObj tObj;
            tObj["id"]             = take.id;
            tObj["name"]           = take.name;
            tObj["file"]           = toStd (portablePath (take.file, sessionDir));
            tObj["timeline_start"] = take.timelineStart;
            tObj["length"]         = take.lengthInSamples;
            tObj["source_offset"]  = take.sourceOffset;
            if (take.numChannels != 1)
                tObj["num_channels"] = take.numChannels;
            addTakeProvenance (tObj, take.provenance);
            takes.push_back (std::move (tObj));
        }
        obj["takes"] = std::move (takes);
    }

    // MIDI regions. Same shape as audio regions (timelineStart + length)
    // but holds events in tick time instead of a WAV file path. Notes and
    // CCs are flat arrays so the JSON stays compact even on dense regions.
    // Only serialised when the track actually has MIDI data; absent for
    // audio tracks so existing sessions don't gain noise.
    if (! t.midiRegions.current().empty())
    {
        JObj midiRegions = JObj::array();
        for (const auto& r : t.midiRegions.current())
        {
            JObj rObj;
            rObj["timeline_start"] = (std::int64_t) r.timelineStart;
            rObj["length_samples"] = (std::int64_t) r.lengthInSamples;
            rObj["length_ticks"]   = (std::int64_t) r.lengthInTicks;

            JObj notes = JObj::array();
            for (const auto& n : r.notes)
            {
                JObj nObj;
                nObj["ch"]    = n.channel;
                nObj["note"]  = n.noteNumber;
                nObj["vel"]   = n.velocity;
                nObj["start"] = (std::int64_t) n.startTick;
                nObj["len"]   = (std::int64_t) n.lengthInTicks;
                notes.push_back (std::move (nObj));
            }
            rObj["notes"] = std::move (notes);

            if (! r.ccs.empty())
            {
                JObj ccs = JObj::array();
                for (const auto& c : r.ccs)
                {
                    JObj cObj;
                    cObj["ch"]   = c.channel;
                    cObj["ctrl"] = c.controller;
                    cObj["val"]  = c.value;
                    cObj["at"]   = (std::int64_t) c.atTick;
                    if (c.kind != MidiCc::Kind::ControlChange)
                        cObj["kind"] = static_cast<int> (c.kind);
                    ccs.push_back (std::move (cObj));
                }
                rObj["ccs"] = std::move (ccs);
            }

            // Same custom-colour / label fields as AudioRegion -
            // skipped when unset so older sessions stay diff-clean.
            if (! r.customColour.isTransparent())
                rObj["custom_colour"] = toStd (r.customColour.toString());
            if (r.label.isNotEmpty())
                rObj["label"] = toStd (r.label);
            if (r.muted)  rObj["muted"]  = true;
            if (r.locked) rObj["locked"] = true;
            addTakeProvenance (rObj, r.provenance);

            // BPM-change semantics (docs/DuskStudio.md §5b). Default is locked,
            // so emit only when the user has explicitly unlocked. recorded_at_bpm
            // is always emitted so legacy sessions can be anchored deterministically
            // on first BPM change.
            if (! r.tempoLock) rObj["tempo_lock"] = false;
            rObj["recorded_at_bpm"] = r.recordedAtBPM;

            // MIDI take history: previously-recorded versions of the same
            // range stack here when an overdub fully overlaps an existing
            // region.
            if (! r.previousTakes.empty())
            {
                JObj prior = JObj::array();
                for (const auto& take : r.previousTakes)
                {
                    JObj tObj;
                    tObj["length_ticks"] = (std::int64_t) take.lengthInTicks;
                    addTakeProvenance (tObj, take.provenance);
                    JObj tnotes = JObj::array();
                    for (const auto& n : take.notes)
                    {
                        JObj nObj;
                        nObj["ch"]    = n.channel;
                        nObj["note"]  = n.noteNumber;
                        nObj["vel"]   = n.velocity;
                        nObj["start"] = (std::int64_t) n.startTick;
                        nObj["len"]   = (std::int64_t) n.lengthInTicks;
                        tnotes.push_back (std::move (nObj));
                    }
                    tObj["notes"] = std::move (tnotes);
                    if (! take.ccs.empty())
                    {
                        JObj tccs = JObj::array();
                        for (const auto& c : take.ccs)
                        {
                            JObj cObj;
                            cObj["ch"]   = c.channel;
                            cObj["ctrl"] = c.controller;
                            cObj["val"]  = c.value;
                            cObj["at"]   = (std::int64_t) c.atTick;
                            if (c.kind != MidiCc::Kind::ControlChange)
                                cObj["kind"] = static_cast<int> (c.kind);
                            tccs.push_back (std::move (cObj));
                        }
                        tObj["ccs"] = std::move (tccs);
                    }
                    prior.push_back (std::move (tObj));
                }
                rObj["previous_takes"] = std::move (prior);
            }

            midiRegions.push_back (std::move (rObj));
        }
        obj["midi_regions"] = std::move (midiRegions);
    }

    // Automation: per-strip mode + one array per non-empty lane. Empty
    // lanes are omitted to keep session.json compact for the common case
    // (no automation recorded yet). The "automation" object is omitted
    // entirely when nothing has been recorded.
    obj["automation_mode"] = t.automationMode.load (std::memory_order_relaxed);
    JObj autoObj;
    bool anyLane = false;
    for (int p = 0; p < kNumAutomationParams; ++p)
    {
        const auto& lane = t.automationLanes[(size_t) p];
        if (lane.pointsConst().empty()) continue;
        JObj pts = JObj::array();
        for (const auto& pt : lane.pointsConst())
        {
            JObj pObj;
            pObj["t"]   = (std::int64_t) pt.timeSamples;
            pObj["v"]   = (double) pt.value;
            pObj["bpm"] = (double) pt.recordedAtBPM;
            pts.push_back (std::move (pObj));
        }
        autoObj[automationParamKey ((AutomationParam) p)] = std::move (pts);
        anyLane = true;
    }
    if (anyLane)
        obj["automation"] = std::move (autoObj);

    return obj;
}

JObj busToObject (const Bus& a)
{
    JObj obj;
    obj["name"]     = a.name;
    obj["colour"]   = argbToHex (a.colour);
    obj["fader_db"] = a.strip.faderDb.load();
    obj["pan"]      = a.strip.pan.load();
    obj["mute"]     = a.strip.mute.load();
    obj["solo"]     = a.strip.solo.load();

    obj["eq_enabled"] = a.strip.eqEnabled.load();
    obj["eq_lf_db"]   = a.strip.eqLfGainDb.load();
    obj["eq_mid_db"]  = a.strip.eqMidGainDb.load();
    obj["eq_hf_db"]   = a.strip.eqHfGainDb.load();
    obj["hpf_enabled"] = a.strip.hpfEnabled.load();
    obj["hpf_freq"]    = a.strip.hpfFreq.load();

    JObj comp;
    comp["enabled"] = a.strip.compEnabled.load();
    comp["key_source"] = a.strip.compKeySource.load();
    comp["key_listen"] = a.strip.compKeyListen.load();
    putCompParams (comp, a.strip.comp, CompStage::Bus);
    obj["comp"] = std::move (comp);

    // Automation: same shape as tracks - mode + one array per non-empty lane.
    // Only FaderDb / Pan / Mute are populated for a bus, but we iterate all
    // params for symmetry (empty lanes are skipped).
    obj["automation_mode"] = a.strip.automationMode.load (std::memory_order_relaxed);
    JObj autoObj;
    bool anyLane = false;
    for (int p = 0; p < kNumAutomationParams; ++p)
    {
        const auto& lane = a.strip.automationLanes[(size_t) p];
        if (lane.pointsConst().empty()) continue;
        JObj pts = JObj::array();
        for (const auto& pt : lane.pointsConst())
        {
            JObj pObj;
            pObj["t"]   = (std::int64_t) pt.timeSamples;
            pObj["v"]   = (double) pt.value;
            pObj["bpm"] = (double) pt.recordedAtBPM;
            pts.push_back (std::move (pObj));
        }
        autoObj[automationParamKey ((AutomationParam) p)] = std::move (pts);
        anyLane = true;
    }
    if (anyLane)
        obj["automation"] = std::move (autoObj);

    return obj;
}

// Copying a slot and filling it both recurse once per nesting level, and a
// hand-edited file can nest one as deep as it likes. Nothing this serializer
// writes goes past aux_lane -> plugin_slots -> hardware_insert, so a slot
// nested past this bound holds nothing the restore path reads: treat it as
// unusable rather than running the stack out on it. The depth walk is itself
// iterative for the same reason.
constexpr int kMaxSlotDepth = 32;

bool withinSlotDepth (const nlohmann::json& v)
{
    std::vector<std::pair<const nlohmann::json*, int>> pending { { &v, 0 } };
    while (! pending.empty())
    {
        const auto* node  = pending.back().first;
        const int   depth = pending.back().second;
        pending.pop_back();
        if (! node->is_structured()) continue;
        if (depth >= kMaxSlotDepth) return false;
        for (const auto& child : *node)
            pending.push_back ({ &child, depth + 1 });
    }
    return true;
}

const nlohmann::json& objectAt (const nlohmann::json& arr, int index)
{
    static const nlohmann::json empty = nlohmann::json::object();
    return index >= 0 && index < (int) arr.size() && arr[(size_t) index].is_object()
               ? arr[(size_t) index] : empty;
}

// RFC 7396 reads a null member as "delete this key". Here a null can only mean
// "unspecified", and a key the merged slot lacks leaves its setter skipped,
// dropping the slot back onto whatever the previously loaded session left in
// the live Session - the exact hole the fill exists to close. So a null is
// erased and then refilled from the default like any other absent key. Arrays
// are values rather than maps: the file's array stands as it is, replacing the
// default's wholesale.
//
// A member the default carries as an OBJECT but the file gives as something
// else ("hardware_insert": 42) diverges from RFC 7396 the same way: the section
// resolves to the shared empty object, every setter inside it is skipped, and
// the live state survives just as an absent key would. The default object
// replaces it wholesale rather than a scalar standing where a section belongs.
//
// A member the default carries as a READABLE STRING - a name, a colour, an EQ
// type - reaches a setter that keys on the value rather than on the key being
// present. "name": "" and "name": 42 both read as no string at all there, skip
// the setter and leave the live value standing exactly as an absent key would,
// so they resolve to the default as well.
void fillFromDefaults (nlohmann::json& slot, const nlohmann::json& defaults)
{
    static const nlohmann::json noDefault = nlohmann::json::object();

    // A colour is scraped for hex digits rather than parsed, so a string that
    // is not one still yields a colour: "not-a-hex" scrapes down to 0x000000ae,
    // a fully transparent strip. Only 6 or 8 hex digits read as a colour.
    auto isReadableString = [] (const std::string& key, const nlohmann::json& v)
    {
        if (! v.is_string()) return false;
        const auto& s = v.get_ref<const nlohmann::json::string_t&>();
        if (key != "colour")
            return ! s.empty();
        return (s.size() == 6 || s.size() == 8)
            && std::all_of (s.begin(), s.end(),
                            [] (char c) { return std::isxdigit ((unsigned char) c) != 0; });
    };

    for (auto it = slot.begin(); it != slot.end(); )
    {
        if (it.value().is_null()) { it = slot.erase (it); continue; }

        // Resolved off `defaults` directly: json::child answers the shared
        // empty object for a missing or non-object member, which reads as
        // "there is an object default here" for every key.
        const auto def = defaults.find (it.key());
        const bool defaultIsObject = def != defaults.end() && def->is_object();
        const bool defaultIsString = def != defaults.end() && isReadableString (it.key(), *def);

        if (defaultIsObject && ! it.value().is_object())
            it.value() = *def;
        else if (defaultIsString && ! isReadableString (it.key(), it.value()))
            it.value() = *def;
        else if (it.value().is_object())
            fillFromDefaults (it.value(), defaultIsObject ? *def : noDefault);

        ++it;
    }
    for (auto it = defaults.begin(); it != defaults.end(); ++it)
        if (! slot.contains (it.key()))
            slot[it.key()] = it.value();
}

// Every mixer setter in the restore path is conditional on its key being
// present, so a slot that omits one keeps the previously loaded session's
// value for it. Fill each key the file leaves out from the serialized model
// default, which carries every one, so an absent key resolves to the model
// default instead of to live state. The file's slot is copied once and filled
// in place - it carries the regions, MIDI and takes, and load runs this for
// every slot in the session. A slot that is missing, not an object, empty, or
// nested past the depth bound comes back as the default whole.
nlohmann::json slotWithDefaults (const nlohmann::json& defaults,
                                 const nlohmann::json& arr, int index)
{
    const auto& fromFile = objectAt (arr, index);
    if (fromFile.empty() || ! withinSlotDepth (fromFile))
        return objectAt (defaults, index);

    nlohmann::json merged = fromFile;
    fillFromDefaults (merged, objectAt (defaults, index));
    return merged;
}

// Reads what putStripSettings wrote and returns the set's id. A key the object
// leaves out keeps the strip's value, so give it a merged slot (slotWithDefaults)
// or a new strip.
StripSettingsId restoreStripSettings (ChannelStripParams& strip, const nlohmann::json& v)
{
    strip.phaseInvert.store (json::getBool (v, "phase_invert", false), std::memory_order_relaxed);
    strip.insertBypassed.store (json::getBool (v, "insert_bypassed", false), std::memory_order_relaxed);

    {
        const auto& gate = json::child (v, "gate");
        storeFiniteClampedFloat (strip.gateThresholdDb, gate, "threshold_db",
                                 StripGate::kDefaultThresholdDb, StripGate::kMinThresholdDb, StripGate::kMaxThresholdDb);
        storeFiniteClampedFloat (strip.gateAttackMs, gate, "attack_ms",
                                 StripGate::kDefaultAttackMs, StripGate::kMinAttackMs, StripGate::kMaxAttackMs);
        storeFiniteClampedFloat (strip.gateReleaseMs, gate, "release_ms",
                                 StripGate::kDefaultReleaseMs, StripGate::kMinReleaseMs, StripGate::kMaxReleaseMs);
        strip.gateEnabled.store (json::getBool (gate, "enabled", false), std::memory_order_release);
    }

    {
        const auto& hpf = json::child (v, "hpf");
        if (json::has (hpf, "enabled")) strip.hpfEnabled.store (json::getBool (hpf, "enabled", false));
        if (json::has (hpf, "freq"))
            storeFiniteClampedFloat (strip.hpfFreq, hpf["freq"],
                                     ChannelStripParams::kHpfOffHz,
                                     ChannelStripParams::kHpfMinHz,
                                     ChannelStripParams::kHpfHeldMaxHz);
    }

    {
        const auto& lpf = json::child (v, "lpf");
        if (json::has (lpf, "enabled")) strip.lpfEnabled.store (json::getBool (lpf, "enabled", false));
        if (json::has (lpf, "freq"))
            storeFiniteClampedFloat (strip.lpfFreq, lpf["freq"],
                                     ChannelStripParams::kLpfOffHz,
                                     ChannelStripParams::kLpfMinHz,
                                     ChannelStripParams::kLpfMaxHz);
    }

    const auto& eq = json::child (v, "eq");
    {
        if (auto type = json::getString (eq, "type"); ! type.empty())
            strip.eqBlackMode.store (type == "black", std::memory_order_relaxed);

        auto restoreBand = [&eq] (const char* key, std::atomic<float>* gain,
                                   std::atomic<float>* freq, std::atomic<float>* q,
                                   float freqDefault, float freqMin, float freqMax)
        {
            const auto& b = json::child (eq, key);
            if (gain && json::has (b, "gain"))
                storeFiniteClampedFloat (*gain, b["gain"], 0.0f,
                                         ChannelStripParams::kBandGainMin,
                                         ChannelStripParams::kBandGainMax);
            if (freq && json::has (b, "freq"))
                storeFiniteClampedFloat (*freq, b["freq"], freqDefault, freqMin, freqMax);
            if (q && json::has (b, "q"))
                storeFiniteClampedFloat (*q, b["q"], 0.7f,
                                         ChannelStripParams::kBandQMin,
                                         ChannelStripParams::kBandQMax);
        };
        restoreBand ("lf", &strip.lfGainDb, &strip.lfFreq, nullptr, ChannelStripParams::kLfFreqDefault,
                     ChannelStripParams::kLfFreqMin, ChannelStripParams::kLfFreqMax);
        restoreBand ("lm", &strip.lmGainDb, &strip.lmFreq, &strip.lmQ, ChannelStripParams::kLmFreqDefault,
                     ChannelStripParams::kLmFreqMin, ChannelStripParams::kLmFreqMax);
        restoreBand ("hm", &strip.hmGainDb, &strip.hmFreq, &strip.hmQ, ChannelStripParams::kHmFreqDefault,
                     ChannelStripParams::kHmFreqMin, ChannelStripParams::kHmFreqMax);
        restoreBand ("hf", &strip.hfGainDb, &strip.hfFreq, nullptr, ChannelStripParams::kHfFreqDefault,
                     ChannelStripParams::kHfFreqMin, ChannelStripParams::kHfFreqMax);
        strip.eqLfBell.store (json::getBool (json::child (eq, "lf"), "bell", false), std::memory_order_relaxed);
        strip.eqHfBell.store (json::getBool (json::child (eq, "hf"), "bell", false), std::memory_order_relaxed);
    }

    {
        auto& digital = strip.digitalEq;
        digital.reset();
        const auto& controls = json::child (eq, "digital_controls");
        for (auto it = controls.begin(); it != controls.end(); ++it)
        {
            const auto& key = it.key();
            const auto* end = key.data() + key.size();
            std::size_t slot = 0;
            const auto parsed = std::from_chars (key.data(), end, slot);
            if (parsed.ec != std::errc {} || parsed.ptr != end || slot >= digital.values.size())
                continue;
            const float value = json::finiteFloat (it.value(), ChannelDigitalEqState::kDefault);
            if (std::isfinite (value))
                digital.values[slot].store (value, std::memory_order_relaxed);
        }
        const auto& presets = json::array (eq, "digital_presets");
        for (std::size_t i = 0; i < std::min (presets.size(), digital.presets.size()); ++i)
            digital.presets[i] = static_cast<int> (std::clamp (json::finiteFloat (presets[i], -1.0f), -1.0f, 16383.0f));
    }

    {
        // After the frequencies and the voicing, which a dial pairs with. A
        // dial plays in the voicing its "freq_dial_type" names, the track's
        // own when it names none. Only a dial the migrator kept for the
        // frequency just loaded plays; any other, and an absent one, leaves
        // the filter on its Hz, as does every filter the previous session held
        // a dial for.
        using EqFreq = ChannelStripParams::EqFreq;
        struct Filter { EqFreq freq; LegacyEqDial& dial; const nlohmann::json& saved; };
        const Filter filters[] {
            { EqFreq::Hpf, strip.hpfDial, json::child (v, "hpf") },
            { EqFreq::Lpf, strip.lpfDial, json::child (v, "lpf") },
        };
        const std::string trackType = strip.eqBlackMode.load() ? "black" : "brown";
        for (const auto& f : filters)
        {
            const float dial = json::getFiniteFloat (f.saved, kFreqDialKey,
                                                     std::numeric_limits<float>::quiet_NaN());
            const auto type = json::getString (f.saved, kFreqDialTypeKey, trackType);
            const bool black = type == "black";
            const float hz = strip.eqFreq (f.freq).load();
            if ((black || type == "brown") && keptV7DialMatches (f.freq, dial, black, hz))
                f.dial.set (dial, hz, black);
            else
                f.dial.clear();
        }
    }

    strip.eqDigitalMode.store (json::getBool (eq, "digital", false), std::memory_order_release);
    if (json::has (eq, "enabled"))
        strip.eqEnabled.store (json::getBool (eq, "enabled", false), std::memory_order_release);

    {
        const auto& comp = json::child (v, "comp");
        auto loadB = [&] (const char* key, std::atomic<bool>& dst)
        {
            if (json::has (comp, key)) dst.store (json::getBool (comp, key, false));
        };
        loadB ("enabled",     strip.compEnabled);
        loadB ("mode_picked", strip.compModePicked);
        strip.compMode.store (comp::stripModeOrClamped (json::getInt (comp, "mode", 0)));
        loadCompParams (strip.comp, CompStage::Strip, comp);
        // Sessions before the external key have neither: the compressor keys
        // itself. Session::repairKeySources settles the sources once every
        // track is in.
        strip.compKeySource.store (loadKeySource (comp));
        strip.compKeyListen.store (json::getBool (comp, "key_listen", false));
    }

    return parseId (v, "strip_settings_id");
}

void restoreTrack (Track& t, int trackIndex, const nlohmann::json& v,
                   double defaultRecordBpm,
                   const juce::File& sessionDir,
                   std::vector<juce::String>& missingFiles)
{
    if (! v.is_object()) return;
    if (auto s = json::getString (v, "name");   ! s.empty()) t.name = s;
    if (auto s = json::getString (v, "colour"); ! s.empty()) t.colour = hexToArgb (s, t.colour);

    t.pluginDescriptor.reset();
    if (const auto it = v.find ("plugin_descriptor");
        it != v.end() && it->is_object())
    {
        t.pluginDescriptor = descriptorFromObject (*it);
        if (! t.pluginDescriptor.has_value())
            std::fprintf (
                stderr,
                "[Dusk Studio/session] rejected plugin_descriptor for track %d; "
                "using plugin_desc_xml fallback when present\n",
                trackIndex + 1);
    }
    t.pluginLegacyDescriptionXml = t.pluginDescriptor.has_value()
        ? juce::String() : json::getString (v, "plugin_desc_xml");
    t.pluginStateBase64    = json::getString (v, "plugin_state");
    t.nativeClapPath        = json::getString (v, "native_clap_path");
    t.nativeClapPluginId    = json::getString (v, "native_clap_plugin");
    t.nativeClapStateBase64 = json::getString (v, "native_clap_state");
    restoreLv2ModelFields (t, lv2ModelFields (v));
    t.lv2StateTag           = json::getString (v, "lv2_state_tag");
    t.nativeVst3Path        = json::getString (v, "native_vst3_path");
    t.nativeVst3PluginId    = json::getString (v, "native_vst3_plugin");
    t.nativeVst3StateBase64 = json::getString (v, "native_vst3_state");
    setTrackAudioUnitId (t, json::getString (v, "native_au_identifier"));
    t.nativeAuStateBase64   = json::getString (v, "native_au_state");
    setTrackSoundfontPath (t, json::getString (v, "native_multisample_path"));
    t.nativeMultisampleStateBase64 = json::getString (v, "native_multisample_state");
    t.nativeMultisampleLocator = sfz::locatorFromJson (json::child (v, "native_multisample_managed"));
    t.builtinUnitId      = json::getString (v, "builtin_id");
    t.builtinStateBase64 = json::getString (v, "builtin_state");

    auto setFloat = [&v] (std::atomic<float>& a, const char* key,
                          float fallback, float minimum, float maximum)
    {
        if (json::has (v, key))
            storeFiniteClampedFloat (a, v[key], fallback, minimum, maximum);
    };
    auto setBool = [&v] (std::atomic<bool>& a, const char* key)
    {
        if (json::has (v, key)) a.store (json::getBool (v, key, false), std::memory_order_relaxed);
    };
    auto setInt = [&v] (std::atomic<int>& a, const char* key)
    {
        if (json::has (v, key)) a.store (json::getInt (v, key, 0), std::memory_order_relaxed);
    };

    setFloat (t.strip.faderDb, "fader_db", 0.0f,
              ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb);
    setFloat (t.strip.pan, "pan", 0.0f, -1.0f, 1.0f);
    setBool  (t.strip.mute,         "mute");
    setBool  (t.strip.solo,         "solo");
    setInt   (t.strip.faderGroupId, "fader_group");
    setBool  (t.inputMonitor,       "input_monitor");
    setBool  (t.printEffects,       "print_effects");
    setInt   (t.inputSource,        "input_source");
    setInt   (t.inputSourceR,       "input_source_r");
    // MIDI input: the stable identifier is the source of truth when present;
    // AudioEngine::reresolveTrackMidiFromSession maps it to a live bank index
    // after the load (the MIDI device seam owns that mapping, and its bank
    // order is the one the audio thread indexes). Until then the index stays
    // unrouted rather than pointing at whatever now sits at the old slot. The
    // legacy raw int is still honoured for sessions saved before identifiers
    // existed.
    // Keyed on a NON-EMPTY identifier, not on the key being present: an unrouted
    // track serializes midi_input_id as "", so presence alone would send a
    // session that only carries the legacy index down the identifier path and
    // discard the index.
    if (auto id = json::getString (v, "midi_input_id"); ! id.empty())
    {
        t.midiInputIdentifier = id;
        t.midiInputIndex.store (-1, std::memory_order_relaxed);
    }
    else
    {
        setInt (t.midiInputIndex, "midi_input_idx");
        t.midiInputIdentifier.clear();
    }
    // Same shape on the external-MIDI-output side.
    if (auto id = json::getString (v, "midi_output_id"); ! id.empty())
    {
        t.midiOutputIdentifier = id;
        t.midiOutputIndex.store (-1, std::memory_order_relaxed);
    }
    else
    {
        setInt (t.midiOutputIndex, "midi_output_idx");
        t.midiOutputIdentifier.clear();
    }
    setInt   (t.midiChannel,        "midi_channel");
    setInt   (t.mode,               "track_mode");
    setBool  (t.frozen,             "frozen");
    if (auto fp = json::getString (v, "frozen_audio_path"); ! fp.empty())
    {
        // Engine-owned freeze WAV: a missing/zero-length one is dropped + recovered
        // transparently below, so it must NOT surface as a user-facing missing file.
        std::vector<juce::String> freezeIgnored;
        const auto wav = resolvePortablePath (fp, sessionDir, freezeIgnored);
        t.frozenAudioPath = wav.getFullPathName();
        // Rebuild frozenRegion so PlaybackEngine can open the baked WAV. The
        // instrument re-bypass is engine state, re-applied after load by
        // AudioEngine::reapplyFreezeState (the serializer can't reach strips).
        auto& fr = t.frozenRegion;
        fr = AudioRegion {};
        fr.file            = wav;
        fr.timelineStart   = 0;
        fr.lengthInSamples = json::getInt64 (v, "frozen_len", 0);
        fr.sourceOffset    = 0;
        fr.numChannels     = jlimit (1, 2, json::getInt (v, "frozen_channels", 2));
        fr.gainDb          = 0.0f;
        t.frozenPluginBypass.store (json::getBool (v, "frozen_plugin_bypass", false));
        // A frozen flag with no usable WAV (missing file, zero length) is
        // meaningless - drop the whole freeze (flag + path + region) so it can't
        // be re-saved as phantom state, and the track falls back to live.
        if (! wav.existsAsFile() || fr.lengthInSamples <= 0)
        {
            t.frozen.store (false);
            t.frozenAudioPath.clear();
            t.frozenRegion = AudioRegion {};
            t.frozenPluginBypass.store (false);
        }
    }
    else
    {
        // frozen_audio_path absent => not frozen, regardless of a stale flag.
        // Fully reset freeze state (not just the flag) so a reused Session can't
        // carry a stale path / region forward and re-save it as phantom freeze.
        t.frozen.store (false);
        t.frozenAudioPath.clear();
        t.frozenRegion = AudioRegion {};
        t.frozenPluginBypass.store (false);
    }

    {
        const auto& buses = json::array (v, "bus_assign");
        for (auto& assigned : t.strip.busAssign)
            assigned.store (false, std::memory_order_relaxed);
        const int n = std::min (ChannelStripParams::kNumBuses, (int) buses.size());
        for (int i = 0; i < n; ++i)
            t.strip.busAssign[(size_t) i].store (buses[(size_t) i].is_boolean() && buses[(size_t) i].get<bool>(),
                                                 std::memory_order_relaxed);
    }

    t.strip.auxSendsBypassed.store (
        json::getBool (v, "aux_sends_bypassed", false),
        std::memory_order_relaxed);
    {
        const auto& auxLevels = json::array (v, "aux_send_db");
        for (auto& level : t.strip.auxSendDb)
            level.store (ChannelStripParams::kAuxSendOffDb, std::memory_order_relaxed);
        const int n = std::min (ChannelStripParams::kNumAuxSends, (int) auxLevels.size());
        for (int i = 0; i < n; ++i)
        {
            // A junk entry means OFF, not 0 dB: unity is the loudest useful send
            // and the old fallback turned a corrupt file into a feedback-loud mix.
            // At or below the knob floor collapses to the OFF sentinel, matching
            // what the strip's own fully-CCW position stores.
            const float loaded = json::finiteFloat (auxLevels[(size_t) i],
                                                    ChannelStripParams::kAuxSendOffDb);
            const float level = loaded <= ChannelStripParams::kAuxSendMinDb + 0.01f
                                  ? ChannelStripParams::kAuxSendOffDb
                                  : std::clamp (loaded,
                                                ChannelStripParams::kAuxSendMinDb,
                                                ChannelStripParams::kAuxSendMaxDb);
            t.strip.auxSendDb[(size_t) i].store (level, std::memory_order_relaxed);
        }
    }
    {
        const auto& auxPrePost = json::array (v, "aux_send_pre_fader");
        for (auto& preFader : t.strip.auxSendPreFader)
            preFader.store (false, std::memory_order_relaxed);
        const int n = std::min (ChannelStripParams::kNumAuxSends, (int) auxPrePost.size());
        for (int i = 0; i < n; ++i)
            t.strip.auxSendPreFader[(size_t) i].store (auxPrePost[(size_t) i].is_boolean()
                                                           && auxPrePost[(size_t) i].get<bool>(),
                                                       std::memory_order_relaxed);
    }

    t.stripSettingsId = restoreStripSettings (t.strip, v);
    t.settingsAside.reset();
    t.recordingSettingsOnStrip = false;
    t.takesAroundStrip = false;
    if (const auto& recording = json::child (v, "recording_settings"); ! recording.empty())
    {
        ChannelStripParams held;
        const auto id = restoreStripSettings (held, recording);
        t.settingsAside.emplace (held);
        t.settingsAside->id = id;
    }

    // Enabled is stored unconditionally: load() reuses the live Session,
    // so a key absent from the file (pre-HW-insert session) must reset
    // the flag - inheriting the prior session's enabled insert would
    // route audio out to hardware this session never asked for.
    t.hardwareInsert.enabled.store (json::getBool (json::child (v, "hardware_insert"), "enabled", false));
    t.hardwareInsert.savedSelection = readInsertSelection (json::child (v, "hardware_insert"));
    if (! t.frozen.load (std::memory_order_relaxed)
        && t.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi)
    {
        t.hardwareInsert.savedSelection = HardwareInsertParams::Selection::Automatic;
        t.hardwareInsert.enabled.store (false, std::memory_order_relaxed);
    }
    if (json::has (v, "hardware_insert"))
    {
        const auto& hwi = json::child (v, "hardware_insert");
        auto fresh = std::make_unique<HardwareInsertRouting>();
        // current() returns the existing snapshot - seeds any field that
        // the JSON doesn't carry (forward-compat with older sessions).
        *fresh = t.hardwareInsert.routing.current();
        if (json::has (hwi, "output_ch_l"))     fresh->outputChL      = json::getInt (hwi, "output_ch_l", 0);
        if (json::has (hwi, "output_ch_r"))     fresh->outputChR      = json::getInt (hwi, "output_ch_r", 0);
        if (json::has (hwi, "input_ch_l"))      fresh->inputChL       = json::getInt (hwi, "input_ch_l", 0);
        if (json::has (hwi, "input_ch_r"))      fresh->inputChR       = json::getInt (hwi, "input_ch_r", 0);
        if (json::has (hwi, "latency_samples")) fresh->latencySamples = json::getInt (hwi, "latency_samples", 0);
        if (json::has (hwi, "format"))          fresh->format         = json::getInt (hwi, "format", 0);
        t.hardwareInsert.routing.publish (std::move (fresh));

        if (json::has (hwi, "output_gain_db"))
            storeFiniteClampedFloat (t.hardwareInsert.outputGainDb, hwi["output_gain_db"],
                                     0.0f, -24.0f, 12.0f);
        if (json::has (hwi, "input_gain_db"))
            storeFiniteClampedFloat (t.hardwareInsert.inputGainDb, hwi["input_gain_db"],
                                     0.0f, -24.0f, 12.0f);
        if (json::has (hwi, "dry_wet"))
            storeFiniteClampedFloat (t.hardwareInsert.dryWet, hwi["dry_wet"], 1.0f, 0.0f, 1.0f);
    }

    // Automation - per-strip mode + per-param point arrays. Each lane gets
    // exactly ONE publish per load (empty when absent from the JSON), so the
    // audio thread never reads a lane cleared but not yet loaded.
    //
    // Note: lanes publish BEFORE the new automationMode. Publishing the
    // mode first would let the audio thread observe Read/Touch and pull
    // from a not-yet-loaded lane. Release-store of the mode after all
    // lane publishes pairs with the engine's acquire-load gating lane
    // reads.
    {
        const auto& autoVar = json::child (v, "automation");
        for (int p = 0; p < kNumAutomationParams; ++p)
        {
            const char* key = automationParamKey ((AutomationParam) p);
            const auto& pts = json::array (autoVar, key);
            std::vector<AutomationPoint> tmp;
            tmp.reserve (pts.size());
            for (const auto& pv : pts)
            {
                if (! pv.is_object()) continue;
                // Legacy / hand-edited points with no bpm anchor to the
                // session's load-time tempo (not a hard-coded 120) so a later
                // tempo change retimes them against the right reference.
                tmp.push_back (parseAutomationPoint (pv, defaultRecordBpm));
            }
            // Belt-and-braces sort - hand-edited JSON or out-of-order
            // writers can't violate the binary-search invariant in
            // evaluateLane().
            std::sort (tmp.begin(), tmp.end(),
                [] (const AutomationPoint& a, const AutomationPoint& b)
                { return a.timeSamples < b.timeSamples; });
            t.automationLanes[(size_t) p].publishPoints (std::move (tmp));
        }
    }
    // Unconditional store (default Off when absent) - same hazard as
    // restoreBus's automation_mode: a track left in Write by the prior
    // session must not keep writing over the loaded session's lanes.
    t.automationMode.store (json::getInt (v, "automation_mode", 0), std::memory_order_release);

    t.regions.clear();
    {
        const auto& regions = json::array (v, "regions");
        for (const auto& rv : regions)
        {
            if (! rv.is_object()) continue;
            AudioRegion r;
            r.file            = resolvePortablePath (json::getString (rv, "file"),
                                                      sessionDir, missingFiles);
            // Clamp every sample-domain field to >= 0 (mirrors the MIDI-note
            // loader below) so a hand-edited or truncated session.json can't
            // seed negative values that underflow PlaybackEngine's read-pointer
            // math (readStart = sourceOffset + (firstWithin - timelineStart)).
            r.timelineStart   = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (rv, "timeline_start", 0));
            r.lengthInSamples = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (rv, "length", 0));
            r.sourceOffset    = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (rv, "source_offset", 0));
            r.fadeInSamples   = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (rv, "fade_in", 0));
            r.fadeOutSamples  = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (rv, "fade_out", 0));
            auto loadShape = [] (int i) -> FadeShape
            {
                if (i >= 0 && i <= (int) FadeShape::RaisedCosine) return (FadeShape) i;
                return FadeShape::Linear;
            };
            r.fadeInShape     = loadShape (json::getInt (rv, "fade_in_shape", 0));
            r.fadeOutShape    = loadShape (json::getInt (rv, "fade_out_shape", 0));
            r.fadeInAuto      = json::getBool (rv, "fade_in_auto", false);
            r.fadeOutAuto     = json::getBool (rv, "fade_out_auto", false);
            r.numChannels     = jlimit (1, 2, json::getInt (rv, "num_channels", 1));
            r.gainDb          = json::getFiniteFloat (rv, "gain_db", 0.0f);
            r.customColour    = json::has (rv, "custom_colour")
                                 ? juce::Colour::fromString (juce::String (json::getString (rv, "custom_colour")))
                                 : juce::Colour();
            r.label           = json::getString (rv, "label");
            r.muted           = json::getBool (rv, "muted", false);
            r.locked          = json::getBool (rv, "locked", false);
            r.provenance      = parseTakeProvenance (rv);
            r.takeId          = parseId (rv, "take_id");
            if (const auto& reversed = json::child (rv, "reversed_from"); ! reversed.empty())
            {
                // A reverse's source is not audio the region plays, so it is not
                // reported missing; a region whose source is gone renders instead.
                std::remove_reference_t<decltype (missingFiles)> notPlayed;
                AudioRegion::ReverseSource from;
                from.render          = resolvePortablePath (json::getString (reversed, "render"), sessionDir, notPlayed);
                from.file            = resolvePortablePath (json::getString (reversed, "file"), sessionDir, notPlayed);
                from.sourceOffset    = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (reversed, "source_offset", 0));
                from.lengthInSamples = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (reversed, "length", 0));
                from.takeId          = parseId (reversed, "take_id");
                r.reversedFrom = std::move (from);
            }

            t.regions.push_back (std::move (r));
        }
    }

    // Ids are kept as stored; repairTakeIds makes them unique and consistent
    // once every track is in.
    t.takes.clear();
    for (const auto& tv : json::array (v, "takes"))
    {
        if (! tv.is_object()) continue;
        AudioTake take;
        take.id              = parseId (tv, "id");
        take.name            = json::getString (tv, "name");
        take.file            = resolvePortablePath (json::getString (tv, "file"),
                                                    sessionDir, missingFiles);
        take.timelineStart   = std::max ((std::int64_t) 0, json::getInt64 (tv, "timeline_start", 0));
        take.lengthInSamples = std::max ((std::int64_t) 0, json::getInt64 (tv, "length", 0));
        take.sourceOffset    = std::max ((std::int64_t) 0, json::getInt64 (tv, "source_offset", 0));
        take.numChannels     = jlimit (1, 2, json::getInt (tv, "num_channels", 1));
        take.provenance      = parseTakeProvenance (tv);
        t.takes.push_back (std::move (take));
    }

    // MIDI regions. Symmetric with the writer above; absent for audio
    // tracks. Helpers parse note + cc arrays out of a JSON value so the
    // top-level region and each take share the same code path.
    // Clamp every parsed field to its MIDI-spec range so a hand-edited or
    // truncated session.json can't seed out-of-range values into the model.
    auto parseNotes = [] (const nlohmann::json& notesVar, std::vector<MidiNote>& dst)
    {
        if (! notesVar.is_array()) return;
        dst.reserve (notesVar.size());
        for (const auto& nv : notesVar)
        {
            if (! nv.is_object()) continue;
            MidiNote n;
            n.channel       = jlimit (1, 16,  json::getInt (nv, "ch", 1));
            n.noteNumber    = jlimit (0, 127, json::getInt (nv, "note", 60));
            n.velocity      = jlimit (1, 127, json::getInt (nv, "vel", 100));
            n.startTick     = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (nv, "start", 0));
            n.lengthInTicks = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (nv, "len", 0));
            dst.push_back (n);
        }
    };
    auto parseCcs = [] (const nlohmann::json& ccsVar, std::vector<MidiCc>& dst)
    {
        if (! ccsVar.is_array()) return;
        dst.reserve (ccsVar.size());
        for (const auto& cv : ccsVar)
        {
            if (! cv.is_object()) continue;
            MidiCc c;
            c.channel    = jlimit (1, 16,  json::getInt (cv, "ch", 1));
            const int kind = json::getInt (cv, "kind", 0);
            if (kind >= 0 && kind <= static_cast<int> (MidiCc::Kind::ProgramChange))
                c.kind = static_cast<MidiCc::Kind> (kind);
            c.controller = jlimit (0, 127, json::getInt (cv, "ctrl", 0));
            c.value      = std::clamp (json::getInt (cv, "val", 0), 0, c.maxValue());
            c.atTick     = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (cv, "at", 0));
            dst.push_back (c);
        }
    };

    // Build the regions list off-snapshot, then publish atomically so the
    // audio thread either sees the prior set or the new one - never a
    // half-loaded state.
    auto freshMidi = std::make_unique<std::vector<MidiRegion>>();
    {
        const auto& midiRegions = json::array (v, "midi_regions");
        for (const auto& rv : midiRegions)
        {
            if (! rv.is_object()) continue;
            MidiRegion r;
            r.timelineStart   = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (rv, "timeline_start", 0));
            r.lengthInSamples = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (rv, "length_samples", 0));
            r.lengthInTicks   = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (rv, "length_ticks", 0));
            r.customColour    = json::has (rv, "custom_colour")
                                 ? juce::Colour::fromString (juce::String (json::getString (rv, "custom_colour")))
                                 : juce::Colour();
            r.label           = json::getString (rv, "label");
            r.muted           = json::getBool (rv, "muted", false);
            r.locked          = json::getBool (rv, "locked", false);
            r.provenance      = parseTakeProvenance (rv);

            // tempo_lock defaults true (spec §5b: locked is the default).
            // recorded_at_bpm defaults to the session's tempo at load time,
            // so legacy sessions that didn't record this field are
            // anchored to their own saved BPM rather than 120 - the first
            // BPM change after load won't silently mis-retime.
            r.tempoLock       = ! json::has (rv, "tempo_lock") || json::getBool (rv, "tempo_lock", true);
            // Reject a non-finite / non-positive bpm (would break tempo-retime
            // division), mirroring parseAutomationPoint's guard.
            const double rawBpm = json::getDouble (rv, "recorded_at_bpm", defaultRecordBpm);
            const double safeBpm = (std::isfinite (defaultRecordBpm) && defaultRecordBpm > 0.0) ? defaultRecordBpm : 120.0;
            r.recordedAtBPM   = (std::isfinite (rawBpm) && rawBpm > 0.0) ? rawBpm : safeBpm;

            parseNotes (json::array (rv, "notes"), r.notes);
            parseCcs   (json::array (rv, "ccs"),   r.ccs);

            {
                const auto& prior = json::array (rv, "previous_takes");
                for (const auto& tv : prior)
                {
                    if (! tv.is_object()) continue;
                    MidiTakeRef take;
                    take.lengthInTicks = std::max ((std::int64_t) 0, (std::int64_t) json::getInt64 (tv, "length_ticks", 0));
                    take.provenance = parseTakeProvenance (tv);
                    parseNotes (json::array (tv, "notes"), take.notes);
                    parseCcs   (json::array (tv, "ccs"),   take.ccs);
                    r.previousTakes.push_back (std::move (take));
                }
            }

            freshMidi->push_back (std::move (r));
        }
    }
    t.midiRegions.publish (std::move (freshMidi));
}

// The first take to hold an id keeps it; one holding 0 or an id already in use
// gets a fresh id. A region follows the first take on its own track that held
// its stored id, and names no take when its track has none.
void repairTakeIds (Session& s)
{
    TakeId highest = 0;
    for (int i = 0; i < Session::kNumTracks; ++i)
        for (const auto& take : s.track (i).takes)
            highest = std::max (highest, take.id);
    s.seedTakeIdAllocator (highest);

    std::set<TakeId> used;
    for (int i = 0; i < Session::kNumTracks; ++i)
    {
        auto& track = s.track (i);
        std::map<TakeId, TakeId> storedToLive;
        for (auto& take : track.takes)
        {
            const auto stored = take.id;
            if (stored == 0 || ! used.insert (stored).second)
            {
                take.id = s.allocateTakeId();
                used.insert (take.id);
            }
            if (stored != 0)
                storedToLive.emplace (stored, take.id);
        }
        const auto live = [&storedToLive] (TakeId stored)
        {
            const auto it = storedToLive.find (stored);
            return it != storedToLive.end() ? it->second : 0;
        };
        for (auto& region : track.regions)
        {
            region.takeId = live (region.takeId);
            if (region.reversedFrom)
                region.reversedFrom->takeId = live (region.reversedFrom->takeId);
        }
    }
}

void restoreBus (Bus& a, const nlohmann::json& v, double defaultRecordBpm)
{
    if (! v.is_object()) return;
    if (auto s = json::getString (v, "name");   ! s.empty()) a.name = s;
    if (auto s = json::getString (v, "colour"); ! s.empty()) a.colour = hexToArgb (s, a.colour);
    if (json::has (v, "fader_db"))
        storeFiniteClampedFloat (a.strip.faderDb, v["fader_db"], 0.0f, -100.0f, 12.0f);
    if (json::has (v, "pan"))
        storeFiniteClampedFloat (a.strip.pan, v["pan"], 0.0f, -1.0f, 1.0f);
    if (json::has (v, "mute"))     a.strip.mute.store (json::getBool (v, "mute", false));
    if (json::has (v, "solo"))     a.strip.solo.store (json::getBool (v, "solo", false));

    if (json::has (v, "eq_enabled")) a.strip.eqEnabled.store (json::getBool (v, "eq_enabled", false));
    if (json::has (v, "eq_lf_db"))
        storeFiniteClampedFloat (a.strip.eqLfGainDb,  v["eq_lf_db"],  0.0f, -9.0f, 9.0f);
    if (json::has (v, "eq_mid_db"))
        storeFiniteClampedFloat (a.strip.eqMidGainDb, v["eq_mid_db"], 0.0f, -9.0f, 9.0f);
    if (json::has (v, "eq_hf_db"))
        storeFiniteClampedFloat (a.strip.eqHfGainDb,  v["eq_hf_db"],  0.0f, -9.0f, 9.0f);
    // Sessions saved before the bus highpass have neither key; the section
    // defaults fill them in, so it loads off at 20 Hz.
    if (json::has (v, "hpf_enabled")) a.strip.hpfEnabled.store (json::getBool (v, "hpf_enabled", false));
    if (json::has (v, "hpf_freq"))
        storeFiniteClampedFloat (a.strip.hpfFreq, v["hpf_freq"], BusParams::kHpfOffHz,
                                 BusParams::kHpfMinHz, BusParams::kHpfMaxHz);

    {
        const auto& comp = json::child (v, "comp");
        if (json::has (comp, "enabled")) a.strip.compEnabled.store (json::getBool (comp, "enabled", false));
        loadCompParams (a.strip.comp, CompStage::Bus, comp);
        a.strip.compKeySource.store (loadKeySource (comp));
        a.strip.compKeyListen.store (json::getBool (comp, "key_listen", false));
    }

    // Automation - mirror restoreTrack: exactly one publish per lane (empty
    // when absent), then release-store the mode. Only FaderDb / Pan / Mute
    // lanes are ever populated.
    {
        const auto& autoVar = json::child (v, "automation");
        for (int p = 0; p < kNumAutomationParams; ++p)
        {
            const char* key = automationParamKey ((AutomationParam) p);
            const auto& pts = json::array (autoVar, key);
            std::vector<AutomationPoint> tmp;
            tmp.reserve (pts.size());
            for (const auto& pv : pts)
            {
                if (! pv.is_object()) continue;
                tmp.push_back (parseAutomationPoint (pv, defaultRecordBpm));
            }
            std::sort (tmp.begin(), tmp.end(),
                [] (const AutomationPoint& x, const AutomationPoint& y)
                { return x.timeSamples < y.timeSamples; });
            a.strip.automationLanes[(size_t) p].publishPoints (std::move (tmp));
        }
    }
    // Always write the mode so a re-load into a reused strip can't inherit a
    // stale value: an absent key means the saved session predates automation -> Off.
    a.strip.automationMode.store (json::getInt (v, "automation_mode", 0), std::memory_order_release);
}
} // namespace

juce::String SessionSerializer::serialize (const Session& s)
{
    return juce::String (serializeUtf8 (s));
}

std::string SessionSerializer::serializeUtf8 (const Session& s)
{
    JObj root;
    root["version"] = kFormatVersion;
    if (s.sessionSampleRate > 0.0)
        root["session_sample_rate"] = s.sessionSampleRate;

    JObj tracks = JObj::array();
    for (int i = 0; i < Session::kNumTracks; ++i)
        tracks.push_back (trackToObject (s.track (i), s.getSessionDirectory()));
    root["tracks"] = std::move (tracks);

    JObj busesArr = JObj::array();
    for (int i = 0; i < Session::kNumBuses; ++i)
        busesArr.push_back (busToObject (s.bus (i)));
    root["buses"] = std::move (busesArr);

    JObj auxLanesArr = JObj::array();
    for (int i = 0; i < Session::kNumAuxLanes; ++i)
    {
        const auto& lane = s.auxLane (i);
        JObj obj;
        obj["name"]   = lane.name;
        obj["colour"] = argbToHex (lane.colour);
        obj["return_level_db"] = lane.params.returnLevelDb.load();
        obj["mute"]            = lane.params.mute.load();
        obj["output_pair"]     = lane.params.outputPair.load();
        // Per-slot plugin state.
        JObj slots = JObj::array();
        for (int p = 0; p < AuxLaneParams::kMaxLanePlugins; ++p)
        {
            JObj slot;
            if (lane.pluginDescriptor[(size_t) p].has_value())
                slot["plugin_descriptor"] = descriptorToObject (
                    *lane.pluginDescriptor[(size_t) p]);
            else if (lane.pluginLegacyDescriptionXml[(size_t) p].isNotEmpty())
                slot["plugin_desc_xml"] = toStd (
                    lane.pluginLegacyDescriptionXml[(size_t) p]);
            slot["plugin_state"]    = toStd (lane.pluginStateBase64[(size_t) p]);

            // Native CLAP slot (mutually exclusive with the JUCE plugin). Only emit
            // when set, so JUCE-only sessions are unchanged.
            if (lane.nativeClapPath[(size_t) p].isNotEmpty())
            {
                slot["native_clap_path"]   = toStd (lane.nativeClapPath[(size_t) p]);
                slot["native_clap_plugin"] = toStd (lane.nativeClapPluginId[(size_t) p]);
                slot["native_clap_state"]  = lane.nativeClapStateBase64[(size_t) p];
            }
            if (! lane.nativeLv2Path[(size_t) p].empty())
                writeLv2ModelFields (slot, lv2ModelFields (lane, (size_t) p));
            if (lane.nativeVst3Path[(size_t) p].isNotEmpty())
            {
                slot["native_vst3_path"]   = toStd (lane.nativeVst3Path[(size_t) p]);
                slot["native_vst3_plugin"] = toStd (lane.nativeVst3PluginId[(size_t) p]);
                slot["native_vst3_state"]  = lane.nativeVst3StateBase64[(size_t) p];
            }
            if (lane.nativeAuIdentifier[(size_t) p].isNotEmpty())
            {
                slot["native_au_identifier"] = toStd (lane.nativeAuIdentifier[(size_t) p]);
                slot["native_au_state"] = lane.nativeAuStateBase64[(size_t) p];
            }
            if (! lane.builtinUnitId[(size_t) p].empty())
            {
                slot["builtin_id"]    = lane.builtinUnitId[(size_t) p];
                slot["builtin_state"] = lane.builtinStateBase64[(size_t) p];
            }

            // Hardware-insert side of this slot. Same shape as the
            // Track::hardwareInsert block above.
            JObj hwi;
            const auto& hw = lane.hardwareInserts[(size_t) p];
            hwi["enabled"] = hw.enabled.load();
            writeInsertSelection (hwi, hw.savedSelection);
            const auto& routing = hw.routing.current();
            hwi["output_ch_l"]     = routing.outputChL;
            hwi["output_ch_r"]     = routing.outputChR;
            hwi["input_ch_l"]      = routing.inputChL;
            hwi["input_ch_r"]      = routing.inputChR;
            hwi["latency_samples"] = routing.latencySamples;
            hwi["format"]          = routing.format;
            hwi["output_gain_db"]  = hw.outputGainDb.load();
            hwi["input_gain_db"]   = hw.inputGainDb .load();
            hwi["dry_wet"]         = hw.dryWet      .load();
            slot["hardware_insert"] = std::move (hwi);

            slots.push_back (std::move (slot));
        }
        obj["plugin_slots"] = std::move (slots);

        // Automation: aux fader + mute lanes. Same shape as per-track.
        obj["automation_mode"] = lane.params.automationMode.load (std::memory_order_relaxed);
        JObj autoObj;
        bool anyLane = false;
        for (int p = 0; p < kNumAutomationParams; ++p)
        {
            const auto& al = lane.params.automationLanes[(size_t) p];
            if (al.pointsConst().empty()) continue;
            JObj pts = JObj::array();
            for (const auto& pt : al.pointsConst())
            {
                JObj pObj;
                pObj["t"]   = (std::int64_t) pt.timeSamples;
                pObj["v"]   = (double) pt.value;
                pObj["bpm"] = (double) pt.recordedAtBPM;
                pts.push_back (std::move (pObj));
            }
            autoObj[automationParamKey ((AutomationParam) p)] = std::move (pts);
            anyLane = true;
        }
        if (anyLane)
            obj["automation"] = std::move (autoObj);

        auxLanesArr.push_back (std::move (obj));
    }
    root["aux_lanes"] = std::move (auxLanesArr);

    JObj markersArr = JObj::array();
    for (const auto& m : s.getMarkers())
    {
        JObj obj;
        obj["name"]   = toStd (m.name);
        obj["time"]   = (std::int64_t) m.timelineSamples;
        obj["colour"] = argbToHex (m.colour.getARGB());
        markersArr.push_back (std::move (obj));
    }
    root["markers"] = std::move (markersArr);

    JObj master;
    master["fader_db"]    = s.master().faderDb.load();
    master["output_pair"] = s.master().outputPair.load();
    if (s.master().mute.load (std::memory_order_relaxed))
        master["mute"] = true;
    if (s.master().monoSum.load (std::memory_order_relaxed))
        master["mono_sum"] = true;
    master["tape_enabled"] = s.master().tapeEnabled.load();
    master["tape_hq"]      = s.master().tapeHQ.load();
    {
        const auto& t = s.master().tape;
        JObj tape;
        tape["machine"]       = t.machine.load();
        tape["speed"]         = t.speed.load();
        tape["type"]          = t.type.load();
        tape["signal_path"]   = t.signalPath.load();
        tape["eq_standard"]   = t.eqStandard.load();
        tape["calibration"]   = t.calibration.load();
        tape["input_gain_db"] = t.inputGainDb.load();
        tape["bias"]          = t.bias.load();
        tape["highpass_hz"]   = t.highpassHz.load();
        tape["lowpass_hz"]    = t.lowpassHz.load();
        tape["noise_amount"]  = t.noiseAmount.load();
        tape["wow"]           = t.wow.load();
        tape["flutter"]       = t.flutter.load();
        tape["output_gain_db"] = t.outputGainDb.load();
        tape["auto_cal"]      = t.autoCal.load();
        tape["auto_comp"]     = t.autoComp.load();
        tape["noise_enabled"] = t.noiseEnabled.load();
        tape["head_width"]    = t.headWidth.load();
        tape["crosstalk"]     = t.crosstalk.load();
        tape["wow_flutter_on"] = t.wowFlutterOn.load();
        tape["transformer"]   = t.transformer.load();
        tape["repro_lf_db"]   = t.reproLfDb.load();
        tape["repro_lmf_db"]  = t.reproLmfDb.load();
        tape["repro_hmf_db"]  = t.reproHmfDb.load();
        tape["repro_hf_db"]   = t.reproHfDb.load();
        tape["level_hmf_trim_db"] = t.levelHmfTrimDb.load();
        tape["level_hf_trim_db"]  = t.levelHfTrimDb.load();
        tape["lowpass_q"]         = t.lowpassQ.load();
        tape["prog_hmf_trim_db"]  = t.progHmfTrimDb.load();
        tape["prog_hf_trim_db"]   = t.progHfTrimDb.load();
        tape["repro_sub_bell_db"] = t.reproSubBellDb.load();
        tape["prog_lf_trim_db"]   = t.progLfTrimDb.load();
        tape["playback_trim_db"]     = t.playbackTrimDb.load();
        tape["sustain_presence_db"]  = t.sustainPresenceDb.load();
        tape["sustain_upper_mid_db"] = t.sustainUpperMidDb.load();
        tape["sustain_air_db"]       = t.sustainAirDb.load();
        master["tape"] = std::move (tape);
    }

    // Pultec EQ (all atoms - every knob the user can move).
    master["eq_enabled"]            = s.master().eqEnabled.load();
    master["eq_lf_boost"]           = s.master().eqLfBoost.load();
    master["eq_lf_atten"]           = s.master().eqLfAtten.load();
    master["eq_lf_freq"]            = s.master().eqLfFreq.load();
    master["eq_hf_boost"]           = s.master().eqHfBoost.load();
    master["eq_hf_boost_freq"]      = s.master().eqHfBoostFreq.load();
    master["eq_hf_boost_bandwidth"] = s.master().eqHfBoostBandwidth.load();
    master["eq_hf_atten"]           = s.master().eqHfAtten.load();
    master["eq_hf_atten_freq"]      = s.master().eqHfAttenFreq.load();
    master["eq_output_gain_db"]     = s.master().eqOutputGainDb.load();

    master["eq_mid"] = {
        { "enabled",   s.master().eqMidEnabled.load() },
        { "in",        s.master().eqMidIn.load() },
        { "low_freq",  s.master().eqMidLowFreq.load() },
        { "low_peak",  s.master().eqMidLowPeak.load() },
        { "dip_freq",  s.master().eqMidDipFreq.load() },
        { "dip",       s.master().eqMidDip.load() },
        { "high_freq", s.master().eqMidHighFreq.load() },
        { "high_peak", s.master().eqMidHighPeak.load() },
    };

    {
        JObj comp;
        comp["enabled"] = s.master().compEnabled.load();
        putCompParams (comp, s.master().comp, CompStage::Bus);
        master["comp"] = std::move (comp);
    }

    // Master automation: only FaderDb is automatable per spec. Reuses
    // the same shape as track / aux serialization for symmetry.
    master["automation_mode"] = s.master().automationMode.load (std::memory_order_relaxed);
    {
        JObj autoObj;
        bool anyLane = false;
        for (int p = 0; p < kNumAutomationParams; ++p)
        {
            const auto& al = s.master().automationLanes[(size_t) p];
            if (al.pointsConst().empty()) continue;
            JObj pts = JObj::array();
            for (const auto& pt : al.pointsConst())
            {
                JObj pObj;
                pObj["t"]   = (std::int64_t) pt.timeSamples;
                pObj["v"]   = (double) pt.value;
                pObj["bpm"] = (double) pt.recordedAtBPM;
                pts.push_back (std::move (pObj));
            }
            autoObj[automationParamKey ((AutomationParam) p)] = std::move (pts);
            anyLane = true;
        }
        if (anyLane)
            master["automation"] = std::move (autoObj);
    }

    root["master"] = std::move (master);

    // Mastering chain - separate from the master strip so its EQ/comp/limiter
    // settings can diverge from the in-mix master DSP.
    JObj mast;
    mast["source_file"] = toStd (portablePath (s.mastering().sourceFile, s.getSessionDirectory()));
    mast["eq_enabled"]  = s.mastering().eqEnabled.load();
    for (int b = 0; b < MasteringParams::kNumEqBands; ++b)
    {
        const auto idx = std::string ("eq_band_") + std::to_string (b);
        mast[idx + "_freq"]    = s.mastering().eqBandFreq[b].load();
        mast[idx + "_gain_db"] = s.mastering().eqBandGainDb[b].load();
        mast[idx + "_q"]       = s.mastering().eqBandQ[b].load();
    }
    mast["eq_lf_boost"]       = s.mastering().eqLfBoost.load();
    mast["eq_hf_boost"]       = s.mastering().eqHfBoost.load();
    mast["eq_hf_atten"]       = s.mastering().eqHfAtten.load();
    mast["eq_tube_drive"]     = s.mastering().eqTubeDrive.load();
    mast["eq_output_gain_db"] = s.mastering().eqOutputGainDb.load();
    {
        JObj comp;
        comp["enabled"] = s.mastering().compEnabled.load();
        putCompParams (comp, s.mastering().comp, CompStage::Multiband);
        mast["comp"] = std::move (comp);
    }
    mast["limiter_enabled"]      = s.mastering().limiterEnabled.load();
    mast["limiter_drive_db"]     = s.mastering().limiterDriveDb.load();
    mast["limiter_ceiling_db"]   = s.mastering().limiterCeilingDb.load();
    mast["limiter_release_ms"]   = s.mastering().limiterReleaseMs.load();
    mast["limiter_lookahead_ms"] = s.mastering().limiterLookaheadMs.load();
    mast["limiter_mode"]         = s.mastering().limiterMode.load();
    mast["limiter_stereo_link"]  = s.mastering().limiterStereoLink.load();
    const auto phase = s.mastering().phase.snapshot();
    mast["phase_enabled"]      = s.mastering().phase.enabled.load();
    mast["phase_bands"]        = phase.bands;
    mast["phase_q"]            = phase.q;
    mast["phase_averaging_ms"] = phase.averagingMs;
    mast["loudness_target"]      = s.mastering().targetPresetIndex.load();
    root["mastering"] = std::move (mast);

    // Transport (loop + punch). Mirrored onto Session by
    // AudioEngine::publishTransportStateForSave before this call runs.
    JObj tport;
    tport["loop_enabled"]  = s.savedLoopEnabled;
    tport["loop_start"]    = (std::int64_t) s.savedLoopStart;
    tport["loop_end"]      = (std::int64_t) s.savedLoopEnd;
    tport["punch_enabled"] = s.savedPunchEnabled;
    tport["punch_in"]      = (std::int64_t) s.savedPunchIn;
    tport["punch_out"]     = (std::int64_t) s.savedPunchOut;
    tport["snap_to_grid"]      = s.snapToGrid;
    tport["audio_editor_snap"] = s.audioEditorSnap;
    tport["midi_editor_snap"]  = s.midiEditorSnap;
    tport["snap_resolution"]   = (int) s.snapResolution;
    tport["piano_roll_key_snap"] = s.pianoRollKeySnap;
    tport["tempo_bpm"]         = s.tempoBpm.load();
    if (! s.tempoMap.empty())
    {
        JObj tpArr = JObj::array();
        for (const auto& p : s.tempoMap.points())
        {
            JObj o;
            o["sample"] = p.timelineSamples;
            o["bpm"]    = (double) p.bpm;
            tpArr.push_back (std::move (o));
        }
        tport["tempo_points"] = std::move (tpArr);
    }
    tport["ui_stage"]         = s.uiStage.load();
    tport["sync_source_input"] = toStd (s.syncSourceInputIdentifier);
    tport["sync_follow_tempo"]    = s.externalSyncFollowsTempo.load();
    tport["sync_chase_transport"] = s.externalSyncChasesTransport.load();
    tport["sync_output"]         = toStd (s.syncOutputIdentifier);
    tport["sync_emit_clock"]     = s.syncOutputEmitClock.load();
    tport["sync_chase_timecode"] = s.externalTimeCodeChasesTransport.load();
    tport["sync_emit_timecode"]  = s.syncOutputEmitTimeCode.load();
    tport["sync_timecode_frame_rate"] = s.syncOutputTimeCodeFrameRate.load();

    // Mackie Control Universal device pair + last-used assign mode.
    // Bank + selectedChannel are session-runtime state and intentionally
    // NOT persisted -- a fresh launch always starts on bank 0 / ch 0.
    tport["mcu_input_id"]   = toStd (s.mcu.inputIdentifier);
    tport["mcu_output_id"]  = toStd (s.mcu.outputIdentifier);
    tport["mcu_assign_mode"] = s.mcu.assignMode.load (std::memory_order_relaxed);
    tport["beats_per_bar"]     = s.beatsPerBar.load();
    tport["beat_unit"]         = s.beatUnit.load();
    tport["metronome_enabled"]          = s.metronomeEnabled.load();
    tport["metronome_vol_db"]           = s.metronomeVolDb.load();
    tport["metronome_click_recording"]  = s.metronomeClickWhileRecording.load();
    tport["metronome_click_playing"]    = s.metronomeClickWhilePlaying.load();
    tport["metronome_only_countin"]     = s.metronomeOnlyDuringCountIn.load();
    tport["metronome_polyphonic"]       = s.metronomePolyphonic.load();
    tport["count_in_enabled"]  = s.countInEnabled.load();
    tport["midi_merge_enabled"] = s.midiMergeEnabled.load();
    tport["time_display_mode"] = s.timeDisplayMode.load();
    // Tascam-style transport-cluster state. The last-record point is
    // what the FFWD-while-stopped tap (= TO LAST REC) snaps to.
    tport["last_record_point"]  = (std::int64_t) s.lastRecordPointSamples.load();
    tport["pre_roll_seconds"]   = (double) s.preRollSeconds.load();
    tport["post_roll_seconds"]  = (double) s.postRollSeconds.load();
    tport["pre_roll_enabled"]   = s.preRollEnabled.load();
    tport["post_roll_enabled"]  = s.postRollEnabled.load();

    // MIDI controller bindings. Each entry stamps a (channel, dataNumber,
    // trigger) source onto a target enum + per-strip index. Only emit
    // when at least one binding exists so the JSON stays compact for
    // sessions that never wire a controller.
    if (! s.midiBindings.current().empty())
    {
        JObj arr = JObj::array();
        for (const auto& b : s.midiBindings.current())
            arr.push_back (writeMidiBinding<JObj> (b));
        tport["midi_bindings"] = std::move (arr);
    }
    tport["oversampling_factor"] = s.oversamplingFactor.load();
    root["transport"] = std::move (tport);

    return root.dump (2, ' ', false, JObj::error_handler_t::replace);
}

bool SessionSerializer::writeAtomic (const juce::File& target, const juce::String& json,
                                     SaveAsOutput* output)
{
    // Atomic write: temp file + atomic replace. replaceFileIn (NOT
    // moveFileTo, which deletes the target first and leaves a window with
    // neither file on disk) is a bare rename() on POSIX / ReplaceFileW on
    // Windows, so a partial or missing session.json never appears even if
    // we crash mid-save.
    const auto parent = target.getParentDirectory();
    parent.createDirectory();
    // Opening a shared .tmp even after claiming it can truncate a file
    // another writer put there between the claim and the open.
    std::string suffix = ".tmp";
    if (output && ! output->prepareStage (suffix)) return false;
    auto tmp = parent.getChildFile (target.getFileName() + suffix.c_str());
    auto cleanupTmp = [&tmp, output] { if (! output && tmp.existsAsFile()) tmp.deleteFile(); };
    {
        juce::FileOutputStream out (tmp);
        if (! out.openedOk())                          { cleanupTmp(); return false; }
        out.setPosition (0);
        if (! out.truncate().wasOk())                  { cleanupTmp(); return false; }
        if (! out.writeText (json, false, false, "\n")) { cleanupTmp(); return false; }
        out.flush();
        if (out.getStatus().failed())                  { cleanupTmp(); return false; }
    }
    // Push the temp-file contents to physical storage BEFORE the
    // rename. Without this, a power loss / kernel oops between the
    // rename and the next page-cache flush can leave the canonical
    // session.json renamed but with empty / partial content.
    fsyncFile (tmp);
    // An in-place save keeps a complete temporary file on replace failure.
    // Save As still has the original session and takes its own files back.
    if (output)
    {
        if (! output->publish()) return false;
    }
    else if (! tmp.replaceFileIn (target)) return false;
    // POSIX rename() is atomic in-memory only; durability of the rename
    // itself requires fsync on the PARENT DIRECTORY. Without this a power
    // loss after moveFileTo can vanish the rename and leave neither tmp
    // nor target on disk.
    fsyncFile (parent);
    return true;
}

bool SessionSerializer::save (const Session& s, const File& target)
{
    return writeAtomic (target, serialize (s));
}

bool SessionSerializer::save (const Session& s, const std::filesystem::path& target)
{
    return save (s, fileFromPath (target));
}

bool SessionSerializer::saveNotepad (const juce::File& sessionDir, const juce::String& text,
                                     SaveAsOutput* output)
{
    if (sessionDir == juce::File()) return false;
    const auto target = sessionDir.getChildFile ("notepad.md");
    if (text.isEmpty() && ! target.existsAsFile()) return true;
    return writeAtomic (target, text, output);
}

juce::String SessionSerializer::loadNotepad (const juce::File& sessionDir)
{
    if (sessionDir == juce::File()) return {};
    const auto source = sessionDir.getChildFile ("notepad.md");
    return source.existsAsFile() ? source.loadFileAsString() : juce::String();
}

bool SessionSerializer::load (Session& s, const File& source, SessionLoadError* error,
                              [[maybe_unused]] Vst3LoadPolicy vst3)
{
    if (error != nullptr) *error = { SessionLoadFailure::None, 0, kFormatVersion };
    const auto fail = [&] (SessionLoadFailure failure)
    {
        if (error != nullptr) error->failure = failure;
        return false;
    };
    if (! source.existsAsFile()) return fail (SessionLoadFailure::FileUnavailable);
    // A file that cannot be read is not a damaged one, and the text loader
    // reads both as empty.
    if (! std::ifstream (dusk::fs::nativeIOPath (std::filesystem::u8path (source.getFullPathName().toStdString())),
                         std::ios::binary))
        return fail (SessionLoadFailure::FileUnavailable);
    nlohmann::json root = nlohmann::json::parse (source.loadFileAsString().toStdString(), nullptr, false);
    if (! root.is_object()) return fail (SessionLoadFailure::InvalidJson);

    // Format version gate. Missing key (pre-versioning sessions) is
    // treated as v1 - the format was effectively stable at v1 when the
    // version field landed. Future-versioned sessions are rejected up
    // front rather than partial-loaded; downgrading Dusk Studio to read a
    // session saved by a newer build silently dropping new state is
    // the worst-case bug class.
    const int fileVersion = json::getInt (root, "version", 1);
    if (error != nullptr) error->fileVersion = fileVersion;
    if (fileVersion > kFormatVersion)
    {
        std::fprintf (stderr,
                      "[Dusk Studio/SessionSerializer] session.json version %d is newer "
                      "than this build's max supported version %d - refusing to "
                      "load. Upgrade Dusk Studio.\n",
                      fileVersion, kFormatVersion);
        return fail (SessionLoadFailure::NewerVersion);
    }
    if (fileVersion < kFormatVersion)
    {
        // The migrations copy parts of a slot, and a copy recurses once per
        // nesting level. A slot past the bound loads as the default whole, so
        // it is dropped before they run.
        for (const auto* section : { "tracks", "buses", "aux_lanes" })
            if (const auto slots = root.find (section); slots != root.end() && slots->is_array())
                for (auto& slot : *slots)
                    if (! withinSlotDepth (slot))
                        slot = nullptr;
        if (! migrateSession (root, fileVersion))
            return fail (SessionLoadFailure::MigrationFailed);
    }

    // First write to the Session, and past every return above it: a caller that
    // has to undo a failed load (the session directory moves before this runs)
    // can rely on a false return leaving the model exactly as it was.
#if DUSKSTUDIO_HAS_NATIVE_VST3
    const bool migrateVst3 = vst3 == Vst3LoadPolicy::MigrateLegacy;
    std::array<std::optional<Vst3BindingParameter>, Session::kNumTracks> trackVst3Migrations;
    std::array<std::optional<Vst3BindingParameter>, Session::kNumAuxLanes> auxVst3Migrations;
#endif
    s.missingAudioFilesAfterLoad.clear();
    s.takeAudition = {};
    s.masteringSourceMissingAfterLoad = false;

    // Unconditional (reset-when-absent): a pre-SR-aware file must not inherit
    // the previous session's rate - 0 tells the load UI to adopt the device's.
    {
        const double sr = json::getDouble (root, "session_sample_rate", 0.0);
        s.sessionSampleRate = (std::isfinite (sr) && sr >= 8000.0 && sr <= 384000.0)
                                  ? sr : 0.0;
    }

    // A truncated / hand-edited file may lack whole section keys, or list
    // fewer buses / aux lanes than this build has. Every slot must still be
    // driven through restore - skipping any leaves the PREVIOUS session's
    // content (regions, plugins, mixer state) alive under the new session's
    // name. restoreBus and the aux-lane path inherit any absent property, so
    // an empty object is not enough to blank them: substitute the serialized
    // sections of a default Session, which carry every key at its model
    // default.
    // A listed-but-non-object bus / aux entry ("buses": [null]) is restored from
    // the defaults too, so the default sections have to be there for it as well.
    // Built for every load, not just short files: a slot that IS listed can be
    // partially populated, and each key it omits needs the same model default a
    // missing slot gets.
    nlohmann::json sectionDefaults = nlohmann::json::parse (
        serialize (Session{}).toStdString(), nullptr, false);
    // Re-parsing our own output cannot fail in practice, but a discarded
    // value degrades straight back into the ghost-content bug the defaults
    // exist to prevent, so say so rather than letting it pass unremarked.
    if (sectionDefaults.is_discarded())
        std::fprintf (stderr,
                      "[Dusk Studio/SessionSerializer] the default-session template failed "
                      "to parse; keys this file does not describe keep the previously "
                      "loaded session's state\n");

    // Resolved once, here, and consumed twice: by the tempo peek below and by
    // the transport block far further down. A section the file doesn't describe
    // (absent, or not an object) reads from the serialized defaults, so the
    // anchor tempo and the tempo the session ends up running at cannot disagree.
    const auto& transportSection = json::has (root, "transport") && root["transport"].is_object()
                                       ? json::child (root, "transport")
                                       : json::child (sectionDefaults, "transport");

    // Peek at transport.tempo_bpm BEFORE the track loop so legacy sessions
    // (no recorded_at_bpm field on MidiRegion) get anchored to their own
    // saved tempo rather than the struct default of 120. The transport
    // block is parsed in full further down; this is a read-only peek.
    double sessionLoadBpm = (double) s.tempoBpm.load (std::memory_order_relaxed);
    if (json::has (transportSection, "tempo_bpm"))
    {
        // Wrong-typed values fall back to the running tempo, matching the block
        // below: a 0 fallback would anchor the regions at 30 while the block
        // kept the real tempo, and the two must never disagree.
        const double peeked = json::getDouble (transportSection, "tempo_bpm",
                                               (double) s.tempoBpm.load (std::memory_order_relaxed));
        // Clamp to the same 30-300 range the final tempoBpm store uses, so
        // the automation / MIDI fallback tempo stays aligned with the loaded
        // session tempo instead of using a raw out-of-range value. Reject a
        // value past float range before it narrows (UB) - keep the seeded tempo.
        if (std::isfinite (peeked) && std::abs (peeked) <= (double) std::numeric_limits<float>::max())
            sessionLoadBpm = jlimit (30.0, 300.0, peeked);
    }

    {
        const auto& tracks = ! json::array (root, "tracks").empty()
                                 ? json::array (root, "tracks") : json::array (sectionDefaults, "tracks");
        // Restore EVERY track slot, not just the ones the JSON lists. A session
        // with fewer tracks than this build (hand-edited, or written by a tool
        // like the DP importer) must blank the surplus slots - otherwise they
        // keep the PREVIOUS session's regions / MIDI / automation / plugin, i.e.
        // ghost content that still plays back. An empty object is not enough:
        // every mixer setter here is conditional on its key being present, so a
        // slot driven from {} keeps the prior session's name, colour, fader, pan,
        // sends and hardware routing. Drive it from the serialized default track,
        // which carries every key at its model default. A slot that IS listed but
        // isn't an object ("tracks": [null]) takes the same route, and one that is
        // listed but only partially populated gets the default for each key it
        // leaves out.
        const auto& trackDefaults = json::array (sectionDefaults, "tracks");
        for (int i = 0; i < Session::kNumTracks; ++i)
        {
            auto slot = slotWithDefaults (trackDefaults, tracks, i);
#if DUSKSTUDIO_HAS_NATIVE_VST3
            if (migrateVst3)
                trackVst3Migrations[(size_t) i] = migrateLegacyVst3Slot (slot);
#endif
            restoreTrack (s.track (i), i, slot, sessionLoadBpm, s.getSessionDirectory(),
                          s.missingAudioFilesAfterLoad);
        }
        s.noteRegionsEdited();
        repairTakeIds (s);
        s.repairLv2StateTags();
    }
    {
        const auto& busesArr    = ! json::array (root, "buses").empty()
                                     ? json::array (root, "buses") : json::array (sectionDefaults, "buses");
        const auto& busDefaults = json::array (sectionDefaults, "buses");
        for (int i = 0; i < Session::kNumBuses; ++i)
            restoreBus (s.bus (i), slotWithDefaults (busDefaults, busesArr, i),
                        sessionLoadBpm);
        s.repairKeySources();
    }
    {
        const auto& auxLanesArr  = ! json::array (root, "aux_lanes").empty()
                                      ? json::array (root, "aux_lanes") : json::array (sectionDefaults, "aux_lanes");
        const auto& auxDefaults  = json::array (sectionDefaults, "aux_lanes");
        for (int i = 0; i < Session::kNumAuxLanes; ++i)
        {
            const auto v = slotWithDefaults (auxDefaults, auxLanesArr, i);
            auto& lane = s.auxLane (i);
            if (auto str = json::getString (v, "name");   ! str.empty()) lane.name   = str;
            if (auto str = json::getString (v, "colour"); ! str.empty()) lane.colour = hexToArgb (str, lane.colour);
            if (json::has (v, "return_level_db"))
                storeFiniteClampedFloat (lane.params.returnLevelDb, v["return_level_db"], 0.0f,
                                         ChannelStripParams::kFaderMinDb,
                                         ChannelStripParams::kFaderMaxDb);
            if (json::has (v, "mute"))
                lane.params.mute.store (json::getBool (v, "mute", false));
            if (json::has (v, "output_pair"))
                lane.params.outputPair.store (json::getInt (v, "output_pair", -1));
            else
                lane.params.outputPair.store (-1);   // model default: Master only
            {
                // Drive every slot position, overlaying each on the matching
                // default rather than stopping at what the array happens to
                // carry: "plugin_slots": [] or [null] otherwise leaves the
                // position holding the previous session's plugin, state blob,
                // native paths and insert routing.
                const auto& slots        = json::array (v, "plugin_slots");
                const auto& slotDefaults = json::array (objectAt (auxDefaults, i),
                                                        "plugin_slots");
                for (int p = 0; p < AuxLaneParams::kMaxLanePlugins; ++p)
                {
                    auto sv = slotWithDefaults (slotDefaults, slots, p);
#if DUSKSTUDIO_HAS_NATIVE_VST3
                    if (migrateVst3)
                    {
                        auto migrated = migrateLegacyVst3Slot (sv);
                        if (p == 0)
                            auxVst3Migrations[(size_t) i] = std::move (migrated);
                    }
#endif
                    lane.pluginDescriptor[(size_t) p].reset();
                    if (const auto it = sv.find ("plugin_descriptor");
                        it != sv.end() && it->is_object())
                    {
                        lane.pluginDescriptor[(size_t) p] = descriptorFromObject (*it);
                        if (! lane.pluginDescriptor[(size_t) p].has_value())
                            std::fprintf (
                                stderr,
                                "[Dusk Studio/session] rejected plugin_descriptor "
                                "for aux %d slot %d; using plugin_desc_xml fallback "
                                "when present\n",
                                i + 1, p + 1);
                    }
                    lane.pluginLegacyDescriptionXml[(size_t) p]
                        = lane.pluginDescriptor[(size_t) p].has_value()
                            ? juce::String() : json::getString (sv, "plugin_desc_xml");
                    lane.pluginStateBase64[(size_t) p]    = json::getString (sv, "plugin_state");
                    lane.nativeClapPath[(size_t) p]        = json::getString (sv, "native_clap_path");
                    lane.nativeClapPluginId[(size_t) p]    = json::getString (sv, "native_clap_plugin");
                    lane.nativeClapStateBase64[(size_t) p] = json::getString (sv, "native_clap_state");
                    restoreLv2ModelFields (lane, (size_t) p, lv2ModelFields (sv));
                    lane.nativeVst3Path[(size_t) p]        = json::getString (sv, "native_vst3_path");
                    lane.nativeVst3PluginId[(size_t) p]    = json::getString (sv, "native_vst3_plugin");
                    lane.nativeVst3StateBase64[(size_t) p] = json::getString (sv, "native_vst3_state");
                    lane.nativeAuIdentifier[(size_t) p]    = json::getString (sv, "native_au_identifier");
                    lane.nativeAuStateBase64[(size_t) p]   = json::getString (sv, "native_au_state");
                    lane.builtinUnitId[(size_t) p]         = json::getString (sv, "builtin_id");
                    lane.builtinStateBase64[(size_t) p]    = json::getString (sv, "builtin_state");

                    // Same default-off rationale as the track hardware_insert.
                    lane.hardwareInserts[(size_t) p].enabled.store (
                        json::getBool (json::child (sv, "hardware_insert"), "enabled", false));
                    lane.hardwareInserts[(size_t) p].savedSelection = readInsertSelection (json::child (sv, "hardware_insert"));
                    if (json::has (sv, "hardware_insert"))
                    {
                        const auto& hwi = json::child (sv, "hardware_insert");
                        auto& hw = lane.hardwareInserts[(size_t) p];
                        auto fresh = std::make_unique<HardwareInsertRouting>();
                        *fresh = hw.routing.current();
                        if (json::has (hwi, "output_ch_l"))     fresh->outputChL      = json::getInt (hwi, "output_ch_l", 0);
                        if (json::has (hwi, "output_ch_r"))     fresh->outputChR      = json::getInt (hwi, "output_ch_r", 0);
                        if (json::has (hwi, "input_ch_l"))      fresh->inputChL       = json::getInt (hwi, "input_ch_l", 0);
                        if (json::has (hwi, "input_ch_r"))      fresh->inputChR       = json::getInt (hwi, "input_ch_r", 0);
                        if (json::has (hwi, "latency_samples")) fresh->latencySamples = json::getInt (hwi, "latency_samples", 0);
                        if (json::has (hwi, "format"))          fresh->format         = json::getInt (hwi, "format", 0);
                        hw.routing.publish (std::move (fresh));

                        if (json::has (hwi, "output_gain_db"))
                            storeFiniteClampedFloat (hw.outputGainDb, hwi["output_gain_db"],
                                                     0.0f, -24.0f, 12.0f);
                        if (json::has (hwi, "input_gain_db"))
                            storeFiniteClampedFloat (hw.inputGainDb, hwi["input_gain_db"],
                                                     0.0f, -24.0f, 12.0f);
                        if (json::has (hwi, "dry_wet"))
                            storeFiniteClampedFloat (hw.dryWet, hwi["dry_wet"], 1.0f, 0.0f, 1.0f);
                    }
                }
            }

            // Mode publish happens AFTER the lane publishes below - same
            // ordering rationale as the track-load block, and exactly one
            // publish per lane (empty when absent).
            {
                const auto& autoObj = json::child (v, "automation");
                for (int p = 0; p < kNumAutomationParams; ++p)
                {
                    const char* key = automationParamKey ((AutomationParam) p);
                    const auto& pts = json::array (autoObj, key);
                    std::vector<AutomationPoint> tmp;
                    tmp.reserve (pts.size());
                    for (const auto& pv : pts)
                    {
                        if (! pv.is_object()) continue;
                        tmp.push_back (parseAutomationPoint (pv, sessionLoadBpm));
                    }
                    // Sort by time so the lane evaluator's binary search holds,
                    // matching the track / bus / master restore paths (a
                    // hand-edited or out-of-order JSON would otherwise break it).
                    std::sort (tmp.begin(), tmp.end(),
                               [] (const AutomationPoint& a, const AutomationPoint& b)
                               { return a.timeSamples < b.timeSamples; });
                    lane.params.automationLanes[(size_t) p].publishPoints (std::move (tmp));
                }
            }
            lane.params.automationMode.store (json::getInt (v, "automation_mode", 0), std::memory_order_release);
        }
    }
    // Clear unconditionally - a session without the key must not keep the
    // prior session's markers.
    s.getMarkers().clear();
    {
        const auto& markersArr = json::array (root, "markers");
        for (const auto& v : markersArr)
        {
            if (! v.is_object()) continue;
            // Use the public addMarker so the inserted-sorted invariant
            // holds even if the JSON happened to be out of order.
            const auto idx = s.addMarker (json::getInt64 (v, "time", 0),
                                          juce::String (json::getString (v, "name")).substring (0, 256));
            if (auto col = json::getString (v, "colour"); ! col.empty())
                s.getMarkers()[(size_t) idx].colour = juce::Colour (hexToArgb (col, 0xffe0a050));
        }
    }
    {
        // json::child yields a shared empty object when "master" is absent,
        // so a session without the key still resets master state and
        // publishes every lane empty instead of inheriting the previously
        // loaded session's.
        const auto& master = json::child (root, "master");
        // Reset to struct defaults when a key is absent - load() reuses the live
        // session (no pre-load reset), so a conditional store would inherit the
        // previously-loaded session's value. (Audible master state: level /
        // routing / mute.)
        storeFiniteClampedFloat (s.master().faderDb, master, "fader_db", 0.0f,
                                 ChannelStripParams::kFaderMinDb,
                                 ChannelStripParams::kFaderMaxDb);
        s.master().outputPair.store (json::getInt  (master, "output_pair", -1));
        s.master().mute.store       (json::getBool (master, "mute", false));
        // Reset-when-absent too (same rationale as the level/routing/mute lines
        // above): a conditional store would inherit the previously-loaded
        // session's tape / mono-sum state.
        s.master().monoSum.store     (json::getBool (master, "mono_sum", false));
        s.master().tapeEnabled.store (json::getBool (master, "tape_enabled", false));
        s.master().tapeHQ.store      (json::getBool (master, "tape_hq", false));
        {
            auto&       t    = s.master().tape;
            const auto& tape = json::child (master, "tape");
            // Range-check the double before narrowing: casting an out-of-float-range
            // double to float is UB, so a hand-edited 1e300 has to be rejected here
            // rather than by an isfinite on the already-narrowed value.
            const auto tapeFloat = [&tape] (const char* key, float def, float lo, float hi)
            {
                const double d = json::getDouble (tape, key, (double) def);
                if (! std::isfinite (d) || std::abs (d) > (double) std::numeric_limits<float>::max())
                    return def;
                return jlimit (lo, hi, (float) d);
            };
            t.machine.store      (std::clamp (json::getInt (tape, "machine",     0), 0, 1));
            t.speed.store        (std::clamp (json::getInt (tape, "speed",       1), 0, 3));
            t.type.store         (std::clamp (json::getInt (tape, "type",        0), 0, 3));
            t.signalPath.store   (std::clamp (json::getInt (tape, "signal_path", 0), 0, 3));
            t.eqStandard.store   (std::clamp (json::getInt (tape, "eq_standard", 0), 0, 1));
            t.calibration.store  (std::clamp (json::getInt (tape, "calibration", 0), 0, 3));
            t.inputGainDb.store  (tapeFloat ("input_gain_db",      0.0f, -12.0f, 12.0f));
            t.bias.store         (tapeFloat ("bias",              50.0f,   0.0f, 100.0f));
            t.highpassHz.store   (tapeFloat ("highpass_hz",       20.0f,  20.0f, 500.0f));
            t.lowpassHz.store    (tapeFloat ("lowpass_hz",     20000.0f, 3000.0f, 20000.0f));
            t.noiseAmount.store  (tapeFloat ("noise_amount",       0.0f,   0.0f, 100.0f));
            t.wow.store          (tapeFloat ("wow",                7.0f,   0.0f, 100.0f));
            t.flutter.store      (tapeFloat ("flutter",            3.0f,   0.0f, 100.0f));
            t.outputGainDb.store (tapeFloat ("output_gain_db",     0.0f, -12.0f, 12.0f));
            t.autoCal.store      (json::getBool (tape, "auto_cal",  true));
            t.autoComp.store     (json::getBool (tape, "auto_comp", true));
            t.noiseEnabled.store (json::getBool (tape, "noise_enabled", false));
            t.headWidth.store    (std::clamp (json::getInt (tape, "head_width", 1), 0, 2));
            t.crosstalk.store    (json::getBool (tape, "crosstalk",      true));
            t.wowFlutterOn.store (json::getBool (tape, "wow_flutter_on", true));
            t.transformer.store  (json::getBool (tape, "transformer",    true));
            t.reproLfDb.store      (tapeFloat ("repro_lf_db",        0.0f, -12.0f, 12.0f));
            t.reproLmfDb.store     (tapeFloat ("repro_lmf_db",       0.0f, -12.0f, 12.0f));
            t.reproHmfDb.store     (tapeFloat ("repro_hmf_db",       0.0f, -12.0f, 12.0f));
            t.reproHfDb.store      (tapeFloat ("repro_hf_db",        0.0f, -12.0f, 12.0f));
            t.levelHmfTrimDb.store (tapeFloat ("level_hmf_trim_db",  0.0f, -24.0f, 24.0f));
            t.levelHfTrimDb.store  (tapeFloat ("level_hf_trim_db",   0.0f, -24.0f, 24.0f));
            t.lowpassQ.store       (tapeFloat ("lowpass_q",        0.707f,  0.5f,   2.5f));
            t.progHmfTrimDb.store  (tapeFloat ("prog_hmf_trim_db",   0.0f, -24.0f, 24.0f));
            t.progHfTrimDb.store   (tapeFloat ("prog_hf_trim_db",    0.0f, -24.0f, 24.0f));
            t.reproSubBellDb.store (tapeFloat ("repro_sub_bell_db",  0.0f, -12.0f, 12.0f));
            t.progLfTrimDb.store   (tapeFloat ("prog_lf_trim_db",    0.0f, -24.0f, 24.0f));
            t.playbackTrimDb.store    (tapeFloat ("playback_trim_db",     0.0f, -12.0f, 12.0f));
            t.sustainPresenceDb.store (tapeFloat ("sustain_presence_db",  0.0f, -24.0f, 24.0f));
            t.sustainUpperMidDb.store (tapeFloat ("sustain_upper_mid_db", 0.0f, -24.0f, 24.0f));
            t.sustainAirDb.store      (tapeFloat ("sustain_air_db",       0.0f, -24.0f, 24.0f));

            // Sessions written before the "tape" object carry the settings in
            // the legacy plugin-state blob. Migrate once; the next save drops
            // "tape_state" and the plain values own it from then on.
            if (! json::has (master, "tape"))
                migrateTapeStateBlob (json::getString (master, "tape_state"), t);
        }

        // Master deliberately diverges from the per-track / per-bus default
        // fill: with the section present, a key it omits keeps the in-memory
        // value instead of resetting to the model default - the clamp tests
        // pin that retention. Only a wholly absent section resets every field,
        // so nothing inherits the previously loaded session's master chain.
        // Present-but-invalid values fall to the default too. The midrange and
        // compressor objects reset whatever they omit.
        // Mirror json::child's resolution above: it yields the shared empty
        // object unless "master" is an object, so a non-object must count as
        // absent here or every field silently inherits.
        static const MasterBusParams kMasterDefaults;
        const bool haveMaster = json::has (root, "master") && root["master"].is_object();
        // Ranges mirror what the master strip's own controls enforce, so a
        // hand-edited file can't push the tube EQ / bus comp past any setting
        // the UI can produce.
        auto loadMasterFloat = [&master, haveMaster] (std::atomic<float>& dst,
                                                      const std::atomic<float>& def,
                                                      const char* key,
                                                      float minimum, float maximum)
        {
            if (json::has (master, key))
                storeFiniteClampedFloat (dst, master[key], def.load(), minimum, maximum);
            else if (! haveMaster)
                dst.store (def.load());
        };
        auto loadMasterBool = [&master, haveMaster] (std::atomic<bool>& dst,
                                                     const std::atomic<bool>& def,
                                                     const char* key)
        {
            if (json::has (master, key)) dst.store (json::getBool (master, key, def.load()));
            else if (! haveMaster)       dst.store (def.load());
        };
        loadMasterBool  (s.master().eqEnabled,           kMasterDefaults.eqEnabled,           "eq_enabled");
        loadMasterFloat (s.master().eqLfBoost,           kMasterDefaults.eqLfBoost,           "eq_lf_boost",           0.0f, 10.0f);
        loadMasterFloat (s.master().eqLfAtten,           kMasterDefaults.eqLfAtten,           "eq_lf_atten",           0.0f, 10.0f);
        loadMasterFloat (s.master().eqLfFreq,            kMasterDefaults.eqLfFreq,            "eq_lf_freq",           20.0f, 100.0f);
        loadMasterFloat (s.master().eqHfBoost,           kMasterDefaults.eqHfBoost,           "eq_hf_boost",           0.0f, 10.0f);
        loadMasterFloat (s.master().eqHfBoostFreq,       kMasterDefaults.eqHfBoostFreq,       "eq_hf_boost_freq",   3000.0f, 16000.0f);
        loadMasterFloat (s.master().eqHfBoostBandwidth,  kMasterDefaults.eqHfBoostBandwidth,  "eq_hf_boost_bandwidth", 0.0f, 10.0f);
        loadMasterFloat (s.master().eqHfAtten,           kMasterDefaults.eqHfAtten,           "eq_hf_atten",           0.0f, 10.0f);
        loadMasterFloat (s.master().eqHfAttenFreq,       kMasterDefaults.eqHfAttenFreq,       "eq_hf_atten_freq",   5000.0f, 20000.0f);
        loadMasterFloat (s.master().eqOutputGainDb,      kMasterDefaults.eqOutputGainDb,      "eq_output_gain_db",   -12.0f, 12.0f);

        {
            const auto& mid = json::child (master, "eq_mid");
            auto& m = s.master();
            storeFiniteClampedFloat (m.eqMidLowFreq,  mid, "low_freq",  kMasterDefaults.eqMidLowFreq.load(),    200.0f, 1000.0f);
            storeFiniteClampedFloat (m.eqMidLowPeak,  mid, "low_peak",  kMasterDefaults.eqMidLowPeak.load(),      0.0f,   10.0f);
            storeFiniteClampedFloat (m.eqMidDipFreq,  mid, "dip_freq",  kMasterDefaults.eqMidDipFreq.load(),    200.0f, 7000.0f);
            storeFiniteClampedFloat (m.eqMidDip,      mid, "dip",       kMasterDefaults.eqMidDip.load(),          0.0f,   10.0f);
            storeFiniteClampedFloat (m.eqMidHighFreq, mid, "high_freq", kMasterDefaults.eqMidHighFreq.load(),  1500.0f, 5000.0f);
            storeFiniteClampedFloat (m.eqMidHighPeak, mid, "high_peak", kMasterDefaults.eqMidHighPeak.load(),     0.0f,   10.0f);
            m.eqMidIn.store (json::getBool (mid, "in", kMasterDefaults.eqMidIn.load()));
            m.eqMidEnabled.store (json::getBool (mid, "enabled", kMasterDefaults.eqMidEnabled.load()));
        }

        {
            const auto& comp = json::child (master, "comp");
            s.master().compEnabled.store (json::getBool (comp, "enabled", kMasterDefaults.compEnabled.load()));
            loadCompParams (s.master().comp, CompStage::Bus, comp);
        }
        // Mode publish happens AFTER the lane publishes below - same
        // ordering rationale as the track-load + aux-load blocks, and
        // exactly one publish per lane (empty when absent).
        {
            const auto& autoObj = json::child (master, "automation");
            for (int p = 0; p < kNumAutomationParams; ++p)
            {
                const char* key = automationParamKey ((AutomationParam) p);
                const auto& pts = json::array (autoObj, key);
                std::vector<AutomationPoint> tmp;
                tmp.reserve (pts.size());
                for (const auto& pv : pts)
                {
                    if (! pv.is_object()) continue;
                    tmp.push_back (parseAutomationPoint (pv, sessionLoadBpm));
                }
                // Sort by time so the lane evaluator's binary search holds,
                // matching the track / bus / aux restore paths.
                std::sort (tmp.begin(), tmp.end(),
                    [] (const AutomationPoint& a, const AutomationPoint& b)
                    { return a.timeSamples < b.timeSamples; });
                s.master().automationLanes[(size_t) p].publishPoints (std::move (tmp));
            }
        }
        // Unconditional, matching the track / bus / aux paths: a strip left
        // in Write by the prior session must not keep writing over the
        // loaded session's lanes.
        s.master().automationMode.store (json::getInt (master, "automation_mode", 0),
                                          std::memory_order_release);
    }
    // Always reset: a session without a saved mastering source must not
    // inherit the previously loaded session's file.
    s.mastering().sourceFile = juce::File();
    {
        // Mastering diverges from the per-track fill exactly like the master
        // strip above: with the section present, a key it omits keeps the
        // in-memory value; only a wholly absent section resets every field, so
        // nothing inherits the previously loaded session's chain. A non-object
        // counts as absent - json::child resolves it to the shared empty
        // object, which would otherwise read as present-but-empty and retain
        // everything. The compressor's comp object resets whatever it omits,
        // as on the master.
        static const MasteringParams kMasteringDefaults;
        const bool haveMastering = json::has (root, "mastering") && root["mastering"].is_object();
        const auto& mast = json::child (root, "mastering");
        auto& m = s.mastering();
        if (json::has (mast, "source_file"))
        {
            decltype (s.missingAudioFilesAfterLoad) missingSource;
            m.sourceFile = resolvePortablePath (json::getString (mast, "source_file"),
                                                s.getSessionDirectory(), missingSource);
            s.masteringSourceMissingAfterLoad = ! missingSource.empty();
        }
        // Ranges match what the mastering editors enforce. The legacy tube-EQ
        // atoms have no editor of their own, so they take the master strip's.
        auto loadF = [&mast, haveMastering] (const char* k, std::atomic<float>& dst,
                                             const std::atomic<float>& def,
                                             float minimum, float maximum)
        {
            if (json::has (mast, k))  storeFiniteClampedFloat (dst, mast[k], def.load(), minimum, maximum);
            else if (! haveMastering) dst.store (def.load());
        };
        auto loadB = [&mast, haveMastering] (const char* k, std::atomic<bool>& dst,
                                             const std::atomic<bool>& def)
        {
            if (json::has (mast, k))  dst.store (json::getBool (mast, k, def.load()));
            else if (! haveMastering) dst.store (def.load());
        };
        loadB ("eq_enabled",        m.eqEnabled,       kMasteringDefaults.eqEnabled);
        // Per-band sweep limits of the mastering EQ's frequency knobs. The
        // bands overlap on purpose, so each carries its own pair.
        static constexpr float kEqBandFreqMin[MasteringParams::kNumEqBands] = {  20.0f,   60.0f,  200.0f,   800.0f,  2000.0f };
        static constexpr float kEqBandFreqMax[MasteringParams::kNumEqBands] = { 400.0f, 1500.0f, 6000.0f, 12000.0f, 20000.0f };
        for (int b = 0; b < MasteringParams::kNumEqBands; ++b)
        {
            const auto idx = std::string ("eq_band_") + std::to_string (b);
            loadF ((idx + "_freq").c_str(),    m.eqBandFreq[b],   kMasteringDefaults.eqBandFreq[b],
                   kEqBandFreqMin[b], kEqBandFreqMax[b]);
            loadF ((idx + "_gain_db").c_str(), m.eqBandGainDb[b], kMasteringDefaults.eqBandGainDb[b], -12.0f, 12.0f);
            loadF ((idx + "_q").c_str(),       m.eqBandQ[b],      kMasteringDefaults.eqBandQ[b],        0.3f,  6.0f);
        }
        loadF ("eq_lf_boost",       m.eqLfBoost,       kMasteringDefaults.eqLfBoost,       0.0f, 10.0f);
        loadF ("eq_hf_boost",       m.eqHfBoost,       kMasteringDefaults.eqHfBoost,       0.0f, 10.0f);
        loadF ("eq_hf_atten",       m.eqHfAtten,       kMasteringDefaults.eqHfAtten,       0.0f, 10.0f);
        loadF ("eq_tube_drive",     m.eqTubeDrive,     kMasteringDefaults.eqTubeDrive,     0.0f, 1.0f);
        loadF ("eq_output_gain_db", m.eqOutputGainDb,  kMasteringDefaults.eqOutputGainDb, -12.0f, 12.0f);
        {
            const auto& comp = json::child (mast, "comp");
            m.compEnabled.store (json::getBool (comp, "enabled", kMasteringDefaults.compEnabled.load()));
            loadCompParams (m.comp, CompStage::Multiband, comp);
        }
        // The limiter is newer than the section around it, so a session saved
        // before it exists still carries "mastering" - these reset on an absent
        // key whether the section is there or not, rather than retaining.
        m.limiterEnabled.store (json::getBool (mast, "limiter_enabled",
                                               kMasteringDefaults.limiterEnabled.load()));
        storeFiniteClampedFloat (m.limiterDriveDb, mast, "limiter_drive_db",
                                 kMasteringDefaults.limiterDriveDb.load(), 0.0f, 20.0f);
        storeFiniteClampedFloat (m.limiterCeilingDb, mast, "limiter_ceiling_db",
                                 kMasteringDefaults.limiterCeilingDb.load(), -12.0f, 0.0f);
        storeFiniteClampedFloat (m.limiterReleaseMs, mast, "limiter_release_ms",
                                 kMasteringDefaults.limiterReleaseMs.load(), 10.0f, 1000.0f);
        // The limiter's own setter clamps to this range, but the session atom is
        // what the editor reads back and what the next save writes - left raw, a
        // corrupt lookahead would never converge and would round-trip forever.
        storeFiniteClampedFloat (m.limiterLookaheadMs, mast, "limiter_lookahead_ms",
                                 kMasteringDefaults.limiterLookaheadMs.load(), 0.1f, 10.0f);
        // 0 Modern, 1 Transparent, 2 Punchy.
        m.limiterMode.store (std::clamp (json::getInt (mast, "limiter_mode",
                                                       kMasteringDefaults.limiterMode.load()), 0, 2));
        m.limiterStereoLink.store (json::getBool (mast, "limiter_stereo_link",
                                                  kMasteringDefaults.limiterStereoLink.load()));
        m.phase.enabled.store (json::getBool (mast, "phase_enabled", true));
        m.phase.bands.store (std::clamp (json::getInt (mast, "phase_bands", 16),
                                        MasteringPhaseSettings::kMinBands, MasteringPhaseSettings::kMaxBands));
        storeFiniteClampedFloat (m.phase.q, mast, "phase_q", 2.0f,
                                 MasteringPhaseSettings::kMinQ, MasteringPhaseSettings::kMaxQ);
        storeFiniteClampedFloat (m.phase.averagingMs, mast, "phase_averaging_ms", 500.0f,
                                 MasteringPhaseSettings::kMinAveragingMs, MasteringPhaseSettings::kMaxAveragingMs);
        if (json::has (mast, "loudness_target"))
        {
            m.targetPresetIndex.store (std::clamp (json::getInt (mast, "loudness_target",
                                                                 kMasteringDefaults.targetPresetIndex.load()),
                                                   0, MasteringParams::kNumTargetPresets - 1));
        }
        else if (json::has (mast, "target_preset"))
        {
            // The older per-platform list: Off, Spotify, Apple Music, YouTube,
            // Tidal, Broadcast (EBU R128). The three -14 LUFS platforms map to
            // the one row they share.
            constexpr int kFromPlatformList[] = { 0, 1, 2, 1, 1, 3 };
            m.targetPresetIndex.store (kFromPlatformList[std::clamp (json::getInt (mast, "target_preset", 0), 0, 5)]);
        }
        else if (! haveMastering)
            m.targetPresetIndex.store (kMasteringDefaults.targetPresetIndex.load());
    }

    {
        // The section resolved up with the tempo peek. Present, it keeps the
        // same per-key retention as master and mastering above; absent or not
        // an object, it reads from the serialized defaults rather than being
        // skipped, so the previously loaded session's loop and punch ranges,
        // tempo map, sync / MCU identifiers and MIDI bindings don't stay live
        // under the new session. Either way every field below is written once.
        const auto& tport = transportSection;
        s.midiMergeEnabled.store (json::getBool (tport, "midi_merge_enabled", false));
        if (json::has (tport, "loop_enabled"))  s.savedLoopEnabled  = json::getBool  (tport, "loop_enabled", false);
        if (json::has (tport, "loop_start"))    s.savedLoopStart    = json::getInt64 (tport, "loop_start", 0);
        if (json::has (tport, "loop_end"))      s.savedLoopEnd      = json::getInt64 (tport, "loop_end", 0);
        if (json::has (tport, "punch_enabled")) s.savedPunchEnabled = json::getBool  (tport, "punch_enabled", false);
        if (json::has (tport, "punch_in"))      s.savedPunchIn      = json::getInt64 (tport, "punch_in", 0);
        if (json::has (tport, "punch_out"))     s.savedPunchOut     = json::getInt64 (tport, "punch_out", 0);
        // Assign unconditionally (default false when absent) so a session
        // missing the key doesn't inherit a stale snapToGrid from a prior load -
        // the per-editor fallback below reads this value.
        s.snapToGrid = json::getBool (tport, "snap_to_grid", false);
        // Per-editor snap is newer than snap_to_grid. Always assign (don't leave
        // a stale value from a prior session when loading an older one): a
        // pre-feature session followed one global snap, so migrate the audio
        // editor to snap_to_grid; the piano roll historically always snapped, so
        // default the MIDI editor on.
        s.audioEditorSnap = json::has (tport, "audio_editor_snap")
                              ? json::getBool (tport, "audio_editor_snap", false) : s.snapToGrid;
        s.midiEditorSnap  = json::has (tport, "midi_editor_snap")
                              ? json::getBool (tport, "midi_editor_snap", true)   : true;
        if (json::has (tport, "piano_roll_key_snap"))
            s.pianoRollKeySnap = json::getBool (tport, "piano_roll_key_snap", true);
        if (json::has (tport, "snap_resolution"))
        {
            const int i = json::getInt (tport, "snap_resolution", 0);
            if (i >= 0 && i <= (int) SnapResolution::CDFrames) s.snapResolution = (SnapResolution) i;
        }
        // edit_mode intentionally not restored - the edit tool is transient UI
        // state, not session content. A persisted Cut/Range would reload as the
        // tapestrip's tool with no on-screen selector to change it back. Always
        // start in the Session.h default (Grab).
        if (json::has (tport, "tempo_bpm"))
        {
            // Guard the value before narrowing to float: a value past float range
            // (e.g. a hand-edited 1e40) would be UB to cast and would otherwise
            // clamp to 300, silently overwriting the session's real tempo. Reject
            // it and keep the existing tempo instead - which is also why the
            // wrong-type fallback is that tempo and not 0 (which would clamp to 30).
            const double bpm = json::getDouble (tport, "tempo_bpm",
                                                (double) s.tempoBpm.load (std::memory_order_relaxed));
            if (std::isfinite (bpm) && std::abs (bpm) <= (double) std::numeric_limits<float>::max())
                s.tempoBpm.store (jlimit (30.0f, 300.0f, (float) bpm));
        }
        if (json::has (tport, "tempo_points"))
        {
            std::vector<TempoPoint> pts;
            for (const auto& o : json::array (tport, "tempo_points"))
                if (o.is_object() && json::has (o, "sample") && json::has (o, "bpm"))
                {
                    // Guard finiteness before jlimit (NaN/inf slip through it);
                    // skip a corrupt point rather than poison the tempo map.
                    const double bpm = json::getDouble (o, "bpm", 0.0);
                    if (! std::isfinite (bpm)) continue;
                    pts.push_back ({ json::getInt64 (o, "sample", 0),
                                     jlimit (30.0f, 300.0f, (float) bpm) });
                }
            s.tempoMap.setPoints (std::move (pts));
        }
        else
            s.tempoMap.setPoints ({});   // no map in the file -> clear any stale map from a prior load
        if (json::has (tport, "ui_stage"))          s.uiStage.store          (jlimit (0, 3, json::getInt (tport, "ui_stage", 0)));
        // Unconditional, like the time-code settings below: a file written
        // before these keys existed has to leave the loading session on the
        // defaults, not on whatever the session open before it was chasing.
        s.syncSourceInputIdentifier = json::getString (tport, "sync_source_input");
        s.externalSyncFollowsTempo.store (json::getBool (tport, "sync_follow_tempo", true));
        s.externalSyncChasesTransport.store (
            json::getBool (tport, "sync_chase_transport", false));
        s.syncOutputIdentifier = json::getString (tport, "sync_output");
        s.syncOutputEmitClock.store (json::getBool (tport, "sync_emit_clock", false));
        s.externalTimeCodeChasesTransport.store (
            json::getBool (tport, "sync_chase_timecode", false), std::memory_order_relaxed);
        s.syncOutputEmitTimeCode.store (
            json::getBool (tport, "sync_emit_timecode", false), std::memory_order_relaxed);
        // 0..3 = 24 / 25 / 29.97 DF / 30, matching the settings combo.
        s.syncOutputTimeCodeFrameRate.store (
            std::clamp (json::getInt (tport, "sync_timecode_frame_rate", 3), 0, 3),
            std::memory_order_relaxed);
        if (json::has (tport, "mcu_input_id"))
            s.mcu.inputIdentifier = json::getString (tport, "mcu_input_id");
        if (json::has (tport, "mcu_output_id"))
            s.mcu.outputIdentifier = json::getString (tport, "mcu_output_id");
        if (json::has (tport, "mcu_assign_mode"))
        {
            const int m = jlimit (0, 6, json::getInt (tport, "mcu_assign_mode", 0));
            s.mcu.assignMode.store (m, std::memory_order_relaxed);
        }
        if (json::has (tport, "beats_per_bar"))     s.beatsPerBar.store      (jlimit (1, 32, json::getInt (tport, "beats_per_bar", 4)));
        if (json::has (tport, "beat_unit"))         s.beatUnit.store         (jlimit (1, 32, json::getInt (tport, "beat_unit", 4)));
        if (json::has (tport, "metronome_enabled")) s.metronomeEnabled.store (json::getBool (tport, "metronome_enabled", false));
        if (json::has (tport, "metronome_vol_db"))
            storeFiniteClampedFloat (s.metronomeVolDb, tport["metronome_vol_db"], -12.0f, -60.0f, 12.0f);
        if (json::has (tport, "metronome_click_recording"))
            s.metronomeClickWhileRecording.store (json::getBool (tport, "metronome_click_recording", true));
        if (json::has (tport, "metronome_click_playing"))
            s.metronomeClickWhilePlaying  .store (json::getBool (tport, "metronome_click_playing", false));
        if (json::has (tport, "metronome_only_countin"))
            s.metronomeOnlyDuringCountIn  .store (json::getBool (tport, "metronome_only_countin", false));
        if (json::has (tport, "metronome_polyphonic"))
            s.metronomePolyphonic         .store (json::getBool (tport, "metronome_polyphonic", false));
        if (json::has (tport, "count_in_enabled"))  s.countInEnabled.store   (json::getBool (tport, "count_in_enabled", false));
        if (json::has (tport, "time_display_mode")) s.timeDisplayMode.store  (jlimit (0, 1, json::getInt (tport, "time_display_mode", 0)));
        // jumpback_seconds was a previous-version Session field powering
        // the standalone "« 5s" jumpback button; the button has been
        // removed in favor of the DP-24SD-style multi-action REW. We
        // silently ignore the legacy field on load so older session.json
        // files still parse cleanly.
        if (json::has (tport, "last_record_point")) s.lastRecordPointSamples.store (json::getInt64 (tport, "last_record_point", 0));
        if (json::has (tport, "pre_roll_seconds"))
            storeFiniteClampedFloat (s.preRollSeconds, tport["pre_roll_seconds"], 0.0f, 0.0f, 300.0f);
        if (json::has (tport, "post_roll_seconds"))
            storeFiniteClampedFloat (s.postRollSeconds, tport["post_roll_seconds"], 0.0f, 0.0f, 300.0f);
        // Default true when absent (Session.h) so an older file lacking the key
        // doesn't inherit a disabled flag from a previously-loaded session.
        s.preRollEnabled.store  (json::getBool (tport, "pre_roll_enabled", true));
        s.postRollEnabled.store (json::getBool (tport, "post_roll_enabled", true));

        // Build the bindings list off-snapshot, then publish atomically so
        // the audio thread either sees the prior set or the new one - never
        // a half-loaded state.
        auto fresh = std::make_unique<std::vector<MidiBinding>>();
        {
            const auto& arr = json::array (tport, "midi_bindings");
            for (const auto& v : arr)
            {
                if (! v.is_object()) continue;
                MidiBinding b;
                b.channel     = jlimit (0, 16,  json::getInt (v, "channel", 0));
                b.dataNumber  = jlimit (0, 127, json::getInt (v, "data", 0));
                const int rawTrig = json::getInt (v, "trigger", (int) MidiBindingTrigger::CC);
                switch (rawTrig)
                {
                    case (int) MidiBindingTrigger::Note:       b.trigger = MidiBindingTrigger::Note;       break;
                    case (int) MidiBindingTrigger::PitchBend:  b.trigger = MidiBindingTrigger::PitchBend;  break;
                    case (int) MidiBindingTrigger::MmcCommand: b.trigger = MidiBindingTrigger::MmcCommand; break;
                    default:                                   b.trigger = MidiBindingTrigger::CC;         break;
                }
                const int rawTgt = json::getInt (v, "target", (int) MidiBindingTarget::None);
                // Map every legal enumerator; everything else falls back to
                // None so isValid() drops the binding.
                switch (rawTgt)
                {
                    case (int) MidiBindingTarget::TransportPlay:
                    case (int) MidiBindingTarget::TransportStop:
                    case (int) MidiBindingTarget::TransportRecord:
                    case (int) MidiBindingTarget::TransportToggle:
                    case (int) MidiBindingTarget::TrackFader:
                    case (int) MidiBindingTarget::TrackPan:
                    case (int) MidiBindingTarget::TrackMute:
                    case (int) MidiBindingTarget::TrackSolo:
                    case (int) MidiBindingTarget::TrackArm:
                    case (int) MidiBindingTarget::TrackAuxSend:
                    case (int) MidiBindingTarget::TrackHpfFreq:
                    case (int) MidiBindingTarget::TrackEqGain:
                    case (int) MidiBindingTarget::TrackEqFreq:
                    case (int) MidiBindingTarget::TrackEqQ:
                    case (int) MidiBindingTarget::TrackCompThresh:
                    case (int) MidiBindingTarget::TrackCompMakeup:
                    case (int) MidiBindingTarget::TrackPluginParam:
                    case (int) MidiBindingTarget::TrackFaderBank:
                    case (int) MidiBindingTarget::TrackPanBank:
                    case (int) MidiBindingTarget::TrackMuteBank:
                    case (int) MidiBindingTarget::TrackSoloBank:
                    case (int) MidiBindingTarget::TrackArmBank:
                    case (int) MidiBindingTarget::TrackAuxSendBank:
                    case (int) MidiBindingTarget::TrackHpfFreqBank:
                    case (int) MidiBindingTarget::TrackEqGainBank:
                    case (int) MidiBindingTarget::TrackEqFreqBank:
                    case (int) MidiBindingTarget::TrackEqQBank:
                    case (int) MidiBindingTarget::TrackCompThreshBank:
                    case (int) MidiBindingTarget::TrackCompMakeupBank:
                    case (int) MidiBindingTarget::TrackPluginParamBank:
                    case (int) MidiBindingTarget::BusFader:
                    case (int) MidiBindingTarget::BusPan:
                    case (int) MidiBindingTarget::BusMute:
                    case (int) MidiBindingTarget::BusSolo:
                    case (int) MidiBindingTarget::BusHpfFreq:
                    case (int) MidiBindingTarget::AuxLaneFader:
                    case (int) MidiBindingTarget::AuxLaneMute:
                    case (int) MidiBindingTarget::AuxPluginParam:
                    case (int) MidiBindingTarget::MasterFader:
                    // Were silently coerced to None on load, dropping the
                    // binding from a saved session.
                    case (int) MidiBindingTarget::TrackEqEnabled:
                    case (int) MidiBindingTarget::TrackCompEnabled:
                    case (int) MidiBindingTarget::TrackInsertBypass:
                    case (int) MidiBindingTarget::TrackAuxSendPrePost:
                    case (int) MidiBindingTarget::BusEqGain:
                    case (int) MidiBindingTarget::MasterEqLfBoost:
                    case (int) MidiBindingTarget::MasterEqHfBoost:
                    case (int) MidiBindingTarget::MasterCompThresh:
                    case (int) MidiBindingTarget::MasterCompMakeup:
                    case (int) MidiBindingTarget::MasterCompRatio:
                        b.target = (MidiBindingTarget) rawTgt; break;
                    default:
                        b.target = MidiBindingTarget::None; break;
                }
                b.targetIndex = jlimit (0, maxTargetIndexFor (b.target),
                                        json::getInt (v, "target_idx", 0));
                // paramIndex only meaningful for TrackPluginParam, but
                // round-trip unconditionally for forward-compat.
                if (json::has (v, "param_idx"))
                    b.paramIndex = jlimit (0, kMaxBindingParamIndex,
                                           json::getInt (v, "param_idx", 0));
                if (json::has (v, "button_mode"))
                    b.buttonMode = (MidiButtonMode) jlimit (0, 1, json::getInt (v, "button_mode", 0));
                if (! readControllerSource (v, b)) continue;
                readPluginBindingParameters (v, b);
                if (! b.isValid())
                    continue;
#if DUSKSTUDIO_HAS_NATIVE_VST3
                if (migrateVst3)
                {
                    const auto index = static_cast<size_t> (b.targetIndex);
                    if (b.target == MidiBindingTarget::TrackPluginParam && ! b.vst3Parameter)
                        b.vst3Parameter = trackVst3Migrations[index];
                    else if (b.target == MidiBindingTarget::AuxPluginParam && ! b.vst3Parameter)
                        b.vst3Parameter = auxVst3Migrations[index];
                    else if (b.target == MidiBindingTarget::TrackPluginParamBank)
                        for (size_t bank = 0; bank < b.vst3BankParameters.size(); ++bank)
                            if (! b.vst3BankParameters[bank])
                                b.vst3BankParameters[bank] = trackVst3Migrations[bank * Session::kBankSize + index];
                }
#endif
                fresh->push_back (std::move (b));
            }
        }
        s.midiBindings.publish (std::move (fresh));
        if (json::has (tport, "oversampling_factor"))
        {
            const int f = json::getInt (tport, "oversampling_factor", 1);
            s.oversamplingFactor.store ((f == 2 || f == 4) ? f : 1, std::memory_order_relaxed);
        }
    }
    // Bulk load wrote solo / armed atoms directly - resync the RT counters
    // so the audio thread's any-X-soloed reads are correct on first callback.
    s.recomputeRtCounters();
    return true;
}

bool SessionSerializer::load (Session& s, const std::filesystem::path& source, SessionLoadError* error,
                              Vst3LoadPolicy vst3)
{
    return load (s, fileFromPath (source), error, vst3);
}

bool SessionSerializer::isFromNewerVersion (const std::filesystem::path& source)
{
    const auto root = nlohmann::json::parse (dusk::fs::loadFileAsString (source), nullptr, false);
    return root.is_object() && json::getInt (root, "version", 1) > kFormatVersion;
}

namespace
{
std::filesystem::path fsPathOf (const String& p) { return std::filesystem::u8path (p.toStdString()); }
std::filesystem::path fsPathOf (const File& f)   { return fsPathOf (f.getFullPathName()); }
void restorePath (File& dst, const std::filesystem::path& p)   { dst = fileFromPath (p); }
void restorePath (String& dst, const std::filesystem::path& p) { dst = String::fromUTF8 (p.u8string().c_str()); }

// Every model path consolidation repoints, in one order, so a revert hands
// each back exactly the value it had.
template <typename Visit>
void forEachConsolidatedPath (Session& s, Visit&& visit)
{
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& track = s.track (t);
        for (auto& r : track.regions)
        {
            visit (r.file);
            if (r.reversedFrom)
            {
                visit (r.reversedFrom->render);
                visit (r.reversedFrom->file);
            }
        }
        for (auto& take : track.takes)
            visit (take.file);
        if (track.frozenAudioPath.isNotEmpty())
        {
            visit (track.frozenAudioPath);
            visit (track.frozenRegion.file);
        }
    }
    visit (s.mastering().sourceFile);
}

// The old folder's tree of that name (midi/, backups/), read whole before the
// save writes anything into the new folder, which can be that tree or inside
// it: nothing the save puts there may be taken for one of the old folder's
// files. A new folder that already existed inside the tree is left out of it.
struct FolderTree
{
    const char* name = nullptr;
    std::vector<std::filesystem::path> folders, files;   // relative to the tree
};

// What the walk does with a link. State follows one that stands for a folder
// of the state tree, down to state/lv2/<slot>/<generation>, and lists those in
// a generation as they are: they lead to the slot's own shared files or to a
// sample library of the user's, which may be gone.
enum class FolderLinks { Ignore, State, Preserve };
constexpr int kGenerationDepth = 3;

bool copyFailed (SessionSerializer::ConsolidationResult& res, const std::filesystem::path& file,
                 const std::filesystem::path& folder)
{
    res.errorMessage = "Could not copy \"" + file.filename().u8string() + "\" to \"" + folder.u8string() + "\"";
    return false;
}

bool listFolderTree (SessionSerializer::ConsolidationResult& res, const std::filesystem::path& oldDir,
                     const std::filesystem::path& newDir, FolderTree& tree,
                     FolderLinks links = FolderLinks::Ignore)
{
    namespace stdfs = std::filesystem;
    const auto oldTree = oldDir / tree.name;
    const auto root = dusk::fs::nativeIOPath (oldTree);
    const auto newRoot = dusk::fs::nativeIOPath (newDir);
    std::error_code ec;
    const bool state = links == FolderLinks::State;
    const auto options = state ? stdfs::directory_options::follow_directory_symlink
                               : stdfs::directory_options::none;
    const auto rootStatus = state ? stdfs::status (root, ec) : stdfs::symlink_status (root, ec);
    if (! stdfs::is_directory (rootStatus)) return true;
    for (stdfs::recursive_directory_iterator it (root, options, ec), end;
         ! ec && it != end; it.increment (ec))
    {
        std::error_code entryError;
        const bool follow = state && it.depth() < kGenerationDepth;
        const auto type = (follow ? it->status (entryError) : it->symlink_status (entryError)).type();
        if (entryError) return copyFailed (res, it->path(), newDir / tree.name);
        if (type == stdfs::file_type::directory)
        {
            std::error_code sameError;
            if (stdfs::equivalent (it->path(), newRoot, sameError))
            {
                it.disable_recursion_pending();
                continue;
            }
            if (follow && it->is_symlink (entryError))
                for (auto parent = it->path().parent_path(); ; parent = parent.parent_path())
                {
                    if (stdfs::equivalent (it->path(), parent, sameError))
                        return copyFailed (res, it->path(), newDir / tree.name);
                    if (parent == root) break;
                }
            tree.folders.push_back (it->path().lexically_relative (root));
        }
        else if (type == stdfs::file_type::regular
                 || (links != FolderLinks::Ignore && type == stdfs::file_type::symlink))
        {
            tree.files.push_back (it->path().lexically_relative (root));
            if (type == stdfs::file_type::symlink) it.disable_recursion_pending();
        }
        else if (links == FolderLinks::Preserve)
            return copyFailed (res, it->path(), newDir / tree.name);
    }
    if (ec) return copyFailed (res, oldTree, newDir);
    return true;
}

// backups/ whole, as every folder of the session's. When it is a link the folder it
// leads to is the user's, who may keep other things there, and only the session's
// backups go along: none from another session's folder, or from a drive that is gone.
bool listBackups (SessionSerializer::ConsolidationResult& res, const std::filesystem::path& oldDir,
                  const std::filesystem::path& newDir, FolderTree& tree)
{
    namespace stdfs = std::filesystem;
    const auto folder = dusk::fs::nativeIOPath (oldDir / tree.name);
    std::error_code ec;
    if (stdfs::is_directory (stdfs::symlink_status (folder, ec))) return listFolderTree (res, oldDir, newDir, tree);
    if (! stdfs::is_directory (folder, ec)) return true;
    for (const auto& backup : sessionbackups::own (oldDir, ec))
        tree.files.push_back (backup.filename());
    return ! ec || copyFailed (res, oldDir / tree.name, newDir);
}

std::set<std::filesystem::path> backupMediaPaths (const std::filesystem::path& oldDir,
                                                 const std::filesystem::path& newDir,
                                                 const FolderTree& backups)
{
    namespace stdfs = std::filesystem;
    std::set<stdfs::path> media;
    auto add = [&] (std::string stored)
    {
        if (stored.empty() || stored.find ('\0') != std::string::npos) return;
        std::replace (stored.begin(), stored.end(), '\\', '/');
        const auto path = stdfs::u8path (stored).lexically_normal();
        const bool absolute = stored.front() == '/' || (stored.size() >= 2 && stored[1] == ':');
        auto relative = path;
        std::error_code ec;
        if (absolute)
        {
            // Moved sessions can recover an old absolute audio path by basename.
            if (path.parent_path().filename() != "audio" || path.filename().empty()) return;
            relative = stdfs::path ("audio") / path.filename();
            if (path.is_absolute() && stdfs::is_regular_file (dusk::fs::nativeIOPath (path), ec)
                && ! stdfs::equivalent (dusk::fs::nativeIOPath (path), dusk::fs::nativeIOPath (oldDir / relative), ec))
                return;
        }
        else
        {
            if (relative.empty() || relative.has_root_path() || *relative.begin() == "..") return;
            if (! stdfs::is_regular_file (dusk::fs::nativeIOPath (oldDir / relative), ec)
                && stored.compare (0, 6, "audio/") == 0)
                relative = stdfs::path ("audio") / relative.filename();
        }
        if (stdfs::is_regular_file (dusk::fs::nativeIOPath (oldDir / relative), ec))
            media.insert (std::move (relative));
    };
    for (const auto& backup : backups.files)
    {
        if (backup.has_parent_path() || ! sessionbackups::isBackupName (backup.u8string())) continue;
        std::error_code ec;
        if (stdfs::symlink_status (dusk::fs::nativeIOPath (newDir / backups.name / backup), ec).type()
                != stdfs::file_type::not_found)
            continue;
        const auto root = json::Json::parse (
            dusk::fs::loadFileAsString (oldDir / backups.name / backup), nullptr, false);
        add (json::getString (json::child (root, "mastering"), "source_file"));
        for (const auto& track : json::array (root, "tracks"))
        {
            add (json::getString (track, "frozen_audio_path"));
            for (const auto& region : json::array (track, "regions"))
            {
                add (json::getString (region, "file"));
                const auto& reversed = json::child (region, "reversed_from");
                add (json::getString (reversed, "render"));
                add (json::getString (reversed, "file"));
                for (const auto& take : json::array (region, "previous_takes"))
                    add (json::getString (take, "file"));
            }
            for (const auto& take : json::array (track, "takes"))
                add (json::getString (take, "file"));
        }
    }
    return media;
}

bool mediaMatches (const std::filesystem::path& source, const std::filesystem::path& target)
{
    std::error_code ec;
    if (! std::filesystem::is_regular_file (std::filesystem::symlink_status (target, ec))) return false;
    if (std::filesystem::equivalent (source, target, ec)) return true;
    std::ifstream a (source, std::ios::binary), b (target, std::ios::binary);
    std::array<char, 32768> x, y;
    while (a && b)
    {
        a.read (x.data(), static_cast<std::streamsize> (x.size()));
        b.read (y.data(), static_cast<std::streamsize> (y.size()));
        if (a.gcount() != b.gcount() || ! std::equal (x.begin(), x.begin() + a.gcount(), y.begin()))
            return false;
        if (a.eof() && b.eof()) return ! a.bad() && ! b.bad();
    }
    return false;
}

using StatePathIdentity = std::array<std::uint64_t, 3>;
std::optional<StatePathIdentity> publishStateLeaf (const std::filesystem::path& staged,
                                                   const std::filesystem::path& target, std::error_code& ec);

std::optional<StatePathIdentity> stageSessionFile (const std::filesystem::path& source,
                                                   const std::filesystem::path& target)
{
    namespace stdfs = std::filesystem;
    const auto input = dusk::fs::nativeIOPath (source);
    const auto parent = target.parent_path();
    std::error_code ec;
    const auto stage = dusk::fs::createUniqueTempDirectory (".dusk-media-", parent);
    if (stage.empty()) return {};
    const auto staged = stage / target.filename();
    const auto temporary = dusk::fs::nativeIOPath (staged);
    std::optional<StatePathIdentity> published;
    if (stdfs::copy_file (input, temporary, ec))
        published = publishStateLeaf (staged, target, ec);
    std::error_code ignored;
    stdfs::remove (temporary, ignored);
    stdfs::remove (dusk::fs::nativeIOPath (stage), ignored);
    return published;
}

bool copySessionFile (SessionSerializer::ConsolidationResult& res, const std::filesystem::path& source,
                      const std::filesystem::path& target)
{
    namespace stdfs = std::filesystem;
    const auto input = dusk::fs::nativeIOPath (source);
    const auto destination = dusk::fs::nativeIOPath (target);
    const auto parent = target.parent_path();
    std::error_code ec;
    if (stdfs::symlink_status (destination, ec).type() != stdfs::file_type::not_found)
        return mediaMatches (input, destination) || copyFailed (res, source, parent);

    stdfs::create_directories (dusk::fs::nativeIOPath (parent), ec);
    if (ec) return copyFailed (res, source, parent);
    const auto identity = stageSessionFile (source, target);
    if (! identity) return copyFailed (res, source, parent);
    res.copiedFiles.emplace (target, *identity);
    return true;
}

// Each listed file copied to the same place under the new folder, each source
// and its copy noted in copied when that is given. A file the new folder
// already has is someone's and is skipped, so a rollback only ever removes
// copies made here. False, with the reason in res, when a copy fails.
template <typename NoteIfAbsent>
bool copyFolderTree (SessionSerializer::ConsolidationResult& res, const std::filesystem::path& oldDir,
                     const std::filesystem::path& newDir, const FolderTree& tree,
                     std::vector<SessionSerializer::ConsolidationResult::CopiedFile>* copied,
                     NoteIfAbsent&& noteIfAbsent)
{
    namespace stdfs = std::filesystem;
    const auto oldTree = oldDir / tree.name;
    const auto newTree = newDir / tree.name;
    for (const auto& folder : tree.folders)
        noteIfAbsent (newTree / folder);
    std::error_code ec;
    for (const auto& relative : tree.files)
    {
        const auto source = oldTree / relative;
        const auto target = newTree / relative;
        if (stdfs::symlink_status (dusk::fs::nativeIOPath (target), ec).type() != stdfs::file_type::not_found)
        {
            if (ec) return copyFailed (res, source, target.parent_path());
            continue;
        }
        const auto copiedCount = res.copiedFiles.size();
        if (! copySessionFile (res, source, target)) return false;
        if (copied != nullptr && res.copiedFiles.size() != copiedCount)
            copied->push_back ({ source, target });
    }
    return true;
}

std::filesystem::path relativeWithin (const std::filesystem::path& path, const std::filesystem::path& root)
{
    if (root.empty()) return {};
    const auto relative = path.lexically_relative (root);
    if (relative.empty() || relative.has_root_path() || *relative.begin() == "..") return {};
    return relative;
}

bool isStateDirectory (const std::filesystem::path& path)
{
    std::error_code ec;
    return std::filesystem::is_directory (std::filesystem::symlink_status (dusk::fs::nativeIOPath (path), ec));
}

bool areStateDirectories (std::filesystem::path root, const std::filesystem::path& relative)
{
    if (! isStateDirectory (root)) return false;
    for (const auto& part : relative)
    {
        root /= part;
        if (! isStateDirectory (root)) return false;
    }
    return true;
}

#if defined (_WIN32)
constexpr DWORD kStateHandleShare = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr DWORD kStateHandleFlags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS;

struct StatePathHandle
{
    explicit StatePathHandle (const std::filesystem::path& path)
        : value (CreateFileW (dusk::fs::nativeIOPath (path).c_str(), 0, kStateHandleShare,
                              nullptr, OPEN_EXISTING, kStateHandleFlags, nullptr)) {}
    explicit StatePathHandle (HANDLE handle) : value (handle) {}
    ~StatePathHandle() { if (value != INVALID_HANDLE_VALUE) CloseHandle (value); }
    StatePathHandle (const StatePathHandle&) = delete;
    StatePathHandle& operator= (const StatePathHandle&) = delete;

    HANDLE value;
};

std::optional<StatePathIdentity> stateHandleIdentity (HANDLE handle)
{
    if (handle == INVALID_HANDLE_VALUE) return {};
    FILE_ID_INFO info {};
    if (GetFileInformationByHandleEx (handle, FileIdInfo, &info, sizeof (info)))
    {
        StatePathIdentity identity { info.VolumeSerialNumber, 0, 0 };
        std::memcpy (identity.data() + 1, info.FileId.Identifier, sizeof (std::uint64_t) * 2);
        return identity;
    }
    const DWORD error = GetLastError();
    if (error != ERROR_INVALID_PARAMETER && error != ERROR_INVALID_FUNCTION && error != ERROR_NOT_SUPPORTED)
        return {};

    BY_HANDLE_FILE_INFORMATION legacy {};
    if (! GetFileInformationByHandle (handle, &legacy)) return {};
    return StatePathIdentity { legacy.dwVolumeSerialNumber, 0,
                               (std::uint64_t (legacy.nFileIndexHigh) << 32) | legacy.nFileIndexLow };
}
#endif

std::optional<StatePathIdentity> statePathIdentity (const std::filesystem::path& path)
{
   #if defined (_WIN32)
    const StatePathHandle handle (path);
    return stateHandleIdentity (handle.value);
   #else
    struct stat info {};
    if (::lstat (dusk::fs::nativeIOPath (path).c_str(), &info) != 0) return {};
    return StatePathIdentity { static_cast<std::uint64_t> (info.st_dev), 0,
                               static_cast<std::uint64_t> (info.st_ino) };
   #endif
}

std::optional<StatePathIdentity> publishStateLeaf (const std::filesystem::path& staged,
                                                   const std::filesystem::path& target, std::error_code& ec)
{
   #if defined (_WIN32)
    const StatePathHandle handle (staged);
    const auto identity = stateHandleIdentity (handle.value);
   #else
    const auto identity = statePathIdentity (staged);
   #endif
    if (! identity || ! dusk::fs::publishNewFile (staged, target, ec)) return {};
   #if defined (_WIN32)
    // FAT IDs identify the directory entry, which can change when the file moves.
    if (const auto published = stateHandleIdentity (handle.value)) return published;

    const StatePathHandle cleanup (ReOpenFile (handle.value, DELETE, kStateHandleShare, kStateHandleFlags));
    if (cleanup.value != INVALID_HANDLE_VALUE)
    {
        FILE_DISPOSITION_INFO disposition { TRUE };
        SetFileInformationByHandle (cleanup.value, FileDispositionInfo, &disposition,
                                    static_cast<DWORD> (sizeof (disposition)));
    }
    return {};
   #else
    return identity;
   #endif
}

struct StateLink
{
    std::filesystem::path value;
    bool materialize = false;
    bool directory = false;
};

std::optional<StateLink> relocatedStateLink (const std::filesystem::path& file, const std::filesystem::path& target,
                                             const std::filesystem::path& stageTree, const std::filesystem::path& newTree,
                                             const std::filesystem::path& ownedSourceState)
{
    namespace stdfs = std::filesystem;
    std::error_code ec;
    const auto link = stdfs::read_symlink (dusk::fs::nativeIOPath (file), ec);
    if (ec) return {};
    const auto raw = link.is_absolute() ? link : file.parent_path() / link;
    // A directory symlink followed by .. goes up from its target, not its name.
    const auto parent = stdfs::weakly_canonical (raw.parent_path(), ec);
    if (ec) return {};
    const auto resolved = (parent / raw.filename()).lexically_normal();
    const auto internal = relativeWithin (resolved, stageTree);
    const bool directory = stdfs::is_directory (dusk::fs::nativeIOPath (resolved), ec);
    if (! internal.empty())
        return StateLink { (newTree / internal).lexically_relative (target.parent_path()), false, directory };
    const bool materialize = ! relativeWithin (resolved, ownedSourceState).empty();
    return StateLink { ! materialize && link.is_absolute() ? link : resolved, materialize, directory };
}

bool makeStateLink (const std::filesystem::path& path, const StateLink& link, std::error_code& ec)
{
    namespace stdfs = std::filesystem;
    if (link.materialize) return stdfs::copy_file (dusk::fs::nativeIOPath (link.value), path, ec);
    if (link.directory) stdfs::create_directory_symlink (link.value, path, ec);
    else stdfs::create_symlink (link.value, path, ec);
    return ! ec;
}

bool prepareStateLink (const std::filesystem::path& staged, const StateLink& link, std::error_code& ec)
{
    const auto temporary = dusk::fs::nativeIOPath (staged);
    return std::filesystem::remove (temporary, ec) && makeStateLink (temporary, link, ec);
}

bool isGone (const std::filesystem::path& path)
{
    std::error_code ec;
    return std::filesystem::status (dusk::fs::nativeIOPath (path), ec).type()
        == std::filesystem::file_type::not_found;
}

bool stageStateTree (SessionSerializer::ConsolidationResult& res, const std::filesystem::path& oldDir,
                     const std::filesystem::path& stage, const FolderTree& tree)
{
    namespace stdfs = std::filesystem;
    const auto oldTree = oldDir / tree.name;
    const auto newTree = stage.parent_path() / tree.name;
    const auto stageTree = stage / tree.name;
    std::error_code ec;
    if (! stdfs::create_directory (dusk::fs::nativeIOPath (stageTree), ec))
        return copyFailed (res, oldTree, newTree.parent_path());
    for (const auto& folder : tree.folders)
        if (! stdfs::create_directory (dusk::fs::nativeIOPath (stageTree / folder), ec))
            return copyFailed (res, oldTree / folder, (newTree / folder).parent_path());
    const auto realTree = stdfs::weakly_canonical (oldTree, ec);
    if (ec) return copyFailed (res, oldTree, newTree.parent_path());
    for (const auto& file : tree.files)
    {
        const auto input = dusk::fs::nativeIOPath (oldTree / file);
        const auto output = dusk::fs::nativeIOPath (stageTree / file);
        if (std::distance (file.begin(), file.end()) > kGenerationDepth
            && stdfs::is_symlink (stdfs::symlink_status (input, ec)))
        {
            // A slot folder that is a link itself has its files elsewhere.
            const auto slot = stdfs::weakly_canonical (oldTree / *file.begin() / *std::next (file.begin()), ec);
            const auto link = relocatedStateLink (oldTree / file, stageTree / file, realTree, stageTree, slot);
            // Where no link can be made, what it leads to goes in, unless that is gone.
            if ((link && makeStateLink (output, *link, ec)) || isGone (input)) continue;
        }
        stdfs::copy (input, output, stdfs::copy_options::recursive, ec);
        if (ec) return copyFailed (res, oldTree / file, (newTree / file).parent_path());
    }
    return true;
}
} // namespace

bool SessionSerializer::publishStateTree (ConsolidationResult& res)
{
    namespace stdfs = std::filesystem;
    auto& transaction = *res.pluginStateStage;
    const auto& stage = transaction.root;
    const auto& newDir = transaction.destination;
    const auto newTree = newDir / "state";
    std::error_code ec;
    const auto stageStatus = stdfs::symlink_status (dusk::fs::nativeIOPath (stage / "state"), ec);
    if (stageStatus.type() == stdfs::file_type::not_found) return true;
    if (! stdfs::is_directory (stageStatus)) return copyFailed (res, stage / "state", newDir);

    FolderTree tree { "state", {}, {} };
    if (! listFolderTree (res, stage, newDir, tree, FolderLinks::Preserve)) return false;
    const auto stageTree = stdfs::weakly_canonical (stage / tree.name, ec);
    if (ec) return copyFailed (res, stage / tree.name, newDir);

    // Plan every link while all of their original targets are still in scratch.
    std::map<stdfs::path, StateLink> links;
    for (const auto& file : tree.files)
    {
        const auto input = stageTree / file;
        const auto status = stdfs::symlink_status (dusk::fs::nativeIOPath (input), ec);
        if (ec) return copyFailed (res, input, (newTree / file).parent_path());
        if (! stdfs::is_symlink (status)) continue;
        auto link = relocatedStateLink (input, newTree / file, stageTree, newTree, transaction.ownedSourceState);
        if (! link) return copyFailed (res, input, (newTree / file).parent_path());
        links.emplace (file, std::move (*link));
    }

    const auto publishDirectory = [&] (stdfs::path relative)
    {
        const auto target = newDir / relative;
        if (! areStateDirectories (newDir, relative.parent_path()))
            return copyFailed (res, target, target.parent_path());
        const auto path = dusk::fs::nativeIOPath (target);
        if (stdfs::create_directory (path, ec))
        {
            const auto identity = statePathIdentity (target);
            if (! identity) return copyFailed (res, target, target.parent_path());
            transaction.createdDirectories.push_back ({ std::move (relative), *identity });
            return true;
        }
        if (transaction.reuseDirectories && ! ec && isStateDirectory (target)) return true;
        return copyFailed (res, target, target.parent_path());
    };

    transaction.createdDirectories.reserve (tree.folders.size() + 1);
    transaction.publishedLeaves.reserve (tree.files.size());
    if (! publishDirectory (newTree.filename())) return false;
    for (const auto& folder : tree.folders)
        if (! publishDirectory (newTree.filename() / folder)) return false;
    for (const auto& file : tree.files)
    {
        auto relative = newTree.filename() / file;
        const auto input = stageTree / file;
        const auto target = newDir / relative;
        if (const auto link = links.find (file); link != links.end())
        {
            // A file of the old session's that was gone already is still missing.
            if (link->second.materialize && isGone (link->second.value)) continue;
            if (! prepareStateLink (input, link->second, ec))
                return copyFailed (res, input, target.parent_path());
        }
        if (! areStateDirectories (newDir, relative.parent_path()))
            return copyFailed (res, input, target.parent_path());
        const auto identity = publishStateLeaf (input, target, ec);
        if (! identity) return copyFailed (res, input, target.parent_path());
        transaction.publishedLeaves.push_back ({ std::move (relative), *identity });
    }
    return true;
}

bool SessionSerializer::SaveAsOutput::prepareStage (std::string& suffix)
{
    const auto parent = path.parent_path();
    if (! stage.empty() || ! isStateDirectory (parent)) return false;
    const auto name = path.filename().u8string();
    std::error_code error;
    if (std::filesystem::symlink_status (dusk::fs::nativeIOPath (parent / (name + suffix)), error).type()
        != std::filesystem::file_type::not_found)
        return false;
    // Keep the whole suffix within the old ".tmp" path budget on Windows.
    // Only use a directory this writer created, even on a name collision.
    for (const char letter : std::string_view ("0123456789abcdefghijklmnopqrstuvwxyz"))
    {
        const auto candidate = parent / (name + "." + letter);
        if (std::filesystem::create_directory (dusk::fs::nativeIOPath (candidate), error))
        {
            stage = candidate;
            break;
        }
        if (error && error != std::errc::file_exists) return false;
    }
    if (stage.empty()) return false;
    stageIdentity = statePathIdentity (stage);
    suffix = stage.filename().u8string().substr (name.size()) + "/p";
    return ownsStage() && statePathIdentity (writerDirectory / stage.filename()) == stageIdentity;
}

bool SessionSerializer::SaveAsOutput::ownsStage() const
{
    return stageIdentity && isStateDirectory (path.parent_path()) && isStateDirectory (stage)
           && statePathIdentity (stage) == stageIdentity;
}

void SessionSerializer::SaveAsOutput::clearStage() const
{
    if (! ownsStage()) return;
    std::error_code ignored;
    std::filesystem::remove (dusk::fs::nativeIOPath (stage / "p"), ignored);
    std::filesystem::remove (dusk::fs::nativeIOPath (stage), ignored);
}

bool SessionSerializer::SaveAsOutput::ownsPath() const
{
    return identity && isStateDirectory (path.parent_path()) && statePathIdentity (path) == identity;
}

bool SessionSerializer::SaveAsOutput::publish()
{
    if (! ownsStage() || statePathIdentity (writerDirectory / stage.filename()) != stageIdentity) return false;
    std::error_code error;
    identity = publishStateLeaf (stage / "p", path, error);
    clearStage();
    stageIdentity.reset();
    return identity.has_value();
}

const std::filesystem::path& SessionSerializer::ConsolidationResult::publicationRoot() const noexcept
{
    // The selected folder may itself be a link. Stay with the directory it
    // pointed at when the save began, even if that link changes later.
    return pluginStateStage && ! pluginStateStage->destination.empty() ? pluginStateStage->destination : destination;
}

SessionSerializer::ConsolidationResult::PluginStateStage::~PluginStateStage()
{
    clear();
}

void SessionSerializer::ConsolidationResult::PluginStateStage::clear()
{
    if (root.empty() || ! isStateDirectory (destination)) return;
    std::error_code ec;
    std::filesystem::remove_all (dusk::fs::nativeIOPath (root), ec);
    if (! ec) root.clear();
}

const std::filesystem::path& SessionSerializer::ConsolidationResult::pluginStateStagingRoot() const noexcept
{
    static const std::filesystem::path empty;
    return pluginStateStage != nullptr ? pluginStateStage->root : empty;
}

bool SessionSerializer::publishPluginState (ConsolidationResult& done)
{
    if (! done.ok) return false;
    if (done.pluginStateStagingRoot().empty()) return true;
    done.ok = publishStateTree (done);
    if (done.ok) done.pluginStateStage->clear();
    return done.ok;
}

void SessionSerializer::discardConsolidatedFiles (const ConsolidationResult& done)
{
    namespace stdfs = std::filesystem;
    std::error_code ignored;
    if (done.pluginStateStage != nullptr)
    {
        auto& stage = *done.pluginStateStage;
        stage.clear();
        const auto removePublished = [&] (const ConsolidationResult::PluginStateStage::PublishedPath& entry)
        {
            if (! areStateDirectories (stage.destination, entry.relative.parent_path())) return;
            const auto path = stage.destination / entry.relative;
            if (statePathIdentity (path) == entry.identity)
                stdfs::remove (dusk::fs::nativeIOPath (path), ignored);
        };
        for (const auto& file : stage.publishedLeaves) removePublished (file);
        for (auto it = stage.createdDirectories.rbegin(); it != stage.createdDirectories.rend(); ++it)
            removePublished (*it);
    }
    // Another writer may have claimed the name or redirected a whole folder
    // after publication. The latter can still lead to the very same file.
    const auto& root = done.publicationRoot();
    for (const auto& [file, identity] : done.copiedFiles)
    {
        const auto relative = relativeWithin (file, done.destination);
        if (relative.empty() || ! areStateDirectories (root, relative.parent_path())) continue;
        const auto path = root / relative;
        if (statePathIdentity (path) == identity)
            stdfs::remove (dusk::fs::nativeIOPath (path), ignored);
    }
    for (const auto* output : { &done.notepadFile, &done.sessionFile })
    {
        output->clearStage();
        if (output->ownsPath())
            stdfs::remove (dusk::fs::nativeIOPath (output->path), ignored);
    }

    // Another writer can put a file here between planning and publication.
    for (auto it = done.newDirectories.rbegin(); it != done.newDirectories.rend(); ++it)
    {
        const auto relative = relativeWithin (*it, done.destination);
        if (! relative.empty() && ! areStateDirectories (root, relative.parent_path())) continue;
        const auto path = dusk::fs::nativeIOPath (relative.empty() ? *it : relative == "." ? root : root / relative);
        if (stdfs::is_directory (stdfs::symlink_status (path, ignored)))
            stdfs::remove (path, ignored);
    }
}

SessionSerializer::ConsolidationResult
SessionSerializer::consolidateInto (Session& s, const juce::File& newSessionDir,
                                    bool ownsOldFolder, const std::filesystem::path& midiSourceFolder,
                                    const std::filesystem::path& journalSourceFolder,
                                    PluginStatePublication statePublication)
{
    namespace stdfs = std::filesystem;
    ConsolidationResult res;
    const auto oldDir = s.getSessionDirectory();
    if (newSessionDir == juce::File()) return res;
    // The session's own folder spelled another way (a link, a bind mount):
    // copying a file onto itself deletes it before the copy.
    const auto newPath = std::filesystem::u8path (newSessionDir.getFullPathName().toStdString());
    res.destination = newPath;
    const auto oldPath = std::filesystem::u8path (oldDir.getFullPathName().toStdString());
    std::error_code sameDirError;
    const bool sameDirectory = newSessionDir == oldDir
        || (! oldPath.empty() && std::filesystem::equivalent (newPath, oldPath, sameDirError));

    const auto isMissing = [] (const stdfs::path& p)
    {
        std::error_code ec;
        return stdfs::symlink_status (dusk::fs::nativeIOPath (p), ec).type() == stdfs::file_type::not_found;
    };
    auto noteIfAbsent = [&res, &isMissing] (const stdfs::path& p)
    {
        if (isMissing (p)
            && std::find (res.newDirectories.begin(), res.newDirectories.end(), p) == res.newDirectories.end())
            res.newDirectories.push_back (p);
    };
    const auto midiSource = ! midiSourceFolder.empty() ? midiSourceFolder
                                                     : ownsOldFolder ? oldPath : std::filesystem::path {};
    std::error_code sameJournalError;
    const bool carriesJournal = ! journalSourceFolder.empty() && journalSourceFolder != midiSource
        && ! std::filesystem::equivalent (journalSourceFolder, midiSource, sameJournalError);
    FolderTree journalTree { "midi", {}, {} };
    if (carriesJournal && ! listFolderTree (res, journalSourceFolder, newPath, journalTree))
    {
        res.ok = false;
        return res;
    }
    if (sameDirectory)
    {
        if (carriesJournal)
        {
            noteIfAbsent (newPath / "midi");
            if (! copyFolderTree (res, journalSourceFolder, newPath, journalTree, &res.copiedMidiFiles, noteIfAbsent))
            {
                discardConsolidatedFiles (res);
                res.ok = false;
            }
        }
        res.filesCopied = (int) res.copiedFiles.size();
        return res;
    }

    auto noteMissingDirs = [&noteIfAbsent] (const stdfs::path& dir)
    {
        std::vector<stdfs::path> missing;
        std::error_code ec;
        for (auto d = dir; d != d.parent_path() && ! stdfs::exists (dusk::fs::nativeIOPath (d), ec);
             d = d.parent_path())
            missing.push_back (d);
        std::for_each (missing.rbegin(), missing.rend(), noteIfAbsent);
    };
    noteMissingDirs (newPath);
    for (const char* name : { "audio", "midi", "backups" })
        noteIfAbsent (newPath / name);
    const auto stateDirectory = newPath / "state";
    const bool deferState = statePublication == PluginStatePublication::Deferred;

    FolderTree midiTree { "midi", {}, {} }, backupsTree { "backups", {}, {} };
    const bool carriesMidi = ! midiSource.empty();
    const bool carriesBackups = ownsOldFolder && ! oldPath.empty();
    if ((carriesMidi && ! listFolderTree (res, midiSource, newPath, midiTree))
        || (carriesBackups && ! listBackups (res, oldPath, newPath, backupsTree)))
    {
        res.ok = false;
        return res;
    }

    // Carried state paths are relative to cur/. A deferred save needs a
    // writable copy of those generations before it captures new state.
    const auto oldStateDirectory = oldPath / "state";
    std::error_code stateStatusError;
    const bool carriesState = carriesBackups
        && stdfs::is_directory (dusk::fs::nativeIOPath (oldStateDirectory), stateStatusError);
    if (carriesState && ! deferState && ! isMissing (stateDirectory))
    {
        res.ok = false;
        res.errorMessage = "The folder already has a plugin state folder at \""
                         + stateDirectory.u8string() + "\"";
        return res;
    }
    FolderTree stateTree { "state", {}, {} };
    if (carriesState && ! listFolderTree (res, oldPath, newPath, stateTree, FolderLinks::State))
    {
        res.ok = false;
        return res;
    }
    if (carriesState || deferState)
    {
        res.pluginStateStage = std::make_unique<ConsolidationResult::PluginStateStage>();
        auto& stage = *res.pluginStateStage;
        stage.reuseDirectories = deferState;
        if (carriesState)
        {
            stage.ownedSourceState = stdfs::weakly_canonical (oldStateDirectory, stateStatusError);
            if (stateStatusError) stage.ownedSourceState = oldStateDirectory.lexically_normal();
        }
        std::error_code ec;
        stdfs::create_directories (dusk::fs::nativeIOPath (newPath), ec);
        if (! ec) stage.destination = stdfs::weakly_canonical (dusk::fs::nativeIOPath (newPath), ec);
        if (! ec) stage.root = dusk::fs::createUniqueTempDirectory (".dusk-state-", stage.destination);
        if (stage.root.empty())
        {
            copyFailed (res, stateDirectory, newPath);
            discardConsolidatedFiles (res);
            res.ok = false;
            return res;
        }
        if ((carriesState && ! stageStateTree (res, oldPath, stage.root, stateTree))
            || (! deferState && ! publishPluginState (res)))
        {
            discardConsolidatedFiles (res);
            res.ok = false;
            return res;
        }
    }

    res.notepadFile.writerDirectory = res.sessionFile.writerDirectory = newPath;
    res.notepadFile.path = res.publicationRoot() / "notepad.md";
    res.sessionFile.path = res.publicationRoot() / "session.json";

    std::map<stdfs::path, stdfs::path> remap;
    // Copy backup media first. The JSON gets copied verbatim, so its relative
    // names must already be taken when planning new filenames.
    for (const auto& relative : backupMediaPaths (oldPath, newPath, backupsTree))
    {
        const auto source = oldPath / relative;
        const auto target = newPath / relative;
        noteMissingDirs (target.parent_path());
        if (! copySessionFile (res, source, target))
        {
            discardConsolidatedFiles (res);
            res.ok = false;
            return res;
        }
        remap.emplace (source, target);
    }

    // Plan current media. Session-local files keep their relative subpaths.
    // External files go in audio/, with a numeric suffix on collisions.
    std::set<stdfs::path> plannedTargets;
    auto plan = [&] (const juce::File& f)
    {
        if (f == juce::File()) return;
        const auto key = f.getFullPathName();
        const auto source = fsPathOf (key);
        if (remap.count (source) != 0) return;
        if (! f.existsAsFile())
        {
            if (std::find (res.missingSources.begin(), res.missingSources.end(), key)
                    == res.missingSources.end())
                res.missingSources.push_back (key);
            return;
        }

        // Both branches go through the same collision suffixing: a flattened
        // external can claim a name a later session-local file also maps to
        // (external loop.wav planned before audio/loop.wav), so the
        // preserve-relative branch is not collision-free either.
        juce::File target = (oldDir != juce::File() && f.isAChildOf (oldDir))
            ? newSessionDir.getChildFile (f.getRelativePathFrom (oldDir))
            : newSessionDir.getChildFile ("audio").getChildFile (f.getFileName());
        const auto targetDir = target.getParentDirectory();
        // A file already in the destination is someone's, so it is never
        // written over, and rollback can only ever delete copies made here.
        for (int n = 2; plannedTargets.count (fsPathOf (target)) != 0 || target.exists(); ++n)
            target = targetDir.getChildFile (f.getFileNameWithoutExtension()
                                              + "_" + juce::String (n)
                                              + f.getFileExtension());
        const auto destination = fsPathOf (target);
        plannedTargets.insert (destination);
        remap.emplace (source, destination);
    };

    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& track = s.track (t);
        for (auto& r : track.regions)
        {
            plan (r.file);
            // What a reverse would go back to is not audio the session plays, so a
            // missing one is not reported; one that is there goes along.
            if (r.reversedFrom)
                for (const auto& kept : { r.reversedFrom->render, r.reversedFrom->file })
                    if (kept.existsAsFile())
                        plan (kept);
        }
        for (auto& take : track.takes)
            plan (take.file);
        if (track.frozenAudioPath.isNotEmpty())
            plan (juce::File (track.frozenAudioPath));
    }
    // Session-local mastering source moves with the session; a genuinely
    // external one (a mix from elsewhere on disk) stays where the user put it.
    if (auto& src = s.mastering().sourceFile;
        src != juce::File() && oldDir != juce::File() && src.isAChildOf (oldDir))
        plan (src);

    // Copy the remaining files before touching the model.
    for (const auto& [srcPath, target] : remap)
    {
        if (plannedTargets.count (target) == 0) continue;
        noteMissingDirs (target.parent_path());
        if (! copySessionFile (res, srcPath, target))
        {
            discardConsolidatedFiles (res);
            res.ok = false;
            return res;
        }
    }
    if ((carriesMidi && ! copyFolderTree (res, midiSource, newPath, midiTree, &res.copiedMidiFiles, noteIfAbsent))
        || (carriesJournal && ! copyFolderTree (res, journalSourceFolder, newPath, journalTree, &res.copiedMidiFiles, noteIfAbsent))
        || (carriesBackups && ! copyFolderTree (res, oldPath, newPath, backupsTree, nullptr, noteIfAbsent)))
    {
        discardConsolidatedFiles (res);
        res.ok = false;
        return res;
    }
    res.filesCopied = (int) res.copiedFiles.size();

    if (deferState)
    {
        auto& before = res.pluginStateStage->lv2ModelBefore;
        before.reserve (Session::kNumTracks + Session::kNumAuxLanes * AuxLaneParams::kMaxLanePlugins);
        for (int track = 0; track < Session::kNumTracks; ++track)
            before.push_back (lv2ModelFields (s.track (track)));
        for (int lane = 0; lane < Session::kNumAuxLanes; ++lane)
            for (std::size_t slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
                before.push_back (lv2ModelFields (s.auxLane (lane), slot));
    }

    forEachConsolidatedPath (s, [&] (auto& p)
    {
        res.pathsBefore.push_back (fsPathOf (p));
        if (const auto it = remap.find (res.pathsBefore.back()); it != remap.end())
            restorePath (p, it->second);
    });

    return res;
}

void SessionSerializer::revertConsolidation (Session& s, const ConsolidationResult& done)
{
    size_t next = 0;
    forEachConsolidatedPath (s, [&] (auto& p)
    {
        if (next < done.pathsBefore.size())
            restorePath (p, done.pathsBefore[next++]);
    });
    if (done.pluginStateStage != nullptr && ! done.pluginStateStage->lv2ModelBefore.empty())
    {
        const auto& before = done.pluginStateStage->lv2ModelBefore;
        next = 0;
        for (int track = 0; track < Session::kNumTracks; ++track)
            restoreLv2ModelFields (s.track (track), before[next++]);
        for (int lane = 0; lane < Session::kNumAuxLanes; ++lane)
            for (std::size_t slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
                restoreLv2ModelFields (s.auxLane (lane), slot, before[next++]);
    }
    discardConsolidatedFiles (done);
}

void SessionSerializer::removeCopiedMidiSources (const ConsolidationResult& done,
                                                 const std::filesystem::path& oldSessionDir)
{
    namespace stdfs = std::filesystem;
    std::error_code ignored;
    std::map<stdfs::path, bool> folderLasts;
    const auto lasts = [&folderLasts] (const stdfs::path& folder)
    {
        const auto [entry, unsynced] = folderLasts.try_emplace (folder, false);
        if (unsynced)
        {
            std::error_code error;
            entry->second = dusk::fs::syncFolder (folder, error);
        }
        return entry->second;
    };
    if (oldSessionDir.empty()) return;
    for (const auto& [source, copy] : done.copiedMidiFiles)
    {
        const auto relative = source.lexically_relative (oldSessionDir);
        if (relative.empty() || relative.is_absolute() || *relative.begin() != "midi") continue;
        const auto published = done.copiedFiles.find (copy);
        if (published == done.copiedFiles.end()
            || relativeWithin (copy, done.destination) != relative
            || ! areStateDirectories (done.publicationRoot(), relative.parent_path())
            || ! areStateDirectories (oldSessionDir, relative.parent_path())) continue;
        // A source goes only once a power loss could no longer take its copy
        // back: the copy's bytes, and its name in each folder below the new
        // session folder, which the session.json write has synced.
        std::error_code error;
        bool lasting = dusk::fs::syncFile (copy, error);
        auto folder = copy.parent_path();
        for (auto rest = relative.parent_path(); lasting && ! rest.empty();
             rest = rest.parent_path(), folder = folder.parent_path())
            lasting = lasts (folder);
        if (lasting && mediaMatches (source, copy) && statePathIdentity (copy) == published->second
            && stdfs::is_regular_file (stdfs::symlink_status (dusk::fs::nativeIOPath (source), ignored)))
            stdfs::remove (dusk::fs::nativeIOPath (source), ignored);
    }
    const auto midi = oldSessionDir / "midi";
    for (const auto& folder : { midi / "takes", midi / "tracks", midi / "recording", midi })
    {
        const auto native = dusk::fs::nativeIOPath (folder);
        if (stdfs::symlink_status (native, ignored).type() == stdfs::file_type::directory
            && stdfs::is_empty (native, ignored))
            stdfs::remove (native, ignored);
    }
}
} // namespace duskstudio
