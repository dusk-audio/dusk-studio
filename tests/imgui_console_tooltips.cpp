#include <catch2/catch_test_macros.hpp>

#include "engine/CompModeMap.h"
#include "engine/Transport.h"
#include "foundation/MenuModel.h"
#include "session/Session.h"
#include "ui/console/BusStripView.h"
#include "ui/console/ChannelStripView.h"
#include "ui/console/CompSection.h"
#include "ui/console/ConsoleController.h"
#include "ui/console/ConsoleModel.h"
#include "ui/console/ConsoleTooltips.h"
#include "ui/console/EqSection.h"
#include "ui/console/MasterStripView.h"
#include "ui/console/SendsSection.h"
#include "ui/console/StripLayout.h"
#include "ui/console/TapeModule.h"
#include "TestConsoleTape.h"
#include "ui/imgui/DuskTheme.h"

#include <DuskWidgets.hpp>

#include <memory>
#include <optional>
#include <set>
#include <string>

// Every control the native strips draw, by the id they note it under, against the
// tooltips: each one has its tooltip unless it is a meter, a panel or one of the
// few controls the JUCE console gave none.

namespace dw = DuskWidgets;
using namespace duskstudio;
using namespace duskstudio::console;

namespace
{
constexpr int kTrack = 2;
constexpr int kBus = 1;

// The controls without a tooltip, by the id after the strip's own prefix.
const std::set<std::string> kChannelWithout { "group", "meter", "peak", "eq", "comp", "aux", "gr", "gr.handle",
                                              "eq.preview", "eq.hf.tab", "eq.hm.tab", "eq.lm.tab", "eq.lf.tab",
                                              "eq.hf.shape", "eq.lf.shape", "comp.key" };
const std::set<std::string> kBusWithout { "vu", "meter", "peak", "eq", "comp", "gr", "gr.handle", "comp.key", "mute",
                                          "solo" };
const std::set<std::string> kMasterWithout { "vu", "meter", "peak", "eq", "comp", "tape", "gr", "gr.handle",
                                             "tape.recordL", "tape.recordR" };

class StripsRig
{
public:
    explicit StripsRig (bool compact)
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.DisplaySize = ImVec2 (1600.0f, 900.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        ImFont* const font = io.Fonts->Fonts.front();
        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;
        fonts.captionBold = fonts.labelBold = fonts.pillBold = fonts.titleBold = fonts.valueBold = font;

        model.userCompact = compact;
        controller.emplace (*session, model, transport, [] { return 48000.0; });
        ConsoleHooks hooks;
        hooks.tape = tape.binding;
        controller->setHooks (std::move (hooks));

        channel.setSection (StripSlot::eq, std::make_unique<EqSection>());
        channel.setSection (StripSlot::comp, std::make_unique<CompSection>());
        channel.setSection (StripSlot::sends, std::make_unique<SendsSection>());
        bus.setCompSection (std::make_unique<BusCompSection>());
        master.setSection (MasterSlot::comp, std::make_unique<MasterCompSection>());
        auto module = std::make_unique<TapeModule>();
        module->toggleExpanded();
        master.setSection (MasterSlot::tape, std::move (module));

        ConsoleFramesInput input;
        input.width = 1600;
        input.height = 900;
        const auto frames = layoutConsoleFrames (input);
        channelArea = frames.channel[(size_t) kTrack];
        busArea = frames.bus[(size_t) kBus];
        masterArea = frames.master;
    }

    ~StripsRig() { ImGui::DestroyContext (context); }

    void frame()
    {
        model.sample (*session, Clock::now(), 1.0f / 60.0f);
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
        bounds.clear();
        ConsoleFrame console { ctx, *session, model, *controller, services, {}, bounds, ImVec2 (0.0f, 0.0f), 1.0f,
                               true, {}, nullptr };
        channel.draw (console, channelArea);
        bus.draw (console, busArea);
        master.draw (console, masterArea);
        ImGui::End();
        ImGui::Render();
    }

    // Each control drawn under `prefix` that has no tooltip and is not in `without`,
    // and how many were drawn.
    std::set<std::string> missing (const std::string& prefix, const std::set<std::string>& without, int& drawn) const
    {
        std::set<std::string> out;
        drawn = 0;
        for (const auto& [id, rect] : bounds)
        {
            if (id.rfind (prefix, 0) != 0) continue;
            ++drawn;
            if (without.count (id.substr (prefix.size())) == 0
                && tooltipText (id, *session, services, TooltipView {}).empty())
                out.insert (id);
        }
        return out;
    }

    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
    dw::EntryState entry;
    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    std::optional<ConsoleController> controller;
    testing::FakeTape tape;
    StripServices services;
    ChannelStripView channel { kTrack };
    BusStripView bus { kBus };
    MasterStripView master;
    ControlBounds bounds;
    Rect channelArea, busArea, masterArea;
};
} // namespace

TEST_CASE ("Native console: every control the strips draw has its tooltip", "[console][imgui][tooltips]")
{
    for (const bool compact : { false, true })
        for (const int mode : { comp::kOptoMode, comp::kFetMode, comp::kVcaMode })
        {
            INFO ((compact ? "compact, " : "full, ") << "mode " << mode);
            StripsRig rig (compact);
            rig.session->track (kTrack).strip.compMode.store (mode);
            rig.frame();
            rig.frame();
            int drawn = 0;
            CHECK (rig.missing ("track." + std::to_string (kTrack) + ".", kChannelWithout, drawn).empty());
            CHECK (drawn > 10);
            CHECK (rig.missing ("bus." + std::to_string (kBus) + ".", kBusWithout, drawn).empty());
            CHECK (drawn > 8);
            CHECK (rig.missing ("master.", kMasterWithout, drawn).empty());
            CHECK (drawn > 8);
            if (! compact) CHECK (rig.bounds.count ("master.tape.input") == 1);
        }
}
