#include "ConsoleView.h"

#include "Alerts.h"
#include "DimOverlay.h"
#include "DuskComboBox.h"
#include "DuskContextMenu.h"
#include "FileBrowser.h"
#include "MissingSoundfontFiles.h"
#include "NativeEditorEmbedScale.h"
#include "console/ConsoleMenus.h"
#include "console/StripLayout.h"
#include "../dsp/MasterTape.h"
#include "../engine/builtin/DafPlugin.h"
#include "../session/ParamEditAction.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "console/ChannelStripView.h"
 #include "console/ConsoleSurface.h"
 #include "imgui/AuxSendsView.h"
 #include "imgui/BusEqView.h"
 #include "imgui/DuskPanelWindow.h"
 #include "imgui/DuskTheme.h"
 #include "imgui/PanelCover.h"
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
 #include <DuskAccessBridge.hpp>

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
                                                          engineRef.getStrip (track).getPluginSlot(), engineRef);
    console::InsertHooks hooks;
    hooks.toggleUnitEditor = [this] (int t) { editors.toggle ({ console::EditorKind::channelUnit, t }); };
    hooks.closeUnitEditor = [this] (int t) { editors.close ({ console::EditorKind::channelUnit, t }); };
    hooks.unitEditorOpen = [this] (int t) { return editors.isOpen ({ console::EditorKind::channelUnit, t }); };
    hooks.openSoundfont = [this] (int t) { editors.open ({ console::EditorKind::soundfont, t }); };
    hooks.closeSoundfont = [this] (int t) { editors.close ({ console::EditorKind::soundfont, t }); };
    hooks.soundfontOpen = [this] (int t) { return editors.isOpen ({ console::EditorKind::soundfont, t }); };
    hooks.refreshSoundfont = [this] (int t)
    {
        const console::EditorRef editor { console::EditorKind::soundfont, t };
        if (! editors.isOpen (editor)) return;
        editors.close (editor);
        editors.open (editor);
    };
    hooks.openSfzLibrary = [this] (int t) { editors.open ({ console::EditorKind::sfzLibrary, t }); };
    hooks.closeSfzLibrary = [this] (int t) { editors.close ({ console::EditorKind::sfzLibrary, t }); };
    hooks.sfzLibraryOpen = [this] (int t) { return editors.isOpen ({ console::EditorKind::sfzLibrary, t }); };
    hooks.instrumentLoaded = [this] (int t) { ioPanel.adoptInstrumentDefaults (t); };
    hooks.openHardwareInsert = [this] (int t)
    {
        hardwareInsert.engage (t);
        editors.open ({ console::EditorKind::channelHardwareInsert, t });
    };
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
    }

    console::ConsoleHooks hooks;
    hooks.pageMoved = [this] { applyBankChange(); };
    hooks.focusMoved = [this] (int track, bool select)
    {
        repaint();
        if (select && stripFocusCb) stripFocusCb (track);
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
    hooks.needles.vcaInput = [this] (int track) -> std::optional<float>
    {
        auto* instance = channelCompressor (track);
        if (instance == nullptr || multiCompGetInputLevel == nullptr
            || engineRef.getChannelStrip (track).compressorRunWidth() == 0)
            return std::nullopt;
        return multiCompGetInputLevel (instance);
    };
   #endif
    {
        for (const auto* modal : EmbeddedModal::activeModalStack())
            builtUnder.emplace_back (modal, modal->showGeneration());
        addAndMakeVisible (surfaceProxy);
        surfaceProxy.getProperties().set (kConsoleSurfaceTag, true);
        surfaceProxy.onVisibilityChanged = [this]
        {
            syncSurface();
            showDialogs (surfaceUncovered());
        };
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
    controller.setHooks (std::move (hooks));
    // Fires on the message loop, after this constructor.
    controller.start();
}

ConsoleView::~ConsoleView()
{
    dismissMenu();
    controller.stop();
    // The strips go after the editors their hooks reach.
    for (auto& strip : strips)
        if (strip != nullptr) strip->setHooks ({});
}

console::ShellServices ConsoleView::makeShellServices()
{
    console::ShellServices shell;
    shell.geometry = [this] { return consoleGeometry(); };
    shell.nativeParent = [this] { return nativeParent(); };
    shell.wanted = [this]
    {
        return isShowing() && ! getLocalBounds().isEmpty() && surfaceUncovered();
    };
    shell.coverDim = [this] { return consoleDim(); };
    shell.coverJustPressed = [] { return DimOverlay::pressJustTaken(); };
    shell.forwardKey = [this] (const std::string& description) { forwardKeyToShell (description); };
    shell.returnFocus = [this] { returnFocusToShell(); };
    shell.tooltip = [this] (const std::string& text, float x, float y) { showShellTooltip (text, x, y); };
    // Closing the list puts back the surfaces it hid, which must not happen inside the console's frame.
    // A press on the console while an editor covers it is a press outside that editor. The editor's
    // dim may have closed it by then, so only the editor up at the press closes.
    shell.pressed = [this]
    {
        dusk::callAsync ([]
        {
            DuskComboBox::dismissOpenListForOutsidePress();
            dismissContextMenu();
        });
        if (moduleEditors.sidechainListOpen()) return;
        if (const auto covering = editors.top())
            later ([this, editor = *covering] { editors.pressOutside (editor); });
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
                                 if (! guard.expired())
                                 {
                                     menuOpen = false;
                                     coverAlpha = coverOverConsole();
                                 }
                             });
        });
    };
    shell.menuUp = [this] { return menuOpen || contextMenuOpen(); };
    shell.unavailable = [this] { consoleUnavailable(); };
    return shell;
}

console::StripServices ConsoleView::makeStripServices()
{
    console::StripServices services;
    services.residue = [this] (int track)
    {
        const auto* insert = insertHosting (track);
        auto shown = insert != nullptr ? insert->residue() : console::StripResidue {};
        // The Mixing stage shows no inputs.
        if (! model.mixing) shown.io = ioPanel.summary (track);
        return shown;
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
                case console::StripPress::io:    editors.toggle ({ console::EditorKind::channelInput, track }); break;
                case console::StripPress::arm:   stripActions.toggleArm (track); break;
                case console::StripPress::print: pressPrint (track); break;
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
    hooks.openInputSettings = [this] (int track) { editors.open ({ console::EditorKind::channelInput, track }); };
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
        return undo.perform (action.release());
    };
    return hooks;
}

bool ConsoleView::openHardwareInsertForScenario (int track)
{
    hardwareInsert.engage (track);
    return editors.open ({ console::EditorKind::channelHardwareInsert, track })
        && hardwareInsert.windowForScenario() != nullptr;
}

bool ConsoleView::openHardwareInsertForCapture (int track)
{
    hardwareInsert.keepEnabledForCapture (track);
    return editors.open ({ console::EditorKind::channelHardwareInsert, track })
        && hardwareInsert.windowForScenario() != nullptr;
}

void ConsoleView::closeHardwareInsertForCapture (int track)
{
    editors.close ({ console::EditorKind::channelHardwareInsert, track });
    hardwareInsert.restoreEnabledAfterCapture (track);
}

bool ConsoleView::openInputSettingsForScenario (int track, int mode)
{
    const console::EditorRef settings { console::EditorKind::channelInput, track };
    editors.close (settings);
    ioPanel.chooseMode (track, mode);
    return editors.open (settings) && ioPanel.windowForScenario() != nullptr;
}

std::optional<console::EditorRef> ConsoleView::dialogForScenario() const
{
    const auto top = editors.top();
    if (top.has_value() && console::isDialog (top->kind)) return top;
    return std::nullopt;
}

console::IoPanelHooks ConsoleView::makeIoPanelHooks()
{
    console::IoPanelHooks hooks;
    hooks.midiActivity = [this] (int track) { return model.channel (track).midiActivity; };
    hooks.unloadInsert = [this] (int track)
    {
        if (auto* insert = insertHosting (track)) insert->unloadInsert();
    };
    hooks.modeChanged = [this] (int track)
    {
        if (auto* insert = insertHosting (track)) insert->refreshInsert();
    };
    hooks.dismissed = [this] (int track)
    {
        editors.close ({ console::EditorKind::channelInput, track });
        ioPanel.close();
    };
    return hooks;
}

console::HardwareInsertHooks ConsoleView::makeHardwareInsertHooks()
{
    console::HardwareInsertHooks hooks;
    hooks.unloadInsert = [this] (int track)
    {
        if (auto* insert = insertHosting (track)) insert->unloadInsert();
    };
    hooks.insertChanged = [this] (int track)
    {
        if (auto* insert = insertHosting (track)) insert->refreshInsert();
    };
    // The panel may have closed under the service already, when its child went by itself.
    hooks.finished = [this] (int track)
    {
        editors.close ({ console::EditorKind::channelHardwareInsert, track });
        hardwareInsert.close();
    };
    return hooks;
}

console::FreezeHooks ConsoleView::makeFreezeHooks()
{
    console::FreezeHooks hooks;
    hooks.finished = [this] (int track)
    {
        editors.close ({ console::EditorKind::channelFreeze, track });
        freeze.close();
    };
    return hooks;
}

void ConsoleView::showDialogs (bool shown)
{
    ioPanel.setShown (shown);
    hardwareInsert.setShown (shown);
    freeze.setShown (shown);
}

bool ConsoleView::insertOpensUnit (int track) const
{
    const auto& strip = engineRef.getChannelStrip (track);
    return strip.isBuiltinLoaded() && ! strip.getPluginSlot().isLoaded() && ! strip.isNativeClapLoaded()
        && ! strip.isNativeLv2Loaded() && ! strip.isNativeVst3Loaded() && ! strip.isNativeAuLoaded()
        && ! strip.isNativeMultisampleLoaded();
}

void ConsoleView::pressPrint (int track, const std::vector<int>& withoutSoundfont)
{
    // Both look again after an answer: the transport can have started while the
    // question was up, and another soundfont can have gone offline.
    if (! freeze.pressPrint (track)
        || askAboutMissingSoundfontFiles (engineRef, sessionRef, track, alive, withoutSoundfont,
                                          [this, track] (std::vector<int> agreed) { pressPrint (track, agreed); }))
        return;
    editors.open ({ console::EditorKind::channelFreeze, track });
}

console::EditorBackend ConsoleView::makeEditorBackend()
{
    using console::EditorKind;
    console::EditorBackend backend;
    backend.isOpen = [this] (console::EditorRef e)
    {
        if (e.kind == EditorKind::channelGate || e.kind == EditorKind::channelSends
            || e.kind == EditorKind::soundfont || e.kind == EditorKind::busEq)
            return panelOpen (e);
        if (e.kind == EditorKind::channelInput) return ioPanel.isOpen (e.index);
        if (e.kind == EditorKind::channelHardwareInsert) return hardwareInsert.isOpen (e.index);
        if (e.kind == EditorKind::channelFreeze) return freeze.isOpen (e.index);
        return console::ModuleEditors::handles (e.kind) && moduleEditors.isOpen (e);
    };
    backend.open = [this, isOpen = backend.isOpen] (console::EditorRef e)
    {
        switch (e.kind)
        {
            case EditorKind::channelEq:
            case EditorKind::channelComp:
            case EditorKind::channelUnit:
            case EditorKind::sfzLibrary:
            case EditorKind::busComp:
            case EditorKind::masterEq:
            case EditorKind::masterComp:
            case EditorKind::masterTape:  moduleEditors.open (e); break;
            case EditorKind::channelGate:
            case EditorKind::channelSends:
            case EditorKind::soundfont:
            case EditorKind::busEq: openPanel (e); break;
            // A dialog opened from under a modal, as from an alert's button, waits for the modal to go.
            case EditorKind::channelInput:
                if (ioPanel.open (e.index)) ioPanel.setShown (surfaceUncovered());
                break;
            case EditorKind::channelHardwareInsert:
                if (hardwareInsert.open (e.index)) hardwareInsert.setShown (surfaceUncovered());
                break;
            case EditorKind::channelFreeze:
                if (freeze.open (e.index)) freeze.setShown (surfaceUncovered());
                break;
        }
        return isOpen (e);
    };
    backend.close = [this] (console::EditorRef e)
    {
        switch (e.kind)
        {
            case EditorKind::channelEq:
            case EditorKind::channelComp:
            case EditorKind::channelUnit:
            case EditorKind::sfzLibrary:
            case EditorKind::busComp:
            case EditorKind::masterEq:
            case EditorKind::masterComp:
            case EditorKind::masterTape:  moduleEditors.close (e); break;
            case EditorKind::channelGate:
            case EditorKind::channelSends:
            case EditorKind::soundfont:
            case EditorKind::busEq: if (panelOpen (e)) closePanel(); break;
            case EditorKind::channelInput: ioPanel.close(); break;
            case EditorKind::channelHardwareInsert: hardwareInsert.close(); break;
            case EditorKind::channelFreeze: freeze.close(); break;
        }
    };
    // The hardware insert's Escape is its Cancel.
    backend.cancel = [this, close = backend.close] (console::EditorRef e)
    {
        if (e.kind == EditorKind::channelHardwareInsert) hardwareInsert.cancel();
        else close (e);
    };
    backend.busEqNative = [] { return true; };
    return backend;
}

// The panel is the console's own, so it lives here rather than on a hidden JUCE
// strip; each open builds a new window, as the one closing may still be going.
bool ConsoleView::openPanel (console::EditorRef editor)
{
    using console::EditorKind;
    closePanel();
    auto* const top = getTopLevelComponent();
    const auto parent = top != nullptr ? embedscale::nativeParentHandle (*top) : std::uintptr_t {};
    const bool gate = editor.kind == EditorKind::channelGate;
    const bool sends = editor.kind == EditorKind::channelSends;
    const bool soundfont = editor.kind == EditorKind::soundfont;
    const int count = gate || sends || soundfont ? Session::kNumTracks : Session::kNumBuses;
    if (parent == 0 || (! gate && ! sends && ! soundfont && editor.kind != EditorKind::busEq)
        || editor.index < 0 || editor.index >= count)
        return false;
    if (auto hook = EmbeddedModal::beforeModalShown()) hook();

    if (gate)
        panelWindow = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-gate-editor", "gate-editor", "Noise Gate");
    else if (soundfont)
        panelWindow = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-soundfont", "soundfont-editor", "Soundfont");
    else if (sends)
        panelWindow = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-aux-sends", "aux-sends", "AUX sends");
    else
        panelWindow = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-bus-eq", "bus-eq", "Bus EQ");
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
    callbacks.geometry = [this, soundfont]
    {
        if (panelWindow == nullptr) return imgui::DuskPanelWindow::Geometry {};
        const auto plate = panelWindow->plateSize();
        const auto g = placeChild (plate.width, plate.height, soundfont);
        return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scaleFactor };
    };
    panelWindow->setCallbacks (std::move (callbacks));

    if (gate)
        panelWindow->setView (console::makeGateEditor (sessionRef, controller, editor.index));
    else if (soundfont)
    {
        auto* insert = insertHosting (editor.index);
        auto view = insert != nullptr ? insert->makeSoundfontView ([this, editor] (auto picked)
        {
            later ([this, editor, picked = std::move (picked)]
            {
                if (! panelOpen (editor)) return;
                const auto reveal = [this, editor, guard = std::weak_ptr<char> (alive)]
                {
                    if (guard.expired() || ! panelOpen (editor) || panelWindow->isShown())
                        return false;
                    return panelWindow->setShown (true);
                };
                // The shared file browser paints in the shell, under a DAF child.
                panelWindow->setShown (false);
                editors.keepUnderList (editor);
                const bool shown = filebrowser::choose ({ "Load soundfont (.sfz / .sf2 / .bank.xml)", {},
                                                          "*.sfz;*.sf2;*.bank.xml" },
                    [picked, reveal] (const std::filesystem::path& path)
                    {
                        if (reveal()) picked (path);
                    });
                editors.keepUnderList (std::nullopt);
                if (! shown) reveal();
            });
        }) : nullptr;
        if (view == nullptr)
        {
            panelWindow.reset();
            return false;
        }
        panelWindow->setView (std::move (view));
    }
    else if (sends)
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
    const auto g = placeChild (plate.width, plate.height, soundfont);
    if (panelWindow->open (parent, { g.x, g.y, g.width, g.height, g.scaleFactor })) return true;
    panelEditor.reset();
    uncoverFor (editor);
    return false;
}

void ConsoleView::closePanel()
{
    if (panelWindow == nullptr) return;
    imgui::DuskPanelWindow::retire (std::move (panelWindow));
    if (const auto editor = std::exchange (panelEditor, std::nullopt)) uncoverFor (*editor);
}

bool ConsoleView::panelOpen (console::EditorRef editor) const
{
    return panelWindow != nullptr && panelWindow->isOpen() && panelEditor == editor;
}

std::vector<int> ConsoleView::panelControlPointForScenario (const std::string& control) const
{
    auto* const shell = getTopLevelComponent();
    if (shell == nullptr || panelWindow == nullptr || ! panelWindow->isOpen()) return {};
    const auto at = panelWindow->controlAtForScenario (control);
    if (! at) return {};
    const auto plate = panelWindow->plateSize();
    const auto bounds = embedscale::centredChildBounds (*shell, plate.width, plate.height);
    return { bounds.getX() + (int) std::lround (at->x), bounds.getY() + (int) std::lround (at->y) };
}

void ConsoleView::observeMeterFramesForScenario() const
{
    if (surfaceHost != nullptr)
        surfaceHost->observeMeterFramesForScenario();
}

console::ConsoleAccessibility* ConsoleView::consoleAccessibilityForScenario()
{
    return surfaceHost != nullptr ? surfaceHost->accessibilityForScenario() : nullptr;
}

std::optional<console::ChannelLayout> ConsoleView::channelLayoutForScenario (int track) const
{
    return surfaceHost != nullptr ? surfaceHost->channelLayoutForScenario (track) : std::nullopt;
}

bool ConsoleView::accessibleActionForScenario (const std::string& id, const std::string& action)
{
    return surfaceHost != nullptr && surfaceHost->accessibleActionForScenario (id, action);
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
    shell.place = [this] (int width, int height)
    {
        auto child = placeChild (width, height, true);
        // The fallback popup hides the console, but the compressor owns a separate
        // child above it. Keep that child alive outside the parent until dismissal.
        if (moduleEditors.sidechainListOpen() && ! surfaceUncovered())
            child.x = -static_cast<int> (child.width);
        return child;
    };
    shell.placePanel = [this] (int width, int height) { return placeChild (width, height, false); };
    shell.consoleGeometry = [this] { return consoleGeometry(); };
    shell.dropList = [this] (dusk::MenuModel menu, int x, int boxTop, int boxBottom, std::function<void (int)> picked)
    {
        showContextMenu (std::move (menu), *this, x, boxBottom + 2, std::move (picked), boxTop - 2);
    };
    shell.dropListOver = [this] (console::EditorRef editor, dusk::MenuModel menu, int x, int boxTop, int boxBottom,
                                 std::function<void (int)> picked)
    {
        editors.keepUnderList (editor);
        showContextMenu (std::move (menu), *this, x, boxBottom + 2, std::move (picked), boxTop - 2);
        editors.keepUnderList (std::nullopt);
    };
    shell.closeList = [this] { dismissContextMenuFrom (*this); };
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
    editorDim->onClick = [this, editor] { if (! moduleEditors.sidechainListOpen()) editors.pressOutside (editor); };
    top->addAndMakeVisible (editorDim.get());
    coverAlpha = coverOverConsole();
    editorHider.hideUnder (*top, { editorDim.get() }, PluginEditorHider::EveryEditorButConsole {});
}

void ConsoleView::uncoverFor (console::EditorRef editor)
{
    if (coveredFor != editor) return;
    coveredFor.reset();
    editorDim.reset();
    coverAlpha = coverOverConsole();
    editorHider.restore();
    restoreModalFocus();
}

console::ChildGeometry ConsoleView::consoleGeometry() const
{
    auto* top = getTopLevelComponent();
    if (top == nullptr) return console::ChildGeometry {};
    const auto g = embedscale::childGeometryFor (*top, top->getLocalArea (this, getLocalBounds()));
    return console::ChildGeometry { g.x, g.y, g.width, g.height, g.scale };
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

bool ConsoleView::keysReachShell() const
{
    return editorHider.isOnlyActiveSurface() || NativeChildHost::keysReachShell();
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
    if (surfaceHost != nullptr)
        surfaceHost->sync();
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

// Re-checks live overlays while coverAlpha is non-zero so closing a menu or
// modal frees console input immediately instead of waiting for the 30 Hz tick.
float ConsoleView::consoleDim() const
{
    const float cover = coverAlpha > 0.0f ? coverOverConsole() : coverAlpha;
    return editors.top() ? std::max (cover, kEditorDimAlpha) : cover;
}

float ConsoleView::consoleCoverForScenario() const
{
    return std::max (consoleDim(), imgui::PanelCover::darkest());
}

void ConsoleView::closeForSessionReplace()
{
    editors.closeAll();
    dismissMenu();
}

// Every menu and list the console, its editors and its dialogs open goes through
// showContextMenu over this view, and their rows reach its controller and strips.
void ConsoleView::dismissMenu()
{
    menuOpen = false;
    dismissContextMenuFrom (*this);
}

bool ConsoleView::surfaceUncovered() const
{
    return surfaceProxy.isVisible() && ! coveredSinceBuilt();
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
    if (isShowing())
    {
        if (panelWindow != nullptr && panelWindow->offerShellKey (description, character)) return true;
        if (surfaceHost != nullptr && surfaceHost->offerKey (description, character)) return true;
    }
    // The SFZ Manager and the dialogs can be open over another stage, so their keys do
    // not wait on the console.
    return ioPanel.offerKey (description, character) || hardwareInsert.offerKey (description, character)
        || freeze.offerKey (description, character) || moduleEditors.offerKey (description, character);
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
    if (surfaceHost != nullptr)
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
    ioPanel.resolvePorts();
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
    }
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
    resized();

    // The MainComponent owns the bank-button row; ask the parent chain
    // to refresh its layout so the toggle states stay in sync.
    if (auto* parent = getParentComponent())
        parent->resized();
}

void ConsoleView::paint (juce::Graphics& g)
{
    // Seen while a dialog has the console's native child hidden.
    g.fillAll (juce::Colour (imgui::opaqueArgb (imgui::consolePalette().consoleBack)));
}

void ConsoleView::resized()
{
    // Re-derives the page against the new width and queues any surface move it
    // implies for the poll tick. Publishes nothing itself - a drag-resize
    // storing mcu.bank here would swallow a Bank Left/Right press.
    model.setWidth (getWidth());
    synchroniseBankStateForWidth (getWidth());

    // The native console scrolls rather than take its strips under their full face.
    const int layoutWidth = console::consoleContentWidth (getWidth());
    const auto frames = console::layoutConsoleFrames ({ layoutWidth, getHeight(), model.page(), model.showsAllTracks() });
    surfaceProxy.setBounds (getLocalBounds());
    if (surfaceHost != nullptr && ! surfaceHost->isOpen()) retryPending = true;

    // Auto-engage TIMELINE when the strip's vertical space is too short for
    // the fader (GATE, EQ and COMP eat fixed pixels), or when the strip width has
    // been pushed well below the kMin floor by the secondary scaling pass.
    // Recomputed every layout pass.
    const bool wantAutoCompact = (frames.master.h < kAutoCompactStripHeight + console::kGateSectionHeight + console::kGateSectionGap)
                              || (frames.channelWidth < kAutoCompactChannelWidth);
    model.autoCompact = wantAutoCompact;
    syncSurface();
}

void ConsoleView::setStripsCompactMode (bool compact)
{
    controller.submit ({ console::Command::Kind::setUserCompact, 0, compact });
}

void ConsoleView::visibilityChanged()
{
    syncSurface();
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
    // A focus change that selects forwards to the external callback, which sets
    // the A/S/X target selection.
    stripFocusCb = std::move (cb);
}

void ConsoleView::focusStrip (int track, bool select)
{
    controller.submit ({ console::Command::Kind::focusStrip, track, select });
}

void ConsoleView::moveFocus (int delta)
{
    controller.submit ({ console::Command::Kind::moveFocus, delta });
}
} // namespace duskstudio
