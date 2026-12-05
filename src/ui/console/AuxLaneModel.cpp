#include "AuxLaneModel.h"

#include "ConsoleMenus.h"
#include "../../dsp/OutputPairRouting.h"
#include "../../foundation/Text.h"
#include "../../session/MidiBindings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace duskstudio::console::auxlane
{
namespace
{
constexpr auto kRelaxed = std::memory_order_relaxed;
constexpr int kTracks = SessionLayout::kNumTracks;
} // namespace

float meterFraction (float db) noexcept
{
    if (! (db > kMeterMinDb)) return 0.0f;
    if (db >= kMeterMaxDb) return 1.0f;
    return (db - kMeterMinDb) / (kMeterMaxDb - kMeterMinDb);
}

int meterZone (float fraction) noexcept
{
    return (fraction >= 0.97f ? 1 : 0) + (fraction >= 0.91f ? 1 : 0);
}

std::uint32_t meterColour (float fraction) noexcept
{
    static constexpr std::uint32_t kZones[] { 0xff60c060, 0xffd0a040, 0xffd04040 };
    return kZones[meterZone (fraction)];
}

const char* automationLabel (int mode) noexcept
{
    static constexpr const char* kLabels[] { "OFF", "READ", "WRITE", "TOUCH" };
    return kLabels[std::clamp (mode, 0, 3)];
}

const char* automationName (int mode) noexcept
{
    static constexpr const char* kNames[] { "Off", "Read", "Write", "Touch" };
    return kNames[std::clamp (mode, 0, 3)];
}

std::vector<OutputPair> outputPairs (const OutputChannels& outputs)
{
    std::vector<OutputPair> pairs { { kMasterOnly, "Master only" } };
    for (int left = 0; left + 1 < outputs.total; left += 2)
        if (outputs.active[left] && outputs.active[left + 1])
            pairs.push_back ({ outputpair::encodePair (left, left + 1),
                               dusk::text::format ("Out %d-%d", left + 1, left + 2) });
    return pairs;
}

const OutputPair& shownOutputPair (const std::vector<OutputPair>& pairs, int stored)
{
    for (const auto& pair : pairs)
        if (stored > kMasterOnly && pair.id == stored) return pair;
    return pairs.front();
}

int storedOutputPair (int id) noexcept
{
    return id <= kMasterOnly ? -1 : id;
}

std::string sourceName (const std::string& name, int track)
{
    const auto number = std::to_string (track + 1);
    const auto trimmed = dusk::text::trim (name);
    return trimmed.empty() || trimmed == number ? "Trk " + number : trimmed;
}

Rect helpBox (const ReturnLayout& layout, const Rect& control, int width, int height)
{
    static constexpr int kInset = 4, kGap = 2;
    const auto& plate = layout.plate;
    const int w = std::min (width, plate.w - 2 * kInset);
    const int x = std::clamp (control.x, plate.x + kInset, std::max (plate.x + kInset, plate.right() - kInset - w));
    int y = control.bottom() + kGap;
    if (y + height > plate.bottom() - kInset) y = control.y - kGap - height;
    y = std::max (y, plate.y + kInset);
    return { x, y, w, height };
}

ReturnLayout returnLayout (int width, int height)
{
    ReturnLayout l;
    l.plate = { 0, 0, std::max (0, width), std::max (0, height) };
    auto column = l.plate.reduced (6);
    column.removeFromTop (6);
    auto header = column.removeFromTop (22);
    l.mute = header.removeFromRight (28);
    header.removeFromRight (4);
    l.name = header;
    auto routing = column.removeFromTop (18);
    l.automation = routing.removeFromRight (44);
    routing.removeFromRight (4);
    l.output = routing;
    column.removeFromTop (6);

    auto faderColumn = column.removeFromLeft (column.w - 22);
    column.removeFromLeft (4);
    l.meter = column;
    l.faderValue = faderColumn.removeFromBottom (18);
    faderColumn.removeFromBottom (2);
    l.fader = faderColumn;
    return l;
}

SourcesLayout sourcesLayout (int width, int height)
{
    SourcesLayout l;
    l.plate = { 0, 0, std::max (0, width), std::max (0, height) };
    auto inner = l.plate.reduced (8);
    l.header = inner.removeFromTop (16);
    inner.removeFromTop (4);
    const int rowHeight = std::max (14, inner.h / kTracks);
    for (int track = 0; track < kTracks; ++track)
    {
        auto row = inner.removeFromTop (rowHeight);
        if (row.h <= 0) break;
        SourceRowLayout shown;
        shown.row = row;
        shown.swatch = row.removeFromLeft (22);
        shown.name = row.removeFromLeft (std::max (60, row.w / 2));
        shown.value = row.removeFromRight (52);
        shown.meter = row.reduced (2, 3);
        l.rows.push_back (shown);
    }
    return l;
}

void FaderFollow::follow (float live, bool touched) noexcept
{
    if (touched)
    {
        lastLive = live;
        return;
    }
    if (std::abs (live - lastLive) > 0.05f)
    {
        lastLive = live;
        shown = live;
    }
}

std::shared_ptr<ReturnController> ReturnController::create (Session& session, int lane, ReturnHost host)
{
    return std::shared_ptr<ReturnController> (new ReturnController (session, lane, std::move (host)));
}

ReturnController::ReturnController (Session& s, int lane, ReturnHost h)
    : session (s), laneIndex (std::clamp (lane, 0, Session::kNumAuxLanes - 1)), host (std::move (h))
{
    fader.shown = params().returnLevelDb.load (kRelaxed);
    sample();
}

const AuxLane& ReturnController::auxLane() const
{
    return session.auxLane (laneIndex);
}

AuxLaneParams& ReturnController::params() const
{
    return session.auxLane (laneIndex).params;
}

void ReturnController::setSize (int w, int h) noexcept
{
    width = std::max (0, w);
    height = std::max (0, h);
}

void ReturnController::sample()
{
    auto& p = params();
    fader.follow (p.liveReturnLevelDb.load (kRelaxed), p.faderTouched.load (kRelaxed));
    meterL = meterFraction (p.meterPostL.load (kRelaxed));
    meterR = meterFraction (p.meterPostR.load (kRelaxed));
    refreshOutput();
}

void ReturnController::sessionReplaced()
{
    endFader();
    fader.shown = params().returnLevelDb.load (kRelaxed);
    fader.lastLive = params().liveReturnLevelDb.load (kRelaxed);
}

void ReturnController::refreshOutput()
{
    const auto now = host.outputs ? host.outputs() : OutputChannels {};
    const int stored = params().outputPair.load (kRelaxed);
    if (pairs.empty() || now.total != device.total || now.active != device.active)
    {
        device = now;
        pairs = outputPairs (device);
    }
    else if (stored == shownFor)
    {
        return;
    }
    shownFor = stored;
    output = shownOutputPair (pairs, stored);
}

bool ReturnController::readLocked() const noexcept
{
    return automationMode() == (int) AutomationMode::Read;
}

int ReturnController::automationMode() const noexcept
{
    return std::clamp (params().automationMode.load (kRelaxed), 0, 3);
}

bool ReturnController::muteShown() const noexcept
{
    const int mode = automationMode();
    const bool laneDrives = mode == (int) AutomationMode::Read || mode == (int) AutomationMode::Touch;
    return laneDrives ? params().liveMute.load (kRelaxed) : params().mute.load (kRelaxed);
}

void ReturnController::setMuted (bool muted)
{
    if (readLocked()) return;
    params().mute.store (muted, kRelaxed);
    if (host.muteClicked) host.muteClicked (muted);
}

void ReturnController::beginFader()
{
    if (readLocked() || faderHeld) return;
    faderHeld = true;
    params().faderTouched.store (true, std::memory_order_release);
}

void ReturnController::moveFader (float db)
{
    if (readLocked() || ! std::isfinite (db)) return;
    const float level = std::clamp (db, ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb);
    fader.shown = level;
    params().returnLevelDb.store (level, kRelaxed);
}

void ReturnController::endFader()
{
    if (! faderHeld) return;
    faderHeld = false;
    params().faderTouched.store (false, std::memory_order_release);
}

void ReturnController::setFaderDb (float db)
{
    if (readLocked()) return;
    const bool held = faderHeld;
    beginFader();
    moveFader (db);
    if (! held) endFader();
}

void ReturnController::setAutomationMode (int mode)
{
    if (mode < 0 || mode > 3) return;
    params().automationMode.store (mode, std::memory_order_release);
}

void ReturnController::setOutputPair (int id)
{
    params().outputPair.store (storedOutputPair (id), kRelaxed);
    refreshOutput();
}

void ReturnController::rename (const std::string& name)
{
    if (name.empty() || name == auxLane().name || ! host.rename) return;
    host.rename (name);
}

dusk::MenuModel ReturnController::automationMenu()
{
    std::weak_ptr<ReturnController> weak = weak_from_this();
    return menus::automationMenu (automationMode(), [weak] (int mode)
    {
        if (auto self = weak.lock()) self->setAutomationMode (mode);
    });
}

dusk::MenuModel ReturnController::outputMenu()
{
    std::weak_ptr<ReturnController> weak = weak_from_this();
    dusk::MenuModel menu;
    refreshOutput();
    for (const auto& pair : pairs)
        menu.addItem (pair.id, pair.label, true, pair.id == output.id, [weak, id = pair.id]
        {
            if (auto self = weak.lock()) self->setOutputPair (id);
        });
    return menu;
}

dusk::MenuModel ReturnController::learnMenu (MidiBindingTarget target)
{
    return menus::learnMenu (session, target, laneIndex);
}

SourcesModel::SourcesModel (const Session& s, int lane)
    : session (s), laneIndex (std::clamp (lane, 0, Session::kNumAuxLanes - 1))
{
    sample();
}

void SourcesModel::setSize (int w, int h) noexcept
{
    width = std::max (0, w);
    height = std::max (0, h);
}

bool SourcesModel::sample()
{
    const auto shown = layout();
    const int meterWidth = shown.rows.empty() ? 0 : shown.rows.front().meter.w;
    const auto fill = [meterWidth] (const SourceRow& row)
    {
        return row.sendOn ? std::lround (static_cast<float> (meterWidth) * row.level) : -1L;
    };
    const auto zone = [] (const SourceRow& row) { return row.sendOn ? meterZone (row.level) : -1; };
    bool changed = ! sampled;
    sampled = true;
    for (int track = 0; track < kTracks; ++track)
    {
        const auto& source = session.track (track);
        const float live = source.strip.liveAuxSendDb[(std::size_t) laneIndex].load (kRelaxed);
        const float set = source.strip.auxSendDb[(std::size_t) laneIndex].load (kRelaxed);
        const float db = live <= ChannelStripParams::kAuxSendOffDb ? set : live;
        SourceRow now;
        now.sendOn = db > ChannelStripParams::kAuxSendOffDb;
        now.level = meterFraction (source.meterInputDb.load (kRelaxed));
        if (now.sendOn)
            now.value = dusk::text::format ("%.1f dB", static_cast<double> (db));
        now.colour = source.colour;
        auto& was = rows[(std::size_t) track];
        if (was.sendOn == now.sendOn && was.value == now.value && fill (was) == fill (now)
            && zone (was) == zone (now) && was.colour == now.colour && was.name == source.name)
            continue;
        now.name = source.name;
        now.shownName = sourceName (now.name, track);
        was = std::move (now);
        changed = true;
    }
    if (changed) ++moves;
    return changed;
}
} // namespace duskstudio::console::auxlane
