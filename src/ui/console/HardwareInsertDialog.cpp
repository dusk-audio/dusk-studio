#include "HardwareInsertDialog.h"

#include "../HardwareInsertModel.h"
#include "../imgui/DuskPanelWindow.h"
#include "../imgui/HardwareInsertView.h"
#include "../../engine/AudioEngine.h"
#include "../../foundation/MessageThread.h"
#include "../../session/Session.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace duskstudio::console
{
namespace
{
constexpr float kDimAlpha = 0.82f;
} // namespace

HardwareInsertDialog::HardwareInsertDialog (Session& s, AudioEngine& e, EditorShell sh, HardwareInsertHooks h)
    : session (s), engine (e), shell (std::move (sh)), hooks (std::move (h)), dialog (shell)
{
}

HardwareInsertDialog::~HardwareInsertDialog()
{
    close();
}

void HardwareInsertDialog::engage (int track)
{
    if (track < 0 || track >= Session::kNumTracks) return;
    auto& source = session.track (track);
    const bool frozenMidi = source.frozen.load (std::memory_order_relaxed)
                         && source.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi;
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    // A frozen MIDI track can still be restoring its instrument for unfreeze.
    if (! frozenMidi) engine.cancelNativeMultisampleLoad (track);
   #endif
    auto& strip = engine.getChannelStrip (track);
    auto& slot = strip.getPluginSlot();
    slot.cancelPendingLoad();
    // Live inserts can stay behind the hardware. A saved reference alone would
    // take the routing back on a machine with the missing host.
    const bool live = strip.isNativeClapLoaded() || strip.isNativeLv2Loaded()
                   || strip.isNativeVst3Loaded() || strip.isNativeAuLoaded()
                   || strip.isNativeMultisampleLoaded() || strip.isBuiltinLoaded()
                   || (slot.holdsPlugin() && ! slot.isOffline());
    if (hooks.unloadInsert && ! frozenMidi && (! live || strip.nativeInsertRestoreFailed()))
        hooks.unloadInsert (track);
    strip.insertMode.store (ChannelStrip::kInsertHardware, std::memory_order_release);
    source.engagePickedInsert();
    if (hooks.insertChanged) hooks.insertChanged (track);
}

bool HardwareInsertDialog::open (int track)
{
    if (track < 0 || track >= Session::kNumTracks || isOpen (track)) return false;
    close();

    auto& source = session.track (track);
    auto& devices = engine.getDeviceManager();
    auto controller = std::make_shared<hwinsert::Controller> (
        source.hardwareInsert, [&devices] { return hwinsert::channelsOf (devices); },
        source.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Mono);
    controller->follow (devices);

    const auto guard = std::weak_ptr<char> (alive);
    imgui::HardwareInsertPanel::Host host;
    host.dropList = [this, guard] (dusk::MenuModel menu, int x, int boxTop, int boxBottom,
                                   std::function<void (int)> picked)
    {
        if (guard.expired())
        {
            if (picked) picked (0);
            return;
        }
        dialog.dropList (std::move (menu), { x, boxTop, boxBottom }, std::move (picked));
    };
    host.closeList = [this, guard]
    {
        if (! guard.expired()) dialog.closeList();
    };
    // Done or Cancel, from inside the panel's frame.
    host.finished = [this, guard, track]
    {
        dusk::callAsync ([this, guard, track]
        {
            if (! guard.expired() && hooks.finished) hooks.finished (track);
        });
    };
    panel = imgui::HardwareInsertPanel::create (std::move (controller), true, std::move (host));

    PanelDialog::Spec spec;
    spec.editor = { EditorKind::channelHardwareInsert, track };
    spec.className = "dusk-studio-hardware-insert";
    spec.logTag = "hardware-insert";
    spec.title = "Hardware insert";
    spec.dismissed = [this, track]
    {
        if (hooks.finished) hooks.finished (track);
    };
    dialog.build (std::move (spec), panel->makeView());
    if (auto* bridge = dialog.accessibility())
        panel->attachAccessibility (*bridge);

    shownTrack = track;
    if (dialog.open (kDimAlpha))
        return true;
    const auto why = dialog.failure();
    close();
    if (shell.alert)
        shell.alert ("Hardware insert",
                     why.empty() ? "The hardware insert panel cannot open: the main window is not ready." : why);
    return false;
}

void HardwareInsertDialog::close()
{
    if (panel != nullptr && panel->listOpen().has_value())
        dialog.closeList();
    panel.reset();
    dialog.close();
    if (const auto track = std::exchange (shownTrack, std::nullopt); track.has_value() && hooks.insertChanged)
        hooks.insertChanged (*track);
}

void HardwareInsertDialog::cancel()
{
    if (panel != nullptr)
        panel->controller().revert();
    close();
}

bool HardwareInsertDialog::isOpen (int track) const
{
    return shownTrack == track && panel != nullptr && dialog.isOpen();
}

void HardwareInsertDialog::setShown (bool shown)
{
    dialog.setShown (shown);
}

bool HardwareInsertDialog::offerKey (const std::string& description, std::uint32_t character)
{
    return dialog.offerKey (description, character);
}

std::vector<int> HardwareInsertDialog::pointForScenario (const std::string& control) const
{
    auto* window = dialog.window();
    if (window == nullptr || ! window->isShown() || panel == nullptr) return {};
    const auto split = control.find ('@');
    const auto name = control.substr (0, split);
    const double across = split == std::string::npos ? 0.5 : std::clamp (std::atof (control.c_str() + split + 1), 0.0, 1.0);
    const auto laid = panel->layout();
    std::optional<hwinsert::Rect> target;
    if (name == "title")
        target = hwinsert::Rect { laid.title.x, laid.title.y, std::min (20, laid.title.width), laid.title.height };
    else if (name == "focus")
    {
        if (const auto focused = panel->focused())
            target = laid.area (*focused);
    }
    else if (const auto named = hwinsert::controlNamed (name))
        target = laid.area (*named);
    if (! target.has_value()) return {};
    return dialog.windowPointForScenario (target->x + (int) std::lround (target->width * across),
                                          target->y + target->height / 2);
}

void HardwareInsertDialog::keepEnabledForCapture (int track)
{
    if (! enabledBeforeCapture.has_value())
        enabledBeforeCapture = session.track (track).hardwareInsert.enabled.load (std::memory_order_relaxed);
}

void HardwareInsertDialog::restoreEnabledAfterCapture (int track)
{
    if (const auto before = std::exchange (enabledBeforeCapture, std::nullopt))
        session.track (track).hardwareInsert.enabled.store (*before, std::memory_order_relaxed);
}
} // namespace duskstudio::console
