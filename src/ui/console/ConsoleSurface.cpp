#include "ConsoleSurface.h"

#include "CompSection.h"
#include "EqSection.h"
#include "SendsSection.h"
#include "TapeModule.h"
#include "../ConsoleLayout.h"
#include "../RepaintGate.h"
#include "../imgui/DuskTheme.h"
#include "../imgui/PanelCover.h"
#include "../imgui/PanelControls.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <exception>
#include <utility>

namespace duskstudio::console
{
namespace
{
constexpr std::uint32_t kScrollTrack = 0xff15151b;
constexpr std::uint32_t kScrollThumb = 0xff4a4a54;
constexpr float kScrollPerNotch = 48.0f;
#if defined (__linux__)
constexpr std::uint32_t kWorkspaceBackground = 0xff0d0d0f;
#endif

ImU32 rgba (std::uint32_t c, float alpha = 1.0f)
{
    const auto a = static_cast<int> (std::lround (static_cast<float> (c >> 24) * std::clamp (alpha, 0.0f, 1.0f)));
    return IM_COL32 ((c >> 16) & 255, (c >> 8) & 255, c & 255, a);
}

// The cover's darkness in steps the eye cannot tell apart, so the stamp holds still.
int coverStep (float alpha) noexcept
{
    return static_cast<int> (std::lround (std::clamp (alpha, 0.0f, 1.0f) * 64.0f));
}
} // namespace

ConsoleSurface::ConsoleSurface (Session& se, const ConsoleModel& m, ConsoleController& c, const StripServices& st,
                                const ShellServices& sh)
    : session (se), model (m), controller (c), stripServices (st), shell (sh)
{
    channelStrips.reserve (SessionLayout::kNumTracks);
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
    {
        channelStrips.emplace_back (t);
        channelStrips.back().setSection (StripSlot::eq, std::make_unique<EqSection>());
        channelStrips.back().setSection (StripSlot::comp, std::make_unique<CompSection>());
        channelStrips.back().setSection (StripSlot::sends, std::make_unique<SendsSection>());
    }
    busStrips.reserve (SessionLayout::kNumBuses);
    for (int b = 0; b < SessionLayout::kNumBuses; ++b)
    {
        busStrips.emplace_back (b);
        busStrips.back().setCompSection (std::make_unique<BusCompSection>());
    }
    masterStrip.setSection (MasterSlot::comp, std::make_unique<MasterCompSection>());
    auto tape = std::make_unique<TapeModule>();
    tapeModule = tape.get();
    masterStrip.setSection (MasterSlot::tape, std::move (tape));
}

ConsoleSurface::~ConsoleSurface()
{
    letGo();
}

void ConsoleSurface::toggleTapeControls()
{
    tapeModule->toggleExpanded();
}

bool ConsoleSurface::capturesKeyboard() const
{
    if (dropdownOpen || entry.editing != 0 || masterStrip.capturesKeyboard())
        return true;
    if (std::any_of (busStrips.begin(), busStrips.end(), [] (const BusStripView& bus) { return bus.capturesKeyboard(); }))
        return true;
    return std::any_of (channelStrips.begin(), channelStrips.end(),
                        [] (const ChannelStripView& strip) { return strip.capturesKeyboard(); });
}

void ConsoleSurface::sessionReplaced()
{
    closeLists();
    hideTooltip();
    entry = {};
    for (auto& strip : channelStrips)
        strip.sessionReplaced();
    for (auto& bus : busStrips)
        bus.sessionReplaced();
    masterStrip.sessionReplaced();
}

void ConsoleSurface::letGo()
{
    closeLists();
    entry = {};
    for (auto& strip : channelStrips)
        strip.letGo (controller);
    for (auto& bus : busStrips)
        bus.letGo (controller);
    masterStrip.letGo (controller);
}

void ConsoleSurface::tracksMoving (const TrackMovePlan& plan)
{
    bool moved = false;
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        if (plan.oldToNew[(size_t) t] != t)
        {
            channelStrips[(size_t) t].sessionReplaced();
            moved = true;
        }
    if (! moved) return;
    closeLists();
    entry = {};
    hideTooltip();
}

ImVec2 ConsoleSurface::preferredSize() const
{
    return { size.x / scale, size.y / scale };
}

ConsoleFramesInput ConsoleSurface::framesInput() const
{
    return { consoleContentWidth (model.getWidth()), static_cast<int> (std::lround (size.y / scale)), model.page(),
             model.showsAllTracks() };
}

float ConsoleSurface::coverDim() const
{
    return std::max (shell.coverDim ? shell.coverDim() : 0.0f, imgui::PanelCover::darkest());
}

std::optional<std::uint64_t> ConsoleSurface::liveStamp()
{
    const auto input = framesInput();
    imgui::StampHash hash;
    hash.add (input.width).add (input.height).add (input.page).add (input.showAll)
        .add (model.focusedStrip()).add (model.compact()).add (model.userCompact).add (model.mixing)
        .add (coverStep (coverDim())).add (static_cast<int> (std::lround (scroll * scale)))
        .add (tooltip.due (TooltipHover::Clock::now()));
    const auto shownFrames = layoutConsoleFrames (input);
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        if (shownFrames.shown[(size_t) t])
        {
            const auto residue = stripServices.residue ? stripServices.residue (t) : StripResidue {};
            hash.add (t);
            channelStrips[(size_t) t].stamp (hash, session, model, residue);
        }
    for (const auto& bus : busStrips)
        bus.stamp (hash, session, model);
    masterStrip.stamp (hash, session, model, controller);
    return hash.value;
}

void ConsoleSurface::pressed()
{
    pressOpen = true;
    pressDown = false;
    pressCovered = coverDim() > 0.0f || (shell.menuUp && shell.menuUp())
                || (shell.coverJustPressed && shell.coverJustPressed());
}

ImVec2 ConsoleSurface::toWindow (float x, float y) const
{
    return { origin.x + x * scale, origin.y + y * scale };
}

void ConsoleSurface::followFocus (float viewWidth, float contentWidth)
{
    const int focused = model.focusedStrip();
    if (focused != scrollFocus && focused >= 0 && focused < SessionLayout::kNumTracks && frames.shown[(size_t) focused])
        scroll = consoleScrollToShow (scroll, viewWidth, frames.channel[(size_t) focused]);
    scrollFocus = focused;
    scroll = clampConsoleScroll (scroll, contentWidth, viewWidth);
}

// The wheel turns a control under the pointer, so only a sideways wheel, one with
// Shift held or one over the bar scrolls the console from over one.
void ConsoleSurface::drawScrollBar (DuskWidgets::Context& ctx, ImVec2 at, ImVec2 bounds, float contentWidth,
                                    bool interactive)
{
    scrollThumb = {};
    const float viewWidth = bounds.x / scale;
    if (contentWidth <= viewWidth)
    {
        if (accessibility != nullptr && accessibility->isActive()) accessibility->hideScrollBar();
        return;
    }

    const float band = ctx.s (static_cast<float> (consolelayout::kComponentInset));
    const ImVec2 trackMin { at.x + band, at.y + bounds.y - band };
    const ImVec2 trackMax { at.x + bounds.x - band, at.y + bounds.y };

    const auto& io = ImGui::GetIO();
    const bool overBar = ImGui::IsMouseHoveringRect (trackMin, trackMax, false);
    const bool overControl = ! overBar && (ImGui::IsAnyItemHovered() || ImGui::IsAnyItemActive());
    const float wheel = ! interactive ? 0.0f
                      : wheel::isNonZero (io.MouseWheelH) ? io.MouseWheelH
                      : (io.KeyShift || ! overControl) ? io.MouseWheel : 0.0f;
    if (wheel::isNonZero (wheel))
    {
        const auto notch = wheel::profile().lineNotchDelta;
        scroll -= static_cast<float> (wheelX.pixels (wheel * notch, false, kScrollPerNotch));
    }
    const float trackWidth = std::max (1.0f, trackMax.x - trackMin.x);
    const float thumbWidth = std::max (ctx.s (20.0f), trackWidth * viewWidth / contentWidth);
    const float travel = std::max (1.0f, trackWidth - thumbWidth);
    const float maxScroll = contentWidth - viewWidth;

    const bool hovered = interactive && DuskWidgets::hitArea (ctx, "##consoleScroll", trackMin, trackMax);
    const bool dragging = interactive && ImGui::IsItemActive();
    if (dragging && ImGui::IsMousePosValid())
    {
        const float fraction = (io.MousePos.x - trackMin.x - thumbWidth * 0.5f) / travel;
        scroll = std::clamp (fraction, 0.0f, 1.0f) * maxScroll;
    }
    scroll = clampConsoleScroll (scroll, contentWidth, viewWidth);

    const float thumbX = trackMin.x + travel * scroll / maxScroll;
    const float pad = ctx.s (1.0f);
    const bool light = imgui::lightAppearance();
    ctx.dl->AddRectFilled (trackMin, trackMax, light ? ctx.theme->buttonPanel : rgba (kScrollTrack));
    const auto ink = light ? ctx.theme->pillBorder : rgba (kScrollThumb);
    const auto thumb = dragging || hovered ? DuskWidgets::brighter (ink, 0.25f) : ink;
    ctx.dl->AddRectFilled ({ thumbX, trackMin.y + pad }, { thumbX + thumbWidth, trackMax.y - pad }, thumb, ctx.s (3.0f));
    const auto toDesign = [this] (float x) { return static_cast<int> (std::lround ((x - origin.x) / scale)); };
    const int top = static_cast<int> (std::lround ((trackMin.y - origin.y) / scale));
    scrollThumb = { toDesign (thumbX), top, toDesign (thumbX + thumbWidth) - toDesign (thumbX),
                    consolelayout::kComponentInset };
    if (accessibility != nullptr && accessibility->isActive())
    {
        if (! accessibility->hasScrollHandler())
            accessibility->setScrollHandler ([this, guard = std::weak_ptr<char> (alive)] (float offset)
            {
                if (guard.expired()) return false;
                scroll = offset;
                return true;
            });
        accessibility->scrollBarDrawn ({ trackMin.x, trackMin.y, trackMax.x - trackMin.x, trackMax.y - trackMin.y },
                                       scroll, maxScroll, kScrollPerNotch);
    }
}

void ConsoleSurface::draw (DuskWidgets::Context& ctx, ImVec2 at, ImVec2 bounds)
{
    size = bounds;
    scale = std::max (0.01f, ctx.scale);
    // A field a session replace or a track move closed between frames still had the keyboard.
    const bool typing = capturesKeyboard() || capturedLastFrame;
    const auto input = framesInput();
    frames = layoutConsoleFrames (input);
    const auto contentWidth = static_cast<float> (input.width);
    followFocus (bounds.x / scale, contentWidth);
    drawnScroll = std::round (scroll * scale) / scale;
    origin = { at.x - drawnScroll * scale, at.y };

    auto* dl = ctx.dl;
    dl->AddRectFilled (at, { at.x + bounds.x, at.y + bounds.y }, ctx.theme->background);

    channelBounds.beginFrame();
    drawn.clear();
    const float dim = coverDim();
    if ((dismissDropdown || dim > 0.0f) && ! ImGui::IsAnyMouseDown())
    {
        imgui::formCloseLists();
        dismissDropdown = false;
    }
    ctx.entry = &entry;
    ConsoleFrame frame { ctx, session, model, controller, stripServices, shell.showMenu, drawn, origin, scale,
                         dim <= 0.0f && ! pressCovered,
                         [this, guard = std::weak_ptr<char> (alive)] (int track)
                         {
                             if (! guard.expired()) channelStrips[(size_t) track].startRename (session);
                         }, &channelBounds };
    for (std::size_t t = 0; t < channelStrips.size(); ++t)
    {
        if (frames.shown[t])
            channelStrips[t].draw (frame, frames.channel[t], scenarioChannels != nullptr ? &(*scenarioChannels)[t] : nullptr);
        else
            channelStrips[t].letGo (controller);
    }
    for (int b = 0; b < SessionLayout::kNumBuses; ++b)
        busStrips[(size_t) b].draw (frame, frames.bus[(size_t) b]);
    masterStrip.draw (frame, frames.master);
    dropdownOpen = ImGui::IsPopupOpen (nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    // A value field whose control this frame did not draw, as on a page that turned
    // or a row compact mode put away, holds the keyboard with nothing showing.
    if (entry.editing != 0 && entry.lastFrame != ImGui::GetFrameCount())
        entry = {};
    if (observeMeterFrames) countMeterFrameForScenario();
    drawScrollBar (ctx, at, bounds, contentWidth, frame.interactive);
    DuskWidgets::drawDragBubble (ctx);
    // Dear ImGui sees the press a frame or more after the window reported it, and
    // its release after that.
    bool pressEnded = false;
    if (pressOpen)
    {
        if (ImGui::IsAnyMouseDown()) pressDown = true;
        else if (pressDown) pressEnded = true;
    }
    if (pressEnded) pressOpen = pressCovered = false;
    updateTooltip (at, frame.interactive);
    if (accessibility != nullptr)
    {
        if (accessibility->isActive())
            channelBounds.appendTo (drawn);
        accessibility->frameDrawn (drawn, frames, origin.x, origin.y, scale);
    }

    const int focused = model.focusedStrip();
    if (focused >= 0 && focused < SessionLayout::kNumTracks && frames.shown[(size_t) focused])
    {
        const auto& r = frames.channel[(size_t) focused];
        const auto min = toWindow (static_cast<float> (r.x) + 1.0f, static_cast<float> (r.y) + 1.0f);
        const auto max = toWindow (static_cast<float> (r.right()) - 1.0f, static_cast<float> (r.bottom()) - 1.0f);
        dl->AddRect (min, max, imgui::consolePalette().focusRing, ctx.s (4.0f), 0, ctx.s (2.0f));
    }

    if (dim > 0.0f)
        dl->AddRectFilled (at, { at.x + bounds.x, at.y + bounds.y }, rgba (0xff000000, dim));

    if (scenarioChannels != nullptr) lastDrawnPage = input.page;

    // Keys typed into a field are the field's, the one that commits it included.
    const bool capturing = capturesKeyboard();
    if (shell.forwardKey && ! typing && ! capturing)
        for (const auto& description : imgui::pressedShellKeys())
            shell.forwardKey (description);
    // The keyboard follows the fields, decided here in the frame: the window takes it
    // when one opens, and the shell gets it back when one closes, or when a press
    // ends with none open.
    if (! capturing && (typing || pressEnded) && shell.returnFocus)
        shell.returnFocus();
    capturedLastFrame = capturing;
}

void ConsoleSurface::showTooltip (const std::string& text, float x, float y) const
{
    if (shell.tooltip) shell.tooltip (text, x, y);
}

void ConsoleSurface::hideTooltip()
{
    tooltip.forget ([this] (const std::string& text, float x, float y) { showTooltip (text, x, y); });
}

std::string_view ConsoleSurface::controlAt (ImVec2 point, std::array<char, 64>& key, int& track) const
{
    const auto inside = [point] (const Rect& r)
    {
        return point.x >= static_cast<float> (r.x) && point.y >= static_cast<float> (r.y)
            && point.x < static_cast<float> (r.right()) && point.y < static_cast<float> (r.bottom());
    };
    // The innermost control wins: a knob over the panel it sits on. Of two the same
    // size, the later drawn, which is on top.
    long long best = LLONG_MAX;
    std::string_view found;
    track = -1;
    channelBounds.forEach ([&] (int t, std::string_view control, const Rect& r)
    {
        const auto area = static_cast<long long> (r.w) * r.h;
        if (! inside (r) || area > best) return;
        best = area;
        found = control;
        track = t;
    });
    for (const auto& [id, r] : drawn)
    {
        const auto area = static_cast<long long> (r.w) * r.h;
        if (! inside (r) || area > best) continue;
        best = area;
        found = id;
        track = -1;
    }
    if (track < 0 || found.empty()) return found;
    const int length = std::snprintf (key.data(), key.size(), "track.%d.%.*s", track, static_cast<int> (found.size()),
                                      found.data());
    return length > 0 && static_cast<std::size_t> (length) < key.size()
         ? std::string_view (key.data(), static_cast<std::size_t> (length)) : std::string_view();
}

TooltipView ConsoleSurface::tooltipView (int track) const
{
    TooltipView view;
    view.timelineShown = model.userCompact;
    if (track >= 0 && track < SessionLayout::kNumTracks)
        if (const auto* eq = dynamic_cast<const EqSection*> (channelStrips[(size_t) track].section (StripSlot::eq)))
        {
            view.eqGraphShown = eq->graphShown();
            view.eqControlsExpanded = eq->controlsExpanded();
        }
    const auto master = masterStrip.layoutFor (model, controller, frames.master);
    view.tapeCanExpand = master.tapeExpandEnabled;
    view.tapeControlsShown = master.tapeControlsShown;
    return view;
}

// Under the frame floor the console draws only on input and when its stamp moves; the
// stamp folds in tooltip.due, so the frame that shows a tooltip comes on time.
void ConsoleSurface::updateTooltip (ImVec2 at, bool interactive)
{
    const auto& io = ImGui::GetIO();
    TooltipHover::Input input;
    input.covered = ! interactive || (shell.menuUp && shell.menuUp());
    input.pressed = pressOpen || ImGui::IsAnyMouseDown();
    input.scrolled = wheel::isNonZero (io.MouseWheel) || wheel::isNonZero (io.MouseWheelH);
    std::array<char, 64> key {};
    int track = -1;
    if (! input.covered && ImGui::IsMousePosValid (&io.MousePos))
    {
        input.control = controlAt ({ (io.MousePos.x - origin.x) / scale, (io.MousePos.y - origin.y) / scale }, key, track);
        input.x = (io.MousePos.x - at.x) / scale;
        input.y = (io.MousePos.y - at.y) / scale;
    }
    tooltip.update (input, TooltipHover::Clock::now(),
                    [this, track] (std::string_view id) { return tooltipText (id, session, stripServices, tooltipView (track)); },
                    [this] (const std::string& text, float x, float y) { showTooltip (text, x, y); });
}

void ConsoleSurface::countMeterFrameForScenario()
{
    // The panel also draws for input and on its safety floor. Only frames
    // that change a meter count in the meter idle scenarios.
    imgui::StampHash stamp;
    const auto levelStep = [] (float db) { return static_cast<int> (std::lround (std::max (db, -100.0f) * 2.0f)); };
    const auto addLevels = [&] (const LevelBallistics& left, const LevelBallistics& right)
    {
        stamp.add (levelStep (left.displayed)).add (levelStep (left.peak))
             .add (levelStep (right.displayed)).add (levelStep (right.peak));
    };
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        if (frames.shown[(size_t) t])
        {
            const auto& shown = model.channel (t);
            addLevels (shown.meterL, shown.meterR);
            stamp.add (shown.clipLit).add (shown.grTenths);
        }

    const auto addOutput = [&] (const OutputDisplay& shown)
    {
        addLevels (shown.meterL, shown.meterR);
        stamp.add (static_cast<int> (std::lround (shown.vuL.position * 512.0f)))
             .add (static_cast<int> (std::lround (shown.vuR.position * 512.0f)))
             .add (shown.vuPeakLit).add (shown.grTenths);
    };
    for (int b = 0; b < SessionLayout::kNumBuses; ++b)
        addOutput (model.bus (b));
    addOutput (model.master());

    if (previousMeterStamp && *previousMeterStamp != stamp.value)
        countGatedRepaint();
    previousMeterStamp = stamp.value;
}

std::optional<Rect> ConsoleSurface::frameFor (const std::string& control) const
{
    if (const auto found = channelBounds.find (control)) return found;
    try
    {
        if (const auto found = drawn.find (control); found != drawn.end()) return found->second;
        if (control == "master") return frames.master;
        if (control == "scroll") return scrollThumb;
        if (control.rfind ("bus:", 0) == 0)
        {
            const auto index = std::stoul (control.substr (4));
            if (index < frames.bus.size()) return frames.bus[index];
        }
        if (control.rfind ("strip:", 0) == 0)
        {
            const auto track = std::stoul (control.substr (6));
            if (track < frames.channel.size() && frames.shown[track]) return frames.channel[track];
        }
    }
    catch (const std::exception&) {}
    return std::nullopt;
}

bool ConsoleSurface::controlPointForScenario (const std::string& control, ImVec2& point, float position) const
{
    const auto frame = frameFor (control);
    if (! frame || frame->isEmpty() || size.x <= 0.0f) return false;
    point = toWindow (static_cast<float> (frame->x) + static_cast<float> (frame->w) * 0.5f,
                      static_cast<float> (frame->y) + static_cast<float> (frame->h) * std::clamp (position, 0.0f, 1.0f));
    return true;
}

bool ConsoleSurface::controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const
{
    const auto frame = frameFor (control);
    if (! frame || frame->isEmpty() || size.x <= 0.0f) return false;
    min = toWindow (static_cast<float> (frame->x), static_cast<float> (frame->y));
    max = toWindow (static_cast<float> (frame->right()), static_cast<float> (frame->bottom()));
    return true;
}

std::optional<ChannelLayout> ConsoleSurface::channelLayout (int track) const
{
    if (track < 0 || track >= SessionLayout::kNumTracks || frames.channelWidth <= 0) return std::nullopt;
    const auto area = frames.shown[(size_t) track] ? frames.channel[(size_t) track]
                                                    : Rect { 0, 0, frames.channelWidth, frames.master.h };
    return channelStrips[(size_t) track].layoutFor (session, model, area);
}

void ConsoleSurface::observeDrawnStateForScenario()
{
    if (scenarioChannels == nullptr)
        scenarioChannels = std::make_unique<std::array<ChannelDrawnState, SessionLayout::kNumTracks>>();
}

const ChannelDrawnState* ConsoleSurface::channelDrawnStateForScenario (int track) const noexcept
{
    if (scenarioChannels == nullptr || ! lastDrawnPage || track < 0 || track >= SessionLayout::kNumTracks)
        return nullptr;
    const auto index = static_cast<std::size_t> (track);
    return frames.shown[index] && ! frames.channel[index].isEmpty() ? &(*scenarioChannels)[index] : nullptr;
}

ConsoleSurfaceHost::ConsoleSurfaceHost (Session& se, const ConsoleModel& m, ConsoleController& c, StripServices st,
                                        ShellServices sh)
    : session (se), model (m), controller (c), strips (std::move (st)), shell (std::move (sh))
{
    // A menu opens at a point in console design pixels; the shell places it in its
    // own, which do not scroll.
    if (shell.showMenu)
        shell.showMenu = [this, show = std::move (shell.showMenu)] (dusk::MenuModel menu, float x, float y)
        {
            show (std::move (menu), x - (surface != nullptr ? surface->scrollOffset() : 0.0f), y);
        };
}

ConsoleSurfaceHost::~ConsoleSurfaceHost() = default;

void ConsoleSurfaceHost::sync()
{
    const auto parent = shell.nativeParent ? shell.nativeParent() : std::uintptr_t {};
    const auto live = platform::describeEmbeddedParent (parent);
    const bool wanted = parent != 0 && shell.wanted && shell.wanted();
    if (window != nullptr && window->isOpen())
    {
        if (closing) return;
        if (live != latch.parent())
        {
            closing = true;
            window->close();
            return;
        }
       #if defined (__linux__)
        if (wanted && live.backend == platform::NativeEmbeddedParent::Backend::platform)
            window->refreshGeometry (kWorkspaceBackground);
       #endif
        if (window->isShown() != wanted)
        {
            if (surface != nullptr)
            {
                surface->invalidateDrawnStateForScenario();
                if (! wanted)
                {
                    surface->hideTooltip();
                    surface->letGo();
                }
            }
            window->setShown (wanted);
        }
        return;
    }
    if (! wanted || closing || latch.blocks (live)) return;
    open (parent, live);
}

bool ConsoleSurfaceHost::isOpen() const noexcept
{
    return window != nullptr && window->isOpen() && ! closing;
}

void ConsoleSurfaceHost::retry() noexcept
{
    if (! isOpen() && latch.isLatched())
        latch = platform::EmbeddedChildLatch {};
}

void ConsoleSurfaceHost::failOpensForScenario (int count)
{
    failOpens = count;
    if (count <= 0 || ! isOpen()) return;
    closing = true;
    window->close();
}

void ConsoleSurfaceHost::tracksMoving (const TrackMovePlan& plan)
{
    if (surface == nullptr) return;
    surface->tracksMoving (plan);
    window->wake();
}

std::optional<ConsoleSurfaceHost::CaptureTarget> ConsoleSurfaceHost::x11CaptureTarget() const noexcept
{
   #if defined (__linux__)
    const auto& parent = latch.parent();
    if (! closing && surface != nullptr && window != nullptr && window->isShown()
        && parent.backend == platform::NativeEmbeddedParent::Backend::platform)
        return CaptureTarget { *window, parent.handle, surface->drawnSize() };
   #endif
    return std::nullopt;
}

bool ConsoleSurfaceHost::offerKey (const std::string& description, std::uint32_t character)
{
    return window != nullptr && window->isShown() && window->offerShellKey (description, character);
}

bool ConsoleSurfaceHost::accessibleActionForScenario (const std::string& id, const std::string& action)
{
    if (accessibility == nullptr || surface == nullptr) return false;
    const auto kind = action == "showMenu" ? a11y::Action::showMenu : a11y::Action::press;
    return accessibility->perform (id, accessibility->semantics().generation(), kind, 0.0, {})
        == a11y::ActionResult::done;
}

void ConsoleSurfaceHost::observeDrawnStateForScenario()
{
    if (observeDrawnState) return;
    observeDrawnState = true;
    if (surface != nullptr)
    {
        surface->observeDrawnStateForScenario();
        window->wake();
    }
}

void ConsoleSurfaceHost::open (std::uintptr_t parent, const platform::NativeEmbeddedParent& live)
{
    ++openAttempts;
    if (failOpens > 0)
    {
        --failOpens;
        latch.opening (live);
        latch.openFailed();
        if (shell.unavailable) shell.unavailable();
        return;
    }
    // The tree keeps the old window's bridge and callbacks until it attaches to the
    // new one, and the old window goes with this assignment.
    if (accessibility != nullptr) accessibility->detach();
    window = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-console", "console", "Console");
    window->setTakesKeyboardOnOpen (false);
    window->setKeepAtBottom (true);

    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.geometry = [this]
    {
        const auto g = shell.geometry ? shell.geometry() : ChildGeometry {};
        return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scaleFactor };
    };
    callbacks.closed = [this]
    {
        surface = nullptr;
        if (shell.tooltip) shell.tooltip ({}, 0.0f, 0.0f);
        latch.closed (std::exchange (closing, false), platform::isEmbeddedParentAlive (latch.parent()));
        if (latch.isLatched() && shell.unavailable)
            shell.unavailable();
    };
    callbacks.pressed = [this]
    {
        if (surface != nullptr) surface->pressed();
        if (shell.pressed) shell.pressed();
    };
    const auto geometry = callbacks.geometry();
    window->setCallbacks (std::move (callbacks));

    auto view = std::make_unique<ConsoleSurface> (session, model, controller, strips, shell);
    surface = view.get();
    if (observeMeterFrames) surface->observeMeterFramesForScenario();
    if (observeDrawnState) surface->observeDrawnStateForScenario();
    if (accessibility == nullptr)
    {
        accessibility = std::make_unique<ConsoleAccessibility> (session, model, controller, strips, shell);
        accessibility->setRename ([this] (Strip strip, int index)
        {
            if (surface == nullptr) return;
            if (strip == Strip::bus) surface->bus (index).startRename (session);
            else surface->strip (index).startRename (session);
        });
        accessibility->setExpandTape ([this]
        {
            if (surface != nullptr) surface->toggleTapeControls();
        });
        const auto channelEq = [this] (int track) -> EqSection*
        {
            return surface != nullptr ? dynamic_cast<EqSection*> (surface->strip (track).section (StripSlot::eq))
                                      : nullptr;
        };
        accessibility->setChannelEqActions (
            [this, channelEq] (int track)
            {
                auto* eq = channelEq (track);
                if (eq == nullptr) return false;
                eq->toggleGraph (model.userCompact);
                return true;
            },
            [this, channelEq] (int track)
            {
                auto* eq = channelEq (track);
                if (eq == nullptr) return dusk::MenuModel {};
                const auto layout = surface->channelLayout (track);
                const bool bandChoice = model.compact() && layout && ! layout->eqBandArea.isEmpty();
                return eq->menu (session, controller, strips, track, bandChoice);
            });
    }
    accessibility->attach (window->accessibility(), [w = window.get()] { w->wake(); },
                           [w = window.get()] { return w->isShown(); });
    view->setAccessibility (accessibility.get());
    window->setView (std::move (view));
    latch.opening (live);
    if (! window->open (parent, geometry))
    {
        surface = nullptr;
        latch.openFailed();
        if (shell.unavailable) shell.unavailable();
    }
}
} // namespace duskstudio::console
