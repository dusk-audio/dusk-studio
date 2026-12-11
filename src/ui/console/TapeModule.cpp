#include "TapeModule.h"

#include "ConsoleMenus.h"
#include "ConsoleParameters.h"
#include "ValueText.h"
#include "../imgui/DuskTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace duskstudio::console
{
namespace
{
namespace dw = DuskWidgets;
constexpr auto kRelaxed = std::memory_order_relaxed;

constexpr int kDialValueHeight = 11;

ImU32 fieldFill (const dw::Context& ctx, bool hovered, bool down)
{
    if (imgui::isLightTheme (*ctx.theme))
        return down ? dw::darker (ctx.theme->fieldFill, 0.12f)
                    : hovered ? dw::brighter (ctx.theme->fieldFill, 0.25f) : ctx.theme->fieldFill;
    return down ? IM_COL32 (0x14, 0x14, 0x16, 0xff) : hovered ? IM_COL32 (0x2c, 0x2c, 0x32, 0xff) : ctx.theme->fieldFill;
}

ImU32 accent (bool american)
{
    return american ? IM_COL32 (0xb0, 0x74, 0x46, 0xff) : IM_COL32 (0x60, 0x78, 0x96, 0xff);
}

Rect within (const Rect& outer, const Rect& inner)
{
    return { outer.x + inner.x, outer.y + inner.y, inner.w, inner.h };
}

Rect leftPart (const Rect& r, float fraction)
{
    return { r.x, r.y, static_cast<int> (std::lround (static_cast<float> (r.w) * fraction)), r.h };
}

Rect rightPart (const Rect& r, float fraction)
{
    const auto left = leftPart (r, fraction);
    return { r.x + left.w, r.y, r.w - left.w, r.h };
}

float read (const Session& session, const TapeBinding& binding, int index)
{
    return readParameter (session, { Parameter::Kind::masterTapeParam, 0, index }, &binding);
}
} // namespace

void TapeModule::layoutInput (MasterLayoutInput& input, const ConsoleController& controller) const
{
    input.tapeExpanded = isExpanded;
    input.hasTapeControls = controller.tape().complete();
}

void TapeModule::sessionReplaced()
{
    typing = false;
}

void TapeModule::send (MasterContext& master, int index, float value) const
{
    master.frame.controller.submit (Command::setParameterOf ({ Parameter::Kind::masterTapeParam, 0, index }, value));
}

void TapeModule::draw (MasterContext& master)
{
    typing = false;
    drawPanel (master);
    drawHeader (master);
    if (master.layout.tapeControlsShown) drawControls (master);
}

void TapeModule::drawPanel (MasterContext& master)
{
    const auto& layout = master.layout;
    if (layout.tapeArea.isEmpty()) return;
    auto& ctx = master.ctx();
    const auto tl = master.topLeft (layout.tapeArea), br = master.bottomRight (layout.tapeArea);
    const auto& palette = imgui::consolePalette();
    insetOutline (ctx, tl, br, 0.5f, palette.moduleRim, 3.0f, 0.8f);
    if (! layout.tapeControlsShown) return;
    const float rule = master.topLeft ({ 0, layout.tapeControls.y, 0, 0 }).y;
    ctx.dl->AddLine ({ tl.x + ctx.s (6.0f), rule }, { br.x - ctx.s (6.0f), rule }, palette.moduleRule, ctx.s (1.0f));
}

void TapeModule::drawHeader (MasterContext& master)
{
    auto& ctx = master.ctx();
    const auto& layout = master.layout;
    const bool compact = layout.tapeArea.isEmpty();
    const auto& pill = compact ? layout.tapeCompactPill : layout.tapeHeader;
    if (pill.isEmpty()) return;
    const bool on = master.frame.session.master().tapeEnabled.load (kRelaxed);
    const bool live = master.frame.interactive;

    dw::PillStyle style;
    style.framed = compact;
    style.font = ctx.fonts->pillBold;
    const auto r = headerPill (ctx, "##tapePill", master.topLeft (pill), master.bottomRight (pill), "TAPE", on, style,
                               master.topLeft ({ layout.headerLabelX, 0, 0, 0 }).x,
                               master.topLeft ({ master.area.w / 2, 0, 0, 0 }).x);
    if (live)
    {
        if (r.toggled)
            master.frame.controller.submit (
                Command::setParameterOf ({ Parameter::Kind::masterTapeEnabled, 0, 0 }, on ? 0.0f : 1.0f));
        if (r.labelClicked && master.frame.services.toggleEditor)
            master.frame.services.toggleEditor ({ EditorKind::masterTape, 0 });
        if (r.rightClicked) master.showMenu (menus::tapeSectionMenu (master.frame.services));
    }
    master.note ("tape", compact ? pill : layout.tapeArea);
    master.note ("tape.enabled", leftPart (pill, 0.2f));
    master.note ("tape.editor", rightPart (pill, 0.2f));

    if (! layout.tapeSwiss.isEmpty()) drawDeckSelector (master);
    if (layout.tapeExpandShown && ! layout.tapeExpand.isEmpty())
    {
        dw::ButtonStyle button;
        button.offFill = kSwitchOffFill;
        button.offText = layout.tapeExpandEnabled ? kSwitchLegend : IM_COL32 (0x6a, 0x6a, 0x6c, 0xff);
        button.fontSize = buttonLegendSize (layout.tapeExpand.h);
        const auto clicked = outlinedButton (ctx, "##tapeExpand", master.topLeft (layout.tapeExpand),
                                             master.bottomRight (layout.tapeExpand),
                                             layout.tapeControlsShown ? "-" : "+", false, button);
        if (live && layout.tapeExpandEnabled && clicked.clicked) isExpanded = ! isExpanded;
        master.note ("tape.expand", layout.tapeExpand);
    }
}

void TapeModule::drawDeckSelector (MasterContext& master)
{
    const auto& layout = master.layout;
    auto& ctx = master.ctx();
    const auto& binding = master.frame.controller.tape();
    const bool isAmerican = binding.american (read (master.frame.session, binding, binding.machine));
    const auto machine = [&] (const Rect& cell, bool wantAmerican, const char* control, const char* label)
    {
        if (cell.isEmpty()) return;
        const auto id = std::string ("##") + control;
        const bool picked = isAmerican == wantAmerican;
        const ImU32 deck = accent (wantAmerican);
        dw::ButtonStyle style;
        style.rounding = 3.0f;
        style.onFill = deck;
        style.offFill = dw::darker (deck, 0.9f);
        style.border = ! picked;

        const auto tl = master.topLeft (cell), br = master.bottomRight (cell);
        const auto button = dw::textButton (ctx, id.c_str(), tl, br, "", picked, style);
        if (picked)
            insetOutline (ctx, tl, br, 0.5f, dw::brighter (deck, 0.7f), style.rounding, 1.0f);
        fittedLegend (ctx, ctx.fonts->pillBold, ctx.s (9.0f), (tl.x + br.x) * 0.5f, tl.y, br.y,
                      br.x - tl.x - ctx.s (4.0f), picked ? IM_COL32 (0, 0, 0, 0xff) : kSwitchLegend, label);
        if (button.clicked && master.frame.interactive && ! picked)
            send (master, binding.machine, binding.params[(std::size_t) binding.machine].enumValues[wantAmerican ? 1u : 0u]);
        master.note (control, cell);
    };
    machine (layout.tapeSwiss, false, "tape.swiss", "SWISS");
    machine (layout.tapeAmerican, true, "tape.american", "AMERICAN");
}

void TapeModule::drawControls (MasterContext& master)
{
    auto& ctx = master.ctx();
    const auto& layout = master.layout;
    const auto& binding = master.frame.controller.tape();
    const auto& session = master.frame.session;
    const auto& controls = layout.tapeControls;
    const bool live = master.frame.interactive;

    static constexpr dw::NeedleTick ticks[] {
        { -20.0f, nullptr, false }, { -10.0f, nullptr, false }, { -7.0f, nullptr, false },
        { -5.0f, nullptr, false }, { -3.0f, nullptr, false }, { -1.0f, nullptr, false },
        { 0.0f, nullptr, false }, { 1.0f, nullptr, false }, { 2.0f, nullptr, false }, { 3.0f, nullptr, false }
    };
    auto scale = dw::tapeMachineVuScale();
    scale.ticks = ticks;
    scale.tickCount = static_cast<int> (std::size (ticks));
    auto meterStyle = dw::consoleVuStyle();
    meterStyle.kind = dw::NeedleFace::plain;
    meterStyle.startAngle = -62.0f;
    meterStyle.endAngle = 62.0f;
    meterStyle.legend = nullptr;
    meterStyle.sublegend = nullptr;
    meterStyle.peakLed = false;

    const auto& shown = master.frame.model.tape();
    const auto vu = [&] (const Rect& local, const VuNeedle& needle, const char* control)
    {
        const auto r = within (controls, local);
        if (r.isEmpty()) return;
        dw::needleMeter (ctx, master.topLeft (r), master.bottomRight (r), (needle.position + 1.0f) * 0.5f,
                         scale, meterStyle);
        master.note (control, r);
    };
    vu (layout.tapeVuL, shown.recordL, "tape.recordL");
    vu (layout.tapeVuR, shown.recordR, "tape.recordR");

    const bool automaticBias = read (session, binding, binding.autoBias) >= 0.5f;
    dials = { Dial { &binding, binding.input }, Dial { &binding, binding.bias }, Dial { &binding, binding.output } };
    drawDial (master, layout.tapeInput, binding.input, "tape.input", "INPUT", 0, automaticBias);
    drawDial (master, layout.tapeBias, binding.bias, "tape.bias", "BIAS", 1, automaticBias);
    drawDial (master, layout.tapeOutput, binding.output, "tape.output", "OUTPUT", 2, automaticBias);

    drawSpeed (master, within (controls, layout.tapeSpeed.label), within (controls, layout.tapeSpeed.knob));
    drawLink (master, within (controls, layout.tapeLink));

    const auto autoBias = within (controls, layout.tapeAutoBias);
    if (! autoBias.isEmpty())
    {
        dw::TogglePlateStyle style;
        style.fontSize = 8.0f;
        const auto r = dw::togglePlate (ctx, "##tapeAutoBias", master.topLeft (autoBias), master.bottomRight (autoBias),
                                        "AUTO BIAS", automaticBias, style);
        if (live && r.clicked) send (master, binding.autoBias, automaticBias ? 0.0f : 1.0f);
        master.note ("tape.autoBias", autoBias);
    }
}

void TapeModule::drawDial (MasterContext& master, const KnobCell& local, int index, const char* control,
                           const char* caption, int slot, bool automaticBias)
{
    auto& ctx = master.ctx();
    const auto& binding = master.frame.controller.tape();
    const auto* param = binding.param (index);
    const auto& controls = master.layout.tapeControls;
    const KnobCell cell { within (controls, local.knob), within (controls, local.label) };
    if (param == nullptr || cell.knob.isEmpty()) return;
    auto& dial = dials[(size_t) slot];
    const bool locked = index == binding.bias && automaticBias;
    const bool live = master.frame.interactive && ! locked;
    const bool isAmerican = binding.american (read (master.frame.session, binding, binding.machine));

    if (! cell.label.isEmpty())
    {
        const auto tl = master.topLeft (cell.label), br = master.bottomRight (cell.label);
        dw::text (ctx, ctx.fonts->captionBold, ctx.s (8.5f), tl, br.x - tl.x, imgui::consolePalette().moduleInk, caption);
    }

    const float value = read (master.frame.session, binding, index);
    const Rect area = cell.knob.withTrimmedBottom (kDialValueHeight);
    const int size = std::max (0, std::min (area.w, area.h));
    const Rect dome { area.x + (area.w - size) / 2, area.y, size, size };
    const auto tl = master.topLeft (dome), br = master.bottomRight (dome);
    const ImVec2 centre { (tl.x + br.x) * 0.5f, (tl.y + br.y) * 0.5f };
    const float radius = std::max (ctx.s (4.0f), (br.x - tl.x) * 0.5f - ctx.s (1.0f));
    const dw::Range range (param->minValue, param->maxValue);
    const auto id = std::string ("##") + control;
    if (locked)
    {
        dw::drawKnobDome (ctx, centre, radius, range.toNorm (value), dw::withAlpha (accent (isAmerican), 0.45f));
    }
    else
    {
        dw::KnobStyle style;
        style.fill = accent (isAmerican);
        const auto r = dw::knob (ctx, id.c_str(), centre, radius, value, range.withInterval (0.01f),
                                 param->defaultValue, style);
        if (live && r.changed) send (master, index, r.value);
        if (r.dragging && ctx.drag != nullptr)
        {
            const auto dragged = valuetext::tapeDial (binding, index, automaticBias, r.value);
            std::snprintf (ctx.drag->bubbleText, sizeof (ctx.drag->bubbleText), "%s", dragged.c_str());
            ctx.drag->bubbleAt = { br.x, centre.y };
        }
    }
    master.note (control, dome);

    const Rect valueCell { cell.knob.x, cell.knob.bottom() - kDialValueHeight, cell.knob.w, kDialValueHeight };
    const auto readout = valuetext::tapeDial (binding, index, automaticBias, value);
    dw::ValueCodec codec;
    codec.parse = parseDialEntry;
    codec.user = &dial;
    dw::ValueEntryStyle entryStyle;
    entryStyle.font = ctx.fonts->label;
    entryStyle.fontSize = 8.5f;
    entryStyle.colour = imgui::consolePalette().moduleInk;
    auto entryCtx = ctx;
    if (! live) entryCtx.entry = nullptr;
    const auto valueId = id + ".value";
    const auto typed = dw::valueEntry (entryCtx, valueId.c_str(), master.topLeft (valueCell),
                                       master.bottomRight (valueCell), value, readout.c_str(), codec, entryStyle);
    typing = typing || typed.editing;
    if (live && typed.committed) send (master, index, typed.value);
    master.note (std::string (control) + ".value", valueCell);
}

void TapeModule::drawSpeed (MasterContext& master, const Rect& label, const Rect& box)
{
    if (box.isEmpty()) return;
    auto& ctx = master.ctx();
    const auto& binding = master.frame.controller.tape();
    const auto& session = master.frame.session;
    const float stored = read (session, binding, binding.speed);
    const bool isAmerican = binding.american (read (session, binding, binding.machine));

    if (! label.isEmpty())
    {
        const auto tl = master.topLeft (label), br = master.bottomRight (label);
        dw::text (ctx, ctx.fonts->captionBold, ctx.s (8.5f), tl, br.x - tl.x, imgui::consolePalette().moduleInk,
                  "SPEED (IPS)");
    }
    const auto tl = master.topLeft (box), br = master.bottomRight (box);
    const bool hovered = dw::hitArea (ctx, "##tapeSpeed", tl, br);
    const ImU32 ink = imgui::consolePalette().moduleInk;
    ctx.dl->AddRectFilled (tl, br, fieldFill (ctx, hovered, false), ctx.s (2.0f));
    ctx.dl->AddRect (tl, br, ctx.theme->pillBorder, ctx.s (2.0f), 0, ctx.s (0.8f));
    const float arrow = ctx.s (3.0f);
    const ImVec2 tip { br.x - ctx.s (7.0f), (tl.y + br.y) * 0.5f + arrow * 0.5f };
    ctx.dl->AddTriangleFilled ({ tip.x - arrow, tip.y - arrow }, { tip.x + arrow, tip.y - arrow }, tip, ink);
    const auto text = valuetext::tapeSpeed (binding, stored, isAmerican);
    dw::text (ctx, ctx.fonts->label, ctx.s (9.5f), { tl.x, (tl.y + br.y) * 0.5f - ctx.s (5.0f) },
              br.x - tl.x - ctx.s (10.0f), ink, text.c_str());
    if (master.frame.interactive && (ImGui::IsItemClicked (ImGuiMouseButton_Left)
                                     || (hovered && ImGui::IsMouseReleased (ImGuiMouseButton_Right))))
        master.showMenu (menus::tapeSpeedMenu (session, master.frame.controller));
    master.note ("tape.speed", box);
}

void TapeModule::drawLink (MasterContext& master, const Rect& r)
{
    if (r.isEmpty()) return;
    auto& ctx = master.ctx();
    const auto& binding = master.frame.controller.tape();
    const auto& session = master.frame.session;
    const bool linked = read (session, binding, binding.link) >= 0.5f;
    const ImU32 deck = accent (binding.american (read (session, binding, binding.machine)));
    const auto tl = master.topLeft (r.reduced (1)), br = master.bottomRight (r.reduced (1));
    const bool hovered = dw::hitArea (ctx, "##tapeLink", tl, br);
    const bool down = hovered && ImGui::IsItemActive();
    if (master.frame.interactive && ImGui::IsItemClicked (ImGuiMouseButton_Left))
        send (master, binding.link, linked ? 0.0f : 1.0f);

    const ImU32 fill = fieldFill (ctx, hovered, down);
    ctx.dl->AddRectFilled (tl, br, fill, ctx.s (3.0f));
    ctx.dl->AddRect (tl, br, linked ? deck : ctx.theme->pillBorder, ctx.s (3.0f), 0, ctx.s (0.8f));

    const ImU32 lock = linked ? deck : imgui::consolePalette().moduleDimInk;
    const float cx = (tl.x + br.x) * 0.5f, cy = (tl.y + br.y) * 0.5f;
    const float u = ctx.s (1.0f);
    const float left = cx - 3.9f * u, right = cx + 4.1f * u;
    ctx.dl->PathLineTo ({ left, cy + 0.9f * u });
    ctx.dl->PathLineTo ({ left, cy - 3.9f * u });
    ctx.dl->PathBezierCubicCurveTo ({ left, cy - 8.9f * u }, { right, cy - 8.9f * u }, { right, cy - 3.9f * u });
    ctx.dl->PathLineTo ({ right, cy + (linked ? 0.9f : -2.5f) * u });
    ctx.dl->PathStroke (lock, 0, 1.65f * u);
    ctx.dl->AddRectFilled ({ cx - 5.9f * u, cy - 0.7f * u }, { cx + 5.9f * u, cy + 7.1f * u }, lock, 1.3f * u);
    ctx.dl->AddCircleFilled ({ cx, cy + 2.0f * u }, 0.9f * u, fill, 8);
    master.note ("tape.link", r);
}

bool TapeModule::parseDialEntry (const char* text, float& value, void* user)
{
    const auto* dial = static_cast<const Dial*> (user);
    if (text == nullptr || dial == nullptr || dial->tape == nullptr) return false;
    const auto parsed = valuetext::tapeDialFromText (*dial->tape, dial->index, text);
    if (parsed) value = *parsed;
    return parsed.has_value();
}

void TapeModule::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model,
                        const ConsoleController& controller) const
{
    const auto& binding = controller.tape();
    const auto needleStep = [] (float position) { return static_cast<int> (std::lround (position * 512.0f)); };
    hash.add (session.master().tapeEnabled.load (kRelaxed)).add (isExpanded).add (typing).add (binding.complete());
    if (! binding.complete()) return;
    for (const int index : { binding.input, binding.output, binding.bias, binding.autoBias, binding.link,
                             binding.machine, binding.speed })
        hash.add (read (session, binding, index));
    hash.add (needleStep (model.tape().recordL.position)).add (needleStep (model.tape().recordR.position));
}
} // namespace duskstudio::console
