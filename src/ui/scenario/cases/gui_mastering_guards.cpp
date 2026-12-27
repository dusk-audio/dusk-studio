#include "../GuiScenarioSupport.h"
#include "../../LargestUniformRect.h"
#include "../../../foundation/Json.h"
#include "../../../session/SessionSerializer.h"
#include "../../mastering/MasteringPageModel.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "../../imgui/DuskPanelWindow.h"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

// The MASTERING page's modules with nothing clicked: every setting each one has in
// the session has a control on the page, and no module's panel is mostly empty.
// The multiband compressor's controls are held by gui.mastering_comp_panel.
namespace duskstudio::scenario::gui
{
namespace
{
// The most of a module's panel one flat rectangle of a single colour may cover.
constexpr double kFlatCeiling = 0.40;

struct Module
{
    int index;
    const char* panel;
    const char* title;
    // The session keys under "mastering" that belong to this module.
    const char* prefix;
    // Session keys the page deliberately has no control for.
    std::vector<std::string> uncontrolled;
    // Controls the page has that hold no session value.
    std::vector<std::string> viewOnly;
};

const std::vector<Module>& modules()
{
    static const std::vector<Module> all {
        { 0, "mastering-eq", "MASTERING EQ", "eq_",
          // The shelves keep a fixed slope; the rest are the Tube-EQ settings older
          // sessions carry, which nothing plays any more.
          { "eq_band_0_q", "eq_band_4_q", "eq_lf_boost", "eq_hf_boost", "eq_hf_atten", "eq_tube_drive",
            "eq_output_gain_db" },
          { "fft" } },
        { 2, "mastering-limiter", "LIMITER", "limiter_", {}, { "limiter_clip" } },
        { 3, "mastering-phase", "PHASE", "phase_", {}, { "phase_display", "phase_reset", "phase_mono" } },
    };
    return all;
}

std::string joined (const std::vector<std::string>& names)
{
    std::string text;
    for (const auto& name : names)
        text += (text.empty() ? "" : ", ") + name;
    return text;
}

std::string sizeText (GuiHost& host)
{
    const auto now = host.mainWindowSize();
    return now.size() >= 2 ? std::to_string (now[0]) + " x " + std::to_string (now[1]) : std::string ("unknown size");
}

std::optional<ScenarioResult> requireMasteringPanels (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    auto& engine = ctx.engine();
    if (! engine.getTransport().isStopped() || engine.getMasteringPlayer().isPlaying() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and mastering player and no modal");
    if (! host.canEmbedPluginEditors())
        return ScenarioResult::skip ("requires a window the native mastering panels can embed into");
    return std::nullopt;
   #endif
}

struct Layout
{
    int width, height;
    std::string name;
    bool sideBySide = false;
};

// A window a pixel wider than the narrowest that shows every module side by side,
// as short as the window goes: every panel at its minimum width.
Layout narrowestSideBySide (GuiHost& host, const std::vector<int>& size)
{
    return { host.masteringSideBySideWidth() + 1, size[3], "the narrowest window with every module side by side", true };
}

// Wide enough for every module side by side, then the smallest window, where one
// module shows at a time.
std::vector<Layout> layouts (GuiHost& host, const std::vector<int>& size, bool all)
{
    std::vector<Layout> list { { 1424, 1120, "a 1424 x 1120 window" }, narrowestSideBySide (host, size) };
    if (all)
    {
        list.push_back ({ std::max (1440, size[0]), std::max (900, size[1]), "the window the case found, widened" });
        list.push_back ({ 1920, 1080, "a 1920 x 1080 window" });
        list.push_back ({ 1366, 768, "a 1366 x 768 window" });
        list.push_back ({ std::max (size[2], 1040), std::max (size[3], 900), "a compact window" });
    }
    list.push_back ({ size[2], size[3], "the smallest window" });
    return list;
}

// For each layout and each module: size the window, pick the module where the page
// shows one at a time, wait for its panel to draw twice, then check it.
void pushModuleSteps (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::vector<Layout>& list,
                      const std::vector<int>& indices,
                      std::function<void (const Layout&, int module, const std::string& panel)> check)
{
    auto frames = std::make_shared<std::uint64_t> (0);
    for (const auto& layout : list)
        for (std::size_t m = 0; m < indices.size(); ++m)
        {
            const int module = indices[m];
            const std::string panel = module == 0 ? "mastering-eq" : module == 1 ? "mastering-comp"
                                    : module == 2 ? "mastering-limiter" : "mastering-phase";
            const bool resize = m == 0;
            steps.push_back ({ 0, [&host, &ctx, frames, layout, module, panel, resize]
            {
                if (resize)
                    ctx.expect (host.resizeMainWindow (layout.width, layout.height),
                                "could not size the window for " + layout.name);
                host.restoreMasteringModule (module);
                *frames = host.panelFrames (panel).value_or (0);
            } });
            steps.push_back ({ 400, [&host, &ctx, layout, module, panel, check]
            {
                if (layout.sideBySide)
                    ctx.expect (! host.masteringModulePickerShown(), "in " + layout.name + " (" + sizeText (host)
                                                                         + ") the page shows one module at a time");
                check (layout, module, panel);
            }, [&host, frames, panel]
            {
                const auto drawn = host.panelFrames (panel);
                if (! drawn) return false;
                // A layout switch that put up a new window starts its count again.
                if (*drawn < *frames) *frames = 0;
                return *drawn >= *frames + 2;
            }, "the " + panel + " panel did not draw in " + layout.name });
        }
}

// On the MASTERING page with nothing clicked, every setting the session holds for
// the EQ, the limiter and Phase has a control the module's panel drew whole, inside
// it and clear of the others, as do the panel's own switches: at each window size,
// and in the smallest window with each module picked in turn. A setting added to the
// session without a control on the page fails here.
std::optional<ScenarioResult> runMasteringModuleControls (GuiHost& host, ScenarioContext& ctx)
{
    if (auto skip = requireMasteringPanels (host, ctx)) return skip;
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size and its limits are unavailable");

    const auto saved = ctx.tempDir() / "keys" / "session.json";
    std::filesystem::create_directories (saved.parent_path());
    if (! SessionSerializer::save (ctx.session(), saved)) return ScenarioResult::fail ("could not save the session");
    const auto root = dusk::json::Json::parse (fileBytes (saved), nullptr, false);
    if (root.is_discarded() || ! dusk::json::has (root, "mastering") || ! root["mastering"].is_object())
        return ScenarioResult::fail ("the saved session has no mastering settings");
    std::vector<std::string> sessionKeys;
    for (auto it = root["mastering"].begin(); it != root["mastering"].end(); ++it)
        sessionKeys.push_back (it.key());

    auto expected = std::make_shared<std::vector<std::vector<std::string>>>();
    for (const auto& module : modules())
    {
        std::vector<std::string> names;
        const std::set<std::string> skipped (module.uncontrolled.begin(), module.uncontrolled.end());
        for (const auto& key : sessionKeys)
            if (key.rfind (module.prefix, 0) == 0 && skipped.count (key) == 0)
                names.push_back (key);
        if (names.empty())
            return ScenarioResult::fail (std::string ("the session holds no ") + module.prefix + " settings");
        for (const auto& key : module.uncontrolled)
            if (std::find (sessionKeys.begin(), sessionKeys.end(), key) == sessionKeys.end())
                return ScenarioResult::fail ("the session no longer holds " + key + "; take it off the list");
        names.insert (names.end(), module.viewOnly.begin(), module.viewOnly.end());
        expected->push_back (names);
    }

    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Mastering);
    if (host.masteringPanelsOpen() < 0) return ScenarioResult::skip ("this build has no native mastering panels");
    const int picked = host.masteringModuleIndex();
    ctx.cleanup ([&host, size, picked]
    {
        drainModals (host);
        host.restoreMasteringModule (picked);
        host.resizeMainWindow (size[0], size[1]);
    });

    std::vector<int> indices;
    for (const auto& module : modules())
        indices.push_back (module.index);
    auto steps = std::make_shared<std::vector<Step>>();
    pushModuleSteps (host, ctx, *steps, layouts (host, size, true), indices,
                     [&host, &ctx, expected] (const Layout& layout, int index, const std::string& panel)
    {
        const bool compact = host.masteringModulePickerShown();
        for (std::size_t m = 0; m < modules().size(); ++m)
        {
            const auto& module = modules()[m];
            if (module.index != index) continue;
            std::vector<std::string> hidden;
            for (const auto& name : (*expected)[m])
                if (! host.masteringControl (module.panel, name)) hidden.push_back (name);
            ctx.note (std::string (module.title) + " in " + layout.name + " (" + sizeText (host)
                      + (compact ? ", compact" : "") + "): " + std::to_string ((*expected)[m].size()) + " controls");
            ctx.expect (hidden.empty(), "in " + layout.name + (compact ? " with " + panel + " picked" : "")
                                            + ", " + module.title + " does not show " + joined (hidden) + " whole");
        }
    });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringModuleControls { Scenario {
    "gui.mastering_module_controls", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringModuleControls (host, ctx); }
} };

std::optional<ScenarioResult> runLimiterClipReset (GuiHost& host, ScenarioContext& ctx)
{
    if (auto skip = requireMasteringPanels (host, ctx)) return skip;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto& params = ctx.session().mastering();
    ctx.keep (params.heldLimiterInputDb);
    ctx.keep (params.heldLimiterOutputDb);
    ctx.keep (params.heldLimiterReductionDb);
    ctx.keep (params.limiterEnabled);
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Mastering);
    const int picked = host.masteringModuleIndex();
    ctx.cleanup ([&host, picked] { host.restoreMasteringModule (picked); });
    host.restoreMasteringModule (2);

    static constexpr const char* kPanel = "mastering-limiter";
    const auto lampDrawn = [&host] (bool lit)
    {
        const auto top = host.masteringControl (kPanel, "limiter_clip", 1.0f);
        const auto bottom = host.masteringControl (kPanel, "limiter_clip", 0.0f);
        const auto* window = imgui::DuskPanelWindow::openForScenario (kPanel);
        const auto* frame = window != nullptr ? window->drawDataForScenario() : nullptr;
        if (! top || ! bottom || frame == nullptr) return false;
        // Only the left half of the CLIP hit area, clear of the red peak readouts.
        const float left = (*top)[0] - ((*bottom)[1] - (*top)[1] + 1.0f);
        const auto colour = lit ? IM_COL32 (244, 85, 65, 255) : IM_COL32 (80, 51, 54, 255);
        for (const auto* list : frame->CmdLists)
            for (const auto& v : list->VtxBuffer)
                if (v.col == colour && v.pos.x >= left && v.pos.x <= (*top)[0]
                    && v.pos.y >= (*top)[1] && v.pos.y <= (*bottom)[1])
                    return true;
        return false;
    };
    const bool enabled = params.limiterEnabled.load();
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&params]
    {
        params.heldLimiterInputDb.store (2.0f);
        params.heldLimiterOutputDb.store (-0.3f);
        params.heldLimiterReductionDb.store (3.0f);
    }, [&host] { return host.masteringControl (kPanel, "limiter_clip").has_value(); }, "CLIP was unavailable" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelClick (kPanel, "limiter_clip"), "CLIP did not take a click");
    }, [lampDrawn] { return lampDrawn (true); }, "the overload did not light CLIP" });
    steps->push_back ({ 0, [&ctx, &params, enabled]
    {
        ctx.expect (params.heldLimiterInputDb.load() < -90.0f, "CLIP did not clear the held input peak");
        ctx.expect (params.limiterEnabled.load() == enabled, "CLIP toggled the limiter");
        ctx.expect (std::abs (params.heldLimiterOutputDb.load() + 0.3f) < 0.001f, "CLIP changed the output hold");
        ctx.expect (std::abs (params.heldLimiterReductionDb.load() - 3.0f) < 0.001f, "CLIP changed the reduction hold");
        params.heldLimiterInputDb.store (0.1f);
    }, [lampDrawn] { return lampDrawn (false) && ! lampDrawn (true); }, "one click did not clear CLIP" });
    steps->push_back ({ 0, [] {}, [lampDrawn] { return lampDrawn (true); }, "the next overload did not relight CLIP" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
   #endif
    return std::nullopt;
}

const ScenarioRegistrar limiterClipReset { Scenario {
    "gui.mastering_limiter_clip_reset", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000, runLimiterClipReset
} };

// Each of the four module panels read back as the display shows it, in a 1424 x
// 1120 window and in the smallest one: no flat rectangle of one colour covers more
// than kFlatCeiling of a panel. A module whose controls went missing, or sit behind
// a click, leaves most of its panel bare and fails here.
std::optional<ScenarioResult> runMasteringPanelsFilled (GuiHost& host, ScenarioContext& ctx)
{
    if (auto skip = requireMasteringPanels (host, ctx)) return skip;
    if (! panelReadable (host)) return ScenarioResult::skip (kNoReadBack);
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size and its limits are unavailable");
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Mastering);
    if (host.masteringPanelsOpen() < 0) return ScenarioResult::skip ("this build has no native mastering panels");
    const int picked = host.masteringModuleIndex();
    ctx.cleanup ([&host, size, picked]
    {
        drainModals (host);
        host.restoreMasteringModule (picked);
        host.resizeMainWindow (size[0], size[1]);
    });

    auto steps = std::make_shared<std::vector<Step>>();
    auto shot = std::make_shared<int> (0);
    pushModuleSteps (host, ctx, *steps, layouts (host, size, false), { 0, 1, 2, 3 },
                     [&host, &ctx, shot] (const Layout& layout, int, const std::string& panel)
    {
        const auto ppm = ctx.tempDir() / ("panel-" + std::to_string ((*shot)++) + ".ppm");
        if (! ctx.expect (host.capturePanel (panel, ppm), "could not read the " + panel + " panel back in "
                                                              + layout.name))
            return;
        const auto image = readCapture (ppm);
        if (! ctx.expect (image.has_value(), "the " + panel + " capture in " + layout.name + " does not read"))
            return;
        const auto flat = pixels::largestUniformRect (image->rgb.data(), image->width, image->height);
        const double share = (double) flat.area() / ((double) image->width * (double) image->height);
        char text[160];
        std::snprintf (text, sizeof text, "%s in %s (%s, %d x %d): largest flat rectangle %d x %d at %d,%d, %.3f",
                       panel.c_str(), layout.name.c_str(), sizeText (host).c_str(), image->width, image->height,
                       flat.width, flat.height, flat.x, flat.y, share);
        ctx.note (text);
        ctx.expect (share <= kFlatCeiling, std::string ("the ") + panel + " panel is mostly empty in " + layout.name
                                               + ": " + text);
        std::error_code ignored;
        std::filesystem::remove (ppm, ignored);
    });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringPanelsFilled { Scenario {
    "gui.mastering_panels_filled", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringPanelsFilled (host, ctx); }
} };

const char* panelTag (int module)
{
    static constexpr const char* tags[] = { "mastering-eq", "mastering-comp", "mastering-limiter", "mastering-phase" };
    return tags[std::clamp (module, 0, 3)];
}

// A dropdown on the MASTERING page: one a module's panel holds (its list opens
// inside that panel), or one of the page's own pickers (its list is a menu window
// of its own and may lie over the panels).
struct Dropdown
{
    std::string name;
    // The panel that holds it, or empty for a page picker.
    std::string owner;
    std::string control;
    std::function<bool (GuiHost&)> openPage;
    std::function<int (GuiHost&, ScenarioContext&)> choice;
    int choices;
};

std::vector<Dropdown> dropdowns()
{
    return {
        { "the multiband PRESET picker", "mastering-comp", "comp_preset", {},
          [] (GuiHost& host, ScenarioContext&) { return host.masteringCompPreset(); }, 1 + 9 },
        { "the limiter Mode picker", "mastering-limiter", "limiter_mode", {},
          [] (GuiHost&, ScenarioContext& ctx) { return ctx.session().mastering().limiterMode.load(); }, 3 },
        { "the PHASE display picker", "mastering-phase", "phase_display", {},
          [] (GuiHost& host, ScenarioContext&)
          {
              return host.masteringControl ("mastering-phase", "phase_display:0") ? 0
                   : host.masteringControl ("mastering-phase", "phase_display:1") ? 1 : -1;
          }, 2 },
        { "the loudness Target picker", "", "", [] (GuiHost& host) { return host.clickMasteringTarget(); },
          [] (GuiHost&, ScenarioContext& ctx) { return ctx.session().mastering().targetPresetIndex.load(); }, 4 },
        { "the compact module picker", "", "", [] (GuiHost& host) { return host.clickMasteringModulePicker(); },
          [] (GuiHost& host, ScenarioContext&) { return host.masteringModuleIndex(); }, 4 },
    };
}

bool intersects (const std::vector<int>& a, const std::vector<int>& b)
{
    return a.size() >= 4 && b.size() >= 4 && a[0] < b[0] + b[2] && b[0] < a[0] + a[2]
        && a[1] < b[1] + b[3] && b[1] < a[1] + a[3];
}

std::vector<std::string> shownPanels (GuiHost& host)
{
    std::vector<std::string> shown;
    for (int m = 0; m < 4; ++m)
        if (host.panelFrames (panelTag (m))) shown.push_back (panelTag (m));
    return shown;
}

struct DropdownRun
{
    std::vector<std::string> shown;
    int before = -1;
    int wanted = -1;
};

// Whether every module shown before a page list opened draws dimmed under it.
bool modulesDimmed (GuiHost& host, const std::vector<std::string>& shown)
{
    for (const auto& panel : shown)
        if (host.panelCoverDim (panel) <= 0.0f) return false;
    return ! shown.empty();
}

// While the dropdown's list is open every module stays drawn. A page list is a menu
// window of its own, stacked over every module, which dims with the page under it;
// the display server says which window a press at the menu's centre reaches.
void expectModulesBesideList (GuiHost& host, ScenarioContext& ctx, const Dropdown& dropdown,
                              const std::vector<std::string>& shown, const std::string& where)
{
    const bool page = dropdown.owner.empty();
    const auto list = page ? host.modalLayout() : std::vector<int> {};
    for (const auto& panel : shown)
    {
        ctx.expect (host.panelFrames (panel).has_value(),
                    panel + " was hidden while " + dropdown.name + " was open in " + where);
        if (! page) continue;
        ctx.expect (host.panelCoverDim (panel) > 0.0f, panel + " did not dim under " + dropdown.name + " in " + where);
        if (intersects (list, host.masteringPanelArea (panel)))
            ctx.note (dropdown.name + " in " + where + " lies over " + panel);
    }
    if (page)
    {
        const int topmost = host.panelTopmostAtCentre ("context-menu");
        ctx.expect (topmost == 1 || topmost == -2, "the open list is buried: " + dropdown.name + " in " + where
                                                       + " is not the topmost window at its centre ("
                                                       + std::to_string (topmost) + ")");
    }
}

// Opens the dropdown as the pointer does, checks the page while its list is open,
// picks the next entry from the keyboard and checks the page once it has closed.
void pushDropdownSteps (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const Dropdown& dropdown,
                        const std::string& where, std::shared_ptr<int> shot)
{
    auto run = std::make_shared<DropdownRun>();
    const bool page = dropdown.owner.empty();
    const auto open = [&host, dropdown, page, run]
    {
        return page ? host.contextMenuNative() && modulesDimmed (host, run->shown)
                    : host.masteringPanelCapturesKeyboard (dropdown.owner);
    };
    steps.push_back ({ 100, [&host, &ctx, dropdown, run, where, page]
    {
        run->shown = shownPanels (host);
        run->before = dropdown.choice (host, ctx);
        run->wanted = run->before < dropdown.choices - 1 ? run->before + 1 : run->before - 1;
        if (page)
            ctx.expect (dropdown.openPage (host), dropdown.name + " is not on screen in " + where);
        else
            ctx.expect (host.masteringPanelPointer (dropdown.owner, dropdown.control, 0.5f, true),
                        dropdown.name + " is not on screen in " + where);
    }, [&host] { return host.masteringPanelsOpen() > 0; }, "no mastering panel is up in " + where });
    if (! page)
        steps.push_back ({ 60, [&host, &ctx, dropdown, where]
        {
            if (! host.masteringControl (dropdown.owner, dropdown.control))
                ctx.expect (false, dropdown.owner + " went off the screen when " + dropdown.name + " was pressed in "
                                       + where);
            else
                ctx.expect (host.masteringPanelPointer (dropdown.owner, dropdown.control, 0.5f, false),
                            dropdown.name + " lost the pointer in " + where);
        } });
    // A panel the page hides goes down on the next tick, so the check waits a
    // few of them once the list is up.
    steps.push_back ({ 300, [&host, &ctx, dropdown, run, where, page, shot]
    {
        expectModulesBesideList (host, ctx, dropdown, run->shown, where);
        if (! page && panelReadable (host))
        {
            const auto ppm = ctx.tempDir() / ("dropdown-" + std::to_string ((*shot)++) + ".ppm");
            if (ctx.expect (host.capturePanel (dropdown.owner, ppm), dropdown.owner + " could not be read back with "
                                                                     + dropdown.name + " open in " + where))
            {
                const auto image = readCapture (ppm);
                if (ctx.expect (image.has_value(), "the " + dropdown.owner + " capture does not read"))
                {
                    const double share = pixels::largestUniformShare (image->rgb.data(), image->width, image->height);
                    char text[160];
                    std::snprintf (text, sizeof text, "%s with %s open in %s: largest flat share %.3f",
                                   dropdown.owner.c_str(), dropdown.name.c_str(), where.c_str(), share);
                    ctx.note (text);
                    ctx.expect (share <= kFlatCeiling, std::string ("the panel holding the open list is mostly empty: ")
                                                           + text);
                }
                std::error_code ignored;
                std::filesystem::remove (ppm, ignored);
            }
        }
        // A panel's own list is picked with the pointer; the page's menus from the
        // keyboard below, one key a step, as a key's release reaches the menu a frame
        // after its press.
        if (! page)
            ctx.expect (host.masteringPanelPointer (dropdown.owner, "list:" + std::to_string (run->wanted), 0.5f, true),
                        dropdown.name + " shows no entry " + std::to_string (run->wanted) + " in " + where);
    }, open, dropdown.name + " did not open its list" + std::string (page ? " over dimmed modules" : "") + " in "
                 + where });
    if (page)
    {
        // Down from no highlight reaches the first entry.
        for (int i = 0; i < dropdown.choices; ++i)
            steps.push_back ({ 100, [&host, &ctx, dropdown, run, i, where]
            {
                if (i <= run->wanted)
                    ctx.expect (host.contextMenuKey ("cursor down"), dropdown.name + " took no Down in " + where);
            } });
        steps.push_back ({ 100, [&host, &ctx, dropdown, where]
        { ctx.expect (host.contextMenuKey ("return"), dropdown.name + " took no Return in " + where); } });
    }
    else
        steps.push_back ({ 60, [&host, &ctx, dropdown, run, where]
        {
            ctx.expect (host.masteringPanelPointer (dropdown.owner, "list:" + std::to_string (run->wanted), 0.5f, false),
                        dropdown.name + " lost entry " + std::to_string (run->wanted) + " in " + where);
        } });
    steps.push_back ({ 300, [&host, &ctx, dropdown, run, where]
    {
        ctx.expect (dropdown.choice (host, ctx) == run->wanted,
                    dropdown.name + " in " + where + " shows choice " + std::to_string (dropdown.choice (host, ctx))
                        + ", not the " + std::to_string (run->wanted) + " picked");
    }, [&host, &ctx, dropdown, run, open, page]
    {
        if (open() || (page && ! host.modalStackEmpty()) || dropdown.choice (host, ctx) != run->wanted) return false;
        const auto now = shownPanels (host);
        for (const auto& panel : now)
            if (host.panelCoverDim (panel) > 0.0f) return false;
        if (dropdown.name == "the compact module picker")
            return now == std::vector<std::string> { panelTag (run->wanted) };
        return ! now.empty() && now == run->shown;
    }, dropdown.name + " did not close with every panel drawn again, undimmed, in " + where });
}

// A page picker opened, then pressed again where the first press was: the press
// lands on the dimmed page, which only closes the menu, so the choice holds.
void pushSecondPressSteps (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const Dropdown& dropdown,
                           const std::string& where)
{
    auto run = std::make_shared<DropdownRun>();
    steps.push_back ({ 100, [&host, &ctx, dropdown, run, where]
    {
        run->shown = shownPanels (host);
        run->before = dropdown.choice (host, ctx);
        ctx.expect (dropdown.openPage (host), dropdown.name + " is not on screen in " + where);
    }, [&host] { return host.modalStackEmpty() && host.masteringPanelsOpen() > 0; },
       "the mastering panels did not settle before " + dropdown.name + " opened in " + where });
    steps.push_back ({ 300, [&host, &ctx, dropdown, run, where]
    {
        expectModulesBesideList (host, ctx, dropdown, run->shown, where);
        ctx.expect (dropdown.openPage (host), dropdown.name + " could not be pressed again in " + where);
    }, [&host, run] { return host.contextMenuNative() && modulesDimmed (host, run->shown); },
       dropdown.name + " did not open its list over dimmed modules in " + where });
    steps.push_back ({ 300, [&host, &ctx, dropdown, run, where]
    {
        ctx.expect (dropdown.choice (host, ctx) == run->before,
                    dropdown.name + " pressed again in " + where + " changed choice " + std::to_string (run->before)
                        + " to " + std::to_string (dropdown.choice (host, ctx)));
    }, [&host, run]
    {
        if (! host.modalStackEmpty() || shownPanels (host) != run->shown) return false;
        for (const auto& panel : run->shown)
            if (host.panelCoverDim (panel) > 0.0f) return false;
        return true;
    }, dropdown.name + " pressed again did not close with every panel drawn again, undimmed, in " + where });
}

// Every dropdown on the MASTERING page, opened through the pointer: while its list
// is up every module stays drawn, the one that holds a panel's list full, and a page
// list's menu is the topmost window at its centre with the modules dimmed under it.
// Once an entry is picked it has taken and every panel is drawn again, undimmed. The
// loudness Target menu, opened with each of its choices showing, and the compact
// picker's, pressed again where they were opened, close and keep their choice. In a
// 1424 x 1120 window, in the narrowest window that shows the modules side by side,
// and in the smallest window, where one module shows at a time, with the multiband,
// the limiter and Phase each picked. A window widened under the compact picker's
// menu reopens the other modules under it. Panels are read back only where the
// display server allows it.
std::optional<ScenarioResult> runMasteringDropdownsKeepModules (GuiHost& host, ScenarioContext& ctx)
{
    if (auto skip = requireMasteringPanels (host, ctx)) return skip;
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size and its limits are unavailable");
    auto& mastering = ctx.session().mastering();
    for (std::size_t i = 0; i < kCompParamCount; ++i)
        ctx.keep (mastering.comp.atom ((CompParamId) i));
    ctx.keep (mastering.limiterMode);
    ctx.keep (mastering.targetPresetIndex);
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Mastering);
    if (host.masteringPanelsOpen() < 0) return ScenarioResult::skip ("this build has no native mastering panels");
    const int picked = host.masteringModuleIndex();
    const int target = mastering.targetPresetIndex.load();
    const int preset = host.masteringCompPreset();
    ctx.cleanup ([&host, size, picked, target, preset]
    {
        drainModals (host);
        host.restoreMasteringCompPreset (preset);
        host.restoreMasteringTarget (target);
        host.restoreMasteringModule (picked);
        host.resizeMainWindow (size[0], size[1]);
    });

    const auto all = dropdowns();
    auto shot = std::make_shared<int> (0);
    auto steps = std::make_shared<std::vector<Step>>();
    // Side by side every module's panel is up before the dropdowns record which
    // are shown; compact, the picked one.
    const auto settle = [&host, &ctx, steps] (int width, int height, int module, const std::string& where,
                                              bool sideBySide)
    {
        steps->push_back ({ 0, [&host, &ctx, width, height, module, where]
        {
            ctx.expect (host.resizeMainWindow (width, height), "could not size the window for " + where);
            host.restoreMasteringModule (module);
        } });
        steps->push_back ({ 500, [] {}, [&host, module, sideBySide]
        {
            if (! host.modalStackEmpty()) return false;
            if (! sideBySide) return host.panelFrames (panelTag (module)).value_or (0) > 1;
            const auto shown = shownPanels (host);
            if ((int) shown.size() != host.masteringPanelsExpected()) return false;
            for (const auto& panel : shown)
                if (host.panelFrames (panel).value_or (0) <= 1) return false;
            return true;
        }, "the mastering panels did not settle in " + where });
    };

    const auto pressTwice = [&host, &ctx, steps, all] (int choice, const std::string& where)
    {
        steps->push_back ({ 0, [&host, choice] { host.restoreMasteringTarget (choice); } });
        steps->push_back ({ 0, [] {}, [&ctx, choice]
        { return ctx.session().mastering().targetPresetIndex.load() == choice; },
           "the loudness Target did not take choice " + std::to_string (choice) });
        pushSecondPressSteps (host, ctx, *steps, all[3], where);
    };

    const std::string wide = "a 1424 x 1120 window";
    settle (1424, 1120, 1, wide, true);
    for (int d = 0; d < 4; ++d)
        pushDropdownSteps (host, ctx, *steps, all[(std::size_t) d], wide, shot);
    for (int choice = 0; choice < all[3].choices; ++choice)
        pressTwice (choice, wide);
    const int narrowest = host.masteringSideBySideWidth();
    if (narrowest > 0)
    {
        const std::string where = "the narrowest side-by-side window";
        settle (narrowest, std::max (size[3], 900), 1, where, true);
        for (int d = 0; d < 4; ++d)
            pushDropdownSteps (host, ctx, *steps, all[(std::size_t) d], where, shot);
    }
    for (const int module : { 1, 2, 3 })
    {
        const std::string where = "the smallest window with " + std::string (panelTag (module)) + " picked";
        settle (size[2], size[3], module, where, false);
        pushDropdownSteps (host, ctx, *steps, all[(std::size_t) module - 1], where, shot);
        if (module == 1)
        {
            pushDropdownSteps (host, ctx, *steps, all[3], where, shot);
            for (int choice = 0; choice < all[3].choices; ++choice)
                pressTwice (choice, where);
        }
        settle (size[2], size[3], module, where, false);
        pushDropdownSteps (host, ctx, *steps, all[4], where, shot);
        settle (size[2], size[3], module, where, false);
        pushSecondPressSteps (host, ctx, *steps, all[4], where);
    }

    // The modules the wide window reopens open under the menu, never over it.
    auto widened = std::make_shared<DropdownRun>();
    settle (size[2], size[3], 1, "the smallest window before widening", false);
    steps->push_back ({ 100, [&host, &ctx, widened]
    {
        widened->shown = shownPanels (host);
        ctx.expect (host.clickMasteringModulePicker(), "the compact module picker is not on screen");
    } });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.resizeMainWindow (1424, 1120), "could not widen the window under the menu"); },
       [&host, widened] { return host.contextMenuNative() && modulesDimmed (host, widened->shown); },
       "the compact module picker's menu did not open over its dimmed module" });
    steps->push_back ({ 300, [&host, &ctx, all]
    {
        expectModulesBesideList (host, ctx, all[4], shownPanels (host), "a window widened under the menu");
        ctx.expect (host.contextMenuKey ("escape"), "the menu took no Escape after the widening");
    }, [&host]
    {
        const auto shown = shownPanels (host);
        if ((int) shown.size() != host.masteringPanelsExpected() || ! host.contextMenuNative()) return false;
        for (const auto& panel : shown)
            if (host.panelFrames (panel).value_or (0) <= 1) return false;
        return modulesDimmed (host, shown);
    }, "widening under the menu did not reopen every module, dimmed, with the menu still up" });
    steps->push_back ({ 300, [] {}, [&host] { return host.modalStackEmpty(); },
                       "Escape did not close the menu after the widening" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringDropdownsKeepModules { Scenario {
    "gui.mastering_dropdowns_keep_modules", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 180000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringDropdownsKeepModules (host, ctx); }
} };

// A list left open in a module's panel closes when the user turns to the rest of the
// page, with a press the panel never hears of, or one in another module's panel, and
// the keys go back to the shell: Down and Return pick nothing, and Space plays the
// mix. The panel's child losing the keyboard alone leaves the list open, as an X11
// window manager takes it on a press inside the child. For the multiband presets,
// the limiter's mode and the Phase display, in a 1424 x 1120 window. The loudness
// Target's list there, and the compact picker's in the smallest window, close on a
// press in the EQ panel, and Down and Return after it pick nothing.
std::optional<ScenarioResult> runMasteringListsCloseOutside (GuiHost& host, ScenarioContext& ctx)
{
    if (auto skip = requireMasteringPanels (host, ctx)) return skip;
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size and its limits are unavailable");
    auto& mastering = ctx.session().mastering();
    auto& player = ctx.engine().getMasteringPlayer();
    for (std::size_t i = 0; i < kCompParamCount; ++i)
        ctx.keep (mastering.comp.atom ((CompParamId) i));
    ctx.keep (mastering.limiterMode);
    ctx.keep (mastering.targetPresetIndex);
    ctx.keep (mastering.eqBandGainDb[2]);
    keepStage (host, ctx);
    const auto originalFile = player.getLoadedFile();
    const auto originalSource = mastering.sourceFile;
    const auto originalPosition = player.getPlayhead();
    ctx.cleanup ([&host, &player, &mastering, originalFile, originalSource, originalPosition, size]
    {
        player.stop();
        drainModals (host);
        player.loadFile (originalFile);
        player.setPlayhead (originalPosition);
        mastering.sourceFile = originalSource;
        host.refreshMasteringSource();
        host.resizeMainWindow (size[0], size[1]);
    });
    if (! host.resizeMainWindow (1424, 1120)) return ScenarioResult::fail ("could not size the window");
    host.switchToStage (GuiHost::Stage::Mastering);
    if (host.masteringPanelsOpen() < 0) return ScenarioResult::skip ("this build has no native mastering panels");
    const auto mix = ctx.tempDir() / "mix.wav";
    if (! writeRampFixture (mix, 48000.0, 480000)) return ScenarioResult::fail ("could not write the mix");
    if (! host.loadMasteringFile (mix)) return ScenarioResult::fail ("could not load the mix");

    const auto all = dropdowns();
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 300, [] {}, [&host]
    { return host.masteringPanelsOpen() == host.masteringPanelsExpected(); }, "the mastering panels never opened" });
    // A press on an EQ dial that does not move changes nothing there.
    static constexpr const char* kOtherPanel = "mastering-eq";
    static constexpr const char* kOtherControl = "eq_band_2_gain_db";
    enum class Away { waveform, focus, otherPanel };
    for (std::size_t d = 0; d < 3; ++d)
        for (const auto away : { Away::waveform, Away::focus, Away::otherPanel })
        {
            const auto& dropdown = all[d];
            const std::string how = away == Away::focus ? "its panel lost the keyboard focus and the waveform was pressed"
                                  : away == Away::waveform ? "the waveform was pressed"
                                                           : "the EQ panel was pressed";
            auto before = std::make_shared<int> (-1);
            steps->push_back ({ 100, [&host, &ctx, dropdown, before]
            {
                *before = dropdown.choice (host, ctx);
                ctx.expect (host.masteringPanelPointer (dropdown.owner, dropdown.control, 0.5f, true),
                            dropdown.name + " is not on screen");
            }, [&host, &player, dropdown]
            {
                return ! player.isPlaying() && host.modalStackEmpty()
                    && host.masteringControl (dropdown.owner, dropdown.control).has_value();
            }, "the mix did not stop, or " + dropdown.name + " never came on screen" });
            steps->push_back ({ 60, [&host, &ctx, dropdown]
            {
                ctx.expect (host.masteringPanelPointer (dropdown.owner, dropdown.control, 0.5f, false),
                            dropdown.name + " lost the pointer");
            } });
            steps->push_back ({ 100, [&host, &ctx, away, dropdown, how]
            {
                const bool done = away == Away::focus      ? host.panelInput (dropdown.owner, "focus-out")
                                : away == Away::waveform   ? host.clickMasteringWaveform (0.5f)
                                                           : host.masteringPanelPointer (kOtherPanel, kOtherControl, 0.5f, true);
                ctx.expect (done, "could not act as when " + how);
            }, [&host, dropdown]
            {
                return host.masteringPanelCapturesKeyboard (dropdown.owner)
                    && host.masteringControl (dropdown.owner, "list:0").has_value();
            }, dropdown.name + " did not open its list" });
            if (away == Away::otherPanel)
                steps->push_back ({ 60, [&host, &ctx]
                {
                    ctx.expect (host.masteringPanelPointer (kOtherPanel, kOtherControl, 0.5f, false),
                                "the EQ panel lost its dial");
                } });
            if (away == Away::focus)
                steps->push_back ({ 300, [&host, &ctx, dropdown]
                {
                    ctx.expect (host.masteringPanelCapturesKeyboard (dropdown.owner)
                                    && host.masteringControl (dropdown.owner, "list:0").has_value(),
                                dropdown.name + " closed when only its panel's child lost the keyboard");
                    ctx.expect (host.clickMasteringWaveform (0.5f), "the waveform could not be pressed");
                } });
            // The shell has nothing on Down or Return, so neither reports being taken.
            steps->push_back ({ 100, [&host]
            {
                host.pressPeerKey ("cursor down", 0);
                host.pressPeerKey ("return", '\r');
            }, [&host, dropdown]
            {
                return ! host.masteringPanelCapturesKeyboard (dropdown.owner)
                    && ! host.masteringControl (dropdown.owner, "list:0").has_value();
            }, dropdown.name + " stayed open, holding the keyboard, after " + how });
            steps->push_back ({ 300, [&host, &ctx, dropdown, before, how]
            {
                ctx.expect (dropdown.choice (host, ctx) == *before,
                            "Down and Return after " + how + " moved " + dropdown.name + " from "
                                + std::to_string (*before) + " to " + std::to_string (dropdown.choice (host, ctx)));
                ctx.expect (host.pressPeerKey ("spacebar", ' '), "the window took no Space after " + how);
            } });
            steps->push_back ({ 0, [&player] { player.stop(); }, [&player] { return player.isPlaying(); },
                               "Space did not play the mix after " + dropdown.name + " closed when " + how });
        }
    // The page's own lists, which a press in a panel's child reaches only through
    // the panel.
    const int target = mastering.targetPresetIndex.load();
    const int picked = host.masteringModuleIndex();
    ctx.cleanup ([&host, target, picked]
    {
        drainModals (host);
        host.restoreMasteringTarget (target);
        host.restoreMasteringModule (picked);
    });
    for (std::size_t d = 3; d < all.size(); ++d)
    {
        const auto& dropdown = all[d];
        std::function<bool()> ready = [&host] { return host.modalStackEmpty(); };
        if (d == 4)
        {
            steps->push_back ({ 0, [&host, &ctx, size]
            {
                ctx.expect (host.resizeMainWindow (size[2], size[3]), "could not size the smallest window");
                host.restoreMasteringModule (0);
            } });
            ready = [&host]
            {
                return host.modalStackEmpty() && host.masteringModulePickerShown()
                    && host.panelFrames (kOtherPanel).value_or (0) > 1;
            };
        }
        auto before = std::make_shared<int> (-1);
        steps->push_back ({ 100, [&host, &ctx, dropdown, before]
        {
            *before = dropdown.choice (host, ctx);
            ctx.expect (dropdown.openPage (host), dropdown.name + " is not on screen");
        }, ready, "the page was not ready for " + dropdown.name });
        steps->push_back ({ 100, [&host, &ctx, dropdown]
        {
            ctx.expect (host.masteringPanelPointer (kOtherPanel, kOtherControl, 0.5f, true),
                        "the EQ dial was not on screen beside " + dropdown.name + "'s list");
        }, [&host]
        {
            return host.contextMenuNative() && ! host.contextMenuItems().empty() && host.panelCoverDim (kOtherPanel) > 0.0f
                && (host.modalHasKeyboardFocus() || host.panelHasKeyboard ("context-menu"));
        }, dropdown.name + " did not open its list" });
        steps->push_back ({ 60, [&host, &ctx]
        { ctx.expect (host.masteringPanelPointer (kOtherPanel, kOtherControl, 0.5f, false), "the EQ panel lost its dial"); } });
        steps->push_back ({ 100, [&host]
        {
            host.pressPeerKey ("cursor down", 0);
            host.pressPeerKey ("return", '\r');
        } });
        steps->push_back ({ 300, [&host, &ctx, dropdown, before]
        {
            ctx.expect (dropdown.choice (host, ctx) == *before,
                        "Down and Return after a press in the EQ panel moved " + dropdown.name + " from "
                            + std::to_string (*before) + " to " + std::to_string (dropdown.choice (host, ctx)));
        }, [&host] { return host.modalStackEmpty(); }, dropdown.name + " stayed open after a press in the EQ panel" });
    }
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringListsCloseOutside { Scenario {
    "gui.mastering_lists_close_outside", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringListsCloseOutside (host, ctx); }
} };

// Where a control of a mastering panel lies in the main window; empty while the
// panel does not draw it whole.
std::vector<int> panelPoint (GuiHost& host, const std::string& panel, const std::string& control)
{
    const auto area = host.masteringPanelArea (panel);
    const auto at = host.masteringControl (panel, control);
    if (area.size() < 4 || ! at) return {};
    return { area[0] + (int) std::lround ((*at)[0]), area[1] + (int) std::lround ((*at)[1]) };
}

int phaseDisplay (GuiHost& host)
{
    return host.masteringControl ("mastering-phase", "phase_display:0") ? 0
         : host.masteringControl ("mastering-phase", "phase_display:1") ? 1 : -1;
}

bool inside (const std::vector<int>& point, const std::vector<int>& area)
{
    return point.size() >= 2 && area.size() >= 4 && point[0] >= area[0] && point[0] < area[0] + area[2]
        && point[1] >= area[1] && point[1] < area[1] + area[3];
}

// The shown module whose panel lies under this point of the window, or empty.
std::string moduleUnder (GuiHost& host, const std::vector<int>& point)
{
    for (int m = 0; m < 4; ++m)
        if (host.panelFrames (panelTag (m)) && inside (point, host.masteringPanelArea (panelTag (m))))
            return panelTag (m);
    return {};
}

// Every list on the MASTERING page, opened and picked from with the window system's
// own pointer, which reaches a native panel the way the user's does rather than
// straight into its widget: the multiband presets, the limiter's Mode and the Phase
// display in their panels, the loudness Target menu and the Export master menu, and
// under X11 the compact module picker's menu, which a pick reaches where it lies over
// a module. Each pick takes, and Space after one plays the mix. A list in a panel
// closes, picking nothing, at a press on the page or on another panel, and, under X11,
// when another window takes the keyboard. The Target menu closes, and stays closed, at
// a press on its picker, and closes at a press on a dimmed panel, picking nothing there
// or in it. Under X11 a window widened under the compact picker's menu reopens the
// other modules under it, and a pick at a spot over one of them still reaches the menu.
// Runs only with a driver sending the clicks, which DUSKSTUDIO_REAL_INPUT_DRIVER names:
// "x11" or "wayland".
std::optional<ScenarioResult> runMasteringRealListPicks (GuiHost& host, ScenarioContext& ctx)
{
    const char* driver = std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER");
    if (driver == nullptr) return ScenarioResult::skip ("requires a driver sending real pointer input");
    const bool x11 = std::string (driver) == "x11";
    if (auto skip = requireMasteringPanels (host, ctx)) return skip;
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    auto& mastering = ctx.session().mastering();
    auto& player = ctx.engine().getMasteringPlayer();
    for (std::size_t i = 0; i < kCompParamCount; ++i)
        ctx.keep (mastering.comp.atom ((CompParamId) i));
    ctx.keep (mastering.limiterMode);
    ctx.keep (mastering.targetPresetIndex);
    ctx.keep (mastering.eqBandGainDb[2]);
    ctx.keep (mastering.eqEnabled);
    keepStage (host, ctx);
    const int module = host.masteringModuleIndex();
    const int preset = host.masteringCompPreset();
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");
    if (player.isLoaded()) return ScenarioResult::skip ("the fixture already has a mastering file");
    const auto mix = ctx.tempDir() / "mix.wav";
    if (! writeRampFixture (mix, 48000.0, 48000)) return ScenarioResult::fail ("could not write the mix");
    ctx.cleanup ([&host, &mastering, &player, module, preset, size, source = mastering.sourceFile]
    {
        drainModals (host);
        if (host.fullScreen()) host.pressKey ("F11");
        host.restoreMasteringModule (module);
        host.restoreMasteringCompPreset (preset);
        host.resizeMainWindow (size[0], size[1]);
        player.unloadFile();
        mastering.sourceFile = source;
        host.refreshMasteringSource();
    });
    host.switchToStage (GuiHost::Stage::Mastering);
    if (host.masteringPanelsOpen() < 0) return ScenarioResult::skip ("this build has no native mastering panels");
    if (! host.loadMasteringFile (mix)) return ScenarioResult::fail ("could not load the mix");
    goFullScreen (host);

    struct State
    {
        int before = -1, wanted = -1;
        bool eqEnabled = false;
    };
    auto state = std::make_shared<State>();
    auto steps = std::make_shared<std::vector<Step>>();
    static constexpr int kBoundMs = 30000;
    // The window's own pixels just above the page: the page and the panels are
    // windows of their own, and only a pointer over the window itself says where the
    // window saw it.
    const auto aim = [&host]
    {
        const auto page = host.masteringPanelArea ("mastering-page");
        return page.size() >= 4 && page[1] >= 4 ? std::vector<int> { page[0] + 40, page[1] - 4 } : std::vector<int> {};
    };
    // Clicks `control` of `panel` and waits until `done` holds.
    const auto clickPanel = [&host, &ctx, steps] (std::string panel, std::string control, std::string what,
                                                    std::function<bool()> done)
    {
        steps->push_back ({ 0, [] {}, [&host, panel, control] { return panelPoint (host, panel, control).size() >= 2; },
                            panel + " never drew " + control });
        pushRealInput (ctx, *steps, "click", [&host, panel, control] { return panelPoint (host, panel, control); },
                       what, std::move (done), kBoundMs);
    };
    const auto capturing = [&host] (const char* panel) { return host.masteringPanelCapturesKeyboard (panel); };
    // Opens a page menu with a real click at `control` and waits for it. Under X11 it
    // waits for the menu to hold the keyboard too: a menu gives up its window when the
    // keyboard leaves, which the window manager handing it back after the cover does.
    const auto openMenu = [&host, &ctx, steps, x11] (std::string control, std::string what)
    {
        steps->push_back ({ 300, [] {}, [&host, control] { return host.masteringPagePoint (control).size() >= 2; },
                            "the page does not show " + control + " to " + what, {}, kBoundMs });
        pushRealInput (ctx, *steps, "click", [&host, control] { return host.masteringPagePoint (control); }, what,
                       [&host, x11]
                       {
                           return host.contextMenuNative() && ! host.contextMenuItems().empty()
                               && (! x11 || host.modalHasKeyboardFocus());
                       }, kBoundMs);
    };

    steps->push_back ({ 0, [] {}, [&host]
    {
        return goFullScreen (host) && host.masteringPanelsOpen() == host.masteringPanelsExpected()
            && panelPoint (host, "mastering-comp", "comp_preset").size() >= 2
            && panelPoint (host, "mastering-phase", "phase_display").size() >= 2;
    }, "the window did not go full screen with every mastering panel up", {}, kBoundMs });
    pushRealPointerAlignment (host, ctx, *steps, aim, kBoundMs);

    // The multiband presets: Pop, which switches High-Mid off.
    clickPanel ("mastering-comp", "comp_preset", "open the multiband PRESET list",
                [&host] { return host.masteringPanelCapturesKeyboard ("mastering-comp")
                              && host.masteringControl ("mastering-comp", "list:2"); });
    clickPanel ("mastering-comp", "list:2", "pick Pop from the PRESET list",
                [&host, &mastering, capturing]
                {
                    return ! capturing ("mastering-comp") && host.masteringCompPreset() == 2
                        && mastering.comp.get (compBandParam (2, CompBandField::Enabled)) < 0.5f;
                });

    // The limiter's Mode.
    steps->push_back ({ 0, [&mastering, state]
    {
        state->before = mastering.limiterMode.load();
        state->wanted = (state->before + 1) % 3;
    } });
    clickPanel ("mastering-limiter", "limiter_mode", "open the limiter Mode list",
                [&host, state] { return host.masteringPanelCapturesKeyboard ("mastering-limiter")
                                     && host.masteringControl ("mastering-limiter", "list:" + std::to_string (state->wanted)); });
    pushRealInput (ctx, *steps, "click",
                   [&host, state] { return panelPoint (host, "mastering-limiter", "list:" + std::to_string (state->wanted)); },
                   "pick a limiter Mode",
                   [&mastering, state, capturing]
                   { return ! capturing ("mastering-limiter") && mastering.limiterMode.load() == state->wanted; },
                   kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "space", [&player] { return player.isPlaying(); }, kBoundMs);
    steps->push_back ({ 0, [&player] { player.stop(); } });

    // The Phase display.
    steps->push_back ({ 0, [&host, state]
    {
        state->before = phaseDisplay (host);
        state->wanted = 1 - std::max (0, state->before);
    } });
    clickPanel ("mastering-phase", "phase_display", "open the PHASE display list",
                [&host, state] { return host.masteringPanelCapturesKeyboard ("mastering-phase")
                                     && host.masteringControl ("mastering-phase", "list:" + std::to_string (state->wanted)); });
    pushRealInput (ctx, *steps, "click",
                   [&host, state] { return panelPoint (host, "mastering-phase", "list:" + std::to_string (state->wanted)); },
                   "pick a PHASE display",
                   [&host, state, capturing] { return ! capturing ("mastering-phase") && phaseDisplay (host) == state->wanted; },
                   kBoundMs);

    // A press on the page, between the waveform and the panels, closes an open list
    // and picks nothing.
    clickPanel ("mastering-comp", "comp_preset", "open the PRESET list again",
                [&host, capturing] { return capturing ("mastering-comp") && host.masteringControl ("mastering-comp", "list:0"); });
    pushRealInput (ctx, *steps, "click",
                   [&host]
                   {
                       const auto area = host.masteringPanelArea ("mastering-eq");
                       return area.size() >= 4 ? std::vector<int> { area[0] + 40, area[1] - 3 } : std::vector<int> {};
                   },
                   "press the page outside the panels",
                   [&host, capturing] { return ! capturing ("mastering-comp") && ! host.masteringControl ("mastering-comp", "list:0"); },
                   kBoundMs);
    steps->push_back ({ 0, [&host, &ctx, &mastering]
    {
        ctx.expect (host.masteringCompPreset() == 2 && mastering.comp.get (compBandParam (2, CompBandField::Enabled)) < 0.5f,
                    "the press on the page picked from the PRESET list");
    } });

    // A press on another panel does too.
    steps->push_back ({ 0, [&mastering, state] { state->before = mastering.limiterMode.load(); } });
    clickPanel ("mastering-limiter", "limiter_mode", "open the limiter Mode list again",
                [&host, capturing] { return capturing ("mastering-limiter") && host.masteringControl ("mastering-limiter", "list:0"); });
    clickPanel ("mastering-eq", "eq_band_2_gain_db", "press the EQ panel",
                [&host, capturing] { return ! capturing ("mastering-limiter") && ! host.masteringControl ("mastering-limiter", "list:0"); });
    steps->push_back ({ 0, [&ctx, &mastering, state]
    {
        ctx.expect (mastering.limiterMode.load() == state->before, "the press on the EQ panel picked a limiter Mode");
    } });

    // Another window taking the keyboard closes one too. The headless Mutter the
    // driver runs gives a window opened over a native Wayland client no keyboard,
    // even clicked, so this is driven under X11 only.
    if (x11)
    {
        clickPanel ("mastering-comp", "comp_preset", "open the PRESET list a third time",
                    [&host, capturing] { return capturing ("mastering-comp") && host.masteringControl ("mastering-comp", "list:0"); });
        steps->push_back ({ 300, [] { requestRealInput ("cover", {}, ""); } });
        steps->push_back ({ 0, [&host, &ctx, &mastering]
        {
            ctx.expect (host.masteringCompPreset() == 2 && mastering.comp.get (compBandParam (2, CompBandField::Enabled)) < 0.5f,
                        "another window taking the keyboard picked from the PRESET list");
            requestRealInput ("uncover", {}, "");
        }, [&host, capturing] { return ! capturing ("mastering-comp") && ! host.masteringControl ("mastering-comp", "list:0"); },
           "another window taking the keyboard left the PRESET list open", {}, kBoundMs });
        steps->push_back ({ 1000, [] {} });
    }

    // The loudness Target, a menu window of its own.
    steps->push_back ({ 0, [&mastering, state]
    {
        state->before = mastering.targetPresetIndex.load();
        state->wanted = (state->before + 1) % mastering::kNumTargets;
    } });
    openMenu ("target", "open the Target menu");
    pushRealInput (ctx, *steps, "click",
                   [&host, state] { return host.contextMenuItemPoint (mastering::targetLabel (state->wanted)); },
                   "pick a Target",
                   [&host, &mastering, state]
                   { return host.modalStackEmpty() && mastering.targetPresetIndex.load() == state->wanted; },
                   kBoundMs);

    // The picker pressed again closes its menu and leaves it closed.
    openMenu ("target", "open the Target menu again");
    pushRealInput (ctx, *steps, "click", [&host] { return host.masteringPagePoint ("target"); },
                   "press the Target picker again", [&host] { return host.modalStackEmpty(); }, kBoundMs);
    steps->push_back ({ 500, [&host, &ctx, &mastering, state]
    {
        ctx.expect (host.modalStackEmpty() && ! host.contextMenuNative(),
                    "the press that closed the Target menu opened it again");
        ctx.expect (mastering.targetPresetIndex.load() == state->wanted, "pressing the Target picker again picked a Target");
    } });

    // A press on a panel dimmed under it closes it, picking nothing there or in it:
    // on the EQ panel's switch, which a click that got through would flip.
    openMenu ("target", "open the Target menu a third time");
    steps->push_back ({ 0, [&mastering, state] { state->eqEnabled = mastering.eqEnabled.load(); },
                        [&host] { return host.panelCoverDim ("mastering-eq") > 0.0f; },
                        "the EQ panel did not dim under the Target menu", {}, kBoundMs });
    pushRealInput (ctx, *steps, "click", [&host] { return panelPoint (host, "mastering-eq", "eq_enabled"); },
                   "press the EQ panel's switch dimmed under the Target menu",
                   [&host, &mastering, state]
                   { return host.modalStackEmpty() && mastering.targetPresetIndex.load() == state->wanted; },
                   kBoundMs);
    steps->push_back ({ 300, [&ctx, &mastering, state]
    {
        ctx.expect (mastering.eqEnabled.load() == state->eqEnabled,
                    "the press that closed the Target menu switched the EQ panel under it");
    } });

    // The Export master menu: its first preset opens the file browser. The modules that
    // closed for the browser open again under the export's progress, which takes the press.
    openMenu ("export", "open the Export master menu");
    pushRealInput (ctx, *steps, "click",
                   [&host] { return host.contextMenuItemPoint ("WAV 24-bit \xe2\x80\x94 session rate"); },
                   "pick the archive WAV from the Export master menu",
                   [&host] { return ! host.contextMenuNative() && ! host.modalStackEmpty(); }, kBoundMs);
    const auto master = ctx.tempDir() / "master.wav";
    steps->push_back ({ 300, [&host, &ctx, master]
    {
        ctx.expect (host.focusFileName(), "the export file browser has no name field");
        typeReplacing (host, master.string());
    } });
    steps->push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Save"); },
                        "the export file browser did not take the name", {}, kBoundMs });
    steps->push_back ({ 0, [] {}, [&host]
    {
        return host.masteringPanelsOpen() == host.masteringPanelsExpected() && host.modalButtonPoint ("Close").size() >= 2;
    }, "the export did not finish with every module open again", {}, kBoundMs });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (topmostOrUnknown (host, "render"), "a module covers the export's progress"); } });
    pushRealInput (ctx, *steps, "click", [&host] { return host.modalButtonPoint ("Close"); },
                   "press Close in the export's progress", [&host] { return host.hostedRenderCount() == 0; }, kBoundMs);
    steps->push_back ({ 0, [&ctx, master] { ctx.expect (std::filesystem::exists (master), "the export wrote no master"); } });

    // The compact module picker, under X11 only: out of full screen a native
    // Wayland window does not say where it is, so the driver cannot aim into it.
    if (x11)
    {
        steps->push_back ({ 0, [&host] { host.pressKey ("F11"); } });
        steps->push_back ({ 0, [&host] { host.resizeMainWindow (1162, 750); }, [&host] { return ! host.fullScreen(); },
                            "the window did not leave full screen", {}, kBoundMs });
        // A compositor can put back the size from before full screen after the window
        // has left it, so the resize is asked for again until the page is compact.
        steps->push_back ({ 300, [&host] { host.resizeMainWindow (1162, 750); },
                            [&host] { return host.masteringModulePickerShown() && host.masteringPanelsOpen() == 1; },
                            "the page did not go compact", [&host] { host.resizeMainWindow (1162, 750); }, kBoundMs });
        const auto wantedModule = [&host, state]
        {
            return host.contextMenuItemPoint (mastering::kModuleNames[static_cast<std::size_t> (state->wanted)]);
        };
        pushRealPointerAlignment (host, ctx, *steps, aim, kBoundMs);
        steps->push_back ({ 0, [&host, state]
        {
            state->before = host.masteringModuleIndex();
            state->wanted = (state->before + 1) % 4;
        } });
        openMenu ("compact-picker", "open the compact module menu");
        steps->push_back ({ 0, [&host, &ctx, wantedModule]
        {
            const auto at = wantedModule();
            ctx.expect (! moduleUnder (host, at).empty(), "the compact module menu's entry lies over no module");
        } });
        pushRealInput (ctx, *steps, "click", wantedModule, "pick a module where its menu lies over the module shown",
                       [&host, state] { return host.modalStackEmpty() && host.masteringModuleIndex() == state->wanted; },
                       kBoundMs);

        // Widened under the menu, the modules that come back open under it.
        steps->push_back ({ 0, [&host, state]
        {
            state->before = host.masteringModuleIndex();
            state->wanted = (state->before + 1) % 4;
        } });
        openMenu ("compact-picker", "open the compact module menu again");
        steps->push_back ({ 0, [&host, &ctx]
        {
            ctx.expect (host.resizeMainWindow (std::max (1162, host.masteringSideBySideWidth() + 40), 750),
                        "could not widen the window under the menu");
        } });
        steps->push_back ({ 0, [] {}, [&host]
        {
            return host.contextMenuNative() && host.masteringPanelsOpen() == host.masteringPanelsExpected()
                && ! host.masteringModulePickerShown();
        }, "widening under the menu did not bring every module back with the menu still up", {}, kBoundMs });
        pushRealPointerAlignment (host, ctx, *steps, aim, kBoundMs);
        steps->push_back ({ 0, [&host, &ctx, wantedModule]
        {
            const auto at = wantedModule();
            const auto under = moduleUnder (host, at);
            ctx.note ("the widened window's menu entry lies over " + (under.empty() ? std::string ("no module") : under));
            ctx.expect (! under.empty(), "the menu entry picked after the widening lies over no module");
        } });
        pushRealInput (ctx, *steps, "click", wantedModule,
                       "pick a module from the menu over a module the widening reopened",
                       [&host, state] { return host.modalStackEmpty() && host.masteringModuleIndex() == state->wanted; },
                       kBoundMs);
    }
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringRealListPicks { Scenario {
    "gui.mastering_real_list_picks", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 240000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringRealListPicks (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
