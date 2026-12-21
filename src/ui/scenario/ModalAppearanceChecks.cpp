#include "ModalAppearanceChecks.h"

#if DUSKSTUDIO_HAS_NATIVE_UI
#include "../../engine/builtin/NativeBuiltinSlot.h"
#include "../../engine/scenario/ScenarioContext.h"
#include "../../session/Session.h"
#include "../imgui/AuxSendsView.h"
#include "../imgui/BuiltinUnitView.h"
#include "../imgui/BusEqView.h"
#include "../imgui/ContextMenuView.h"
#include "../imgui/DuskTheme.h"
#include "../imgui/HardwareInsertView.h"
#include "../imgui/IoConfigView.h"
#include "../imgui/PluginPickerView.h"
#include "../imgui/RenderProgressView.h"

#include <algorithm>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
// The window captures check the whole surface. Sample the view's own draw list
// as well, so a bright background cannot hide missing or unreadable labels.
struct PanelFrames
{
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    DuskWidgets::Fonts fonts;

    PanelFrames()
    {
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.IniFilename = io.LogFilename = nullptr;
        io.DisplaySize = { 1600.0f, 900.0f };
        // With baked lines disabled, only glyphs sample outside the white pixel.
        io.Fonts->Flags |= ImFontAtlasFlags_NoBakedLines;
        auto* font = io.Fonts->AddFontDefault();
        io.Fonts->Build();
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.labelBold = fonts.titleBold = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;
    }

    ~PanelFrames()
    {
        ImGui::DestroyContext (context);
        ImGui::SetCurrentContext (previous);
    }

    struct LabelArea
    {
        const char* role;
        float top, bottom;
        float left = 0, right = 1600;
    };

    void check (ScenarioContext& ctx, const std::string& name, imgui::DuskPanelView& view,
                std::initializer_list<ImU32> lightColours, std::initializer_list<LabelArea> labels)
    {
        ctx.expect (view.followsAppearance(), name + " ignores Appearance");
        DuskWidgets::DragState drag;
        DuskWidgets::EntryState entry;
        for (const bool light : { false, true })
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos ({ 0, 0 });
            ImGui::SetNextWindowSize (ImGui::GetIO().DisplaySize);
            ImGui::Begin ("##appearance", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
            DuskWidgets::Context draw;
            draw.dl = ImGui::GetWindowDrawList();
            draw.theme = &imgui::consolePalette (light).widgets;
            draw.fonts = &fonts;
            draw.drag = &drag;
            draw.entry = &entry;
            draw.scale = 1.0f;
            const auto& vertices = draw.dl->VtxBuffer;
            const int first = vertices.Size;
            view.draw (draw, {}, view.preferredSize());
            const auto label = name + (light ? " (Light)" : " (Dark)");
            for (const auto colour : lightColours)
            {
                const bool painted = std::any_of (vertices.begin() + first, vertices.end(),
                                                  [colour] (const auto& v) { return v.col == colour; });
                ctx.expect (painted == light, label + " painted the wrong palette for " + std::to_string (colour));
            }
            const auto white = ImGui::GetIO().Fonts->TexUvWhitePixel;
            for (const auto& area : labels)
            {
                int samples = 0;
                bool readable = true;
                for (int i = first; i < vertices.Size; ++i)
                {
                    const auto& v = vertices[i];
                    if (v.pos.x < area.left || v.pos.x >= area.right || v.pos.y < area.top || v.pos.y >= area.bottom)
                        continue;
                    if (! (v.uv.x < white.x || white.x < v.uv.x || v.uv.y < white.y || white.y < v.uv.y)) continue;
                    const int r = (v.col >> IM_COL32_R_SHIFT) & 255;
                    const int g = (v.col >> IM_COL32_G_SHIFT) & 255;
                    const int b = (v.col >> IM_COL32_B_SHIFT) & 255;
                    const int luma = (299 * r + 587 * g + 114 * b) / 1000;
                    ++samples;
                    if (light ? luma >= 128 : luma <= 128) readable = false;
                }
                const auto group = label + " " + area.role;
                if (ctx.expect (samples > 0, group + " drew no glyphs"))
                    ctx.expect (readable, group + " has low contrast text");
            }
            ImGui::End();
            ImGui::Render();
        }
    }
};
} // namespace

void checkModalAppearance (ScenarioContext& ctx)
{
    PanelFrames frames;
    const auto& light = imgui::consolePalette (true).widgets;
    imgui::IoConfigContent input;
    input.state = []
    {
        imgui::IoConfigState state;
        state.title = "Track 1 Input";
        state.mode = ioconfig::kMidi;
        for (const auto field : ioconfig::kAllFields)
            state.values[static_cast<std::size_t> (field)] = ioconfig::controlName (field);
        return state;
    };
    frames.check (ctx, "Input", *imgui::makeIoConfigView (std::move (input)), { light.panelFill, light.fieldFill },
                  { { "heading", 0, 30 }, { "labels", 32, 360, 0, 98 }, { "values", 32, 360, 98 } });

    imgui::ContextMenuLevel menu;
    menu.items = dusk::MenuModel().addItem (1, "Mono").addItem (2, "Stereo").items();
    frames.check (ctx, "Menu", *imgui::makeContextMenuView (std::move (menu)), { light.fieldFill },
                  { { "choices", 0, 80 } });

    const auto session = std::make_unique<Session>();
    imgui::BusEqView eq (*session, 0, {});
    imgui::AuxSendsView sends (*session, 0, {});
    frames.check (ctx, "Bus EQ", eq, { light.buttonOff }, { { "heading", 0, 36, 0, 290 }, { "bands", 44, 62 } });
    frames.check (ctx, "Aux sends", sends, {}, { { "heading", 0, 28 }, { "names", 30, 45 } });

    PluginDescriptor effect;
    effect.name = "Delay";
    effect.manufacturer = "Effects";
    effect.formatName = "CLAP";
    effect.backend = PluginBackend::Native;
    auto picker = std::make_shared<pluginpicker::Model> (std::vector<PluginDescriptor> { effect },
                                                        pluginpicker::PluginKind::Effects, true, false);
    frames.check (ctx, "Plug-in picker", *imgui::makePluginPickerView (picker, {}),
                  { light.panelFill, light.fieldFill, light.buttonOff },
                  { { "heading", 0, 40 }, { "group", 86, 108 }, { "effect", 108, 130 } });

    HardwareInsertParams params;
    auto controller = std::make_shared<hwinsert::Controller> (params, []
    {
        hwinsert::DeviceChannels device;
        device.present = true;
        device.inputs = { "In 1", "In 2" };
        device.outputs = { "Out 1", "Out 2" };
        device.sampleRate = 48000.0;
        return device;
    }, false);
    ctx.expect (! imgui::makeHardwareInsertView (controller, false, {})->followsAppearance(),
                "inline hardware insert follows the modal theme");
    frames.check (ctx, "Hardware insert", *imgui::makeHardwareInsertView (controller, true, {}), { light.panelFill },
                  { { "heading", 0, 44 }, { "labels", 48, 320, 0, 156 } });

    builtin::NativeBuiltinSlot slot;
    std::string error;
    if (slot.loadUnit ("dusk.builtin.utility", 48000.0, 256, error))
        frames.check (ctx, "Utility", *imgui::makeBuiltinUnitView (slot, "Utility", {}), { light.panelFill },
                      { { "heading", 0, 36 }, { "labels", 76, 400, 12, 116 } });
    else
        ctx.expect (false, "Utility failed to load: " + error);

    imgui::RenderProgressServices render;
    render.state = []
    {
        imgui::RenderProgressState state;
        state.title = "Exporting master...";
        state.status = "master.wav";
        return state;
    };
    imgui::RenderProgressView progress (std::move (render));
    frames.check (ctx, "Render", progress, { light.panelFill, light.textBright, light.fieldFill },
                  { { "heading", 0, 42 }, { "status", 44, 64 } });
}
} // namespace duskstudio::scenario::gui
#endif
