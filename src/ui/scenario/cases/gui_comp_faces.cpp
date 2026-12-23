#include "../GuiScenarioSupport.h"
#include "../../ContextMenuLayout.h"
#include "../../console/ConsoleMenus.h"
#include "../../../dsp/MultiCompStage.h"
#include "../../../session/SessionSerializer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

// What a compressor editor draws and sends back, read from the host side: the
// face's own pixels as the display server holds them after the session moves a
// control, and the session after the harness works a control with the pointer
// through the display server. Both run on an X11 window; elsewhere the editor
// cannot be read back or reached that way, and the cases skip.
namespace duskstudio::scenario::gui
{
namespace
{
using Kind = GuiHost::StripKind;
using Pixels = GuiHost::FacePixels;

// Multi-Comp 2's layout, multicompp::ui_detail in the donor's
// plugins/multi-comp/daf-plugin/MultiCompUI.cpp: design pixels on its 1120 x
// 380 canvas, whose 44 px header a host that frames the editor itself
// (MULTICOMP2_EMBEDDED_UI, as Dusk Studio builds it) does not show. A control
// the donor moves takes the region these cases read or press with it, and the
// case fails rather than passes.
namespace mc2
{
constexpr float kDesignWidth = 1120.0f, kDesignHeight = 380.0f, kCanvasTop = 44.0f;
// ModeRowLayout, and kFaceAreaTop under it.
constexpr float kModeRowY0 = 46.0f, kModeRowY1 = 70.0f;
constexpr float kTabLeft = 0.0f, kTabWidth = 92.0f, kTabGap = 4.0f;
constexpr float kBypassX0 = kDesignWidth - kTabLeft - 86.0f, kBypassX1 = kDesignWidth - kTabLeft;
constexpr float kFaceTop = 72.0f;
// VcaFaceplateLayout.
constexpr float kVcaThresholdX = 178.0f, kVcaCompressionX = 385.0f, kVcaOutputX = 595.0f;
constexpr float kVcaKnobY = 212.0f, kVcaKnobRadius = 34.0f, kVcaCompressionRadius = 42.0f;
constexpr float kDigitalThresholdX = 582.0f, kDigitalThresholdY = 161.0f;
// BusFaceplateLayout.
constexpr float kBusRatioX = 536.0f, kBusMakeupX = 663.0f, kBusMixX = 949.0f;
constexpr float kBusRow1Y = 152.0f, kBusKnobRadius = 23.0f;

// The host's button, SIDECHAIN on a channel or a bus compressor: hostButtonX0 with a
// channel's four tabs or a bus's none, to hostButtonX1.
constexpr float kHostButtonX0 = 680.0f, kHostButtonX1 = 900.0f;

constexpr float tabCentreX (int slot) { return kTabLeft + (float) slot * (kTabWidth + kTabGap) + 0.5f * kTabWidth; }
constexpr float kModeRowCentreY = 0.5f * (kModeRowY0 + kModeRowY1);
constexpr float kBypassCentreX = 0.5f * (kBypassX0 + kBypassX1);
constexpr float kHostButtonCentreX = 0.5f * (kHostButtonX0 + kHostButtonX1);
// Inside the host button and clear of its centred caption.
constexpr float kHostButtonFillX = kHostButtonX0 + 8.0f;
// The button unlit, as the mode row's switches, and lit, red.
constexpr int kHostButtonUnlit[3] = { 40, 40, 43 }, kHostButtonLit[3] = { 150, 60, 48 };
} // namespace mc2

// Where the canvas lands in the editor's window: at its design proportions,
// as large as the window allows and centred (MultiCompUI::onImGuiDisplay).
struct Face
{
    Face (int width, int height)
    {
        const float windowHeight = mc2::kDesignHeight - mc2::kCanvasTop;
        scale = std::min ((float) width / mc2::kDesignWidth, (float) height / windowHeight);
        left = 0.5f * ((float) width - mc2::kDesignWidth * scale);
        top = 0.5f * ((float) height - windowHeight * scale) - mc2::kCanvasTop * scale;
    }
    float x (float design) const { return left + design * scale; }
    float y (float design) const { return top + design * scale; }

    float scale = 1.0f, left = 0.0f, top = 0.0f;
};

// A rectangle of the canvas, in design pixels.
struct Area
{
    float x0, y0, x1, y1;
    std::string name;
};

Area around (float x, float y, float radius, std::string name)
{
    return { x - radius, y - radius, x + radius, y + radius, std::move (name) };
}

// The face's pixel at a design point is within a few steps of `rgb`.
bool showsColour (const Pixels& pixels, float x, float y, const int (&rgb)[3])
{
    if (pixels.width <= 0 || pixels.height <= 0) return false;
    const Face face (pixels.width, pixels.height);
    const int px = std::clamp ((int) face.x (x), 0, pixels.width - 1);
    const int py = std::clamp ((int) face.y (y), 0, pixels.height - 1);
    const auto at = ((std::size_t) py * (std::size_t) pixels.width + (std::size_t) px) * 3;
    for (std::size_t c = 0; c < 3; ++c)
        if (std::abs ((int) pixels.rgb[at + c] - rgb[c]) > 12) return false;
    return true;
}

// How many of the area's pixels changed colour by more than a shade between
// two reads of one face, and how many it holds; -1 when the reads differ in
// size.
std::array<int, 2> changedIn (const Pixels& before, const Pixels& after, const Area& area)
{
    static constexpr int kShade = 24;
    if (before.width != after.width || before.height != after.height || before.width <= 0)
        return { -1, -1 };
    const Face face (before.width, before.height);
    const int x0 = std::clamp ((int) std::floor (face.x (area.x0)), 0, before.width);
    const int x1 = std::clamp ((int) std::ceil (face.x (area.x1)), 0, before.width);
    const int y0 = std::clamp ((int) std::floor (face.y (area.y0)), 0, before.height);
    const int y1 = std::clamp ((int) std::ceil (face.y (area.y1)), 0, before.height);
    int changed = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
        {
            const auto at = ((std::size_t) y * (std::size_t) before.width + (std::size_t) x) * 3;
            for (std::size_t c = 0; c < 3; ++c)
                if (std::abs ((int) before.rgb[at + c] - (int) after.rgb[at + c]) > kShade)
                {
                    ++changed;
                    break;
                }
        }
    return { changed, std::max (0, (x1 - x0) * (y1 - y0)) };
}

// The control the session moved redrew, by at least a stroke's worth of
// pixels, and each other control stayed as it was.
void expectRedrawn (ScenarioContext& ctx, const Pixels& before, const Pixels& after, const std::string& what,
                    const Area& moved, const std::vector<Area>& kept)
{
    static constexpr int kStroke = 20;
    const auto redrawn = changedIn (before, after, moved);
    std::string counts = what + ": " + moved.name + " " + std::to_string (redrawn[0]) + " of "
                       + std::to_string (redrawn[1]) + " pixels changed";
    ctx.expect (redrawn[0] >= kStroke, what + " redrew " + std::to_string (redrawn[0]) + " of the "
                                           + std::to_string (redrawn[1]) + " pixels of " + moved.name
                                           + " on the face");
    for (const auto& area : kept)
    {
        const auto same = changedIn (before, after, area);
        counts += ", " + area.name + " " + std::to_string (same[0]) + " of " + std::to_string (same[1]);
        ctx.expect (same[0] >= 0 && same[0] * 100 <= same[1], what + " changed " + std::to_string (same[0])
                                                              + " of the " + std::to_string (same[1])
                                                              + " pixels of " + area.name);
    }
    ctx.note (counts);
}

void keepComp (ScenarioContext& ctx, CompParams& comp)
{
    for (std::size_t i = 0; i < kCompParamCount; ++i)
        ctx.keep (comp.atom ((CompParamId) i));
}

// Every value of the kind but `moved` is still what `before` holds.
void expectOnly (ScenarioContext& ctx, CompStage kind, const CompParams& comp, const CompParams& before,
                 CompParamId moved, const std::string& what)
{
    ctx.expect (std::abs (comp.get (moved) - before.get (moved)) > 1.0e-4f,
                what + " left " + compParamSpec (moved).symbol + " at " + std::to_string (comp.get (moved)));
    for (const auto id : compStageParams (kind))
        if (id != moved)
            ctx.expect (std::abs (comp.get (id) - before.get (id)) < 1.0e-6f,
                        what + " moved " + compParamSpec (id).symbol + " from " + std::to_string (before.get (id))
                            + " to " + std::to_string (comp.get (id)));
}

// The reads and the pointer of one compressor editor.
struct Editor
{
    GuiHost& host;
    ScenarioContext& ctx;
    Kind kind;
    int index;
    std::string name;

    Pixels read() const
    {
        const auto ppm = ctx.tempDir() / "face.ppm";
        auto pixels = host.compEditorPixels (kind, index, ppm);
        ctx.expect (pixels.status == Pixels::Status::read,
                    "the " + name + " editor's face was not read back (status "
                        + std::to_string ((int) pixels.status) + ")");
        return pixels;
    }

    // One pointer edge at a design point of the face, which `size` says where
    // it lands: button 1 presses, -1 releases, 0 moves.
    bool pointer (const Pixels& size, float x, float y, int button) const
    {
        const Face face (size.width, size.height);
        const bool sent = host.compEditorPointer (kind, index, face.x (x), face.y (y), button);
        return ctx.expect (sent, "the pointer did not reach the " + name + " editor");
    }
};

// Holds the next step until the area looks different from the last read. A loaded
// machine can take longer to draw a change than any fixed delay.
void waitRedrawn (std::vector<Step>& steps, std::shared_ptr<Editor> editor, std::shared_ptr<Pixels> before,
                  const Area& area, const std::string& what)
{
    steps.push_back ({ 0, [] {}, [editor, before, area] { return changedIn (*before, editor->read(), area)[0] > 0; },
                       what + " never redrew " + area.name + " on the face", {}, 5000 });
}

// A press and release at one point of the face, a step apart, as a click.
void click (std::vector<Step>& steps, std::shared_ptr<Editor> editor, std::shared_ptr<Pixels> size,
            float x, float y, std::function<void()> then)
{
    steps.push_back ({ 300, [editor, size, x, y] { editor->pointer (*size, x, y, 1); } });
    steps.push_back ({ 100, [editor, size, x, y] { editor->pointer (*size, x, y, -1); } });
    steps.push_back ({ 300, std::move (then) });
}

// A press at a point, moves up `rise` design pixels in four steps, and a
// release, as a drag.
void drag (std::vector<Step>& steps, std::shared_ptr<Editor> editor, std::shared_ptr<Pixels> size,
           float x, float y, float rise, std::function<void()> then)
{
    steps.push_back ({ 300, [editor, size, x, y] { editor->pointer (*size, x, y, 1); } });
    for (int i = 1; i <= 4; ++i)
        steps.push_back ({ 60, [editor, size, x, y, rise, i] { editor->pointer (*size, x, y - rise * (float) i / 4.0f, 0); } });
    steps.push_back ({ 100, [editor, size, x, y, rise] { editor->pointer (*size, x, y - rise, -1); } });
    steps.push_back ({ 300, std::move (then) });
}

// A channel strip's compressor editor, the VCA face of a strip switched out,
// against the session both ways. Session to editor: a threshold change redraws
// the THRESHOLD knob and leaves the other knobs alone, the status light
// redraws BYPASS, and a mode change redraws the face. Editor to session: a
// click on the VCA tab sets the strip's mode, picked, without engaging; a drag
// on THRESHOLD moves that value alone and engages, as a face knob does; a
// click on BYPASS switches it out again.
std::optional<ScenarioResult> runCompEditorStripFace (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! panelReadable (host)) return ScenarioResult::skip (kNoReadBack);
    auto& engine = ctx.engine();
    auto& track = ctx.session().track (kStripIndex);
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (! host.canEmbedPluginEditors())
        return ScenarioResult::skip ("requires a window the compressor editor can embed into");
    if (track.frozen.load()) return ScenarioResult::skip ("requires an unfrozen first track");
    auto* strip = readyStrip (host, ctx);
    if (strip == nullptr) return ScenarioResult::fail ("channel strip is unavailable");

    auto& comp = track.strip.comp;
    keepComp (ctx, comp);
    ctx.keep (track.strip.compEnabled);
    ctx.keep (track.strip.compMode);
    ctx.keep (track.strip.compModePicked);
    ctx.cleanup ([&host, strip, mode = track.mode.load()]
    {
        host.closeCompEditor (Kind::Channel, kStripIndex);
        drainModals (host);
        strip->restoreTrackMode (mode);
    });
    strip->restoreTrackMode ((int) Track::Mode::Mono);
    track.strip.compEnabled.store (false);
    track.strip.compMode.store (2);
    track.strip.compModePicked.store (false);
    comp.set (CompParamId::VcaThreshold, -45.0f);
    comp.set (CompParamId::DigitalThreshold, -35.0f);

    auto editor = std::make_shared<Editor> (Editor { host, ctx, Kind::Channel, kStripIndex, "strip" });
    auto before = std::make_shared<Pixels>();
    auto values = std::make_shared<CompParams>();
    const auto threshold = around (mc2::kVcaThresholdX, mc2::kVcaKnobY, mc2::kVcaKnobRadius + 8.0f, "THRESHOLD");
    const auto compression = around (mc2::kVcaCompressionX, mc2::kVcaKnobY, mc2::kVcaCompressionRadius + 8.0f, "COMPRESSION");
    const auto output = around (mc2::kVcaOutputX, mc2::kVcaKnobY, mc2::kVcaKnobRadius + 8.0f, "OUTPUT GAIN");
    const Area bypass { mc2::kBypassX0, mc2::kModeRowY0, mc2::kBypassX1, mc2::kModeRowY1, "BYPASS" };
    const Area tabs { mc2::kTabLeft, mc2::kModeRowY0, mc2::tabCentreX (3) + 0.5f * mc2::kTabWidth, mc2::kModeRowY1, "the mode tabs" };
    const Area faceArea { 0.0f, mc2::kFaceTop, mc2::kDesignWidth, mc2::kDesignHeight, "the face" };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [&host] { host.openCompEditor (Kind::Channel, kStripIndex); } });
    steps->push_back ({ 0, [] {}, [&host] { return host.compEditorDrawn (Kind::Channel, kStripIndex); },
                        "the strip's compressor editor never drew a frame" });
    steps->push_back ({ 300, [editor, before, &comp]
    {
        *before = editor->read();
        comp.set (CompParamId::VcaThreshold, -5.0f);
    } });
    waitRedrawn (*steps, editor, before, threshold, "THRESHOLD set in the session");
    steps->push_back ({ 300, [editor, before, &ctx, &track, threshold, compression, output]
    {
        const auto after = editor->read();
        expectRedrawn (ctx, *before, after, "THRESHOLD set in the session", threshold, { compression, output });
        *before = after;
        track.strip.compEnabled.store (true);
    } });
    waitRedrawn (*steps, editor, before, bypass, "the status light switching the compressor in");
    steps->push_back ({ 300, [editor, before, &ctx, &track, bypass, tabs, compression]
    {
        const auto after = editor->read();
        expectRedrawn (ctx, *before, after, "the status light switching the compressor in", bypass, { tabs, compression });
        *before = after;
        track.strip.compEnabled.store (false);
        track.strip.compMode.store (1);
    } });
    waitRedrawn (*steps, editor, before, faceArea, "the FET mode set in the session");
    steps->push_back ({ 300, [editor, before, &ctx, faceArea]
    {
        const auto after = editor->read();
        const auto face = changedIn (*before, after, faceArea);
        const auto counts = std::to_string (face[0]) + " of the face's " + std::to_string (face[1]) + " pixels";
        ctx.note ("the FET mode set in the session: " + counts + " changed");
        ctx.expect (face[0] * 3 >= face[1], "the FET mode set in the session redrew " + counts);
        *before = after;
    } });

    // From here the pointer works the face.
    click (*steps, editor, before, mc2::tabCentreX (2), mc2::kModeRowCentreY, [&ctx, &track, values, &comp]
    {
        ctx.expect (track.strip.compMode.load() == 2, "a click on the VCA tab left the strip's mode at "
                                                          + std::to_string (track.strip.compMode.load()));
        ctx.expect (track.strip.compModePicked.load(), "a click on the VCA tab did not mark the mode picked");
        ctx.expect (! track.strip.compEnabled.load(), "a click on a mode tab engaged the compressor");
        values->copyFrom (comp);
    });
    drag (*steps, editor, before, mc2::kVcaThresholdX, mc2::kVcaKnobY, 60.0f, [&ctx, &track, values, &comp]
    {
        expectOnly (ctx, CompStage::Strip, comp, *values, CompParamId::VcaThreshold, "a drag on THRESHOLD in the editor");
        ctx.expect (track.strip.compEnabled.load(), "a drag on THRESHOLD in the editor did not engage the compressor");
        values->copyFrom (comp);
    });
    click (*steps, editor, before, mc2::kBypassCentreX, mc2::kModeRowCentreY, [&ctx, &track, values, &comp]
    {
        ctx.expect (! track.strip.compEnabled.load(), "a click on BYPASS in the editor left the compressor engaged");
        for (const auto id : compStageParams (CompStage::Strip))
            ctx.expect (std::abs (comp.get (id) - values->get (id)) < 1.0e-6f,
                        std::string ("a click on BYPASS moved ") + compParamSpec (id).symbol);
    });
    click (*steps, editor, before, mc2::tabCentreX (3), mc2::kModeRowCentreY, [&ctx, &track]
    {
        ctx.expect (track.strip.compMode.load() == comp::kDigitalMode, "the Digital tab did not select Digital");
        ctx.expect (! track.strip.compEnabled.load(), "the Digital tab engaged the compressor");
    });
    drag (*steps, editor, before, mc2::kDigitalThresholdX, mc2::kDigitalThresholdY, 45.0f, [&ctx, &track, values, &comp]
    {
        expectOnly (ctx, CompStage::Strip, comp, *values, CompParamId::DigitalThreshold, "a drag on Digital THRESHOLD");
        ctx.expect (track.strip.compEnabled.load(), "Digital THRESHOLD did not engage the compressor");
    });
    runSteps (ctx, steps, [&host, &ctx]
    {
        host.closeCompEditor (Kind::Channel, kStripIndex);
        ctx.waitUntil ([&host] { return ! host.compEditorOpen (Kind::Channel, kStripIndex); }, kSettleBoundMs,
                       [&ctx] { ctx.complete (ctx.verdict()); }, "the strip compressor editor did not close");
    });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar compEditorStripFace { Scenario {
    "gui.comp_editor_strip_face", { "gui", "strip", "comp" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runCompEditorStripFace (host, ctx); }
} };

// A bus compressor's editor, the Bus face of a bus switched out, against the
// session both ways. Session to editor: a make-up change redraws MAKE-UP and
// leaves RATIO and MIX alone, and the status light redraws BYPASS. Editor to
// session: a drag on MAKE-UP moves that value alone and leaves the compressor
// out, as only the threshold engages a bus; a click on BYPASS switches it in.
std::optional<ScenarioResult> runCompEditorBusFace (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    static constexpr int kBus = 0;
    if (! panelReadable (host)) return ScenarioResult::skip (kNoReadBack);
    auto& engine = ctx.engine();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (! host.canEmbedPluginEditors())
        return ScenarioResult::skip ("requires a window the compressor editor can embed into");
    if (readyStrip (host, ctx) == nullptr) return ScenarioResult::fail ("channel strip is unavailable");

    auto& bus = ctx.session().bus (kBus).strip;
    auto& comp = bus.comp;
    keepComp (ctx, comp);
    ctx.keep (bus.compEnabled);
    ctx.cleanup ([&host]
    {
        host.closeCompEditor (Kind::Bus, kBus);
        drainModals (host);
    });
    bus.compEnabled.store (false);
    comp.set (CompParamId::BusMakeup, 0.0f);

    auto editor = std::make_shared<Editor> (Editor { host, ctx, Kind::Bus, kBus, "bus" });
    auto before = std::make_shared<Pixels>();
    auto values = std::make_shared<CompParams>();
    const auto makeup = around (mc2::kBusMakeupX, mc2::kBusRow1Y, mc2::kBusKnobRadius + 8.0f, "MAKE-UP");
    const auto ratio = around (mc2::kBusRatioX, mc2::kBusRow1Y, mc2::kBusKnobRadius + 8.0f, "RATIO");
    const auto mix = around (mc2::kBusMixX, mc2::kBusRow1Y, mc2::kBusKnobRadius + 8.0f, "MIX");
    const Area bypass { mc2::kBypassX0, mc2::kModeRowY0, mc2::kBypassX1, mc2::kModeRowY1, "BYPASS" };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [&host] { host.openCompEditor (Kind::Bus, kBus); } });
    steps->push_back ({ 0, [] {}, [&host] { return host.compEditorDrawn (Kind::Bus, kBus); },
                        "the bus compressor editor never drew a frame" });
    steps->push_back ({ 300, [editor, before, &comp]
    {
        *before = editor->read();
        comp.set (CompParamId::BusMakeup, 12.0f);
    } });
    waitRedrawn (*steps, editor, before, makeup, "MAKE-UP set in the session");
    steps->push_back ({ 300, [editor, before, &ctx, &bus, makeup, ratio, mix]
    {
        const auto after = editor->read();
        expectRedrawn (ctx, *before, after, "MAKE-UP set in the session", makeup, { ratio, mix });
        *before = after;
        bus.compEnabled.store (true);
    } });
    waitRedrawn (*steps, editor, before, bypass, "the status light switching the compressor in");
    steps->push_back ({ 300, [editor, before, &ctx, &bus, &comp, values, bypass, ratio, mix]
    {
        const auto after = editor->read();
        expectRedrawn (ctx, *before, after, "the status light switching the compressor in", bypass, { ratio, mix });
        *before = after;
        bus.compEnabled.store (false);
        values->copyFrom (comp);
    } });
    drag (*steps, editor, before, mc2::kBusMakeupX, mc2::kBusRow1Y, -40.0f, [&ctx, &bus, values, &comp]
    {
        expectOnly (ctx, CompStage::Bus, comp, *values, CompParamId::BusMakeup, "a drag on MAKE-UP in the editor");
        ctx.expect (! bus.compEnabled.load(), "a drag on MAKE-UP in the editor engaged the compressor");
        values->copyFrom (comp);
    });
    click (*steps, editor, before, mc2::kBypassCentreX, mc2::kModeRowCentreY, [&ctx, &bus, values, &comp]
    {
        ctx.expect (bus.compEnabled.load(), "a click on BYPASS in the editor left the compressor out");
        for (const auto id : compStageParams (CompStage::Bus))
            ctx.expect (std::abs (comp.get (id) - values->get (id)) < 1.0e-6f,
                        std::string ("a click on BYPASS moved ") + compParamSpec (id).symbol);
    });
    runSteps (ctx, steps, [&host, &ctx]
    {
        host.closeCompEditor (Kind::Bus, kBus);
        ctx.waitUntil ([&host] { return ! host.compEditorOpen (Kind::Bus, kBus); }, kSettleBoundMs,
                       [&ctx] { ctx.complete (ctx.verdict()); }, "the bus compressor editor did not close");
    });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar compEditorBusFace { Scenario {
    "gui.comp_editor_bus_face", { "gui", "comp" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runCompEditorBusFace (host, ctx); }
} };

std::string joined (const std::vector<int>& values)
{
    std::string text;
    for (const int v : values) text += (text.empty() ? "" : " ") + std::to_string (v);
    return text.empty() ? std::string ("nothing") : text;
}

bool menuHas (const GuiHost& host, const std::string& text)
{
    const auto items = host.contextMenuItems();
    return std::find (items.begin(), items.end(), text) != items.end();
}

// Track 1's compressor with no sidechain source and SC Listen off, on MIXING; the
// cleanup closes the editor and puts the source, the stage and the focus back.
std::optional<ScenarioResult> beginSidechainButtonCase (GuiHost& host, ScenarioContext& ctx, int source)
{
    auto& session = ctx.session();
    auto& track = session.track (kStripIndex);
    if (! ctx.engine().getTransport().isStopped() || ! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (! host.canEmbedPluginEditors())
        return ScenarioResult::skip ("requires a window the compressor editor can embed into");
    if (host.compEditorOpen (Kind::Channel, kStripIndex))
        return ScenarioResult::skip ("requires a closed compressor editor");
    if (track.frozen.load() || ! session.canKeyTrackFrom (kStripIndex, source))
        return ScenarioResult::skip ("requires an unfrozen first track and an available sidechain source");
    ctx.keep (track.strip.compKeySource);
    ctx.keep (track.strip.compKeyListen);
    track.strip.compKeySource.store (ChannelStripParams::kNoKeySource);
    track.strip.compKeyListen.store (false);
    keepStage (host, ctx);
    ctx.cleanup ([&host, tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        host.closeCompEditor (Kind::Channel, kStripIndex);
        drainModals (host);
        host.restoreTrackFocus (tapeTrack, focused);
    });
    host.switchToStage (GuiHost::Stage::Mixing);
    return std::nullopt;
}

const std::string kBadge = "track." + std::to_string (kStripIndex) + ".comp.key";

// The editor shows SIDECHAIN, the badge None, and nothing keys the compressor.
bool showsNoSource (GuiHost& host, const ChannelStripParams& strip)
{
    return strip.compKeySource.load() == ChannelStripParams::kNoKeySource
        && host.compEditorButton (Kind::Channel, kStripIndex) == "SIDECHAIN"
        && ! host.compEditorButtonLit (Kind::Channel, kStripIndex) && host.consoleControlValue (kBadge) == "None";
}

// The editor shows SC and the source, lit, and the badge names the source.
bool showsSource (GuiHost& host, const Session& session, const ChannelStripParams& strip, int source)
{
    return strip.compKeySource.load() == source
        && host.compEditorButton (Kind::Channel, kStripIndex) == "SC " + console::menus::trackMenuLabel (session, source)
        && host.compEditorButtonLit (Kind::Channel, kStripIndex)
        && host.consoleControlValue (kBadge) == "Track " + std::to_string (source + 1);
}

// A channel compressor's editor carries the face badge's sidechain pick: its SIDECHAIN
// button opens a dropdown under the control. A press on the button with the
// menu open closes it for good, however long the click is held; a track picked there
// keys the compressor, the button says SC and the track, lit red, and the face's badge
// names the track; None takes it back, both ways. The presses go through the display server to the editor's window;
// the menu picks are the harness's.
std::optional<ScenarioResult> runCompEditorSidechainButton (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! panelReadable (host)) return ScenarioResult::skip (kNoReadBack);
    static constexpr int kSource = Session::kNumTracks - 1;
    if (auto early = beginSidechainButtonCase (host, ctx, kSource)) return early;
    auto& session = ctx.session();
    auto& strip = session.track (kStripIndex).strip;
    const auto label = console::menus::trackMenuLabel (session, kSource);
    auto editor = std::make_shared<Editor> (Editor { host, ctx, Kind::Channel, kStripIndex, "strip" });
    auto face = std::make_shared<Pixels>();
    const auto menuUp = [&host, label]
    {
        return menuHas (host, "None") && menuHas (host, label) && menuHas (host, "SC Listen")
            && host.panelFrames ("context-menu").value_or (0) > 0;
    };
    const auto firstRow = std::make_shared<std::vector<int>>();
    const auto overEditor = [&host, &ctx, firstRow]
    {
        const auto row = host.contextMenuItemPoint ("None");
        const auto bounds = host.compEditorBounds (Kind::Channel, kStripIndex);
        ctx.expect (row.size() >= 2 && bounds.size() >= 4 && row[0] >= bounds[0] && row[0] < bounds[0] + bounds[2]
                        && row[1] >= bounds[1] && row[1] < bounds[1] + bounds[3],
                    "the sidechain menu's None row at " + joined (row) + " is not inside the editor at "
                        + joined (bounds));
        if (firstRow->empty()) *firstRow = row;
        ctx.expect (row == *firstRow, "the dropdown moved with the pointer instead of staying at SIDECHAIN");
        ctx.expect (host.panelCoverDim ("comp-editor") <= 0.0f, "the sidechain dropdown dimmed the editor");
        ctx.expect (host.compEditorOpen (Kind::Channel, kStripIndex), "the sidechain menu closed the editor");
    };
    // The editor reports a click on its release: each one is held past the window in
    // which a press on the button counts as one made with its menu still open.
    static constexpr int kHeldMs = 600;
    const auto press = [editor, face] (std::vector<Step>& steps, float x)
    {
        steps.push_back ({ 300, [editor, face, x] { editor->pointer (*face, x, mc2::kModeRowCentreY, 1); } });
        steps.push_back ({ kHeldMs, [editor, face, x] { editor->pointer (*face, x, mc2::kModeRowCentreY, -1); } });
    };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [&host] { host.openCompEditor (Kind::Channel, kStripIndex); } });
    steps->push_back ({ 300, [editor, face, &ctx]
    {
        *face = editor->read();
        ctx.expect (showsColour (*face, mc2::kHostButtonFillX, mc2::kModeRowCentreY, mc2::kHostButtonUnlit),
                    "the SIDECHAIN button is not drawn unlit as the row's switches are");
    }, [&host, &strip]
    { return host.compEditorDrawn (Kind::Channel, kStripIndex) && showsNoSource (host, strip); },
       "the strip's compressor editor never drew its SIDECHAIN button with no source" });
    press (*steps, mc2::kHostButtonX0 + 12.0f);
    steps->push_back ({ 0, [overEditor] { overEditor(); }, menuUp, "a press on SIDECHAIN opened no sidechain menu" });
    // Under X11 the window's watch for presses outside a menu closes it, with nothing
    // picked, as the button goes down, before the editor hears of the click: the case
    // closes it there too.
    steps->push_back ({ 300, [editor, face, &host, &ctx]
    {
        editor->pointer (*face, mc2::kHostButtonCentreX, mc2::kModeRowCentreY, 1);
        ctx.expect (host.contextMenuKey ("escape"), "the sidechain menu took no Escape");
    } });
    steps->push_back ({ kHeldMs, [editor, face] { editor->pointer (*face, mc2::kHostButtonCentreX, mc2::kModeRowCentreY, -1); } });
    steps->push_back ({ 0, [] {}, [&host] { return host.contextMenuItems().empty(); },
                        "a press on SIDECHAIN with its menu open left the menu up" });
    steps->push_back ({ 1000, [&host, &ctx]
    {
        ctx.expect (host.contextMenuItems().empty(), "a press on SIDECHAIN with its menu open opened the menu again");
        ctx.expect (host.compEditorOpen (Kind::Channel, kStripIndex), "closing the sidechain menu closed the editor");
    } });
    press (*steps, mc2::kHostButtonCentreX);
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.closeContextMenuWindow(), "no sidechain dropdown window to close");
    }, menuUp, "the sidechain dropdown did not reopen" });
    steps->push_back ({ 0, [&host, &ctx, &strip]
    {
        ctx.expect (host.compEditorOpen (Kind::Channel, kStripIndex), "losing the dropdown closed the editor");
        ctx.expect (showsNoSource (host, strip), "losing the dropdown changed the sidechain source");
    }, [&host] { return host.contextMenuItems().empty(); }, "the dropdown stayed open after losing its window" });
    press (*steps, mc2::kHostButtonX1 - 12.0f);
    steps->push_back ({ 0, [&host, &ctx, overEditor, label]
    {
        overEditor();
        ctx.expect (host.clickContextMenuItem (label), "the sidechain menu has no " + label);
    }, menuUp, "a press on SIDECHAIN after its menu closed opened no sidechain menu" });
    steps->push_back ({ 300, [editor, face, &ctx]
    {
        *face = editor->read();
        ctx.expect (showsColour (*face, mc2::kHostButtonFillX, mc2::kModeRowCentreY, mc2::kHostButtonLit),
                    "the SIDECHAIN button did not light red with a source");
    }, [&host, &session, &strip]
    { return host.contextMenuItems().empty() && showsSource (host, session, strip, kSource); },
       "picking " + label + " did not reach the compressor, the editor's button and the face's badge" });
    press (*steps, mc2::kHostButtonCentreX);
    steps->push_back ({ 0, [&host, &ctx, firstRow, label]
    {
        const auto selected = host.contextMenuItemPoint (label);
        ctx.expect (selected.size() >= 2 && firstRow->size() >= 2 && selected[1] >= (*firstRow)[1]
                        && selected[1] <= (*firstRow)[1] + 7 * contextmenu::kRowHeight,
                    "reopening the dropdown left the selected track out of view");
        ctx.expect (host.clickContextMenuItem ("None"), "the sidechain menu has no None");
    }, menuUp, "a press on the lit button opened no sidechain menu" });
    steps->push_back ({ 300, [editor, face, &ctx]
    {
        *face = editor->read();
        ctx.expect (showsColour (*face, mc2::kHostButtonFillX, mc2::kModeRowCentreY, mc2::kHostButtonUnlit),
                    "the SIDECHAIN button stayed lit after None");
    }, [&host, &strip] { return host.contextMenuItems().empty() && showsNoSource (host, strip); },
       "None did not clear the compressor, the editor's button and the face's badge" });
    runSteps (ctx, steps, [&host, &ctx]
    {
        host.closeCompEditor (Kind::Channel, kStripIndex);
        ctx.waitUntil ([&host] { return ! host.compEditorOpen (Kind::Channel, kStripIndex); }, kSettleBoundMs,
                       [&ctx] { ctx.complete (ctx.verdict()); }, "the strip compressor editor did not close");
    });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar compEditorSidechainButton { Scenario {
    "gui.comp_editor_sidechain_button", { "gui", "strip", "comp" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runCompEditorSidechainButton (host, ctx); }
} };

// The sidechain menu the editor's SIDECHAIN button dropped goes when another session
// replaces this one the way a file manager's hand-over does, answered Don't Save if
// it asks: its rows reach the console the load destroys, so none can be picked after
// and the new session's compressor keys nothing.
std::optional<ScenarioResult> runCompEditorSidechainSessionSwitch (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! panelReadable (host)) return ScenarioResult::skip (kNoReadBack);
    static constexpr int kSource = kStripIndex + 1;
    auto& session = ctx.session();
    const auto originalDir = currentSessionDirectory (session);
    if (auto early = beginSidechainButtonCase (host, ctx, kSource)) return early;
    auto& strip = session.track (kStripIndex).strip;
    const auto label = console::menus::trackMenuLabel (session, kSource);
    const auto restore = ctx.tempDir() / "restore.json";
    const auto other = ctx.tempDir() / "Other" / "session.json";
    std::error_code made;
    std::filesystem::create_directories (other.parent_path(), made);
    if (! SessionSerializer::save (session, restore) || ! SessionSerializer::save (session, other))
        return ScenarioResult::fail ("could not save the sessions");
    ctx.cleanup ([&host, &session, originalDir, restore]
    {
        drainModals (host);
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
    });
    auto editor = std::make_shared<Editor> (Editor { host, ctx, Kind::Channel, kStripIndex, "strip" });
    auto face = std::make_shared<Pixels>();
    const auto menuUp = [&host, label]
    {
        return menuHas (host, "None") && menuHas (host, label) && menuHas (host, "SC Listen")
            && host.panelFrames ("context-menu").value_or (0) > 0;
    };
    const auto switched = [&host, &session, other]
    {
        std::error_code same;
        return std::filesystem::equivalent (currentSessionDirectory (session), other.parent_path(), same)
            && ! host.compEditorOpen (Kind::Channel, kStripIndex);
    };
    static constexpr const char* kPrompt = "Save changes before opening another session?";

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [&host] { host.openCompEditor (Kind::Channel, kStripIndex); } });
    steps->push_back ({ 300, [editor, face] { *face = editor->read(); }, [&host, &strip]
    { return host.compEditorDrawn (Kind::Channel, kStripIndex) && showsNoSource (host, strip); },
       "the strip's compressor editor never drew its SIDECHAIN button with no source" });
    steps->push_back ({ 300, [editor, face] { editor->pointer (*face, mc2::kHostButtonCentreX, mc2::kModeRowCentreY, 1); } });
    steps->push_back ({ 100, [editor, face] { editor->pointer (*face, mc2::kHostButtonCentreX, mc2::kModeRowCentreY, -1); } });
    steps->push_back ({ 0, [&host, other] { host.requestSessionSwitch (other); }, menuUp,
                        "a press on SIDECHAIN opened no sidechain menu" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        if (host.modalText().rfind (kPrompt, 0) == 0)
            ctx.expect (host.clickModalButton ("Don't Save"), "the session-switch prompt did not offer Don't Save");
    }, [&host, switched] { return switched() || host.modalText().rfind (kPrompt, 0) == 0; },
       "the hand-over neither asked nor opened the other session" });
    steps->push_back ({ 0, [&host, &ctx, label]
    {
        // An alert the load raised, such as one naming missing audio, may cover the menu.
        for (int guard = 0; guard < 8 && host.contextMenuItems().empty() && ! host.modalStackEmpty(); ++guard)
            host.closeTopModal();
        if (! ctx.expect (host.contextMenuItems().empty(), "the sidechain menu stayed up over the other session"))
            return;
        ctx.expect (! host.clickContextMenuItem (label), "a row of the old console's sidechain menu could be picked");
    }, switched, "the other session never replaced this one" });
    steps->push_back ({ 300, [&ctx, &strip]
    {
        ctx.expect (strip.compKeySource.load() == ChannelStripParams::kNoKeySource,
                    "a pick from the old console's sidechain menu keyed the other session's compressor");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar compEditorSidechainSessionSwitch { Scenario {
    "gui.comp_editor_sidechain_session_switch", { "gui", "strip", "comp", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 40000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runCompEditorSidechainSessionSwitch (host, ctx); }
} };

// The same pick with the window system's own pointer: every press, on the editor's
// SIDECHAIN button and on the menu's rows, is a [real-input] request the regress
// driver answers (XTest in scripts/regress/native-console-input.sh). A press on the
// button with the menu open closes it for good, however long the click is held. It
// runs only with a driver, which DUSKSTUDIO_REAL_INPUT_DRIVER names.
std::optional<ScenarioResult> runCompEditorSidechainRealInput (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    static constexpr int kSource = kStripIndex + 1;
    static constexpr int kBoundMs = 30000;
    if (auto early = beginSidechainButtonCase (host, ctx, kSource)) return early;
    if (auto early = prepareFullConsole (host, ctx)) return early;
    auto& session = ctx.session();
    auto& strip = session.track (kStripIndex).strip;
    const auto label = console::menus::trackMenuLabel (session, kSource);
    ctx.keep (strip.compEnabled);
    const bool enabled = strip.compEnabled.load();
    const auto modeRow = [&host] (float x)
    {
        const auto bounds = host.compEditorBounds (Kind::Channel, kStripIndex);
        if (bounds.size() < 4) return std::vector<int> {};
        const Face face (bounds[2], bounds[3]);
        return std::vector<int> { bounds[0] + (int) std::lround (face.x (x)),
                                  bounds[1] + (int) std::lround (face.y (mc2::kModeRowCentreY)) };
    };
    const auto button = [modeRow] { return modeRow (mc2::kHostButtonCentreX); };
    const auto row = [&host] (std::string text) { return [&host, text] { return host.contextMenuItemPoint (text); }; };
    const auto menuUp = [&host, label]
    {
        return host.contextMenuNative() && menuHas (host, "None") && menuHas (host, label) && menuHas (host, "SC Listen")
            && host.panelFrames ("context-menu").value_or (0) > 0;
    };

    auto steps = std::make_shared<std::vector<Step>>();
    // A folded COMP header has a badge only while a track is picked.
    steps->push_back ({ 0, [] {}, [&host] { return fullConsoleDrawn (host) && ! host.consoleControlPoint (kBadge).empty(); },
                        "the full console never drew the strip's SC badge", {}, kBoundMs });
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);
    auto& pan = strip.pan;
    ctx.keep (pan);
    pan.store (0.0f);
    const auto panPoint = [&host] { return host.consoleControlPoint ("track.0.pan"); };
    pushRealInput (ctx, *steps, "click", [&host] { return host.consoleControlPoint (kBadge); },
                   "the strip's SC badge", menuUp, kBoundMs);
    pushRealInput (ctx, *steps, "wheel", panPoint, "-3 over pan while the dropdown is open", [] { return true; }, kBoundMs);
    steps->push_back ({ 300, [&ctx, &pan, menuUp]
    {
        ctx.expect (menuUp(), "scrolling outside the dropdown closed it");
        ctx.expect (std::abs (pan.load()) < 1.0e-6f, "scrolling behind the dropdown changed the pan");
    } });
    pushRealInput (ctx, *steps, "click", row ("None"), "close the badge dropdown",
                   [&host] { return host.contextMenuItems().empty(); }, kBoundMs);
    pushRealInput (ctx, *steps, "wheel", panPoint, "-3 over pan after closing the dropdown",
                   [&pan] { return std::abs (pan.load()) > 1.0e-6f; }, kBoundMs);
    steps->push_back ({ 200, [&host] { host.openCompEditor (Kind::Channel, kStripIndex); } });
    steps->push_back ({ 300, [] {}, [&host, &strip]
    { return host.compEditorDrawn (Kind::Channel, kStripIndex) && showsNoSource (host, strip); },
       "the strip's compressor editor never drew its SIDECHAIN button with no source", {}, kBoundMs });
    pushRealInput (ctx, *steps, "click", button, "the editor's SIDECHAIN button", menuUp, kBoundMs);
    // Held past the window in which a press on the button counts as one made with its
    // menu still open: the editor reports the click on its release.
    pushRealInput (ctx, *steps, "down", button, "the SIDECHAIN button under its open menu", [] { return true; },
                   kBoundMs);
    steps->push_back ({ 600, [] {} });
    pushRealInput (ctx, *steps, "up", button, "let go of the SIDECHAIN button",
                   [&host] { return host.contextMenuItems().empty(); }, kBoundMs);
    steps->push_back ({ 600, [&host, &ctx]
    {
        ctx.expect (host.contextMenuItems().empty(), "a press on SIDECHAIN with its menu open opened the menu again");
        ctx.expect (host.compEditorOpen (Kind::Channel, kStripIndex), "closing the sidechain menu closed the editor");
    } });
    pushRealInput (ctx, *steps, "click", button, "open the dropdown before an outside press", menuUp, kBoundMs);
    pushRealInput (ctx, *steps, "click", [modeRow] { return modeRow (mc2::kBypassCentreX); },
                   "dismiss the dropdown over BYPASS", [&host] { return host.contextMenuItems().empty(); }, kBoundMs);
    steps->push_back ({ 400, [&host, &ctx, &strip, enabled]
    {
        ctx.expect (strip.compEnabled.load() == enabled, "dismissing the dropdown also changed BYPASS");
        ctx.expect (host.compEditorOpen (Kind::Channel, kStripIndex), "dismissing the dropdown closed the editor");
    } });
    pushRealInput (ctx, *steps, "click", button, "the SIDECHAIN button once more", menuUp, kBoundMs);
    pushRealInput (ctx, *steps, "click", row (label), "pick " + label + " to key track 1's compressor",
                   [&host, &session, &strip]
    {
        return host.contextMenuItems().empty() && host.compEditorOpen (Kind::Channel, kStripIndex)
            && showsSource (host, session, strip, kSource);
    }, kBoundMs);
    pushRealInput (ctx, *steps, "click", button, "the lit SIDECHAIN button", menuUp, kBoundMs);
    pushRealInput (ctx, *steps, "click", row ("None"), "pick None to clear the sidechain",
                   [&host, &strip]
    {
        return host.contextMenuItems().empty() && host.compEditorOpen (Kind::Channel, kStripIndex)
            && showsNoSource (host, strip);
    }, kBoundMs);
    runSteps (ctx, steps, [&host, &ctx]
    {
        host.closeCompEditor (Kind::Channel, kStripIndex);
        ctx.waitUntil ([&host] { return ! host.compEditorOpen (Kind::Channel, kStripIndex); }, kSettleBoundMs,
                       [&ctx] { ctx.complete (ctx.verdict()); }, "the strip compressor editor did not close");
    });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar compEditorSidechainRealInput { Scenario {
    "gui.comp_editor_sidechain_real_input", { "gui", "strip", "comp" }, Needs::Engine | Needs::Gui,
    {}, {}, 150000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runCompEditorSidechainRealInput (host, ctx); }
} };

// A compressor editor and the window system's own keyboard. A double-click on a DIGITAL
// knob ends the press's gesture and opens the knob's value field at once, and the keys
// then go to the field. With nothing being typed, Space reaches the transport: after an
// edit, after a press that turns no control, and once Escape has closed the editor. Runs
// only with a driver, which DUSKSTUDIO_REAL_INPUT_DRIVER names.
std::optional<ScenarioResult> runCompEditorKeysRealInput (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    static constexpr int kBoundMs = 30000;
    if (auto early = beginSidechainButtonCase (host, ctx, kStripIndex + 1)) return early;
    auto& engine = ctx.engine();
    auto& strip = ctx.session().track (kStripIndex).strip;
    keepComp (ctx, strip.comp);
    ctx.keep (strip.compEnabled);
    ctx.keep (strip.compMode);
    ctx.keep (strip.compModePicked);
    ctx.cleanup ([&engine] { engine.stop(); });
    strip.compMode.store (comp::kDigitalMode);
    strip.comp.set (CompParamId::DigitalThreshold, -35.0f);

    const auto onFace = [&host] (float x, float y)
    {
        return [&host, x, y]
        {
            const auto bounds = host.compEditorBounds (Kind::Channel, kStripIndex);
            if (bounds.size() < 4) return std::vector<int> {};
            const Face face (bounds[2], bounds[3]);
            return std::vector<int> { bounds[0] + (int) std::lround (face.x (x)),
                                      bounds[1] + (int) std::lround (face.y (y)) };
        };
    };
    const auto playing = [&engine] { return engine.getTransport().isPlaying(); };
    const auto typing = [&host] { return host.compEditorTyping (Kind::Channel, kStripIndex); };

    auto steps = std::make_shared<std::vector<Step>>();
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);
    steps->push_back ({ 200, [&host] { host.openCompEditor (Kind::Channel, kStripIndex); } });
    steps->push_back ({ 500, [] {}, [&host] { return host.compEditorDrawn (Kind::Channel, kStripIndex); },
                        "the strip's compressor editor never drew a frame", {}, kBoundMs });
    pushRealInput (ctx, *steps, "dclick", onFace (mc2::kDigitalThresholdX, mc2::kDigitalThresholdY),
                   "open THRESHOLD's value field", typing, kBoundMs);
    for (const char* const key : { "minus", "1", "2" })
        pushRealInput (ctx, *steps, "key", {}, key, [] { return true; }, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "Return", [&strip]
    { return std::abs (strip.comp.get (CompParamId::DigitalThreshold) + 12.0f) < 0.01f; }, kBoundMs);
    steps->push_back ({ 0, [&ctx, playing] { ctx.expect (! playing(), "typing a value started the transport"); },
                        [typing] { return ! typing(); }, "the value field stayed open after Return", {}, kBoundMs });
    pushRealInput (ctx, *steps, "key", {}, "space", playing, kBoundMs);
    pushRealInput (ctx, *steps, "click", onFace (mc2::kTabLeft + 20.0f, mc2::kDesignHeight - 12.0f),
                   "press the face beside its controls", [] { return true; }, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "space", [playing] { return ! playing(); }, kBoundMs);
    // The editor held the keyboard for the press above and hands it back as it goes.
    pushRealInput (ctx, *steps, "key", {}, "Escape",
                   [&host] { return ! host.compEditorOpen (Kind::Channel, kStripIndex); }, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "space", playing, kBoundMs);
    runSteps (ctx, steps, [&host, &ctx]
    {
        host.closeCompEditor (Kind::Channel, kStripIndex);
        ctx.waitUntil ([&host] { return ! host.compEditorOpen (Kind::Channel, kStripIndex); }, kSettleBoundMs,
                       [&ctx] { ctx.complete (ctx.verdict()); }, "the strip compressor editor did not close");
    });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar compEditorKeysRealInput { Scenario {
    "gui.comp_editor_keys_real_input", { "gui", "strip", "comp" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runCompEditorKeysRealInput (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
