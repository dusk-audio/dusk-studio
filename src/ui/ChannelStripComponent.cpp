#include "ChannelStripComponent.h"
#include "console/ConsoleModel.h"
#include "DuskContextMenu.h"
#include "DuskFileBrowser.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "NativeEditorEmbedScale.h"
 #include "a11y/AccessibilityBridge.h"
 #include "imgui/DuskPanelWindow.h"
 #include "imgui/FreezeView.h"
 #include "imgui/HardwareInsertView.h"
 #include "imgui/IoConfigView.h"
 #include "imgui/SfzRepositoryView.h"
#endif
#include "EmbeddedModal.h"
#include "HardwareInsertModel.h"
#include "PluginPickerHelpers.h"
#include "../foundation/DesktopLaunch.h"
#if DUSKSTUDIO_HAS_NATIVE_CLAP
  #include "ClapPluginEditorComponent.h"   // Linux-only native CLAP editor
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
  #include "Lv2PluginEditorComponent.h"    // Linux-only native LV2 editor (suil)
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
  #include "Vst3PluginEditorComponent.h"   // Linux-only native VST3 editor (IPlugView)
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
  #include "AuPluginEditorComponent.h"
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
  #include "multisample/DuskMultisampleEditor.h"
  #include "multisample/SfzLibraryPanel.h"
  #include "../engine/multisample/AriaBank.h"
#endif
#include "DuskAlerts.h"
#include "AppConfig.h"
#include "FreezeModel.h"
#include "../engine/AudioEngine.h"
#include "../engine/BounceEngine.h"
#include "../engine/PluginSlot.h"
#include "../engine/PluginManager.h"
#if DUSKSTUDIO_HAS_DUSK_DSP
 #include "../engine/builtin/DafPlugin.h"
#endif
#include "../engine/hosting/NativeRestorePolicy.h"
#include "PlatformWindowing.h"
#include "../session/ParamEditAction.h"
#include "../session/RegionEditActions.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <cstdio>


namespace duskstudio
{
namespace
{
constexpr const char* kPeerBoundStandardVst3EditorTag =
    "dusk_peerBoundStandardVst3Editor";

// clamp with jlimit's argument order (lo, hi, value).
template <typename T>
inline T jlimit (T lo, T hi, T value) noexcept { return std::clamp (value, lo, std::max (lo, hi)); }

template <typename Editor, typename Instance>
bool attachNativePluginEditor (Editor& editor,
                               Instance& instance,
                               juce::Component& alertParent,
                               hosting::NativeEditorFormat format,
                               const std::string& pluginName)
{
    juce::String error;
    const bool attached = editor.attach (instance, error);
    return hosting::enforceNativeEditorAttachPolicy (
        attached, format, pluginName, std::string (error.toRawUTF8()),
        [] (const std::string& line)
        {
            std::fputs (line.c_str(), stderr);
            std::fputc ('\n', stderr);
        },
        [&alertParent] (const std::string& title, const std::string& message)
        {
            showDuskAlert (alertParent,
                           juce::String::fromUTF8 (title.c_str()),
                           juce::String::fromUTF8 (message.c_str()));
        });
}

} // namespace

ChannelStripComponent::ChannelStripComponent (int idx, Track& t, Session& s, PluginSlot& slot, AudioEngine& eng,
                                              const console::ConsoleModel& model)
    : trackIndex (idx), track (t), session (s), pluginSlot (slot), engine (eng), consoleModel (model)
{
    // Listen for engine-side MIDI device-list rebuilds (USB hot-plug refresh) so
    // the input settings follow the live device list.
    engine.addChangeCallback (this, [this] { resolveMidiPorts(); });
    shownTrackMode = std::clamp (track.mode.load (std::memory_order_relaxed), 0, 2);
    resolveMidiPorts();
    refreshPluginSlotButton();
    startTimerHz (30);
}

ChannelStripComponent::~ChannelStripComponent()
{
    stopTimer();   // before derived members destruct (base Timer::~Timer is too late)
    engine.removeChangeCallback (this);

    // A dialog still open when the strip dies loses its body now rather than on
    // close()'s deferred callAsync: on the quit path the message loop has already
    // exited. The input settings read this strip's members every frame.
    if (ioListOpen.has_value())
        dismissContextMenu();
    ioConfigModal.closeAndDeleteBodyNow();
    // The freeze panel's body cancels its render against the engine as it goes,
    // and the HW-insert panel talks to the strip - both must go now, not on a
    // deferred message-loop tick after members are gone.
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (hardwareInsertPanel != nullptr && hardwareInsertPanel->listOpen().has_value())
        dismissContextMenu();
   #endif
    hardwareInsertPanel.reset();
    hardwareInsertModal.closeAndDeleteBodyNow();
    freezeModal.closeAndDeleteBodyNow();
    // Drop the cached editor BEFORE the strip's PluginSlot destructs,
    // since the editor's destructor calls editorBeingDeleted on its
    // owning AudioProcessor. dropPluginEditor() also closes the modal.
    dropPluginEditor (NativeEditorTeardown::Destroy);
}

void ChannelStripComponent::resolveMidiPorts()
{
    const auto identifiers = [] (const std::vector<midi::MidiDeviceInfo>& devices)
    {
        std::vector<std::string> ids;
        for (const auto& device : devices)
            ids.push_back (device.identifier);
        return ids;
    };
    track.midiInputIndex.store (ioconfig::resolvePort (track.midiInputIdentifier.toStdString(),
                                                       track.midiInputIndex.load (std::memory_order_relaxed),
                                                       identifiers (engine.getMidiInputDevices())),
                                std::memory_order_relaxed);
    track.midiOutputIndex.store (ioconfig::resolvePort (track.midiOutputIdentifier.toStdString(),
                                                        track.midiOutputIndex.load (std::memory_order_relaxed),
                                                        identifiers (engine.getMidiOutputDevices())),
                                 std::memory_order_relaxed);
}

// Click semantics for the compact-mode placeholder buttons:
//   - Click while no popup is open -> open this section's popup
//   - Click while THIS popup is already open -> close it (toggle off)
//   - Click while the OTHER popup is open -> close the other, open this one
// The mutual-exclusion path lets the user move quickly between EQ and COMP
// without first having to dismiss the open dialog manually.
void ChannelStripComponent::openPluginPicker()
{
    // MIDI tracks need an instrument plugin (synth / sampler) - the strip
    // routes per-track MIDI events into the slot. Mono / Stereo tracks
    // route audio through the slot, which only makes sense for effect
    // plugins; instrument plugins ignore the audio input entirely and
    // (in the case of some VSTGUI-based instruments) fail to render
    // their UI when loaded as an audio insert. A FROZEN MIDI track is an
    // audio source (the baked WAV), so its slot takes effects and the
    // hardware insert - the instrument is baked in and stays bypassed.
    const bool isMidiTrack =
        track.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi;
    const bool frozenNow = track.frozen.load (std::memory_order_relaxed);
    const auto kind = (isMidiTrack && ! frozenNow)
                        ? pluginpicker::PluginKind::Instruments
                        : pluginpicker::PluginKind::Effects;

    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    auto openHwEditor = [safe]
    {
        if (auto* self = safe.getComponent())
            self->openHardwareInsertEditor();
    };

    // Two-step flow: chooser modal first (Hardware / Soundfont / Plugin)
    // so the plugin list isn't the user's only path. Picking "Plugin"
    // from the chooser routes to the existing openPickerMenu - same
    // callbacks below.
    auto onChange = [safe]
                                    {
                                        auto* self = safe.getComponent();
                                        if (self == nullptr) return;
   #if DUSKSTUDIO_HAS_MULTISAMPLE
                                        self->engine.cancelNativeMultisampleLoad (self->trackIndex);
   #endif
                                        // Picking a plugin flips the strip back to Plugin mode
                                        // (overriding any prior Hardware selection on this slot).
                                        auto& chStrip = self->engine.getChannelStrip (self->trackIndex);
                                        chStrip.insertMode.store (ChannelStrip::kInsertPlugin,
                                                                  std::memory_order_release);

                                        // One host per insert: a successful JUCE load evicts any
                                        // native slot - the audio chain checks natives first, so a
                                        // lingering native would silently shadow the picked plugin.
                                        const bool hadLiveNative = chStrip.isNativeClapLoaded()
                                            || chStrip.isNativeLv2Loaded()
                                            || chStrip.isNativeVst3Loaded()
                                            || chStrip.isNativeAuLoaded()
                                            || chStrip.isNativeMultisampleLoaded()
                                            || chStrip.isBuiltinLoaded();
                                        if (self->pluginSlot.isLoaded()
                                            && (hadLiveNative
                                                || chStrip.nativeInsertRestoreFailed()))
                                        {
   #if DUSKSTUDIO_HAS_NATIVE_CLAP
                                            self->clapEditor.reset();   // references the dying instance
   #endif
   #if DUSKSTUDIO_HAS_NATIVE_LV2
                                            self->lv2Editor.reset();
   #endif
   #if DUSKSTUDIO_HAS_NATIVE_VST3
                                            self->vst3Editor.reset();
   #endif
   #if DUSKSTUDIO_HAS_NATIVE_AU
                                            self->auEditor.reset();
   #endif
   #if DUSKSTUDIO_HAS_MULTISAMPLE
                                            self->drainMultisampleLoads();
                                            self->multisampleEditor.reset();
                                            self->multisampleEditorOwner = nullptr;
   #endif
                                            if (hadLiveNative) self->engine.suspendProcessing();
                                            chStrip.unloadNativeClap();
                                            chStrip.unloadNativeLv2();
                                            chStrip.unloadNativeVst3();
                                            chStrip.unloadNativeAu();
                                            chStrip.unloadNativeMultisample();
                                            chStrip.unloadBuiltin();
                                            if (hadLiveNative) self->engine.resumeProcessing();
                                            self->track.nativeClapPath = {};
                                            self->track.nativeClapPluginId = {};
                                            self->track.nativeClapStateBase64 = {};
                                            self->track.nativeLv2Path = {};
                                            self->track.nativeLv2PluginId = {};
                                            self->track.nativeLv2StateBase64 = {};
                                            self->track.nativeVst3Path = {};
                                            self->track.nativeVst3PluginId = {};
                                            self->track.nativeVst3StateBase64 = {};
                                            self->track.nativeAuIdentifier = {};
                                            self->track.nativeAuStateBase64 = {};
                                            self->track.nativeMultisamplePath = {};
                                            self->track.nativeMultisampleStateBase64 = {};
                                            self->track.nativeMultisampleLocator.reset();
                                            self->track.builtinUnitId.clear();
                                            self->track.builtinStateBase64.clear();
                                        }

                                        // Loading an instrument (soundfont or VST/LV2 synth) on a
                                        // non-MIDI track leaves the strip silent - instrument
                                        // ignores audio input, no MIDI source feeds it. Flip the
                                        // track to MIDI automatically so the user doesn't have to.
                                        // setSelectedId on the mode selector fires its own change
                                        // handler which publishes the new mode atomically and
                                        // refreshes I/O / slot button visibility consistently.
                                        if (self->pluginSlot.isLoadedPluginInstrument())
                                            self->adoptInstrumentTrackDefaults();

                                        // Close the modal synchronously so the cached editor
                                        // (still bound to the just-replaced processor) gets
                                        // detached from the parent component before the next
                                        // paint cycle. The cached editor unique_ptr is dropped
                                        // by refreshPluginSlotButton when it sees the slot's
                                        // processor pointer change.
                                        //
                                        // Defer that drop + the slot-button refresh by one
                                        // message-loop tick so it doesn't run inside the
                                        // picker's own dismissal stack. Plugin destructors on
                                        // Linux frequently do X11 / OpenGL cleanup that
                                        // confuses Mutter when fired during another widget's
                                        // teardown - this single-tick gap is what stops the
                                        // Replace plugin... action from crashing the DAW (or
                                        // the entire compositor).
                                        //
                                        // Auto-open the new plugin's editor so a pick / replace
                                        // immediately surfaces the GUI. Sequence each step on its
                                        // own message-loop tick: close (now) -> refresh (next
                                        // tick) -> open (the tick after that). The two-tick gap
                                        // separates the old editor's destruction from the new
                                        // editor's construction so plugins with fragile lifecycle
                                        // teardown (Diva, MininnDrum) don't see destroy+create
                                        // collapse into a single frame.
                                        self->closePluginEditor();
                                        juce::Component::SafePointer<ChannelStripComponent> deferred (self);
                                        dusk::callAsync ([deferred]
                                        {
                                            auto* s = deferred.getComponent();
                                            if (s == nullptr) return;
                                            s->refreshPluginSlotButton();
                                            juce::Component::SafePointer<ChannelStripComponent> openLater (s);
                                            dusk::callAsync ([openLater]
                                            {
                                                auto* ss = openLater.getComponent();
                                                if (ss == nullptr) return;
                                                if (ss->pluginSlot.isLoaded())
                                                    ss->openEditorForPick();
                                            });
                                        });
                                    };

    // The loaders never open an editor, so session restores and scripted loads
    // stay closed; a pick opens one here, or from onChange for standard-host rows.
    const auto loadThenOpen = [safe] (auto load)
    {
        return [safe, load] (const auto&... args)
        {
            if (auto* self = safe.getComponent(); self != nullptr && (self->*load) (args...))
                self->openEditorForPick();
        };
    };

    // Native CLAP route - effects and instruments both load through the channel's
    // native host (the picker merges whichever kind fits the slot). Without the
    // host the callback stays empty so the picker shows no CLAP rows.
    std::function<void (const juce::File&, const juce::String&)> onClap;
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    onClap = loadThenOpen (&ChannelStripComponent::loadNativeClapForChannel);
#endif
    // Native LV2 route - same shape; native rows replace the JUCE LV2 rows.
    std::function<void (const juce::File&, const juce::String&)> onLv2;
#if DUSKSTUDIO_HAS_NATIVE_LV2
    onLv2 = loadThenOpen (&ChannelStripComponent::loadNativeLv2ForChannel);
#endif
    // Native VST3 route - same shape; native rows replace the JUCE VST3 rows.
    std::function<void (const juce::File&, const juce::String&)> onVst3;
#if DUSKSTUDIO_HAS_NATIVE_VST3
    onVst3 = loadThenOpen (&ChannelStripComponent::loadNativeVst3ForChannel);
#endif

    // Soundfont route - the native multisample rung; instruments only.
    std::function<void (const juce::File&)> onSoundfont;
#if DUSKSTUDIO_HAS_MULTISAMPLE
    onSoundfont = [safe] (const auto& file)
    {
        if (auto* self = safe.getComponent())
            self->loadNativeMultisampleForChannel (
                std::filesystem::u8path (file.getFullPathName().toStdString()), {}, true);
    };
#endif

    std::function<void (const juce::String&)> onAu;
#if DUSKSTUDIO_HAS_NATIVE_AU
    onAu = loadThenOpen (&ChannelStripComponent::loadNativeAuForChannel);
#endif

    std::function<void (const std::string&)> onBuiltin =
        loadThenOpen (&ChannelStripComponent::loadBuiltinForChannel);
    std::function<void()> onSfzLibrary;
#if DUSKSTUDIO_HAS_MULTISAMPLE && DUSKSTUDIO_HAS_NATIVE_UI
    onSfzLibrary = [safe] { if (auto* self = safe.getComponent()) self->openSfzLibrary(); };
#endif

    pluginpicker::openInsertChooser (pluginSlot,
                                      *this,
                                      std::move (onChange),
                                      kind,
                                      std::move (openHwEditor),
                                      std::move (onClap),
                                      std::move (onLv2),
                                      std::move (onVst3),
                                      std::move (onSoundfont),
                                      std::move (onAu),
                                      std::move (onBuiltin), std::move (onSfzLibrary));
}

void ChannelStripComponent::openHardwareInsertEditor()
{
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    engine.cancelNativeMultisampleLoad (trackIndex);
   #endif
    // Replacing an offline native placeholder with hardware is an explicit
    // recovery choice. Clear the preserved native reference first; otherwise
    // its failure flag wins the slot label/menu and the next save resurrects
    // the plug-in alongside the hardware insert.
    if (engine.getChannelStrip (trackIndex).nativeInsertRestoreFailed())
        unloadPluginSlot();

    // Flip the strip to Hardware mode FIRST so the audio thread's
    // crossfade gate (Phase 3) starts ramping in even before the user
    // touches a control. The editor itself mutates `track.hardwareInsert`
    // via AtomicSnapshot::publish + scalar atomic stores.
    engine.getChannelStrip (trackIndex)
        .insertMode.store (ChannelStrip::kInsertHardware,
                            std::memory_order_release);
    refreshPluginSlotButton();
    showHardwareInsertPanel();
}

void ChannelStripComponent::removeHardwareInsert()
{
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    engine.cancelNativeMultisampleLoad (trackIndex);
   #endif
    // The crossfade gate ramps the insert out click-free on the mode flip;
    // enabled=false parks the params so a later re-engage starts clean.
    engine.getChannelStrip (trackIndex)
        .insertMode.store (ChannelStrip::kInsertEmpty, std::memory_order_release);
    track.hardwareInsert.enabled.store (false, std::memory_order_relaxed);
    refreshPluginSlotButton();
}

void ChannelStripComponent::unloadPluginSlot()
{
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    engine.cancelNativeMultisampleLoad (trackIndex);
   #endif
    // Close any open editor BEFORE the plugin is destroyed - the editor
    // holds a reference back to the AudioProcessor and would crash on
    // teardown otherwise.
    closePluginEditor();

    // Native CLAP insert: drop our editor + tear down the slot under the engine
    // gate, then return the strip to the empty-insert resting state. Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    auto& strip = engine.getChannelStrip (trackIndex);
    if (strip.isNativeClapLoaded())
    {
        clapEditor.reset();
        engine.suspendProcessing();
        strip.unloadNativeClap();
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
        engine.resumeProcessing();
        track.nativeClapPath = {};
        track.nativeClapPluginId = {};
        track.nativeClapStateBase64 = {};
        refreshPluginSlotButton();
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    {
        auto& lv2Strip = engine.getChannelStrip (trackIndex);
        if (lv2Strip.isNativeLv2Loaded())
        {
            lv2Editor.reset();   // references the dying instance
            engine.suspendProcessing();
            lv2Strip.unloadNativeLv2();
            lv2Strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
            engine.resumeProcessing();
            track.nativeLv2Path = {};
            track.nativeLv2PluginId = {};
            track.nativeLv2StateBase64 = {};
            refreshPluginSlotButton();
            return;
        }
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    {
        auto& vst3Strip = engine.getChannelStrip (trackIndex);
        if (vst3Strip.isNativeVst3Loaded())
        {
            vst3Editor.reset();   // references the dying instance
            engine.suspendProcessing();
            vst3Strip.unloadNativeVst3();
            vst3Strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
            engine.resumeProcessing();
            track.nativeVst3Path = {};
            track.nativeVst3PluginId = {};
            track.nativeVst3StateBase64 = {};
            refreshPluginSlotButton();
            return;
        }
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    {
        auto& auStrip = engine.getChannelStrip (trackIndex);
        if (auStrip.isNativeAuLoaded())
        {
            auEditor.reset();
            engine.suspendProcessing();
            auStrip.unloadNativeAu();
            auStrip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
            engine.resumeProcessing();
            track.nativeAuIdentifier = {};
            track.nativeAuStateBase64 = {};
            refreshPluginSlotButton();
            return;
        }
    }
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    {
        auto& msStrip = engine.getChannelStrip (trackIndex);
        if (msStrip.isNativeMultisampleLoaded())
        {
            drainMultisampleLoads();     // join the loader before parking audio
            multisampleEditor.reset();   // references the dying instance
            multisampleEditorOwner = nullptr;
            engine.suspendProcessing();
            msStrip.unloadNativeMultisample();
            msStrip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
            engine.resumeProcessing();
            track.nativeMultisamplePath = {};
            track.nativeMultisampleStateBase64 = {};
            track.nativeMultisampleLocator.reset();
            refreshPluginSlotButton();
            return;
        }
    }
#endif

    {
        auto& builtinStrip = engine.getChannelStrip (trackIndex);
        if (builtinStrip.isBuiltinLoaded())
        {
            // The editor's view holds the slot by reference, so it goes first.
            closeBuiltinEditorPopup();
            engine.suspendProcessing();
            builtinStrip.unloadBuiltin();
            builtinStrip.insertMode.store (ChannelStrip::kInsertPlugin,
                                           std::memory_order_release);
            engine.resumeProcessing();
            track.builtinUnitId.clear();
            track.builtinStateBase64.clear();
            refreshPluginSlotButton();
            return;
        }
    }

    // A failed load can leave only the preserved session reference, with no
    // native instance for the format-specific branches above to match.
    auto& failedStrip = engine.getChannelStrip (trackIndex);
    if (failedStrip.nativeInsertRestoreFailed())
    {
        failedStrip.unloadNativeClap();
        failedStrip.unloadNativeLv2();
        failedStrip.unloadNativeVst3();
        failedStrip.unloadNativeAu();
        failedStrip.unloadNativeMultisample();
        failedStrip.unloadBuiltin();
        track.nativeClapPath = {};
        track.nativeClapPluginId = {};
        track.nativeClapStateBase64 = {};
        track.nativeLv2Path = {};
        track.nativeLv2PluginId = {};
        track.nativeLv2StateBase64 = {};
        track.nativeVst3Path = {};
        track.nativeVst3PluginId = {};
        track.nativeVst3StateBase64 = {};
        track.nativeAuIdentifier = {};
        track.nativeAuStateBase64 = {};
        track.nativeMultisamplePath = {};
        track.nativeMultisampleStateBase64 = {};
        track.nativeMultisampleLocator.reset();
        track.builtinUnitId.clear();
        track.builtinStateBase64.clear();
        refreshPluginSlotButton();
        return;
    }

    pluginSlot.unload();
    refreshPluginSlotButton();
}

void ChannelStripComponent::runInsertItem (int item)
{
    switch (item)
    {
        case 2001:
            if (engine.getChannelStrip (trackIndex).isBuiltinLoaded())
                openBuiltinEditorPopup();
            else
                togglePluginEditor();
            break;
        case 2002: openPluginPicker(); break;
        case 2003: unloadPluginSlot();               break;
        case 2006: openHardwareInsertEditor();       break;
        case 2007: removeHardwareInsert();           break;
        case 2004: pluginSlot.clearAutoBypass();     break;
        case 2010: openPluginPicker(); break;
        case 2011: openSfzLibrary(); break;
        default: break;
    }
}

console::StripResidue ChannelStripComponent::residue() const
{
    auto& st = engine.getChannelStrip (trackIndex);
    const bool native = st.isNativeClapLoaded() || st.isNativeLv2Loaded() || st.isNativeVst3Loaded()
                     || st.isNativeAuLoaded() || st.isNativeMultisampleLoaded() || st.isBuiltinLoaded();
    console::StripResidue shown;
    if (! mixingMode)
        shown.io = ioSummary();
    shown.insert = lastSlotName.toStdString();
    shown.insertOccupied = insertSlotOccupied();
    shown.insertLed = shown.insertOccupied && ! hardwareInsertUnrouted()
                     && ! track.strip.insertBypassed.load (std::memory_order_relaxed);

    auto& menu = shown.insertMenu;
    menu.native = native;
    menu.loaded = pluginSlot.isLoaded() || native;
    menu.editorOpen = st.isBuiltinLoaded() ? isBuiltinEditorOpen() : isPluginEditorOpen();
    menu.crashed = pluginSlot.wasCrashed();
    menu.autoBypassed = pluginSlot.wasAutoBypassed();
    menu.restoreFailed = st.nativeInsertRestoreFailed();
    menu.hardware = st.insertMode.load (std::memory_order_acquire) == ChannelStrip::kInsertHardware;
    menu.lastTouched = st.insertLastTouchedParamIndex() >= 0;
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    menu.multisample = true;
    shown.insertLoading = engine.hasPendingMultisampleLoad (trackIndex);
   #endif
    return shown;
}

void ChannelStripComponent::pressInsert()
{
    const auto& strip = engine.getChannelStrip (trackIndex);
    if (pluginSlot.isLoaded() || strip.isNativeClapLoaded() || strip.isNativeLv2Loaded()
        || strip.isNativeVst3Loaded() || strip.isNativeAuLoaded() || strip.isNativeMultisampleLoaded())
        togglePluginEditor();
    else if (strip.isBuiltinLoaded())
        openBuiltinEditorPopup();
    // An empty slot in Hardware mode reopens its routing rather than the chooser.
    else if (strip.insertMode.load (std::memory_order_acquire) == ChannelStrip::kInsertHardware)
        openHardwareInsertEditor();
    else
        openPluginPicker();
}

void ChannelStripComponent::toggleInputSettings() { openIoConfigPopup(); }

// The console presses this only while it reads FREEZE: any MIDI track or a
// recorded audio track. PRINT itself is a session switch.
void ChannelStripComponent::pressPrint()
{
    const bool midi = track.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi;
    if (track.frozen.load (std::memory_order_relaxed) || midi || ! track.regions.empty())
        handleFreezeClick();
}

bool ChannelStripComponent::toggleInsertBypass()
{
    if (! insertSlotOccupied() || hardwareInsertUnrouted()) return false;
    track.strip.insertBypassed.store (! track.strip.insertBypassed.load (std::memory_order_relaxed),
                                      std::memory_order_release);
    return true;
}

void ChannelStripComponent::refreshInsertButtonForCapture()
{
    refreshPluginSlotButton();
    repaint();
}

bool ChannelStripComponent::insertSlotOccupied() const
{
    auto& st = engine.getChannelStrip (trackIndex);
    if (st.isNativeClapLoaded() || st.isNativeLv2Loaded() || st.isNativeVst3Loaded()
        || st.isNativeAuLoaded()
        || st.isNativeMultisampleLoaded()
        || st.isBuiltinLoaded())
        return true;
    if (pluginSlot.isLoaded())
        return true;
    return st.insertMode.load (std::memory_order_acquire) == ChannelStrip::kInsertHardware;
}

bool ChannelStripComponent::hardwareInsertUnrouted() const
{
    if (engine.getChannelStrip (trackIndex).insertMode.load (std::memory_order_acquire)
            != ChannelStrip::kInsertHardware)
        return false;
    const auto routing = track.hardwareInsert.routing.current();
    return routing.outputChL < 0 && routing.outputChR < 0
        && routing.inputChL < 0 && routing.inputChR < 0;
}

void ChannelStripComponent::refreshPluginSlotButton()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // Every load and unload path lands here, so this is the one place that has
    // to notice the editor is showing a unit the slot no longer holds. The
    // view holds the slot by reference.
    if (isBuiltinEditorOpen() && ! engine.getChannelStrip (trackIndex).isBuiltinLoaded())
        closeBuiltinEditorPopup();
   #endif

    // Before any of the per-rung early-returns below: a clone / undo replay can
    // destroy or replace an instance without going through the UI, and the editors
    // hold a reference to it on a live timer.
    syncNativeEditorOwners();
#if DUSKSTUDIO_HAS_MULTISAMPLE
    syncMultisampleEditorOwner();
#endif
    auto nativeLabel = [] (const juce::String& name, bool offline)
    {
        return offline
            ? juce::String (juce::CharPointer_UTF8 ("\xe2\x9a\xa0 ")) + name + " (offline)"
            : juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xbe ")) + name;
    };
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    if (engine.hasPendingMultisampleLoad (trackIndex))
    {
        const auto name = engine.pendingMultisampleName (trackIndex);
        const auto label = (name.empty() ? std::string ("Soundfont") : name) + " (loading)";
        if (label == lastSlotName) return;
        lastSlotName = label;
        return;
    }
   #endif
    // Native CLAP insert - name from the loaded .clap bundle. The JUCE pluginSlot is
    // empty for a native insert, so this must precede the slot-based bookkeeping below
    // (which would otherwise mislabel "Insert" and drop the live clap editor). Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (engine.getChannelStrip (trackIndex).isNativeClapLoaded())
    {
        const auto nm = juce::File (engine.getChannelStrip (trackIndex)
                                      .getNativeClapSlot().getPath())
                          .getFileNameWithoutExtension();
        const bool offline = engine.getChannelStrip (trackIndex).nativeClapReloadFailed();
        const auto label = nativeLabel (nm, offline);
        if (label == lastSlotName) return;
        lastSlotName = label;
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (engine.getChannelStrip (trackIndex).isNativeLv2Loaded())
    {
        // Bundle directory name minus the ".lv2" suffix.
        const auto nm = juce::File (engine.getChannelStrip (trackIndex)
                                      .getNativeLv2Slot().getPath())
                          .getFileNameWithoutExtension();
        const bool offline = engine.getChannelStrip (trackIndex).nativeLv2ReloadFailed();
        const auto label = nativeLabel (nm, offline);
        if (label == lastSlotName) return;
        lastSlotName = label;
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (engine.getChannelStrip (trackIndex).isNativeVst3Loaded())
    {
        const auto nm = juce::File (engine.getChannelStrip (trackIndex)
                                      .getNativeVst3Slot().getPath())
                          .getFileNameWithoutExtension();
        const bool offline = engine.getChannelStrip (trackIndex).nativeVst3ReloadFailed();
        const auto label = nativeLabel (nm, offline);
        if (label == lastSlotName) return;
        lastSlotName = label;
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    if (engine.getChannelStrip (trackIndex).isNativeAuLoaded())
    {
        auto nm = juce::String::fromUTF8 (engine.getChannelStrip (trackIndex)
                                              .getNativeAuSlot().displayName().c_str());
        if (nm.isEmpty()) nm = "Audio Unit";
        const bool offline = engine.getChannelStrip (trackIndex).nativeAuReloadFailed();
        const auto label = nativeLabel (nm, offline);
        if (label == lastSlotName) return;
        lastSlotName = label;
        return;
    }
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (engine.getChannelStrip (trackIndex).isNativeMultisampleLoaded())
    {
        const auto nm = juce::File (juce::String::fromUTF8 (
                            engine.getChannelStrip (trackIndex)
                                  .getNativeMultisampleSlot().getLoadedSoundfontPath().c_str()))
                          .getFileNameWithoutExtension();
        // Clearing the soundfont in the editor leaves the rung loaded but empty -
        // show the generic label rather than a bare arrow. Handled in-branch so a
        // loaded multisample never reaches the JUCE-slot bookkeeping below, which
        // describes an insert this strip isn't running.
        const bool offline = engine.getChannelStrip (trackIndex)
                                   .nativeMultisampleReloadFailed();
        const auto label = nm.isNotEmpty() ? nativeLabel (nm, offline)
                                           : juce::String ("Insert");
        if (label == lastSlotName) return;
        lastSlotName = label;
        return;
    }
#endif

    if (engine.getChannelStrip (trackIndex).isBuiltinLoaded())
    {
        const auto nm = engine.getChannelStrip (trackIndex).getBuiltinSlot().displayName();
        const bool offline = engine.getChannelStrip (trackIndex).builtinReloadFailed();
        const auto label = nativeLabel (nm, offline);
        if (label == lastSlotName) return;
        lastSlotName = label;
        return;
    }

    // A failed session restore may have unloaded the instance completely. The
    // saved path/state still belong to this slot, so keep an explicit offline
    // placeholder instead of making it look empty and healthy.
    if (engine.getChannelStrip (trackIndex).nativeInsertRestoreFailed())
    {
        juce::String name ("native plug-in");
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        if (engine.getChannelStrip (trackIndex).nativeClapReloadFailed())
            name = juce::File (track.nativeClapPath).getFileNameWithoutExtension();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        if (engine.getChannelStrip (trackIndex).nativeLv2ReloadFailed())
            name = juce::File (track.nativeLv2Path).getFileNameWithoutExtension();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        if (engine.getChannelStrip (trackIndex).nativeVst3ReloadFailed())
            name = juce::File (track.nativeVst3Path).getFileNameWithoutExtension();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        if (engine.getChannelStrip (trackIndex).nativeAuReloadFailed())
            name = track.nativeAuIdentifier;
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
        if (engine.getChannelStrip (trackIndex).nativeMultisampleReloadFailed())
            name = juce::File (track.nativeMultisamplePath).getFileNameWithoutExtension();
#endif
        if (engine.getChannelStrip (trackIndex).builtinReloadFailed())
            name = track.builtinUnitId;
        if (name.isEmpty()) name = "native plug-in";

        // A clone / undo replay can empty the JUCE slot while marking the native
        // restore failed, leaving the cached editor on a dying AudioProcessor.
        // The slot-based bookkeeping at the tail never runs on this path.
        if (pluginEditor != nullptr && pluginSlot.getLoadedName().isEmpty())
            dropPluginEditor (NativeEditorTeardown::Destroy);

        const auto label = nativeLabel (name, true);
        lastSlotName = label;
        return;
    }

    const int mode = engine.getChannelStrip (trackIndex)
                       .insertMode.load (std::memory_order_relaxed);
    juce::String label;
    if (mode == ChannelStrip::kInsertHardware)
    {
        // Loaded hardware: show the routed channel pair so the user knows
        // at a glance where the strip is patched. Each side (out / in) is
        // formatted independently - mono when only L is assigned, stereo
        // when both are - and the label falls back to "HW (unrouted)" when
        // neither side has audio routing.
        const auto routing = track.hardwareInsert.routing.current();
        auto formatPair = [] (int l, int r) -> std::string
        {
            if (l < 0 && r < 0) return {};
            if (r < 0)          return dusk::text::format ("%d", l + 1);   // mono
            if (l < 0)          return dusk::text::format ("%d", r + 1);   // mono on R only
            if (l == r)         return dusk::text::format ("%d", l + 1);   // same channel both
            return dusk::text::format ("%d-%d", l + 1, r + 1);             // stereo pair
        };
        const auto out = formatPair (routing.outputChL, routing.outputChR);
        const auto in  = formatPair (routing.inputChL,  routing.inputChR);
        if (out.empty() && in.empty())
            label = "HW (unrouted)";
        else
            label = "HW: out " + (out.empty() ? std::string ("-") : out)
                  + " / in "   + (in.empty()  ? std::string ("-") : in);
    }
    else
    {
        const auto name = pluginSlot.getLoadedName();
        if (name.isNotEmpty())
        {
            // A crashed or stalled insert says so on the button itself, the
            // same two labels the aux lanes paint.
            if (pluginSlot.wasCrashed())
                label = "! " + name + " (crashed)";
            else if (pluginSlot.wasAutoBypassed())
                label = "! " + name + " (stalled)";
            else
                label = juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xbe ")) + name;
        }
        else if (pluginSlot.isOffline())
        {
            // Slot held a plugin in the saved session but couldn't be
            // re-instantiated (plugin missing / moved / format unsupported).
            // Show the saved name with a warning marker so the user knows
            // the slot's saved state is preserved on disk and that
            // reinstalling the plugin will restore it.
            const auto offline = pluginSlot.getOfflineName();
            label = juce::String (juce::CharPointer_UTF8 ("\xe2\x9a\xa0 "))
                  + (offline.isNotEmpty() ? offline : juce::String ("offline"))
                  + " (offline)";
        }
        else
            label = "Insert";
    }

    if (label == lastSlotName) return;
    lastSlotName = label;

    // Re-fetch the plugin name for the dropPluginEditor / cached-editor
    // bookkeeping below (kept on the same atomic field the old code used).
    const auto name = pluginSlot.getLoadedName();

    // If the plugin was unloaded out from under an open editor (e.g. via
    // the right-click menu's Remove), the cached editor references a
    // now-being-destructed AudioProcessor. Drop it before that processor
    // disappears so we don't leave a dangling pointer in pluginEditor.
    if (name.isEmpty())
        dropPluginEditor (NativeEditorTeardown::Destroy);
    else if (pluginEditor != nullptr
             && pluginEditorOwner != pluginSlot.getInstance())
    {
        // Plugin was Replaced - the cached editor belongs to the prior
        // instance. Drop it so the next Open Editor builds a fresh one
        // for the new instance.
        dropPluginEditor (NativeEditorTeardown::Destroy);
    }
}

void ChannelStripComponent::togglePluginEditor()
{
    // Toggle: if the editor is up, close it; otherwise open. Same shape as
    // the EQ / COMP popup buttons in compact mode.
    if (isPluginEditorOpen())
        closePluginEditor();
    else
        openPluginEditor();
}


bool ChannelStripComponent::isPluginEditorOpen() const noexcept
{
    return pluginEditorModal.isOpen();
}

void ChannelStripComponent::parentHierarchyChanged()
{
    if (pluginEditorModal.hasSeparatePeer())
    {
        if (auto* peer = getPeer()) lastSeenPeerId = peer->getUniqueID();
        return;
    }
    // A fullscreen transition can briefly remove the top-level peer before the
    // replacement arrives. Keep cached editors alive across that null interval,
    // and rebuild only when there is a genuinely different realised peer.
    const auto& modalStack = EmbeddedModal::activeModalStack();
    const bool pluginEditorModalIsTopmost = ! modalStack.empty()
        && modalStack.back() == &pluginEditorModal;
    const bool modalBorrowsNativeEditor = pluginEditorModal.getBody() != nullptr && (false
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        || pluginEditorModal.getBody() == clapEditor.get()
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        || pluginEditorModal.getBody() == lv2Editor.get()
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        || pluginEditorModal.getBody() == vst3Editor.get()
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        || pluginEditorModal.getBody() == auEditor.get()
#endif
        );
    auto* peer = getPeer();
    const auto transition = observeNativeEditorPeer (lastSeenPeerId, peer != nullptr ? peer->getUniqueID() : 0,
                                                     modalBorrowsNativeEditor, pluginEditorModalIsTopmost);
    const bool isPeerBoundStandardVst3 = pluginEditor != nullptr
        && (bool) pluginEditor->getProperties().getWithDefault (
            kPeerBoundStandardVst3EditorTag, false);
    const auto standardVst3Reborrow = decidePeerBoundEditorReborrow (
        isPeerBoundStandardVst3,
        pluginEditorModal.getBody() == pluginEditor.get(),
        transition.rebuildNativeEditors,
        pluginEditorModalIsTopmost,
        pluginEditorModalIsTopmost,
        pluginEditorModal.showGeneration(),
        pluginEditorModal.showGeneration());

    if (! transition.rebuildNativeEditors)
        return;

    // Only reopen when the modal is actually borrowing one of the peer-bound
    // editor bodies. OOP and multisample editors do not use these wrappers and
    // must remain undisturbed by this peer-repair path.
    // EmbeddedModal borrows its body, so detach it before destroying a wrapper.
    // Hidden cached wrappers also need rebuilding: their native child remains
    // tied to the old peer even though the modal is currently closed.
    if (transition.reopenNativeEditorNow || transition.deferNativeEditorReopen
        || standardVst3Reborrow.reopenNow || standardVst3Reborrow.deferReopen)
        pluginEditorModal.close();

#if DUSKSTUDIO_HAS_NATIVE_CLAP
    clapEditor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    auEditor.reset();
#endif

    if (standardVst3Reborrow.deferReopen || transition.deferNativeEditorReopen)
        nativeEditorReopenPending = true;
    else if (standardVst3Reborrow.reopenNow || transition.reopenNativeEditorNow)
    {
        nativeEditorReopenPending = false;
        openPluginEditor();
    }
}

bool ChannelStripComponent::openPluginEditorForScenario()
{
    openPluginEditor();
    return isPluginEditorOpen();
}

void ChannelStripComponent::closePluginEditorForScenario()
{
    closePluginEditor();
}

bool ChannelStripComponent::hasOpenPluginEditorForScenario() const noexcept
{
    return isPluginEditorOpen();
}

bool ChannelStripComponent::pluginWindowMissingForScenario() const noexcept
{
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    return clapEditor != nullptr && clapEditor->pluginWindowMissing();
#else
    return false;
#endif
}

std::uint64_t ChannelStripComponent::remoteEditorReportedWindowForScenario() const noexcept
{
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    return remoteEditorReportedWindowId;
   #else
    return 0;
   #endif
}

bool ChannelStripComponent::remoteEditorWindowEmbeddedForScenario() const
{
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    if (remoteEditorEmbed == nullptr || ! isPluginEditorOpen()) return false;
    auto* peer = remoteEditorEmbed->getPeer();
    return peer != nullptr
        && platform::x11WindowIsInside (
               remoteEditorReportedWindowId,
               (std::uint64_t) reinterpret_cast<std::uintptr_t> (peer->getNativeHandle()));
   #else
    return false;
   #endif
}

void ChannelStripComponent::openPluginEditor()
{
    if (isPluginEditorOpen()) return;

    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    auto* parent = getTopLevelComponent();
    if (parent == nullptr) parent = this;

    auto onClose = [safe]
    {
        if (auto* self = safe.getComponent())
            self->closePluginEditor();
    };

    auto requireForeignDisplay = [parent]
    {
       #if JUCE_LINUX
        if (! platform::hasUsableX11Display())
        {
            showDuskAlert (*parent, "Plug-in editor needs Xwayland",
                           "Enable Xwayland to open this plug-in's editor. Audio processing can continue without it.");
            return false;
        }
       #else
        (void) parent;
       #endif
        return true;
    };

    // Native CLAP insert - show our editor (shared instance) borrowed in the modal,
    // so closing hides (not destroys) it. Takes precedence over the JUCE editor. Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (engine.getChannelStrip (trackIndex).isNativeClapLoaded())
    {
        if (! requireForeignDisplay()) return;
        auto& slot = engine.getChannelStrip (trackIndex).getNativeClapSlot();
        auto* inst = slot.getInstance();
        if (inst == nullptr) return;
        if (clapEditor == nullptr)
        {
            clapEditor = std::make_unique<ClapPluginEditorComponent>();
            if (! attachNativePluginEditor (
                    *clapEditor, *inst, *this, hosting::NativeEditorFormat::Clap,
                    hosting::nativePluginName (slot.getPath(), slot.getPluginId())))
            {
                clapEditor.reset();
                return;
            }
            clapEditor->bindOwner (slot);
        }
        pluginEditorModal.showBorrowed (*parent, *clapEditor, onClose, {},
                                        EmbeddedModal::BorrowedPresentation::foreignPlugin);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (engine.getChannelStrip (trackIndex).isNativeLv2Loaded())
    {
        if (! requireForeignDisplay()) return;
        auto& slot = engine.getChannelStrip (trackIndex).getNativeLv2Slot();
        auto* inst = slot.getInstance();
        if (inst == nullptr) return;
        if (lv2Editor == nullptr)
        {
            lv2Editor = std::make_unique<Lv2PluginEditorComponent>();
            if (! attachNativePluginEditor (
                    *lv2Editor, *inst, *this, hosting::NativeEditorFormat::Lv2,
                    hosting::nativePluginName (slot.getPath(), slot.getPluginId())))
            {
                lv2Editor.reset();
                return;
            }
            lv2Editor->bindOwner (slot);
        }
        pluginEditorModal.showBorrowed (*parent, *lv2Editor, onClose, {},
                                        EmbeddedModal::BorrowedPresentation::foreignPlugin);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (engine.getChannelStrip (trackIndex).isNativeVst3Loaded())
    {
        if (! requireForeignDisplay()) return;
        auto& slot = engine.getChannelStrip (trackIndex).getNativeVst3Slot();
        auto* inst = slot.getInstance();
        if (inst == nullptr) return;
        if (vst3Editor == nullptr)
        {
            vst3Editor = std::make_unique<Vst3PluginEditorComponent>();
            if (! attachNativePluginEditor (
                    *vst3Editor, *inst, *this, hosting::NativeEditorFormat::Vst3,
                    hosting::nativePluginName (slot.getPath(), slot.getPluginId())))
            {
                vst3Editor.reset();
                return;
            }
            vst3Editor->bindOwner (slot);
        }
        pluginEditorModal.showBorrowed (*parent, *vst3Editor, onClose, {},
                                        EmbeddedModal::BorrowedPresentation::foreignPlugin);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    if (engine.getChannelStrip (trackIndex).isNativeAuLoaded())
    {
        auto& slot = engine.getChannelStrip (trackIndex).getNativeAuSlot();
        auto* inst = slot.getInstance();
        if (inst == nullptr) return;
        if (auEditor == nullptr)
        {
            auEditor = std::make_unique<AuPluginEditorComponent>();
            auto pluginName = slot.displayName();
            if (pluginName.empty())
                pluginName = hosting::nativePluginName (slot.getPath(), slot.getPluginId());
            if (! attachNativePluginEditor (
                    *auEditor, *inst, *this, hosting::NativeEditorFormat::AudioUnit,
                    pluginName))
            {
                auEditor.reset();
                return;
            }
            auEditor->bindOwner (slot);
        }
        pluginEditorModal.showBorrowed (*parent, *auEditor, onClose);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (engine.getChannelStrip (trackIndex).isNativeMultisampleLoaded())
    {
        auto* inst = engine.getChannelStrip (trackIndex).getNativeMultisampleSlot().getInstance();
        if (inst == nullptr) return;
        if (multisampleEditor == nullptr)
        {
            juce::Component::SafePointer<ChannelStripComponent> editorOwner (this);
            multisampleEditor = std::make_unique<DuskMultisampleEditor> (*inst,
                [editorOwner] { if (auto* self = editorOwner.getComponent()) self->openSfzLibrary(); },
                [editorOwner]
                {
                    if (auto* self = editorOwner.getComponent())
                    {
                        self->adoptInstrumentTrackDefaults();
                        self->refreshPluginSlotButton();
                        self->openEditorForPick();
                    }
                },
                [editorOwner]
                {
                    if (auto* self = editorOwner.getComponent())
                    {
                        self->engine.cancelNativeMultisampleLoad (self->trackIndex);
                        self->track.nativeMultisamplePath = {};
                        self->track.nativeMultisampleStateBase64 = {};
                        self->track.nativeMultisampleLocator.reset();
                        self->refreshPluginSlotButton();
                    }
                });
            multisampleEditorOwner = inst;
            multisampleEditorRelease = std::make_shared<std::function<void()>> (
                [editorOwner] { if (auto* self = editorOwner.getComponent()) self->dropMultisampleEditor(); });
            engine.getChannelStrip (trackIndex).getNativeMultisampleSlot()
                .setInstanceReleaseHook (multisampleEditorRelease);
        }
        pluginEditorModal.showBorrowed (*parent, *multisampleEditor, onClose);
        return;
    }
#endif

   #if DUSKSTUDIO_HAS_OOP_PLUGINS
    if (pluginSlot.isRemote())
    {
        if (! requireForeignDisplay()) return;
        // Linux and Windows ask the child to show its editor and then
        // embed the reported native handle. macOS first tries the
        // parent-process shell editor below; only its fallback presents
        // the child's floating window.
        std::uint64_t windowId = 0;
        int w = 0, h = 0;
       #if ! JUCE_MAC
        if (! pluginSlot.showRemoteEditor (windowId, w, h)) return;
        if (windowId == 0) return;
       #endif

       #if JUCE_LINUX
        remoteEditorReportedWindowId = windowId;
        // HideEditor destroys the child's window, so a reopen reports a new
        // one and the kept embed would hold the dead window.
        if (remoteEditorEmbed != nullptr && remoteEditorWindowId != windowId)
            resetRemoteEditorEmbed();
        if (remoteEditorEmbed == nullptr)
        {
            // XEmbedComponent ctor: takes a Window (unsigned long) and
            // adopts it as the foreign client.
            // wantsKeyboardFocus = true so plugin GUIs receive key events.
            platform::withX11PeerCreation ([&]
            {
                remoteEditorEmbed = std::make_unique<juce::XEmbedComponent> (
                    (unsigned long) windowId,
                    /*wantsKeyboardFocus*/ true,
                    /*allowForeignWidgetToResizeComponent*/ false);
            });
            remoteEditorWindowId = windowId;
            remoteEditorEmbed->setSize (std::max (200, w),
                                          std::max (200, h));
            // Tag so EmbeddedModal hides this XEmbed window for the
            // lifetime of any subsequent settings / quit modal - native
            // X11 z-order otherwise paints the plugin window above the
            // JUCE-rendered modal.
            remoteEditorEmbed->getProperties().set (kPluginEditorTag, true);
        }
        pluginEditorModal.showBorrowed (*parent, *remoteEditorEmbed, onClose, {},
                                        EmbeddedModal::BorrowedPresentation::foreignPlugin);
       #elif JUCE_MAC
        // Mac OOP: dual-load shell pattern (3c-2). DSP stays in the
        // child; the editor lives in this process via PluginSlot's
        // shell instance. Do not send ShowEditor before trying the shell:
        // that RPC presents the child-process window, while state sync uses
        // its own GetState RPC and does not require a visible child editor.
        if (remoteForeignEmbed != nullptr)
        {
            // The shell wrapper is cached when its modal closes. Reuse it
            // instead of asking createShellEditor() for a second owner. Hide
            // any child fallback that may still be visible before reopening.
            (void) pluginSlot.hideRemoteEditor();
            pluginEditorModal.showBorrowed (*parent, *remoteForeignEmbed, onClose);
            return;
        }

        std::unique_ptr<juce::Component> embed;
        juce::String shellErr;
        if (pluginSlot.ensureShellInstanceForEditor (shellErr))
        {
            // First-open state sync (3c-3b). Pulls the child's live
            // AudioProcessor state and applies it to the shell BEFORE
            // we hand the editor off to the modal. Without this the
            // shell editor would show its default state, not the
            // running DSP's state - confusing UX after a session
            // reload + immediate editor open. Failure logs + continues;
            // the user can still drive the mirror by moving knobs.
            juce::String syncErr;
            if (! pluginSlot.syncShellStateFromChild (syncErr))
            {
                std::fprintf (stderr,
                              "[Dusk Studio/ChannelStripComponent] shell state-sync "
                              "failed: %s - shell editor opens with defaults.\n",
                              syncErr.toRawUTF8());
            }

            // Take ownership of the raw editor immediately so a factory
            // return-nullptr (bad_alloc on the wrapper, or a future
            // failure branch in createInProcessEditorHost) doesn't leak
            // the editor. JUCE's contract: deleting an AudioProcessor
            // Editor fires AudioProcessor::editorBeingDeleted on the
            // shell instance, which is the correct cleanup path for an
            // editor we never wrapped. On success we .release() the
            // unique_ptr - ownership transfers into the wrapper's own
            // unique_ptr<AudioProcessorEditor> member.
            std::unique_ptr<juce::AudioProcessorEditor> shellEditor (
                pluginSlot.createShellEditor());
            if (shellEditor != nullptr)
            {
                embed = duskstudio::platform::createInProcessEditorHost (shellEditor.get());
                if (embed != nullptr)
                {
                    shellEditor.release();  // ownership now in wrapper
                    // Register the wrapper with PluginSlot so it can
                    // refuse a second concurrent editor + defer shell
                    // release until this wrapper destructs. SafePointer
                    // auto-nulls on wrapper dtor - no explicit "released"
                    // callback needed.
                    pluginSlot.notifyShellEditorWrapper (embed.get());
                }
                // else: shellEditor's unique_ptr dtor runs at scope exit,
                // deleting the JUCE editor and firing editorBeingDeleted.
            }
        }
        else if (shellErr.isNotEmpty())
        {
            std::fprintf (stderr,
                          "[Dusk Studio/ChannelStripComponent] Mac shell-editor "
                          "load failed: %s - falling back to floating child window.\n",
                          shellErr.toRawUTF8());
        }

        // A prior shell attempt may have fallen back to the child window. The
        // shell remains usable even when that child no longer answers HideEditor.
        if (embed != nullptr)
            (void) pluginSlot.hideRemoteEditor();

        if (embed != nullptr)
        {
            embed->setSize (std::max (200, embed->getWidth()),
                            std::max (200, embed->getHeight()));
            // Tag so a later settings / quit modal hides the shell-editor
            // wrapper too (same reason as the Linux XEmbed + in-process
            // paths): its native peer can otherwise cover a JUCE modal.
            embed->getProperties().set (kPluginEditorTag, true);
            pluginEditorModal.showBorrowed (*parent, *embed, onClose);
            remoteForeignEmbed = std::move (embed);
        }
        else
        {
            // Fallback: only now ask the child to create and present its
            // native-titlebar top-level. A successful shell path never sends
            // ShowEditor, so it cannot leave a second visible editor behind.
            if (! pluginSlot.showRemoteEditor (windowId, w, h)) return;
            if (windowId == 0) return;

            // Subsequent clicks re-fire ShowEditor and the child raises
            // the existing window. NOTE: this floating window lives in the
            // child process and is NOT a child of our parent, so EmbeddedModal
            // cannot hide it under a settings/quit modal - that needs an
            // explicit IPC HideEditor/ShowEditor round-trip driven by modal
            // open/close, deferred to the tracked NSView-embed work.
        }
       #else
        // Windows: cross-process HWND reparenting via SetParent
        // (ForeignHwndEmbed). The child created its window with
        // WS_OVERLAPPEDWINDOW; the wrapper strips chrome bits on attach
        // and SetParent's the HWND back to desktop on destruct.
        auto embed = duskstudio::platform::createForeignNativeWindowEmbed (windowId);
        if (embed != nullptr)
        {
            embed->setSize (std::max (200, w), std::max (200, h));
            // Tag so a later settings / quit modal hides the reparented HWND
            // wrapper too - native window z-order otherwise paints the plugin
            // above the JUCE-rendered modal.
            embed->getProperties().set (kPluginEditorTag, true);
            pluginEditorModal.showBorrowed (*parent, *embed, onClose);
            remoteForeignEmbed = std::move (embed);
        }
       #endif
        return;
    }
   #endif

    auto* instance = pluginSlot.getInstance();
    if (instance == nullptr) return;

    if (pluginEditor != nullptr && pluginEditorOwner != instance)
        dropPluginEditor (NativeEditorTeardown::Destroy);

    if (pluginEditor != nullptr && pluginEditorIsCustom && ! requireForeignDisplay()) return;

    if (pluginEditor == nullptr)
    {
        std::unique_ptr<juce::AudioProcessorEditor> fresh;
        if (instance->hasEditor())
        {
            if (! requireForeignDisplay()) return;
            // Dry-pass this strip while the editor constructs - sampler
            // editors can block processBlock on their internal loader lock
            // for seconds, which would stall the whole audio callback.
            const juce::SpinLock::ScopedLockType processExclusion (
                pluginSlot.getProcessLock());
            duskstudio::platform::withX11PeerCreation ([&]
            {
                fresh.reset (instance->createEditorIfNeeded());
            });
        }
        const bool isCustomEditor = fresh != nullptr;
        pluginEditorIsCustom = isCustomEditor;
        if (fresh == nullptr)
            fresh = std::make_unique<juce::GenericAudioProcessorEditor> (*instance);
        pluginEditor      = std::move (fresh);
        pluginEditorOwner = instance;
#if JUCE_LINUX
        constexpr bool isLinux = true;
#else
        constexpr bool isLinux = false;
#endif
        pluginEditor->getProperties().set (
            kPeerBoundStandardVst3EditorTag,
            isPeerBoundStandardVst3Editor (
                isLinux, pluginSlot.isLoadedStandardVst3(), isCustomEditor));
    }

    // Tag so EmbeddedModal hides the editor when a settings / quit /
    // alert modal opens. In-process plugin editors with GL contexts or
    // foreign-window embeds can paint above the modal otherwise.
    pluginEditor->getProperties().set (kPluginEditorTag, true);

    auto* expectedEditor = pluginEditor.get();
    auto onEditorHostResized = [safe, expectedEditor] (
        unsigned long long borrowGeneration, bool editorWasTopmost)
    {
        dusk::callAsync ([safe, expectedEditor, borrowGeneration, editorWasTopmost]
        {
            auto* self = safe.getComponent();
            if (self == nullptr || self->pluginEditor.get() != expectedEditor)
                return;

            const bool isPeerBoundStandardVst3 = (bool) expectedEditor
                ->getProperties().getWithDefault (
                    kPeerBoundStandardVst3EditorTag, false);
            const auto& modalStack = EmbeddedModal::activeModalStack();
            const bool editorIsCurrentlyTopmost = ! modalStack.empty()
                && modalStack.back() == &self->pluginEditorModal;
            const auto disposition = decidePeerBoundEditorReborrow (
                    isPeerBoundStandardVst3,
                    self->pluginEditorModal.getBody() == expectedEditor,
                    true,
                    editorWasTopmost,
                    editorIsCurrentlyTopmost,
                    borrowGeneration,
                    self->pluginEditorModal.showGeneration());
            if (! disposition.reopenNow && ! disposition.deferReopen)
                return;

            self->pluginEditorModal.close();
            self->nativeEditorReopenPending = disposition.deferReopen;
            if (disposition.reopenNow)
                self->openPluginEditor();
        });
    };
    pluginEditorModal.showBorrowed (*parent, *pluginEditor, onClose,
                                    std::move (onEditorHostResized),
                                    pluginEditorIsCustom ? EmbeddedModal::BorrowedPresentation::foreignPlugin
                                                         : EmbeddedModal::BorrowedPresentation::embedded);
}

void ChannelStripComponent::closePluginEditor()
{
    // Cancels a peer-recreation reopen deferred behind another modal. The peer
    // callback closes EmbeddedModal directly so its internal repair survives.
    nativeEditorReopenPending = false;

   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    // Mac OOP floating-window path (no embed available): the editor
    // window lives in the child process; the parent has no modal body
    // to tear down - just send HideEditor.
    if (pluginSlot.isRemote() && remoteForeignEmbed == nullptr)
    {
        pluginSlot.hideRemoteEditor();
        return;
    }
   #endif

    pluginEditorModal.close();

   #if DUSKSTUDIO_HAS_OOP_PLUGINS
   #if JUCE_LINUX
    const bool hasRemoteEditorEmbed = remoteEditorEmbed != nullptr;
   #elif JUCE_WINDOWS
    const bool hasRemoteEditorEmbed = remoteForeignEmbed != nullptr;
   #else
    constexpr bool hasRemoteEditorEmbed = false;
   #endif
    if (pluginSlot.isRemote() || hasRemoteEditorEmbed)
    {
        // Tell the child to dismiss the editor before our embed
        // (XEmbedComponent on Linux / ForeignHwndEmbed on Windows)
        // destructs. On Linux this lets the XEmbed reparent dance
        // wind down cleanly; on Windows the ~ForeignHwndEmbed call
        // SetParent's the HWND back to desktop, then hideRemoteEditor
        // tells the OOP host to hide the window.
        pluginSlot.hideRemoteEditor();
    }

   #if JUCE_LINUX
    if (pluginSlot.wasCrashed() && hasRemoteEditorEmbed)
        resetRemoteEditorEmbed();
   #elif JUCE_WINDOWS
    if (pluginSlot.wasCrashed() && hasRemoteEditorEmbed)
        remoteForeignEmbed.reset();
   #endif
   #endif
}

#if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
void ChannelStripComponent::resetRemoteEditorEmbed()
{
    duskstudio::platform::runX11EditorTeardown (
        remoteEditorWindowId, [this] { remoteEditorEmbed.reset(); });
    remoteEditorWindowId = 0;
}
#endif

void ChannelStripComponent::closeEditorsForTrackMove()
{
    if (ioListOpen.has_value())
        dismissContextMenu();
    ioConfigModal.closeAndDeleteBodyNow();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (hardwareInsertPanel != nullptr && hardwareInsertPanel->listOpen().has_value())
        dismissContextMenu();
   #endif
    hardwareInsertPanel.reset();
    hardwareInsertModal.closeAndDeleteBodyNow();
    closeBuiltinEditorPopup();
    closeSfzLibrary();
    dropPluginEditor (NativeEditorTeardown::Destroy);
}

void ChannelStripComponent::dropPluginEditor (NativeEditorTeardown teardown)
{
    closePluginEditor();

    // Only an exiting process leaks the plugin GUI (u-he hangs in gui->destroy);
    // the instance is leaked to match by the engine's shutdown loop. Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (clapEditor != nullptr)
    {
        if (teardown == NativeEditorTeardown::LeakForExit)          clapEditor->leakForShutdown();
        else if (teardown == NativeEditorTeardown::AbandonInstance) clapEditor->abandonInstance();
        clapEditor.reset();
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (lv2Editor != nullptr)
    {
        if (teardown == NativeEditorTeardown::LeakForExit)          lv2Editor->leakForShutdown();
        else if (teardown == NativeEditorTeardown::AbandonInstance) lv2Editor->abandonInstance();
        lv2Editor.reset();
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (vst3Editor != nullptr)
    {
        // In-process C++ teardown - no leak path needed.
        if (teardown == NativeEditorTeardown::AbandonInstance) vst3Editor->abandonInstance();
        vst3Editor.reset();
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    if (auEditor != nullptr)
    {
        if (teardown == NativeEditorTeardown::AbandonInstance) auEditor->abandonInstance();
        auEditor.reset();
    }
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    dropMultisampleEditor();
#endif
    // ~AudioProcessorEditor tears down the plugin's internal X11
    // children synchronously (colour pickers, preset browsers,
    // transient popups). On a Wayland session, any of those could
    // theoretically be mutter's focus_window. A yield via
    // requestFocusOnMainWaylandSurface lets the compositor process
    // any pending unmaps before the synchronous destruction lands.
    //
    // Why not defer pluginEditor.reset() into a callAsync the same way
    // closePluginEditor defers the wrapper window: the pluginEditor
    // destructor calls editorBeingDeleted on its AudioProcessor. The
    // AudioProcessor is only kept alive across ONE swap by PluginSlot's
    // previousInstance keep-alive; two quick "Replace plugin" actions
    // within the deferred-reset window would destroy the processor
    // before the deferred reset, turning a rare focus race into a
    // certain use-after-free.
    duskstudio::platform::requestFocusOnMainWaylandSurface();
    pluginEditor.reset();
    pluginEditorOwner = nullptr;

   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    // Drop the OOP-side embed too. The XEmbedComponent's destructor
    // tells the foreign X11 client to detach; the child has already
    // been told to hide the editor by closePluginEditor above (or by
    // unloadPluginSlot which calls dropPluginEditor before
    // pluginSlot.unload). Either way the X client is safe to release.
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    // Windows: ~ForeignHwndEmbed (in PlatformWindowing_Windows.cpp)
    // SetParent's the child HWND back to desktop so the OOP host can
    // hide/destroy it cleanly. Mac: nullptr - no-op.
    remoteForeignEmbed.reset();
   #endif
}

void ChannelStripComponent::adoptInstrumentTrackDefaults()
{
    if (track.mode.load (std::memory_order_relaxed) != (int) Track::Mode::Midi)
        chooseTrackMode ((int) Track::Mode::Midi);

    // No MIDI input bound yet? Route the Virtual Keyboard so the user can
    // immediately audition the freshly loaded instrument without hunting
    // through the input list.
    if (track.midiInputIndex.load (std::memory_order_relaxed) < 0)
    {
        const int vkbIdx = engine.getVirtualKeyboardInputIndex();
        if (vkbIdx >= 0)
        {
            chooseIoValue (ioconfig::Field::midiInput, 2 + vkbIdx);
            // IN defaults off so a live audio input cannot feed back through the
            // master. A MIDI track's live input cannot, and without IN the
            // keyboard just bound here plays nothing.
            track.inputMonitor.store (true, std::memory_order_relaxed);
        }
    }
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP
bool ChannelStripComponent::loadNativeClapForChannel (const juce::File& clapFile,
                                                       const juce::String& pluginId)
{
    auto& strip = engine.getChannelStrip (trackIndex);

    // One insert per strip - tear down whatever editor is open first. The app is
    // alive here (not shutdown), so a plain reset destroys the old clap editor
    // cleanly; only shutdown needs the leak path.
    closePluginEditor();
    clapEditor.reset();
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2Editor.reset();   // an evicted LV2's UI must not outlive its instance
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    auEditor.reset();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
#endif
    pluginEditor.reset();
    pluginEditorOwner = nullptr;
    // Release any OOP-side embed too - replacing a remote (OOP) plugin with a native
    // CLAP would otherwise leave the foreign X11 / HWND wrapper behind (mirrors
    // dropPluginEditor's teardown).
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    remoteForeignEmbed.reset();
   #endif

    // NativeClapSlot::load is NOT RT-safe (tears down + rebuilds the instance), so
    // fence the audio thread with the engine process gate around the swap.
    std::string err;
#if DUSKSTUDIO_HAS_MULTISAMPLE
    drainMultisampleLoads();   // the load below evicts it; join outside the gate
#endif
    engine.suspendProcessing();
    pluginSlot.unload();                       // ensure no JUCE plugin lingers
    const bool ok = strip.loadNativeClap (clapFile, err, pluginId);
    if (ok)
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[chan clap] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load CLAP plugin",
                       clapFile.getFileNameWithoutExtension() + ":\n" + juce::String (err));
        // The runtime slot is now empty - clear the persisted native-CLAP refs so a
        // save doesn't carry a stale path/state for a slot the user sees as empty.
        track.nativeClapPath = {};
        track.nativeClapPluginId = {};
        track.nativeClapStateBase64 = {};
        return false;
    }

    if (strip.getNativeClapSlot().isLoadedInstrument())
        adoptInstrumentTrackDefaults();
    track.nativeClapPath     = clapFile.getFullPathName();
    track.nativeClapPluginId = strip.getNativeClapSlot().getPluginId();
    // Fresh bundle: don't reuse the previous plugin's state blob. The next save
    // re-captures this plugin's real state.
    track.nativeClapStateBase64 = {};
    // The load evicted the other native hosts in this insert - drop their refs too.
    track.nativeLv2Path = {};
    track.nativeLv2PluginId = {};
    track.nativeLv2StateBase64 = {};
    track.nativeVst3Path = {};
    track.nativeVst3PluginId = {};
    track.nativeVst3StateBase64 = {};
    track.nativeAuIdentifier = {};
    track.nativeAuStateBase64 = {};
    track.nativeMultisamplePath = {};
    track.nativeMultisampleStateBase64 = {};
    track.nativeMultisampleLocator.reset();
    refreshPluginSlotButton();
    return true;
}
#endif // DUSKSTUDIO_HAS_NATIVE_CLAP

#if DUSKSTUDIO_HAS_NATIVE_LV2
bool ChannelStripComponent::loadNativeLv2ForChannel (const juce::File& bundleDir,
                                                      const juce::String& pluginId)
{
    auto& strip = engine.getChannelStrip (trackIndex);

    // One insert per strip - tear down whatever editor is open first (the CLAP
    // editor references an instance the load below evicts). Mirrors
    // loadNativeClapForChannel.
    closePluginEditor();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    clapEditor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    auEditor.reset();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
#endif
    lv2Editor.reset();
    pluginEditor.reset();
    pluginEditorOwner = nullptr;
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    remoteForeignEmbed.reset();
   #endif

#if DUSKSTUDIO_HAS_MULTISAMPLE
    drainMultisampleLoads();   // the load below evicts it; join outside the gate
#endif
    // NativeLv2Slot::load is NOT RT-safe; fence the audio thread around the swap.
    // loadNativeLv2 itself evicts the CLAP + JUCE occupants.
    std::string err;
    engine.suspendProcessing();
    const bool ok = strip.loadNativeLv2 (bundleDir, err, pluginId);
    if (ok)
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[chan lv2] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load LV2 plugin",
                       bundleDir.getFileNameWithoutExtension() + ":\n" + juce::String (err));
        track.nativeLv2Path = {};
        track.nativeLv2PluginId = {};
        track.nativeLv2StateBase64 = {};
        return false;
    }

    if (strip.getNativeLv2Slot().isLoadedInstrument())
        adoptInstrumentTrackDefaults();
    track.nativeLv2Path     = bundleDir.getFullPathName();
    track.nativeLv2PluginId = strip.getNativeLv2Slot().getPluginId();
    track.nativeLv2StateBase64 = {};
    track.nativeClapPath = {};
    track.nativeClapPluginId = {};
    track.nativeClapStateBase64 = {};
    track.nativeVst3Path = {};
    track.nativeVst3PluginId = {};
    track.nativeVst3StateBase64 = {};
    track.nativeAuIdentifier = {};
    track.nativeAuStateBase64 = {};
    track.nativeMultisamplePath = {};
    track.nativeMultisampleStateBase64 = {};
    track.nativeMultisampleLocator.reset();
    refreshPluginSlotButton();
    return true;
}
#endif // DUSKSTUDIO_HAS_NATIVE_LV2

#if DUSKSTUDIO_HAS_NATIVE_VST3
bool ChannelStripComponent::loadNativeVst3ForChannel (const juce::File& vst3File,
                                                       const juce::String& pluginId)
{
    auto& strip = engine.getChannelStrip (trackIndex);

    // One insert per strip - tear down whatever editor is open first (any open
    // editor references an instance the load below evicts). Mirrors
    // loadNativeClapForChannel.
    closePluginEditor();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    clapEditor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    auEditor.reset();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
#endif
    vst3Editor.reset();
    pluginEditor.reset();
    pluginEditorOwner = nullptr;
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    remoteForeignEmbed.reset();
   #endif

#if DUSKSTUDIO_HAS_MULTISAMPLE
    drainMultisampleLoads();   // the load below evicts it; join outside the gate
#endif
    // NativeVst3Slot::load is NOT RT-safe; fence the audio thread around the swap.
    // loadNativeVst3 itself evicts the CLAP + LV2 + JUCE occupants.
    std::string err;
    engine.suspendProcessing();
    const bool ok = strip.loadNativeVst3 (vst3File, err, pluginId);
    if (ok)
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[chan vst3] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load VST3 plugin",
                       vst3File.getFileNameWithoutExtension() + ":\n" + juce::String (err));
        track.nativeVst3Path = {};
        track.nativeVst3PluginId = {};
        track.nativeVst3StateBase64 = {};
        return false;
    }

    if (strip.getNativeVst3Slot().isLoadedInstrument())
        adoptInstrumentTrackDefaults();
    track.nativeVst3Path     = vst3File.getFullPathName();
    track.nativeVst3PluginId = strip.getNativeVst3Slot().getPluginId();
    track.nativeVst3StateBase64 = {};
    track.nativeClapPath = {};
    track.nativeClapPluginId = {};
    track.nativeClapStateBase64 = {};
    track.nativeLv2Path = {};
    track.nativeLv2PluginId = {};
    track.nativeLv2StateBase64 = {};
    track.nativeAuIdentifier = {};
    track.nativeAuStateBase64 = {};
    track.nativeMultisamplePath = {};
    track.nativeMultisampleStateBase64 = {};
    track.nativeMultisampleLocator.reset();
    refreshPluginSlotButton();
    return true;
}
#endif // DUSKSTUDIO_HAS_NATIVE_VST3

#if DUSKSTUDIO_HAS_NATIVE_AU
bool ChannelStripComponent::loadNativeAuForChannel (const juce::String& componentId)
{
    auto& strip = engine.getChannelStrip (trackIndex);

    closePluginEditor();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    clapEditor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3Editor.reset();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
    drainMultisampleLoads();
#endif
    auEditor.reset();
    pluginEditor.reset();
    pluginEditorOwner = nullptr;
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    remoteForeignEmbed.reset();
   #endif

    std::string err;
    engine.suspendProcessing();
    const bool ok = strip.loadNativeAu (componentId, err);
    if (ok)
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[chan au] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load Audio Unit", componentId + ":\n" + juce::String (err));
        // loadNativeAu evicts every other host before it can fail, so the whole
        // insert is empty now - drop all of the slot's persisted references, not
        // just the AU pair (matches AuxLaneComponent::loadNativeAuForSlot).
        track.pluginDescriptor.reset();
        track.pluginLegacyDescriptionXml.clear();
        track.pluginStateBase64.clear();
        track.nativeAuIdentifier = {};
        track.nativeAuStateBase64 = {};
        track.nativeClapPath = {};
        track.nativeClapPluginId = {};
        track.nativeClapStateBase64 = {};
        track.nativeLv2Path = {};
        track.nativeLv2PluginId = {};
        track.nativeLv2StateBase64 = {};
        track.nativeVst3Path = {};
        track.nativeVst3PluginId = {};
        track.nativeVst3StateBase64 = {};
        track.nativeMultisamplePath = {};
        track.nativeMultisampleStateBase64 = {};
        track.nativeMultisampleLocator.reset();
        refreshPluginSlotButton();
        return false;
    }

    if (strip.getNativeAuSlot().isLoadedInstrument())
        adoptInstrumentTrackDefaults();
    track.nativeAuIdentifier = juce::String::fromUTF8 (
        strip.getNativeAuSlot().getPluginId().c_str());
    track.nativeAuStateBase64 = {};
    track.nativeClapPath = {};
    track.nativeClapPluginId = {};
    track.nativeClapStateBase64 = {};
    track.nativeLv2Path = {};
    track.nativeLv2PluginId = {};
    track.nativeLv2StateBase64 = {};
    track.nativeVst3Path = {};
    track.nativeVst3PluginId = {};
    track.nativeVst3StateBase64 = {};
    track.nativeMultisamplePath = {};
    track.nativeMultisampleStateBase64 = {};
    track.nativeMultisampleLocator.reset();
    track.pluginDescriptor.reset();
    track.pluginLegacyDescriptionXml.clear();
    track.pluginStateBase64.clear();
    refreshPluginSlotButton();
    return true;
}
#endif // DUSKSTUDIO_HAS_NATIVE_AU

bool ChannelStripComponent::loadBuiltinForChannel (const std::string& unitId)
{
    auto& strip = engine.getChannelStrip (trackIndex);

    closePluginEditor();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    clapEditor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    auEditor.reset();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
    drainMultisampleLoads();
#endif
    pluginEditor.reset();
    pluginEditorOwner = nullptr;
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    remoteForeignEmbed.reset();
   #endif

    closeBuiltinEditorPopup();

    std::string err;
    engine.suspendProcessing();
    const bool ok = strip.loadBuiltin (unitId, err);
    if (ok)
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    engine.resumeProcessing();

    // loadBuiltin evicts every other host before it can fail, so a failure
    // leaves the whole insert empty - drop every persisted reference, not just
    // the built-in pair (matches loadNativeAuForChannel).
    track.pluginDescriptor.reset();
    track.pluginLegacyDescriptionXml.clear();
    track.pluginStateBase64.clear();
    track.nativeClapPath = {};
    track.nativeClapPluginId = {};
    track.nativeClapStateBase64 = {};
    track.nativeLv2Path = {};
    track.nativeLv2PluginId = {};
    track.nativeLv2StateBase64 = {};
    track.nativeVst3Path = {};
    track.nativeVst3PluginId = {};
    track.nativeVst3StateBase64 = {};
    track.nativeAuIdentifier = {};
    track.nativeAuStateBase64 = {};
    track.nativeMultisamplePath = {};
    track.nativeMultisampleStateBase64 = {};
    track.nativeMultisampleLocator.reset();
    track.builtinUnitId.clear();
    track.builtinStateBase64.clear();

    if (! ok)
    {
        std::fprintf (stderr, "[chan builtin] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load built-in unit", unitId + ":\n" + err);
        refreshPluginSlotButton();
        return false;
    }

    if (strip.getBuiltinSlot().isLoadedInstrument())
        adoptInstrumentTrackDefaults();
    track.builtinUnitId = strip.getBuiltinSlot().getPluginId();
    refreshPluginSlotButton();
    return true;
}

void ChannelStripComponent::openEditorForPick()
{
    if (engine.getChannelStrip (trackIndex).isBuiltinLoaded())
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        // The popup toggles, so one already up must not be asked again.
        if (! isBuiltinEditorOpen())
            openBuiltinEditorPopup();
       #endif
        return;
    }
    openPluginEditor();
}

void ChannelStripComponent::syncNativeEditorOwners()
{
    // Dismiss the modal FIRST - it borrows the body by raw pointer, so leaving it
    // showing (or re-showable) past the reset is a second use-after-free.
    [[maybe_unused]] auto dismiss = [this] (auto& body)
    {
        if (pluginEditorModal.getBody() == &body)
            pluginEditorModal.close();
    };
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    syncNativeEditorOwner (clapEditor, dismiss);
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    syncNativeEditorOwner (lv2Editor, dismiss);
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    syncNativeEditorOwner (vst3Editor, dismiss);
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    syncNativeEditorOwner (auEditor, dismiss);
#endif
}

#if DUSKSTUDIO_HAS_MULTISAMPLE
void ChannelStripComponent::dropMultisampleEditor()
{
    multisampleEditorRelease.reset();
    if (multisampleEditor != nullptr && pluginEditorModal.getBody() == multisampleEditor.get())
        pluginEditorModal.closeAndDeleteBodyNow();
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
}

void ChannelStripComponent::syncMultisampleEditorOwner()
{
    if (multisampleEditor == nullptr) { multisampleEditorOwner = nullptr; return; }

    auto* live = engine.getChannelStrip (trackIndex).getNativeMultisampleSlot().getInstance();
    if (live != nullptr && live == multisampleEditorOwner) return;

    // The instance the editor references is gone or was swapped. Dismiss the
    // modal FIRST - it borrows the body by raw pointer, so leaving it showing
    // (or re-showable) past the reset is a second use-after-free.
    dropMultisampleEditor();
}

void ChannelStripComponent::drainMultisampleLoads()
{
    engine.cancelNativeMultisampleLoad (trackIndex);
    engine.getChannelStrip (trackIndex).getNativeMultisampleSlot().drainPendingLoads();
}

bool ChannelStripComponent::loadNativeMultisampleForChannel (const std::filesystem::path& soundfont,
    std::optional<sfz::ManagedSfzLocator> locator, bool openEditor)
{
    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    const bool started = engine.requestNativeMultisampleLoad (trackIndex, soundfont, std::move (locator),
        [safe, openEditor] (bool success, const std::string& error)
        {
            auto* self = safe.getComponent();
            if (self == nullptr) return;
            if (! success)
            {
                showDuskAlert (*self, "Couldn't load soundfont", error.c_str());
                return;
            }
            self->dropPluginEditor (NativeEditorTeardown::Destroy);
            self->adoptInstrumentTrackDefaults();
            self->refreshPluginSlotButton();
            if (openEditor)
            {
                self->closeSfzLibrary();
                self->openEditorForPick();
            }
        }, -1, false, {},
        [safe]
        {
            if (auto* self = safe.getComponent()) self->dropPluginEditor (NativeEditorTeardown::Destroy);
        });
    if (! started)
    {
        showDuskAlert (*this, "Couldn't load soundfont", "The soundfont load could not be queued. Try again after other library work finishes.");
    }
    return started;
}
#endif // DUSKSTUDIO_HAS_MULTISAMPLE

#if DUSKSTUDIO_HAS_NATIVE_UI
namespace
{
NativeDialogBody* nativeDialogOf (const EmbeddedModal& modal)
{
    return modal.isOpen() ? dynamic_cast<NativeDialogBody*> (modal.getBody()) : nullptr;
}
} // namespace
#endif

std::string ChannelStripComponent::ioTitle() const
{
    const std::string name = track.name;
    return (name.empty() ? "Track " + std::to_string (trackIndex + 1) : name) + " \xe2\x80\x94 Input";
}

std::string ChannelStripComponent::ioFieldText (ioconfig::Field field) const
{
    const auto names = [] (const std::vector<midi::MidiDeviceInfo>& devices)
    {
        std::vector<std::string> shown;
        for (const auto& device : devices)
            shown.push_back (device.name);
        return shown;
    };
    const int source = track.inputSource.load (std::memory_order_relaxed);
    switch (field)
    {
        case ioconfig::Field::mode:
            return ioconfig::modeText (shownTrackMode);
        case ioconfig::Field::input:
            return ioconfig::inputText (source, trackIndex);
        case ioconfig::Field::inputR:
            return ioconfig::inputRText (track.inputSourceR.load (std::memory_order_relaxed),
                                         ioconfig::resolvedLeft (source, trackIndex));
        case ioconfig::Field::midiInput:
            return ioconfig::portText (names (engine.getMidiInputDevices()),
                                       track.midiInputIndex.load (std::memory_order_relaxed));
        case ioconfig::Field::midiChannel:
            return ioconfig::channelText (track.midiChannel.load (std::memory_order_relaxed));
        case ioconfig::Field::midiOutput:
            return ioconfig::portText (names (engine.getMidiOutputDevices()),
                                       track.midiOutputIndex.load (std::memory_order_relaxed));
    }
    return {};
}

std::string ChannelStripComponent::ioSummary() const
{
    const int mode = ioconfig::clampMode (track.mode.load (std::memory_order_relaxed));
    if (mode == ioconfig::kMidi)
    {
        const int input = track.midiInputIndex.load (std::memory_order_relaxed);
        const auto& devices = engine.getMidiInputDevices();
        const std::string port = input >= 0 && static_cast<std::size_t> (input) < devices.size()
            ? devices[static_cast<std::size_t> (input)].name : "None";
        return ioconfig::summary (mode, {}, {}, port, ioFieldText (ioconfig::Field::midiChannel));
    }
    return ioconfig::summary (mode, ioFieldText (ioconfig::Field::input),
                              mode == ioconfig::kStereo ? ioFieldText (ioconfig::Field::inputR) : std::string {},
                              {}, {});
}

void ChannelStripComponent::openIoConfigPopup()
{
    if (ioConfigModal.isOpen()) { closeIoConfigPopup(); return; }

    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) topLevel = this;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    imgui::IoConfigContent content;
    content.state = [safe]
    {
        imgui::IoConfigState state;
        auto* self = safe.getComponent();
        if (self == nullptr)
            return state;
        state.title = self->ioTitle();
        state.mode = self->shownTrackMode;
        for (const auto field : ioconfig::kAllFields)
            state.values[(std::size_t) field] = self->ioFieldText (field);
        state.activityLit = self->midiActivityFired;
        state.listOpen = self->ioListOpen;
        return state;
    };
    content.pressed = [safe] (std::optional<ioconfig::Field> field,
                              std::optional<std::chrono::steady_clock::time_point> downAt)
    {
        dusk::callAsync ([safe, field, downAt]
        {
            if (auto* self = safe.getComponent()) self->pressIoField (field, downAt);
        });
    };
    NativeDialogBody::Spec spec;
    spec.className = "dusk-studio-io-config";
    spec.logTag = "io-config";
    spec.title = "Input settings";
    spec.dismissed = [safe] { if (auto* self = safe.getComponent()) self->closeIoConfigPopup(); };
    auto body = std::make_unique<NativeDialogBody> (std::move (spec), imgui::makeIoConfigView (std::move (content)));
    auto* shown = body.get();
    shown->accessibility().setActionHandler ([safe] (const std::string& id, std::uint64_t, a11y::Action action,
                                                     double, const std::string&)
    {
        const auto field = imgui::ioConfigFieldForNode (id);
        if (! field.has_value())
            return a11y::ActionResult::unknownNode;
        if (action != a11y::Action::press && action != a11y::Action::showMenu)
            return a11y::ActionResult::unsupported;
        dusk::callAsync ([safe, field]
        {
            if (auto* self = safe.getComponent()) self->pressIoField (field, std::nullopt);
        });
        return a11y::ActionResult::done;
    });
    ioConfigModal.show (*topLevel, std::move (body), [safe] { if (auto* self = safe.getComponent()) self->closeIoConfigPopup(); },
                        /*dismissOnClickOutside*/ true, /*dismissOnEscape*/ true, kEditorDimAlpha);
    if (! shown->present())
    {
        const auto why = shown->openFailure();
        ioConfigModal.close();
        showDuskAlert (*topLevel, "Input settings",
                       why.empty() ? "The input settings cannot open: the main window is not ready." : why);
        return;
    }
   #else
    showDuskAlert (*topLevel, "Input settings", "This build leaves out the native UI the input settings draw in.");
   #endif
}

void ChannelStripComponent::closeIoConfigPopup()
{
    if (ioListOpen.has_value())
        dismissContextMenu();
    ioConfigModal.close();
}

void ChannelStripComponent::pressIoField (std::optional<ioconfig::Field> field,
                                          std::optional<std::chrono::steady_clock::time_point> downAt)
{
    // The dialog sees a press a little after the window's watch for presses outside the
    // menu has, so the list can have closed just before the press that closed it.
    static constexpr auto kSeenLate = std::chrono::milliseconds (250);
    auto open = ioListOpen;
    if (open.has_value())
        dismissContextMenu();
    else if (downAt.has_value() && ioListDismissed.has_value() && ioListDismissedAt + kSeenLate >= *downAt)
        open = ioListDismissed;
    ioListDismissed.reset();
    if (field.has_value() && field != open)
        openIoList (*field);
}

void ChannelStripComponent::openIoList (ioconfig::Field field)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* body = nativeDialogOf (ioConfigModal);
    const auto laid = ioconfig::layout (shownTrackMode);
    const auto* row = laid.row (field);
    if (body == nullptr || row == nullptr)
        return;

    const int source = track.inputSource.load (std::memory_order_relaxed);
    const int captureWidth = session.deviceCaptureChannels.load (std::memory_order_relaxed);
    const auto names = [] (const std::vector<midi::MidiDeviceInfo>& devices)
    {
        std::vector<std::string> shown;
        for (const auto& device : devices)
            shown.push_back (device.name);
        return shown;
    };
    dusk::MenuModel menu;
    switch (field)
    {
        case ioconfig::Field::mode:
            menu = ioconfig::modeMenu (shownTrackMode);
            break;
        case ioconfig::Field::input:
            menu = ioconfig::inputMenu (source, trackIndex, Session::kNumTracks, captureWidth);
            break;
        case ioconfig::Field::inputR:
            menu = ioconfig::inputRMenu (track.inputSourceR.load (std::memory_order_relaxed),
                                         ioconfig::resolvedLeft (source, trackIndex), Session::kNumTracks, captureWidth);
            break;
        case ioconfig::Field::midiInput:
            menu = ioconfig::portMenu (names (engine.getMidiInputDevices()),
                                       track.midiInputIndex.load (std::memory_order_relaxed));
            break;
        case ioconfig::Field::midiChannel:
            menu = ioconfig::channelMenu (track.midiChannel.load (std::memory_order_relaxed));
            break;
        case ioconfig::Field::midiOutput:
            menu = ioconfig::portMenu (names (engine.getMidiOutputDevices()),
                                       track.midiOutputIndex.load (std::memory_order_relaxed));
            break;
    }

    ioListOpen = field;
    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    body->dropList (std::move (menu), row->box.x, row->box.y, row->box.y + row->box.height, [safe, field] (int id)
    {
        auto* self = safe.getComponent();
        if (self == nullptr)
            return;
        self->ioListOpen.reset();
        if (id != 0)
        {
            self->chooseIoValue (field, id);
            return;
        }
        self->ioListDismissed = field;
        self->ioListDismissedAt = std::chrono::steady_clock::now();
    });
   #else
    (void) field;
   #endif
}

void ChannelStripComponent::chooseIoValue (ioconfig::Field field, int id)
{
    switch (field)
    {
        case ioconfig::Field::mode:
            chooseTrackMode (ioconfig::modeFor (id));
            break;
        case ioconfig::Field::input:
            track.inputSource.store (ioconfig::sourceFor (id), std::memory_order_relaxed);
            break;
        case ioconfig::Field::inputR:
            track.inputSourceR.store (ioconfig::sourceFor (id), std::memory_order_relaxed);
            break;
        case ioconfig::Field::midiInput:
        {
            // The identifier goes with the index, so a saved session records which
            // device this was rather than where it sat in the list.
            const int index = ioconfig::portFor (id);
            const auto& inputs = engine.getMidiInputDevices();
            track.midiInputIndex.store (index, std::memory_order_relaxed);
            if (index >= 0 && index < (int) inputs.size())
                track.midiInputIdentifier = inputs[(std::size_t) index].identifier;
            else
                track.midiInputIdentifier.clear();
            break;
        }
        case ioconfig::Field::midiChannel:
            track.midiChannel.store (ioconfig::channelFor (id), std::memory_order_relaxed);
            break;
        case ioconfig::Field::midiOutput:
        {
            const int index = ioconfig::portFor (id);
            const auto& outputs = engine.getMidiOutputDevices();
            track.midiOutputIndex.store (index, std::memory_order_relaxed);
            if (index >= 0 && index < (int) outputs.size())
            {
                track.midiOutputIdentifier = outputs[(std::size_t) index].identifier;
                // Opened now, so the first audio-thread emission does not race a
                // synchronous ALSA snd_seq_connect.
                engine.ensureMidiOutputOpen (index);
            }
            else
            {
                track.midiOutputIdentifier.clear();
            }
            break;
        }
    }
}

bool ChannelStripComponent::openIoConfigPopupForCapture (int mode)
{
    closeIoConfigPopup();
    chooseTrackMode (std::clamp (mode, 0, 2));
    openIoConfigPopup();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return nativeDialogOf (ioConfigModal) != nullptr && nativeDialogOf (ioConfigModal)->nativeWindow() != nullptr;
   #else
    return false;
   #endif
}

bool ChannelStripComponent::captureIoConfigPopup (const std::string& capturePath)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (auto* body = nativeDialogOf (ioConfigModal))
        if (auto* window = body->nativeWindow())
        {
            window->captureNextFrameTo (capturePath);
            return true;
        }
   #else
    (void) capturePath;
   #endif
    return false;
}

void ChannelStripComponent::closeIoConfigPopupForCapture()
{
    closeIoConfigPopup();
}

bool ChannelStripComponent::midiActivityVisibleForScenario() const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (auto* body = nativeDialogOf (ioConfigModal))
        if (auto* window = body->nativeWindow(); window != nullptr && window->isShown())
            return window->controlRectForScenario ("activity").has_value();
   #endif
    return false;
}

bool ChannelStripComponent::clickIoFieldForScenario (ioconfig::Field field)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (auto* body = nativeDialogOf (ioConfigModal))
        if (auto* window = body->nativeWindow())
            return window->clickControlForScenario (ioconfig::controlName (field));
   #else
    (void) field;
   #endif
    return false;
}

std::vector<int> ChannelStripComponent::ioPointForScenario (const std::string& control) const
{
    auto* top = getTopLevelComponent();
    if (top == nullptr)
        return {};
    if (control == "button")
        return {};
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* body = nativeDialogOf (ioConfigModal);
    if (body == nullptr || ! body->isShowing() || body->nativeWindow() == nullptr)
        return {};
    const auto laid = ioconfig::layout (shownTrackMode);
    std::optional<ioconfig::Rect> target;
    if (control == "title")
        target = ioconfig::Rect { laid.title.x, laid.title.y, std::min (20, laid.title.width), laid.title.height };
    for (const auto& row : laid.rows)
        if (ioconfig::controlName (row.field) == control)
            target = row.box;
    if (! target.has_value())
        return {};
    const auto at = top->getLocalPoint (body, body->getLocalBounds().getTopLeft()
                                                  .translated (target->x + target->width / 2,
                                                               target->y + target->height / 2));
    return { at.x, at.y };
   #else
    return {};
   #endif
}

void ChannelStripComponent::showHardwareInsertPanel()
{
    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr)
        return;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    closeHardwareInsertPanel();
    auto& devices = engine.getDeviceManager();
    auto controller = std::make_shared<hwinsert::Controller> (
        track.hardwareInsert, [&devices] { return hwinsert::channelsOf (devices); },
        track.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Mono);
    controller->follow (devices);

    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    const auto close = [safe] { if (auto* self = safe.getComponent()) self->closeHardwareInsertPanel(); };
    imgui::HardwareInsertPanel::Host host;
    host.dropList = [safe] (dusk::MenuModel menu, int x, int boxTop, int boxBottom, std::function<void (int)> picked)
    {
        auto* self = safe.getComponent();
        if (auto* body = self != nullptr ? nativeDialogOf (self->hardwareInsertModal) : nullptr)
            body->dropList (std::move (menu), x, boxTop, boxBottom, std::move (picked));
    };
    host.closeList = [] { dismissContextMenu(); };
    host.finished = close;
    hardwareInsertPanel = imgui::HardwareInsertPanel::create (std::move (controller), true, std::move (host));

    NativeDialogBody::Spec spec;
    spec.className = "dusk-studio-hardware-insert";
    spec.logTag = "hardware-insert";
    spec.title = "Hardware insert";
    spec.dismissed = close;
    auto body = std::make_unique<NativeDialogBody> (std::move (spec), hardwareInsertPanel->makeView());
    auto* shown = body.get();
    hardwareInsertPanel->attachAccessibility (shown->accessibility());
    // Escape is Cancel, as in the panel itself; a click outside keeps the changes, as Done does.
    const auto cancel = [safe]
    {
        if (auto* self = safe.getComponent())
        {
            if (self->hardwareInsertPanel != nullptr)
                self->hardwareInsertPanel->controller().revert();
            self->closeHardwareInsertPanel();
        }
    };
    hardwareInsertModal.show (*topLevel, std::move (body), cancel,
                              /*dismissOnClickOutside*/ true, /*dismissOnEscape*/ true, kEditorDimAlpha,
                              /*hidePluginEditors*/ true, /*useOverlay*/ true, /*forwardShortcuts*/ true, close);
    if (! shown->present())
    {
        const auto why = shown->openFailure();
        closeHardwareInsertPanel();
        showDuskAlert (*topLevel, "Hardware insert",
                       why.empty() ? "The hardware insert panel cannot open: the main window is not ready." : why);
    }
   #else
    showDuskAlert (*topLevel, "Hardware insert", "This build leaves out the native UI the hardware insert panel draws in.");
   #endif
}

void ChannelStripComponent::closeHardwareInsertPanel()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (hardwareInsertPanel != nullptr && hardwareInsertPanel->listOpen().has_value())
        dismissContextMenu();
   #endif
    hardwareInsertPanel.reset();
    hardwareInsertModal.close();
    refreshPluginSlotButton();
}

bool ChannelStripComponent::openHardwareInsertForScenario()
{
    openHardwareInsertEditor();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return nativeDialogOf (hardwareInsertModal) != nullptr && nativeDialogOf (hardwareInsertModal)->nativeWindow() != nullptr;
   #else
    return false;
   #endif
}

std::vector<int> ChannelStripComponent::hardwareInsertPointForScenario (const std::string& control) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* top = getTopLevelComponent();
    auto* body = nativeDialogOf (hardwareInsertModal);
    if (top == nullptr || hardwareInsertPanel == nullptr || body == nullptr || ! body->isShowing()
        || body->nativeWindow() == nullptr)
        return {};
    // "name@fraction" is a point at that fraction across the control, for a slider.
    const auto split = control.find ('@');
    const auto name = control.substr (0, split);
    const double across = split == std::string::npos ? 0.5 : std::clamp (std::atof (control.c_str() + split + 1), 0.0, 1.0);
    const auto laid = hardwareInsertPanel->layout();
    std::optional<hwinsert::Rect> target;
    if (name == "title")
        target = hwinsert::Rect { laid.title.x, laid.title.y, std::min (20, laid.title.width), laid.title.height };
    else if (name == "focus")
    {
        if (const auto focused = hardwareInsertPanel->focused())
            target = laid.area (*focused);
    }
    else if (const auto named = hwinsert::controlNamed (name))
        target = laid.area (*named);
    if (! target.has_value())
        return {};
    const auto at = top->getLocalPoint (body, body->getLocalBounds().getTopLeft()
                                                  .translated (target->x + (int) std::lround (target->width * across),
                                                               target->y + target->height / 2));
    return { at.x, at.y };
   #else
    (void) control;
    return {};
   #endif
}

bool ChannelStripComponent::openHardwareInsertForCapture()
{
    if (! hardwareInsertEnabledBeforeCapture.has_value())
        hardwareInsertEnabledBeforeCapture = track.hardwareInsert.enabled.load (std::memory_order_relaxed);
    showHardwareInsertPanel();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return nativeDialogOf (hardwareInsertModal) != nullptr && nativeDialogOf (hardwareInsertModal)->nativeWindow() != nullptr;
   #else
    return false;
   #endif
}

bool ChannelStripComponent::captureHardwareInsert (const std::string& capturePath)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (auto* body = nativeDialogOf (hardwareInsertModal))
        if (auto* window = body->nativeWindow())
        {
            window->captureNextFrameTo (capturePath);
            return true;
        }
   #else
    (void) capturePath;
   #endif
    return false;
}

void ChannelStripComponent::closeHardwareInsertForCapture()
{
    closeHardwareInsertPanel();
    if (const auto before = std::exchange (hardwareInsertEnabledBeforeCapture, std::nullopt))
        track.hardwareInsert.enabled.store (*before, std::memory_order_relaxed);
}

namespace
{
// The freeze render on the engine, through a BounceEngine of its own.
class EngineFreeze final : public freeze::Render
{
public:
    EngineFreeze (AudioEngine& e, Session& s, int track) : engine (e), session (s), trackIndex (track) {}

    std::string prepare() override
    {
        if (engine.freezePrepare (trackIndex, outFile, lenSamples))
            return {};
        const auto why = engine.getLastFreezeError().toStdString();
        return ! why.empty() ? why : "The track cannot be frozen.";
    }

    std::string start() override
    {
        bounce = std::make_unique<BounceEngine> (engine, session, appconfig::getOfflineRenderQuality());
        if (bounce->startFreeze (trackIndex, outFile, lenSamples, engine.getCurrentSampleRate()))
            return {};
        const auto why = bounce->getLastError();
        return ! why.empty() ? why : "A render is already in progress.";
    }

    bool running() const override { return bounce != nullptr && bounce->isRendering(); }
    float progress() const override { return bounce != nullptr ? bounce->getProgress() : 0.0f; }
    std::string error() const override
    {
        return bounce != nullptr ? bounce->getLastError() : "The freeze render did not start.";
    }
    bool cancelled() const override { return error() == BounceEngine::kCancelledError; }
    void cancel() override
    {
        if (bounce != nullptr)
            bounce->cancel();
    }
    void commit() override { engine.commitFreeze (trackIndex, outFile, lenSamples); }

private:
    AudioEngine& engine;
    Session& session;
    int trackIndex;
    juce::File outFile;
    std::int64_t lenSamples = 0;
    std::unique_ptr<BounceEngine> bounce;
};
} // namespace

void ChannelStripComponent::showFreezePanel()
{
    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr)
        return;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    freezeModal.closeAndDeleteBodyNow();
    const std::string name = track.name;
    auto run = std::make_shared<freeze::Controller> (
        std::make_unique<EngineFreeze> (engine, session, trackIndex),
        name.empty() ? "Track " + std::to_string (trackIndex + 1) : name,
        track.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi);
    run->begin();
    run->pollOnTimer();
    freezeRun = run;

    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    const auto pressed = [safe]
    {
        dusk::callAsync ([safe] { if (auto* self = safe.getComponent()) self->pressFreezeButton(); });
    };
    NativeDialogBody::Spec spec;
    spec.className = "dusk-studio-freeze";
    spec.logTag = "freeze";
    spec.title = "Freeze";
    // Only when the child has closed under the dialog, which leaves no button to press.
    spec.dismissed = [safe] { if (auto* self = safe.getComponent()) self->closeFreezePanel(); };
    spec.render = run;
    auto body = std::make_unique<NativeDialogBody> (std::move (spec), imgui::makeFreezeView (run, pressed));
    auto* shown = body.get();
    imgui::attachFreezeAccessibility (shown->accessibility(), run, pressed);
    run.reset();
    // No press outside and no Escape dismisses the modal: only the panel's button ends
    // it, so a render is cancelled first rather than torn down under its worker.
    freezeModal.show (*topLevel, std::move (body), {}, false, false);
    if (! shown->present())
    {
        const auto why = shown->openFailure();
        closeFreezePanel();
        showDuskAlert (*topLevel, "Freeze",
                       why.empty() ? "The freeze panel cannot open: the main window is not ready." : why);
    }
   #else
    showDuskAlert (*topLevel, "Freeze", "This build leaves out the native UI the freeze panel draws in.");
   #endif
}

void ChannelStripComponent::pressFreezeButton()
{
    if (const auto run = freezeRun.lock(); run != nullptr && run->press())
        closeFreezePanel();
}

void ChannelStripComponent::closeFreezePanel()
{
    freezeModal.close();
}

std::vector<int> ChannelStripComponent::freezePointForScenario (const std::string& control) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* top = getTopLevelComponent();
    auto* body = nativeDialogOf (freezeModal);
    auto* window = body != nullptr ? body->nativeWindow() : nullptr;
    const auto run = freezeRun.lock();
    if (top == nullptr || run == nullptr || window == nullptr || ! body->isShowing())
        return {};
    std::optional<freeze::Rect> target;
    if (control == "focus")
    {
        if (window->controlRectForScenario ("focus").has_value())
            target = freeze::layout().button;
    }
    else
    {
        target = freeze::controlNamed (*run, control);
    }
    if (! target.has_value())
        return {};
    const auto at = top->getLocalPoint (body, body->getLocalBounds().getTopLeft()
                                                  .translated (target->x + target->width / 2,
                                                               target->y + target->height / 2));
    return { at.x, at.y };
   #else
    (void) control;
    return {};
   #endif
}

void ChannelStripComponent::handleFreezeClick()
{
    // Freeze/unfreeze rebuild playback and the freeze render detaches the
    // audio callback - mid-take that kills the recording, mid-playback it
    // glitches. Same isStopped gate as the other offline operations.
    if (! engine.getTransport().isStopped())
    {
        showDuskAlert (*this, "Transport is rolling",
                       "Stop playback or recording before freezing or "
                       "unfreezing a track.");
        return;
    }

    // Unfreeze is cheap (no render) - do it inline and refresh the button.
    if (track.frozen.load (std::memory_order_relaxed))
    {
        engine.unfreezeTrack (trackIndex);
        return;
    }

    // Freeze renders offline; run it async behind a progress + cancel panel so a
    // long render never wedges the UI.
    showFreezePanel();
}

#if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP

#endif

void ChannelStripComponent::closeBuiltinEditorPopup()
{
    closeSfzLibrary();
    if (hooks.closeUnitEditor) hooks.closeUnitEditor (trackIndex);
}

void ChannelStripComponent::closeSfzLibrary()
{
    if (hooks.closeSfzLibrary) hooks.closeSfzLibrary (trackIndex);
}

bool ChannelStripComponent::isSfzLibraryOpen() const noexcept
{
    return hooks.sfzLibraryOpen && hooks.sfzLibraryOpen (trackIndex);
}

void ChannelStripComponent::openSfzLibrary()
{
    if (hooks.openSfzLibrary) hooks.openSfzLibrary (trackIndex);
}

std::unique_ptr<imgui::DuskPanelView> ChannelStripComponent::makeSfzLibraryView()
{
   #if ! (DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_MULTISAMPLE)
    return nullptr;
   #else
    closePluginEditor();
    pluginEditorModal.closeAndDeleteBodyNow();
    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    auto offlineLocator = engine.getSession().track (trackIndex).nativeMultisampleLocator;
    if (const auto* instance = engine.getChannelStrip (trackIndex).getNativeMultisampleSlot().getInstance();
        instance != nullptr && instance->hasLoadedRuntime()) offlineLocator.reset();
    return imgui::makeSfzRepositoryView (engine.getSfzLibrary(),
        [safe] (const auto& pack, const auto& instrument)
        {
            if (auto* self = safe.getComponent())
                self->loadNativeMultisampleForChannel (
                    pack.directory / std::filesystem::u8path (instrument.relativePath), pack.locatorFor (instrument), true);
        },
        [safe]
        {
            if (auto* self = safe.getComponent()) return self->engine.managedSfzInUse();
            return std::vector<sfz::ManagedSfzLocator> {};
        },
        [safe, sourceOpen = sfzSourceOpenForScenario] (const std::string& url)
        {
            if (auto* self = safe.getComponent())
            {
                if (sourceOpen) sourceOpen (url);
                else if (! dusk::desktop::openHttpsUrl (url))
                    showDuskAlert (*self, "SFZ Manager", "The source website could not be opened.");
            }
        },
        [safe]
        {
            auto* self = safe.getComponent();
            if (self == nullptr) return;
            self->closeSfzLibrary();
            sfzlibrary::show (*self,
                [safe] (const auto& file)
                {
                    if (auto* target = safe.getComponent())
                        target->loadNativeMultisampleForChannel (
                            std::filesystem::u8path (file.getFullPathName().toStdString()), {}, true);
                },
                [safe]
                {
                    auto* target = safe.getComponent();
                    if (target == nullptr) return;
                    filebrowser::open (*target, { "Load soundfont (.sfz / .sf2 / .bank.xml)", {}, "*.sfz;*.sf2;*.bank.xml", filebrowser::Mode::Open },
                        [safe] (const auto& file)
                        {
                            if (auto* owner = safe.getComponent(); owner != nullptr
                                && filebrowser::isAcceptableChoice (file.getFullPathName().toStdString(),
                                                                     filebrowser::Mode::Open, false, false))
                            {
                                auto soundfont = file;
                                if (file.getFileName().toLowerCase().endsWith (".bank.xml"))
                                {
                                    const auto bank = AriaBank::tryLoadFromSfz (file);
                                    if (! bank || bank->programs.empty())
                                    {
                                        showDuskAlert (*owner, "Bank load failed", "Bank manifest had no programs.");
                                        return;
                                    }
                                    soundfont = bank->programs.front().sfzFile;
                                }
                                owner->loadNativeMultisampleForChannel (
                                    std::filesystem::u8path (soundfont.getFullPathName().toStdString()), {}, true);
                            }
                        });
                });
        }, std::move (offlineLocator),
        [safe] (const auto& pack, const auto& instrument)
        {
            if (auto* self = safe.getComponent())
            {
                const bool queued = self->engine.requestManagedSfzRelink (self->trackIndex, pack.locatorFor (instrument),
                    [safe] (bool success, std::string error)
                    {
                        if (auto* target = safe.getComponent())
                        {
                            if (! success) { showDuskAlert (*target, "Couldn't relink soundfont", error.c_str()); return; }
                            target->refreshPluginSlotButton();
                            target->closeSfzLibrary();
                            target->openEditorForPick();
                        }
                    }, [safe]
                    {
                        if (auto* target = safe.getComponent()) target->dropPluginEditor (NativeEditorTeardown::Destroy);
                    });
                if (! queued) showDuskAlert (*self, "Couldn't relink soundfont",
                    "Select an installed version of the same pack for an offline slot. Its saved instrument state must be readable.");
            }
        });
   #endif
}

bool ChannelStripComponent::isBuiltinEditorOpen() const noexcept
{
    return hooks.unitEditorOpen && hooks.unitEditorOpen (trackIndex);
}

void ChannelStripComponent::openBuiltinEditorPopup()
{
    if (hooks.toggleUnitEditor) hooks.toggleUnitEditor (trackIndex);
}


void ChannelStripComponent::timerCallback()
{
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_MAC
   #if JUCE_LINUX
    const bool hasRemoteEditorEmbed = remoteEditorEmbed != nullptr;
   #else
    const bool hasRemoteEditorEmbed = remoteForeignEmbed != nullptr;
   #endif
    if (hasRemoteEditorEmbed && pluginSlot.wasCrashed())
        closePluginEditor();
   #endif

    // A native editor that was covered during peer recreation must stay behind
    // that cover. Reopen only after every modal has gone, and consume the request
    // before attempting so a failed attach cannot retry forever.
    if (nativeEditorReopenPending && EmbeddedModal::activeModalStack().empty())
    {
        nativeEditorReopenPending = false;
        openPluginEditor();
    }

    midiActivityFired = consoleModel.channel (trackIndex).midiActivity;
}

void ChannelStripComponent::chooseTrackMode (int chosen)
{
    // Stored as an int on the Track so the audio thread can read it lock-free.
    const int mode = jlimit (0, 2, chosen);

    const int currentMode = track.mode.load (std::memory_order_relaxed);
    if (engine.getTransport().isRecording() && mode != currentMode)
    {
        showTrackMode (currentMode);
        showDuskAlert (*this, "Recording in progress",
                        "Stop recording before changing this track's mode.");
        return;
    }

    // A frozen track is locked to its current mode - its baked WAV + bypassed
    // DSP assume it. Block ANY change until the user unfreezes. Audio tracks freeze too now, so this
    // must restore Mono/Stereo, not hardcode MIDI.
    if (track.frozen.load (std::memory_order_relaxed) && mode != currentMode)
    {
        showTrackMode (currentMode);
        showDuskAlert (*this, "Track is frozen",
                        "Unfreeze this track before changing its mode.");
        return;
    }

    // Auto-unload a mode-mismatched plugin: the picker filter prevents
    // loading the wrong type in the first place, but flipping a track's
    // mode after-the-fact bypasses that gate and would leave the strip
    // with a plugin that's silent (effect on a MIDI strip ignores MIDI
    // and processes silence; instrument on an audio strip ignores audio
    // input). Unloading here keeps the rule consistent and avoids the
    // confusing-silence trap. Editor goes with the slot via
    // unloadPluginSlot, which closes the modal first.
    if (pluginSlot.isLoaded())
    {
        const bool willBeMidi   = (mode == (int) Track::Mode::Midi);
        const bool isInstrument = pluginSlot.isLoadedPluginInstrument();
        if (willBeMidi != isInstrument)
            unloadPluginSlot();
    }
    else if (engine.getChannelStrip (trackIndex).isNativeClapLoaded()
              || engine.getChannelStrip (trackIndex).isNativeLv2Loaded()
              || engine.getChannelStrip (trackIndex).isNativeVst3Loaded()
              || engine.getChannelStrip (trackIndex).isNativeAuLoaded()
              || engine.getChannelStrip (trackIndex).isNativeMultisampleLoaded()
              || engine.getChannelStrip (trackIndex).isBuiltinLoaded())
    {
        // Same mode/kind matching as the JUCE slot above: a native EFFECT can't
        // ride a MIDI strip, a native INSTRUMENT can't ride an audio strip.
        const bool willBeMidi   = (mode == (int) Track::Mode::Midi);
        const bool isInstrument = engine.getChannelStrip (trackIndex).insertIsNativeInstrument();
        if (willBeMidi != isInstrument)
            unloadPluginSlot();
    }

    track.mode.store (mode, std::memory_order_relaxed);
    showTrackMode (mode);
}

void ChannelStripComponent::showTrackMode (int mode)
{
    shownTrackMode = mode;
    refreshPluginSlotButton();
    // The open input settings grow or shrink with the rows the mode shows, then
    // re-centre: EmbeddedModal centres only at show() time. A list open for a row
    // the new mode may not have closes.
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (auto* body = nativeDialogOf (ioConfigModal))
    {
        if (ioListOpen.has_value())
            dismissContextMenu();
        if (body->followView())
            ioConfigModal.recenterBody();
    }
   #endif
    resized();
    repaint();
}


} // namespace duskstudio
