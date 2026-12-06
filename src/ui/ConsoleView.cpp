#include "ConsoleView.h"

#include "Alerts.h"
#include "DimOverlay.h"
#include "DuskComboBox.h"
#include "DuskContextMenu.h"
#include "NativeEditorEmbedScale.h"
#include "console/ConsoleMenus.h"
#include "console/StripLayout.h"
#include "CompressorNeedle.h"
#include "../dsp/MasterTape.h"
#include "../engine/builtin/DafPlugin.h"
#include "../session/ParamEditAction.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "console/ConsoleSurface.h"
 #include "imgui/AuxSendsView.h"
 #include "imgui/BusEqView.h"
 #include "imgui/DuskPanelWindow.h"
#else
 #error "The console is a native DAF view: configure with DAF (-DDAF_PATH or ../DAF) and DUSKSTUDIO_ENABLE_NATIVE_UI=ON"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#if DUSKSTUDIO_HAS_DUSK_DSP
DUSK_ACCESS_DECL (float, multiCompGetInputLevel);
#endif

namespace duskstudio
{
#if DUSKSTUDIO_HAS_DUSK_DSP
// The Multi-Comp 2 a track's face reads: the one its strip last ran, or before it
// has run, the one the track's width calls for.
void* ConsoleView::channelCompressor (int track)
{
    const auto& source = sessionRef.track (track);
    const bool stereo = source.mode.load (std::memory_order_relaxed) != (int) Track::Mode::Mono
                     || source.frozen.load (std::memory_order_relaxed);
    return builtin::multiComp2Instance (engineRef.getChannelStrip (track).getEditorCompressor (stereo).plugin());
}
#endif

void ConsoleView::dropAllPluginEditors (NativeEditorTeardown teardown)
{
    for (int t = 0; t < Session::kNumTracks; ++t)
        if (auto* insert = insertHosting (t))
            insert->dropPluginEditor (teardown);
}

std::unique_ptr<ChannelStripComponent> ConsoleView::makeStrip (int track)
{
    auto strip = std::make_unique<ChannelStripComponent> (track, sessionRef.track (track), sessionRef,
                                                          engineRef.getStrip (track).getPluginSlot(), engineRef,
                                                          model, controller);
    console::InsertHooks hooks;
    hooks.toggleUnitEditor = [this] (int t) { editors.toggle ({ console::EditorKind::channelUnit, t }); };
    hooks.closeUnitEditor = [this] (int t) { editors.close ({ console::EditorKind::channelUnit, t }); };
    hooks.unitEditorOpen = [this] (int t) { return editors.isOpen ({ console::EditorKind::channelUnit, t }); };
    hooks.openSfzLibrary = [this] (int t) { editors.open ({ console::EditorKind::sfzLibrary, t }); };
    hooks.closeSfzLibrary = [this] (int t) { editors.close ({ console::EditorKind::sfzLibrary, t }); };
    hooks.sfzLibraryOpen = [this] (int t) { return editors.isOpen ({ console::EditorKind::sfzLibrary, t }); };
    strip->setHooks (std::move (hooks));
    return strip;
}

ConsoleView::ConsoleView (Session& session, AudioEngine& engine)
    : sessionRef (session), engineRef (engine)
{
    for (int i = 0; i < Session::kNumTracks; ++i)
    {
        strips[(size_t) i] = makeStrip (i);
        addChildComponent (strips[(size_t) i].get());
        strips[(size_t) i]->setVisible (! nativeSurface);
    }
    for (int i = 0; i < Session::kNumBuses; ++i)
    {
        busStrips[(size_t) i] = std::make_unique<BusComponent> (
            session.bus (i), session, engine, i, controller);
        addChildComponent (busStrips[(size_t) i].get());
        busStrips[(size_t) i]->setVisible (! nativeSurface);
    }
    masterStrip = std::make_unique<MasterStripComponent> (
        session.master(),
        session,
        engine,
        controller);
    addChildComponent (masterStrip.get());
    masterStrip->setVisible (! nativeSurface);

    // The BANK A/B controls live in MainComponent (under the stage selector) so
    // the channel strips get the full vertical body for taller faders.
    updateBankVisibility();

    console::ConsoleHooks hooks;
    hooks.pageMoved = [this] { applyBankChange(); };
    hooks.focusMoved = [this] (int track, bool select)
    {
        repaint();
        if (select && stripFocusCb) stripFocusCb (track);
    };
    hooks.compactChanged = [this] { applyCompactState(); };
    hooks.mixingChanged = [this]
    {
        for (auto& strip : strips)
            if (strip != nullptr)
                strip->setMixingMode (model.mixing);
    };
    hooks.refreshInsert = [this] (int track)
    {
        if (auto* insert = insertHosting (track))
            insert->refreshInsert();
    };
   #if DUSKSTUDIO_HAS_DUSK_DSP
    hooks.tape = console::bindTape (engine.getMasterBus().getTape().plugin().params());
    hooks.tape.read = [this] (const MasterBusParams& master, int index)
    {
        return engineRef.getMasterBus().getTape().sessionValue (master, index);
    };
    hooks.tape.write = [this] (MasterBusParams& master, int index, float value)
    {
        engineRef.getMasterBus().getTape().setSessionValue (master, index, value);
    };
    hooks.tape.text = [this] (int index, float value)
    {
        const auto& plugin = engineRef.getMasterBus().getTape().plugin();
        char text[64] {};
        if (! plugin.getParameterValueText ((std::uint32_t) index, value, text, sizeof text)) return std::string();
        return std::string (text);
    };
    hooks.tape.parse = [this] (int index, const std::string& text, float& value)
    {
        const auto& plugin = engineRef.getMasterBus().getTape().plugin();
        return plugin.getParameterValueFromText ((std::uint32_t) index, text.c_str(), value);
    };
    hooks.needles.tapeRecord = [this]
    {
        return builtin::tapeMachineInputVu (engineRef.getMasterBus().getTape().plugin());
    };
    hooks.needles.channel = [this] (int track, CompressorFace face)
    {
        return readCompressorNeedle (face, channelCompressor (track));
    };
    hooks.needles.bus = [this] (int bus)
    {
        return readCompressorNeedle (CompressorFace::bus,
                                     builtin::multiComp2Instance (engineRef.getBusStrip (bus).getCompressor().plugin()));
    };
    hooks.needles.master = [this]
    {
        return readCompressorNeedle (CompressorFace::bus,
                                     builtin::multiComp2Instance (engineRef.getMasterBus().getCompressor().plugin()));
    };
    hooks.needles.vcaInput = [this] (int track) -> std::optional<float>
    {
        auto* instance = channelCompressor (track);
        if (instance == nullptr || multiCompGetInputLevel == nullptr
            || engineRef.getChannelStrip (track).compressorRunWidth() == 0)
            return std::nullopt;
        return multiCompGetInputLevel (instance);
    };
   #endif
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (nativeSurface)
    {
        for (const auto* modal : EmbeddedModal::activeModalStack())
            builtUnder.emplace_back (modal, modal->showGeneration());
        addAndMakeVisible (surfaceProxy);
        surfaceProxy.getProperties().set (kConsoleSurfaceTag, true);
        surfaceProxy.onVisibilityChanged = [this] { syncSurface(); };
        surfaceHost = std::make_unique<console::ConsoleSurfaceHost> (session, model, controller, makeStripServices(),
                                                                     makeShellServices());
        hooks.ticked = [this]
        {
            coverAlpha = coverOverConsole();
            retryConsoleIfDue();
            syncSurface();
            if (surfaceHost->isOpen()) failedParent = {};
        };
    }
   #endif
    controller.setHooks (std::move (hooks));
    // Fires on the message loop, after this constructor.
    controller.start();
}

ConsoleView::~ConsoleView()
{
    controller.stop();
    // The strips go after the editors their hooks reach.
    for (auto& strip : strips)
        if (strip != nullptr) strip->setHooks ({});
}

console::ShellServices ConsoleView::makeShellServices()
{
    console::ShellServices shell;
    shell.geometry = [this]
    {
        auto* top = getTopLevelComponent();
        if (top == nullptr) return console::ChildGeometry {};
        const auto g = embedscale::childGeometryFor (*top, top->getLocalArea (this, getLocalBounds()));
        return console::ChildGeometry { g.x, g.y, g.width, g.height, g.scale };
    };
    shell.nativeParent = [this] { return nativeParent(); };
    shell.wanted = [this]
    {
        return isShowing() && ! getLocalBounds().isEmpty() && surfaceProxy.isVisible() && ! coveredSinceBuilt();
    };
    shell.coverDim = [this] { return consoleDim(); };
    shell.coverJustPressed = [] { return DimOverlay::pressJustTaken(); };
    shell.forwardKey = [this] (const std::string& description) { forwardKeyToShell (description); };
    shell.returnFocus = [this] { returnFocusToShell(); };
    shell.tooltip = [this] (const std::string& text, float x, float y) { showShellTooltip (text, x, y); };
    // Closing the list puts back the surfaces it hid, which must not happen inside the console's frame.
    // A press on the console while an editor covers it is a press outside that editor. Under X11
    // the editor's dim may get its own copy of the press, so only the editor up at the press closes.
    shell.pressed = [this]
    {
        dusk::callAsync ([]
        {
            DuskComboBox::dismissOpenListForOutsidePress();
            dismissContextMenu();
        });
        if (const auto covering = editors.top())
            later ([this, editor = *covering] { editors.close (editor); });
    };
    shell.showMenu = [this] (dusk::MenuModel menu, float x, float y)
    {
        later ([this, pendingMenu = std::move (menu), x, y]
        {
            menuOpen = true;
            showContextMenu (pendingMenu, *this, static_cast<int> (std::lround (x)),
                             static_cast<int> (std::lround (y)),
                             [this, guard = std::weak_ptr<char> (alive)] (int)
                             {
                                 if (! guard.expired()) menuOpen = false;
                             });
        });
    };
    shell.unavailable = [this] { consoleUnavailable(); };
    return shell;
}

console::StripServices ConsoleView::makeStripServices()
{
    console::StripServices services;
    services.residue = [this] (int track)
    {
        const auto* insert = insertHosting (track);
        return insert != nullptr ? insert->residue() : console::StripResidue {};
    };
    services.press = [this] (int track, console::StripPress press)
    {
        if (insertHosting (track) == nullptr) return false;
        later ([this, track, press]
        {
            auto* target = insertHosting (track);
            if (target == nullptr) return;
            switch (press)
            {
                case console::StripPress::io:    target->toggleInputSettings(); break;
                case console::StripPress::arm:   stripActions.toggleArm (track); break;
                case console::StripPress::print: target->pressPrint(); break;
                case console::StripPress::insert:
                    if (insertOpensUnit (track)) editors.toggle ({ console::EditorKind::channelUnit, track });
                    else target->pressInsert();
                    break;
                case console::StripPress::insertLed: target->toggleInsertBypass(); break;
            }
        });
        return true;
    };
    services.insertItem = [this] (int track, int item)
    {
        later ([this, track, item]
        {
            if (item == console::menus::kInsertEditor && insertOpensUnit (track))
                editors.toggle ({ console::EditorKind::channelUnit, track });
            else if (item == console::menus::kInsertSfzManager)
                editors.open ({ console::EditorKind::sfzLibrary, track });
            else if (auto* insert = insertHosting (track))
                insert->runInsertItem (item);
        });
    };
    services.rename = [this] (int track, const std::string& name)
    {
        later ([this, track, name]
        {
            const auto previous = sessionRef.track (track).name;
            if (name == previous) return;
            auto& undo = engineRef.getUndoManager();
            undo.beginNewTransaction ("Track name");
            undo.perform (new ParamEditAction ([&s = sessionRef, track, name] { s.track (track).name = name; },
                                               [&s = sessionRef, track, previous] { s.track (track).name = previous; }));
        });
    };
    services.colour = [this] (int track, std::uint32_t argb)
    {
        later ([this, track, argb] { stripActions.colour (track, argb); });
    };
    services.renameBus = [this] (int bus, const std::string& name)
    {
        later ([this, bus, name]
        {
            const auto previous = sessionRef.bus (bus).name;
            if (name == previous) return;
            auto& undo = engineRef.getUndoManager();
            undo.beginNewTransaction ("Bus name");
            undo.perform (new ParamEditAction ([&s = sessionRef, bus, name] { s.bus (bus).name = name; },
                                               [&s = sessionRef, bus, previous] { s.bus (bus).name = previous; }));
        });
    };
    services.busColour = [this] (int bus, std::uint32_t argb)
    {
        later ([this, bus, argb]
        {
            const auto previous = sessionRef.bus (bus).colour;
            if (argb == previous) return;
            auto& undo = engineRef.getUndoManager();
            undo.beginNewTransaction ("Bus colour");
            undo.perform (new ParamEditAction ([&s = sessionRef, bus, argb] { s.bus (bus).colour = argb; },
                                               [&s = sessionRef, bus, previous] { s.bus (bus).colour = previous; }));
        });
    };
    // Global and not undoable, as the JUCE strip's aux name label has it.
    services.renameAux = [this] (int lane, const std::string& name)
    {
        later ([this, lane, name] { sessionRef.auxLane (lane).name = name; });
    };
    services.clone = [this] (int source, int destination)
    {
        later ([this, source, destination] { stripActions.clone (source, destination); });
    };
    services.toggleEditor = [this] (console::EditorRef editor) { later ([this, editor] { editors.toggle (editor); }); };
    services.editorOpen = [this] (console::EditorRef editor) { return editors.isOpen (editor); };
    services.eqRate = [this]
    {
        return engineRef.getTimelineSampleRate() * sessionRef.oversamplingFactor.load (std::memory_order_relaxed);
    };
    services.compText.text = [this] (CompStage stage, CompParamId id, float value)
    {
        return engineRef.compValueText (stage, id, value);
    };
    services.compText.parse = [this] (CompStage stage, CompParamId id, const std::string& text, float& value)
    {
        return engineRef.compValueFromText (stage, id, text, value);
    };
    return services;
}

console::StripActionHooks ConsoleView::makeStripActionHooks()
{
    console::StripActionHooks hooks;
    hooks.alert = [this] (const std::string& title, const std::string& message, std::function<void()> onDismiss)
    {
        alerts::info (title, message, [guard = std::weak_ptr<char> (alive), onDismiss = std::move (onDismiss)]
        {
            if (! guard.expired() && onDismiss) onDismiss();
        });
    };
    hooks.openInputSettings = [this] (int track)
    {
        if (auto* insert = insertHosting (track)) insert->toggleInputSettings();
    };
    hooks.cloneRefusal = [this] (int source, int destination)
    {
        return CloneTrackAction::refusalFor (sessionRef, engineRef, source, destination);
    };
    hooks.makeClone = [this] (int source, int destination) -> std::unique_ptr<dusk::UndoableAction>
    {
        return std::make_unique<CloneTrackAction> (sessionRef, engineRef, source, destination);
    };
    hooks.perform = [this] (const std::string& transaction, std::unique_ptr<dusk::UndoableAction> action)
    {
        auto& undo = engineRef.getUndoManager();
        undo.beginNewTransaction (transaction);
        undo.perform (action.release());
    };
    return hooks;
}

bool ConsoleView::insertOpensUnit (int track) const
{
    const auto& strip = engineRef.getChannelStrip (track);
    return strip.isBuiltinLoaded() && ! strip.getPluginSlot().isLoaded() && ! strip.isNativeClapLoaded()
        && ! strip.isNativeLv2Loaded() && ! strip.isNativeVst3Loaded() && ! strip.isNativeAuLoaded()
        && ! strip.isNativeMultisampleLoaded();
}

// A JUCE bus strip still owns the bus EQ popup the native surface does not use.
console::EditorBackend ConsoleView::makeEditorBackend()
{
    using console::EditorKind;
    const auto bus = [this] (const console::EditorRef& e)
    {
        return e.index >= 0 && e.index < Session::kNumBuses ? busStrips[(size_t) e.index].get() : nullptr;
    };
    console::EditorBackend backend;
    backend.isOpen = [this, bus] (console::EditorRef e)
    {
        if (e.kind == EditorKind::channelSends) return panelOpen (e);
        if (e.kind == EditorKind::busEq && panelOpen (e)) return true;
        if (console::ModuleEditors::handles (e.kind)) return moduleEditors.isOpen (e);
        const auto* b = bus (e);
        return b != nullptr && b->isEqEditorOpen();
    };
    backend.open = [this, bus, isOpen = backend.isOpen] (console::EditorRef e)
    {
        auto* b = bus (e);
        switch (e.kind)
        {
            case EditorKind::busEq:
                if (nativeSurface) openPanel (e);
                else if (b != nullptr) b->openEqEditorPopup();
                break;
            case EditorKind::channelEq:
            case EditorKind::channelComp:
            case EditorKind::channelUnit:
            case EditorKind::sfzLibrary:
            case EditorKind::busComp:
            case EditorKind::masterEq:
            case EditorKind::masterComp:
            case EditorKind::masterTape:  moduleEditors.open (e); break;
            case EditorKind::channelSends: openPanel (e); break;
        }
        return isOpen (e);
    };
    backend.close = [this, bus] (console::EditorRef e)
    {
        auto* b = bus (e);
        switch (e.kind)
        {
            case EditorKind::busEq:
                if (panelOpen (e)) closePanel();
                if (b != nullptr) b->closeEqEditor();
                break;
            case EditorKind::channelEq:
            case EditorKind::channelComp:
            case EditorKind::channelUnit:
            case EditorKind::sfzLibrary:
            case EditorKind::busComp:
            case EditorKind::masterEq:
            case EditorKind::masterComp:
            case EditorKind::masterTape:  moduleEditors.close (e); break;
            case EditorKind::channelSends: if (panelOpen (e)) closePanel(); break;
        }
    };
    backend.busEqNative = [this]
    {
        return nativeSurface || (panelEditor && panelEditor->kind == EditorKind::busEq);
    };
    return backend;
}

// The panel is the console's own, so it lives here rather than on a hidden JUCE
// strip; each open builds a new window, as the one closing may still be going.
bool ConsoleView::openPanel (console::EditorRef editor)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    using console::EditorKind;
    closePanel();
    auto* const top = getTopLevelComponent();
    const auto parent = top != nullptr ? embedscale::nativeParentHandle (*top) : std::uintptr_t {};
    const bool sends = editor.kind == EditorKind::channelSends;
    const int count = sends ? Session::kNumTracks : Session::kNumBuses;
    if (parent == 0 || (! sends && editor.kind != EditorKind::busEq) || editor.index < 0 || editor.index >= count)
        return false;
    if (auto hook = EmbeddedModal::beforeModalShown()) hook();

    panelWindow = sends ? std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-aux-sends", "aux-sends", "AUX sends")
                        : std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-bus-eq", "bus-eq", "Bus EQ");
    panelWindow->setShellKeys (imgui::PanelShellKeys::dialog);
    // Raw `this`: this view owns the window, whose teardown drops these first.
    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.dismissed = [this, editor] { later ([this, editor] { editors.close (editor); }); };
    callbacks.closed = [this, editor]
    {
        panelEditor.reset();
        uncoverFor (editor);
    };
    callbacks.shortcut = [] (imgui::ShellShortcut shortcut) { dispatchShellShortcut (shortcut); };
    callbacks.geometry = [this]
    {
        if (panelWindow == nullptr) return imgui::DuskPanelWindow::Geometry {};
        const auto plate = panelWindow->plateSize();
        const auto g = placeChild (plate.width, plate.height, false);
        return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scaleFactor };
    };
    panelWindow->setCallbacks (std::move (callbacks));

    if (sends)
    {
        const int track = editor.index;
        imgui::AuxSendsActions actions;
        actions.send = [this, track] (int send, console::Gesture gesture, float db)
        {
            controller.submit (console::Command::setControlOf (
                console::Strip::channel, track, (AutomationParam) ((int) AutomationParam::AuxSend1 + send), gesture, db));
        };
        actions.rename = [this] (int lane, const std::string& name)
        {
            later ([this, lane, name] { sessionRef.auxLane (lane).name = name; });
        };
        panelWindow->setView (std::make_unique<imgui::AuxSendsView> (sessionRef, track, std::move (actions)));
    }
    else
    {
        imgui::BusEqActions actions;
        actions.set = [this] (const console::Parameter& parameter, float amount)
        {
            controller.submit (console::Command::setParameterOf (parameter, amount));
        };
        panelWindow->setView (std::make_unique<imgui::BusEqView> (sessionRef, editor.index, std::move (actions)));
    }

    coverFor (editor, panelWindow->dimAlpha());
    panelEditor = editor;
    const auto plate = panelWindow->plateSize();
    const auto g = placeChild (plate.width, plate.height, false);
    if (panelWindow->open (parent, { g.x, g.y, g.width, g.height, g.scaleFactor })) return true;
    panelEditor.reset();
    uncoverFor (editor);
    return false;
   #else
    (void) editor;
    return false;
   #endif
}

void ConsoleView::closePanel()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (panelWindow == nullptr) return;
    imgui::DuskPanelWindow::retire (std::move (panelWindow));
    if (const auto editor = std::exchange (panelEditor, std::nullopt)) uncoverFor (*editor);
   #endif
}

bool ConsoleView::panelOpen (console::EditorRef editor) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return panelWindow != nullptr && panelWindow->isOpen() && panelEditor == editor;
   #else
    (void) editor;
    return false;
   #endif
}

std::vector<int> ConsoleView::panelControlPointForScenario (const std::string& control) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* const shell = getTopLevelComponent();
    if (shell == nullptr || panelWindow == nullptr || ! panelWindow->isOpen()) return {};
    const auto at = panelWindow->controlAtForScenario (control);
    if (! at) return {};
    const auto plate = panelWindow->plateSize();
    const auto bounds = embedscale::centredChildBounds (*shell, plate.width, plate.height);
    return { bounds.getX() + (int) std::lround (at->x), bounds.getY() + (int) std::lround (at->y) };
   #else
    (void) control;
    return {};
   #endif
}

void ConsoleView::observeMeterFramesForScenario() const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (nativeSurface && surfaceHost != nullptr)
        surfaceHost->observeMeterFramesForScenario();
   #endif
}

console::ConsoleAccessibility* ConsoleView::consoleAccessibilityForScenario()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return nativeSurface && surfaceHost != nullptr ? surfaceHost->accessibilityForScenario() : nullptr;
   #else
    return nullptr;
   #endif
}

std::optional<console::ChannelLayout> ConsoleView::channelLayoutForScenario (int track) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return surfaceHost != nullptr ? surfaceHost->channelLayoutForScenario (track) : std::nullopt;
   #else
    (void) track;
    return std::nullopt;
   #endif
}

bool ConsoleView::accessibleActionForScenario (const std::string& id, const std::string& action)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return surfaceHost != nullptr && surfaceHost->accessibleActionForScenario (id, action);
   #else
    (void) id;
    (void) action;
    return false;
   #endif
}

console::EditorShell ConsoleView::makeEditorShell()
{
    console::EditorShell shell;
    shell.nativeParent = [this] { return nativeParent(); };
    shell.beforeModal = []
    {
        if (auto hook = EmbeddedModal::beforeModalShown()) hook();
    };
    shell.cover = [this] (console::EditorRef editor, float alpha) { coverFor (editor, alpha); };
    shell.uncover = [this] (console::EditorRef editor) { uncoverFor (editor); };
    shell.place = [this] (int width, int height) { return placeChild (width, height, true); };
    shell.placePanel = [this] (int width, int height) { return placeChild (width, height, false); };
    shell.shortcut = [] (imgui::ShellShortcut shortcut) { dispatchShellShortcut (shortcut); };
    shell.sfzLibraryView = [this] (int track)
    {
        auto* insert = insertHosting (track);
        return insert != nullptr ? insert->makeSfzLibraryView() : nullptr;
    };
    shell.returnFocus = [this] { restoreModalFocus(); };
    shell.alert = [] (const std::string& title, const std::string& message) { alerts::info (title, message); };
    return shell;
}

void ConsoleView::coverFor (console::EditorRef editor, float alpha)
{
    editorDim.reset();
    editorHider.restore();
    coveredFor.reset();
    auto* const top = getTopLevelComponent();
    if (top == nullptr) return;
    coveredFor = editor;
    editorDim = std::make_unique<DimOverlay> (alpha);
    editorDim->setBounds (top->getLocalBounds());
    editorDim->onClick = [this, editor] { editors.close (editor); };
    top->addAndMakeVisible (editorDim.get());
    editorHider.hideUnder (*top, { editorDim.get() }, PluginEditorHider::EveryEditorButConsole {});
}

void ConsoleView::uncoverFor (console::EditorRef editor)
{
    if (coveredFor != editor) return;
    coveredFor.reset();
    editorDim.reset();
    editorHider.restore();
    restoreModalFocus();
}

console::ChildGeometry ConsoleView::placeChild (int width, int height, bool fit)
{
    auto* const top = getTopLevelComponent();
    if (top == nullptr || width < 2 || height < 2) return {};
    const auto child = fit ? embedscale::fittedChildGeometry (*top, width, height)
                           : embedscale::pinnedChildGeometry (*top, width, height, embedscale::globalScale());
    if (editorDim != nullptr)
    {
        editorDim->setBounds (top->getLocalBounds());
        editorDim->setNativeChildArea (child.logical.expanded (1));
    }
    const auto& g = child.geometry;
    return { g.x, g.y, g.width, g.height, g.scale };
}

void ConsoleView::restoreModalFocus()
{
    if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
        target->grabKeyboardFocus();
}

void ConsoleView::later (std::function<void()> work)
{
    dusk::callAsync ([guard = std::weak_ptr<char> (alive), callback = std::move (work)]
    {
        if (! guard.expired()) callback();
    });
}

void ConsoleView::syncSurface()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (nativeSurface && surfaceHost != nullptr)
        surfaceHost->sync();
   #endif
}

// The darkest dim the shell has up over the console. Each one is the shell's own
// surface, which paints only around the console's opaque child.
float ConsoleView::coverOverConsole() const
{
    auto* top = getTopLevelComponent();
    if (top == nullptr) return 0.0f;
    const auto area = top->getLocalArea (this, getLocalBounds());
    float alpha = 0.0f;
    for (auto* child : top->getChildren())
        if (const auto* dim = dynamic_cast<const DimOverlay*> (child);
            dim != nullptr && dim->isVisible() && dim->getBounds().intersects (area))
            alpha = std::max (alpha, dim->alpha());
    return alpha;
}

// An editor's own dim reaches the console on the next tick; the console takes no
// input from the moment the editor is up.
float ConsoleView::consoleDim() const
{
    return editors.top() ? std::max (coverAlpha, kEditorDimAlpha) : coverAlpha;
}

void ConsoleView::closeForSessionReplace()
{
    editors.closeAll();
    dismissMenu();
}

void ConsoleView::dismissMenu()
{
    if (std::exchange (menuOpen, false))
        dismissContextMenu();
}

bool ConsoleView::coveredSinceBuilt() const
{
    const auto& stack = EmbeddedModal::activeModalStack();
    return std::any_of (builtUnder.begin(), builtUnder.end(), [&stack] (const auto& built)
    {
        return std::find (stack.begin(), stack.end(), built.first) != stack.end()
            && built.first->showGeneration() == built.second;
    });
}

bool ConsoleView::offerKey (const std::string& description, std::uint32_t character)
{
    if (nativeSurface && isShowing())
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (panelWindow != nullptr && panelWindow->offerShellKey (description, character)) return true;
       #endif
        if (surfaceHost != nullptr && surfaceHost->offerKey (description, character)) return true;
    }
    // The SFZ Manager can be open over another stage, so its keys do not wait on the console.
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return moduleEditors.offerKey (description, character);
   #else
    return false;
   #endif
}

std::uintptr_t ConsoleView::nativeParent() const
{
    auto* top = getTopLevelComponent();
    return top != nullptr ? embedscale::nativeParentHandle (*top) : std::uintptr_t {};
}

// One alert per parent until the console opens again, so the retries a resize makes
// on the same parent stay quiet.
void ConsoleView::consoleUnavailable()
{
    const auto handle = nativeParent();
    const auto parent = platform::describeEmbeddedParent (handle);
    std::fprintf (stderr, "[console] the console's window could not open, or closed by itself, on parent 0x%llx\n",
                  (unsigned long long) handle);
    if (failedParent == parent) return;
    failedParent = parent;
    later ([]
    {
        alerts::info ("Console unavailable",
                      "The console's window could not open. Dusk Studio tries again when you resize the window.");
    });
}

// A resize sends many geometry changes; a display that cannot carry the window
// gets one attempt a second, and the last change of a drag still gets one.
void ConsoleView::retryConsoleIfDue()
{
    static constexpr auto kRetryInterval = std::chrono::seconds (1);
    if (! retryPending) return;
    const auto now = std::chrono::steady_clock::now();
    if (now - lastRetry < kRetryInterval) return;
    retryPending = false;
    lastRetry = now;
    surfaceHost->retry();
}

bool ConsoleView::failConsoleOpensForScenario (int count)
{
    if (surfaceHost == nullptr) return false;
    surfaceHost->failOpensForScenario (count);
    return true;
}

int ConsoleView::consoleOpenAttemptsForScenario() const
{
    return surfaceHost != nullptr ? surfaceHost->openAttemptsForScenario() : 0;
}

void ConsoleView::closeTrackEditors (const TrackMovePlan& plan)
{
    controller.finishPassesBeforeTrackMove (plan);
    editors.closeForTrackMove (plan);
    dismissMenu();
    if (nativeSurface && surfaceHost != nullptr)
        surfaceHost->tracksMoving (plan);
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        if (plan.newToOld[(size_t) t] == t) continue;
        moduleEditors.dropTrack (t);
        if (auto* insert = insertHosting (t)) insert->closeEditorsForTrackMove();
    }
}

bool ConsoleView::followTrackMove (const TrackMovePlan& plan)
{
    const bool focusLost = rebuildTrackStrips (plan);
    controller.followTrackMove (plan);
    if (const int focused = model.focusedStrip(); focused >= 0 && focused < Session::kNumTracks)
        model.setFocusedStrip (plan.oldToNew[(size_t) focused]);
    repaint();
    return focusLost;
}

// A strip component holds its slot's PluginSlot, which a move hands to another
// slot along with the rest of the engine strip.
bool ConsoleView::rebuildTrackStrips (const TrackMovePlan& plan)
{
    bool focusLost = false;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        if (plan.newToOld[(size_t) t] == t) continue;
        auto& strip = strips[(size_t) t];
        if (strip != nullptr)
        {
            focusLost = focusLost || strip->hasKeyboardFocus (true);
            removeChildComponent (strip.get());
        }
        strip.reset();
        strip = makeStrip (t);
        addChildComponent (strip.get());
        strip->setCompactMode (model.timelineOrAutoCompact(), model.userCompact);
        strip->setMixingMode (model.mixing);
        if (stripFocusCb)
            strip->onTrackFocusRequested = [this] (int track) { focusStrip (track); };
    }
    updateBankVisibility();
    resized();
    return focusLost;
}

int ConsoleView::allTracksContentWidth() const
{
    // Width at which all 24 strips fit at the MINIMUM strip width with
    // buses + master at their MIN widths. Above this we drop banking
    // entirely and show every track at once. Using min (not ref) makes
    // "show all" trigger as aggressively as the layout allows
    // without violating the no-shrink-below-kMin rule.
    return consolelayout::allTracksContentWidth();
}

int ConsoleView::channelsThatFitForWidth (int componentWidth) noexcept
{
    // Available width MINUS the bus + master column (always anchored
    // right) and their inter-strip + section gaps. Divide by the
    // per-channel slot (strip + gap) to get the count.
    //
    return consolelayout::channelsThatFitForWidth (componentWidth);
}

int ConsoleView::channelsThatFit() const
{
    return channelsThatFitForWidth (getWidth());
}

int ConsoleView::numBanksForWidth (int componentWidth) noexcept
{
    return consolelayout::screenPageCountForWidth (componentWidth);
}

int ConsoleView::numBanks() const noexcept
{
    return numBanksForWidth (getWidth());
}

void ConsoleView::synchroniseBankStateForWidth (int componentWidth) noexcept
{
    model.bankState().resize (numBanksForWidth (componentWidth), channelsThatFitForWidth (componentWidth));
}

int ConsoleView::bankStride() const noexcept
{
    return channelsThatFit();
}

std::pair<int, int> ConsoleView::rangeForBankAtWidth (int bankIndex,
                                                        int componentWidth) noexcept
{
    return consolelayout::channelRangeForPage (bankIndex, componentWidth);
}

std::pair<int, int> ConsoleView::rangeForBank (int bankIndex) const noexcept
{
    return rangeForBankAtWidth (bankIndex, getWidth());
}

void ConsoleView::setBank (int bankIndex)
{
    controller.submit ({ console::Command::Kind::selectPage, bankIndex });
}

void ConsoleView::applyBankChange()
{
    updateBankVisibility();
    resized();

    // The MainComponent owns the bank-button row; ask the parent chain
    // to refresh its layout so the toggle states stay in sync.
    if (auto* parent = getParentComponent())
        parent->resized();
}

void ConsoleView::updateBankVisibility()
{
    const int stride = bankStride();
    for (int i = 0; i < Session::kNumTracks; ++i)
    {
        const int bank = (stride > 0) ? (i / stride) : 0;
        strips[(size_t) i]->setVisible (! nativeSurface && (model.showsAllTracks() || bank == model.page()));
    }
}

void ConsoleView::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xff121214));
}

void ConsoleView::resized()
{
    // Re-derives the page against the new width and queues any surface move it
    // implies for the poll tick. Publishes nothing itself - a drag-resize
    // storing mcu.bank here would swallow a Bank Left/Right press.
    model.setWidth (getWidth());
    synchroniseBankStateForWidth (getWidth());
    updateBankVisibility();

    // The native console scrolls rather than take its strips under their full face.
    const int layoutWidth = nativeSurface ? console::consoleContentWidth (getWidth()) : getWidth();
    const auto frames = console::layoutConsoleFrames ({ layoutWidth, getHeight(), model.page(), model.showsAllTracks() });
    for (int t = 0; t < Session::kNumTracks; ++t)
        if (const auto& r = frames.channel[(size_t) t]; frames.shown[(size_t) t])
            strips[(size_t) t]->setBounds (r.x, r.y, r.w, r.h);
    for (int b = 0; b < Session::kNumBuses; ++b)
    {
        const auto& r = frames.bus[(size_t) b];
        busStrips[(size_t) b]->setBounds (r.x, r.y, r.w, r.h);
    }
    masterStrip->setBounds (frames.master.x, frames.master.y, frames.master.w, frames.master.h);
    surfaceProxy.setBounds (getLocalBounds());
    if (surfaceHost != nullptr && ! surfaceHost->isOpen()) retryPending = true;

    // Auto-engage TIMELINE when the strip's vertical space is too short for
    // the fader (EQ + COMP eat fixed pixels), or when the strip width has
    // been pushed well below the kMin floor by the secondary scaling pass.
    // Recomputed every layout pass; fires only when the auto flag actually
    // changes so we don't thrash applyCompactState() (which calls
    // setCompactMode on every strip) each resize. Visibility of EQ/COMP
    // children is an internal detail of ChannelStripComponent.
    const bool wantAutoCompact = (frames.master.h < kAutoCompactStripHeight)
                              || (frames.channelWidth < kAutoCompactChannelWidth);
    if (model.autoCompact != wantAutoCompact)
    {
        model.autoCompact = wantAutoCompact;
        applyCompactState();
    }
    syncSurface();
}

void ConsoleView::setStripsCompactMode (bool compact)
{
    controller.submit ({ console::Command::Kind::setUserCompact, 0, compact });
}

void ConsoleView::applyCompactState()
{
    const bool compact = model.timelineOrAutoCompact();
    for (auto& strip : strips)
        if (strip != nullptr)
            strip->setCompactMode (compact, model.userCompact);
    // Bus + master strips collapse their EQ + COMP sections AND shrink
    // their VU meters when the tape TIMELINE consumes vertical room, so
    // the whole console reads as a single compact-state grammar across
    // channels / buses / master.
    for (auto& bus : busStrips)
        if (bus != nullptr)
        {
            bus->setCompactVu  (compact);
            bus->setCompactMode (compact);
        }
    if (masterStrip != nullptr)
    {
        masterStrip->setCompactVu  (compact);
        masterStrip->setCompactMode (compact);
    }
}

void ConsoleView::visibilityChanged()
{
    syncSurface();
    for (auto& strip : strips)
        if (strip != nullptr)
            strip->refreshForShowState();
    for (auto& bus : busStrips)
        if (bus != nullptr)
            bus->refreshForShowState();
    if (masterStrip != nullptr)
        masterStrip->refreshForShowState();
}

void ConsoleView::parentHierarchyChanged()
{
    syncSurface();
}

void ConsoleView::setStripsMixingMode (bool mixing)
{
    controller.submit ({ console::Command::Kind::setMixing, 0, mixing });
}

void ConsoleView::setOnStripFocusRequested (std::function<void (int)> cb)
{
    // Route every strip's focus request through focusStrip so a click updates
    // the focus ring the same way an arrow-key move does, then forward to the
    // external callback (which sets the A/S/X target selection).
    stripFocusCb = std::move (cb);
    for (auto& strip : strips)
        if (strip != nullptr)
            strip->onTrackFocusRequested = [this] (int t) { focusStrip (t); };
}

void ConsoleView::focusStrip (int track, bool select)
{
    controller.submit ({ console::Command::Kind::focusStrip, track, select });
}

void ConsoleView::moveFocus (int delta)
{
    controller.submit ({ console::Command::Kind::moveFocus, delta });
}

void ConsoleView::paintOverChildren (juce::Graphics& g)
{
    if (nativeSurface) return;
    const int focusedStrip = model.focusedStrip();
    if (focusedStrip < 0 || focusedStrip >= Session::kNumTracks) return;
    auto* strip = strips[(size_t) focusedStrip].get();
    if (strip == nullptr || ! strip->isVisible()) return;

    // Gold ring around the focused strip - the keyboard "I am here" signal.
    g.setColour (juce::Colour (0xffd0a050));
    g.drawRoundedRectangle (strip->getBounds().toFloat().reduced (1.0f), 4.0f, 2.0f);
}
} // namespace duskstudio
