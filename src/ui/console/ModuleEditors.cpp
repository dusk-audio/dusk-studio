#include "ModuleEditors.h"

#include "ConsoleController.h"
#include "ConsoleMenus.h"
#include "../imgui/CompEditorHost.h"
#include "../imgui/BuiltinUnitView.h"
#include "../imgui/DafEditorHost.h"
#include "../imgui/DuskPanelWindow.h"
#include "../../dsp/MasterTape.h"
#include "../../engine/AudioEngine.h"
#include "../../engine/CompModeMap.h"
#include "../../engine/builtin/DafPlugin.h"
#include "../../engine/builtin/daf/MasterTapeEditorScope.h"
#include "../../session/Session.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <utility>

#if DUSKSTUDIO_HAS_DUSK_DSP
 #include "../ChannelEqResponse.h"
 #include "../imgui/ChannelEqDafEditor.h"
 #include "../../engine/builtin/daf/MultiQChannelEditor.h"
 #include <daf-plugin/MultiQParams.hpp>
#endif

namespace duskstudio
{
#if DUSKSTUDIO_HAS_DUSK_DSP
namespace builtin
{
std::pair<int, int> masterTubeEditorDesignSize (bool graphShown);
std::unique_ptr<DafEditor> createMasterTubeEditor (
    std::uintptr_t parent, std::uint32_t width, std::uint32_t height,
    double scale, double sampleRate, bool& graphShown, DafEditorCallbacks callbacks);
}
#endif

namespace console
{
namespace
{
// The shell's dim behind an editor, as over every other module editor. The tape's and
// a built-in unit's own editor's is lighter, so the console stays readable behind it.
constexpr float kDimAlpha = 0.82f;
constexpr float kLightDimAlpha = 0.28f;

imgui::DafEditorHost::Geometry hostGeometry (const ChildGeometry& g)
{
    return { g.x, g.y, g.width, g.height, g.scaleFactor };
}

#if DUSKSTUDIO_HAS_DUSK_DSP
struct MasterTubeField
{
    int index;
    std::atomic<float> MasterBusParams::* atom;
    const float* detents = nullptr;
    std::size_t count = 0;
};

const MasterTubeField* masterTubeField (int index)
{
    static constexpr MasterTubeField fields[] {
        { kParamTubeEqLfBoostGain, &MasterBusParams::eqLfBoost },
        { kParamTubeEqLfAttenGain, &MasterBusParams::eqLfAtten },
        { kParamTubeEqLfBoostFreq, &MasterBusParams::eqLfFreq,
                                  mqp::kLfBoostHz, std::size (mqp::kLfBoostHz) },
        { kParamTubeEqHfBoostGain, &MasterBusParams::eqHfBoost },
        { kParamTubeEqHfBoostFreq, &MasterBusParams::eqHfBoostFreq,
                                  mqp::kHfBoostHz, std::size (mqp::kHfBoostHz) },
        { kParamTubeEqHfBoostBandwidth, &MasterBusParams::eqHfBoostBandwidth },
        { kParamTubeEqHfAttenGain, &MasterBusParams::eqHfAtten },
        { kParamTubeEqHfAttenFreq, &MasterBusParams::eqHfAttenFreq,
                                  mqp::kHfAttenHz, std::size (mqp::kHfAttenHz) },
        { kParamTubeEqMidLowFreq, &MasterBusParams::eqMidLowFreq,
                                  mqp::kMidLowHz, std::size (mqp::kMidLowHz) },
        { kParamTubeEqMidLowPeak, &MasterBusParams::eqMidLowPeak },
        { kParamTubeEqMidDipFreq, &MasterBusParams::eqMidDipFreq,
                                  mqp::kMidDipHz, std::size (mqp::kMidDipHz) },
        { kParamTubeEqMidDip, &MasterBusParams::eqMidDip },
        { kParamTubeEqMidHighFreq, &MasterBusParams::eqMidHighFreq,
                                   mqp::kMidHighHz, std::size (mqp::kMidHighHz) },
        { kParamTubeEqMidHighPeak, &MasterBusParams::eqMidHighPeak },
        { kParamTubeEqOutputGain, &MasterBusParams::eqOutputGainDb },
    };
    const auto* field = std::find_if (std::begin (fields), std::end (fields),
                                     [index] (const auto& item) { return item.index == index; });
    return field != std::end (fields) ? field : nullptr;
}

// The master Tube EQ's parameters, by the editor's index, against the session's
// master values.
float masterTubeValue (const MasterBusParams& params, int index)
{
    switch (index)
    {
        case kParamBypass: return params.eqEnabled.load (std::memory_order_relaxed) ? 0.0f : 1.0f;
        case kParamTubeEqMidEnabled: return params.eqMidEnabled.load (std::memory_order_relaxed);
        case kParamTubeEqMidIn: return params.eqMidIn.load (std::memory_order_relaxed);
        case kParamTubeEqTubeDrive: return MasterBus::kTubeDrive;
        default: break;
    }
    const auto* field = masterTubeField (index);
    if (field == nullptr)
        return kMqParams[index].def;

    const float value = (params.*field->atom).load (std::memory_order_relaxed);
    if (field->detents == nullptr)
        return value;

    const auto* nearest = std::min_element (field->detents, field->detents + field->count,
        [value] (float a, float b) { return std::abs (a - value) < std::abs (b - value); });
    return static_cast<float> (nearest - field->detents);
}

void editMasterTube (MasterBusParams& params, int index, float value)
{
    if (! std::isfinite (value)) return;
    if (index == kParamBypass)
    {
        params.eqEnabled.store (value < 0.5f, std::memory_order_release);
        return;
    }

    if (index == kParamTubeEqMidEnabled)
    {
        params.eqMidEnabled.store (value >= 0.5f, std::memory_order_relaxed);
    }
    else if (index == kParamTubeEqMidIn)
    {
        params.eqMidIn.store (value >= 0.5f, std::memory_order_relaxed);
    }
    else
    {
        const auto* field = masterTubeField (index);
        if (field == nullptr) return;
        const auto& spec = kMqParams[index];
        const float bounded = std::clamp (value, spec.min, spec.max);
        const float stored = field->detents != nullptr ? field->detents[std::lround (bounded)] : bounded;
        (params.*field->atom).store (stored, std::memory_order_relaxed);
    }
    params.eqEnabled.store (true, std::memory_order_release);
}
#endif
} // namespace

struct ModuleEditors::ChannelEq
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    builtin::ChannelEqEditorView view;
    ChannelEqResponse response;
    // After the view, which the editor holds on to.
    std::unique_ptr<imgui::DafEditorHost> host;
    bool graphShown = false;
   #endif
};

struct ModuleEditors::UnitEditor
{
    // A unit drawn from its parameter table.
    std::unique_ptr<imgui::DuskPanelWindow> panel;
    // A unit that is one of Dusk's own plug-ins, in the plug-in's own editor.
    std::unique_ptr<imgui::DafEditorHost> plugin;
    // The slot holds this weakly and calls it before it frees the unit's DSP.
    std::shared_ptr<std::function<void()>> release;
};

ModuleEditors::ModuleEditors (Session& sessionToUse, AudioEngine& engineToUse, ConsoleController& controllerToUse,
                              EditorShell shellToUse)
    : session (sessionToUse), engine (engineToUse), controller (controllerToUse), shell (std::move (shellToUse))
{
}

ModuleEditors::~ModuleEditors()
{
    for (int track = 0; track < SessionLayout::kNumTracks; ++track)
    {
        shutDownChannelEq (track);
        if (auto& comp = channelComps[(std::size_t) track]; comp != nullptr) comp->shutdown();
        if (auto& unit = units[(std::size_t) track]; unit != nullptr)
        {
            unit->release.reset();
            if (unit->plugin != nullptr) unit->plugin->shutdown();
            unit->panel.reset();
        }
        sfzLibraries[(std::size_t) track].reset();
    }
    for (auto& host : busComps)
        if (host != nullptr) host->shutdown();
    if (masterComp != nullptr) masterComp->shutdown();
    if (masterEq != nullptr) masterEq->shutdown();
    if (masterTape != nullptr) masterTape->shutdown();
}

bool ModuleEditors::handles (EditorKind kind) noexcept
{
    return kind == EditorKind::channelEq || kind == EditorKind::channelComp || kind == EditorKind::channelUnit
        || kind == EditorKind::sfzLibrary || kind == EditorKind::busComp || kind == EditorKind::masterEq
        || kind == EditorKind::masterComp || kind == EditorKind::masterTape;
}

bool ModuleEditors::open (EditorRef editor)
{
    if (! handles (editor.kind) || isOpen (editor)) return false;
    const bool onChannel = editor.kind == EditorKind::channelEq || editor.kind == EditorKind::channelComp
                        || editor.kind == EditorKind::channelUnit || editor.kind == EditorKind::sfzLibrary;
    const int count = onChannel ? SessionLayout::kNumTracks
                    : editor.kind == EditorKind::busComp ? SessionLayout::kNumBuses : 1;
    if (editor.index < 0 || editor.index >= count) return false;
    const bool comp = editor.kind == EditorKind::channelComp || editor.kind == EditorKind::busComp
                   || editor.kind == EditorKind::masterComp;
    if (editor.kind == EditorKind::channelUnit && ! engine.getChannelStrip (editor.index).isBuiltinLoaded())
        return false;
    if (shell.nativeParent() == 0)
    {
        if (editor.kind == EditorKind::channelUnit)
            shell.alert ("Built-in unit", "The editor cannot open: the main window is not ready.");
        else if (editor.kind == EditorKind::sfzLibrary)
            shell.alert ("SFZ Manager", "The manager cannot open: the main window is not ready.");
        else if (editor.kind == EditorKind::channelEq)
            shell.alert ("Multi-Q 2", "The editor cannot open because the main window is not ready.");
        else
            shell.alert (comp ? "Compressor" : editor.kind == EditorKind::masterEq ? "Master EQ" : "Tape",
                         comp ? "The compressor editor cannot open: the main window is not ready."
                              : "The editor cannot open: the main window is not ready.");
        return false;
    }
    if (shell.beforeModal) shell.beforeModal();
    if (editor.kind == EditorKind::channelEq) return openChannelEq (editor.index);
    if (editor.kind == EditorKind::channelUnit) return openUnit (editor.index);
    if (editor.kind == EditorKind::sfzLibrary) return openSfzLibrary (editor.index);
    if (editor.kind == EditorKind::masterEq) return openMasterEq();
    if (editor.kind == EditorKind::masterTape) return openTape();
    return openComp (editor);
}

void ModuleEditors::close (EditorRef editor)
{
    if (! isOpen (editor)) return;
    if (editor.kind == EditorKind::sfzLibrary) sfzLibraries[(std::size_t) editor.index]->close();
    else if (editor.kind == EditorKind::channelEq) channelEqHost (editor.index)->close();
    else if (editor.kind == EditorKind::channelUnit)
    {
        auto& unit = *units[(std::size_t) editor.index];
        if (unit.panel != nullptr && unit.panel->isOpen()) unit.panel->close();
        if (unit.plugin != nullptr && unit.plugin->isOpen()) unit.plugin->close();
    }
    else if (editor.kind == EditorKind::channelComp) channelComps[(std::size_t) editor.index]->close();
    else if (editor.kind == EditorKind::busComp) busComps[(std::size_t) editor.index]->close();
    else if (editor.kind == EditorKind::masterComp) masterComp->close();
    else if (editor.kind == EditorKind::masterEq) masterEq->close();
    else masterTape->close();
}

bool ModuleEditors::isOpen (EditorRef editor) const
{
    const bool track = editor.index >= 0 && editor.index < SessionLayout::kNumTracks;
    if (editor.kind == EditorKind::sfzLibrary) return track && openSfzWindow (editor.index) != nullptr;
    if (editor.kind == EditorKind::channelEq)
    {
        const auto* eq = track ? channelEqHost (editor.index) : nullptr;
        return eq != nullptr && eq->isOpen();
    }
    if (editor.kind == EditorKind::channelComp)
        return track && channelComps[(std::size_t) editor.index] != nullptr
            && channelComps[(std::size_t) editor.index]->isOpen();
    if (editor.kind == EditorKind::channelUnit)
    {
        const auto* unit = track ? units[(std::size_t) editor.index].get() : nullptr;
        return unit != nullptr && ((unit->panel != nullptr && unit->panel->isOpen())
                                   || (unit->plugin != nullptr && unit->plugin->isOpen()));
    }
    if (editor.kind == EditorKind::busComp)
        return editor.index >= 0 && editor.index < SessionLayout::kNumBuses
            && busComps[(std::size_t) editor.index] != nullptr && busComps[(std::size_t) editor.index]->isOpen();
    if (editor.kind == EditorKind::masterComp) return masterComp != nullptr && masterComp->isOpen();
    if (editor.kind == EditorKind::masterEq) return masterEq != nullptr && masterEq->isOpen();
    if (editor.kind == EditorKind::masterTape) return masterTape != nullptr && masterTape->isOpen();
    return false;
}

void ModuleEditors::dropTrack (int track)
{
    if (track < 0 || track >= SessionLayout::kNumTracks) return;
    shutDownChannelEq (track);
    if (auto& comp = channelComps[(std::size_t) track]; comp != nullptr) comp->shutdown();
    dropUnitPlugin (track);
    if (auto& unit = units[(std::size_t) track]; unit != nullptr && unit->panel != nullptr)
    {
        unit->panel->setCallbacks ({});
        imgui::DuskPanelWindow::retire (std::move (unit->panel));
    }
    if (auto& library = sfzLibraries[(std::size_t) track]; library != nullptr)
    {
        library->setCallbacks ({});
        imgui::DuskPanelWindow::retire (std::move (library));
    }
    channelEqs[(std::size_t) track].reset();
    channelComps[(std::size_t) track].reset();
    units[(std::size_t) track].reset();
    shell.uncover ({ EditorKind::channelEq, track });
    shell.uncover ({ EditorKind::channelComp, track });
    shell.uncover ({ EditorKind::channelUnit, track });
    shell.uncover ({ EditorKind::sfzLibrary, track });
}

bool ModuleEditors::offerKey (const std::string& description, std::uint32_t character)
{
    for (int track = 0; track < SessionLayout::kNumTracks; ++track)
    {
        auto* library = openSfzWindow (track);
        if (library != nullptr && library->offerShellKey (description, character)) return true;
    }
    return false;
}

imgui::DuskPanelWindow* ModuleEditors::openSfzWindow (int track) const noexcept
{
    auto* library = sfzLibraries[(std::size_t) track].get();
    return library != nullptr && library->isOpen() ? library : nullptr;
}

void ModuleEditors::shutDownChannelEq (int track)
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (auto* eq = channelEqHost (track))
    {
        // shutdown() skips the closed callback, which is what clears a band solo.
        eq->shutdown();
        engine.getChannelStrip (track).getDigitalEq().setSolo (-1, false);
    }
   #else
    (void) track;
   #endif
}

imgui::DafEditorHost* ModuleEditors::channelEqHost (int track) const noexcept
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    const auto& eq = channelEqs[(std::size_t) track];
    return eq != nullptr ? eq->host.get() : nullptr;
   #else
    (void) track;
    return nullptr;
   #endif
}

imgui::CompEditorHost* ModuleEditors::compEditorForScenario (EditorRef editor) const noexcept
{
    if (editor.kind == EditorKind::masterComp) return masterComp.get();
    if (editor.kind == EditorKind::channelComp && editor.index >= 0 && editor.index < SessionLayout::kNumTracks)
        return channelComps[(std::size_t) editor.index].get();
    if (editor.kind == EditorKind::busComp && editor.index >= 0 && editor.index < SessionLayout::kNumBuses)
        return busComps[(std::size_t) editor.index].get();
    return nullptr;
}

bool ModuleEditors::channelEqDrawnForScenario (int track) const
{
    const auto* eq = track >= 0 && track < SessionLayout::kNumTracks ? channelEqHost (track) : nullptr;
    return eq != nullptr && eq->isOpen() && eq->hasRenderedFrame();
}

bool ModuleEditors::channelEqEditForScenario (int track, const std::string& symbol, float value)
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    auto* eq = track >= 0 && track < SessionLayout::kNumTracks ? channelEqHost (track) : nullptr;
    return eq != nullptr && eq->isOpen() && eq->editForScenario (imgui::channelEqDaf::parameterIndex (symbol), value);
   #else
    (void) track; (void) symbol; (void) value;
    return false;
   #endif
}

std::optional<float> ModuleEditors::channelEqShowsForScenario (int track, const std::string& symbol) const
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    const auto* eq = track >= 0 && track < SessionLayout::kNumTracks ? channelEqHost (track) : nullptr;
    if (eq != nullptr && eq->isOpen())
        return eq->shownValueForScenario (imgui::channelEqDaf::parameterIndex (symbol));
   #else
    (void) track; (void) symbol;
   #endif
    return std::nullopt;
}

std::string ModuleEditors::channelEqTitleForScenario (int track) const
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (channelEqDrawnForScenario (track)) return channelEqs[(std::size_t) track]->view.trackName();
   #else
    (void) track;
   #endif
    return {};
}

bool ModuleEditors::unitPointerForScenario (int track, const std::string& control, float position, bool pressed)
{
    if (track < 0 || track >= SessionLayout::kNumTracks || units[(std::size_t) track] == nullptr) return false;
    auto& unit = *units[(std::size_t) track];
    // A unit with an editor of its own takes the press as one whole gesture on the
    // named control, through the callbacks that editor was handed.
    if (unit.plugin != nullptr && unit.plugin->isOpen())
    {
        if (! pressed) return true;
        const auto& slot = engine.getChannelStrip (track).getBuiltinSlot();
        for (int i = 0; i < slot.paramCount(); ++i)
            if (const auto* info = slot.paramInfo (i); info != nullptr && info->id != nullptr && control == info->id)
                return unit.plugin->editForScenario (
                    i, info->minValue + std::clamp (position, 0.0f, 1.0f) * (info->maxValue - info->minValue));
        return false;
    }
    return unit.panel != nullptr && unit.panel->pointerControlForScenario (control, position, pressed);
}

bool ModuleEditors::unitInputForScenario (int track, const std::string& input)
{
    if (track < 0 || track >= SessionLayout::kNumTracks || units[(std::size_t) track] == nullptr) return false;
    auto& panel = units[(std::size_t) track]->panel;
    return panel != nullptr && panel->isOpen() && panel->inputForScenario (input);
}

const imgui::DuskPanelWindow* ModuleEditors::unitPanelForScenario (int track) const noexcept
{
    if (track < 0 || track >= SessionLayout::kNumTracks || units[(std::size_t) track] == nullptr) return nullptr;
    return units[(std::size_t) track]->panel.get();
}

const imgui::DafEditorHost* ModuleEditors::unitPluginEditorForScenario (int track) const noexcept
{
    if (track < 0 || track >= SessionLayout::kNumTracks || units[(std::size_t) track] == nullptr) return nullptr;
    return units[(std::size_t) track]->plugin.get();
}

bool ModuleEditors::sfzLibraryPointerForScenario (int track, const std::string& control, float position,
                                                  bool pressed)
{
    if (track < 0 || track >= SessionLayout::kNumTracks) return false;
    auto* library = sfzLibraries[(std::size_t) track].get();
    return library != nullptr && library->pointerControlForScenario (control, position, pressed);
}

bool ModuleEditors::sfzLibraryInputForScenario (int track, const std::string& input)
{
    if (track < 0 || track >= SessionLayout::kNumTracks) return false;
    auto* library = sfzLibraries[(std::size_t) track].get();
    return library != nullptr && library->inputForScenario (input);
}

void ModuleEditors::captureSfzLibraryForScenario (int track, const std::string& path)
{
    if (track < 0 || track >= SessionLayout::kNumTracks) return;
    if (auto* library = openSfzWindow (track)) library->captureNextFrameTo (path);
}

bool ModuleEditors::captureUnitPanelForScenario (int track, const std::string& path)
{
    if (track < 0 || track >= SessionLayout::kNumTracks || units[(std::size_t) track] == nullptr) return false;
    auto* panel = units[(std::size_t) track]->panel.get();
    if (panel == nullptr || ! panel->isOpen()) return false;
    panel->captureNextFrameTo (path);
    return true;
}

std::uintptr_t ModuleEditors::drawnWindowForScenario (EditorRef editor) const
{
    const auto drawn = [] (const auto* host) -> std::uintptr_t
    {
        return host != nullptr && host->isOpen() && host->hasRenderedFrame() ? host->nativeWindow() : 0;
    };
    if (editor.kind == EditorKind::channelComp || editor.kind == EditorKind::busComp
        || editor.kind == EditorKind::masterComp)
        return drawn (compEditorForScenario (editor));
    if (editor.kind == EditorKind::masterEq) return drawn (masterEq.get());
    if (editor.kind == EditorKind::masterTape) return drawn (masterTape.get());
    if (editor.index < 0 || editor.index >= SessionLayout::kNumTracks) return 0;
    if (editor.kind == EditorKind::channelEq) return drawn (channelEqHost (editor.index));
    if (editor.kind == EditorKind::channelUnit) return drawn (unitPluginEditorForScenario (editor.index));
    return 0;
}

bool ModuleEditors::showChannelEqGraphForScenario (int track, bool shown)
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (track >= 0 && track < SessionLayout::kNumTracks)
        return std::exchange (channelEqSlot (track).graphShown, shown);
   #else
    (void) track; (void) shown;
   #endif
    return false;
}

bool ModuleEditors::tapeDrawnForScenario() const
{
    return masterTape != nullptr && masterTape->isOpen() && masterTape->hasRenderedFrame();
}

bool ModuleEditors::tapeEditForScenario (const std::string& symbol, float value)
{
    if (masterTape == nullptr || ! masterTape->isOpen()) return false;
    const auto& params = engine.getMasterBus().getTape().plugin().params();
    for (std::size_t i = 0; i < params.size(); ++i)
        if (params[i].symbol == symbol)
            return masterTape->editForScenario ((int) i, value);
    return false;
}

bool ModuleEditors::failed (EditorRef editor, const char* title, const std::string& why)
{
    shell.uncover (editor);
    shell.alert (title, why);
    return false;
}

std::unique_ptr<imgui::CompEditorHost> ModuleEditors::makeCompHost (EditorRef editor)
{
    const int index = editor.index;
    imgui::CompEditorTarget binding;
    if (editor.kind == EditorKind::channelComp)
    {
        // A mono block runs the mono instance and every other block the stereo one. The
        // editor follows the width the strip last ran, which the track's mode alone can
        // miss, so its meters read the instance that plays; before the strip has run, it
        // follows the mode.
        auto& strip = session.track (index).strip;
        binding.comp = &strip.comp;
        binding.engaged = &strip.compEnabled;
        binding.stripMode = &strip.compMode;
        binding.modePicked = &strip.compModePicked;
        return std::make_unique<imgui::CompEditorHost> (
            [this, index]() -> MultiCompStage&
            {
                const auto& track = session.track (index);
                const bool stereo = track.mode.load (std::memory_order_relaxed) != (int) Track::Mode::Mono
                                 || track.frozen.load (std::memory_order_relaxed);
                return engine.getChannelStrip (index).getEditorCompressor (stereo);
            },
            binding, [this, index] { return session.track (index).name; });
    }

    // The bus and master faces engage the compressor from the threshold knob only;
    // their other knobs leave the switch alone, and so do the editor's.
    const bool onBus = editor.kind == EditorKind::busComp;
    binding.comp = onBus ? &session.bus (index).strip.comp : &session.master().comp;
    binding.engaged = onBus ? &session.bus (index).strip.compEnabled : &session.master().compEnabled;
    binding.engagedOnlyBy = comp::roleParam (comp::kBusMode, comp::Role::Threshold).id;
    return std::make_unique<imgui::CompEditorHost> (
        [this, onBus, index]() -> MultiCompStage&
        {
            return onBus ? engine.getBusStrip (index).getCompressor() : engine.getMasterBus().getCompressor();
        },
        binding);
}

imgui::CompEditorButton ModuleEditors::sidechainButton (EditorRef editor)
{
    const auto strip = editor.kind == EditorKind::channelComp ? Strip::channel : Strip::bus;
    imgui::CompEditorButton button;
    button.state = [this, strip, index = editor.index] (std::string& caption)
    {
        auto face = menus::sidechainButtonFace (session, strip, index);
        caption = std::move (face.caption);
        return face.lit;
    };
    // The list drops from the press as from a box, over the editor, which stays up. A
    // press on the button with its list open closes the list.
    button.pressed = [this, strip, editor] (int x, int y, std::optional<std::chrono::steady_clock::time_point> downAt)
    {
        const auto console = shell.consoleGeometry ? shell.consoleGeometry() : ChildGeometry {};
        if (! isOpen (editor) || ! shell.dropListOver || console.scaleFactor <= 0.0) return;
        if (! sidechainList.press (editor, downAt, [this] { if (shell.closeList) shell.closeList(); }))
            return;
        const int at[2] = { (int) std::lround ((x - console.x) / console.scaleFactor),
                            (int) std::lround ((y - console.y) / console.scaleFactor) };
        sidechainList.opened (editor);
        shell.dropListOver (editor, menus::sidechainMenu (session, controller, strip, editor.index), at[0], at[1],
                            at[1], [this, guard = std::weak_ptr<char> (alive), editor] (int id)
        {
            if (! guard.expired()) sidechainList.closed (editor, id != 0);
        });
    };
    return button;
}

bool ModuleEditors::openComp (EditorRef editor)
{
    auto& host = editor.kind == EditorKind::channelComp ? channelComps[(std::size_t) editor.index]
               : editor.kind == EditorKind::busComp     ? busComps[(std::size_t) editor.index]
                                                        : masterComp;
    if (host == nullptr)
    {
        host = makeCompHost (editor);

        // Raw `this`: the destructor shuts every host down first.
        imgui::DafEditorHost::Callbacks callbacks;
        callbacks.closed = [this, editor] { shell.uncover (editor); };
        callbacks.gestureEnded = [this] { shell.returnFocus(); };
        callbacks.geometry = [this, comp = host.get()]
        {
            return hostGeometry (shell.place ((int) comp->designWidth(), (int) comp->designHeight()));
        };
        host->setCallbacks (std::move (callbacks));
        if (editor.kind != EditorKind::masterComp)
            host->setButton (sidechainButton (editor));
    }

    shell.cover (editor, kDimAlpha);
    const auto geometry = hostGeometry (shell.place ((int) host->designWidth(), (int) host->designHeight()));
    if (geometry.width >= 2 && geometry.height >= 2 && host->open (shell.nativeParent(), geometry))
        return true;
    const auto& why = host->lastOpenFailure();
    return failed (editor, "Compressor",
                   why.empty() ? "The compressor editor cannot open on this display backend." : why);
}

bool ModuleEditors::openMasterEq()
{
    const EditorRef editor { EditorKind::masterEq, 0 };
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (masterEq == nullptr)
    {
        masterEq = std::make_unique<imgui::DafEditorHost> (
            "master-tube-editor", "The Master EQ editor", imgui::firstFrameMarkerPath ("master-tube-editor"));
        imgui::DafEditorHost::Unit unit;
        unit.createEditor = [this] (std::uintptr_t nativeParent, std::uint32_t width, std::uint32_t height,
                                    double scale, builtin::DafEditorCallbacks callbacks, std::string&)
        {
            return builtin::createMasterTubeEditor (nativeParent, width, height, scale,
                                                    engine.getTimelineSampleRate(), masterEqGraphShown,
                                                    std::move (callbacks));
        };
        unit.paramCount = [] { return kParamCount; };
        unit.paramValue = [this] (int index) { return masterTubeValue (session.master(), index); };
        unit.setParam = [this] (int index, float value) { editMasterTube (session.master(), index, value); };
        masterEq->setUnit (std::move (unit));

        imgui::DafEditorHost::Callbacks callbacks;
        callbacks.closed = [this, editor] { shell.uncover (editor); };
        callbacks.gestureEnded = [this] { shell.returnFocus(); };
        callbacks.geometry = [this]
        {
            const auto [width, height] = builtin::masterTubeEditorDesignSize (masterEqGraphShown);
            return hostGeometry (shell.place (width, height));
        };
        masterEq->setCallbacks (std::move (callbacks));
    }

    masterEqGraphShown = false;
    shell.cover (editor, kDimAlpha);
    const auto [width, height] = builtin::masterTubeEditorDesignSize (masterEqGraphShown);
    if (masterEq->open (shell.nativeParent(), hostGeometry (shell.place (width, height))))
        return true;
    const auto& why = masterEq->lastOpenFailure();
    return failed (editor, "Master EQ", why.empty() ? "The editor cannot open on this display backend." : why);
   #else
    return failed (editor, "Master EQ", "The Tube editor needs the built-in native UI.");
   #endif
}

#if DUSKSTUDIO_HAS_DUSK_DSP
ModuleEditors::ChannelEq& ModuleEditors::channelEqSlot (int track)
{
    const EditorRef editor { EditorKind::channelEq, track };
    auto& slot = channelEqs[(std::size_t) track];
    if (slot == nullptr)
    {
        slot = std::make_unique<ChannelEq>();
        auto& eq = *slot;
        auto& view = eq.view;
        view.response = [this, track, &eq]
        {
            const double rate = engine.getTimelineSampleRate();
            const int factor = session.oversamplingFactor.load (std::memory_order_relaxed);
            eq.response.update (session.track (track).strip, rate * factor);
            return eq.response.total();
        };
        view.britSpectrum = [this, track, &eq] () -> const duskaudio::SpectrumRing*
        {
            // A parked strip stops writing its ring. Live input can still run while stopped.
            if (! eq.graphShown || (engine.getTransport().isStopped()
                && session.track (track).strip.meterGateInputPeak.load (std::memory_order_relaxed) <= 0.0f))
                return nullptr;
            return &engine.getChannelStrip (track).britEqSpectrum();
        };
        view.digitalInstance = &engine.getChannelStrip (track).getDigitalEq();
        view.oversamplingFactor = [this] { return session.oversamplingFactor.load (std::memory_order_relaxed); };
        view.effectiveSampleRate = [this]
        {
            return engine.getTimelineSampleRate() * session.oversamplingFactor.load (std::memory_order_relaxed);
        };
        view.uiPresets = [this, track]
        {
            const auto& indices = session.track (track).strip.digitalEq.presets;
            return std::to_string (indices[0]) + "," + std::to_string (indices[1]) + "," + std::to_string (indices[2]);
        };
        view.trackName = [this, track] { return session.track (track).name; };
        view.britGraphVisible = [&eq] { return eq.graphShown; };
        view.toggleBritGraph = [&eq] { eq.graphShown = ! eq.graphShown; };

        eq.host = std::make_unique<imgui::DafEditorHost> (
            "channel-eq-editor", "The Multi-Q 2 editor", imgui::firstFrameMarkerPath ("channel-eq-editor"));
        imgui::DafEditorHost::Unit unit;
        unit.createEditor = [this, track, &view] (std::uintptr_t nativeParent, std::uint32_t width,
                                                  std::uint32_t height, double scale,
                                                  builtin::DafEditorCallbacks callbacks, std::string&)
        {
            callbacks.stateEdited = [this, track] (const std::string& key, const std::string& value)
            {
                std::array<int, 3> indices {};
                if (key == "uiPresets"
                    && std::sscanf (value.c_str(), "%d,%d,%d", &indices[0], &indices[1], &indices[2]) == 3)
                    session.track (track).strip.digitalEq.presets = indices;
            };
            return builtin::createChannelEqEditor (nativeParent, width, height, scale, view.effectiveSampleRate(),
                                                   view, std::move (callbacks));
        };
        unit.paramCount = imgui::channelEqDaf::parameterCount;
        unit.paramValue = [this, track, &view] (int index)
        {
            if (index == kParamHqEnabled)
            {
                const int factor = view.oversamplingFactor();
                return factor == 4 ? 2.0f : factor == 2 ? 1.0f : 0.0f;
            }
            return imgui::channelEqDaf::value (session.track (track).strip, index);
        };
        unit.setParam = [this, track] (int index, float value)
        {
            auto& strip = session.track (track).strip;
            imgui::channelEqDaf::edit (strip, index, value);
            if (index == kParamEqType && strip.eqMode() != ChannelStripParams::EqMode::Digital)
                engine.getChannelStrip (track).getDigitalEq().setSolo (-1, false);
        };
        unit.reflectConformedEdits = true;
        eq.host->setUnit (std::move (unit));

        imgui::DafEditorHost::Callbacks callbacks;
        callbacks.closed = [this, editor, track]
        {
            engine.getChannelStrip (track).getDigitalEq().setSolo (-1, false);
            shell.uncover (editor);
        };
        callbacks.gestureEnded = [this] { shell.returnFocus(); };
        callbacks.geometry = [this, track, &eq]
        {
            const bool digital = session.track (track).strip.eqMode() == ChannelStripParams::EqMode::Digital;
            return hostGeometry (shell.place (builtin::ChannelEqEditorView::designWidth(),
                                              builtin::ChannelEqEditorView::designHeight (eq.graphShown, digital)));
        };
        eq.host->setCallbacks (std::move (callbacks));
    }
    return *slot;
}
#endif

bool ModuleEditors::openChannelEq (int track)
{
    const EditorRef editor { EditorKind::channelEq, track };
   #if DUSKSTUDIO_HAS_DUSK_DSP
    auto& eq = channelEqSlot (track);
    shell.cover (editor, kDimAlpha);
    const bool digital = session.track (track).strip.eqMode() == ChannelStripParams::EqMode::Digital;
    const int height = builtin::ChannelEqEditorView::designHeight (eq.graphShown, digital);
    const auto geometry = hostGeometry (shell.place (builtin::ChannelEqEditorView::designWidth(), height));
    if (eq.host->open (shell.nativeParent(), geometry))
        return true;
    engine.getChannelStrip (track).getDigitalEq().setSolo (-1, false);
    const auto& why = eq.host->lastOpenFailure();
    return failed (editor, "Multi-Q 2", why.empty() ? "The editor cannot open on this display backend." : why);
   #else
    return failed (editor, "Multi-Q 2", "The editor needs the built-in native UI.");
   #endif
}

bool ModuleEditors::openUnit (int track)
{
    auto& unit = units[(std::size_t) track];
    if (unit == nullptr) unit = std::make_unique<UnitEditor>();
    return engine.getChannelStrip (track).getBuiltinSlot().hasPluginEditor() ? openUnitPlugin (track)
                                                                            : openUnitPanel (track);
}

bool ModuleEditors::openUnitPanel (int track)
{
    const EditorRef editor { EditorKind::channelUnit, track };
    auto& unit = *units[(std::size_t) track];
    if (unit.panel == nullptr)
    {
        unit.panel = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-builtin-editor", "builtin-editor",
                                                               "Built-in unit");
        unit.panel->setShellKeys (imgui::PanelShellKeys::dialog);

        // Raw `this`: the destructor drops every window first.
        imgui::DuskPanelWindow::Callbacks callbacks;
        callbacks.dismissed = [this, editor] { close (editor); };
        callbacks.closed = [this, editor] { shell.uncover (editor); };
        callbacks.shortcut = [this] (imgui::ShellShortcut shortcut) { shell.shortcut (shortcut); };
        callbacks.geometry = [this, panel = unit.panel.get()]
        {
            const auto plate = panel->plateSize();
            const auto g = shell.placePanel (plate.width, plate.height);
            return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scaleFactor };
        };
        unit.panel->setCallbacks (std::move (callbacks));
    }

    auto& slot = engine.getChannelStrip (track).getBuiltinSlot();
    unit.panel->setView (imgui::makeBuiltinUnitView (slot, slot.displayName(),
                                                     [&slot] (int index) { slot.noteParamTouched (index); }));

    shell.cover (editor, unit.panel->dimAlpha());
    const auto plate = unit.panel->plateSize();
    const auto g = shell.placePanel (plate.width, plate.height);
    if (unit.panel->open (shell.nativeParent(), { g.x, g.y, g.width, g.height, g.scaleFactor }))
    {
        // The view lays out the parameter table of the unit it opened on, so a unit
        // loaded in its place, as an undo can behind the panel, closes it.
        unit.release = std::make_shared<std::function<void()>> ([this, track]
        {
            auto& panel = units[(std::size_t) track]->panel;
            if (panel != nullptr && panel->isOpen()) panel->close();
        });
        slot.setInstanceReleaseHook (unit.release);
        return true;
    }
    const auto& why = unit.panel->lastOpenFailure();
    return failed (editor, "Built-in unit", why.empty() ? "The editor cannot open on this display backend." : why);
}

bool ModuleEditors::openUnitPlugin (int track)
{
    const EditorRef editor { EditorKind::channelUnit, track };
    auto& unit = *units[(std::size_t) track];
    const auto designSize = [this, track]
    {
        const auto& slot = engine.getChannelStrip (track).getBuiltinSlot();
        return std::make_pair ((int) slot.pluginEditorWidth(), (int) slot.pluginEditorHeight());
    };
    if (unit.plugin == nullptr)
    {
        unit.plugin = std::make_unique<imgui::DafEditorHost> ("builtin-plugin-editor", "The unit's editor",
                                                             imgui::firstFrameMarkerPath ("builtin-plugin-editor"));

        // The slot can change its unit under the editor, so the wiring reaches it
        // through the engine rather than holding it.
        imgui::DafEditorHost::Unit wiring;
        wiring.createEditor = [this, track] (std::uintptr_t parent, std::uint32_t width, std::uint32_t height,
                                             double scale, builtin::DafEditorCallbacks callbacks, std::string& error)
        {
            return engine.getChannelStrip (track).getBuiltinSlot()
                       .createPluginEditor (parent, width, height, scale, std::move (callbacks), error);
        };
        wiring.paramCount = [this, track] { return engine.getChannelStrip (track).getBuiltinSlot().paramCount(); };
        wiring.paramValue = [this, track] (int index)
        { return engine.getChannelStrip (track).getBuiltinSlot().getParamValue (index); };
        wiring.setParam = [this, track] (int index, float value)
        { engine.getChannelStrip (track).getBuiltinSlot().setParamValue (index, value); };
        wiring.noteTouched = [this, track] (int index)
        { engine.getChannelStrip (track).getBuiltinSlot().noteParamTouched (index); };
        unit.plugin->setUnit (std::move (wiring));

        // Raw `this`: the destructor shuts every host down first.
        imgui::DafEditorHost::Callbacks callbacks;
        callbacks.closed = [this, editor] { shell.uncover (editor); };
        callbacks.gestureEnded = [this] { shell.returnFocus(); };
        callbacks.geometry = [this, designSize]
        {
            const auto [width, height] = designSize();
            return hostGeometry (shell.place (width, height));
        };
        unit.plugin->setCallbacks (std::move (callbacks));
    }

    shell.cover (editor, kLightDimAlpha);
    const auto [width, height] = designSize();
    const auto geometry = hostGeometry (shell.place (width, height));
    if (geometry.width >= 2 && geometry.height >= 2 && unit.plugin->open (shell.nativeParent(), geometry))
    {
        unit.release = std::make_shared<std::function<void()>> ([this, track] { dropUnitPlugin (track); });
        engine.getChannelStrip (track).getBuiltinSlot().setInstanceReleaseHook (unit.release);
        return true;
    }
    const auto& why = unit.plugin->lastOpenFailure();
    return failed (editor, "Built-in unit", why.empty() ? "The editor cannot open on this display backend." : why);
}

void ModuleEditors::dropUnitPlugin (int track)
{
    auto* unit = units[(std::size_t) track].get();
    if (unit == nullptr) return;
    unit->release.reset();
    if (unit->plugin == nullptr) return;
    const bool wasOpen = unit->plugin->isOpen();
    unit->plugin->shutdown();
    if (wasOpen) shell.uncover ({ EditorKind::channelUnit, track });
}

bool ModuleEditors::openSfzLibrary (int track)
{
    const EditorRef editor { EditorKind::sfzLibrary, track };
    auto view = shell.sfzLibraryView ? shell.sfzLibraryView (track) : nullptr;
    if (view == nullptr)
    {
        shell.alert ("SFZ Manager", "The SFZ Manager needs the native UI and Multisample support.");
        return false;
    }
    auto& library = sfzLibraries[(std::size_t) track];
    if (library == nullptr)
    {
        library = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-sfz-library", "sfz-library", "SFZ Manager");
        library->setShellKeys (imgui::PanelShellKeys::dialog);

        // Raw `this`: the destructor drops every window first.
        imgui::DuskPanelWindow::Callbacks callbacks;
        callbacks.dismissed = [this, editor] { close (editor); };
        callbacks.closed = [this, editor] { shell.uncover (editor); };
        callbacks.shortcut = [this] (imgui::ShellShortcut shortcut) { shell.shortcut (shortcut); };
        callbacks.geometry = [this, window = library.get()]
        {
            const auto plate = window->plateSize();
            const auto g = shell.placePanel (plate.width, plate.height);
            return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scaleFactor };
        };
        library->setCallbacks (std::move (callbacks));
    }
    library->setView (std::move (view));

    shell.cover (editor, library->dimAlpha());
    const auto plate = library->plateSize();
    const auto g = shell.placePanel (plate.width, plate.height);
    if (library->open (shell.nativeParent(), { g.x, g.y, g.width, g.height, g.scaleFactor }))
        return true;
    const auto& why = library->lastOpenFailure();
    return failed (editor, "SFZ Manager", why.empty() ? "The manager cannot open on this display backend." : why);
}

std::array<float, 2> ModuleEditors::tapeRecordLevels() const
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (session.master().tapeEnabled.load (std::memory_order_relaxed))
        return builtin::tapeMachineInputVu (engine.getMasterBus().getTape().plugin());
   #endif
    return {};
}

bool ModuleEditors::openTape()
{
    const EditorRef editor { EditorKind::masterTape, 0 };
    auto& plugin = engine.getMasterBus().getTape().plugin();
    if (masterTape == nullptr)
    {
        masterTape = std::make_unique<imgui::DafEditorHost> (
            "tape-editor", "The tape editor", imgui::firstFrameMarkerPath ("tape-editor"));

        const auto& descriptors = plugin.params();
        const auto meter = [&descriptors] (const char* symbol)
        {
            const auto it = std::find_if (descriptors.begin(), descriptors.end(), [symbol] (const auto& p)
            {
                return p.symbol == symbol && p.isOutput && ! p.isHidden;
            });
            return it == descriptors.end() ? -1 : static_cast<int> (it - descriptors.begin());
        };
        tapeVuL = meter ("vuL");
        tapeVuR = meter ("vuR");

        // The engine owns the master tape for the life of the application, so the
        // editor never outlives the plug-in it draws.
        imgui::DafEditorHost::Unit unit;
        unit.createEditor = [this] (std::uintptr_t parent, std::uint32_t width, std::uint32_t height, double scale,
                                    builtin::DafEditorCallbacks callbacks, std::string& error)
        {
            // The stage stops running in bypass, leaving its last record level in the donor.
            callbacks.usePluginDirectAccess = false;
            const builtin::MasterTapeEditorScope editorScope;
            return engine.getMasterBus().getTape().plugin()
                       .createEditor (parent, width, height, scale, std::move (callbacks), error);
        };
        unit.paramCount = [this] { return (int) engine.getMasterBus().getTape().plugin().params().size(); };
        unit.paramValue = [this] (int index)
        {
            if (index == tapeVuL || index == tapeVuR)
                return tapeRecordLevels()[index == tapeVuL ? 0u : 1u];
            return engine.getMasterBus().getTape().sessionValue (session.master(), index);
        };
        // Working any control but the power switch engages the tape, so dialling it
        // in never needs a separate engage click.
        unit.setParam = [this] (int index, float value)
        {
            const auto& tape = engine.getMasterBus().getTape();
            tape.setSessionValue (session.master(), index, value);
            if (! tape.isEngageParam (index))
                session.master().tapeEnabled.store (true, std::memory_order_relaxed);
        };
        unit.noteTouched = [this] (int index)
        {
            if (! engine.getMasterBus().getTape().isEngageParam (index))
                session.master().tapeEnabled.store (true, std::memory_order_relaxed);
        };
        masterTape->setUnit (std::move (unit));

        imgui::DafEditorHost::Callbacks callbacks;
        callbacks.closed = [this, editor] { shell.uncover (editor); };
        callbacks.gestureEnded = [this] { shell.returnFocus(); };
        callbacks.geometry = [this]
        {
            const auto& tape = engine.getMasterBus().getTape().plugin();
            return hostGeometry (shell.place ((int) tape.editorWidth(), (int) tape.editorHeight()));
        };
        masterTape->setCallbacks (std::move (callbacks));
    }

    shell.cover (editor, kLightDimAlpha);
    const auto geometry = hostGeometry (shell.place ((int) plugin.editorWidth(), (int) plugin.editorHeight()));
    if (geometry.width >= 2 && geometry.height >= 2 && masterTape->open (shell.nativeParent(), geometry))
        return true;
    const auto& why = masterTape->lastOpenFailure();
    return failed (editor, "Tape", why.empty() ? "The editor cannot open on this display backend." : why);
}
} // namespace console
} // namespace duskstudio
