#include "TapeModule.h"

#include "ConsoleParameters.h"
#include "../../foundation/Text.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace duskstudio::console
{
namespace
{
namespace dw = DuskWidgets;
constexpr auto kRelaxed = std::memory_order_relaxed;

constexpr ImU32 kInk = IM_COL32 (0x28, 0x28, 0x24, 0xff);
constexpr ImU32 kRail = IM_COL32 (0x24, 0x25, 0x28, 0xff);
constexpr int kHeaderHeight = 24;
constexpr int kDeckRowHeight = 18;
constexpr int kDialValueHeight = 11;
constexpr const char* kSlowSpeed = "3.75 IPS";
constexpr const char* kDefaultSpeed = "15 IPS";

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

int choiceOf (const builtin::DafParamDesc& param, float value)
{
    for (std::size_t i = 0; i < param.enumValues.size(); ++i)
        if (std::abs (param.enumValues[i] - value) < 0.01f) return static_cast<int> (i);
    return -1;
}

int labelled (const builtin::DafParamDesc& param, const char* label)
{
    for (std::size_t i = 0; i < param.enumLabels.size(); ++i)
        if (param.enumLabels[i] == label) return static_cast<int> (i);
    return -1;
}

std::string withoutUnit (const std::string& label)
{
    return label.substr (0, label.find (" IPS"));
}

float read (const Session& session, const TapeBinding& binding, int index)
{
    return readParameter (session, { Parameter::Kind::masterTapeParam, 0, index }, &binding);
}

bool parseDialEntry (const char* text, float& value, void* user)
{
    return text != nullptr && tape::parseDial (*static_cast<const TapeModule::Dial*> (user), text, value);
}
} // namespace

namespace tape
{
std::string dialText (const TapeModule::Dial& dial, float value)
{
    const auto* param = dial.tape != nullptr ? dial.tape->param (dial.index) : nullptr;
    if (param == nullptr) return {};
    if (dial.index == dial.tape->bias)
    {
        if (dial.automaticBias) return "AUTO";
        const int offset = static_cast<int> (std::lround (value - param->defaultValue));
        return (offset > 0 ? "+" : "") + std::to_string (offset) + "%";
    }
    if (dial.tape->text)
    {
        auto text = dial.tape->text (dial.index, value);
        if (! text.empty()) return text;
    }
    return dusk::text::format ("%.1f %s", (double) value, param->unit.c_str());
}

bool parseDial (const TapeModule::Dial& dial, const std::string& text, float& value)
{
    const auto* param = dial.tape != nullptr ? dial.tape->param (dial.index) : nullptr;
    if (param == nullptr) return false;
    const bool bias = dial.index == dial.tape->bias;
    float parsed = 0.0f;
    if (! bias && dial.tape->parse && dial.tape->parse (dial.index, text, parsed) && std::isfinite (parsed))
    {
        value = std::clamp (parsed, param->minValue, param->maxValue);
        return true;
    }
    const auto trimmed = dusk::text::trim (text);
    char* end = nullptr;
    const double number = std::strtod (trimmed.c_str(), &end);
    if (end == trimmed.c_str() || ! std::isfinite (number)) return false;
    value = std::clamp (static_cast<float> (number) + (bias ? param->defaultValue : 0.0f), param->minValue,
                        param->maxValue);
    return true;
}

bool american (const TapeBinding& binding, float machine)
{
    const auto* param = binding.param (binding.machine);
    return param != nullptr && param->enumValues.size() == 2 && std::abs (machine - param->enumValues[1]) < 0.01f;
}

std::string speedText (const TapeBinding& binding, float stored, bool isAmerican)
{
    const auto* param = binding.param (binding.speed);
    if (param == nullptr) return {};
    const int choice = choiceOf (*param, stored);
    if (choice < 0 || choice >= (int) param->enumLabels.size()) return {};
    const int fallback = labelled (*param, kDefaultSpeed);
    if (! isAmerican && param->enumLabels[(std::size_t) choice] == kSlowSpeed && fallback >= 0)
        return withoutUnit (param->enumLabels[(std::size_t) fallback]) + "*";
    return withoutUnit (param->enumLabels[(std::size_t) choice]);
}
} // namespace tape

namespace menus
{
dusk::MenuModel tapeMenu (std::function<void()> openEditor)
{
    dusk::MenuModel menu;
    const bool canOpen = static_cast<bool> (openEditor);
    menu.addItem (kTapeEditor, "Open editor...", canOpen, false, std::move (openEditor));
    return menu;
}

dusk::MenuModel tapeSpeedMenu (const TapeBinding& binding, float stored, bool isAmerican,
                               std::function<void (float value)> pick)
{
    dusk::MenuModel menu;
    const auto* param = binding.param (binding.speed);
    if (param == nullptr) return menu;
    const int current = choiceOf (*param, stored);
    for (std::size_t i = 0; i < param->enumValues.size() && i < param->enumLabels.size(); ++i)
    {
        const bool slow = param->enumLabels[i] == kSlowSpeed;
        std::function<void()> action;
        if (pick) action = [pick, value = param->enumValues[i]] { pick (value); };
        menu.addItem (static_cast<int> (i) + 1, withoutUnit (param->enumLabels[i]), isAmerican || ! slow,
                      current == static_cast<int> (i), std::move (action));
    }
    return menu;
}
} // namespace menus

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
    ctx.dl->AddRectFilledMultiColor (tl, br, IM_COL32 (0xd6, 0xd4, 0xce, 0xff), IM_COL32 (0xd6, 0xd4, 0xce, 0xff),
                                     IM_COL32 (0xa7, 0xa5, 0xa0, 0xff), IM_COL32 (0xa7, 0xa5, 0xa0, 0xff));
    const int railHeight = layout.tapeControlsShown ? kHeaderHeight + kDeckRowHeight + 5 : kHeaderHeight;
    for (int y = layout.tapeArea.y + railHeight + 3; y < layout.tapeArea.bottom() - 2; y += 3)
    {
        const float top = master.topLeft ({ 0, y, 0, 0 }).y;
        ctx.dl->AddLine ({ tl.x + ctx.s (2.0f), top }, { br.x - ctx.s (2.0f), top }, IM_COL32 (0x72, 0x72, 0x70, 0x16),
                         ctx.s (1.0f));
        ctx.dl->AddLine ({ tl.x + ctx.s (2.0f), top + ctx.s (1.0f) }, { br.x - ctx.s (2.0f), top + ctx.s (1.0f) },
                         IM_COL32 (0xf6, 0xf5, 0xef, 0x26), ctx.s (1.0f));
    }
    const auto rail = layout.tapeArea.withHeight (railHeight).reduced (1);
    ctx.dl->AddRectFilled (master.topLeft (rail), master.bottomRight (rail), kRail, ctx.s (2.5f));
    const float inset = ctx.s (0.6f);
    ctx.dl->AddRect ({ tl.x + inset, tl.y + inset }, { br.x - inset, br.y - inset },
                     IM_COL32 (0xed, 0xed, 0xdf, 0xb8), ctx.s (2.5f), 0, ctx.s (0.8f));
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
    const auto r = dw::modulePill (ctx, "##tapePill", master.topLeft (pill), master.bottomRight (pill), "TAPE", on, 0,
                                   style);
    if (live)
    {
        if (r.toggled)
            master.frame.controller.submit (
                Command::setParameterOf ({ Parameter::Kind::masterTapeEnabled, 0, 0 }, on ? 0.0f : 1.0f));
        if (r.labelClicked && master.frame.services.toggleEditor)
            master.frame.services.toggleEditor ({ EditorKind::masterTape, 0 });
        if (r.rightClicked) openMenu (master);
    }
    master.note ("tape", compact ? pill : layout.tapeArea);
    master.note ("tape.enabled", leftPart (pill, 0.2f));
    master.note ("tape.editor", rightPart (pill, 0.2f));

    if (layout.tapeExpandShown && ! layout.tapeExpand.isEmpty())
    {
        dw::ButtonStyle button;
        button.offFill = IM_COL32 (0x3a, 0x3b, 0x3e, 0xff);
        button.offText = layout.tapeExpandEnabled ? IM_COL32 (0xe6, 0xe4, 0xdc, 0xff) : IM_COL32 (0x6a, 0x6a, 0x6c, 0xff);
        button.fontSize = 11.0f;
        const auto clicked = dw::textButton (ctx, "##tapeExpand", master.topLeft (layout.tapeExpand),
                                             master.bottomRight (layout.tapeExpand),
                                             layout.tapeControlsShown ? "-" : "+", false, button);
        if (live && layout.tapeExpandEnabled && clicked.clicked) isExpanded = ! isExpanded;
        master.note ("tape.expand", layout.tapeExpand);
    }
}

void TapeModule::drawControls (MasterContext& master)
{
    auto& ctx = master.ctx();
    const auto& layout = master.layout;
    const auto& binding = master.frame.controller.tape();
    const auto& session = master.frame.session;
    const auto& controls = layout.tapeControls;
    const bool live = master.frame.interactive;
    const bool isAmerican = tape::american (binding, read (session, binding, binding.machine));
    const ImU32 deck = accent (isAmerican);

    const auto machine = [&] (const Rect& local, bool wantAmerican, const char* control, const char* label)
    {
        const auto r = within (controls, local);
        const auto tl = master.topLeft (r), br = master.bottomRight (r);
        const auto id = std::string ("##") + control;
        const bool hovered = dw::hitArea (ctx, id.c_str(), tl, br);
        const bool selected = isAmerican == wantAmerican;
        if (live && ImGui::IsItemClicked (ImGuiMouseButton_Left) && ! selected)
            send (master, binding.machine, binding.params[(std::size_t) binding.machine].enumValues[wantAmerican ? 1u : 0u]);
        ctx.dl->AddRectFilled (tl, br, hovered ? IM_COL32 (0xe4, 0xe2, 0xdc, 0xff) : IM_COL32 (0xd5, 0xd4, 0xce, 0xff),
                               ctx.s (2.0f));
        const float middle = (tl.y + br.y) * 0.5f;
        const ImVec2 lamp { tl.x + ctx.s (6.0f), middle };
        if (selected) ctx.dl->AddCircleFilled (lamp, ctx.s (2.5f), deck, 12);
        else ctx.dl->AddCircle (lamp, ctx.s (2.5f), IM_COL32 (0x77, 0x73, 0x6c, 0xff), 12, ctx.s (0.8f));
        dw::text (ctx, ctx.fonts->pill, ctx.s (8.5f), { tl.x + ctx.s (10.0f), middle - ctx.s (4.5f) },
                  br.x - tl.x - ctx.s (11.0f), kInk, label);
        master.note (control, r);
    };
    machine (layout.tapeSwiss, false, "tape.swiss", "SWISS");
    machine (layout.tapeAmerican, true, "tape.american", "AMERICAN");

    const auto& shown = master.frame.model.tape();
    const auto vu = [&] (const Rect& local, const VuNeedle& needle, const char* control)
    {
        const auto r = within (controls, local);
        if (r.isEmpty()) return;
        auto style = dw::tapeMachineVuStyle();
        style.labelMinWidth = 88.0f;
        dw::needleMeter (ctx, master.topLeft (r), master.bottomRight (r), (needle.position + 1.0f) * 0.5f,
                         dw::tapeMachineVuScale(), style);
        master.note (control, r);
    };
    vu (layout.tapeVuL, shown.recordL, "tape.recordL");
    vu (layout.tapeVuR, shown.recordR, "tape.recordR");

    const bool automaticBias = read (session, binding, binding.autoBias) >= 0.5f;
    dials = { Dial { &binding, binding.input, automaticBias }, Dial { &binding, binding.bias, automaticBias },
              Dial { &binding, binding.output, automaticBias } };
    drawDial (master, layout.tapeInput, binding.input, "tape.input", "INPUT", 0);
    drawDial (master, layout.tapeBias, binding.bias, "tape.bias", "BIAS", 1);
    drawDial (master, layout.tapeOutput, binding.output, "tape.output", "OUTPUT", 2);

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
                           const char* caption, int slot)
{
    auto& ctx = master.ctx();
    const auto& binding = master.frame.controller.tape();
    const auto* param = binding.param (index);
    const auto& controls = master.layout.tapeControls;
    const KnobCell cell { within (controls, local.knob), within (controls, local.label) };
    if (param == nullptr || cell.knob.isEmpty()) return;
    auto& dial = dials[(size_t) slot];
    const bool locked = index == binding.bias && dial.automaticBias;
    const bool live = master.frame.interactive && ! locked;
    const bool isAmerican = tape::american (binding, read (master.frame.session, binding, binding.machine));

    if (! cell.label.isEmpty())
    {
        const auto tl = master.topLeft (cell.label), br = master.bottomRight (cell.label);
        dw::text (ctx, ctx.fonts->caption, ctx.s (8.5f), tl, br.x - tl.x, kInk, caption);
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
            const auto dragged = tape::dialText (dial, r.value);
            std::snprintf (ctx.drag->bubbleText, sizeof (ctx.drag->bubbleText), "%s", dragged.c_str());
            ctx.drag->bubbleAt = { br.x, centre.y };
        }
    }
    master.note (control, dome);

    const Rect valueCell { cell.knob.x, cell.knob.bottom() - kDialValueHeight, cell.knob.w, kDialValueHeight };
    const auto readout = tape::dialText (dial, value);
    dw::ValueCodec codec;
    codec.parse = parseDialEntry;
    codec.user = &dial;
    dw::ValueEntryStyle entryStyle;
    entryStyle.font = ctx.fonts->label;
    entryStyle.fontSize = 8.5f;
    entryStyle.colour = kInk;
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
    const bool isAmerican = tape::american (binding, read (session, binding, binding.machine));

    if (! label.isEmpty())
    {
        const auto tl = master.topLeft (label), br = master.bottomRight (label);
        dw::text (ctx, ctx.fonts->caption, ctx.s (8.5f), tl, br.x - tl.x, kInk, "SPEED (IPS)");
    }
    const auto tl = master.topLeft (box), br = master.bottomRight (box);
    const bool hovered = dw::hitArea (ctx, "##tapeSpeed", tl, br);
    ctx.dl->AddRectFilled (tl, br, hovered ? IM_COL32 (0xea, 0xe8, 0xe3, 0xff) : IM_COL32 (0xde, 0xdc, 0xd7, 0xff),
                           ctx.s (2.0f));
    ctx.dl->AddRect (tl, br, IM_COL32 (0x77, 0x73, 0x6c, 0xff), ctx.s (2.0f), 0, ctx.s (0.8f));
    const float arrow = ctx.s (3.0f);
    const ImVec2 tip { br.x - ctx.s (7.0f), (tl.y + br.y) * 0.5f + arrow * 0.5f };
    ctx.dl->AddTriangleFilled ({ tip.x - arrow, tip.y - arrow }, { tip.x + arrow, tip.y - arrow }, tip, kInk);
    const auto text = tape::speedText (binding, stored, isAmerican);
    dw::text (ctx, ctx.fonts->label, ctx.s (9.5f), { tl.x, (tl.y + br.y) * 0.5f - ctx.s (5.0f) },
              br.x - tl.x - ctx.s (10.0f), kInk, text.c_str());
    if (master.frame.interactive && (ImGui::IsItemClicked (ImGuiMouseButton_Left)
                                     || (hovered && ImGui::IsMouseReleased (ImGuiMouseButton_Right))))
    {
        auto& controller = master.frame.controller;
        const int index = binding.speed;
        master.showMenu (menus::tapeSpeedMenu (binding, stored, isAmerican, [&controller, index] (float value)
        {
            controller.submit (Command::setParameterOf ({ Parameter::Kind::masterTapeParam, 0, index }, value));
        }));
    }
    master.note ("tape.speed", box);
}

void TapeModule::drawLink (MasterContext& master, const Rect& r)
{
    if (r.isEmpty()) return;
    auto& ctx = master.ctx();
    const auto& binding = master.frame.controller.tape();
    const auto& session = master.frame.session;
    const bool linked = read (session, binding, binding.link) >= 0.5f;
    const ImU32 deck = accent (tape::american (binding, read (session, binding, binding.machine)));
    const auto tl = master.topLeft (r.reduced (1)), br = master.bottomRight (r.reduced (1));
    const bool hovered = dw::hitArea (ctx, "##tapeLink", tl, br);
    const bool down = hovered && ImGui::IsItemActive();
    if (master.frame.interactive && ImGui::IsItemClicked (ImGuiMouseButton_Left))
        send (master, binding.link, linked ? 0.0f : 1.0f);

    ctx.dl->AddRectFilled (tl, br, down ? IM_COL32 (0x8f, 0x8e, 0x89, 0xff)
                                        : hovered ? IM_COL32 (0xda, 0xd9, 0xd2, 0xff) : IM_COL32 (0xbb, 0xb9, 0xb1, 0xff),
                           ctx.s (3.0f));
    ctx.dl->AddRect (tl, br, linked ? deck : IM_COL32 (0x66, 0x62, 0x5b, 0xff), ctx.s (3.0f), 0, ctx.s (0.8f));

    const ImU32 lock = linked ? deck : IM_COL32 (0x49, 0x47, 0x44, 0xff);
    const float cx = (tl.x + br.x) * 0.5f, cy = (tl.y + br.y) * 0.5f;
    const float u = ctx.s (1.0f);
    const float left = cx - 3.9f * u, right = cx + 4.1f * u;
    ctx.dl->PathLineTo ({ left, cy + 0.9f * u });
    ctx.dl->PathLineTo ({ left, cy - 3.9f * u });
    ctx.dl->PathBezierCubicCurveTo ({ left, cy - 8.9f * u }, { right, cy - 8.9f * u }, { right, cy - 3.9f * u });
    ctx.dl->PathLineTo ({ right, cy + (linked ? 0.9f : -2.5f) * u });
    ctx.dl->PathStroke (lock, 0, 1.65f * u);
    ctx.dl->AddRectFilled ({ cx - 5.9f * u, cy - 0.7f * u }, { cx + 5.9f * u, cy + 7.1f * u }, lock, 1.3f * u);
    ctx.dl->AddCircleFilled ({ cx, cy + 2.0f * u }, 0.9f * u, IM_COL32 (0xe9, 0xe6, 0xdf, 0xff), 8);
    master.note ("tape.link", r);
}

void TapeModule::openMenu (MasterContext& master)
{
    std::function<void()> openEditor;
    if (const auto toggle = master.frame.services.toggleEditor)
        openEditor = [toggle] { toggle ({ EditorKind::masterTape, 0 }); };
    master.showMenu (menus::tapeMenu (std::move (openEditor)));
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
