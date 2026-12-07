#include "HardwareInsertModel.h"
#include "../engine/device/DeviceManager.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <utility>

namespace duskstudio::hwinsert
{
namespace
{
constexpr std::array<Control, 12> kControls { Control::outputGain, Control::output, Control::input,
                                              Control::inputGain, Control::ping, Control::latency,
                                              Control::dryWet, Control::stereo, Control::midSide,
                                              Control::mono, Control::cancel, Control::done };

std::string formatted (const char* format, double value)
{
    char text[64];
    std::snprintf (text, sizeof (text), format, value);
    return text;
}

// To the step the panel shows, without the minus a value just below zero would print.
float tenths (float value)
{
    return std::round (value * 10.0f) / 10.0f + 0.0f;
}

bool keeps (int left, int right, int format, std::size_t count)
{
    const auto offered = [count] (int channel) { return channel >= 0 && static_cast<std::size_t> (channel) < count; };
    if (format == kMono)
        return offered (left);
    return offered (left) && left % 2 == 0 && right == left + 1 && offered (right);
}

struct Fold
{
    std::uint64_t value = 1469598103934665603ull;

    Fold& add (std::uint64_t v)
    {
        value = (value ^ v) * 1099511628211ull;
        return *this;
    }
    Fold& add (int v) { return add (static_cast<std::uint64_t> (static_cast<std::int64_t> (v))); }
    Fold& add (bool v) { return add (static_cast<std::uint64_t> (v ? 1 : 0)); }
    Fold& add (float v) { return add (static_cast<std::uint64_t> (std::lround (static_cast<double> (v) * 1000.0))); }
    Fold& add (const std::string& v)
    {
        for (const char c : v)
            add (static_cast<std::uint64_t> (static_cast<unsigned char> (c)));
        return add (static_cast<std::uint64_t> (v.size()));
    }
};
} // namespace

std::string controlName (Control control)
{
    switch (control)
    {
        case Control::outputGain: return "output-volume";
        case Control::output:     return "output";
        case Control::input:      return "input";
        case Control::inputGain:  return "input-volume";
        case Control::ping:       return "ping";
        case Control::latency:    return "latency";
        case Control::dryWet:     return "dry-wet";
        case Control::stereo:     return "stereo";
        case Control::midSide:    return "mid-side";
        case Control::mono:       return "mono";
        case Control::cancel:     return "cancel";
        case Control::done:       return "done";
    }
    return {};
}

std::optional<Control> controlNamed (const std::string& name)
{
    for (const auto control : kControls)
        if (controlName (control) == name)
            return control;
    return std::nullopt;
}

DeviceChannels channelsOf (device::DeviceManager& devices)
{
    DeviceChannels channels;
    if (auto* current = devices.getCurrentDevice())
    {
        channels.present = true;
        channels.outputs = current->getOutputChannelNames();
        channels.inputs = current->getInputChannelNames();
        channels.sampleRate = current->getCurrentSampleRate();
    }
    return channels;
}

std::vector<Choice> choices (const std::vector<std::string>& names, bool mono)
{
    std::vector<Choice> list { Choice { -1, -1, "(none)" } };
    const int count = static_cast<int> (names.size());
    if (mono)
    {
        for (int i = 0; i < count; ++i)
            list.push_back ({ i, -1, std::to_string (i + 1) + "  " + names[static_cast<std::size_t> (i)] });
        return list;
    }
    for (int i = 0; i + 1 < count; i += 2)
        list.push_back ({ i, i + 1, std::to_string (i + 1) + "-" + std::to_string (i + 2) + "  "
                                        + names[static_cast<std::size_t> (i)] + " / "
                                        + names[static_cast<std::size_t> (i + 1)] });
    return list;
}

std::optional<std::size_t> choiceOf (const std::vector<Choice>& list, int left, int right)
{
    if (left < 0)
        return list.empty() ? std::nullopt : std::optional<std::size_t> (0);
    for (std::size_t i = 1; i < list.size(); ++i)
        if (list[i].left == left && list[i].right == right)
            return i;
    return std::nullopt;
}

std::string channelText (const std::vector<Choice>& list, int left, int right, bool devicePresent)
{
    if (! devicePresent)
        return "(no audio device)";
    if (const auto index = choiceOf (list, left, right))
        return list[*index].text;
    const auto shown = right >= 0 ? std::to_string (left + 1) + "-" + std::to_string (right + 1)
                                  : std::to_string (left + 1);
    return shown + "  (not on this device)";
}

dusk::MenuModel channelMenu (const std::vector<Choice>& list, int left, int right, bool devicePresent)
{
    dusk::MenuModel menu;
    if (! devicePresent)
    {
        menu.addItem (1, "(no audio device)", false);
        return menu;
    }
    const auto current = choiceOf (list, left, right);
    for (std::size_t i = 0; i < list.size(); ++i)
        menu.addItem (static_cast<int> (i) + 1, list[i].text, true, current == i);
    return menu;
}

HardwareInsertRouting withFormat (HardwareInsertRouting routing, int format,
                                  std::size_t outputCount, std::size_t inputCount)
{
    const auto apply = [format] (int& left, int& right, std::size_t count)
    {
        if (format == kMono)
            right = -1;
        if (! keeps (left, right, format, count))
            left = right = -1;
    };
    apply (routing.outputChL, routing.outputChR, outputCount);
    apply (routing.inputChL, routing.inputChR, inputCount);
    routing.format = format;
    return routing;
}

Status pingStatus (int result, double sampleRate)
{
    if (result == -2)
        return { "No input signal - check routing / device.", Tone::failed };
    if (result < 0)
        return { "Ping failed - check level / cables.", Tone::failed };
    const auto ms = sampleRate > 0.0 ? formatted ("%.2f ms", static_cast<double> (result) * 1000.0 / sampleRate)
                                     : std::string ("? ms");
    return { "Detected: " + std::to_string (result) + " sam (" + ms + ")", Tone::detected };
}

std::string gainText (float db) { return formatted ("%.1f dB", static_cast<double> (tenths (db))); }
std::string latencyText (int samples) { return std::to_string (samples) + " sam"; }
std::string dryWetText (float percent) { return formatted ("%.1f %%", static_cast<double> (tenths (percent))); }

Controller::Controller (HardwareInsertParams& p, std::function<DeviceChannels()> read, bool mono)
    : params (p), readDevice (std::move (read)), allowMono (mono)
{
    openedRouting = params.routing.current();
    openedOutputGain = params.outputGainDb.load (std::memory_order_relaxed);
    openedInputGain = params.inputGainDb.load (std::memory_order_relaxed);
    openedDryWet = params.dryWet.load (std::memory_order_relaxed);
    params.enabled.store (true, std::memory_order_relaxed);
    refreshDevice();
}

Controller::~Controller()
{
    stopFollowing();
}

void Controller::refreshDevice()
{
    shownDevice = readDevice ? readDevice() : DeviceChannels {};
}

void Controller::follow (device::DeviceManager& devices)
{
    stopFollowing();
    followed = &devices;
    devices.addChangeListener (this, [this] { refreshDevice(); });
}

void Controller::stopFollowing()
{
    if (auto* devices = std::exchange (followed, nullptr))
        devices->removeChangeListener (this);
}

HardwareInsertRouting Controller::routing() const { return params.routing.current(); }
float Controller::outputGainDb() const noexcept { return params.outputGainDb.load (std::memory_order_relaxed); }
float Controller::inputGainDb() const noexcept { return params.inputGainDb.load (std::memory_order_relaxed); }
float Controller::dryWetPercent() const noexcept { return params.dryWet.load (std::memory_order_relaxed) * 100.0f; }

bool Controller::monoShown() const { return allowMono || routing().format == kMono; }

int Controller::format() const { return std::clamp (routing().format, kStereo, kMono); }

std::vector<Choice> Controller::outputChoices() const { return choices (shownDevice.outputs, format() == kMono); }
std::vector<Choice> Controller::inputChoices() const { return choices (shownDevice.inputs, format() == kMono); }

std::string Controller::outputText() const
{
    const auto r = routing();
    return channelText (outputChoices(), r.outputChL, r.outputChR, shownDevice.present);
}

std::string Controller::inputText() const
{
    const auto r = routing();
    return channelText (inputChoices(), r.inputChL, r.inputChR, shownDevice.present);
}

dusk::MenuModel Controller::outputMenu() const
{
    const auto r = routing();
    return channelMenu (outputChoices(), r.outputChL, r.outputChR, shownDevice.present);
}

dusk::MenuModel Controller::inputMenu() const
{
    const auto r = routing();
    return channelMenu (inputChoices(), r.inputChL, r.inputChR, shownDevice.present);
}

void Controller::setOutputGainDb (float db)
{
    if (std::isfinite (db))
        params.outputGainDb.store (tenths (std::clamp (db, kGainMinDb, kGainMaxDb)), std::memory_order_relaxed);
}

void Controller::setInputGainDb (float db)
{
    if (std::isfinite (db))
        params.inputGainDb.store (tenths (std::clamp (db, kGainMinDb, kGainMaxDb)), std::memory_order_relaxed);
}

void Controller::setDryWetPercent (float percent)
{
    if (std::isfinite (percent))
        params.dryWet.store (tenths (std::clamp (percent, 0.0f, 100.0f)) / 100.0f, std::memory_order_relaxed);
}

void Controller::setLatency (int samples)
{
    auto r = routing();
    const int clamped = std::clamp (samples, 0, kMaxLatencySamples);
    if (r.latencySamples == clamped)
        return;
    r.latencySamples = clamped;
    publish (r);
}

void Controller::setFormat (int wanted)
{
    if (wanted < kStereo || wanted > kMono || (wanted == kMono && ! monoShown()) || wanted == format())
        return;
    static constexpr auto kUnknown = std::numeric_limits<std::size_t>::max();
    const auto outputs = shownDevice.present ? shownDevice.outputs.size() : kUnknown;
    const auto inputs = shownDevice.present ? shownDevice.inputs.size() : kUnknown;
    publish (withFormat (routing(), wanted, outputs, inputs));
}

void Controller::pickOutput (int id)
{
    const auto list = outputChoices();
    if (! shownDevice.present || id < 1 || static_cast<std::size_t> (id) > list.size())
        return;
    auto r = routing();
    r.outputChL = list[static_cast<std::size_t> (id - 1)].left;
    r.outputChR = list[static_cast<std::size_t> (id - 1)].right;
    r.format = format();
    publish (r);
}

void Controller::pickInput (int id)
{
    const auto list = inputChoices();
    if (! shownDevice.present || id < 1 || static_cast<std::size_t> (id) > list.size())
        return;
    auto r = routing();
    r.inputChL = list[static_cast<std::size_t> (id - 1)].left;
    r.inputChR = list[static_cast<std::size_t> (id - 1)].right;
    r.format = format();
    publish (r);
}

void Controller::ping()
{
    if (pingOut)
        return;
    params.pingResult.store (-1, std::memory_order_relaxed);
    params.pingPending.store (true, std::memory_order_release);
    pingOut = true;
    shownStatus = { "Measuring...", Tone::plain };
}

bool Controller::poll()
{
    if (! pingOut || params.pingPending.load (std::memory_order_acquire))
        return false;
    pingOut = false;
    const int lag = params.pingResult.load (std::memory_order_relaxed);
    const double rate = readDevice ? readDevice().sampleRate : 0.0;
    shownStatus = pingStatus (lag, rate);
    if (lag >= 0)
        setLatency (lag);
    return true;
}

void Controller::revert()
{
    publish (openedRouting);
    params.outputGainDb.store (openedOutputGain, std::memory_order_relaxed);
    params.inputGainDb.store (openedInputGain, std::memory_order_relaxed);
    params.dryWet.store (openedDryWet, std::memory_order_relaxed);
}

void Controller::publish (const HardwareInsertRouting& r)
{
    params.routing.publish (std::make_unique<HardwareInsertRouting> (r));
}

std::uint64_t Controller::stamp() const
{
    const auto r = routing();
    Fold fold;
    fold.add (outputGainDb()).add (inputGainDb()).add (dryWetPercent()).add (format())
        .add (r.latencySamples).add (outputText()).add (inputText())
        .add (pingOut).add (shownStatus.text).add (static_cast<int> (shownStatus.tone));
    return fold.value;
}

std::optional<Rect> Layout::area (Control control) const
{
    const auto shown = [] (const Rect& r) { return r.width > 0 ? std::optional<Rect> (r) : std::nullopt; };
    const auto formatAt = [this, shown] (std::size_t i) { return i < formats.size() ? shown (formats[i]) : std::nullopt; };
    switch (control)
    {
        case Control::outputGain: return outputGain.control;
        case Control::output:     return output.control;
        case Control::input:      return input.control;
        case Control::inputGain:  return inputGain.control;
        case Control::ping:       return ping.control;
        case Control::latency:    return latency.control;
        case Control::dryWet:     return dryWet.control;
        case Control::stereo:     return formatAt (0);
        case Control::midSide:    return formatAt (1);
        case Control::mono:       return formatAt (2);
        case Control::cancel:     return shown (cancel);
        case Control::done:       return shown (done);
    }
    return std::nullopt;
}

Layout layout (bool monoAllowed, bool modal)
{
    static constexpr int kWidth = 480, kPadX = 16, kPadY = 12;
    static constexpr int kRowH = 28, kRowGap = 8, kCaptionW = 140, kControlX = kPadX + kCaptionW + 8;
    static constexpr int kControlW = kWidth - kPadX - kControlX;

    Layout laid;
    laid.width = kWidth;
    laid.title = { kPadX, kPadY, kWidth - 2 * kPadX, 28 };
    int y = laid.title.y + laid.title.height + 8;
    const auto row = [&y] (Row& r, std::string caption, int extraBefore = 0)
    {
        y += extraBefore;
        r.caption = std::move (caption);
        r.captionArea = { kPadX, y, kCaptionW, kRowH };
        r.control = { kControlX, y, kControlW, kRowH };
        y += kRowH + kRowGap;
    };
    row (laid.outputGain, "Output Volume:");
    row (laid.output, "Output:");
    row (laid.input, "Input:", 8);
    row (laid.inputGain, "Input Volume:");
    row (laid.ping, "Latency Detection:", 12);
    laid.ping.control.width = 90;
    laid.status = { kControlX + 98, laid.ping.control.y, kControlW - 98, kRowH };
    row (laid.latency, "Latency Offset:");
    row (laid.dryWet, "Dry/Wet:", 12);
    row (laid.format, "Format:", 12);
    laid.format.control.width = monoAllowed ? 296 : 208;
    laid.formats = { Rect { kControlX, laid.format.control.y, 100, kRowH },
                     Rect { kControlX + 108, laid.format.control.y, 100, kRowH } };
    if (monoAllowed)
        laid.formats.push_back ({ kControlX + 216, laid.format.control.y, 80, kRowH });
    y -= kRowGap;

    if (modal)
    {
        y += 20;
        laid.done = { kWidth - kPadX - 100, y, 100, kRowH };
        laid.cancel = { laid.done.x - 8 - 90, y, 90, kRowH };
        y += kRowH;
    }
    laid.height = y + kPadY;
    return laid;
}
} // namespace duskstudio::hwinsert
