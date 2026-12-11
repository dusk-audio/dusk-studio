#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "TestTempDirectory.h"
#include "foundation/Json.h"
#include "session/Session.h"
#include "session/SessionSerializer.h"

#include <algorithm>
#include <fstream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace duskstudio;
using Catch::Matchers::WithinAbs;
using Json = dusk::json::Json;

namespace
{
struct Number
{
    std::string path;
    std::atomic<float>* value;
    float initial, low, high;
};

struct Toggle
{
    std::string path;
    std::atomic<bool>* value;
    bool initial = false;
};

// Every parameter a stage's comp object stores, at its spec default and range.
void addComp (std::vector<Number>& numbers, CompParams& comp, CompStage stage, const std::string& at)
{
    for (const auto id : compStageParams (stage))
    {
        const auto& spec = compParamSpec (id);
        numbers.push_back ({ at + "/comp/" + spec.symbol, &comp.atom (id),
                             spec.hostDefault, spec.hostMin, spec.hostMax });
    }
}

void load (Session& session, const Json& document)
{
    test::TempDirectory dir ("dusk-appendix-");
    const auto file = dir.path() / "session.json";
    {
        std::ofstream stream (file);
        stream << document.dump();
        REQUIRE (stream.good());
    }
    REQUIRE (SessionSerializer::load (session, file));
}

void checkParameters (Session& session, const std::vector<Number>& numbers,
                      const std::vector<Toggle>& toggles)
{
    for (const auto& p : numbers)
    {
        CAPTURE (p.path);
        CHECK_THAT (p.value->load(), WithinAbs (p.initial, 1e-6));
    }
    for (const auto& p : toggles)
    {
        CAPTURE (p.path);
        CHECK (p.value->load() == p.initial);
    }

    // Independent values from Appendix A; both valid endpoints must survive
    // load, and corrupt values must stop at the same bounds.
    for (int pass = 0; pass < 4; ++pass)
    {
        const bool upper = pass % 2 != 0;
        auto document = Json::parse (SessionSerializer::serialize (session).toStdString());
        for (const auto& p : numbers)
            document[Json::json_pointer (p.path)] = pass < 2 ? (upper ? p.high : p.low)
                                                            : (upper ? 1e20f : -1e20f);
        for (const auto& p : toggles)
            document[Json::json_pointer (p.path)] = upper;
        load (session, document);
        for (const auto& p : numbers)
        {
            CAPTURE (p.path, pass);
            CHECK_THAT (p.value->load(), WithinAbs (upper ? p.high : p.low, 1e-6));
        }
        for (const auto& p : toggles)
        {
            CAPTURE (p.path, pass);
            CHECK (p.value->load() == upper);
        }
    }
}
}

TEST_CASE ("Appendix A: channel defaults and load ranges", "[session][appendix]")
{
    Session session;
    auto& p = session.track (0).strip;
    CHECK_FALSE (p.eqBlackMode.load());
    CHECK (p.compMode.load() == 0);
    CHECK_THAT (p.comp.get (CompParamId::FetRatio), WithinAbs (0.0f, 1e-6));
    for (size_t i = 0; i < 4; ++i)
    {
        CHECK_FALSE (p.busAssign[i].load());
        CHECK_FALSE (p.auxSendPreFader[i].load());
        CHECK_THAT (p.auxSendDb[i].load(), WithinAbs (-100, 1e-6));
    }
    std::vector<Number> numbers {
        { "/tracks/0/fader_db", &p.faderDb, 0, -100, 12 },
        { "/tracks/0/pan", &p.pan, 0, -1, 1 },
        { "/tracks/0/hpf/freq", &p.hpfFreq, 20, 20, 320 },
        { "/tracks/0/lpf/freq", &p.lpfFreq, 20000, 3000, 20000 },
        { "/tracks/0/eq/lf/freq", &p.lfFreq, 200, 30, 450 },
        { "/tracks/0/eq/lf/gain", &p.lfGainDb, 0, -15, 15 },
        { "/tracks/0/eq/lm/freq", &p.lmFreq, 1000, 200, 2500 },
        { "/tracks/0/eq/lm/gain", &p.lmGainDb, 0, -15, 15 },
        { "/tracks/0/eq/lm/q", &p.lmQ, 0.7f, 0.4f, 4 },
        { "/tracks/0/eq/hm/freq", &p.hmFreq, 3000, 600, 7000 },
        { "/tracks/0/eq/hm/gain", &p.hmGainDb, 0, -15, 15 },
        { "/tracks/0/eq/hm/q", &p.hmQ, 0.7f, 0.4f, 4 },
        { "/tracks/0/eq/hf/freq", &p.hfFreq, 8000, 1500, 16000 },
        { "/tracks/0/eq/hf/gain", &p.hfGainDb, 0, -15, 15 },
        { "/tracks/0/gate/threshold_db", &p.gateThresholdDb, -40, -80, 0 },
        { "/tracks/0/gate/attack_ms", &p.gateAttackMs, 1, 0.1f, 100 },
        { "/tracks/0/gate/release_ms", &p.gateReleaseMs, 150, 10, 2000 },
    };
    addComp (numbers, p.comp, CompStage::Strip, "/tracks/0");
    checkParameters (session, numbers, {
        { "/tracks/0/mute", &p.mute }, { "/tracks/0/solo", &p.solo },
        { "/tracks/0/phase_invert", &p.phaseInvert },
        { "/tracks/0/gate/enabled", &p.gateEnabled },
        { "/tracks/0/hpf/enabled", &p.hpfEnabled },
        { "/tracks/0/lpf/enabled", &p.lpfEnabled },
        { "/tracks/0/eq/enabled", &p.eqEnabled },
        { "/tracks/0/comp/enabled", &p.compEnabled },
        { "/tracks/0/comp/mode_picked", &p.compModePicked },
    });
    // Appendix A's knob ranges load as written. Ten hertz past a knob's end
    // loads as written where a converted older session can play there, the
    // HPF's top, and stops at the knob's end where none can.
    struct KnobRange
    {
        const char* path;
        std::atomic<float>* value;
        float low, high, belowLoads, aboveLoads;
    };
    const KnobRange knobs[] {
        { "/tracks/0/hpf/freq",   &p.hpfFreq,   20,   300,   20,   310 },
        { "/tracks/0/lpf/freq",   &p.lpfFreq, 3000, 20000, 3000, 20000 },
        { "/tracks/0/eq/lf/freq", &p.lfFreq,    30,   450,   30,   450 },
        { "/tracks/0/eq/lm/freq", &p.lmFreq,   200,  2500,  200,  2500 },
        { "/tracks/0/eq/hm/freq", &p.hmFreq,   600,  7000,  600,  7000 },
        { "/tracks/0/eq/hf/freq", &p.hfFreq,  1500, 16000, 1500, 16000 },
    };
    for (const float past : { 0.0f, 10.0f })
    {
        for (const bool upper : { false, true })
        {
            auto document = Json::parse (SessionSerializer::serialize (session).toStdString());
            for (const auto& k : knobs)
                document[Json::json_pointer (k.path)] = upper ? k.high + past : k.low - past;
            load (session, document);
            for (const auto& k : knobs)
            {
                CAPTURE (k.path, past, upper);
                const float loads = past == 0.0f ? (upper ? k.high : k.low)
                                                 : (upper ? k.aboveLoads : k.belowLoads);
                CHECK_THAT (k.value->load(), WithinAbs (loads, 1e-6));
            }
        }
    }

    for (int choice = 0; choice < 5; ++choice)
    {
        auto document = Json::parse (SessionSerializer::serialize (session).toStdString());
        document["tracks"][0]["eq"]["type"] = choice % 2 ? "black" : "brown";
        document["tracks"][0]["comp"]["mode"] = choice % 3;
        document["tracks"][0]["comp"]["fet_ratio"] = choice;
        load (session, document);
        CHECK (p.eqBlackMode.load() == (choice % 2 != 0));
        CHECK (p.compMode.load() == choice % 3);
        CHECK_THAT (p.comp.get (CompParamId::FetRatio), WithinAbs ((float) choice, 1e-6));
    }
    for (float send : { -100.0f, -60.0f, -59.9f, 6.0f, 100.0f })
    {
        auto document = Json::parse (SessionSerializer::serialize (session).toStdString());
        for (size_t i = 0; i < 4; ++i)
        {
            document["tracks"][0]["aux_send_db"][i] = send;
            document["tracks"][0]["aux_send_pre_fader"][i] = send > 0;
            document["tracks"][0]["bus_assign"][i] = send > 0;
        }
        load (session, document);
        for (size_t i = 0; i < 4; ++i)
        {
            CAPTURE (i, send);
            CHECK_THAT (p.auxSendDb[i].load(),
                        WithinAbs (send <= -60 ? -100 : std::min (send, 6.0f), 1e-6));
            CHECK (p.auxSendPreFader[i].load() == (send > 0));
            CHECK (p.busAssign[i].load() == (send > 0));
        }
    }
}

TEST_CASE ("Appendix A: bus defaults and load ranges", "[session][appendix]")
{
    Session session;
    auto& p = session.bus (0).strip;
    std::vector<Number> numbers {
        { "/buses/0/fader_db", &p.faderDb, 0, -100, 12 },
        { "/buses/0/pan", &p.pan, 0, -1, 1 },
        { "/buses/0/eq_lf_db", &p.eqLfGainDb, 0, -9, 9 },
        { "/buses/0/eq_mid_db", &p.eqMidGainDb, 0, -9, 9 },
        { "/buses/0/eq_hf_db", &p.eqHfGainDb, 0, -9, 9 },
        { "/buses/0/hpf_freq", &p.hpfFreq, 20, 20, 3000 },
    };
    addComp (numbers, p.comp, CompStage::Bus, "/buses/0");
    checkParameters (session, numbers, {
        { "/buses/0/mute", &p.mute }, { "/buses/0/solo", &p.solo },
        { "/buses/0/eq_enabled", &p.eqEnabled },
        { "/buses/0/hpf_enabled", &p.hpfEnabled },
        { "/buses/0/comp/enabled", &p.compEnabled },
    });
}

TEST_CASE ("Appendix A: aux return defaults and load ranges", "[session][appendix]")
{
    Session session;
    auto& p = session.auxLane (0).params;
    checkParameters (session, {
        { "/aux_lanes/0/return_level_db", &p.returnLevelDb, 0, -100, 12 },
    }, { { "/aux_lanes/0/mute", &p.mute } });
}

TEST_CASE ("Appendix A: master defaults and load ranges", "[session][appendix]")
{
    Session session;
    auto& p = session.master();
    std::vector<Number> numbers {
        { "/master/fader_db", &p.faderDb, 0, -100, 12 },
        { "/master/eq_lf_boost", &p.eqLfBoost, 0, 0, 10 },
        { "/master/eq_lf_atten", &p.eqLfAtten, 0, 0, 10 },
        { "/master/eq_lf_freq", &p.eqLfFreq, 60, 20, 100 },
        { "/master/eq_hf_boost", &p.eqHfBoost, 0, 0, 10 },
        { "/master/eq_hf_boost_freq", &p.eqHfBoostFreq, 8000, 3000, 16000 },
        { "/master/eq_hf_boost_bandwidth", &p.eqHfBoostBandwidth, 0.5f, 0, 10 },
        { "/master/eq_hf_atten", &p.eqHfAtten, 0, 0, 10 },
        { "/master/eq_hf_atten_freq", &p.eqHfAttenFreq, 10000, 5000, 20000 },
        { "/master/eq_mid/low_freq", &p.eqMidLowFreq, 500, 200, 1000 },
        { "/master/eq_mid/low_peak", &p.eqMidLowPeak, 0, 0, 10 },
        { "/master/eq_mid/dip_freq", &p.eqMidDipFreq, 700, 200, 7000 },
        { "/master/eq_mid/dip", &p.eqMidDip, 0, 0, 10 },
        { "/master/eq_mid/high_freq", &p.eqMidHighFreq, 3000, 1500, 5000 },
        { "/master/eq_mid/high_peak", &p.eqMidHighPeak, 0, 0, 10 },
    };
    addComp (numbers, p.comp, CompStage::Bus, "/master");
    checkParameters (session, numbers, {
        { "/master/tape_enabled", &p.tapeEnabled },
        { "/master/eq_enabled", &p.eqEnabled },
        { "/master/eq_mid/enabled", &p.eqMidEnabled },
        { "/master/eq_mid/in", &p.eqMidIn, true },
        { "/master/comp/enabled", &p.compEnabled },
        { "/master/mono_sum", &p.monoSum },
    });
    for (const auto& choice : std::vector<std::pair<const char*, std::vector<float>>> {
             { "eq_lf_freq", { 20, 30, 60, 100 } },
             { "eq_hf_boost_freq", { 3000, 4000, 5000, 8000, 10000, 12000, 16000 } },
             { "eq_hf_atten_freq", { 5000, 10000, 20000 } } })
        for (float value : choice.second)
        {
            CAPTURE (choice.first, value);
            auto document = Json::parse (SessionSerializer::serialize (session).toStdString());
            document["master"][choice.first] = value;
            load (session, document);
            const auto saved = Json::parse (SessionSerializer::serialize (session).toStdString());
            CHECK_THAT (saved["master"][choice.first].get<float>(), WithinAbs (value, 1e-6));
        }

    auto legacy = Json::parse (SessionSerializer::serialize (session).toStdString());
    legacy["master"].erase ("eq_mid");
    p.eqMidIn.store (false);
    load (session, legacy);
    CHECK_FALSE (p.eqMidEnabled.load());
    CHECK (p.eqMidIn.load());
    CHECK_THAT (p.eqMidLowFreq.load(), WithinAbs (500.0f, 1e-6));
    CHECK_THAT (p.eqMidLowPeak.load(), WithinAbs (0.0f, 1e-6));
    CHECK_THAT (p.eqMidDipFreq.load(), WithinAbs (700.0f, 1e-6));
    CHECK_THAT (p.eqMidDip.load(), WithinAbs (0.0f, 1e-6));
    CHECK_THAT (p.eqMidHighFreq.load(), WithinAbs (3000.0f, 1e-6));
    CHECK_THAT (p.eqMidHighPeak.load(), WithinAbs (0.0f, 1e-6));
}

TEST_CASE ("Appendix A: mastering defaults and load ranges", "[session][appendix]")
{
    Session session;
    auto& p = session.mastering();
    CHECK (p.phase.bands.load() == 16);
    std::vector<Number> numbers {
        { "/mastering/eq_band_0_freq", &p.eqBandFreq[0], 50, 20, 400 },
        { "/mastering/eq_band_1_freq", &p.eqBandFreq[1], 250, 60, 1500 },
        { "/mastering/eq_band_2_freq", &p.eqBandFreq[2], 1000, 200, 6000 },
        { "/mastering/eq_band_3_freq", &p.eqBandFreq[3], 4000, 800, 12000 },
        { "/mastering/eq_band_4_freq", &p.eqBandFreq[4], 12000, 2000, 20000 },
        { "/mastering/eq_band_0_gain_db", &p.eqBandGainDb[0], 0, -12, 12 },
        { "/mastering/eq_band_1_gain_db", &p.eqBandGainDb[1], 0, -12, 12 },
        { "/mastering/eq_band_2_gain_db", &p.eqBandGainDb[2], 0, -12, 12 },
        { "/mastering/eq_band_3_gain_db", &p.eqBandGainDb[3], 0, -12, 12 },
        { "/mastering/eq_band_4_gain_db", &p.eqBandGainDb[4], 0, -12, 12 },
        { "/mastering/eq_band_1_q", &p.eqBandQ[1], 1, 0.3f, 6 },
        { "/mastering/eq_band_2_q", &p.eqBandQ[2], 1, 0.3f, 6 },
        { "/mastering/eq_band_3_q", &p.eqBandQ[3], 1, 0.3f, 6 },
        { "/mastering/limiter_ceiling_db", &p.limiterCeilingDb, -0.3f, -12, 0 },
        { "/mastering/limiter_drive_db", &p.limiterDriveDb, 0, 0, 20 },
        { "/mastering/limiter_release_ms", &p.limiterReleaseMs, 100, 10, 1000 },
        { "/mastering/phase_q", &p.phase.q, 2, 0.25f, 8 },
        { "/mastering/phase_averaging_ms", &p.phase.averagingMs, 500, 50, 5000 },
    };
    addComp (numbers, p.comp, CompStage::Multiband, "/mastering");
    checkParameters (session, numbers, {
        { "/mastering/eq_enabled", &p.eqEnabled },
        { "/mastering/comp/enabled", &p.compEnabled },
        { "/mastering/limiter_enabled", &p.limiterEnabled, true },
        { "/mastering/phase_enabled", &p.phase.enabled, true },
    });

    for (const auto& entry : std::vector<std::pair<Json, int>> {
             { 4, 4 }, { 64, 64 }, { 23, 23 }, { -100, 4 }, { 1000, 64 },
             { "invalid", 16 }, { nullptr, 16 } })
    {
        auto document = Json::parse (SessionSerializer::serialize (session).toStdString());
        document["mastering"]["phase_bands"] = entry.first;
        load (session, document);
        CHECK (p.phase.bands.load() == entry.second);
        const auto saved = Json::parse (SessionSerializer::serialize (session).toStdString());
        CHECK (saved["mastering"]["phase_bands"] == entry.second);
    }
    auto document = Json::parse (SessionSerializer::serialize (session).toStdString());
    document["mastering"]["phase_q"] = "invalid";
    document["mastering"]["phase_averaging_ms"] = nullptr;
    load (session, document);
    CHECK_THAT (p.phase.q.load(), WithinAbs (2.0f, 1e-6));
    CHECK_THAT (p.phase.averagingMs.load(), WithinAbs (500.0f, 1e-6));
    const auto saved = Json::parse (SessionSerializer::serialize (session).toStdString());
    CHECK_THAT (saved["mastering"]["phase_q"].get<float>(), WithinAbs (2.0f, 1e-6));
    CHECK_THAT (saved["mastering"]["phase_averaging_ms"].get<float>(), WithinAbs (500.0f, 1e-6));

    p.phase.bands.store (31);
    p.phase.q.store (1.25f);
    p.phase.averagingMs.store (2250.0f);
    Session restored;
    load (restored, Json::parse (SessionSerializer::serialize (session).toStdString()));
    CHECK (restored.mastering().phase.bands.load() == 31);
    CHECK_THAT (restored.mastering().phase.q.load(), WithinAbs (1.25f, 1e-6));
    CHECK_THAT (restored.mastering().phase.averagingMs.load(), WithinAbs (2250.0f, 1e-6));

    p.phase.bands.store (1000);
    p.phase.q.store (std::numeric_limits<float>::quiet_NaN());
    p.phase.averagingMs.store (std::numeric_limits<float>::infinity());
    const auto sanitized = Json::parse (SessionSerializer::serialize (session).toStdString());
    CHECK (sanitized["mastering"]["phase_bands"] == 64);
    CHECK_THAT (sanitized["mastering"]["phase_q"].get<float>(), WithinAbs (2.0f, 1e-6));
    CHECK_THAT (sanitized["mastering"]["phase_averaging_ms"].get<float>(), WithinAbs (500.0f, 1e-6));
}
