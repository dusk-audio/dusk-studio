#include "MasteringPageView.h"

#include "PanelText.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;
namespace ms = mastering;
using Control = MasteringPageView::Control;

constexpr std::uint32_t kPageFill = 0xff0d0d0f;
constexpr std::uint32_t kButtonFill = 0xff263238;
constexpr std::uint32_t kButtonText = 0xffffffff;
constexpr std::uint32_t kResetFill = 0xff202024;
constexpr std::uint32_t kResetText = 0xffd0d0d0;
constexpr std::uint32_t kExportFill = 0xff2a3a48;
constexpr std::uint32_t kExportText = 0xffd0e0f0;
constexpr std::uint32_t kEdge = 0xff8e989b;
constexpr std::uint32_t kPickerFill = 0xff1c2026;
constexpr std::uint32_t kSourceText = 0xffd0d0d0;
constexpr std::uint32_t kClockText = 0xffe0e0e0;
constexpr std::uint32_t kGrText = 0xff909094;
constexpr std::uint32_t kCellText = 0xffd0d0d0;
constexpr std::uint32_t kCaptionText = 0xff707074;
constexpr std::uint32_t kClusterFill = 0xff19191f;
constexpr std::uint32_t kClusterEdge = 0xff44485a;
constexpr std::uint32_t kWaveFill = 0xff0e0e10;
constexpr std::uint32_t kWaveEdge = 0xff2a2a32;
constexpr std::uint32_t kWaveCentre = 0xff202028;
constexpr std::uint32_t kWavePlayed = 0xff7ab0ee;
constexpr std::uint32_t kWaveAhead = 0xff3c5c84;
constexpr std::uint32_t kWaveMessage = 0xff707074;
constexpr std::uint32_t kRulerTick = 0xff34343e;
constexpr std::uint32_t kRulerText = 0xff707078;
constexpr std::uint32_t kPlayhead = 0xffff5555;
constexpr std::uint32_t kPlayheadFlag = 0xffff7777;
constexpr std::uint32_t kTipFill = 0xff202028;
constexpr std::uint32_t kTipText = 0xffe0e0e0;
constexpr double kTooltipDelay = 0.6;

constexpr const char* kResetTip = "Reset integrated LUFS history";
constexpr const char* kTargetTip = "Streaming / broadcast loudness target. When set, the I-LUFS cell glows green "
                                   "inside +/-0.5 LU of the target, yellow inside +/-2 LU, red beyond - and the TP "
                                   "cell glows red if the true peak exceeds the platform's ceiling.";
constexpr const char* kPickerTip = "Select a mastering module in a compact window.";

ImU32 rgba (std::uint32_t c, float alpha = 1.0f)
{
    const auto a = static_cast<int> (std::lround (static_cast<float> (c >> 24) * std::clamp (alpha, 0.0f, 1.0f)));
    return IM_COL32 ((c >> 16) & 255, (c >> 8) & 255, c & 255, a);
}

std::uint32_t lighter (std::uint32_t c, float amount)
{
    auto result = c & 0xff000000;
    for (const unsigned shift : { 0u, 8u, 16u })
    {
        const float channel = static_cast<float> ((c >> shift) & 255);
        result |= static_cast<std::uint32_t> (std::lround (channel + (255.0f - channel) * amount)) << shift;
    }
    return result;
}

// The cover's darkness in steps the eye cannot tell apart, so the stamp holds still.
int coverStep (float alpha) noexcept
{
    return static_cast<int> (std::lround (std::clamp (alpha, 0.0f, 1.0f) * 64.0f));
}

ImFont* face (ImFont* preferred)
{
    return preferred != nullptr ? preferred : ImGui::GetFont();
}

constexpr bool contains (const ms::Rect& r, float x, float y) noexcept
{
    return ! r.isEmpty() && x >= static_cast<float> (r.x) && x < static_cast<float> (r.right())
        && y >= static_cast<float> (r.y) && y < static_cast<float> (r.bottom());
}

std::string nodeId (Control control)
{
    return std::string ("mastering.") + MasteringPageView::controlName (control);
}
} // namespace

MasteringPageView::MasteringPageView (MasteringPageServices s) : services (std::move (s)) {}

const char* MasteringPageView::controlName (Control control) noexcept
{
    switch (control)
    {
        case Control::load:          return "load";
        case Control::loadLatest:    return "load-latest";
        case Control::exportMaster:  return "export";
        case Control::rewind:        return "rewind";
        case Control::play:          return "play";
        case Control::stop:          return "stop";
        case Control::resetLoudness: return "reset-loudness";
        case Control::target:        return "target";
        case Control::compactPicker: return "compact-picker";
        case Control::waveform:      return "waveform";
    }
    return "";
}

ImVec2 MasteringPageView::preferredSize() const
{
    if (size.x <= 0.0f || size.y <= 0.0f)
        return { static_cast<float> (ms::sideBySideWindowWidth (0)), 700.0f };
    return { size.x / scale, size.y / scale };
}

MasteringPageState MasteringPageView::readState() const
{
    return services.state ? services.state() : MasteringPageState {};
}

float MasteringPageView::coverDim() const
{
    return services.coverDim ? services.coverDim() : 0.0f;
}

bool MasteringPageView::enabled (Control control) const
{
    if (control == Control::play) return state.loaded && ! state.playing;
    if (control == Control::stop) return state.playing;
    if (control == Control::waveform)
        return state.loaded && state.length > 0 && state.waveform.state != dusk::audio::WaveformSource::State::Empty;
    return true;
}

std::optional<ms::Rect> MasteringPageView::rectFor (Control control) const
{
    const auto placed = [] (const ms::Placed& p) -> std::optional<ms::Rect>
    {
        if (! p.shown || p.bounds.isEmpty()) return std::nullopt;
        return p.bounds;
    };
    const auto whole = [] (const ms::Rect& r) -> std::optional<ms::Rect>
    {
        if (r.isEmpty()) return std::nullopt;
        return r;
    };
    switch (control)
    {
        case Control::load:          return whole (layout.load);
        case Control::loadLatest:    return whole (layout.loadLatest);
        case Control::exportMaster:  return whole (layout.exportMaster);
        case Control::rewind:        return placed (layout.rewind);
        case Control::play:          return placed (layout.play);
        case Control::stop:          return placed (layout.stop);
        case Control::resetLoudness: return placed (layout.resetLoudness);
        case Control::target:        return placed (layout.target);
        case Control::compactPicker: return layout.compact ? whole (layout.compactPicker) : std::nullopt;
        case Control::waveform:      return whole (layout.waveform);
    }
    return std::nullopt;
}

std::optional<std::string> MasteringPageView::tooltipFor (Control control) const
{
    if (control == Control::resetLoudness) return std::string (kResetTip);
    if (control == Control::target) return std::string (kTargetTip);
    if (control == Control::compactPicker) return std::string (kPickerTip);
    return std::nullopt;
}

void MasteringPageView::activate (Control control)
{
    const auto call = [] (const std::function<void()>& f) { if (f) f(); };
    switch (control)
    {
        case Control::load:          call (services.load); break;
        case Control::loadLatest:    call (services.loadLatest); break;
        case Control::rewind:        call (services.rewind); break;
        case Control::play:          call (services.play); break;
        case Control::stop:          call (services.stop); break;
        case Control::resetLoudness: call (services.resetLoudness); break;
        case Control::exportMaster:
            if (services.exportMaster)
                services.exportMaster (static_cast<float> (layout.exportMaster.x),
                                       static_cast<float> (layout.exportMaster.bottom()));
            break;
        case Control::target:
        case Control::compactPicker: openMenu (control); break;
        case Control::waveform:      break;
    }
}

void MasteringPageView::openMenu (Control control)
{
    const auto r = rectFor (control);
    if (! r || ! services.showMenu) return;
    dusk::MenuModel menu;
    if (control == Control::target)
    {
        menu.presentation = std::make_shared<dusk::MenuModel::Presentation>();
        const int current = ms::clampTarget (state.target);
        for (int i = 0; i < ms::kNumTargets; ++i)
            menu.addItem (i + 1, ms::targetLabel (i), true, i == current,
                          [set = services.setTarget, i] { if (set) set (i); });
    }
    else
    {
        for (int i = 0; i < ms::kNumModules; ++i)
            menu.addItem (i + 1, ms::kModuleNames[static_cast<std::size_t> (i)], true, i == state.compactModule,
                          [set = services.setCompactModule, i] { if (set) set (i); });
    }
    services.showMenu (std::move (menu), static_cast<float> (r->x), static_cast<float> (r->bottom()));
}

ImVec2 MasteringPageView::toWindow (float x, float y) const
{
    return { origin.x + x * scale, origin.y + y * scale };
}

ImVec2 MasteringPageView::toWindow (const ms::Rect& r, bool bottomRight) const
{
    return bottomRight ? toWindow (static_cast<float> (r.right()), static_cast<float> (r.bottom()))
                       : toWindow (static_cast<float> (r.x), static_cast<float> (r.y));
}

std::optional<std::uint64_t> MasteringPageView::liveStamp()
{
    state = readState();
    StampHash hash;
    hash.add (size.x).add (size.y).add (scale).add (coverStep (coverDim())).add (hovered).add (armed)
        .add (shownTooltip).add (state.source).add (state.loaded).add (state.playing).add (state.compactModule)
        .add (ms::clockText (state.playhead, state.sampleRate))
        .add (ms::gainReductionText (state.compGrDb, state.limiterGrDb))
        .add (ms::loudnessText ("M", state.momentary)).add (ms::loudnessText ("S", state.shortTerm))
        .add (ms::loudnessText ("I", state.integrated)).add (ms::truePeakText (state.truePeak))
        .add (ms::clampTarget (state.target))
        .add (ms::integratedCellColour (state.target, state.integrated))
        .add (ms::truePeakCellColour (state.target, state.truePeak))
        .add (state.waveform.state)
        .add (reinterpret_cast<std::uintptr_t> (state.waveform.peaks.get()));
    if (state.waveform.peaks != nullptr)
        hash.add (ms::playheadX (ms::waveformPlot (layout.waveform), state.playhead, state.sampleRate,
                                 state.waveform.peaks->durationSeconds()));
    // A tooltip waits for a frame after its delay.
    if (hovered >= 0 && shownTooltip.empty() && tooltipFor (static_cast<Control> (hovered)))
        return std::nullopt;
    return hash.value;
}

void MasteringPageView::takePointer()
{
    const bool live = coverDim() <= 0.0f;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool valid = ImGui::IsMousePosValid (&mouse);
    const float x = (mouse.x - origin.x) / scale, y = (mouse.y - origin.y) / scale;

    int over = -1;
    if (live && valid)
        for (int i = 0; i < kNumControls && over < 0; ++i)
        {
            const auto control = static_cast<Control> (i);
            if (const auto r = rectFor (control); r && contains (*r, x, y) && enabled (control))
                over = i;
        }
    if (over != hovered)
        hoverSince = ImGui::GetTime();
    hovered = over;

    if (live && ImGui::IsMouseClicked (ImGuiMouseButton_Left))
    {
        armed = over;
        if (over == static_cast<int> (Control::target) || over == static_cast<int> (Control::compactPicker))
        {
            armed = -1;
            openMenu (static_cast<Control> (over));
        }
        else if (over == static_cast<int> (Control::waveform))
        {
            armed = -1;
            if (services.seek)
                services.seek (ms::seekFrame (static_cast<int> (std::floor (x)), ms::waveformPlot (layout.waveform),
                                              state.length));
        }
    }
    if (ImGui::IsMouseReleased (ImGuiMouseButton_Left))
    {
        const int released = std::exchange (armed, -1);
        if (live && released >= 0 && released == over)
            activate (static_cast<Control> (released));
    }

    std::string tip;
    if (hovered >= 0 && ! ImGui::IsMouseDown (ImGuiMouseButton_Left)
        && ImGui::GetTime() - hoverSince >= kTooltipDelay)
        tip = tooltipFor (static_cast<Control> (hovered)).value_or (std::string());
    shownTooltip = tip;
    tooltipControl = tip.empty() ? -1 : hovered;
}

void MasteringPageView::draw (dw::Context& ctx, ImVec2 at, ImVec2 bounds)
{
    origin = at;
    size = bounds;
    scale = std::max (0.01f, ctx.scale);
    state = readState();
    glyphs = {};
    layout = ms::layoutPage (static_cast<int> (std::floor (size.x / scale)),
                             static_cast<int> (std::floor (size.y / scale)));

    takePointer();

    auto* dl = ctx.dl;
    dl->AddRectFilled (at, { at.x + bounds.x, at.y + bounds.y }, rgba (kPageFill));

    drawButton (ctx, Control::load, "Load mix...", kButtonFill, kButtonText);
    drawButton (ctx, Control::loadLatest, "Load latest mixdown", kButtonFill, kButtonText);
    drawButton (ctx, Control::exportMaster, "Export master...", kExportFill, kExportText);
    if (! layout.source.isEmpty())
    {
        ImFont* const font = face (nameFace (*ctx.fonts));
        const float textSize = ctx.s (13.0f);
        const auto tl = toWindow (layout.source, false);
        const auto br = toWindow (layout.source, true);
        const auto shown = panelText (state.source, font, textSize, br.x - tl.x, "...");
        dl->AddText (font, textSize, { std::round (tl.x), std::round ((tl.y + br.y - textSize) * 0.5f) },
                     rgba (kSourceText), shown.c_str());
        glyphs.add (font, shown);
    }

    drawButton (ctx, Control::rewind, "|<<", kButtonFill, kButtonText);
    drawButton (ctx, Control::play, "Play", kButtonFill, kButtonText);
    drawButton (ctx, Control::stop, "Stop", kButtonFill, kButtonText);
    drawReadouts (ctx);
    drawButton (ctx, Control::resetLoudness, "Reset I", kResetFill, kResetText);
    drawPicker (ctx, Control::target, ms::targetLabel (state.target));
    if (layout.compact)
        drawPicker (ctx, Control::compactPicker,
                    ms::kModuleNames[static_cast<std::size_t> (std::clamp (state.compactModule, 0, ms::kNumModules - 1))]);
    drawWaveform (ctx);
    drawTooltip (ctx);

    if (services.passKeysOn)
        services.passKeysOn();
}

void MasteringPageView::drawButton (const dw::Context& ctx, Control control, const char* label, std::uint32_t fill,
                                    std::uint32_t text) const
{
    const auto r = rectFor (control);
    if (! r) return;
    const int index = static_cast<int> (control);
    const bool on = enabled (control);
    const bool down = on && armed == index && hovered == index;
    const float alpha = on ? 1.0f : 0.5f;
    const auto shade = down ? lighter (fill, 0.20f) : hovered == index ? lighter (fill, 0.05f) : fill;
    const auto tl = toWindow (*r, false);
    const auto br = toWindow (*r, true);
    auto* dl = ctx.dl;
    dl->AddRectFilled (tl, br, rgba (shade, alpha), ctx.s (4.0f));
    dl->AddRect ({ tl.x + 0.5f, tl.y + 0.5f }, { br.x - 0.5f, br.y - 0.5f }, rgba (kEdge, alpha), ctx.s (4.0f), 0,
                 ctx.s (1.0f));
    dw::text (ctx, face (ctx.fonts->title), ctx.s (13.0f), { tl.x, (tl.y + br.y - ctx.s (13.0f)) * 0.5f },
              br.x - tl.x, rgba (text, alpha), label);
}

void MasteringPageView::drawPicker (const dw::Context& ctx, Control control, const std::string& label)
{
    const auto r = rectFor (control);
    if (! r) return;
    const auto tl = toWindow (*r, false);
    const auto br = toWindow (*r, true);
    auto* dl = ctx.dl;
    const bool over = hovered == static_cast<int> (control);
    dl->AddRectFilled (tl, br, rgba (over ? lighter (kPickerFill, 0.05f) : kPickerFill), ctx.s (3.0f));
    dl->AddRect ({ tl.x + 0.5f, tl.y + 0.5f }, { br.x - 0.5f, br.y - 0.5f }, rgba (kEdge), ctx.s (3.0f), 0,
                 ctx.s (1.0f));
    const float arrow = ctx.s (5.0f);
    const float arrowX = br.x - ctx.s (14.0f);
    const float midY = (tl.y + br.y) * 0.5f;
    dl->AddTriangleFilled ({ arrowX - arrow, midY - arrow * 0.5f }, { arrowX + arrow, midY - arrow * 0.5f },
                           { arrowX, midY + arrow * 0.5f }, rgba (kButtonText));
    ImFont* const font = face (ctx.fonts->title);
    const float textSize = ctx.s (13.0f);
    const float inset = ctx.s (6.0f);
    const auto shown = panelText (label, font, textSize, arrowX - arrow - tl.x - inset * 2.0f, "...");
    dl->AddText (font, textSize, { std::round (tl.x + inset), std::round (midY - textSize * 0.5f) },
                 rgba (kButtonText), shown.c_str());
    glyphs.add (font, shown);
}

// At the control, in the page's own window: a tooltip of the shell's would sit under
// this window.
void MasteringPageView::drawTooltip (const dw::Context& ctx)
{
    if (shownTooltip.empty() || tooltipControl < 0) return;
    const auto r = rectFor (static_cast<Control> (tooltipControl));
    if (! r) return;
    ImFont* const font = face (ctx.fonts->title);
    const float textSize = ctx.s (13.0f);
    const float pad = ctx.s (6.0f);
    const float wrap = ctx.s (300.0f);
    const auto text = font->CalcTextSizeA (textSize, wrap, wrap, shownTooltip.c_str());
    const auto box = ms::tooltipBox (layout, *r, static_cast<int> (std::ceil ((text.x + 2.0f * pad) / scale)),
                                     static_cast<int> (std::ceil ((text.y + 2.0f * pad) / scale)),
                                     static_cast<int> (std::floor (size.x / scale)),
                                     static_cast<int> (std::floor (size.y / scale)));
    const auto tl = toWindow (box, false);
    const auto br = toWindow (box, true);
    auto* dl = ctx.dl;
    dl->AddRectFilled (tl, br, rgba (kTipFill), ctx.s (3.0f));
    dl->AddRect ({ tl.x + 0.5f, tl.y + 0.5f }, { br.x - 0.5f, br.y - 0.5f }, rgba (kEdge), ctx.s (3.0f), 0,
                 ctx.s (1.0f));
    dl->AddText (font, textSize, { std::round (tl.x + pad), std::round (tl.y + pad) }, rgba (kTipText),
                 shownTooltip.c_str(), nullptr, wrap);
    glyphs.add (font, shownTooltip);
}

void MasteringPageView::drawReadouts (const dw::Context& ctx)
{
    auto* dl = ctx.dl;
    const auto readout = [&] (const ms::Placed& p, const std::string& text, std::uint32_t colour, ImFont* font,
                              float textSize, dw::Align align = dw::Align::centre)
    {
        if (! p.shown || p.bounds.isEmpty()) return;
        const auto tl = toWindow (p.bounds, false);
        const auto br = toWindow (p.bounds, true);
        dw::text (ctx, face (font), ctx.s (textSize), { tl.x, (tl.y + br.y - ctx.s (textSize)) * 0.5f }, br.x - tl.x,
                  rgba (colour), text.c_str(), align);
    };
    const auto cell = [&] (const ms::Placed& p, std::uint32_t fill)
    {
        if (! p.shown || p.bounds.isEmpty()) return;
        dl->AddRectFilled (toWindow (p.bounds, false), toWindow (p.bounds, true), rgba (fill));
    };

    readout (layout.clock, ms::clockText (state.playhead, state.sampleRate), kClockText, ctx.fonts->valueLarge, 14.0f);

    if (! layout.loudnessCluster.isEmpty())
    {
        const auto tl = toWindow (layout.loudnessCluster, false);
        const auto br = toWindow (layout.loudnessCluster, true);
        dl->AddRectFilled (tl, br, rgba (kClusterFill), ctx.s (4.0f));
        dl->AddRect (tl, br, rgba (kClusterEdge), ctx.s (4.0f), 0, ctx.s (1.2f));
    }
    cell (layout.truePeak, ms::truePeakCellColour (state.target, state.truePeak));
    cell (layout.momentary, ms::kCellNeutral);
    cell (layout.shortTerm, ms::kCellNeutral);
    cell (layout.integrated, ms::integratedCellColour (state.target, state.integrated));

    readout (layout.gainReduction, ms::gainReductionText (state.compGrDb, state.limiterGrDb), kGrText,
             ctx.fonts->title, 13.0f);
    readout (layout.truePeak, ms::truePeakText (state.truePeak), kCellText, ctx.fonts->title, 13.0f);
    readout (layout.momentary, ms::loudnessText ("M", state.momentary), kCellText, ctx.fonts->title, 13.0f);
    readout (layout.shortTerm, ms::loudnessText ("S", state.shortTerm), kCellText, ctx.fonts->title, 13.0f);
    readout (layout.integrated, ms::loudnessText ("I", state.integrated), kClockText, ctx.fonts->title, 13.0f);
    readout (layout.targetCaption, "Target", kCaptionText, ctx.fonts->pill, 10.5f, dw::Align::right);
}

const MasteringPageView::Columns& MasteringPageView::columnsFor (
    const std::shared_ptr<const dusk::audio::WaveformPeaks>& peaks, int width)
{
    if (columns.peaks == peaks && columns.width == width)
        return columns;
    columns.peaks = peaks;
    columns.width = width;
    const auto frames = peaks->info().numFrames;
    const int channels = peaks->info().numChannels;
    columns.extents.assign (static_cast<std::size_t> (std::max (0, channels * width)), { 1.0f, -1.0f });
    for (int channel = 0; channel < channels; ++channel)
        for (int pixel = 0; pixel < width; ++pixel)
        {
            const auto first = static_cast<std::int64_t> (static_cast<double> (pixel) * static_cast<double> (frames) / width);
            const auto end = std::max (first + 1, static_cast<std::int64_t> (std::ceil (
                static_cast<double> (pixel + 1) * static_cast<double> (frames) / width)));
            const auto peak = peaks->query (channel, first, end);
            if (! peak || (peak->minimum >= 0.0f && peak->maximum <= 0.0f)) continue;
            columns.extents[static_cast<std::size_t> (channel * width + pixel)]
                = { std::clamp (peak->minimum, -1.0f, 1.0f), std::clamp (peak->maximum, -1.0f, 1.0f) };
        }
    return columns;
}

void MasteringPageView::drawWaveform (const dw::Context& ctx)
{
    const auto& frame = layout.waveform;
    if (frame.isEmpty()) return;
    auto* dl = ctx.dl;
    const auto tl = toWindow (frame, false);
    const auto br = toWindow (frame, true);
    dl->AddRectFilled (tl, br, rgba (kWaveFill));
    dl->AddRect ({ tl.x + 0.5f, tl.y + 0.5f }, { br.x - 0.5f, br.y - 0.5f }, rgba (kWaveEdge), 0.0f, 0, ctx.s (1.0f));

    const auto& peaks = state.waveform.peaks;
    if (peaks == nullptr || peaks->info().numFrames == 0)
    {
        using State = dusk::audio::WaveformSource::State;
        const char* message = state.waveform.state == State::Loading  ? "Loading waveform..."
                            : state.waveform.state == State::Failed ? "Waveform unavailable"
                                                                    : "No mix loaded - pick one with Load mix...";
        dw::text (ctx, face (ctx.fonts->title), ctx.s (13.0f), { tl.x, (tl.y + br.y - ctx.s (13.0f)) * 0.5f },
                  br.x - tl.x, rgba (kWaveMessage), message);
        return;
    }

    const auto plot = ms::waveformPlot (frame);
    if (plot.isEmpty()) return;
    const double total = peaks->durationSeconds();
    const int split = ms::playheadX (plot, state.playhead, state.sampleRate, total);
    const float px = static_cast<float> (plot.x), pr = static_cast<float> (plot.right());
    const float centreY = static_cast<float> (plot.centreY());
    dl->AddLine (toWindow (px, centreY), toWindow (pr, centreY), rgba (kWaveCentre), ctx.s (1.0f));

    const auto& cols = columnsFor (peaks, plot.w);
    const int channels = peaks->info().numChannels;
    for (int channel = 0; channel < channels; ++channel)
    {
        const float top = static_cast<float> (plot.y + channel * plot.h / channels);
        const float bottom = static_cast<float> (plot.y + (channel + 1) * plot.h / channels);
        const float centre = (top + bottom) * 0.5f;
        const float half = (bottom - top) * 0.5f;
        for (int pixel = 0; pixel < plot.w; ++pixel)
        {
            const auto& extent = cols.extents[static_cast<std::size_t> (channel * plot.w + pixel)];
            if (extent[0] > extent[1]) continue;
            const int x = plot.x + pixel;
            const float y1 = std::clamp (centre - extent[1] * half - 0.3f, top, bottom);
            const float y2 = std::clamp (centre - extent[0] * half + 0.3f, top, bottom);
            dl->AddRectFilled (toWindow (static_cast<float> (x), y1), toWindow (static_cast<float> (x + 1), y2),
                               rgba (x < split ? kWavePlayed : kWaveAhead));
        }
    }

    if (total > 0.0)
    {
        const double step = ms::rulerStep (total);
        const float bottom = static_cast<float> (plot.bottom());
        for (double t = 0.0; t <= total; t += step)
        {
            const float x = static_cast<float> (plot.x + static_cast<int> ((t / total) * plot.w));
            dl->AddLine (toWindow (x + 0.5f, bottom - 7.0f), toWindow (x + 0.5f, bottom), rgba (kRulerTick), ctx.s (1.0f));
            const auto label = ms::rulerText (t);
            dw::text (ctx, face (ctx.fonts->label), ctx.s (9.0f), toWindow (x + 2.0f, bottom - 12.0f), ctx.s (38.0f),
                      rgba (kRulerText), label.c_str(), dw::Align::left);
        }
    }

    if (state.sampleRate > 0.0 && total > 0.0)
    {
        const float x = static_cast<float> (split);
        const float top = static_cast<float> (plot.y);
        dl->AddLine (toWindow (x + 0.5f, top), toWindow (x + 0.5f, static_cast<float> (plot.bottom())), rgba (kPlayhead),
                     ctx.s (1.0f));
        dl->AddTriangleFilled (toWindow (x - 4.0f, top), toWindow (x + 4.0f, top), toWindow (x, top + 6.0f),
                               rgba (kPlayheadFlag));
    }
}

bool MasteringPageView::controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const
{
    if (size.x <= 0.0f) return false;
    for (int i = 0; i < kNumControls; ++i)
    {
        const auto c = static_cast<Control> (i);
        if (control != controlName (c)) continue;
        const auto r = rectFor (c);
        if (! r) return false;
        min = toWindow (*r, false);
        max = toWindow (*r, true);
        return true;
    }
    return false;
}

bool MasteringPageView::controlPointForScenario (const std::string& control, ImVec2& point, float position) const
{
    ImVec2 min, max;
    if (! controlRectForScenario (control, min, max)) return false;
    if (control == controlName (Control::waveform))
    {
        const auto plot = ms::waveformPlot (layout.waveform);
        point = toWindow (static_cast<float> (plot.x) + static_cast<float> (plot.w) * std::clamp (position, 0.0f, 1.0f),
                          static_cast<float> (plot.centreY()));
        return true;
    }
    point = { (min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f };
    return true;
}

std::vector<a11y::Node> MasteringPageView::accessibleNodes() const
{
    std::vector<a11y::Node> nodes;
    const auto bounds = [] (const ms::Rect& r)
    {
        return a11y::Bounds { static_cast<double> (r.x), static_cast<double> (r.y), static_cast<double> (r.w),
                              static_cast<double> (r.h) };
    };
    const auto button = [&] (Control control, const char* label)
    {
        a11y::Node node;
        node.id = nodeId (control);
        node.role = a11y::Role::button;
        node.label = label;
        node.help = tooltipFor (control).value_or (std::string());
        node.enabled = enabled (control);
        if (const auto r = rectFor (control)) node.bounds = bounds (*r);
        node.actions = a11y::Action::press | a11y::Action::focus;
        nodes.push_back (std::move (node));
    };
    const auto picker = [&] (Control control, const char* label, int index, int count, std::string value)
    {
        a11y::Node node;
        node.id = nodeId (control);
        node.role = a11y::Role::button;
        node.label = label;
        node.help = tooltipFor (control).value_or (std::string());
        // AT-SPI exposes the picker's value text through its numeric Value interface.
        node.value = index;
        node.maximum = count - 1;
        node.step = 1.0;
        node.valueText = std::move (value);
        if (const auto r = rectFor (control)) node.bounds = bounds (*r);
        node.actions = a11y::Action::press | a11y::Action::showMenu | a11y::Action::focus;
        nodes.push_back (std::move (node));
    };
    const auto readout = [&] (const char* id, const ms::Rect& r, bool shown, std::string text)
    {
        a11y::Node node;
        node.id = std::string ("mastering.") + id;
        node.role = a11y::Role::text;
        node.valueText = std::move (text);
        if (shown) node.bounds = bounds (r);
        nodes.push_back (std::move (node));
    };

    button (Control::load, "Load mix...");
    button (Control::loadLatest, "Load latest mixdown");
    button (Control::exportMaster, "Export master...");
    readout ("source", layout.source, true, state.source);
    button (Control::rewind, "|<<");
    button (Control::play, "Play");
    button (Control::stop, "Stop");
    readout ("clock", layout.clock.bounds, layout.clock.shown, ms::clockText (state.playhead, state.sampleRate));
    readout ("gain-reduction", layout.gainReduction.bounds, layout.gainReduction.shown,
             ms::gainReductionText (state.compGrDb, state.limiterGrDb));
    readout ("true-peak", layout.truePeak.bounds, layout.truePeak.shown, ms::truePeakText (state.truePeak));
    readout ("momentary", layout.momentary.bounds, layout.momentary.shown, ms::loudnessText ("M", state.momentary));
    readout ("short-term", layout.shortTerm.bounds, layout.shortTerm.shown, ms::loudnessText ("S", state.shortTerm));
    readout ("integrated", layout.integrated.bounds, layout.integrated.shown, ms::loudnessText ("I", state.integrated));
    button (Control::resetLoudness, "Reset I");
    picker (Control::target, "Target", ms::clampTarget (state.target), ms::kNumTargets, ms::targetLabel (state.target));
    if (layout.compact)
    {
        const int module = std::clamp (state.compactModule, 0, ms::kNumModules - 1);
        picker (Control::compactPicker, "Mastering module", module, ms::kNumModules,
                ms::kModuleNames[static_cast<std::size_t> (module)]);
    }
    return nodes;
}

a11y::ActionResult MasteringPageView::accessibleAction (const std::string& id, a11y::Action action)
{
    for (int i = 0; i < kNumControls; ++i)
    {
        const auto control = static_cast<Control> (i);
        if (control == Control::waveform || id != nodeId (control)) continue;
        if (! rectFor (control)) return a11y::ActionResult::unknownNode;
        if (action == a11y::Action::focus) return a11y::ActionResult::done;
        const bool picker = control == Control::target || control == Control::compactPicker;
        if (action != a11y::Action::press && ! (picker && action == a11y::Action::showMenu))
            return a11y::ActionResult::unsupported;
        if (coverDim() > 0.0f) return a11y::ActionResult::blocked;
        if (! enabled (control)) return a11y::ActionResult::disabled;
        activate (control);
        return a11y::ActionResult::done;
    }
    return a11y::ActionResult::unknownNode;
}
} // namespace duskstudio::imgui
