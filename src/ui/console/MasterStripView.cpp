#include "MasterStripView.h"

#include "ConsoleMenus.h"
#include "ConsoleParameters.h"
#include "SendsSection.h"
#include "ValueText.h"
#include "../imgui/DuskTheme.h"
#include "../../foundation/Text.h"
#include "../../session/MidiBindings.h"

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

constexpr ImU32 kBodyFill = IM_COL32 (0x20, 0x20, 0x24, 0xff);
constexpr ImU32 kMasterGold = IM_COL32 (0xd0, 0xa0, 0x60, 0xff);
constexpr ImU32 kTubeBlue = IM_COL32 (0x2c, 0x50, 0x60, 0xff);
constexpr ImU32 kTubeEdge = IM_COL32 (0x90, 0xc0, 0xd0, 0xff);
constexpr ImU32 kBakelite = IM_COL32 (0x1a, 0x1a, 0x1c, 0xff);
constexpr ImU32 kCream = IM_COL32 (0xf0, 0xe8, 0xd0, 0xff);
constexpr ImU32 kMonoOn = IM_COL32 (0x80, 0x60, 0x20, 0xff);
constexpr int kEqValueHeight = 14;
const char* const kAutoLabels[] = { "Off", "R", "W", "T" };

const dw::Range& faderRange()
{
    static const auto range = dw::Range::withMidPoint (ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb,
                                                       -12.0f);
    return range;
}

bool parseFader (const char* text, float& value, void*)
{
    const auto typed = text != nullptr ? valuetext::typedFader (text) : std::nullopt;
    if (! typed || ! std::isfinite (*typed)) return false;
    value = static_cast<float> (*typed);
    return true;
}

bool parseEqKnob (const char* text, float& value, void* user)
{
    return text != nullptr && mastereq::parse (static_cast<int> (reinterpret_cast<std::intptr_t> (user)), text, value);
}

// A Tube EQ cell's dial: the square above its value line.
Rect eqDome (const Rect& cell)
{
    const auto well = cell.withTrimmedBottom (kEqValueHeight);
    const int size = std::min (well.w, well.h);
    return { well.x + (well.w - size) / 2, well.y + (well.h - size) / 2, size, size };
}

Rect eqValue (const Rect& cell)
{
    return { cell.x, cell.bottom() - kEqValueHeight, cell.w, kEqValueHeight };
}

const KnobCell& eqCell (const MasterLayout& layout, int control)
{
    switch ((MasterEqControl) control)
    {
        case MasterEqControl::lfBoost: return layout.lfBoost;
        case MasterEqControl::lfAtten: return layout.lfAtten;
        case MasterEqControl::lfFreq: return layout.lfFreq;
        case MasterEqControl::hfBoost: return layout.hfBoost;
        case MasterEqControl::hfBoostFreq: return layout.hfBoostFreq;
        case MasterEqControl::hfAtten: return layout.hfAtten;
        case MasterEqControl::hfAttenFreq:
        case MasterEqControl::count: break;
    }
    return layout.hfAttenFreq;
}

// The two Tube EQ knobs a MIDI binding can drive.
bool learnTarget (int control, MidiBindingTarget& target)
{
    if (control == (int) MasterEqControl::lfBoost) target = MidiBindingTarget::MasterEqLfBoost;
    else if (control == (int) MasterEqControl::hfBoost) target = MidiBindingTarget::MasterEqHfBoost;
    else return false;
    return true;
}

float defaultKnob (int control)
{
    static const MasterBusParams defaults;
    const std::atomic<float>* atoms[] { &defaults.eqLfBoost, &defaults.eqLfAtten, &defaults.eqLfFreq,
                                        &defaults.eqHfBoost, &defaults.eqHfBoostFreq, &defaults.eqHfAtten,
                                        &defaults.eqHfAttenFreq };
    const float stored = atoms[std::clamp (control, 0, (int) MasterEqControl::count - 1)]->load (kRelaxed);
    return mastereq::stepped (control) ? static_cast<float> (masterEqNearestStep ((MasterEqControl) control, stored))
                                       : stored;
}

} // namespace

namespace mastereq
{
const char* caption (int control) noexcept
{
    static constexpr const char* kCaptions[] { "LF BOOST", "LF ATTEN", "LF FREQ", "HF BST", "+ FREQ", "HF CUT",
                                               "- FREQ" };
    return kCaptions[std::clamp (control, 0, (int) MasterEqControl::count - 1)];
}

bool stepped (int control) noexcept
{
    int count = 0;
    return masterEqSteps ((MasterEqControl) control, count) != nullptr;
}

const dw::Range& range (int control)
{
    static const auto gain = dw::Range::withMidPoint (0.0f, 10.0f, 3.0f).withInterval (0.01f);
    static const auto lf = dw::Range (0.0f, 3.0f).withInterval (1.0f);
    static const auto hfBoost = dw::Range (0.0f, 6.0f).withInterval (1.0f);
    static const auto hfAtten = dw::Range (0.0f, 2.0f).withInterval (1.0f);
    switch ((MasterEqControl) control)
    {
        case MasterEqControl::lfFreq: return lf;
        case MasterEqControl::hfBoostFreq: return hfBoost;
        case MasterEqControl::hfAttenFreq: return hfAtten;
        case MasterEqControl::lfBoost:
        case MasterEqControl::lfAtten:
        case MasterEqControl::hfBoost:
        case MasterEqControl::hfAtten:
        case MasterEqControl::count: break;
    }
    return gain;
}

float knobValue (const Session& session, int control)
{
    const float stored = readParameter (session, { Parameter::Kind::masterEqControl, 0, control });
    return stepped (control) ? static_cast<float> (masterEqNearestStep ((MasterEqControl) control, stored)) : stored;
}

float sessionValue (int control, float knob)
{
    int count = 0;
    const float* steps = masterEqSteps ((MasterEqControl) control, count);
    if (steps == nullptr) return knob;
    return steps[std::clamp (static_cast<int> (std::lround (knob)), 0, count - 1)];
}

std::string text (int control, float knob)
{
    if (! stepped (control)) return dusk::text::format ("%.1f", (double) knob);
    return valuetext::masterEqFrequency (sessionValue (control, knob));
}

bool parse (int control, const std::string& typed, float& knob)
{
    const auto trimmed = dusk::text::trim (typed);
    if (stepped (control))
    {
        if (trimmed.empty() || std::strtod (trimmed.c_str(), nullptr) <= 0.0) return false;
        const double hz = valuetext::frequencyFromText (trimmed, 0.0);
        if (! std::isfinite (hz) || hz <= 0.0) return false;
        knob = static_cast<float> (masterEqNearestStep ((MasterEqControl) control, static_cast<float> (hz)));
        return true;
    }
    const char* start = trimmed.c_str() + (! trimmed.empty() && trimmed.front() == '+' ? 1 : 0);
    char* end = nullptr;
    const double value = std::strtod (start, &end);
    if (end == start || ! std::isfinite (value)) return false;
    knob = std::clamp (static_cast<float> (value), 0.0f, 10.0f);
    return true;
}
} // namespace mastereq

ImVec2 MasterContext::topLeft (const Rect& r) const noexcept
{
    return frame.toWindow (static_cast<float> (area.x + r.x), static_cast<float> (area.y + r.y));
}

ImVec2 MasterContext::bottomRight (const Rect& r) const noexcept
{
    return frame.toWindow (static_cast<float> (area.x + r.right()), static_cast<float> (area.y + r.bottom()));
}

std::string MasterContext::id (const std::string& control) const
{
    return "master." + control;
}

void MasterContext::note (const std::string& control, const Rect& r) const
{
    if (! r.isEmpty()) frame.bounds[id (control)] = inConsole (r);
}

void MasterContext::showMenu (dusk::MenuModel menu) const
{
    if (! frame.showMenu || menu.empty()) return;
    menuShown = true;
    const auto at = frame.pointer();
    frame.showMenu (std::move (menu), at.x, at.y);
}

void MasterStripView::setSection (MasterSlot slot, std::unique_ptr<MasterSection> section)
{
    sections[(size_t) slot] = std::move (section);
}

MasterSection* MasterStripView::section (MasterSlot slot) const noexcept
{
    return sections[(size_t) slot].get();
}

MasterLayout MasterStripView::layoutFor (const ConsoleModel& model, const ConsoleController& controller,
                                         const Rect& area) const
{
    MasterLayoutInput input;
    input.width = area.w;
    input.height = area.h;
    input.compact = model.compact();
    input.hasTapeControls = false;
    if (const auto* tape = section (MasterSlot::tape)) tape->layoutInput (input, controller);
    return layoutMaster (input);
}

bool MasterStripView::capturesKeyboard() const noexcept
{
    return typing || std::any_of (sections.begin(), sections.end(), [] (const auto& section)
                                  { return section != nullptr && section->capturesKeyboard(); });
}

void MasterStripView::sessionReplaced()
{
    typing = false;
    faderHeld = false;
    for (auto& section : sections)
        if (section != nullptr) section->sessionReplaced();
}

void MasterStripView::letGo (ConsoleController& controller)
{
    typing = false;
    if (std::exchange (faderHeld, false))
        controller.submit (Command::setControlOf (Strip::master, 0, AutomationParam::FaderDb, Gesture::end));
}

void MasterStripView::sendFader (MasterContext& master, Gesture gesture, float db) const
{
    master.frame.controller.submit (Command::setControlOf (Strip::master, 0, AutomationParam::FaderDb, gesture, db));
}

void MasterStripView::sendParameter (MasterContext& master, Parameter::Kind kind, int sub, float amount) const
{
    master.frame.controller.submit (Command::setParameterOf ({ kind, 0, sub }, amount));
}

void MasterStripView::draw (ConsoleFrame& frame, const Rect& area)
{
    const auto layout = layoutFor (frame.model, frame.controller, area);
    MasterContext master { frame, area, layout };
    master.readLocked = frame.session.master().automationMode.load (kRelaxed) == (int) AutomationMode::Read;
    typing = false;

    ImGui::PushID ("master");
    drawBody (master);
    drawVu (master);
    drawEq (master);
    for (const auto slot : { MasterSlot::comp, MasterSlot::tape })
    {
        if (auto* filled = section (slot)) filled->draw (master);
        else drawPlaceholder (master, slot);
    }
    drawSwitches (master);
    drawFader (master);
    drawMeter (master);
    ImGui::PopID();
}

void MasterStripView::drawBody (MasterContext& master)
{
    auto& ctx = master.ctx();
    const Rect card = Rect { 0, 0, master.area.w, master.area.h }.reduced (4);
    const auto tl = master.topLeft (card), br = master.bottomRight (card);
    ctx.dl->AddRectFilled (tl, br, kBodyFill, ctx.s (5.0f));
    ctx.dl->AddRectFilled (tl, { br.x, tl.y + ctx.s (4.0f) }, kMasterGold, ctx.s (2.0f));
    insetOutline (ctx, tl, br, 0.0f, dw::withAlpha (kMasterGold, 0.55f), 5.0f, 2.0f);

    const auto& r = master.layout.name;
    const auto ntl = master.topLeft (r), nbr = master.bottomRight (r);
    dw::text (ctx, ctx.fonts->titleBold, ctx.s (13.0f), { ntl.x, (ntl.y + nbr.y) * 0.5f - ctx.s (7.0f) }, nbr.x - ntl.x,
              IM_COL32 (255, 255, 255, 255), "MASTER");
}

void MasterStripView::drawVu (MasterContext& master)
{
    const auto& r = master.layout.vu;
    if (r.isEmpty()) return;
    const auto& shown = master.frame.model.master();
    dw::NeedleReading reading;
    reading.deflection = (shown.vuL.position + 1.0f) * 0.5f;
    reading.second = (shown.vuR.position + 1.0f) * 0.5f;
    reading.hasSecond = true;
    reading.peak = shown.vuPeakLit;
    // The scale's numbers are bold and its legend is not, as on the JUCE meter.
    auto style = dw::consoleVuStyle();
    style.font = master.ctx().fonts->captionBold;
    style.legendFont = master.ctx().fonts->caption;
    dw::needleMeter (master.ctx(), master.topLeft (r), master.bottomRight (r), reading, dw::consoleVuScale(), style);
    master.note ("vu", r);
}

void MasterStripView::drawEq (MasterContext& master)
{
    auto& ctx = master.ctx();
    const auto& layout = master.layout;
    const bool on = master.frame.session.master().eqEnabled.load (kRelaxed);
    const bool compact = layout.eqArea.isEmpty();
    const auto& pill = compact ? layout.eqCompactPill : layout.eqHeader;
    if (pill.isEmpty()) return;

    if (! compact)
    {
        const auto tl = master.topLeft (layout.eqArea), br = master.bottomRight (layout.eqArea);
        ctx.dl->AddRectFilled (tl, br, kTubeBlue, ctx.s (3.0f));
        insetOutline (ctx, tl, br, 0.5f, dw::withAlpha (kTubeEdge, 0.45f), 3.0f, 0.8f);
    }

    const auto ptl = master.topLeft (pill), pbr = master.bottomRight (pill);
    const float labelX = master.topLeft ({ layout.headerLabelX, 0, 0, 0 }).x;
    const int defaultSplit = pill.x + static_cast<int> (std::lround (static_cast<float> (pill.w) * 0.2f));
    const int split = compact ? defaultSplit : std::clamp (layout.headerLabelX - 3, pill.x + 1, pill.right());
    const auto lamp = pill.withRight (split);
    const auto editor = pill.withLeft (split);
    dw::PillResult r;
    if (compact)
    {
        dw::PillStyle style;
        style.font = ctx.fonts->pillBold;
        r = headerPill (ctx, "##eqPill", ptl, pbr, "EQ", on, style, labelX);
    }
    else
    {
        dw::ButtonStyle style;
        style.offFill = kTubeBlue;
        style.border = false;
        const auto lampEnd = master.bottomRight (lamp);
        const auto light = dw::textButton (ctx, "##eqLight", ptl, lampEnd, "", false, style);
        const auto title = dw::textButton (ctx, "##eqEditor", master.topLeft (editor), pbr, "", false, style);
        r.toggled = light.clicked;
        r.labelClicked = title.clicked;
        r.rightClicked = light.rightClicked || title.rightClicked;

        const float radius = std::min (ctx.s (4.5f), (lampEnd.x - ptl.x) * 0.5f);
        const ImVec2 centre { std::min (ptl.x + (pbr.x - ptl.x) * 0.1f, lampEnd.x - radius), (ptl.y + pbr.y) * 0.5f };
        ctx.dl->AddCircleFilled (centre, radius + ctx.s (1.0f), ctx.theme->ledRing, 16);
        ctx.dl->AddCircleFilled (centre, radius, on ? ctx.theme->lampOn : ctx.theme->ledOff, 16);
        if (on)
            ctx.dl->AddCircleFilled ({ centre.x, centre.y - radius * 0.3f }, radius * 0.45f,
                                    dw::withAlpha (dw::brighter (ctx.theme->lampOn, 0.8f), 0.55f), 12);
        headerLegend (ctx, ctx.fonts->pillBold, ctx.s (10.5f), labelX, ptl.y, pbr.y, pbr.x - ctx.s (3.0f) - labelX,
                      on ? ctx.theme->textBright : ctx.theme->pillTextBare, "EQ");
    }
    if (master.frame.interactive)
    {
        if (r.toggled) sendParameter (master, Parameter::Kind::masterEqEnabled, 0, on ? 0.0f : 1.0f);
        if (r.labelClicked && master.frame.services.toggleEditor)
            master.frame.services.toggleEditor ({ EditorKind::masterEq, 0 });
        if (r.rightClicked) openEqMenu (master);
    }
    master.note ("eq", compact ? pill : layout.eqArea);
    master.note ("eq.enabled", lamp);
    master.note ("eq.editor", editor);

    if (! compact)
        for (int control = 0; control < (int) MasterEqControl::count; ++control)
            drawEqKnob (master, control);
}

void MasterStripView::drawEqKnob (MasterContext& master, int control)
{
    const auto& cell = eqCell (master.layout, control);
    if (cell.knob.isEmpty()) return;
    auto& ctx = master.ctx();
    const bool live = master.frame.interactive;
    const auto name = std::string ("eq.") + masterEqName ((MasterEqControl) control);

    if (! cell.label.isEmpty())
    {
        const auto tl = master.topLeft (cell.label), br = master.bottomRight (cell.label);
        // The caption squeezes inside 5 px side borders.
        const float border = ctx.s (5.0f);
        sends::fittedText (ctx, ctx.fonts->pillBold, ctx.s (10.5f), { tl.x + border, tl.y }, { br.x - border, br.y }, kCream,
                           mastereq::caption (control));
    }

    const float value = mastereq::knobValue (master.frame.session, control);
    const auto dome = eqDome (cell.knob);
    const auto tl = master.topLeft (dome), br = master.bottomRight (dome);
    dw::KnobStyle style;
    style.fill = kBakelite;
    const auto id = "##" + name;
    const auto r = dw::knob (ctx, id.c_str(), { (tl.x + br.x) * 0.5f, (tl.y + br.y) * 0.5f },
                             std::max (ctx.s (4.0f), (br.x - tl.x) * 0.5f), value,
                             mastereq::range (control), defaultKnob (control), style);
    if (live && r.changed)
        sendParameter (master, Parameter::Kind::masterEqControl, control, mastereq::sessionValue (control, r.value));
    MidiBindingTarget target {};
    if (live && r.rightClicked && learnTarget (control, target))
        master.showMenu (menus::learnMenu (master.frame.session, target, 0));
    if (r.dragging && ctx.drag != nullptr)
    {
        const auto dragged = mastereq::text (control, r.value);
        std::snprintf (ctx.drag->bubbleText, sizeof (ctx.drag->bubbleText), "%s", dragged.c_str());
        ctx.drag->bubbleAt = { br.x, (tl.y + br.y) * 0.5f };
    }
    master.note (name, dome);

    const auto valueCell = eqValue (cell.knob);
    const auto readout = mastereq::text (control, value);
    dw::ValueCodec codec;
    codec.parse = parseEqKnob;
    codec.user = reinterpret_cast<void*> (static_cast<std::intptr_t> (control));
    dw::ValueEntryStyle entryStyle;
    entryStyle.font = ctx.fonts->valueLarge;
    entryStyle.fontSize = 15.0f;
    entryStyle.minFit = 0.7f;
    entryStyle.colour = mastereq::stepped (control) ? kCream : IM_COL32 (0xd0, 0xd0, 0xd0, 0xff);
    auto entryCtx = ctx;
    if (! live) entryCtx.entry = nullptr;
    const auto valueId = id + ".value";
    const auto typed = dw::valueEntry (entryCtx, valueId.c_str(), master.topLeft (valueCell),
                                       master.bottomRight (valueCell), value, readout.c_str(), codec, entryStyle);
    typing = typing || typed.editing;
    if (live && typed.committed)
        sendParameter (master, Parameter::Kind::masterEqControl, control, mastereq::sessionValue (control, typed.value));
    master.note (name + ".value", valueCell);
}

void MasterStripView::drawPlaceholder (MasterContext& master, MasterSlot slot)
{
    auto& ctx = master.ctx();
    const auto& layout = master.layout;
    const auto& palette = imgui::consolePalette();
    const bool comp = slot == MasterSlot::comp;
    const auto& full = comp ? layout.compArea : layout.tapeArea;
    const bool compact = full.isEmpty();
    const auto& area = compact ? (comp ? layout.compCompactPill : layout.tapeCompactPill) : full;
    if (area.isEmpty()) return;

    const ImU32 fill = comp ? palette.compFill : IM_COL32 (0xd6, 0xd4, 0xce, 0xff);
    const ImU32 ink = comp ? palette.compGold : IM_COL32 (0x28, 0x28, 0x24, 0xff);
    const auto tl = master.topLeft (area), br = master.bottomRight (area);
    ctx.dl->AddRectFilled (tl, br, fill, ctx.s (3.0f));
    ctx.dl->AddRect (tl, br, dw::withAlpha (ink, 0.4f), ctx.s (3.0f), 0, ctx.s (0.8f));
    const auto& header = compact ? area : (comp ? layout.compHeader : layout.tapeHeader);
    const auto htl = master.topLeft (header), hbr = master.bottomRight (header);
    const float labelX = master.topLeft ({ layout.headerLabelX, 0, 0, 0 }).x;
    headerLegend (ctx, ctx.fonts->pillBold, ctx.s (10.5f), labelX, htl.y, hbr.y, hbr.x - ctx.s (3.0f) - labelX,
                  dw::withAlpha (ink, 0.7f), comp ? "COMP" : "TAPE");
    const char* group = comp ? "comp" : "tape";
    if (master.frame.interactive)
    {
        dw::hitArea (ctx, comp ? "##compEditor" : "##tapeEditor", htl, hbr);
        if (ImGui::IsItemClicked (ImGuiMouseButton_Left) && master.frame.services.toggleEditor)
            master.frame.services.toggleEditor ({ comp ? EditorKind::masterComp : EditorKind::masterTape, 0 });
    }
    master.note (group, area);
    master.note (std::string (group) + ".editor", header);

    if (comp && ! layout.compMeter.isEmpty())
        ctx.dl->AddRectFilled (master.topLeft (layout.compMeter), master.bottomRight (layout.compMeter),
                               ctx.theme->grBack, ctx.s (1.5f));
}

void MasterStripView::drawSwitches (MasterContext& master)
{
    const auto& palette = imgui::consolePalette();
    auto& ctx = master.ctx();
    const auto& layout = master.layout;
    const auto& params = master.frame.session.master();
    const bool live = master.frame.interactive;
    const int mode = std::clamp (params.automationMode.load (kRelaxed), 0, 3);

    if (! layout.mute.isEmpty())
    {
        const bool mute = params.mute.load (kRelaxed);
        dw::ButtonStyle style;
        style.onFill = palette.muteOn;
        style.offFill = kSwitchOffFill;
        style.offText = kSwitchLegend;
        style.onText = kSwitchLegend;
        style.fontSize = buttonLegendSize (layout.mute.h);
        const auto r = outlinedButton (ctx, "##mute", master.topLeft (layout.mute), master.bottomRight (layout.mute),
                                       "M", mute, style);
        if (live && r.clicked) sendParameter (master, Parameter::Kind::masterMute, 0, mute ? 0.0f : 1.0f);
        master.note ("mute", layout.mute);
    }
    if (! layout.autoMode.isEmpty())
    {
        dw::ButtonStyle style;
        style.fontSize = buttonLegendSize (layout.autoMode.h);
        style.offFill = kClearFill;
        style.offText = IM_COL32 (0x90, 0x90, 0x94, 0xff);
        const auto r = outlinedButton (ctx, "##automation", master.topLeft (layout.autoMode),
                                       master.bottomRight (layout.autoMode), kAutoLabels[mode], false, style);
        if (live && (r.clicked || r.rightClicked))
        {
            auto& controller = master.frame.controller;
            master.showMenu (menus::automationMenu (mode, [&controller] (int picked)
            {
                controller.submit (Command::setParameterOf ({ Parameter::Kind::masterAutomationMode, 0, 0 }, (float) picked));
            }));
        }
        master.note ("automation", layout.autoMode);
    }
    if (! layout.monoStereo.isEmpty())
    {
        const bool mono = params.monoSum.load (kRelaxed);
        dw::ButtonStyle style;
        style.onFill = kMonoOn;
        style.offFill = kSwitchOffFill;
        style.offText = kSwitchLegend;
        style.onText = kSwitchLegend;
        style.fontSize = buttonLegendSize (layout.monoStereo.h);
        const auto r = outlinedButton (ctx, "##mono", master.topLeft (layout.monoStereo),
                                       master.bottomRight (layout.monoStereo), mono ? "MONO" : "STEREO", mono, style);
        if (live && r.clicked) sendParameter (master, Parameter::Kind::masterMono, 0, mono ? 0.0f : 1.0f);
        master.note ("mono", layout.monoStereo);
    }
}

void MasterStripView::drawFader (MasterContext& master)
{
    auto& ctx = master.ctx();
    const auto& layout = master.layout;
    const auto& shown = master.frame.model.master();
    const bool live = master.frame.interactive && ! master.readLocked;
    bool faderDragging = false;

    if (! layout.fader.isEmpty())
    {
        const auto text = valuetext::fader (shown.faderDb);
        dw::FaderStyle style;
        style.valueText = text.c_str();
        const auto scale = takeFaderScale (style);
        const auto r = dw::fader (ctx, "##fader", master.topLeft (layout.fader), master.bottomRight (layout.fader),
                                  shown.faderDb, faderRange(), 0.0f, style);
        faderDragging = r.dragging;
        drawOutputFaderScale (ctx, master.topLeft (layout.fader), master.bottomRight (layout.fader), faderRange(), style,
                              scale, r.value);
        if (live)
        {
            if (r.dragging && ! faderHeld)
            {
                faderHeld = true;
                sendFader (master, Gesture::begin, shown.faderDb);
            }
            if (r.changed)
            {
                if (! faderHeld) sendFader (master, Gesture::begin, shown.faderDb);
                sendFader (master, Gesture::value, r.value);
                if (! faderHeld) sendFader (master, Gesture::end, 0.0f);
            }
        }
        if (master.frame.interactive && r.rightClicked)
            master.showMenu (menus::learnMenu (master.frame.session, MidiBindingTarget::MasterFader, 0));
        master.note ("fader", layout.fader);
    }
    // Outside the fader's own block, so a drag ends with its release even when the
    // layout lost the fader under it.
    if (faderHeld && ! faderDragging)
    {
        faderHeld = false;
        sendFader (master, Gesture::end, 0.0f);
    }

    if (! layout.faderValue.isEmpty())
    {
        const auto text = valuetext::faderReadout (shown.faderDb);
        dw::ValueCodec codec;
        codec.parse = parseFader;
        auto readoutCtx = ctx;
        if (! live) readoutCtx.entry = nullptr;
        // The JUCE readout squeezes a long value to three quarters; this one sets it smaller.
        dw::ValueEntryStyle style;
        style.font = ctx.fonts->titleBold;
        style.fontSize = kFaderReadoutSize;
        style.minFit = 0.75f;
        const auto r = dw::valueEntry (readoutCtx, "##faderValue", master.topLeft (layout.faderValue),
                                       master.bottomRight (layout.faderValue), shown.faderDb, text.c_str(), codec,
                                       style);
        typing = typing || r.editing;
        if (live && r.committed)
        {
            const float db = std::clamp (r.value, ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb);
            sendFader (master, Gesture::begin, shown.faderDb);
            sendFader (master, Gesture::value, db);
            sendFader (master, Gesture::end, 0.0f);
        }
        master.note ("fader.value", layout.faderValue);
    }
}

void MasterStripView::drawMeter (MasterContext& master)
{
    auto& ctx = master.ctx();
    const auto& layout = master.layout;
    const auto& shown = master.frame.model.master();
    if (! layout.meter.isEmpty())
    {
        const auto tl = master.topLeft (layout.meter), br = master.bottomRight (layout.meter);
        const float half = (br.x - tl.x - ctx.s (1.0f)) * 0.5f;
        dw::meter (ctx, tl, { tl.x + half, br.y }, shown.meterL.displayed, shown.meterL.peak);
        dw::meter (ctx, { br.x - half, tl.y }, br, shown.meterR.displayed, shown.meterR.peak);
        master.note ("meter", layout.meter);
    }
    if (! layout.peakReadout.isEmpty())
    {
        const auto tl = master.topLeft (layout.peakReadout), br = master.bottomRight (layout.peakReadout);
        const float hold = std::max (shown.meterL.peak, shown.meterR.peak);
        drawPeakReadout (ctx, tl, br, 11.0f, hold, shown.peakReadout.text);
        master.note ("peak", layout.peakReadout);
    }
}

void MasterStripView::openEqMenu (MasterContext& master)
{
    master.showMenu (menus::masterEqSectionMenu (master.frame.controller, master.frame.services));
}

void MasterStripView::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model,
                             const ConsoleController& controller) const
{
    const auto& params = session.master();
    const auto& shown = model.master();
    const auto meterStep = [] (float db) { return static_cast<int> (std::lround (std::max (db, -100.0f) * 2.0f)); };
    const auto needleStep = [] (float position) { return static_cast<int> (std::lround (position * 512.0f)); };
    hash.add (params.automationMode.load (kRelaxed)).add (params.eqEnabled.load (kRelaxed))
        .add (params.compEnabled.load (kRelaxed)).add (params.tapeEnabled.load (kRelaxed))
        .add (params.mute.load (kRelaxed)).add (params.monoSum.load (kRelaxed));
    for (int control = 0; control < (int) MasterEqControl::count; ++control)
        hash.add (mastereq::knobValue (session, control));
    hash.add (meterStep (shown.meterL.displayed)).add (meterStep (shown.meterL.peak))
        .add (meterStep (shown.meterR.displayed)).add (meterStep (shown.meterR.peak))
        .add (std::string (shown.peakReadout.text))
        .add (needleStep (shown.vuL.position)).add (needleStep (shown.vuR.position)).add (shown.vuPeakLit)
        .add (shown.faderDb).add (typing).add (faderHeld);
    for (const auto& section : sections)
        if (section != nullptr) section->stamp (hash, session, model, controller);
}
} // namespace duskstudio::console
