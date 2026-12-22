#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/Transport.h"
#include "foundation/MenuModel.h"
#include "session/Session.h"
#include "ui/console/ChannelStripView.h"
#include "ui/console/ConsoleAccessibility.h"
#include "ui/console/ConsoleController.h"
#include "ui/console/ConsoleMenus.h"
#include "ui/console/ConsoleModel.h"
#include "ui/console/ConsoleParameters.h"
#include "ui/console/ConsoleSemantics.h"
#include "ui/console/EqSection.h"
#include "ui/ConsoleLayout.h"
#include "ui/console/StripLayout.h"
#include "ui/imgui/DuskTheme.h"

#include <DuskWidgets.hpp>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

// The native strip's EQ section drawn headlessly, as imgui_console_strip.cpp draws
// the strip: what is asserted is what it writes to the session through the
// console controller, which menus and editors it asks for, and where it says its
// controls are.

namespace dw = DuskWidgets;
using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;
using EqMode = ChannelStripParams::EqMode;

namespace
{
constexpr int kTrack = 2;
const std::string kPrefix = "track.2.";

class EqRig
{
public:
    explicit EqRig (float windowScale = 1.0f) : scale (windowScale)
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.DisplaySize = ImVec2 (4000.0f, 2400.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        // Lines drawn from the atlas would sample it away from the white pixel and
        // read as text to glyphExtent().
        ImGui::GetStyle().AntiAliasedLinesUseTex = false;
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        ImFont* const font = io.Fonts->Fonts.front();
        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;
        fonts.captionBold = fonts.labelBold = fonts.pillBold = fonts.titleBold = fonts.valueBold = font;

        controller.emplace (*session, model, transport, [] { return 48000.0; });
        services.toggleEditor = [this] (EditorRef editor)
        {
            editors.push_back (editor);
            editorUp = ! editorUp;
        };
        services.editorOpen = [this] (EditorRef) { return editorUp; };

        auto owned = std::make_unique<EqSection>();
        eq = owned.get();
        view.setSection (StripSlot::eq, std::move (owned));

        ConsoleFramesInput input;
        input.width = 1600;
        input.height = 900;
        area = layoutConsoleFrames (input).channel[(size_t) kTrack];
    }

    ~EqRig() { ImGui::DestroyContext (context); }

    void frame()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos (ImVec2 (0.0f, 0.0f));
        ImGui::SetNextWindowSize (ImGui::GetIO().DisplaySize);
        ImGui::Begin ("##console", nullptr,
                      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                          | ImGuiWindowFlags_NoScrollbar);
        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = &imgui::consolePalette().widgets;
        ctx.fonts = &fonts;
        ctx.drag = &drag;
        ctx.entry = &entry;
        ctx.scale = scale;

        bounds.clear();
        ConsoleFrame console { ctx, *session, model, *controller, services,
                               [this] (dusk::MenuModel menu, float, float) { menus.push_back (std::move (menu)); },
                               bounds, ImVec2 (0.0f, 0.0f), scale, interactive, nullptr };
        view.draw (console, area);
        vertices.assign (ctx.dl->VtxBuffer.begin(), ctx.dl->VtxBuffer.end());
        textures.clear();
        for (const auto& command : ctx.dl->CmdBuffer)
            if (command.ElemCount > 0) textures.insert (command.GetTexID());
        ImGui::End();
        ImGui::Render();
    }

    Rect boundsOf (const std::string& control) const
    {
        const auto it = bounds.find (kPrefix + control);
        INFO (control);
        REQUIRE (it != bounds.end());
        return it->second;
    }

    bool drawn (const std::string& control) const { return bounds.count (kPrefix + control) == 1; }

    // A point in console design pixels, in window pixels.
    ImVec2 window (float x, float y) const { return { x * scale, y * scale }; }

    void pressAt (ImVec2 at, ImGuiMouseButton button = ImGuiMouseButton_Left)
    {
        ImGui::GetIO().AddMousePosEvent (at.x, at.y);
        frame();
        frame();
        ImGui::GetIO().AddMouseButtonEvent (button, true);
        frame();
        ImGui::GetIO().AddMouseButtonEvent (button, false);
        frame();
        frame();
    }

    void click (const std::string& control, ImGuiMouseButton button = ImGuiMouseButton_Left)
    {
        const auto r = boundsOf (control);
        pressAt (window ((float) r.x + (float) r.w * 0.5f, (float) r.y + (float) r.h * 0.5f), button);
    }

    // The readout under a knob, typed into and committed with Enter.
    void type (const std::string& control, const char* text)
    {
        const auto r = boundsOf (control);
        pressAt (window ((float) r.x + (float) r.w * 0.5f, (float) r.bottom() - 4.0f));
        frame();
        frame();
        ImGui::GetIO().AddInputCharactersUTF8 (text);
        frame();
        ImGui::GetIO().AddKeyEvent (ImGuiKey_Enter, true);
        frame();
        ImGui::GetIO().AddKeyEvent (ImGuiKey_Enter, false);
        frame();
        frame();
    }

    // Drags a knob's dome straight up by `pixels` of design travel.
    void dragUp (const std::string& control, float pixels)
    {
        const auto r = boundsOf (control);
        const float x = (float) r.x + (float) r.w * 0.5f;
        const float y = (float) r.y + ((float) r.h - 10.0f) * 0.5f;
        auto& io = ImGui::GetIO();
        const auto start = window (x, y);
        io.AddMousePosEvent (start.x, start.y);
        frame();
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
        frame();
        for (int step = 1; step <= 8; ++step)
        {
            const auto at = window (x, y - pixels * (float) step / 8.0f);
            io.AddMousePosEvent (at.x, at.y);
            frame();
        }
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
        frame();
        frame();
    }

    // Where text was drawn inside a design-pixel rectangle of the strip, in window
    // pixels: the extent of every vertex that samples a glyph.
    std::pair<ImVec2, ImVec2> glyphExtent (const Rect& stripLocal) const
    {
        const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
        const auto tl = window ((float) (area.x + stripLocal.x), (float) (area.y + stripLocal.y));
        const auto br = window ((float) (area.x + stripLocal.right()), (float) (area.y + stripLocal.bottom()));
        ImVec2 lo { FLT_MAX, FLT_MAX }, hi { -FLT_MAX, -FLT_MAX };
        for (const auto& v : vertices)
        {
            if (std::abs (v.uv.x - white.x) < 1.0e-7f && std::abs (v.uv.y - white.y) < 1.0e-7f) continue;
            if (v.pos.x < tl.x || v.pos.x > br.x || v.pos.y < tl.y || v.pos.y > br.y) continue;
            lo = { std::min (lo.x, v.pos.x), std::min (lo.y, v.pos.y) };
            hi = { std::max (hi.x, v.pos.x), std::max (hi.y, v.pos.y) };
        }
        return { lo, hi };
    }

    ChannelStripParams& strip() { return session->track (kTrack).strip; }
    ChannelLayout layout() const { return view.layoutFor (*session, model, area); }

    float scale = 1.0f;
    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
    dw::EntryState entry;
    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    std::optional<ConsoleController> controller;
    StripServices services;
    ChannelStripView view { kTrack };
    EqSection* eq = nullptr;
    ControlBounds bounds;
    Rect area;
    bool interactive = true;
    std::vector<ImDrawVert> vertices;
    std::set<ImTextureID> textures;

    std::vector<dusk::MenuModel> menus;
    std::vector<EditorRef> editors;
    bool editorUp = false;
};

std::vector<std::string> texts (const std::vector<dusk::MenuItem>& items)
{
    std::vector<std::string> out;
    for (const auto& item : items)
        if (item.kind != dusk::MenuItem::Kind::separator) out.push_back (item.text);
    return out;
}
} // namespace

TEST_CASE ("Native EQ section: every control it draws is a console semantics node, and the other way round",
           "[console][imgui][eq]")
{
    EqRig rig;
    rig.frame();
    REQUIRE_FALSE (rig.vertices.empty());

    ConsoleSemantics semantics { *rig.session, rig.model, *rig.controller };
    std::set<std::string> nodes, drawn;
    std::vector<std::string> order;
    for (const auto& node : semantics.nodes())
        if (node.id.rfind (kPrefix + "eq", 0) == 0)
        {
            nodes.insert (node.id);
            order.push_back (node.id.substr (kPrefix.size()));
        }
    CHECK (order == std::vector<std::string> {
        "eq", "eq.enabled", "eq.editor", "eq.graph", "eq.digital", "eq.eType", "eq.gType",
        "eq.hpf.enabled", "eq.hpf", "eq.lpf.enabled", "eq.lpf",
        "eq.hf.gain", "eq.hf.frequency", "eq.hf.shape", "eq.hm.gain", "eq.hm.frequency", "eq.hm.q",
        "eq.lm.gain", "eq.lm.frequency", "eq.lm.q", "eq.lf.gain", "eq.lf.frequency", "eq.lf.shape" });
    for (const auto& [id, r] : rig.bounds)
        if (id.rfind (kPrefix + "eq", 0) == 0)
        {
            drawn.insert (id);
            INFO (id);
            CHECK_FALSE (r.isEmpty());
            CHECK (r.x >= rig.area.x);
            CHECK (r.right() <= rig.area.right());
        }
    CHECK (drawn == nodes);

    semantics.setFrameBounds (rig.bounds);
    const auto shape = semantics.find (kPrefix + "eq.lf.shape");
    REQUIRE (shape.has_value());
    CHECK (shape->bounds == rig.boundsOf ("eq.lf.shape"));
}

TEST_CASE ("Native EQ section: knobs and their readouts write through the controller", "[console][imgui][eq]")
{
    EqRig rig;
    rig.frame();
    auto& strip = rig.strip();
    REQUIRE_FALSE (strip.eqEnabled.load());

    SECTION ("a drag turns a band up and engages the EQ")
    {
        rig.dragUp ("eq.hm.gain", 40.0f);
        CHECK (strip.hmGainDb.load() > 3.0f);
        CHECK (strip.eqEnabled.load());
    }
    SECTION ("a band frequency takes kHz")
    {
        rig.type ("eq.hf.frequency", "5k");
        CHECK_THAT (strip.hfFreq.load(), WithinAbs (5000.0, 1.0e-3));
    }
    for (const int width : { consolelayout::kMinChannelWidth, consolelayout::kEightUpChannelWidth })
        DYNAMIC_SECTION ("both mid-band readouts take input at " << width << " px")
        {
            rig.area.w = width;
            rig.frame();
            rig.type ("eq.lm.frequency", "480");
            rig.type ("eq.hm.frequency", "2.4k");
            CHECK_THAT (strip.lmFreq.load(), WithinAbs (480.0, 1.0e-3));
            CHECK_THAT (strip.hmFreq.load(), WithinAbs (2400.0, 1.0e-3));
        }
    SECTION ("a band gain takes a signed number, clamped to its range")
    {
        rig.type ("eq.lf.gain", "+40");
        CHECK_THAT (strip.lfGainDb.load(), WithinAbs (ChannelStripParams::kBandGainMax, 1.0e-6));
    }
    SECTION ("a filter switches on above OFF, and OFF switches it off")
    {
        rig.type ("eq.hpf", "100");
        CHECK_THAT (strip.hpfFreq.load(), WithinAbs (100.0, 1.0e-3));
        CHECK (strip.hpfEnabled.load());
        rig.type ("eq.hpf", "off");
        CHECK_THAT (strip.hpfFreq.load(), WithinAbs (ChannelStripParams::kHpfOffHz, 1.0e-3));
        CHECK_FALSE (strip.hpfEnabled.load());
    }
    SECTION ("text that is not a value changes nothing")
    {
        rig.type ("eq.lm.q", "wide");
        CHECK_THAT (strip.lmQ.load(), WithinAbs (kEqBandQDefault, 1.0e-6));
        CHECK_FALSE (strip.eqEnabled.load());
    }
    SECTION ("while covered nothing takes input")
    {
        rig.interactive = false;
        rig.dragUp ("eq.hm.gain", 40.0f);
        rig.type ("eq.hf.frequency", "5k");
        CHECK_THAT (strip.hmGainDb.load(), WithinAbs (0.0, 1.0e-6));
        CHECK_THAT (strip.hfFreq.load(), WithinAbs (ChannelStripParams::kHfFreqDefault, 1.0e-3));
    }
}

TEST_CASE ("Native EQ section: the shelf/bell switches work by pointer and by their accessible toggle",
           "[console][imgui][eq]")
{
    EqRig rig;
    rig.frame();
    auto& strip = rig.strip();

    rig.click ("eq.lf.shape");
    CHECK (strip.eqLfBell.load());
    CHECK (strip.eqEnabled.load());
    rig.click ("eq.lf.shape");
    CHECK_FALSE (strip.eqLfBell.load());

    ConsoleSemantics semantics { *rig.session, rig.model, *rig.controller };
    semantics.setFrameBounds (rig.bounds);
    auto node = semantics.find (kPrefix + "eq.hf.shape");
    REQUIRE (node.has_value());
    CHECK (node->role == Role::toggle);
    CHECK (offers (node->actions, Action::toggle));
    CHECK (offers (node->actions, Action::focus));
    CHECK (node->title == "Track 3 HF shape");
    CHECK (node->valueText == "Shelf");
    CHECK (node->bounds == rig.boundsOf ("eq.hf.shape"));

    CHECK (semantics.perform (node->id, semantics.generation(), Action::toggle) == ActionResult::done);
    CHECK (strip.eqHfBell.load());
    node = semantics.find (kPrefix + "eq.hf.shape");
    CHECK (node->checked == std::optional<bool> (true));
    CHECK (node->valueText == "Bell");
}

TEST_CASE ("Native EQ section: the header engages the EQ and opens its editor; the type row picks the voicing",
           "[console][imgui][eq]")
{
    EqRig rig;
    rig.frame();
    auto& strip = rig.strip();

    rig.click ("eq.enabled");
    CHECK (strip.eqEnabled.load());
    rig.click ("eq.enabled");
    CHECK_FALSE (strip.eqEnabled.load());

    const EditorRef eqEditor { EditorKind::channelEq, kTrack };
    rig.click ("eq.editor");
    CHECK (rig.editors == std::vector<EditorRef> { eqEditor });
    CHECK (rig.editorUp);

    rig.click ("eq.digital");
    CHECK (strip.eqMode() == EqMode::Digital);
    rig.click ("eq.gType");
    CHECK (strip.eqMode() == EqMode::GType);
    rig.click ("eq.eType");
    CHECK (strip.eqMode() == EqMode::EType);
    CHECK (rig.menus.empty());
}

TEST_CASE ("Native EQ section: the header's right click opens the EQ menu, and its picks land",
           "[console][imgui][eq]")
{
    EqRig rig;
    rig.frame();
    auto& strip = rig.strip();
    rig.click ("eq.editor", ImGuiMouseButton_Right);
    REQUIRE (rig.menus.size() == 1);
    const auto menu = rig.menus.front();
    CHECK (menu.find (menus::kEqEType)->ticked);
    CHECK (menu.findText ("Edit LF") == nullptr);
    CHECK (menu.findText ("LF bell") == nullptr);
    CHECK (menu.findText ("HF bell") == nullptr);

    CHECK (menu.trigger (menus::kEqGType));
    CHECK (strip.eqMode() == EqMode::GType);

    strip.eqEnabled.store (false);
    strip.lmGainDb.store (6.0f);
    strip.hpfFreq.store (120.0f);
    strip.hpfEnabled.store (true);
    CHECK (menu.trigger (menus::kEqReset));
    CHECK_THAT (strip.lmGainDb.load(), WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (strip.hpfFreq.load(), WithinAbs (ChannelStripParams::kHpfOffHz, 1.0e-6));
    CHECK_FALSE (strip.hpfEnabled.load());
    CHECK_FALSE (strip.eqHfBell.load());
    CHECK_FALSE (strip.eqEnabled.load());

    const EditorRef eqEditor { EditorKind::channelEq, kTrack };
    CHECK (menu.trigger (menus::kEqEditor));
    CHECK (rig.editors == std::vector<EditorRef> { eqEditor });
    CHECK (menu.trigger (menus::kEqEditor));
    CHECK (rig.editors.size() == 1);

    SECTION ("a knob's right click is its MIDI learn, not the EQ menu")
    {
        rig.menus.clear();
        rig.click ("eq.hf.gain", ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        CHECK (rig.menus.front().findText ("MIDI Learn (this track)...") != nullptr);
    }
    SECTION ("the low-pass knob has no learn, and its right click opens nothing")
    {
        rig.menus.clear();
        rig.click ("eq.lpf", ImGuiMouseButton_Right);
        CHECK (rig.menus.empty());
    }
}

TEST_CASE ("Native EQ section: the graph starts hidden, the graph button shows it, or under the timeline expands the controls",
           "[console][imgui][eq]")
{
    EqRig rig;
    rig.frame();
    CHECK_FALSE (rig.eq->graphShown());
    CHECK (rig.layout().eqGraph.isEmpty());
    CHECK (rig.layout().eqPanelShown);
    rig.click ("eq.graph");
    CHECK (rig.eq->graphShown());
    CHECK_FALSE (rig.layout().eqGraph.isEmpty());
    rig.click ("eq.graph");
    CHECK_FALSE (rig.eq->graphShown());
    CHECK (rig.layout().eqGraph.isEmpty());

    rig.model.userCompact = true;
    rig.frame();
    if (! rig.drawn ("eq.graph"))
        SKIP ("the strip is too short for the EQ controls under the timeline");
    CHECK_FALSE (rig.layout().eqPanelShown);
    CHECK_FALSE (rig.layout().eqGraph.isEmpty());
    rig.click ("eq.graph");
    CHECK (rig.eq->controlsExpanded());
    CHECK (rig.layout().eqPanelShown);
    CHECK_FALSE (rig.eq->graphShown());
}

TEST_CASE ("Console accessibility opens the channel EQ editor, graph and menu", "[a11y][console][imgui][eq]")
{
    namespace a11y = duskstudio::a11y;
    EqRig rig;
    ShellServices shell;
    shell.showMenu = [&rig] (dusk::MenuModel menu, float, float) { rig.menus.push_back (std::move (menu)); };
    ConsoleAccessibility tree (*rig.session, rig.model, *rig.controller, rig.services, shell);
    tree.setChannelEqActions (
        [&rig] (int track)
        {
            CHECK (track == kTrack);
            rig.eq->toggleGraph (rig.model.userCompact);
            return true;
        },
        [&rig] (int track)
        {
            CHECK (track == kTrack);
            return rig.eq->menu (*rig.session, *rig.controller, rig.services, track,
                                 rig.model.compact() && ! rig.layout().eqBandArea.isEmpty());
        });
    const auto act = [&tree] (const std::string& control, a11y::Action action)
    {
        return tree.perform (kPrefix + control, tree.semantics().generation(), action, 0.0, {});
    };
    REQUIRE (rig.layout().eqGraph.isEmpty());
    REQUIRE (act ("eq.graph", a11y::Action::press) == a11y::ActionResult::done);
    CHECK_FALSE (rig.layout().eqGraph.isEmpty());
    REQUIRE (act ("eq.graph", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (rig.layout().eqGraph.isEmpty());

    REQUIRE (act ("eq", a11y::Action::showMenu) == a11y::ActionResult::done);
    REQUIRE (rig.menus.size() == 1);
    const auto& menu = rig.menus.front();
    for (const char* label : { "Clean - Multi-Q 2", "Brown - E-series, classic", "Black - G-series, modern",
                               "Reset EQ", "Open editor..." })
        CHECK (menu.findText (label) != nullptr);
    REQUIRE (rig.menus.front().trigger (menus::kEqDigital));
    CHECK (rig.session->track (kTrack).strip.eqMode() == ChannelStripParams::EqMode::Digital);

    REQUIRE (act ("eq.editor", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::channelEq, kTrack } });
}

TEST_CASE ("Native EQ section: compact mode shows the band its heading or the menu picks",
           "[console][imgui][eq]")
{
    EqRig rig;
    rig.model.autoCompact = true;
    rig.frame();
    const auto layout = rig.layout();
    if (layout.eqBandArea.isEmpty()) SKIP ("the strip is too short for the compact EQ panel");
    CHECK (rig.eq->compactBand() == 3);
    CHECK (rig.drawn ("eq.lf.gain"));
    CHECK_FALSE (rig.drawn ("eq.hf.gain"));

    const auto heading = layout.eqBandLabel[0];
    rig.pressAt (rig.window ((float) (rig.area.x + heading.centreX()), (float) (rig.area.y + heading.centreY())));
    CHECK (rig.eq->compactBand() == 0);
    CHECK (rig.drawn ("eq.hf.gain"));
    CHECK (rig.drawn ("eq.hf.shape"));
    CHECK_FALSE (rig.drawn ("eq.lf.gain"));

    rig.click ("eq.editor", ImGuiMouseButton_Right);
    REQUIRE (rig.menus.size() == 1);
    CHECK (rig.menus.front().find (menus::kEqBandFirst)->ticked);
    CHECK (rig.menus.front().trigger (menus::kEqBandFirst + 2));
    rig.frame();
    CHECK (rig.eq->compactBand() == 2);
    CHECK (rig.drawn ("eq.lm.q"));
}

TEST_CASE ("Native EQ section: the legends are text at the window's scale, not a stretched raster",
           "[console][imgui][eq]")
{
    static constexpr float kScales[] { 1.0f, 1.5f, 2.0f };
    float freqWidth = 0.0f;
    for (const float scale : kScales)
    {
        INFO (scale);
        EqRig rig (scale);
        rig.frame();
        CHECK (rig.textures == std::set<ImTextureID> { static_cast<ImTextureID> (1) });
        const auto legend = rig.layout().eqLegend[1];
        const auto [lo, hi] = rig.glyphExtent (legend);
        REQUIRE (hi.x > lo.x);
        const float width = hi.x - lo.x;
        CHECK (width <= (float) legend.w * scale);
        if (freqWidth <= 0.0f) freqWidth = width;
        else CHECK_THAT (width / freqWidth, WithinAbs (scale, 0.1));
    }
}

namespace
{
// Vertices in the "in" green that a control's bounds hold, and whether any of them
// sample a glyph.
std::pair<int, bool> litAndLabelled (const EqRig& rig, const char* control)
{
    const auto r = rig.boundsOf (control);
    const auto tl = rig.window ((float) r.x, (float) r.y), br = rig.window ((float) r.right(), (float) r.bottom());
    const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
    const ImU32 green = imgui::consolePalette().widgets.lampOn;
    int lit = 0;
    bool labelled = false;
    for (const auto& v : rig.vertices)
    {
        if (v.pos.x < tl.x || v.pos.x > br.x || v.pos.y < tl.y || v.pos.y > br.y) continue;
        const bool glyph = std::abs (v.uv.x - white.x) > 1.0e-7f || std::abs (v.uv.y - white.y) > 1.0e-7f;
        labelled = labelled || glyph;
        if (! glyph && v.col == green) ++lit;
    }
    return { lit, labelled };
}
} // namespace

TEST_CASE ("Native EQ section: a shelf/bell switch draws its shape, and only BELL lights green",
           "[console][imgui][eq]")
{
    for (const int width : { duskstudio::consolelayout::kFullFaceChannelWidth, 114 })
        for (const float scale : { 1.0f, 1.5f, 2.0f })
        {
            INFO (width << " px strip at " << scale << "x");
            EqRig rig (scale);
            rig.area.w = width;
            rig.strip().eqLfBell.store (false);
            rig.strip().eqHfBell.store (true);
            rig.frame();
            const auto [shelfLit, shelfLabel] = litAndLabelled (rig, "eq.lf.shape");
            const auto [bellLit, bellLabel] = litAndLabelled (rig, "eq.hf.shape");
            CHECK (shelfLit == 0);
            CHECK (bellLit > 0);
            CHECK_FALSE (shelfLabel);
            CHECK_FALSE (bellLabel);
        }
}

TEST_CASE ("Native EQ section: a pass filter's switch lights green only while the filter is in",
           "[console][imgui][eq]")
{
    for (const float scale : { 1.0f, 1.5f })
    {
        INFO (scale);
        EqRig rig (scale);
        rig.strip().hpfEnabled.store (true);
        rig.strip().lpfEnabled.store (false);
        rig.frame();
        CHECK (litAndLabelled (rig, "eq.hpf.enabled").first > 0);
        CHECK (litAndLabelled (rig, "eq.lpf.enabled").first == 0);
        CHECK (litAndLabelled (rig, "eq.lpf.enabled").second);
    }
}

namespace
{
struct Painted
{
    ImU32 back = 0; // the first solid colour drawn in the box: its own fill
    std::set<ImU32> marks, letters;
};

Painted paintedIn (const EqRig& rig, const Rect& box)
{
    const auto tl = rig.window ((float) box.x, (float) box.y);
    const auto br = rig.window ((float) box.right(), (float) box.bottom());
    const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
    Painted painted;
    for (const auto& v : rig.vertices)
    {
        if (v.pos.x < tl.x || v.pos.x > br.x || v.pos.y < tl.y || v.pos.y > br.y) continue;
        if ((v.col >> IM_COL32_A_SHIFT) != 255) continue;
        // The section's rim touches the graph button's corner.
        if (v.col == imgui::consolePalette().moduleRim) continue;
        const bool glyph = std::abs (v.uv.x - white.x) > 1.0e-7f || std::abs (v.uv.y - white.y) > 1.0e-7f;
        if (glyph) painted.letters.insert (v.col);
        else if (painted.back == 0) painted.back = v.col;
        else if (v.col != painted.back) painted.marks.insert (v.col);
    }
    return painted;
}

Rect graphBox (const EqRig& rig)
{
    const auto graph = rig.layout().eqGraph;
    REQUIRE_FALSE (graph.isEmpty());
    return { rig.area.x + graph.x, rig.area.y + graph.y, graph.w, graph.h };
}

double luminance (ImU32 colour)
{
    const auto channel = [colour] (int shift)
    {
        const double c = static_cast<double> ((colour >> shift) & 0xff) / 255.0;
        return c <= 0.03928 ? c / 12.92 : std::pow ((c + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel (IM_COL32_R_SHIFT) + 0.7152 * channel (IM_COL32_G_SHIFT)
         + 0.0722 * channel (IM_COL32_B_SHIFT);
}

double contrast (ImU32 a, ImU32 b)
{
    const double la = luminance (a), lb = luminance (b);
    return (std::max (la, lb) + 0.05) / (std::min (la, lb) + 0.05);
}
} // namespace

TEST_CASE ("Native EQ section: the graph and the unlit switches take the console's appearance",
           "[console][imgui][eq]")
{
    struct RestoreAppearance
    {
        bool light = imgui::lightAppearance();
        unsigned int tint = imgui::lightTintRgb();
        ~RestoreAppearance()
        {
            imgui::setLightAppearance (light);
            imgui::setLightTintRgb (tint);
        }
    } restore;
    SECTION ("Dark") { imgui::setLightAppearance (false); }
    SECTION ("Light")
    {
        imgui::setLightAppearance (true);
        imgui::setLightTintRgb (imgui::kDefaultLightTint);
    }
    SECTION ("Light on the darkest background it allows")
    {
        imgui::setLightAppearance (true);
        imgui::setLightTintRgb (0x000000);
    }

    EqRig rig;
    auto& strip = rig.strip();
    strip.eqEnabled.store (true);
    strip.eqHfBell.store (false);
    strip.eqLfBell.store (false);
    strip.hpfEnabled.store (false);
    strip.lpfEnabled.store (false);
    rig.eq->toggleGraph (false);
    rig.frame();
    const auto graph = graphBox (rig);

    const auto check = [&] (const char* what, const Rect& box)
    {
        INFO (what);
        const auto painted = paintedIn (rig, box);
        if (imgui::lightAppearance()) CHECK (luminance (painted.back) > 0.5);
        else CHECK (luminance (painted.back) < 0.05);
        double strongest = 0.0;
        for (const auto mark : painted.marks) strongest = std::max (strongest, contrast (mark, painted.back));
        for (const auto letter : painted.letters) CHECK (contrast (letter, painted.back) >= 4.5);
        CHECK ((strongest >= 4.5 || ! painted.letters.empty()));
    };
    check ("graph", graph);
    for (const char* control : { "eq.graph", "eq.hpf.enabled", "eq.lpf.enabled", "eq.hf.shape", "eq.lf.shape" })
        check (control, rig.boundsOf (control));

    const auto flat = paintedIn (rig, graph);
    CHECK_FALSE (flat.letters.empty());
    for (auto* gain : { &strip.hfGainDb, &strip.hmGainDb, &strip.lmGainDb, &strip.lfGainDb })
    {
        gain->store (6.0f);
        rig.frame();
        const auto boosted = paintedIn (rig, graph);
        gain->store (0.0f);
        std::vector<ImU32> dot;
        std::set_difference (boosted.marks.begin(), boosted.marks.end(), flat.marks.begin(), flat.marks.end(),
                             std::back_inserter (dot));
        REQUIRE (dot.size() == 1);
        CHECK (contrast (dot.front(), boosted.back) >= 4.0);
    }
}

TEST_CASE ("Native EQ section: the graph draws one response line, with a dot on it for each adjusted band",
           "[console][imgui][eq]")
{
    for (const auto mode : { EqMode::EType, EqMode::GType, EqMode::Digital })
    {
        CAPTURE (mode);
        EqRig rig;
        auto& strip = rig.strip();
        strip.setEqMode (mode);
        strip.eqEnabled.store (true);
        rig.eq->toggleGraph (false);
        rig.frame();
        const auto graph = graphBox (rig);
        const auto flat = paintedIn (rig, graph).marks;
        strip.hfGainDb.store (7.0f);
        strip.hmGainDb.store (-9.0f);
        strip.lmGainDb.store (8.0f);
        strip.lfGainDb.store (4.0f);
        rig.frame();
        const auto adjusted = paintedIn (rig, graph).marks;
        std::vector<ImU32> dots;
        std::set_difference (adjusted.begin(), adjusted.end(), flat.begin(), flat.end(), std::back_inserter (dots));
        REQUIRE (dots.size() == 4);

        static constexpr ImU32 kLine = IM_COL32 (0xf4, 0xf5, 0xf0, 0xff);
        static constexpr ImU32 kRgb = ~IM_COL32_A_MASK;
        for (const auto colour : dots)
        {
            CAPTURE (colour);
            ImVec2 lo { FLT_MAX, FLT_MAX }, hi { -FLT_MAX, -FLT_MAX };
            for (const auto& v : rig.vertices)
            {
                if ((v.col & IM_COL32_A_MASK) == 0 || (v.col & kRgb) != (colour & kRgb)) continue;
                if (v.pos.x < (float) graph.x || v.pos.x > (float) graph.right()
                    || v.pos.y < (float) graph.y || v.pos.y > (float) graph.bottom()) continue;
                lo = { std::min (lo.x, v.pos.x), std::min (lo.y, v.pos.y) };
                hi = { std::max (hi.x, v.pos.x), std::max (hi.y, v.pos.y) };
            }
            CHECK (hi.x - lo.x <= 6.0f);
            CHECK (hi.y - lo.y <= 6.0f);
            const ImVec2 centre { (lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f };
            float fromLine = FLT_MAX;
            for (const auto& v : rig.vertices)
                if (v.col == kLine)
                    fromLine = std::min (fromLine, std::hypot (v.pos.x - centre.x, v.pos.y - centre.y));
            CHECK (fromLine <= 1.5f);
        }
    }
}

TEST_CASE ("Console parameters: Reset EQ flattens every control and leaves the engage switch",
           "[console][eq]")
{
    Session session;
    auto& strip = session.track (5).strip;
    strip.eqEnabled.store (true);
    strip.lpfFreq.store (8000.0f);
    strip.lpfEnabled.store (true);
    strip.hfGainDb.store (-4.0f);
    strip.lmFreq.store (450.0f);
    strip.hmQ.store (2.5f);
    strip.eqLfBell.store (true);

    CHECK (applyParameter (session, { Parameter::Kind::eqReset, 5, 0 }, 1.0f));
    CHECK (strip.eqEnabled.load());
    CHECK_FALSE (strip.lpfEnabled.load());
    CHECK_THAT (strip.lpfFreq.load(), WithinAbs (ChannelStripParams::kLpfOffHz, 1.0e-3));
    CHECK_THAT (strip.hfGainDb.load(), WithinAbs (0.0, 1.0e-6));
    CHECK_THAT (strip.lmFreq.load(), WithinAbs (ChannelStripParams::kLmFreqDefault, 1.0e-3));
    CHECK_THAT (strip.hmQ.load(), WithinAbs (kEqBandQDefault, 1.0e-6));
    CHECK_FALSE (strip.eqLfBell.load());
    CHECK_THAT (readParameter (session, { Parameter::Kind::eqReset, 5, 0 }), WithinAbs (0.0, 1.0e-6));

    strip.eqEnabled.store (false);
    strip.hfGainDb.store (3.0f);
    CHECK (applyParameter (session, { Parameter::Kind::eqReset, 5, 0 }, 1.0f));
    CHECK_FALSE (strip.eqEnabled.load());
}

TEST_CASE ("Console menus: the EQ menu", "[console][menu][eq]")
{
    std::vector<std::string> log;
    menus::EqMenuActions actions;
    actions.type = [&log] (EqMode mode) { log.push_back ("type " + std::to_string ((int) mode)); };
    actions.band = [&log] (int band) { log.push_back ("band " + std::to_string (band)); };
    actions.reset = [&log] { log.push_back ("reset"); };
    actions.editor = [&log] { log.push_back ("editor"); };

    menus::EqMenuState state;
    state.mode = EqMode::Digital;
    const auto menu = menus::eqMenu (state, actions);
    CHECK (texts (menu.items())
           == std::vector<std::string> { "Clean - Multi-Q 2", "Brown - E-series, classic", "Black - G-series, modern",
                                         "Reset EQ", "Open editor..." });
    CHECK (menu.find (menus::kEqDigital)->ticked);
    CHECK_FALSE (menu.find (menus::kEqEType)->ticked);
    CHECK (menu.trigger (menus::kEqGType));
    CHECK (menu.trigger (menus::kEqReset));
    CHECK (menu.trigger (menus::kEqEditor));
    CHECK (log == std::vector<std::string> { "type 1", "reset", "editor" });

    SECTION ("compact mode lists the bands, LF first")
    {
        state.bandChoice = true;
        state.band = 1;
        const auto compact = menus::eqMenu (state, actions);
        CHECK (texts (compact.items())
               == std::vector<std::string> { "Clean - Multi-Q 2", "Brown - E-series, classic",
                                             "Black - G-series, modern", "Edit LF", "Edit LM", "Edit HM",
                                             "Edit HF", "Reset EQ", "Open editor..." });
        CHECK (compact.find (menus::kEqBandFirst + 1)->ticked);
        CHECK (compact.trigger (menus::kEqBandFirst + 3));
        CHECK (log.back() == "band 3");
    }
    SECTION ("without an editor the item is listed but cannot be picked")
    {
        actions.editor = nullptr;
        const auto bare = menus::eqMenu (state, actions);
        CHECK_FALSE (bare.find (menus::kEqEditor)->enabled);
    }
}
