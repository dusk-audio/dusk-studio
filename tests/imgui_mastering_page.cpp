#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/audiofile/FileWriter.h"
#include "engine/audiofile/WaveformPeaks.h"
#include "ui/imgui/DuskTheme.h"
#include "ui/imgui/MasteringPageView.h"
#include "ui/mastering/MasteringPageModel.h"
#include "TestTempDirectory.h"

#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The MASTERING page's native view with no window and no GL: frames are submitted at
// a given size, pointer events go through Dear ImGui's own input queue, and what is
// asserted is what the view asks of the page.

namespace dw = DuskWidgets;
namespace ms = duskstudio::mastering;
using Catch::Matchers::WithinAbs;
using duskstudio::imgui::MasteringPageServices;
using duskstudio::imgui::MasteringPageState;
using duskstudio::imgui::MasteringPageView;

namespace
{
struct Menu
{
    dusk::MenuModel model;
    float x = 0.0f, y = 0.0f;
};

class HeadlessPage
{
public:
    explicit HeadlessPage (ImVec2 pageSize, float pageScale = 1.0f) : size (pageSize), scale (pageScale)
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.DisplaySize = size;
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        ImFont* const font = io.Fonts->Fonts.front();
        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;

        MasteringPageServices services;
        services.state = [this] { return state; };
        services.load = [this] { calls.push_back ("load"); };
        services.loadLatest = [this] { calls.push_back ("load-latest"); };
        services.exportMaster = [this] (float x, float y)
        {
            calls.push_back ("export");
            exportAt = { x, y };
        };
        services.rewind = [this] { calls.push_back ("rewind"); };
        services.play = [this] { calls.push_back ("play"); };
        services.stop = [this] { calls.push_back ("stop"); };
        services.resetLoudness = [this] { calls.push_back ("reset-loudness"); };
        services.seek = [this] (std::int64_t frame) { seeks.push_back (frame); };
        services.setTarget = [this] (int target) { state.target = target; };
        services.setCompactModule = [this] (int module) { state.compactModule = module; };
        services.showMenu = [this] (dusk::MenuModel model, float x, float y) { menus.push_back ({ std::move (model), x, y }); };
        services.passKeysOn = [this] { ++keyPasses; };
        services.coverDim = [this] { return dim; };
        view = std::make_unique<MasteringPageView> (std::move (services));
        frame();
    }

    ~HeadlessPage()
    {
        view.reset();
        ImGui::DestroyContext (context);
    }

    void frame()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos (ImVec2 (0.0f, 0.0f));
        ImGui::SetNextWindowSize (ImGui::GetIO().DisplaySize);
        ImGui::Begin ("##page", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                                             | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = &duskstudio::imgui::consolePalette().widgets;
        ctx.fonts = &fonts;
        ctx.drag = &drag;
        ctx.scale = scale;
        view->draw (ctx, ImVec2 (0.0f, 0.0f), size);
        ImGui::End();
        ImGui::Render();
    }

    void pointer (ImVec2 point)
    {
        ImGui::GetIO().AddMousePosEvent (point.x, point.y);
        frame();
    }

    void button (bool down)
    {
        ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, down);
        frame();
    }

    ImVec2 at (const std::string& control, float position = 0.5f) const
    {
        ImVec2 point;
        REQUIRE (view->controlPointForScenario (control, point, position));
        return point;
    }

    void click (ImVec2 point)
    {
        pointer (point);
        button (true);
        button (false);
    }

    void click (const std::string& control) { click (at (control)); }

    MasteringPageState state;
    std::unique_ptr<MasteringPageView> view;
    std::vector<std::string> calls;
    std::vector<std::int64_t> seeks;
    std::vector<Menu> menus;
    ImVec2 exportAt;
    int keyPasses = 0;
    float dim = 0.0f;

private:
    ImVec2 size;
    float scale;
    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
};

constexpr ImVec2 kWide { 1600.0f, 900.0f };
constexpr ImVec2 kNarrow { 1000.0f, 700.0f };

std::vector<std::string> menuTexts (const dusk::MenuModel& menu)
{
    std::vector<std::string> texts;
    for (const auto& item : menu.items())
        texts.push_back ((item.ticked ? "* " : "") + item.text);
    return texts;
}
} // namespace

TEST_CASE ("The mastering page's controls sit where the page model puts them, at any scale", "[mastering][imgui]")
{
    for (const float scale : { 1.0f, 2.0f })
    {
        HeadlessPage page ({ kWide.x * scale, kWide.y * scale }, scale);
        const auto layout = ms::layoutPage (static_cast<int> (kWide.x), static_cast<int> (kWide.y));
        ImVec2 min, max;
        REQUIRE (page.view->controlRectForScenario ("play", min, max));
        CHECK_THAT (min.x, WithinAbs (static_cast<float> (layout.play.bounds.x) * scale, 1e-3));
        CHECK_THAT (min.y, WithinAbs (static_cast<float> (layout.play.bounds.y) * scale, 1e-3));
        CHECK_THAT (max.x, WithinAbs (static_cast<float> (layout.play.bounds.right()) * scale, 1e-3));
        CHECK_THAT (max.y, WithinAbs (static_cast<float> (layout.play.bounds.bottom()) * scale, 1e-3));
        REQUIRE (page.view->controlRectForScenario ("target", min, max));
        CHECK_THAT (min.x, WithinAbs (static_cast<float> (layout.target.bounds.x) * scale, 1e-3));
        CHECK_FALSE (page.view->controlRectForScenario ("compact-picker", min, max));
        CHECK_FALSE (page.view->controlRectForScenario ("no-such-control", min, max));
        CHECK (page.keyPasses > 0);
    }
}

TEST_CASE ("The mastering page's buttons act on a release over them, Play and Stop as the player allows", "[mastering][imgui]")
{
    HeadlessPage page (kWide);

    for (const char* control : { "load", "load-latest", "rewind", "reset-loudness" })
        page.click (std::string (control));
    CHECK (page.calls == std::vector<std::string> { "load", "load-latest", "rewind", "reset-loudness" });
    page.calls.clear();

    SECTION ("Export reports the button's bottom-left for its format menu")
    {
        page.click ("export");
        REQUIRE (page.calls == std::vector<std::string> { "export" });
        const auto layout = ms::layoutPage (static_cast<int> (kWide.x), static_cast<int> (kWide.y));
        CHECK_THAT (page.exportAt.x, WithinAbs (layout.exportMaster.x, 1e-3));
        CHECK_THAT (page.exportAt.y, WithinAbs (layout.exportMaster.bottom(), 1e-3));
    }

    SECTION ("Play needs a mix and a stopped player, Stop a playing one")
    {
        page.click ("play");
        page.click ("stop");
        CHECK (page.calls.empty());
        page.state.loaded = true;
        page.frame();
        page.click ("play");
        page.click ("stop");
        CHECK (page.calls == std::vector<std::string> { "play" });
        page.state.playing = true;
        page.frame();
        page.click ("play");
        page.click ("stop");
        CHECK (page.calls == std::vector<std::string> { "play", "stop" });
    }

    SECTION ("A press dragged off the button before its release does nothing")
    {
        page.pointer (page.at ("load"));
        page.button (true);
        page.pointer (page.at ("load-latest"));
        page.button (false);
        CHECK (page.calls.empty());
    }

    SECTION ("A surface over the page leaves every control inert")
    {
        page.dim = 0.5f;
        page.state.loaded = true;
        page.frame();
        page.click ("play");
        page.click ("load");
        page.click ("target");
        CHECK (page.calls.empty());
        CHECK (page.menus.empty());
    }
}

TEST_CASE ("The mastering page's pickers open menus at their bottom-left with the current entry ticked", "[mastering][imgui]")
{
    SECTION ("Target lists every loudness target and sets the one picked")
    {
        HeadlessPage page (kWide);
        page.state.target = 2;
        page.frame();
        page.pointer (page.at ("target"));
        page.button (true);
        REQUIRE (page.menus.size() == 1);
        page.button (false);
        CHECK (page.menus.size() == 1);
        const auto layout = ms::layoutPage (static_cast<int> (kWide.x), static_cast<int> (kWide.y));
        CHECK_THAT (page.menus[0].x, WithinAbs (layout.target.bounds.x, 1e-3));
        CHECK_THAT (page.menus[0].y, WithinAbs (layout.target.bounds.bottom(), 1e-3));
        CHECK (menuTexts (page.menus[0].model) == std::vector<std::string> {
            "Off", "Spotify / YouTube / Tidal  (-14 LUFS / -1 dBTP)",
            "* Apple Music  (-16 LUFS / -1 dBTP)", "Broadcast (EBU R128)  (-23 LUFS / -1 dBTP)" });
        CHECK (page.menus[0].model.trigger (4));
        CHECK (page.state.target == 3);
    }

    SECTION ("The module picker shows only when the page is too narrow for all four")
    {
        HeadlessPage page (kNarrow);
        page.state.compactModule = 1;
        page.frame();
        page.click ("compact-picker");
        REQUIRE (page.menus.size() == 1);
        CHECK (menuTexts (page.menus[0].model) == std::vector<std::string> {
            "Digital EQ", "* Multiband compressor", "Limiter", "Phase" });
        CHECK (page.menus[0].model.trigger (3));
        CHECK (page.state.compactModule == 2);
    }
}

TEST_CASE ("The mastering page's waveform seeks where it is pressed, once a mix is loaded", "[mastering][imgui]")
{
    duskstudio::test::TempDirectory folder ("dusk-mastering-page");
    const auto wav = folder.path() / "mix.wav";
    {
        dusk::audio::WriteSpec spec;
        spec.numChannels = 2;
        spec.sampleRate = 48000.0;
        spec.bitsPerSample = 32;
        auto writer = dusk::audio::FileWriter::create (wav, spec);
        REQUIRE (writer != nullptr);
        std::vector<float> left (48000), right (48000);
        for (std::size_t i = 0; i < left.size(); ++i)
            left[i] = right[i] = 0.5f * std::sin (static_cast<float> (i) * 0.05f);
        const float* channels[] { left.data(), right.data() };
        REQUIRE (writer->write (channels, 2, static_cast<std::int64_t> (left.size())));
    }

    HeadlessPage page (kWide);
    page.click (page.at ("waveform", 0.25f));
    CHECK (page.seeks.empty());

    page.state.loaded = true;
    page.state.length = 48000;
    page.state.sampleRate = 48000.0;
    page.state.waveform.state = dusk::audio::WaveformSource::State::Ready;
    page.state.waveform.peaks = dusk::audio::WaveformPeaks::generate (wav);
    REQUIRE (page.state.waveform.peaks != nullptr);
    page.frame();

    const auto layout = ms::layoutPage (static_cast<int> (kWide.x), static_cast<int> (kWide.y));
    const auto point = page.at ("waveform", 0.25f);
    page.pointer (point);
    page.button (true);
    REQUIRE (page.seeks.size() == 1);
    CHECK (page.seeks[0] == ms::seekFrame (static_cast<int> (std::floor (point.x)), ms::waveformPlot (layout.waveform), 48000));
    CHECK (page.seeks[0] > 10000);
    CHECK (page.seeks[0] < 14000);
    page.button (false);
    CHECK (page.seeks.size() == 1);
}

TEST_CASE ("The mastering page's stamp holds still until what it draws changes", "[mastering][imgui]")
{
    HeadlessPage page (kWide);
    const auto first = page.view->liveStamp();
    REQUIRE (first.has_value());
    CHECK (page.view->liveStamp() == first);

    page.state.integrated = -14.2f;
    const auto reading = page.view->liveStamp();
    CHECK (reading != first);
    page.state.target = 1;
    const auto targeted = page.view->liveStamp();
    CHECK (targeted != reading);
    page.state.source = "mix.wav  (session/)";
    CHECK (page.view->liveStamp() != targeted);
}

TEST_CASE ("The mastering page offers its controls to assistive technology under today's titles", "[mastering][imgui]")
{
    HeadlessPage page (kNarrow);
    const auto nodes = page.view->accessibleNodes();
    std::vector<std::string> labels;
    for (const auto& node : nodes)
        if (node.role == duskstudio::a11y::Role::button) labels.push_back (node.label);
    CHECK (labels == std::vector<std::string> { "Load mix...", "Load latest mixdown", "Export master...", "|<<",
                                                "Play", "Stop", "Reset I", "Target", "Mastering module" });

    const auto find = [&nodes] (const std::string& id)
    {
        for (const auto& node : nodes)
            if (node.id == id) return node;
        FAIL ("no node " << id);
        return duskstudio::a11y::Node {};
    };
    CHECK_FALSE (find ("mastering.play").enabled);
    CHECK (find ("mastering.target").valueText == "Off");
    CHECK (find ("mastering.source").valueText == ms::kNoMixLoaded);
    CHECK (find ("mastering.integrated").valueText == ms::loudnessText ("I", ms::kNoReading));
    CHECK_FALSE (find ("mastering.target").help.empty());

    using duskstudio::a11y::Action;
    using duskstudio::a11y::ActionResult;
    CHECK (page.view->accessibleAction ("mastering.play", Action::press) == ActionResult::disabled);
    CHECK (page.view->accessibleAction ("mastering.load", Action::press) == ActionResult::done);
    CHECK (page.calls == std::vector<std::string> { "load" });
    CHECK (page.view->accessibleAction ("mastering.target", Action::showMenu) == ActionResult::done);
    CHECK (page.menus.size() == 1);
    CHECK (page.view->accessibleAction ("mastering.load", Action::toggle) == ActionResult::unsupported);
    CHECK (page.view->accessibleAction ("mastering.nothing", Action::press) == ActionResult::unknownNode);
    page.dim = 0.4f;
    CHECK (page.view->accessibleAction ("mastering.load", Action::press) == ActionResult::blocked);
}
