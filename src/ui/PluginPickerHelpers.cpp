#include "PluginPickerHelpers.h"
#include "DuskFileBrowser.h"
#include "EmbeddedModal.h"
#include "PluginScanModal.h"
#include "../engine/PluginManager.h"
#include "../engine/PluginScanMessage.h"
#include "../engine/PluginSlot.h"
#include "../engine/builtin/BuiltinScanRows.h"
#include "../foundation/Fs.h"
#include "../foundation/MessageThread.h"
#include <algorithm>
#include <memory>
#if DUSKSTUDIO_HAS_MULTISAMPLE
 #include "../engine/multisample/AriaBank.h"
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
 #include "../engine/NativeScanRows.h"
#endif
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "imgui/PluginPickerView.h"
#endif

namespace duskstudio::pluginpicker
{
namespace
{
// One picker modal at a time, app-wide. EmbeddedModal::close() is
// idempotent so re-entering show() across different parents is safe;
// callers don't need to track instance lifetime.
EmbeddedModal& sharedPickerModal()
{
    static EmbeddedModal m;
    return m;
}

// Separate static modal so alerts can stack OVER the picker modal
// without one clobbering the other.
EmbeddedModal& sharedAlertModal()
{
    static EmbeddedModal m;
    return m;
}

// Dedicated chooser modal so the three-button "Hardware / Soundfont /
// Plugin" picker can close itself BEFORE the next step opens its own
// modal (which may be the shared picker modal). Stacking on the same
// static instance would race.
EmbeddedModal& sharedChooserModal()
{
    static EmbeddedModal m;
    return m;
}

// Dusk-styled message panel - title row, multiline message, single OK
// button. Replaces juce::AlertWindow for the picker's scan-complete /
// load-failure feedback so we don't drop another native popup onto the
// XWayland-flaky stack.
class DuskAlertPanel final : public juce::Component
{
public:
    DuskAlertPanel (juce::String title, juce::String message)
        : titleStr (std::move (title)),
          messageStr (message.isEmpty() ? juce::String ("Unknown error") : std::move (message))
    {
        // The panel paints its own title and body, so without these a screen
        // reader - and anything else reading the component tree - finds an
        // untitled box where the picker's alerts are.
        setTitle (titleStr);
        setDescription (messageStr);
        setOpaque (true);
        okBtn.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xff262630));
        okBtn.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff5a4880));
        okBtn.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xffd0d0d4));
        okBtn.setColour (juce::TextButton::textColourOnId,   juce::Colours::white);
        okBtn.onClick = [this] { if (onOK) onOK(); };
        addAndMakeVisible (okBtn);
        setSize (460, 220);
        setWantsKeyboardFocus (true);
    }

    std::function<void()> onOK;

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff1a1a22));
        auto r = getLocalBounds().reduced (20);

        g.setColour (juce::Colours::white);
        g.setFont (juce::Font (juce::FontOptions (15.0f, juce::Font::bold)));
        g.drawText (titleStr, r.removeFromTop (24),
                     juce::Justification::topLeft, false);
        r.removeFromTop (10);

        g.setColour (juce::Colour (0xffd0d0d4));
        g.setFont (juce::Font (juce::FontOptions (12.5f)));
        // Reserve the bottom strip for the OK button; everything above
        // is message body. drawFittedText wraps at the body width.
        auto body = r.withTrimmedBottom (kButtonStripH + 8);
        g.drawFittedText (messageStr, body, juce::Justification::topLeft, 6);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (20);
        auto buttonRow = r.removeFromBottom (kButtonStripH);
        okBtn.setBounds (buttonRow.removeFromRight (100));
    }

    bool keyPressed (const juce::KeyPress& k) override
    {
        if (k == juce::KeyPress::escapeKey || k == juce::KeyPress::returnKey)
        {
            if (onOK) onOK();
            return true;
        }
        return false;
    }

private:
    static constexpr int kButtonStripH = 32;
    juce::String titleStr;
    juce::String messageStr;
    juce::TextButton okBtn { "OK" };
};

void showDuskAlert (juce::Component& parent,
                     juce::String title,
                     juce::String message,
                     std::function<void()> onDismiss = {})
{
    auto panel = std::make_unique<DuskAlertPanel> (std::move (title),
                                                     std::move (message));
    // CONTRACT: onDismiss fires exactly once per show. Two paths exist -
    // panel.onOK (button click) and show()'s onDismiss (dim-click / Esc).
    // These are mutually exclusive ONLY because EmbeddedModal::close()
    // does NOT invoke userOnDismiss; it just tears down the dim /
    // backdrop / body. If EmbeddedModal::close() is ever changed to fire
    // userOnDismiss for symmetry, this helper will silently double-fire
    // onDismiss and any downstream chained callback (e.g. picker reopen)
    // will run twice. Audit both lambdas if you touch EmbeddedModal.
    panel->onOK = [onDismiss]() mutable
    {
        sharedAlertModal().close();
        if (onDismiss) onDismiss();
    };
    sharedAlertModal().show (parent, std::move (panel),
                                /*onDismiss*/ [onDismiss]() mutable
                                {
                                    sharedAlertModal().close();
                                    if (onDismiss) onDismiss();
                                });
}

// Fallback for callsites that pass no parent component. First tries to
// route through the active top-level's content via showDuskAlert
// (eliminates the X11/Wayland stacking-context bugs native popups
// have on Linux); only falls through to the logger if no top-level
// is available, which is a "shouldn't happen in normal use" state.
// No more native juce::AlertWindow on this path.
void showLoadFailureAlertFallback (const juce::String& message)
{
    const auto msg = message.isEmpty() ? juce::String ("Unknown error") : message;
    if (auto* tlw = juce::TopLevelWindow::getActiveTopLevelWindow())
        if (auto* dw = dynamic_cast<juce::DocumentWindow*> (tlw))
            if (auto* content = dw->getContentComponent())
            {
                showDuskAlert (*content, "Plugin load failed", msg);
                return;
            }
    juce::Logger::writeToLog ("[Dusk Studio/PluginPicker] Plugin load failed: " + msg);
    std::fprintf (stderr,
                  "[Dusk Studio/PluginPicker] Plugin load failed (no parent): %s\n",
                  msg.toRawUTF8());
}
} // namespace

namespace
{
EmbeddedModal& pluginScanModal() { static EmbeddedModal m; return m; }
std::size_t& pluginScanGeneration() { static std::size_t generation = 0; return generation; }
}

void closeForShutdown()
{
    ++pluginScanGeneration();
    pluginScanModal().closeAndDeleteBodyNow();
    closePicker();
}

void runScanModal (PluginManager& manager, juce::Component* parent,
                    std::function<void()> onAlertDismiss)
{
    // Resolve a host to mount the in-window progress modal over: the caller's
    // parent, else the active top-level's content component.
    juce::Component* host = parent;
    if (host == nullptr)
        if (auto* tlw = juce::TopLevelWindow::getActiveTopLevelWindow())
            if (auto* dw = dynamic_cast<juce::DocumentWindow*> (tlw))
                host = dw->getContentComponent();

    if (host == nullptr)
    {
        // No window to host progress UI (shouldn't happen on a message-thread
        // entry). Fall back to a blocking scan so the cache still populates,
        // then fire the follow-up directly.
        const int added = manager.scanInstalledPlugins();
        std::fprintf (stderr,
                      "[Dusk Studio/PluginPicker] Plugin scan complete (no host): added %d\n",
                      added);
        if (onAlertDismiss) onAlertDismiss();
        return;
    }

    // Async scan on a worker thread behind a live progress modal, so a cold
    // scan no longer freezes the UI. The modal closes itself when the scan
    // finishes; a completion alert then carries the reopen-picker follow-up.
    auto& modal = pluginScanModal();
    const auto generation = ++pluginScanGeneration();
    juce::Component::SafePointer<juce::Component> safeHost (host);

    auto body = std::make_unique<PluginScanModal> (manager,
        [&modal, &manager, safeHost, generation, onAlertDismiss = std::move (onAlertDismiss)]
        (int added, bool cancelled) mutable
        {
            if (generation != pluginScanGeneration()) return;
            auto* h = safeHost.getComponent();
            modal.close();
            if (h == nullptr) return;

            auto message = juce::String::formatted (
                "Added %d plugin%s to the picker. (Total known: %d)",
                added, added == 1 ? "" : "s",
                manager.getPluginCount());

            if (cancelled)
                message = "You stopped the scan. " + message
                        + "\n\nThe rest of your collection was not scanned; "
                          "run Scan plugins again to finish.";

            // On a shipped build this warning means the install lost its child
            // executable, so name the path that was looked for.
            if (const int skipped = manager.getLastScanSandboxSkips(); skipped > 0)
                message << "\n\nWarning: the plugin scanning sandbox was unavailable - "
                        << skipped << (skipped == 1 ? " plugin was" : " plugins were")
                        << " left unscanned. Dusk Studio runs each scan in:\n"
                        << manager.getHostExecutablePath()
                        << "\n\nReinstall if that file is missing, then rescan.";

            // A quarantine survives every later scan, so without this a machine
            // that quarantined its library reports "0 added" forever with no
            // other symptom to go on.
            if (const int quarantined = manager.getQuarantinedCount(); quarantined > 0)
                message << "\n\n" << quarantined
                        << (quarantined == 1 ? " plugin is" : " plugins are")
                        << " quarantined after crashing or hanging when last probed, and "
                           "will be skipped by every scan. To probe them again, quit Dusk "
                           "Studio and delete:\n"
                        << manager.getCacheFile().getFullPathName();

            showDuskAlert (*h, scanCompleteTitle (cancelled),
                              std::move (message), std::move (onAlertDismiss));
        });

    // Esc cancels rather than dismissing: tearing the modal down mid-scan would
    // join the worker on the message thread. The scan unwinds and closes itself.
    auto* scan = body.get();
    modal.show (*host, std::move (body), /*onDismiss*/ [scan] { scan->requestCancel(); },
                /*dismissOnClickOutside*/ false, /*dismissOnEscape*/ true);
}

namespace
{
// Returns true when the plugin currently loaded into `slot` matches the
// expected kind. Empty slot returns false (caller decides whether to
// treat that as success or failure). Message-thread only - calls into
// the plugin through its cached descriptor.
bool loadedKindMatches (PluginSlot& slot, PluginKind kind)
{
    if (! slot.isLoaded()) return false;
    const bool isInstrument = slot.isLoadedPluginInstrument();
    return (kind == PluginKind::Instruments) ? isInstrument : ! isInstrument;
}

void rejectMismatchedKind (PluginSlot& slot, PluginKind kind)
{
    slot.unload();
    const juce::String wanted = (kind == PluginKind::Instruments)
                                  ? "instrument" : "effect";
    const juce::String got    = (kind == PluginKind::Instruments)
                                  ? "effect" : "instrument";
    const auto msg = "This slot expects an " + wanted + " plugin but the chosen file is an "
                   + got + ". The slot was left empty. Use a MIDI track for instrument "
                     "plugins and an audio track for effect plugins.";
    if (auto* tlw = juce::TopLevelWindow::getActiveTopLevelWindow())
        if (auto* dw = dynamic_cast<juce::DocumentWindow*> (tlw))
            if (auto* content = dw->getContentComponent())
            {
                showDuskAlert (*content, "Plugin kind mismatch", msg);
                return;
            }
    // No top-level component available (shouldn't happen in normal
    // use). Log loudly instead of dropping a native juce::AlertWindow
    // - those break window stacking on XWayland.
    juce::Logger::writeToLog ("[Dusk Studio/PluginPicker] Plugin kind mismatch: " + msg);
    std::fprintf (stderr,
                  "[Dusk Studio/PluginPicker] Plugin kind mismatch (no parent): %s\n",
                  msg.toRawUTF8());
}
} // namespace

void openFileChooser (PluginSlot& slot,
                        std::function<void()> onChange,
                       juce::Component::SafePointer<juce::Component> parentForLifetime,
                       PluginKind expectedKind,
                       std::function<void (const PluginDescriptor&)> onPickNativeVst3Row)
{
    // VST3 plugins are bundles (directories), so the chooser allows both
    // files and directories. canSelectDirectories lets the user pick the
    // .vst3 bundle root. Default location is platform-specific - macOS
    // installs to ~/Library/Audio/Plug-Ins/VST3; Linux uses ~/.vst3.
#if defined(__APPLE__)
    const auto pluginDir = dusk::fs::userHomeDir() / "Library" / "Audio" / "Plug-Ins" / "VST3";
#else
    const auto pluginDir = dusk::fs::userHomeDir() / ".vst3";
#endif
    const juce::File defaultDir (pluginDir.u8string());
    auto* host = parentForLifetime.getComponent();
    if (host == nullptr) return;

    filebrowser::open (*host, {
        /*title*/                  "Select a plugin",
        /*initialFileOrDirectory*/ defaultDir,
        /*filePatternsAllowed*/    "*.vst3;*.component;*.so;*.lv2",
        /*mode*/                   filebrowser::Mode::Open,
        /*selectDirectories*/      true,
    },
    [&slot, onChange = std::move (onChange),
     parentForLifetime, expectedKind,
     pickVst3Row = std::move (onPickNativeVst3Row)] (juce::File file)
    {
        if (parentForLifetime.getComponent() == nullptr) return;
        if (file == juce::File()) return;

       #if DUSKSTUDIO_HAS_NATIVE_VST3
        // The standard host does not run VST3 here, so a .vst3 loads as its
        // picker row would: the file's first class of the kind the slot takes.
        if (pickVst3Row && file.hasFileExtension (".vst3"))
        {
            std::vector<PluginDescriptor> classes;
            nativescan::appendVst3Rows (std::filesystem::u8path (file.getFullPathName().toStdString()),
                                        classes);
            const bool wantInstrument = expectedKind == PluginKind::Instruments;
            const auto match = std::find_if (classes.begin(), classes.end(),
                [wantInstrument] (const PluginDescriptor& row) { return row.isInstrument == wantInstrument; });
            if (match != classes.end())
            {
                pickVst3Row (*match);
                return;
            }
            if (! classes.empty())
            {
                rejectMismatchedKind (slot, expectedKind);
                if (onChange) onChange();
                return;
            }
            const juce::String error = "No plugin descriptions found in " + file.getFullPathName();
            if (juce::Component* parent = parentForLifetime.getComponent())
                showDuskAlert (*parent->getTopLevelComponent(), "Plugin load failed", error);
            else
                showLoadFailureAlertFallback (error);
            return;
        }
       #endif

        juce::String error;
        const bool ok = slot.loadFromFile (file, error);
        if (! ok)
        {
            if (auto* tl = parentForLifetime.getComponent() != nullptr
                              ? parentForLifetime.getComponent()->getTopLevelComponent()
                              : nullptr)
                showDuskAlert (*tl, "Plugin load failed", error);
            else
                showLoadFailureAlertFallback (error);
            return;
        }
        if (! loadedKindMatches (slot, expectedKind))
        {
            rejectMismatchedKind (slot, expectedKind);
            if (onChange) onChange();
            return;
        }
        if (onChange) onChange();
    });
}

#if DUSKSTUDIO_HAS_MULTISAMPLE
// Soundfont (SFZ) chooser. Routes through DuskFileBrowser (in-window
// EmbeddedModal panel) so it shares the same chrome as the plugin
// browse / session save / bounce dialogs. No standalone window, no
// XWayland / Mutter positioning workarounds.
static void openSoundfontFileChooser (std::function<void (const juce::File&)> onPick,
                                       juce::Component::SafePointer<juce::Component> parentForLifetime)
{
    auto* host = parentForLifetime.getComponent();
    if (host == nullptr) return;
    filebrowser::open (*host, {
        /*title*/                  "Load soundfont (.sfz / .sf2 / .bank.xml)",
        /*initialFileOrDirectory*/ {},
        /*filePatternsAllowed*/    "*.sfz;*.sf2;*.bank.xml",
        /*mode*/                   filebrowser::Mode::Open,
        /*selectDirectories*/      false,
    },
    [onPick = std::move (onPick), parentForLifetime] (juce::File file)
    {
        if (parentForLifetime.getComponent() == nullptr) return;
        if (file == juce::File()) return;

        // ARIA bank manifest - resolve to the first program's .sfz so the
        // multisample slot (which only accepts .sfz / .sf2) has something it
        // can consume. Program switcher comes later.
        juce::File fileToLoad = file;
        if (file.getFileName().toLowerCase().endsWith (".bank.xml"))
        {
            auto bankOpt = AriaBank::tryLoadFromSfz (file);
            if (! bankOpt.has_value() || bankOpt->programs.empty())
            {
                if (auto* tl = parentForLifetime.getComponent() != nullptr
                                  ? parentForLifetime.getComponent()->getTopLevelComponent()
                                  : nullptr)
                    showDuskAlert (*tl, "Bank load failed",
                                    "Bank manifest had no programs.");
                else
                    showLoadFailureAlertFallback ("Bank load failed: "
                                                   "bank manifest had no programs.");
                return;
            }
            fileToLoad = bankOpt->programs.front().sfzFile;
        }

        if (onPick) onPick (fileToLoad);
    });
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_UI
namespace
{
struct PickerActions
{
    std::function<void (const PluginDescriptor&)> pick;
    std::function<void()> hardwareInsert, loadSoundfont, browse, scan;
};

struct ShownPicker
{
    std::shared_ptr<Model> model;
    PickerActions actions;
};

std::shared_ptr<ShownPicker>& shownPicker()
{
    static std::shared_ptr<ShownPicker> shown;
    return shown;
}

NativeDialogBody* pickerBody()
{
    auto& modal = sharedPickerModal();
    return modal.isOpen() ? dynamic_cast<NativeDialogBody*> (modal.getBody()) : nullptr;
}

// Closes the picker shown now, when it is still the one up.
std::function<void()> closesShownPicker()
{
    return [weak = std::weak_ptr<ShownPicker> (shownPicker())] { if (weak.lock() == shownPicker()) closePicker(); };
}

// Runs on the message thread after the frame that asked for it, and only while the
// picker that asked is still the one up. Whatever it does comes after the picker closes.
void runForPicker (const std::weak_ptr<ShownPicker>& weak, std::function<void (ShownPicker&)> run)
{
    dusk::callAsync ([weak, runAction = std::move (run)]
    {
        auto shown = weak.lock();
        if (shown == nullptr || shown != shownPicker() || pickerBody() == nullptr)
            return;
        closePicker();
        runAction (*shown);
    });
}

// The picker shown, and its body for the caller to put in sharedPickerModal().
std::unique_ptr<NativeDialogBody> pickerBodyFor (std::vector<PluginDescriptor> rows, PluginKind kind,
                                                 PickerActions actions)
{
    closePicker();
    auto shown = std::make_shared<ShownPicker>();
    shown->model = std::make_shared<Model> (std::move (rows), kind, static_cast<bool> (actions.hardwareInsert),
                                            static_cast<bool> (actions.loadSoundfont));
    shown->actions = std::move (actions);
    shownPicker() = shown;

    const std::weak_ptr<ShownPicker> weak = shown;
    imgui::PluginPickerViewHost host;
    host.picked = [weak] (std::size_t row)
    {
        runForPicker (weak, [row] (ShownPicker& picker)
        {
            if (picker.actions.pick)
                picker.actions.pick (picker.model->rows()[row]);
        });
    };
    host.pressed = [weak] (Action action)
    {
        runForPicker (weak, [action] (ShownPicker& picker)
        {
            const auto& a = picker.actions;
            const auto& run = action == Action::hardwareInsert ? a.hardwareInsert
                            : action == Action::loadSoundfont  ? a.loadSoundfont
                            : action == Action::browse         ? a.browse
                            : action == Action::scan           ? a.scan
                                                               : std::function<void()> {};
            if (run)
                run();
        });
    };

    NativeDialogBody::Spec spec;
    spec.className = "dusk-studio-plugin-picker";
    spec.logTag = "plugin-picker";
    spec.title = shown->model->title();
    spec.dismissed = closesShownPicker();
    auto body = std::make_unique<NativeDialogBody> (std::move (spec), imgui::makePluginPickerView (shown->model, host));
    imgui::attachPluginPickerAccessibility (body->accessibility(), shown->model, host);
    return body;
}
} // namespace

void closePicker()
{
    sharedPickerModal().close();
    shownPicker().reset();
}

const Model* shownPickerForScenario()
{
    const auto& shown = shownPicker();
    return shown != nullptr && pickerBody() != nullptr ? shown->model.get() : nullptr;
}

std::vector<int> pickerPointForScenario (const std::string& control)
{
    auto* body = pickerBody();
    juce::Component* top = body != nullptr ? body->getTopLevelComponent() : nullptr;
    const auto& shown = shownPicker();
    if (top == nullptr || shown == nullptr || ! body->isShowing() || body->nativeWindow() == nullptr)
        return {};
    const auto area = shown->model->controlArea (control);
    if (! area.has_value())
        return {};
    const juce::Point<int> point = top->getLocalPoint (body, body->getLocalBounds().getTopLeft()
                                                    .translated (area->x + area->width / 2, area->y + area->height / 2));
    return { point.x, point.y };
}

bool openStandInPicker (std::vector<PluginDescriptor> rows)
{
    juce::Component* shell = EmbeddedModal::focusRestoreTarget().getComponent();
    juce::Component* top = shell != nullptr ? shell->getTopLevelComponent() : nullptr;
    if (top == nullptr)
        return false;
    auto body = pickerBodyFor (std::move (rows), PluginKind::Effects, {});
    auto* placed = body.get();
    sharedPickerModal().show (*top, std::move (body), closesShownPicker());
    if (placed->present())
        return true;
    closePicker();
    return false;
}

bool capturePickerFrame (const std::string& path)
{
    auto* body = pickerBody();
    auto* window = body != nullptr ? body->nativeWindow() : nullptr;
    if (window == nullptr)
        return false;
    window->captureNextFrameTo (path);
    return true;
}
#else
void closePicker() { sharedPickerModal().close(); }
const Model* shownPickerForScenario() { return nullptr; }
std::vector<int> pickerPointForScenario (const std::string&) { return {}; }
bool openStandInPicker (std::vector<PluginDescriptor>) { return false; }
bool capturePickerFrame (const std::string&) { return false; }
#endif

void openPickerMenu (PluginSlot& slot,
                      juce::Component& target,
                      std::function<void()> onChange,
                      PluginKind kind,
                      juce::Point<int> /*screenPosition*/,
                      std::function<void()> onPickHardwareInsert,
                      bool suppressSecondaryButtons,
                      std::function<void (const juce::File&, const juce::String&)> onPickNativeClap,
                      std::function<void (const juce::File&, const juce::String&)> onPickNativeLv2,
                      std::function<void (const juce::File&, const juce::String&)> onPickNativeVst3,
                      std::function<void (const juce::File&)> onPickSoundfont,
                      std::function<void (const juce::String&)> onPickNativeAu,
                      std::function<void (const std::string&)> onPickBuiltin)
{
    auto* parent = target.getTopLevelComponent();
    if (parent == nullptr) parent = &target;
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) slot; (void) onChange; (void) kind; (void) onPickHardwareInsert; (void) suppressSecondaryButtons;
    (void) onPickNativeClap; (void) onPickNativeLv2; (void) onPickNativeVst3; (void) onPickSoundfont;
    (void) onPickNativeAu; (void) onPickBuiltin;
    showDuskAlert (*parent, "Plugin picker", "This build leaves out the native UI the plugin picker draws in.");
   #else
    auto& manager = slot.getManagerForUi();
    const bool instruments = kind == PluginKind::Instruments;
    RowSources sources;
    sources.hosted = instruments ? manager.getInstrumentDescriptions() : manager.getEffectDescriptions();
    if (onPickNativeClap)
        sources.clap = instruments ? manager.getClapInstrumentDescriptions() : manager.getClapEffectDescriptions();
    if (onPickNativeLv2)
        sources.lv2 = instruments ? manager.getLv2InstrumentDescriptions() : manager.getLv2EffectDescriptions();
    if (onPickNativeVst3)
        sources.vst3 = instruments ? manager.getVst3NativeInstrumentDescriptions()
                                   : manager.getVst3NativeEffectDescriptions();
    if (onPickNativeAu)
        sources.audioUnit = instruments ? manager.getAuInstrumentDescriptions() : manager.getAuEffectDescriptions();
    // The built-in suite needs no scan and is never absent, so its rows go in whenever
    // the surface can host them.
    if (onPickBuiltin)
        sources.builtin = builtin::descriptorRows (instruments);

    juce::Component::SafePointer<juce::Component> safeTarget (&target);
    juce::Component::SafePointer<juce::Component> safeParent  (parent);
    auto* slotPtr = &slot;

    // Native rows go to the native hosts, which refresh on success and alert on failure
    // themselves, so the generic onChange is not fired for them: on a failed load it
    // would refresh as if the slot had loaded.
    auto routeNativeRow = [onPickNativeClap, onPickNativeLv2, onPickNativeVst3,
                           onPickNativeAu, onPickBuiltin, kind] (const PluginDescriptor& desc)
    {
        // An AU row's location is a component identifier and a built-in row's a registry
        // id, neither of them a path a file can be made from.
        const auto route = routeFor (desc, kind);
        if (route == Route::audioUnit)
        {
            if (onPickNativeAu) onPickNativeAu (juce::String (desc.location));
            return;
        }
        if (route == Route::builtin)
        {
            if (onPickBuiltin) onPickBuiltin (desc.location);
            return;
        }
        const juce::File bundle (desc.location);
        const juce::String pluginId (desc.pluginId);
        if (route == Route::clap && onPickNativeClap) onPickNativeClap (bundle, pluginId);
        else if (route == Route::lv2 && onPickNativeLv2) onPickNativeLv2 (bundle, pluginId);
        else if (route == Route::vst3 && onPickNativeVst3) onPickNativeVst3 (bundle, pluginId);
    };

    PickerActions actions;
    actions.scan = [slotPtr, safeTarget, safeParent, onChange, kind,
                    onPickHardwareInsert, onPickNativeClap, onPickNativeLv2,
                    onPickNativeVst3, onPickNativeAu, onPickSoundfont,
                    onPickBuiltin]() mutable
    {
        // The picker reopens only once the completion alert is dismissed, or it would
        // stack over the alert and hide what the scan found.
        auto reopenPicker = [slotPtr, safeTarget, onChange, kind, onPickHardwareInsert,
                              onPickNativeClap, onPickNativeLv2, onPickNativeVst3,
                              onPickNativeAu, onPickSoundfont, onPickBuiltin]() mutable
        {
            if (auto* t = safeTarget.getComponent())
                openPickerMenu (*slotPtr, *t, std::move (onChange), kind, { -1, -1 },
                                  std::move (onPickHardwareInsert), false,
                                  std::move (onPickNativeClap),
                                  std::move (onPickNativeLv2),
                                  std::move (onPickNativeVst3),
                                  std::move (onPickSoundfont),
                                  std::move (onPickNativeAu),
                                  std::move (onPickBuiltin));
        };
        runScanModal (slotPtr->getManagerForUi(), safeParent.getComponent(),
                       std::move (reopenPicker));
    };

    std::function<void (const PluginDescriptor&)> browsedVst3;
    if (onPickNativeVst3) browsedVst3 = routeNativeRow;
    actions.browse = [slotPtr, safeTarget, onChange, kind, browsedVst3]() mutable
    {
        if (safeTarget.getComponent() == nullptr) return;
        openFileChooser (*slotPtr, std::move (onChange), safeTarget, kind, std::move (browsedVst3));
    };

    // Reached through the insert chooser, the picker leaves out Hardware Insert and the
    // soundfont, which the chooser offers itself; Replace and a rescan's reopen keep them.
    if (onPickHardwareInsert && ! suppressSecondaryButtons)
        actions.hardwareInsert = onPickHardwareInsert;

   #if DUSKSTUDIO_HAS_MULTISAMPLE
    if (onPickSoundfont && instruments && ! suppressSecondaryButtons)
    {
        actions.loadSoundfont = [safeTarget, onPickSoundfont]() mutable
        {
            if (safeTarget.getComponent() == nullptr) return;
            openSoundfontFileChooser (std::move (onPickSoundfont), safeTarget);
        };
    }
   #else
    (void) onPickSoundfont;
   #endif

    actions.pick = [slotPtr, safeTarget, safeParent, onChange, kind, routeNativeRow]
                        (const PluginDescriptor& desc) mutable
    {
        if (safeTarget.getComponent() == nullptr) return;

        const auto route = routeFor (desc, kind);
        if (route == Route::wrongKind)
        {
            rejectMismatchedKind (*slotPtr, kind);
            if (onChange) onChange();
            return;
        }
        if (route != Route::hosted)
        {
            routeNativeRow (desc);
            return;
        }

        // Loaded off the message thread so a slow sample decode does not freeze the UI.
        // The completion runs on the message thread, and only while the slot lives
        // (PluginSlot's own guard), so slotPtr is safe there.
        slotPtr->loadFromDescriptorAsync (desc,
            [slotPtr, safeParent, onChange, kind] (bool ok, juce::String error) mutable
        {
            if (! ok)
            {
                if (error == "load superseded")
                    return;   // a newer pick on this slot won; not a real failure
                if (auto* p = safeParent.getComponent())
                    showDuskAlert (*p, "Plugin load failed", error);
                else
                    showLoadFailureAlertFallback (error);
                return;
            }
            // A plug-in can report itself differently hosted than it did scanned.
            if (! loadedKindMatches (*slotPtr, kind))
            {
                rejectMismatchedKind (*slotPtr, kind);
                if (onChange) onChange();
                return;
            }
            if (onChange) onChange();
        });
    };

    auto body = pickerBodyFor (mergeRows (std::move (sources)), kind, std::move (actions));
    auto* placed = body.get();
    sharedPickerModal().show (*parent, std::move (body), closesShownPicker());
    if (! placed->present())
    {
        const auto why = placed->openFailure();
        closePicker();
        showDuskAlert (*parent, "Plugin picker",
                       why.empty() ? "The plugin picker cannot open: the main window is not ready." : why);
    }
   #endif
}

// InsertChooserPanel - three big buttons in a stack

namespace
{
class InsertChooserPanel final : public juce::Component
{
public:
    InsertChooserPanel (bool showHardware, bool showSoundfont, bool showLibrary,
                         std::function<void()> onHw,
                         std::function<void()> onSf,
                         std::function<void()> onLibrary,
                         std::function<void()> onPlugin,
                         std::function<void()> onCancel)
        : onHwFn (std::move (onHw)),
          onSfFn (std::move (onSf)),
          onLibraryFn (std::move (onLibrary)),
          onPluginFn (std::move (onPlugin)),
          onCancelFn (std::move (onCancel)),
          hwVisible (showHardware),
          sfVisible (showSoundfont), libraryVisible (showLibrary)
    {
        setOpaque (true);

        auto style = [] (juce::TextButton& b, juce::Colour fill)
        {
            b.setColour (juce::TextButton::buttonColourId,   fill);
            b.setColour (juce::TextButton::buttonOnColourId, fill.brighter (0.2f));
            b.setColour (juce::TextButton::textColourOffId,  juce::Colours::white);
            b.setColour (juce::TextButton::textColourOnId,   juce::Colours::white);
            b.setMouseClickGrabsKeyboardFocus (false);
        };

        titleLabel.setText ("Add insert", juce::dontSendNotification);
        titleLabel.setJustificationType (juce::Justification::centredLeft);
        titleLabel.setColour (juce::Label::textColourId, juce::Colours::white);
        titleLabel.setFont (juce::Font (juce::FontOptions (15.0f, juce::Font::bold)));
        addAndMakeVisible (titleLabel);

        promptLabel.setText ("Pick what kind of insert to load:", juce::dontSendNotification);
        promptLabel.setJustificationType (juce::Justification::centredLeft);
        promptLabel.setColour (juce::Label::textColourId, juce::Colour (0xffc0c0c8));
        promptLabel.setFont (juce::Font (juce::FontOptions (12.0f)));
        addAndMakeVisible (promptLabel);

        if (hwVisible)
        {
            hwBtn.setButtonText ("Hardware Insert");
            style (hwBtn, juce::Colour (0xff3a5878));
            hwBtn.onClick = [this] { if (onHwFn) onHwFn(); };
            addAndMakeVisible (hwBtn);
        }
        const auto soundfontColour = juce::Colour (0xff5a4a78);
        if (sfVisible)
        {
            sfBtn.setButtonText ("Soundfont (.sfz / .sf2 / .bank.xml)");
            style (sfBtn, soundfontColour);
            sfBtn.onClick = [this] { if (onSfFn) onSfFn(); };
            addAndMakeVisible (sfBtn);
        }
        pluginBtn.setButtonText ("Plugin (VST3 / CLAP / LV2 / AU)");
        if (libraryVisible)
        {
            libraryBtn.setButtonText ("SFZ Manager...");
            style (libraryBtn, soundfontColour);
            libraryBtn.onClick = [this] { if (onLibraryFn) onLibraryFn(); };
            addAndMakeVisible (libraryBtn);
        }
        style (pluginBtn, juce::Colour (0xff385a38));
        pluginBtn.onClick = [this] { if (onPluginFn) onPluginFn(); };
        addAndMakeVisible (pluginBtn);

        cancelBtn.setButtonText ("Cancel");
        cancelBtn.setColour (juce::TextButton::buttonColourId,  juce::Colour (0xff262630));
        cancelBtn.setColour (juce::TextButton::textColourOffId, juce::Colour (0xffd0d0d8));
        cancelBtn.onClick = [this] { if (onCancelFn) onCancelFn(); };
        addAndMakeVisible (cancelBtn);

        const int visibleBigButtons = 1 + (hwVisible ? 1 : 0) + (sfVisible ? 1 : 0)
                                         + (libraryVisible ? 1 : 0);
        constexpr int kBigBtnH = 44;
        constexpr int kGap     = 8;
        const int total = 16 + 22 + 6 + 18 + 12               // title + prompt + padding
                        + visibleBigButtons * kBigBtnH
                        + (visibleBigButtons - 1) * kGap
                        + 14 + 32 + 16;                        // gap + cancel + bottom padding
        setSize (380, total);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff1a1a22));
        g.setColour (juce::Colour (0xff353540));
        g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), 6.0f, 1.0f);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (16);
        titleLabel.setBounds (area.removeFromTop (22));
        area.removeFromTop (6);
        promptLabel.setBounds (area.removeFromTop (18));
        area.removeFromTop (12);

        constexpr int kBigBtnH = 44;
        constexpr int kGap     = 8;
        pluginBtn.setBounds (area.removeFromTop (kBigBtnH));
        area.removeFromTop (kGap);
        if (sfVisible)
        {
            sfBtn.setBounds (area.removeFromTop (kBigBtnH));
            area.removeFromTop (kGap);
        }
        if (libraryVisible)
        {
            libraryBtn.setBounds (area.removeFromTop (kBigBtnH));
            area.removeFromTop (kGap);
        }
        if (hwVisible)
        {
            hwBtn.setBounds (area.removeFromTop (kBigBtnH));
            area.removeFromTop (kGap);
        }
        area.removeFromTop (14 - kGap);

        // Cancel pinned to the bottom, slightly narrower so it reads as
        // secondary action vs the three big choice buttons above.
        auto cancelRow = area.removeFromTop (32);
        const int cw = std::min (120, cancelRow.getWidth());
        cancelBtn.setBounds (cancelRow.withSizeKeepingCentre (cw, 32));
    }

private:
    juce::Label titleLabel, promptLabel;
    juce::TextButton hwBtn, sfBtn, libraryBtn, pluginBtn, cancelBtn;
    std::function<void()> onHwFn, onSfFn, onLibraryFn, onPluginFn, onCancelFn;
    bool hwVisible, sfVisible, libraryVisible;
};
} // namespace

void openInsertChooser (PluginSlot& slot,
                         juce::Component& target,
                            std::function<void()> onChange,
                         PluginKind kind,
                         std::function<void()> onPickHardwareInsert,
                         std::function<void (const juce::File&, const juce::String&)> onPickNativeClap,
                         std::function<void (const juce::File&, const juce::String&)> onPickNativeLv2,
                         std::function<void (const juce::File&, const juce::String&)> onPickNativeVst3,
                         std::function<void (const juce::File&)> onPickSoundfont,
                         std::function<void (const juce::String&)> onPickNativeAu,
                         std::function<void (const std::string&)> onPickBuiltin,
                         std::function<void()> onPickSfzLibrary)
{
    auto* parent = target.getTopLevelComponent();
    if (parent == nullptr) parent = &target;

    juce::Component::SafePointer<juce::Component> safeTarget (&target);
    auto* slotPtr = &slot;

    auto closeChooser = [] { sharedChooserModal().close(); };

    // HW insert only makes sense on audio (effects) slots - a MIDI
    // instrument slot can't route audio out to a physical pair.
    // The manager also opens local files; the direct chooser serves surfaces without it.
    const bool showHw = (kind == PluginKind::Effects)
                        && static_cast<bool> (onPickHardwareInsert);
    const bool showSf = static_cast<bool> (onPickSoundfont) && ! onPickSfzLibrary;

    auto onHw = [closeChooser, hw = onPickHardwareInsert]() mutable
    {
        closeChooser();
        if (hw) hw();
    };

    auto onSf = [closeChooser, safeTarget, onPickSoundfont]() mutable
    {
        closeChooser();
        if (safeTarget.getComponent() == nullptr) return;
       #if DUSKSTUDIO_HAS_MULTISAMPLE
        openSoundfontFileChooser (std::move (onPickSoundfont), safeTarget);
       #else
        juce::ignoreUnused (onPickSoundfont);
       #endif
    };

    auto onPlugin = [closeChooser, slotPtr, safeTarget, onChange, kind,
                     onPickNativeClap, onPickNativeLv2, onPickNativeVst3,
                     onPickNativeAu, onPickBuiltin]() mutable
    {
        closeChooser();
        if (auto* t = safeTarget.getComponent())
            openPickerMenu (*slotPtr, *t, std::move (onChange), kind, { -1, -1 },
                              /*onPickHardwareInsert*/ {},
                              /*suppressSecondaryButtons*/ true,
                              std::move (onPickNativeClap),
                              std::move (onPickNativeLv2),
                              std::move (onPickNativeVst3),
                              /*onPickSoundfont*/ {},
                              std::move (onPickNativeAu),
                              std::move (onPickBuiltin));
    };

    auto onCancel = closeChooser;
    auto onLibrary = [closeChooser, safeTarget, onPickSfzLibrary]
    {
        closeChooser();
        if (safeTarget.getComponent() != nullptr && onPickSfzLibrary) onPickSfzLibrary();
    };

    auto panel = std::make_unique<InsertChooserPanel> (
        showHw, showSf, static_cast<bool> (onPickSfzLibrary), std::move (onHw), std::move (onSf),
        std::move (onLibrary),
        std::move (onPlugin), std::move (onCancel));

    sharedChooserModal().show (*parent, std::move (panel),
                                /*onDismiss*/ [] { sharedChooserModal().close(); });
}
} // namespace duskstudio::pluginpicker
