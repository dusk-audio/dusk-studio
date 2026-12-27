#include "MasteringView.h"

#include "Alerts.h"
#include "FileBrowser.h"
#include "NativeEmbeddedParent.h"
#include "SaveTargetChecks.h"
#include "../engine/AudioEngine.h"
#include "../engine/BounceEngine.h"
#include "../engine/MasteringPlayer.h"
#include "../engine/audiofile/FileReader.h"
#include "../session/Session.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "imgui/DuskPanelWindow.h"
 #include "imgui/PanelCover.h"
 #include "mastering/MasterExport.h"
 #include "imgui/MasteringCompView.h"
 #include "imgui/MasteringEqView.h"
 #include "imgui/MasteringLimiterView.h"
 #include "imgui/MasteringPageView.h"
 #include "imgui/MasteringPhaseView.h"
 #include "a11y/AccessibilityBridge.h"
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <functional>
#include <system_error>
#include <utility>

namespace duskstudio
{
namespace ms = mastering;

// The session loader clamps the saved index without seeing the page's table; a preset
// added there without widening the clamp would silently drop it on reload.
static_assert (ms::kNumTargets == MasteringParams::kNumTargetPresets,
               "mastering::kTargets and MasteringParams::kNumTargetPresets must agree");

namespace
{
constexpr std::array<const char*, ms::kNumModules> kModuleTags {
    "mastering-eq", "mastering-comp", "mastering-limiter", "mastering-phase"
};

#if DUSKSTUDIO_HAS_NATIVE_UI
imgui::DuskPanelWindow::Geometry toWindowGeometry (const console::ChildGeometry& g)
{
    return { g.x, g.y, g.width, g.height, g.scaleFactor };
}
#endif

bool sameExtension (const std::filesystem::path& file, const std::string& extension)
{
    auto have = file.extension().u8string();
    if (have.size() != extension.size() + 1) return false;
    for (std::size_t i = 1; i < have.size(); ++i)
        if (std::tolower (static_cast<unsigned char> (have[i]))
            != std::tolower (static_cast<unsigned char> (extension[i - 1])))
            return false;
    return true;
}

bool isFile (const std::filesystem::path& path)
{
    std::error_code error;
    return std::filesystem::exists (path, error) && ! std::filesystem::is_directory (path, error);
}
} // namespace

struct MasteringView::Module
{
    ms::Module which;
    const char* className;
    const char* displayName;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    std::unique_ptr<imgui::DuskPanelWindow> window;
   #endif

    const char* tag() const noexcept { return kModuleTags[static_cast<std::size_t> (which)]; }
};

MasteringView::MasteringView (Session& s, AudioEngine& e, MasteringShell sh)
    : session (s), engine (e), shell (std::move (sh))
{
    const auto add = [this] (ms::Module which, const char* className, const char* displayName)
    {
        auto module = std::make_unique<Module>();
        module->which = which;
        module->className = className;
        module->displayName = displayName;
        modules.push_back (std::move (module));
    };
    add (ms::Module::eq, "dusk-studio-mastering-eq", "Mastering EQ");
   #if DUSKSTUDIO_HAS_DUSK_DSP
    add (ms::Module::comp, "dusk-studio-mastering-comp", "Mastering multiband compressor");
   #endif
    add (ms::Module::limiter, "dusk-studio-mastering-limiter", "Mastering limiter");
    add (ms::Module::phase, "dusk-studio-mastering-phase", "Mastering Phase");

    // The session's source is already in the player: every session switch loads it,
    // whether or not this page exists yet.
    followPlayer();
    updateLabels();
    phaseSourceGeneration = engine.getMasteringPlayer().getSourceGeneration();
    phaseAnalyzer.prepare (engine.getTimelineSampleRate(), session.mastering().phase.snapshot());
}

MasteringView::~MasteringView()
{
    stopTimer();
    alive.reset();
    loadedSession.reset();
    dropPageInput();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The windows reach back into this view through their callbacks and views, so they
    // go down while it is still whole.
    for (auto& module : modules)
        module->window.reset();
    exportPanel.reset();
    pageView = nullptr;
    page.reset();
   #endif
}

void MasteringView::later (std::function<void()> work)
{
    dusk::callAsync ([guard = std::weak_ptr<char> (alive), callback = std::move (work)]
    {
        if (! guard.expired()) callback();
    });
}

bool MasteringView::shown() const
{
    return shell.shown && shell.shown();
}

bool MasteringView::uncovered() const
{
    return shell.uncovered && shell.uncovered();
}

MasteringShell::Placement MasteringView::geometryFor (const ms::Rect& area) const
{
    return shell.geometry ? shell.geometry (area) : MasteringShell::Placement {};
}

ms::PageLayout MasteringView::currentLayout() const
{
    const auto size = shell.size ? shell.size() : std::array<int, 2> {};
    return ms::layoutPage (size[0], size[1]);
}

bool MasteringView::moduleWanted (int index, const ms::PageLayout& layout) const
{
    const auto& module = *modules[static_cast<std::size_t> (index)];
    const auto which = static_cast<int> (module.which);
    return ! layout.modules[static_cast<std::size_t> (which)].isEmpty() && (! layout.compact || compactModule == which);
}

void MasteringView::shellChanged()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The console is mapped immediately. Its siblings must be out of the
    // way before the deferred sync and the two event pumps needed to close.
    if (! shown())
    {
        for (auto& module : modules)
            if (module->window) module->window->setShown (false);
        if (page) page->setShown (false);
    }
   #endif
    scheduleSync();
    showStateChanged();
}

void MasteringView::showStateChanged()
{
    if (isTimerRunning() || ! shown()) return;
    // The first tick comes at once, off this call, which runs while the page is
    // still being shown.
    catchUpTick = true;
    startTimer (1);
    timerCount.set (true);
}

void MasteringView::scheduleSync()
{
    if (syncPending) return;
    syncPending = true;
    later ([this]
    {
        syncPending = false;
        sync();
    });
}

void MasteringView::sync()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    const auto size = shell.size ? shell.size() : std::array<int, 2> {};
    const auto placement = geometryFor ({ 0, 0, size[0], size[1] });
    shellParent = placement.parent;
    const auto layout = ms::layoutPage (size[0], size[1]);
    const bool laidOut = placement.parent != 0 && shown() && size[0] > 0 && size[1] > 0;
    uncoveredAtSync = uncovered();
    const bool pageWanted = laidOut && uncoveredAtSync;
    syncPage (placement, laidOut, pageWanted);
    if (exportPanel) exportPanel->setShown (pageWanted);

    for (std::size_t i = 0; i < modules.size(); ++i)
    {
        auto& module = *modules[i];
        const bool wanted = pageWanted && moduleWanted (static_cast<int> (i), layout);
        const auto& area = layout.modules[static_cast<std::size_t> (module.which)];

        if (! wanted)
        {
            if (module.window != nullptr && module.window->isOpen())
                module.window->close();
            continue;
        }
        if (module.window != nullptr && module.window->isOpen())
        {
            module.window->setGeometry (toWindowGeometry (geometryFor (area).bounds));
            if (! module.window->isShown()) module.window->setShown (true);
            continue;
        }

        module.window = std::make_unique<imgui::DuskPanelWindow> (module.className, module.tag(), module.displayName);
        module.window->setTakesKeyboardOnOpen (false);

        imgui::DuskPanelWindow::Callbacks callbacks;
        callbacks.shortcut = [this] (imgui::ShellShortcut shortcut)
        {
            if (shell.shortcut) shell.shortcut (shortcut);
        };
        // A close takes two ticks of the framework's pump and the window reads as open
        // for both of them, so a module that comes back inside that window would be
        // answered with a geometry change on a child about to be destroyed. Running the
        // sync once the close has landed is what puts the module back.
        callbacks.closed = [this, guard = std::weak_ptr<char> (alive)]
        {
            if (guard.expired()) return;
            scheduleSync();
            if (shell.panelClosed) shell.panelClosed();
        };
        callbacks.pressed = [this, window = module.window.get()]
        {
            closePanelLists (window);
            if (shell.pressed) shell.pressed();
        };
        // A page menu dims the modules with the page, and a press on one only closes it.
        callbacks.coverDim = [] { return imgui::PanelCover::darkest(); };
        callbacks.geometry = [this, which = module.which]
        {
            const auto now = currentLayout();
            return toWindowGeometry (geometryFor (now.modules[static_cast<std::size_t> (which)]).bounds);
        };
        module.window->setCallbacks (std::move (callbacks));

        auto& m = session.mastering();
        auto& chain = engine.getMasteringChain();
        switch (module.which)
        {
            case ms::Module::eq:
                module.window->setView (imgui::makeMasteringEqView (m, &chain));
                break;
            case ms::Module::comp:
               #if DUSKSTUDIO_HAS_DUSK_DSP
                module.window->setView (imgui::makeMasteringCompView (m, chain.getCompressor(), compPresetChoice));
               #endif
                break;
            case ms::Module::limiter:
                module.window->setView (imgui::makeMasteringLimiterView (m, chain.getLimiter()));
                break;
            case ms::Module::phase:
            {
                auto* audioEngine = &engine;
                module.window->setView (imgui::makeMasteringPhaseView (m.phase, phaseAnalyzer,
                    [audioEngine] { return audioEngine->getMasteringMonoMonitor(); },
                    [audioEngine] (bool mono) { audioEngine->setMasteringMonoMonitor (mono); }));
                break;
            }
        }

        if (! module.window->open (placement.parent, toWindowGeometry (geometryFor (area).bounds)))
            module.window.reset();
    }
   #endif
}

void MasteringView::syncPage (const MasteringShell::Placement& placement, bool laidOut, bool wanted)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // A surface over the page hides its window; leaving the stage closes it, so a
    // hidden page costs the idle desktop nothing.
    if (page != nullptr && page->isOpen())
    {
        if (pageClosing) return;
        if (! laidOut || placement.parent != pageParent)
        {
            pageClosing = true;
            page->close();
            return;
        }
        if (page->isShown() != wanted)
            page->setShown (wanted);
        if (wanted)
            page->setGeometry (toWindowGeometry (placement.bounds));
        return;
    }
    if (wanted && ! pageClosing)
        openPage (placement);
   #else
    (void) placement;
    (void) laidOut;
    (void) wanted;
   #endif
}

void MasteringView::openPage (const MasteringShell::Placement& placement)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    const auto pageRect = [this]
    {
        const auto size = shell.size ? shell.size() : std::array<int, 2> {};
        return ms::Rect { 0, 0, size[0], size[1] };
    };

    page = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-mastering", "mastering-page", "Mastering");
    page->setTakesKeyboardOnOpen (false);
    page->setKeepAtBottom (true);

    imgui::DuskPanelWindow::Callbacks callbacks;
    auto& bridge = page->accessibility();
    callbacks.geometry = [this, pageRect, &bridge]
    {
        const auto geometry = toWindowGeometry (geometryFor (pageRect()).bounds);
        bridge.setScaleFactor (geometry.scaleFactor);
        return geometry;
    };
    callbacks.closed = [this, guard = std::weak_ptr<char> (alive)]
    {
        if (guard.expired()) return;
        pageView = nullptr;
        publishedTree.clear();
        // A window that closed by itself is not reopened until the page next changes,
        // so one that cannot stay open does not cycle.
        if (std::exchange (pageClosing, false))
            scheduleSync();
        if (shell.panelClosed) shell.panelClosed();
    };
    callbacks.pressed = [this]
    {
        closePanelLists();
        if (shell.pressed) shell.pressed();
    };
    // The press that closes a page menu must not reach the page, or the picker under
    // it opens the menu again once the cover has gone.
    callbacks.coverDim = [] { return imgui::PanelCover::darkest(); };
    page->setCallbacks (std::move (callbacks));

    imgui::MasteringPageServices services;
    services.state = [this]
    {
        imgui::MasteringPageState state;
        const auto& player = engine.getMasteringPlayer();
        const auto& m = session.mastering();
        state.source = sourceLine;
        state.loaded = player.isLoaded();
        state.playing = player.isPlaying();
        state.playhead = player.getPlayhead();
        state.length = player.getLengthSamples();
        state.sampleRate = player.getSourceSampleRate();
        state.compGrDb = m.meterCompGrDb.load (std::memory_order_relaxed);
        state.limiterGrDb = m.meterLimiterGrDb.load (std::memory_order_relaxed);
        state.momentary = m.meterMomentaryLufs.load (std::memory_order_relaxed);
        state.shortTerm = m.meterShortTermLufs.load (std::memory_order_relaxed);
        state.integrated = m.meterIntegratedLufs.load (std::memory_order_relaxed);
        state.truePeak = m.meterTruePeakDb.load (std::memory_order_relaxed);
        state.target = ms::clampTarget (m.targetPresetIndex.load (std::memory_order_relaxed));
        state.compactModule = compactModule;
        state.waveform = waveformSnapshot;
        return state;
    };
    const auto afterClick = [this] (std::function<void()> action)
    {
        dusk::callAsync ([guard = std::weak_ptr<char> (loadedSession), action = std::move (action)]
        {
            if (! guard.expired()) action();
        });
    };
    services.load = [this, afterClick] { afterClick ([this] { doLoadPrompt(); }); };
    services.loadLatest = [this, afterClick] { afterClick ([this] { doLoadLatestMixdown(); }); };
    services.exportMaster = [this, afterClick] (float x, float y) { afterClick ([this, x, y] { doExport (x, y); }); };
    services.rewind = [this] { if (! engine.isRenderClaimed()) engine.getMasteringPlayer().setPlayhead (0); };
    services.play = [this] { if (! engine.isRenderClaimed()) engine.getMasteringPlayer().play(); };
    services.stop = [this] { if (! engine.isRenderClaimed()) engine.getMasteringPlayer().stop(); };
    services.resetLoudness = [this] { engine.getMasteringChain().resetLoudness(); };
    services.seek = [this] (std::int64_t frame)
    {
        if (! engine.isRenderClaimed()) engine.getMasteringPlayer().setPlayhead (frame);
    };
    services.setTarget = [this] (int target)
    {
        session.mastering().targetPresetIndex.store (ms::clampTarget (target), std::memory_order_relaxed);
        wakePage();
    };
    services.setCompactModule = [this] (int module)
    {
        compactModule = std::clamp (module, 0, ms::kNumModules - 1);
        wakePage();
        scheduleSync();
    };
    services.showMenu = [this] (dusk::MenuModel menu, float x, float y)
    {
        // The page's own place for the picker can be a pixel off this layout's at a UI
        // scale, and the timer watches this one.
        later ([this, pendingMenu = std::move (menu), x, y, anchorX = currentLayout().target.bounds.x]() mutable
        {
            if (! shell.showMenu) return;
            if (pendingMenu.presentation)
            {
                targetAnchorX = pendingTargetX = anchorX;
                targetMenu = std::move (pendingMenu);
                shell.showMenu (targetMenu, x, y);
            }
            else
                shell.showMenu (std::move (pendingMenu), x, y);
        });
    };
    services.passKeysOn = [this]
    {
        if (! shell.forwardKey) return;
        for (const auto& description : imgui::pressedShellKeys())
            shell.forwardKey (description);
    };
    services.coverDim = [] { return imgui::PanelCover::darkest(); };

    auto view = std::make_unique<imgui::MasteringPageView> (std::move (services));
    pageView = view.get();
    page->setView (std::move (view));

    bridge.setTitle ("Mastering");
    const auto generation = ++pageGeneration;
    bridge.setActionHandler ([this, generation, guard = std::weak_ptr<char> (alive)]
        (const std::string& id, std::uint64_t requested, a11y::Action action, double, const std::string&)
    {
        if (guard.expired() || pageView == nullptr) return a11y::ActionResult::blocked;
        if (requested != generation) return a11y::ActionResult::staleGeneration;
        return pageView->accessibleAction (id, action);
    });

    const auto geometry = toWindowGeometry (placement.bounds);
    pageParent = placement.parent;
    publishedTree.clear();
    if (! page->open (placement.parent, geometry))
    {
        pageView = nullptr;
        page.reset();
        return;
    }
    bridge.setScaleFactor (geometry.scaleFactor);
   #else
    (void) placement;
   #endif
}

void MasteringView::wakePage()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (page != nullptr && page->isOpen())
        page->wake();
   #endif
}

void MasteringView::publishAccessibility()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (pageView == nullptr || page == nullptr || ! page->isOpen() || pageClosing)
        return;
    auto nodes = pageView->accessibleNodes();
    std::string key;
    for (const auto& node : nodes)
    {
        char numbers[160];
        std::snprintf (numbers, sizeof (numbers), "|%.1f,%.1f,%.1f,%.1f|%d|", node.bounds.x, node.bounds.y,
                       node.bounds.width, node.bounds.height, node.enabled ? 1 : 0);
        key += node.id + "|" + node.label + "|" + node.valueText + numbers;
    }
    if (key == publishedTree)
        return;
    publishedTree = std::move (key);
    // A tree update can reach the bridge before the next geometry poll.
    const auto size = shell.size ? shell.size() : std::array<int, 2> {};
    auto& bridge = page->accessibility();
    bridge.setScaleFactor (geometryFor ({ 0, 0, size[0], size[1] }).bounds.scaleFactor);
    bridge.setTree (std::move (nodes), pageGeneration);
   #endif
}

int MasteringView::nativePanelsOpenForScenario() const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The modules sit on the page, so none counts before the page takes the pointer.
    if (! pageOpenForScenario() || ! page->takesPointerForScenario()) return 0;
    int open = 0;
    for (const auto& module : modules)
        if (module->window != nullptr && module->window->isOpen())
            ++open;
    return open;
   #else
    return -1;
   #endif
}

int MasteringView::nativePanelsExpectedForScenario()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    return 4;
   #elif DUSKSTUDIO_HAS_NATIVE_UI
    return 3;
   #else
    return -1;
   #endif
}

bool MasteringView::closePanelListsForScenario()
{
    if (! shown()) return false;
    closePanelLists();
    return true;
}

void MasteringView::closePanelLists (const imgui::DuskPanelWindow* pressed)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    for (auto& module : modules)
        if (module->window != nullptr && module->window.get() != pressed)
            module->window->closeLists();
   #else
    (void) pressed;
   #endif
}

void MasteringView::releaseMonoWithPhaseOff()
{
    if (! session.mastering().phase.enabled.load (std::memory_order_relaxed) && engine.getMasteringMonoMonitor())
        engine.setMasteringMonoMonitor (false);
}

void MasteringView::sessionReplaced()
{
    // A session that has PHASE off comes with Mono released, whether or not this page
    // shows: its timer rests while it is hidden.
    releaseMonoWithPhaseOff();
    compPresetChoice = 0;
    loadedSession = std::make_shared<char>();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // A session may open on another stage, out of reach of the export's Close button.
    if (exportPanel && ! exportPanel->hasUnfinishedRender()) exportPanel.reset();
    for (auto& module : modules)
        if (module->window != nullptr)
            module->window->sessionReplaced();
   #endif
    wakePage();
}

imgui::DuskPanelWindow* MasteringView::shownPanel (const std::string& panel) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! shown() || ! uncovered()) return nullptr;
    const auto layout = currentLayout();
    for (std::size_t i = 0; i < modules.size(); ++i)
        if (panel == modules[i]->tag())
        {
            auto* window = modules[i]->window.get();
            return window != nullptr && window->isOpen() && moduleWanted (static_cast<int> (i), layout) ? window
                                                                                                         : nullptr;
        }
   #else
    (void) panel;
   #endif
    return nullptr;
}

bool MasteringView::offerPanelKey (const std::string& description, std::uint32_t character)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    for (const auto* tag : kModuleTags)
        if (auto* window = shownPanel (tag); window != nullptr && window->offerShellKey (description, character))
            return true;
   #else
    (void) description;
    (void) character;
   #endif
    return false;
}

bool MasteringView::panelKeyForScenario (const std::string& description)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && ! defined (__APPLE__)
    for (const auto* tag : kModuleTags)
        if (auto* window = shownPanel (tag);
            window != nullptr && window->hasKeyboardForScenario() && window->capturesKeyboardForScenario())
            return window->inputForScenario (description);
   #else
    (void) description;
   #endif
    return false;
}

bool MasteringView::phaseCapturesKeyboardForScenario() const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    const auto* window = shownPanel ("mastering-phase");
    return window != nullptr && window->capturesKeyboardForScenario();
   #else
    return false;
   #endif
}

bool MasteringView::phaseHasKeyboardForScenario() const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    const auto* window = shownPanel ("mastering-phase");
    return window != nullptr && window->hasKeyboardForScenario();
   #else
    return false;
   #endif
}

bool MasteringView::phaseTypeForScenario (const std::string& text)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* window = shownPanel ("mastering-phase");
    return window != nullptr && window->typeForScenario (text);
   #else
    (void) text;
    return false;
   #endif
}

void MasteringView::resetPhasePanelForScenario()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    for (auto& module : modules)
        if (module->which == ms::Module::phase)
            module->window.reset();
    scheduleSync();
   #endif
}

bool MasteringView::compDoubleClickForScenario (const std::string& control)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* window = shownPanel ("mastering-comp");
    return window != nullptr && window->takesPointerForScenario() && window->doubleClickControlForScenario (control);
   #else
    (void) control;
    return false;
   #endif
}

bool MasteringView::panelPointerForScenario (const std::string& panel, const std::string& control, float position,
                                             bool pressed, int modifiers)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* window = shownPanel (panel);
    return window != nullptr && window->takesPointerForScenario()
        && window->pointerControlForScenario (control, position, pressed, modifiers);
   #else
    (void) panel;
    (void) control;
    (void) position;
    (void) pressed;
    (void) modifiers;
    return false;
   #endif
}

std::vector<int> MasteringView::panelAreaForScenario (const std::string& panel) const
{
    if (panel == "mastering-page")
    {
        const auto size = shell.size ? shell.size() : std::array<int, 2> {};
        return { 0, 0, size[0], size[1] };
    }
    const auto layout = currentLayout();
    for (std::size_t i = 0; i < kModuleTags.size(); ++i)
        if (panel == kModuleTags[i])
        {
            const auto& area = layout.modules[i];
            return { area.x, area.y, area.w, area.h };
        }
    return {};
}

bool MasteringView::panelCapturesKeyboardForScenario (const std::string& panel) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    const auto* window = shownPanel (panel);
    return window != nullptr && window->capturesKeyboardForScenario();
   #else
    (void) panel;
    return false;
   #endif
}

std::optional<std::array<float, 2>> MasteringView::controlForScenario (const std::string& panel,
                                                                       const std::string& control,
                                                                       float position) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    const auto* window = shownPanel (panel);
    if (window == nullptr || ! window->takesPointerForScenario()) return std::nullopt;
    const auto point = window->controlAtForScenario (control, position);
    if (! point) return std::nullopt;
    return std::array<float, 2> { point->x, point->y };
   #else
    (void) panel;
    (void) control;
    (void) position;
    return std::nullopt;
   #endif
}

bool MasteringView::compTypeForScenario (const std::string& text)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* window = shownPanel ("mastering-comp");
    return window != nullptr && window->typeForScenario (text);
   #else
    (void) text;
    return false;
   #endif
}

bool MasteringView::compCapturesKeyboardForScenario() const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    const auto* window = shownPanel ("mastering-comp");
    return window != nullptr && window->capturesKeyboardForScenario();
   #else
    return false;
   #endif
}

bool MasteringView::phasePointerForScenario (const std::string& control, float position, bool pressed, int modifiers)
{
    return panelPointerForScenario ("mastering-phase", control, position, pressed, modifiers);
}

bool MasteringView::pageOpenForScenario() const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return page != nullptr && page->isOpen() && ! pageClosing && page->isShown();
   #else
    return false;
   #endif
}

bool MasteringView::clickPageControlForScenario (const std::string& control)
{
    const auto& player = engine.getMasteringPlayer();
    if ((control == "play" && (! player.isLoaded() || player.isPlaying())) || (control == "stop" && ! player.isPlaying()))
        return false;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return queuePageInput ([this, control] { return page->clickControlForScenario (control); });
   #else
    (void) control;
    return false;
   #endif
}

bool MasteringView::pagePointerForScenario (const std::string& control, float position, bool pressed)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return queuePageInput ([this, control, position, pressed]
    {
        return page->pointerControlForScenario (control, position, pressed);
    });
   #else
    (void) control;
    (void) position;
    (void) pressed;
    return false;
   #endif
}

// The page window takes a click once it has drawn twice; input that arrives before
// then waits for it, in order.
bool MasteringView::queuePageInput (std::function<bool()> input)
{
    if (! shown() || ! uncovered()) return false;
    pendingPageInput.push_back (std::move (input));
   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::DuskPanelWindow::holdInputForScenario (1);
   #endif
    flushPageInput();
    return true;
}

void MasteringView::flushPageInput()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! shown() || ! uncovered())
    {
        dropPageInput();
        return;
    }
    while (! pendingPageInput.empty() && pageOpenForScenario() && page->takesPointerForScenario()
           && pendingPageInput.front()())
    {
        pendingPageInput.erase (pendingPageInput.begin());
        imgui::DuskPanelWindow::holdInputForScenario (-1);
    }
   #else
    pendingPageInput.clear();
   #endif
}

void MasteringView::dropPageInput()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::DuskPanelWindow::holdInputForScenario (-static_cast<int> (pendingPageInput.size()));
   #endif
    pendingPageInput.clear();
}

std::optional<std::array<float, 2>> MasteringView::pageControlForScenario (const std::string& control,
                                                                           float position) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! pageOpenForScenario()) return std::nullopt;
    const auto point = page->controlAtForScenario (control, position);
    if (! point) return std::nullopt;
    return std::array<float, 2> { point->x, point->y };
   #else
    (void) control;
    (void) position;
    return std::nullopt;
   #endif
}

std::string MasteringView::targetTextForScenario() const
{
    return ms::targetLabel (ms::clampTarget (session.mastering().targetPresetIndex.load (std::memory_order_relaxed)));
}

void MasteringView::restoreTargetForScenario (int index)
{
    session.mastering().targetPresetIndex.store (ms::clampTarget (index), std::memory_order_relaxed);
    wakePage();
}

std::string MasteringView::loudnessTextForScenario (bool peak) const
{
    const auto& m = session.mastering();
    return peak ? ms::truePeakText (m.meterTruePeakDb.load (std::memory_order_relaxed))
                : ms::loudnessText ("I", m.meterIntegratedLufs.load (std::memory_order_relaxed));
}

std::uint32_t MasteringView::loudnessColourForScenario (bool peak) const
{
    const auto& m = session.mastering();
    const int target = m.targetPresetIndex.load (std::memory_order_relaxed);
    return peak ? ms::truePeakCellColour (target, m.meterTruePeakDb.load (std::memory_order_relaxed))
                : ms::integratedCellColour (target, m.meterIntegratedLufs.load (std::memory_order_relaxed));
}

bool MasteringView::compactModuleShownForScenario() const
{
    return shown() && currentLayout().compact;
}

void MasteringView::restoreCompactModuleForScenario (int index)
{
    compactModule = std::clamp (index, 0, ms::kNumModules - 1);
    wakePage();
    scheduleSync();
}

std::vector<MasteringView::NativePanelCapture> MasteringView::captureNativePanels (const std::filesystem::path& dir)
{
    std::vector<NativePanelCapture> captures;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! shown() || ! uncovered()) return captures;
    const auto size = shell.size ? shell.size() : std::array<int, 2> {};
    // A shown window that is not open keeps its entry, so the figure is reported
    // incomplete rather than written without it.
    const auto ask = [&] (imgui::DuskPanelWindow* window, const ms::Rect& bounds, const char* name)
    {
        const auto file = dir / name;
        if (window != nullptr && window->isOpen())
            window->captureNextFrameTo (file.u8string());
        captures.push_back ({ bounds, file });
    };
    ask (page.get(), ms::Rect { 0, 0, size[0], size[1] }, "_mastering-page.ppm");
    const auto layout = currentLayout();
    for (std::size_t i = 0; i < modules.size(); ++i)
        if (moduleWanted (static_cast<int> (i), layout))
            ask (modules[i]->window.get(), layout.modules[static_cast<std::size_t> (modules[i]->which)],
                 (std::string ("_") + modules[i]->tag() + ".ppm").c_str());
   #else
    (void) dir;
   #endif
    return captures;
}

bool MasteringView::nativePanelsOpenForCapture() const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! shown() || ! uncovered()) return true;
    if (! pageOpenForScenario()) return false;
    const auto layout = currentLayout();
    for (std::size_t i = 0; i < modules.size(); ++i)
        if (moduleWanted (static_cast<int> (i), layout)
            && (modules[i]->window == nullptr || ! modules[i]->window->isOpen()))
            return false;
   #endif
    return true;
}

void MasteringView::updatePhaseAnalysis()
{
    auto& feed = engine.getMasteringChain().getPhaseFeed();
    const auto source = engine.getMasteringPlayer().getSourceGeneration();
    if (source != phaseSourceGeneration)
    {
        phaseSourceGeneration = source;
        feed.discardPending();
        phaseAnalyzer.markDiscontinuity();
        phaseAnalyzer.resetHeld();
        phaseStreamValid = false;
    }
    const double deviceRate = engine.getCurrentSampleRate();
    const bool active = shown() && engine.getStage() == AudioEngine::Stage::Mastering && ! exporting()
                        && deviceRate > 0.0 && session.mastering().phase.enabled.load (std::memory_order_relaxed);
    if (! active)
    {
        feed.discardPending();
        if (phaseActive) phaseAnalyzer.markDiscontinuity();
        phaseActive = phaseStreamValid = false;
        return;
    }
    if (! phaseActive)
    {
        feed.discardPending();
        phaseAnalyzer.markDiscontinuity();
        phaseStreamValid = false;
        phaseActive = true;
    }
    const auto settings = session.mastering().phase.snapshot();
    const auto configure = [&] (double rate)
    {
        // Exact compares: any change at all re-prepares the analyzer.
        const auto& report = phaseAnalyzer.report();
        if (! std::equal_to<double>() (report.sampleRate, rate) || report.settings.bands != settings.bands
            || ! std::equal_to<float>() (report.settings.q, settings.q)
            || ! std::equal_to<float>() (report.settings.averagingMs, settings.averagingMs))
            phaseAnalyzer.prepare (rate, settings);
    };
    int pending = feed.pendingSamples();
    if (pending == 0) configure (deviceRate);
    while (pending > 0)
    {
        const auto chunk = feed.read (phaseLeft.data(), phaseRight.data(),
                                      std::min (pending, static_cast<int> (phaseLeft.size())));
        if (chunk.samples == 0) break;
        pending -= chunk.samples;
        configure (chunk.sampleRate);
        if (! phaseStreamValid || phaseFeedGeneration != chunk.generation || phaseNextSequence != chunk.sequence)
            phaseAnalyzer.markDiscontinuity();
        phaseFeedGeneration = chunk.generation;
        phaseNextSequence = chunk.sequence + static_cast<std::uint64_t> (chunk.samples);
        phaseStreamValid = true;
        phaseAnalyzer.push (phaseLeft.data(), phaseRight.data(), chunk.samples);
    }
}

void MasteringView::timerCallback()
{
    if (! shown())
    {
        stopTimer();
        timerCount.set (false);
        return;
    }
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (uncoveredAtSync != uncovered()) scheduleSync();
    if (targetMenu.presentation)
    {
        const auto open = targetMenu.presentation->open.lock();
        if (! open || ! *open)
            targetMenu = {};
        else if (! syncPending && uncoveredAtSync && ! pageClosing)
        {
            // Wait for the right-aligned picker to stay put for a tick before
            // presenting the same list, so a resize drag does not open it per pixel.
            const auto target = currentLayout().target;
            const int x = target.bounds.x;
            if (target.shown && x != targetAnchorX && x == pendingTargetX)
            {
                targetAnchorX = x;
                shell.showMenu (targetMenu, static_cast<float> (x), static_cast<float> (target.bounds.bottom()));
            }
            pendingTargetX = x;
        }
    }
   #endif
    if (std::exchange (catchUpTick, false))
        startTimerHz (30);
    // The window losing the keyboard is the user leaving it, where a native child's own
    // focus is not: a window manager moves that on a press inside the child, and a
    // panel takes it when its list opens.
    const bool focused = (shell.windowFocused && shell.windowFocused())
                      || platform::keyboardFocusInNativeChild (shellParent);
    if (windowFocused && ! focused)
        closePanelLists();
    windowFocused = focused;
    // PHASE switched off in its panel takes Mono with it.
    releaseMonoWithPhaseOff();
    updatePhaseAnalysis();
    if (engine.getMasteringPlayer().getSourceGeneration() != labelSourceGeneration)
        updateLabels();
    followPlayer();
    waveformSnapshot = waveformSource.snapshot();
    publishAccessibility();
    flushPageInput();
}

void MasteringView::followPlayer()
{
    const auto& player = engine.getMasteringPlayer();
    const auto generation = player.getSourceGeneration();
    if (generation == shownSourceGeneration) return;
    shownSourceGeneration = generation;
    shownFile = player.getLoadedFile();
    waveformSource.setFile (shownFile);
    waveformSnapshot = waveformSource.snapshot();
    wakePage();
}

void MasteringView::updateLabels (const std::string& rejectedPick)
{
    const auto& player = engine.getMasteringPlayer();
    labelSourceGeneration = player.getSourceGeneration();
    const auto source = shell.source ? shell.source() : std::filesystem::path();
    sourceLine = ms::sourceText (rejectedPick, player.isLoaded(), player.getLoadedFile(), source.u8string());
    wakePage();
}

bool MasteringView::loadSessionSource (AudioEngine& engine, const std::filesystem::path& source)
{
    auto& player = engine.getMasteringPlayer();
    bool loaded = true;
    if (source.empty())
        player.unloadFile();
    else
        loaded = player.loadFile (source);
    engine.getMasteringChain().resetLoudness();
    return loaded;
}

bool MasteringView::loadFile (const std::filesystem::path& file)
{
    // Loading closes the current mix first, so a file that won't open is turned away
    // before that. Should the load still fail, the session keeps naming the file, as it
    // keeps a missing region's, and the page reports it.
    if (dusk::audio::FileReader::open (file) == nullptr)
    {
        updateLabels (file.u8string());
        return false;
    }
    if (shell.setSource) shell.setSource (file);
    const bool loaded = loadSessionSource (engine, shell.source ? shell.source() : file);
    followSource();
    return loaded;
}

void MasteringView::followSource()
{
    followPlayer();
    updateLabels();
}

void MasteringView::doLoadPrompt()
{
    const auto sessionDir = shell.sessionDirectory ? shell.sessionDirectory() : std::filesystem::path();
    const auto source = shell.source ? shell.source() : std::filesystem::path();
    auto startDir = source.parent_path();
    std::error_code error;
    if (startDir.empty() || ! std::filesystem::is_directory (startDir, error))
        startDir = sessionDir;

    filebrowser::choose ({ "Load mix to master", startDir, "*.wav;*.aiff;*.flac", filebrowser::Mode::Open, false },
                         [this, guard = std::weak_ptr<char> (loadedSession)] (const std::filesystem::path& chosen)
                         {
                             if (! guard.expired() && ! chosen.empty()) loadFile (chosen);
                         });
}

void MasteringView::doLoadLatestMixdown()
{
    // <sessionDir>/mixdown.wav is what the Mixing stage's Mixdown writes; bounce.wav,
    // the free-form bounce's default, stands in when there is none.
    const auto dir = shell.sessionDirectory ? shell.sessionDirectory() : std::filesystem::path();
    auto candidate = dir / "mixdown.wav";
    if (! isFile (candidate))
        candidate = dir / "bounce.wav";
    if (isFile (candidate))
    {
        loadFile (candidate);
        return;
    }
    sourceLine = ms::kNoMixdown;
    wakePage();
}

void MasteringView::doExport (float x, float y)
{
    if (! engine.getMasteringPlayer().isLoaded())
    {
        sourceLine = ms::kLoadBeforeExport;
        wakePage();
        return;
    }

    // Delivery presets: the session-rate archive WAV, the dithered CD WAV and MP3. The
    // one picked names the browser's default file and sets the render's rate and depth.
    dusk::MenuModel menu;
    menu.addHeader ("Export master as");
    const auto item = [this, &menu] (int preset, const char* text)
    {
        menu.addItem (preset, text, true, false, [this, preset, guard = std::weak_ptr<char> (loadedSession)]
        {
            if (! guard.expired()) openExportBrowser (preset);
        });
    };
    item (1, "WAV 24-bit \xe2\x80\x94 session rate");
    item (2, "WAV 16-bit 44.1 kHz \xe2\x80\x94 dithered (CD)");
   #if DUSKSTUDIO_HAS_LAME
    item (3, "MP3 320 kbps");
   #endif
    if (shell.showMenu) shell.showMenu (std::move (menu), x, y);
}

bool MasteringView::exporting() const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return exportPanel != nullptr;
   #else
    return false;
   #endif
}

bool MasteringView::clickExportForScenario (const std::string& label)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return exportPanel && exportPanel->clickForScenario (label);
   #else
    (void) label;
    return false;
   #endif
}

std::optional<std::array<float, 2>> MasteringView::exportControlForScenario (const std::string& label) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto at = exportPanel ? exportPanel->controlForScenario (label) : std::nullopt;
    if (! at) return std::nullopt;
    const auto area = exportArea();
    (*at)[0] += (float) area.x;
    (*at)[1] += (float) area.y;
    return at;
   #else
    (void) label;
    return std::nullopt;
   #endif
}

void MasteringView::dropExportForScenario()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! exportPanel) return;
    exportPanel.reset();
    wakePage();
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
ms::Rect MasteringView::exportArea() const
{
    const auto size = shell.size();
    const int width = std::min (size[0], imgui::RenderProgressView::kWidth);
    const int height = std::min (size[1], imgui::RenderProgressView::kHeight);
    return { (size[0] - width) / 2, (size[1] - height) / 2, width, height };
}
#endif

void MasteringView::beginExport (const RenderDestination& destination, int preset)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (exportPanel || ! shown()) return;
    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.geometry = [this] { return toWindowGeometry (geometryFor (exportArea()).bounds); };
    callbacks.shortcut = shell.shortcut;
    auto close = [this]
    {
        exportPanel.reset();
        wakePage();
    };
    auto copy = [this] (const std::string& path)
    {
        if (! page || ! page->copyText (path))
            later ([] { alerts::info ("Copy path", "The clipboard is unavailable."); });
    };
    exportPanel = std::make_unique<ms::MasterExport>();
    if (exportPanel->open (session, engine, destination, preset, shellParent, std::move (callbacks),
                           std::move (close), std::move (copy)))
        return;
    exportPanel.reset();
   #else
    (void) destination;
    (void) preset;
   #endif
    alerts::info ("Export master", "The progress window could not open. The export did not start.");
}

void MasteringView::openExportBrowser (int preset)
{
    const std::string extension = BounceEngine::masterExportPreset (preset).extension;
    const auto dir = shell.sessionDirectory ? shell.sessionDirectory() : std::filesystem::path();

    filebrowser::choose ({ "Export master", dir / ("master." + extension), "*." + extension,
                           filebrowser::Mode::Save, false },
        [this, preset, extension, guard = std::weak_ptr<char> (loadedSession)] (const std::filesystem::path& out)
        {
            if (guard.expired() || out.empty()) return;
            auto target = out;
            if (! sameExtension (target, extension))
                target.replace_extension (extension);
            const RenderDestination destination (target);

            // The render reads the mix while it writes the master, so replacing the mix
            // would destroy it; it is refused before anything asks.
            if (savecheck::isSameLocation (target, engine.getMasteringPlayer().getLoadedFile()))
            {
                alerts::info (savecheck::kLoadedMixTitle, savecheck::loadedMixMessage (target.filename().u8string()));
                return;
            }

            auto launch = [this, preset, destination, guard]
            {
                if (! guard.expired()) beginExport (destination, preset);
            };
            if (! destination.replaces)
            {
                launch();
                return;
            }
            alerts::confirm (savecheck::kReplaceFileTitle, savecheck::replaceFileMessage (target.filename().u8string()),
                             savecheck::kReplaceFileButton, launch, "Cancel", {}, /*destructive*/ true);
        });
}
} // namespace duskstudio
