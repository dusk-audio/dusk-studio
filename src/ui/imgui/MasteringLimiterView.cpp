#include "MasteringLimiterView.h"
#include "PanelControls.h"
#include "ScenarioControlMap.h"
#include "../../dsp/BrickwallLimiter.h"
#include "../../session/Session.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;

using Box = ScenarioControlMap::Box;
constexpr auto kRelaxed = std::memory_order_relaxed;
constexpr float kMeterFloor = -36.0f;
constexpr float kGrRange = 24.0f;
constexpr int kSegmentsPerDb = 2;
constexpr float kHeaderH = 22.0f;
constexpr ImU32 kPanel = IM_COL32 (32, 32, 42, 255);
constexpr ImU32 kBezel = IM_COL32 (57, 58, 69, 255);
constexpr ImU32 kWell = IM_COL32 (14, 16, 21, 255);
constexpr ImU32 kUnlit = IM_COL32 (41, 44, 51, 255);
constexpr ImU32 kLegend = IM_COL32 (188, 188, 197, 255);
constexpr ImU32 kScale = IM_COL32 (146, 174, 185, 255);
constexpr ImU32 kReadout = IM_COL32 (126, 209, 225, 255);
constexpr ImU32 kAmber = IM_COL32 (248, 161, 68, 255);
constexpr ImU32 kOver = IM_COL32 (255, 241, 214, 255);
constexpr ImU32 kClip = IM_COL32 (244, 85, 65, 255);
constexpr ImU32 kEngaged = IM_COL32 (96, 208, 96, 255);

const char* const kModeItems[] = { "Modern", "Transparent", "Punchy" };

int levelSegments (float db)
{
    return static_cast<int> (std::lround (kSegmentsPerDb * std::clamp (db - kMeterFloor, 0.0f, -kMeterFloor)));
}

class MasteringLimiterViewImpl final : public DuskPanelView
{
public:
    MasteringLimiterViewImpl (MasteringParams& p, BrickwallLimiter& l)
        : params (p), limiter (l)
    {
    }

    ImVec2 preferredSize() const override { return ImVec2 (230.0f, 340.0f); }
    bool wantsPlate() const override { return false; }

    // The session's names: "limiter_enabled", "limiter_drive_db" (the Threshold
    // column), "limiter_ceiling_db", "limiter_mode", "limiter_release_ms",
    // "limiter_lookahead_ms" and "limiter_stereo_link", while the last frame drew
    // the control whole and apart from the others.
    // "list:<n>" is entry n of the open Mode list.
    bool controlPointForScenario (const std::string& name, ImVec2& point, float fraction) const override
    {
        if (const auto entry = formListEntry (name, modeList.size()))
        {
            const auto& item = modeList[*entry];
            point = { 0.5f * (item.x + item.z), 0.5f * (item.y + item.w) };
            return true;
        }
        return scenarioControls.point (name, fraction, point.x, point.y);
    }

    // An open Mode list holds the keyboard, as the other panels' lists do, so its
    // arrows, Return and Escape reach it.
    bool capturesKeyboard() const override { return listOpen; }
    bool escapeDismisses() const override { return ! listWasOpen; }
    void closeLists() override { listToClose = true; }

    void draw (dw::Context& ctx, ImVec2 origin, ImVec2 size) override
    {
        listWasOpen = listOpen;
        if (std::exchange (listToClose, false))
            formCloseLists();
        modeList.clear();
        scenarioControls.begin ({ origin.x, origin.y, origin.x + size.x, origin.y + size.y });
        drawPanel (ctx, origin, size);
        scenarioControls.settle();
        listOpen = ImGui::IsPopupOpen (nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    }

    std::optional<std::uint64_t> liveStamp() override
    {
        const auto target = levels();
        for (std::size_t i = 0; i < target.size(); ++i)
            if (levelSegments (target[i]) != levelSegments (displayed[i]))
                return std::nullopt;
        if (reductionSegments (limiter.getCurrentGrDb()) != reductionSegments (displayedGr))
            return std::nullopt;

        StampHash hash;
        const float input = params.heldLimiterInputDb.load (kRelaxed);
        const float output = params.heldLimiterOutputDb.load (kRelaxed);
        hash.add (std::lround (input * 10.0f)).add (input > 0.0f)
            .add (std::lround (output * 10.0f)).add (output > 0.0f)
            .add (std::lround (params.heldLimiterReductionDb.load (kRelaxed) * 10.0f))
            .add (params.limiterDriveDb.load (kRelaxed)).add (params.limiterCeilingDb.load (kRelaxed))
            .add (params.limiterEnabled.load (kRelaxed)).add (params.limiterMode.load (kRelaxed))
            .add (params.limiterStereoLink.load (kRelaxed)).add (params.limiterReleaseMs.load (kRelaxed))
            .add (params.limiterLookaheadMs.load (kRelaxed));
        for (float db : { params.meterIntegratedLufs.load (kRelaxed), params.meterShortTermLufs.load (kRelaxed),
                          params.meterTruePeakDb.load (kRelaxed) })
            hash.add (db <= -99.0f ? -1000L : std::lround (db * 10.0f));
        return hash.value;
    }

private:
    std::array<float, 4> levels() const
    {
        return { params.meterLimiterInputLDb.load (kRelaxed), params.meterLimiterInputRDb.load (kRelaxed),
                 params.meterPostMasterLDb.load (kRelaxed), params.meterPostMasterRDb.load (kRelaxed) };
    }

    static int reductionSegments (float db)
    {
        return static_cast<int> (std::lround (kSegmentsPerDb * std::clamp (-db, 0.0f, kGrRange)));
    }

    void tickMeters()
    {
        const auto target = levels();
        const float release = 1.0f - std::exp (-10.0f * ImGui::GetIO().DeltaTime);
        for (std::size_t i = 0; i < target.size(); ++i)
            displayed[i] = displayed[i] - target[i] < 0.05f ? target[i]
                : displayed[i] + release * (target[i] - displayed[i]);
        const float gr = limiter.getCurrentGrDb();
        displayedGr = gr - displayedGr < 0.05f ? gr : displayedGr + release * (gr - displayedGr);
    }

    void drawPanel (dw::Context& ctx, ImVec2 origin, ImVec2 size)
    {
        const ImVec2 br { origin.x + size.x, origin.y + size.y };
        dw::panel (ctx, origin, br, kPanel, kBezel, 1.0f, 4.0f, 1.0f);
        const float left = origin.x + ctx.s (8), right = br.x - ctx.s (8);
        const float width = right - left;
        tickMeters();
        if (width < ctx.s (160) || size.y < ctx.s (180)) return;

        const float headerY = origin.y + ctx.s (8);
        drawHeader (ctx, { left, headerY, right, headerY + ctx.s (kHeaderH) });

        const float top = headerY + ctx.s (kHeaderH + 8);
        const float bottom = br.y - ctx.s (8);
        const float meterFoot = bottom - ctx.s (77);
        const float wellW = std::clamp (width * 0.17f, ctx.s (34), ctx.s (90));
        const float grW = std::clamp (width * 0.14f, ctx.s (30), ctx.s (68));
        const float mid = (left + right) * 0.5f;
        const float shelfH = std::clamp ((meterFoot - top) * 0.23f, ctx.s (59), ctx.s (118));
        const float railFoot = meterFoot - shelfH - ctx.s (5);
        const Box input { left, top, left + wellW, meterFoot };
        const Box output { right - wellW, top, right, meterFoot };
        const Box gr { mid - grW * 0.5f, top, mid + grW * 0.5f, railFoot };
        const float gap = ctx.s (3);
        drawMeter (ctx, input, Meter::input);
        drawMeter (ctx, gr, Meter::reduction);
        drawMeter (ctx, output, Meter::output);
        drawFader (ctx, { input.x1 + gap, top, gr.x0 - gap, railFoot }, true);
        drawFader (ctx, { gr.x1 + gap, top, output.x0 - gap, railFoot }, false);
        drawTiming (ctx, { input.x1 + gap, railFoot + gap, output.x0 - gap, meterFoot });

        const float rowY = meterFoot + ctx.s (7);
        drawMode (ctx, { left, rowY, right, rowY + ctx.s (22) });
        drawLoudness (ctx, { left, rowY + ctx.s (29), right, bottom });
    }

    void drawHeader (dw::Context& ctx, Box box)
    {
        const float clipX = box.x1 - ctx.s (44);
        const bool engaged = params.limiterEnabled.load (kRelaxed);
        const auto r = dw::modulePill (ctx, "##limiter-header", { box.x0, box.y0 }, { clipX, box.y1 },
                                       "LIMITER", engaged, kEngaged);
        scenarioControls.note ("limiter_enabled", { box.x0, box.y0, clipX, box.y1 });
        if (r.toggled || r.labelClicked) params.limiterEnabled.store (! engaged, kRelaxed);

        scenarioControls.note ("limiter_clip", { clipX, box.y0, box.x1, box.y1 });
        dw::hitArea (ctx, "##limiter-clip", { clipX, box.y0 }, { box.x1, box.y1 });
        if (ImGui::IsItemClicked (ImGuiMouseButton_Left))
            params.heldLimiterInputDb.store (-100.0f, kRelaxed);
        formTooltip ("Click to clear CLIP and the held input peak.");

        const ImVec2 lamp { clipX + ctx.s (9), (box.y0 + box.y1) * 0.5f };
        ctx.dl->AddCircleFilled (lamp, ctx.s (4.5f), kWell);
        ctx.dl->AddCircleFilled (lamp, ctx.s (3), params.heldLimiterInputDb.load (kRelaxed) > 0.0f
                                                     ? kClip : IM_COL32 (80, 51, 54, 255));
        dw::text (ctx, ctx.fonts->pill, ctx.s (10), { lamp.x + ctx.s (6), lamp.y - ctx.s (5) },
                  box.x1 - lamp.x - ctx.s (6), kLegend, "CLIP");
    }

    enum class Meter { input, reduction, output };

    void drawMeter (dw::Context& ctx, Box box, Meter meter)
    {
        const bool gr = meter == Meter::reduction;
        const bool output = meter == Meter::output;
        auto& held = gr ? params.heldLimiterReductionDb : output ? params.heldLimiterOutputDb : params.heldLimiterInputDb;
        const char* label = gr ? "GR" : output ? "OUTPUT" : "INPUT";
        const float width = box.x1 - box.x0;
        const float top = box.y0 + ctx.s (25), foot = box.y1 - ctx.s (22);
        if (foot <= top + ctx.s (5)) return;
        dw::panel (ctx, { box.x0, box.y0 }, { box.x1, box.y1 }, kWell, kBezel, 1.0f, 2.0f, 1.0f);

        scenarioControls.note (gr ? "limiter_gr_peak" : output ? "limiter_output_peak" : "limiter_input_peak",
                               { box.x0, box.y0, box.x1, top });
        ImGui::PushID (label);
        dw::hitArea (ctx, "##held", { box.x0, box.y0 }, { box.x1, top });
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left))
            held.store (gr ? 0.0f : -100.0f, kRelaxed);
        formTooltip (gr ? "Maximum gain reduction (dB). Double-click to clear."
                        : "Maximum sample peak (dBFS). Double-click to clear.");
        ImGui::PopID();

        const float peak = held.load (kRelaxed);
        char number[16] = "--";
        if (gr || peak > -100.0f)
            std::snprintf (number, sizeof number, "%.1f", static_cast<double> (gr && peak >= 0.05f ? -peak : peak));
        dw::text (ctx, ctx.fonts->value, ctx.s (14), { box.x0, box.y0 + ctx.s (4) },
                  width, ! gr && peak > 0.0f ? kClip : kReadout, number);
        dw::text (ctx, ctx.fonts->pill, ctx.s (11), { box.x0, box.y1 - ctx.s (16) }, width, kReadout, label);

        const int rangeDb = static_cast<int> (gr ? kGrRange : -kMeterFloor);
        const int steps = rangeDb * kSegmentsPerDb;
        const float pitch = (foot - top) / static_cast<float> (steps);
        const float gutter = std::min (width * 0.48f, ctx.s (21));
        const float x0 = box.x0 + (output ? ctx.s (4) : gutter);
        const float x1 = box.x1 - (output ? gutter : ctx.s (4));
        const float split = (x0 + x1) * 0.5f;
        const std::size_t channel = output ? 2 : 0;
        const int leftLit = gr ? reductionSegments (displayedGr) : levelSegments (displayed[channel]);
        const int rightLit = gr ? 0 : levelSegments (displayed[channel + 1]);
        const float threshold = -params.limiterDriveDb.load (kRelaxed);
        const int firstWhite = static_cast<int> (std::ceil ((threshold - kMeterFloor) * kSegmentsPerDb));
        const float gap = std::min (ctx.s (1.5f), pitch * 0.28f);
        for (int i = 0; i < steps; ++i)
        {
            const float y = top + static_cast<float> (gr ? i : steps - 1 - i) * pitch;
            const ImU32 lit = meter == Meter::input && i >= firstWhite ? kOver : kAmber;
            ctx.dl->AddRectFilled ({ x0, y }, { gr ? x1 : split - ctx.s (0.7f), y + pitch - gap },
                                   i < leftLit ? lit : kUnlit);
            if (! gr)
                ctx.dl->AddRectFilled ({ split + ctx.s (0.7f), y }, { x1, y + pitch - gap },
                                       i < rightLit ? lit : kUnlit);
        }

        const float dbSpacing = pitch * kSegmentsPerDb;
        const int tick = dbSpacing * 4 < ctx.s (13) ? (gr ? 8 : 12) : 4;
        for (int db = 0; db <= rangeDb; db += tick)
        {
            char mark[16];
            std::snprintf (mark, sizeof mark, "%d", db);
            const float y = top + static_cast<float> (db) * dbSpacing - ctx.s (5);
            dw::text (ctx, ctx.fonts->caption, ctx.s (11), { output ? x1 : box.x0, y },
                      gutter, kScale, mark);
        }
        if (peak > (gr ? 0.0f : kMeterFloor))
        {
            const float fromTop = std::clamp (gr ? peak : -peak, 0.0f, static_cast<float> (rangeDb));
            const float y = top + fromTop * dbSpacing;
            ctx.dl->AddLine ({ x0, y }, { x1, y }, kOver, ctx.s (1.3f));
        }
    }

    void drawFader (dw::Context& ctx, Box slot, bool threshold)
    {
        const float top = slot.y0 + ctx.s (12), foot = slot.y1 - ctx.s (18);
        if (foot <= top + ctx.s (24)) return;
        const char* name = threshold ? "limiter_drive_db" : "limiter_ceiling_db";
        auto& param = threshold ? params.limiterDriveDb : params.limiterCeilingDb;
        const float sign = threshold ? -1.0f : 1.0f;
        const dw::Range range (threshold ? -20.0f : -12.0f, 0.0f);
        static constexpr dw::FaderTick thresholdTicks[] = { { 0, nullptr }, { -5, nullptr }, { -10, nullptr },
                                                            { -15, nullptr }, { -20, nullptr } };
        static constexpr dw::FaderTick ceilingTicks[] = { { 0, nullptr }, { -3, nullptr }, { -6, nullptr },
                                                          { -9, nullptr }, { -12, nullptr } };
        dw::FaderStyle style;
        style.gutter = false;
        style.ticks = threshold ? thresholdTicks : ceilingTicks;
        style.tickCount = 5;
        style.capWidth = 54;
        style.capHeight = 21;
        style.trackInset = 11;
        style.bubble = false;
        const auto r = dw::fader (ctx, name, { slot.x0, top }, { slot.x1, foot }, sign * param.load (kRelaxed),
                                  range, threshold ? 0.0f : -0.3f, style);
        if (r.changed) param.store (sign * r.value, kRelaxed);

        const float width = slot.x1 - slot.x0, cx = (slot.x0 + slot.x1) * 0.5f;
        const float half = 0.5f * std::min (width - ctx.s (6), ctx.s (style.capWidth));
        const float inset = ctx.s (style.trackInset);
        const float cy = foot - inset - (foot - top - 2.0f * inset) * range.toNorm (r.value);
        ctx.dl->AddRectFilled ({ cx - half + ctx.s (2), cy - ctx.s (7.5f) },
                              { cx + half - ctx.s (2), cy + ctx.s (7.5f) }, kWell, ctx.s (2));
        char value[16];
        std::snprintf (value, sizeof value, "%.1f", static_cast<double> (r.value < 0.0f ? r.value : 0.0f));
        dw::text (ctx, ctx.fonts->value, ctx.s (13), { slot.x0, cy - ctx.s (6.5f) }, width, kReadout, value);
        dw::text (ctx, ctx.fonts->pill, ctx.s (12), { slot.x0, foot + ctx.s (2) }, width, kLegend,
                  threshold ? "Thresh" : "Ceiling");
        scenarioControls.note (name, { slot.x0, top, slot.x1, slot.y1 }, { slot.x0, top, slot.x1, foot });
    }

    void drawTiming (dw::Context& ctx, Box box)
    {
        const float width = box.x1 - box.x0;
        const float mid = (box.x0 + box.x1) * 0.5f;
        const float cy = (box.y0 + box.y1) * 0.5f;
        const float radius = std::min ({ ctx.s (26), width * 0.135f, (box.y1 - box.y0 - ctx.s (28)) * 0.5f });
        if (radius < ctx.s (7)) return;
        drawKnob (ctx, "limiter_lookahead_ms", "Lookahead", { mid - width / 3, cy }, radius * 0.76f,
                  params.limiterLookaheadMs, dw::Range (0.1f, 10.0f), 2.0f, "%.1f ms");
        drawKnob (ctx, "limiter_release_ms", "Release", { mid, cy }, radius, params.limiterReleaseMs,
                  dw::Range::withMidPoint (10.0f, 1000.0f, 100.0f), 100.0f, "%.0f ms");
        const float x = mid + width / 3;
        const Box link { x - std::min (ctx.s (21), width * 0.15f), cy - ctx.s (10),
                         x + std::min (ctx.s (21), width * 0.15f), cy + ctx.s (10) };
        const bool linked = params.limiterStereoLink.load (kRelaxed);
        if (dw::togglePlate (ctx, "##limiter-link", { link.x0, link.y0 }, { link.x1, link.y1 },
                            "LINK", linked).clicked)
            params.limiterStereoLink.store (! linked, kRelaxed);
        formTooltip ("Stereo link matches gain reduction across the left and right channels.");
        scenarioControls.note ("limiter_stereo_link", link);
    }

    void drawKnob (dw::Context& ctx, const char* name, const char* caption, ImVec2 centre, float radius,
                   std::atomic<float>& parameter, const dw::Range& range, float initial, const char* format)
    {
        const float value = parameter.load (kRelaxed);
        char number[24];
        std::snprintf (number, sizeof number, format, static_cast<double> (value));
        dw::KnobStyle style;
        style.fill = IM_COL32 (83, 86, 96, 255);
        style.value = number;
        const auto r = dw::knob (ctx, name, centre, radius, value, range, initial, style);
        if (r.changed) parameter.store (r.value, kRelaxed);
        const float half = std::max (radius, ctx.s (21));
        const Box dial { centre.x - radius, centre.y - radius, centre.x + radius, centre.y + radius };
        const Box full { centre.x - half, dial.y0 - ctx.s (14), centre.x + half, dial.y1 + ctx.s (14) };
        dw::text (ctx, ctx.fonts->pill, ctx.s (10), { full.x0, full.y0 }, 2 * half, kLegend, caption);
        scenarioControls.note (name, full, dial);
    }

    void drawMode (dw::Context& ctx, Box box)
    {
        dw::text (ctx, ctx.fonts->pill, ctx.s (10), { box.x0, box.y0 + ctx.s (6) }, ctx.s (40), kLegend, "MODE");
        box.x0 += ctx.s (42);
        int selected = std::clamp (params.limiterMode.load (kRelaxed), 0, 2);
        const ScopedFormStyle style (ctx);
        if (formCombo (ctx, "##limiter-mode", { box.x0, box.y0 }, { box.x1, box.y1 }, kModeItems, 3,
                       selected, true, &modeList))
            params.limiterMode.store (selected, kRelaxed);
        scenarioControls.note ("limiter_mode", box);
    }

    void drawLoudness (dw::Context& ctx, Box box)
    {
        dw::panel (ctx, { box.x0, box.y0 }, { box.x1, box.y1 }, kWell, kBezel, 1.0f, 2.0f, 1.0f);
        const float width = (box.x1 - box.x0) / 3.0f;
        const float y = 0.5f * (box.y0 + box.y1);
        const auto cell = [&] (int index, const char* label, float reading)
        {
            const float x = box.x0 + static_cast<float> (index) * width;
            if (index > 0) ctx.dl->AddLine ({ x, box.y0 + ctx.s (5) }, { x, box.y1 - ctx.s (5) }, kBezel);
            char number[16] = "--";
            if (reading > -99.0f) std::snprintf (number, sizeof number, "%.1f", static_cast<double> (reading));
            dw::text (ctx, ctx.fonts->pill, ctx.s (9.5f), { x, y - ctx.s (14) }, width, kScale, label);
            dw::text (ctx, ctx.fonts->value, ctx.s (14), { x, y }, width, kReadout, number);
        };
        cell (0, "I LUFS", params.meterIntegratedLufs.load (kRelaxed));
        cell (1, "S LUFS", params.meterShortTermLufs.load (kRelaxed));
        cell (2, "dBTP", params.meterTruePeakDb.load (kRelaxed));
    }

    MasteringParams& params;
    BrickwallLimiter& limiter;
    ScenarioControlMap scenarioControls;
    std::array<float, 4> displayed { -100, -100, -100, -100 };
    float displayedGr = 0.0f;
    bool listOpen = false, listWasOpen = false, listToClose = false;
    std::vector<ImVec4> modeList;
};
} // namespace

std::unique_ptr<DuskPanelView> makeMasteringLimiterView (MasteringParams& params,
                                                         BrickwallLimiter& limiter)
{
    return std::unique_ptr<DuskPanelView> (new MasteringLimiterViewImpl (params, limiter));
}
} // namespace duskstudio::imgui
