#include "IoPanel.h"

#include "../a11y/AccessibilityBridge.h"
#include "../imgui/DuskPanelWindow.h"
#include "../imgui/IoConfigView.h"
#include "../../engine/AudioEngine.h"
#include "../../engine/builtin/BuiltinRegistry.h"
#include "../../foundation/MessageThread.h"
#include "../../session/Session.h"

#include <algorithm>
#include <utility>

namespace duskstudio::console
{
namespace
{
// The shell's dim behind the dialog, as behind the module editors.
constexpr float kDimAlpha = 0.82f;

std::vector<std::string> namesOf (const std::vector<midi::MidiDeviceInfo>& devices)
{
    std::vector<std::string> names;
    names.reserve (devices.size());
    for (const auto& device : devices)
        names.push_back (device.name);
    return names;
}

std::vector<std::string> identifiersOf (const std::vector<midi::MidiDeviceInfo>& devices)
{
    std::vector<std::string> ids;
    ids.reserve (devices.size());
    for (const auto& device : devices)
        ids.push_back (device.identifier);
    return ids;
}

bool validTrack (int track) noexcept
{
    return track >= 0 && track < Session::kNumTracks;
}

// A saved plug-in ID alone does not tell us whether the insert is an instrument.
bool waitingForPluginKind ([[maybe_unused]] const ChannelStrip& strip)
{
   #if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (strip.hasPendingNativeClapRestore()) return true;
   #endif
   #if DUSKSTUDIO_HAS_NATIVE_LV2
    if (strip.hasPendingNativeLv2Restore()) return true;
   #endif
   #if DUSKSTUDIO_HAS_NATIVE_VST3
    if (strip.hasPendingNativeVst3Restore()) return true;
   #endif
   #if DUSKSTUDIO_HAS_NATIVE_AU
    if (strip.hasPendingNativeAuRestore()) return true;
   #endif
    return false;
}
} // namespace

IoPanel::IoPanel (Session& s, AudioEngine& e, EditorShell sh, IoPanelHooks h)
    : session (s), engine (e), shell (std::move (sh)), hooks (std::move (h)), dialog (shell)
{
    // The engine rebuilds its MIDI device lists on a hot-plug.
    engine.addChangeCallback (this, [this] { resolvePorts(); });
    resolvePorts();
}

IoPanel::~IoPanel()
{
    engine.removeChangeCallback (this);
    if (lists.open().has_value())
        dialog.closeList();
    dialog.close();
}

ioconfig::TrackIo IoPanel::trackIo (int track) const
{
    const auto& source = session.track (track);
    ioconfig::TrackIo io;
    io.track = track;
    io.mode = ioconfig::clampMode (source.mode.load (std::memory_order_relaxed));
    io.source = source.inputSource.load (std::memory_order_relaxed);
    io.sourceR = source.inputSourceR.load (std::memory_order_relaxed);
    io.midiInput = source.midiInputIndex.load (std::memory_order_relaxed);
    io.midiChannel = source.midiChannel.load (std::memory_order_relaxed);
    io.midiOutput = source.midiOutputIndex.load (std::memory_order_relaxed);
    return io;
}

std::vector<std::string> IoPanel::inputPorts() const { return namesOf (engine.getMidiInputDevices()); }
std::vector<std::string> IoPanel::outputPorts() const { return namesOf (engine.getMidiOutputDevices()); }

std::string IoPanel::summary (int track) const
{
    return validTrack (track) ? ioconfig::summary (trackIo (track), inputPorts()) : std::string {};
}

std::string IoPanel::fieldText (int track, ioconfig::Field field) const
{
    return validTrack (track) ? ioconfig::fieldText (trackIo (track), field, inputPorts(), outputPorts())
                              : std::string {};
}

bool IoPanel::open (int track)
{
    if (! validTrack (track) || isOpen (track)) return false;
    close();

    const auto guard = std::weak_ptr<char> (alive);
    imgui::IoConfigContent content;
    // Raw `this` behind the guard: the retired window can draw once more after this goes.
    content.state = [this, guard, track]
    {
        imgui::IoConfigState state;
        if (guard.expired()) return state;
        const auto io = trackIo (track);
        const auto ins = inputPorts();
        const auto outs = outputPorts();
        state.title = ioconfig::title (session.track (track).name, track);
        state.mode = io.mode;
        for (const auto field : ioconfig::kAllFields)
            state.values[(std::size_t) field] = ioconfig::fieldText (io, field, ins, outs);
        state.activityLit = hooks.midiActivity && hooks.midiActivity (track);
        state.listOpen = lists.open();
        return state;
    };
    content.pressed = [this, guard] (std::optional<ioconfig::Field> field,
                                     std::optional<std::chrono::steady_clock::time_point> downAt)
    {
        dusk::callAsync ([this, guard, field, downAt]
        {
            if (! guard.expired()) press (field, downAt);
        });
    };

    PanelDialog::Spec spec;
    spec.editor = { EditorKind::channelInput, track };
    spec.className = "dusk-studio-io-config";
    spec.logTag = "io-config";
    spec.title = "Input settings";
    spec.dismissed = [this, track]
    {
        if (hooks.dismissed) hooks.dismissed (track);
    };
    dialog.build (std::move (spec), imgui::makeIoConfigView (std::move (content)));
    if (auto* bridge = dialog.accessibility())
        bridge->setActionHandler ([this, guard] (const std::string& id, std::uint64_t, a11y::Action action,
                                                 double, const std::string&)
        {
            const auto field = imgui::ioConfigFieldForNode (id);
            if (! field.has_value())
                return a11y::ActionResult::unknownNode;
            if (action != a11y::Action::press && action != a11y::Action::showMenu)
                return a11y::ActionResult::unsupported;
            dusk::callAsync ([this, guard, field]
            {
                if (! guard.expired()) press (field, std::nullopt);
            });
            return a11y::ActionResult::done;
        });

    lists.reset();
    shownTrack = track;
    if (dialog.open (kDimAlpha))
        return true;
    shownTrack.reset();
    const auto why = dialog.failure();
    if (shell.alert)
        shell.alert ("Input settings",
                     why.empty() ? "The input settings cannot open: the main window is not ready." : why);
    return false;
}

void IoPanel::close()
{
    if (lists.open().has_value())
        dialog.closeList();
    lists.reset();
    shownTrack.reset();
    dialog.close();
}

bool IoPanel::isOpen (int track) const
{
    return shownTrack == track && dialog.isOpen();
}

void IoPanel::setShown (bool shown)
{
    dialog.setShown (shown);
}

bool IoPanel::offerKey (const std::string& description, std::uint32_t character)
{
    return dialog.offerKey (description, character);
}

void IoPanel::press (std::optional<ioconfig::Field> field,
                     std::optional<std::chrono::steady_clock::time_point> downAt)
{
    if (! shownTrack.has_value() || ! dialog.isOpen()) return;
    if (const auto next = lists.press (field, downAt, [this] { dialog.closeList(); }))
        openList (*next);
}

void IoPanel::openList (ioconfig::Field field)
{
    if (! shownTrack.has_value()) return;
    const int track = *shownTrack;
    const auto io = trackIo (track);
    const auto laid = ioconfig::layout (io.mode);
    const auto* row = laid.row (field);
    if (row == nullptr) return;

    auto menu = ioconfig::menu (io, field, Session::kNumTracks,
                                session.deviceCaptureChannels.load (std::memory_order_relaxed),
                                inputPorts(), outputPorts());
    lists.opened (field);
    dialog.dropList (std::move (menu), { row->box.x, row->box.y, row->box.y + row->box.height },
                     [this, guard = std::weak_ptr<char> (alive), field, track] (int id)
    {
        if (guard.expired()) return;
        lists.closed (field, id != 0);
        if (id != 0 && shownTrack == track)
            choose (field, id);
    });
}

void IoPanel::choose (ioconfig::Field field, int id)
{
    if (! shownTrack.has_value()) return;
    const int track = *shownTrack;
    auto& target = session.track (track);
    switch (field)
    {
        case ioconfig::Field::mode:
            chooseMode (track, ioconfig::modeFor (id));
            break;
        case ioconfig::Field::input:
            target.inputSource.store (ioconfig::sourceFor (id), std::memory_order_relaxed);
            break;
        case ioconfig::Field::inputR:
            target.inputSourceR.store (ioconfig::sourceFor (id), std::memory_order_relaxed);
            break;
        case ioconfig::Field::midiInput:
            setMidiInput (track, ioconfig::portFor (id));
            break;
        case ioconfig::Field::midiChannel:
            target.midiChannel.store (ioconfig::channelFor (id), std::memory_order_relaxed);
            break;
        case ioconfig::Field::midiOutput:
        {
            const int index = ioconfig::portFor (id);
            const auto& outputs = engine.getMidiOutputDevices();
            target.midiOutputIndex.store (index, std::memory_order_relaxed);
            if (index >= 0 && index < (int) outputs.size())
            {
                target.midiOutputIdentifier = outputs[(std::size_t) index].identifier;
                // Opened now, so the first audio-thread emission does not race a
                // synchronous ALSA snd_seq_connect.
                engine.ensureMidiOutputOpen (index);
            }
            else
            {
                target.midiOutputIdentifier.clear();
            }
            break;
        }
    }
}

// The identifier goes with the index, so a saved session records which device this
// was rather than where it sat in the list.
void IoPanel::setMidiInput (int track, int index)
{
    auto& target = session.track (track);
    const auto& inputs = engine.getMidiInputDevices();
    target.midiInputIndex.store (index, std::memory_order_relaxed);
    if (index >= 0 && index < (int) inputs.size())
        target.midiInputIdentifier = inputs[(std::size_t) index].identifier;
    else
        target.midiInputIdentifier.clear();
}

bool IoPanel::insertIsInstrument (int track, bool& loaded) const
{
    const auto& strip = engine.getChannelStrip (track);
    const auto& slot = strip.getPluginSlot();
    if (slot.isLoaded())
    {
        loaded = true;
        return slot.isLoadedPluginInstrument();
    }
    loaded = strip.isNativeClapLoaded() || strip.isNativeLv2Loaded() || strip.isNativeVst3Loaded()
          || strip.isNativeAuLoaded() || strip.isNativeMultisampleLoaded() || strip.isBuiltinLoaded();
    return loaded && strip.insertIsNativeInstrument();
}

void IoPanel::chooseMode (int track, int chosen)
{
    if (! validTrack (track)) return;
    auto& target = session.track (track);
    const int mode = ioconfig::clampMode (chosen);
    const int current = target.mode.load (std::memory_order_relaxed);
    if (const auto refusal = ioconfig::modeRefusal (current, mode, engine.getTransport().isRecording(),
                                                    target.frozen.load (std::memory_order_relaxed)))
    {
        if (shell.alert) shell.alert (refusal->title, refusal->message);
        return;
    }

    // Picking the mode after a plug-in loaded goes round the picker's filter, which
    // would leave an insert that plays silence.
    bool loaded = false;
    const bool instrument = insertIsInstrument (track, loaded);
    auto& strip = engine.getChannelStrip (track);
    if ((mode == ioconfig::kMidi) != (current == ioconfig::kMidi))
    {
        const bool pendingBuiltin = ! loaded && strip.hasPendingBuiltinRestore();
        const auto* unit = pendingBuiltin ? builtin::findUnit (target.builtinUnitId) : nullptr;
        bool waitForRestore = (! loaded && waitingForPluginKind (strip)) || (pendingBuiltin && unit == nullptr);
       #if DUSKSTUDIO_HAS_MULTISAMPLE
        const bool pendingSoundfont = mode != ioconfig::kMidi && engine.hasPendingMultisampleLoad (track);
        waitForRestore = waitForRestore || (pendingSoundfont && strip.nativeMultisampleReloadFailed());
       #endif
        if (waitForRestore)
        {
            if (shell.alert)
                shell.alert ("Insert still loading",
                             "Let the insert finish loading before switching between audio and MIDI. "
                             "Start the audio device if it is stopped.");
            return;
        }
        if (unit != nullptr && ioconfig::modeUnloadsInsert (mode, unit->isInstrument))
        {
            strip.unloadBuiltin();
            target.builtinUnitId.clear();
            target.builtinStateBase64.clear();
        }
       #if DUSKSTUDIO_HAS_MULTISAMPLE
        if (pendingSoundfont) engine.cancelNativeMultisampleLoad (track);
       #endif
        strip.getPluginSlot().cancelPendingLoad();
    }
    if (loaded && ioconfig::modeUnloadsInsert (mode, instrument) && hooks.unloadInsert)
        hooks.unloadInsert (track);

    if (mode == ioconfig::kMidi && mode != current)
    {
        target.hardwareInsert.savedSelection = HardwareInsertParams::Selection::Automatic;
        target.hardwareInsert.enabled.store (false, std::memory_order_relaxed);
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    }

    target.mode.store (mode, std::memory_order_relaxed);
    // A list open for a row the new mode may not have closes.
    if (shownTrack == track && lists.open().has_value())
        dialog.closeList();
    if (hooks.modeChanged) hooks.modeChanged (track);
}

void IoPanel::adoptInstrumentDefaults (int track)
{
    if (! validTrack (track)) return;
    auto& target = session.track (track);
    if (target.mode.load (std::memory_order_relaxed) != ioconfig::kMidi)
        chooseMode (track, ioconfig::kMidi);

    // No MIDI input bound yet? Route the virtual keyboard so the freshly loaded
    // instrument plays without a hunt through the input list.
    if (target.midiInputIndex.load (std::memory_order_relaxed) < 0)
    {
        const int keyboard = engine.getVirtualKeyboardInputIndex();
        if (keyboard >= 0)
        {
            setMidiInput (track, keyboard);
            // IN defaults off so a live audio input cannot feed back through the
            // master. A MIDI track's cannot, and without IN the keyboard bound here
            // plays nothing.
            target.inputMonitor.store (true, std::memory_order_relaxed);
        }
    }
}

void IoPanel::resolvePorts()
{
    const auto inputs = identifiersOf (engine.getMidiInputDevices());
    const auto outputs = identifiersOf (engine.getMidiOutputDevices());
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& track = session.track (t);
        track.midiInputIndex.store (ioconfig::resolvePort (track.midiInputIdentifier,
                                                           track.midiInputIndex.load (std::memory_order_relaxed),
                                                           inputs),
                                    std::memory_order_relaxed);
        track.midiOutputIndex.store (ioconfig::resolvePort (track.midiOutputIdentifier,
                                                            track.midiOutputIndex.load (std::memory_order_relaxed),
                                                            outputs),
                                     std::memory_order_relaxed);
    }
}

bool IoPanel::clickFieldForScenario (ioconfig::Field field)
{
    auto* window = dialog.window();
    return window != nullptr && window->clickControlForScenario (ioconfig::controlName (field));
}

std::vector<int> IoPanel::pointForScenario (const std::string& control) const
{
    auto* window = dialog.window();
    if (window == nullptr || ! window->isShown() || ! shownTrack.has_value()) return {};
    const auto laid = ioconfig::layout (trackIo (*shownTrack).mode);
    std::optional<ioconfig::Rect> target;
    if (control == "title")
        target = ioconfig::Rect { laid.title.x, laid.title.y, std::min (20, laid.title.width), laid.title.height };
    for (const auto& row : laid.rows)
        if (ioconfig::controlName (row.field) == control)
            target = row.box;
    if (! target.has_value()) return {};
    return dialog.windowPointForScenario (target->x + target->width / 2, target->y + target->height / 2);
}

bool IoPanel::activityVisibleForScenario() const
{
    auto* window = dialog.window();
    return window != nullptr && window->isShown() && window->controlRectForScenario ("activity").has_value();
}

bool IoPanel::activityLitForScenario (int track) const
{
    return validTrack (track) && hooks.midiActivity && hooks.midiActivity (track);
}
} // namespace duskstudio::console
