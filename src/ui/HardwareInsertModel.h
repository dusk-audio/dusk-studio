#pragma once

#include "../foundation/MenuModel.h"
#include "../session/Session.h"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::device { class DeviceManager; }

// What a hardware insert's panel offers and does: the send and return channel lists,
// the text every control reads, the ping handshake, and where everything sits, in
// design pixels. Formats are HardwareInsertRouting::format values.
namespace duskstudio::hwinsert
{
inline constexpr int kStereo = 0;
inline constexpr int kMidSide = 1;
inline constexpr int kMono = 2;

inline constexpr float kGainMinDb = -24.0f;
inline constexpr float kGainMaxDb = 12.0f;
// HardwareInsertSlot's longest delay, so a measured ping always fits.
inline constexpr int kMaxLatencySamples = 16384;

enum class Control
{
    outputGain,
    output,
    input,
    inputGain,
    ping,
    latency,
    dryWet,
    stereo,
    midSide,
    mono,
    cancel,
    done
};

// What a scenario and the accessibility tree call the control.
std::string controlName (Control control);
std::optional<Control> controlNamed (const std::string& name);

struct DeviceChannels
{
    bool present = false;
    std::vector<std::string> outputs, inputs;
    double sampleRate = 0.0;
};

DeviceChannels channelsOf (device::DeviceManager& devices);

// One entry of a channel list: an adjacent pair, odd/even as interfaces number them,
// or a single channel in Mono. (none) is -1, -1.
struct Choice
{
    int left = -1, right = -1;
    std::string text;
};

std::vector<Choice> choices (const std::vector<std::string>& names, bool mono);
// The entry a routing names, or none when the list lacks it.
std::optional<std::size_t> choiceOf (const std::vector<Choice>& list, int left, int right);
// What a channel box reads: the entry it names, or the channels a device that has gone
// offered, so a session made on a bigger audio device still shows its patch.
std::string channelText (const std::vector<Choice>& list, int left, int right, bool devicePresent);
// The list a box drops, the current entry ticked. Ids are 1 + the entry's index.
dusk::MenuModel channelMenu (const std::vector<Choice>& list, int left, int right, bool devicePresent);

// The routing a format switch leaves: a channel the new format's list still offers is
// kept, one it does not is cleared.
HardwareInsertRouting withFormat (HardwareInsertRouting routing, int format,
                                  std::size_t outputCount, std::size_t inputCount);

enum class Tone
{
    plain,
    failed,
    detected
};

struct Status
{
    std::string text;
    Tone tone = Tone::plain;
};

// What the line beside Ping reads once the audio thread has answered: -2 no input
// arrived, -1 no clear correlation, else the lag in samples.
Status pingStatus (int result, double sampleRate);

std::string gainText (float db);
std::string latencyText (int samples);
std::string dryWetText (float percent);

// A hardware insert's settings as the panel edits them. The send and return gains and
// the dry/wet are stored as they move; the routing is published whole, with only the
// part a control owns changed, so a channel the device no longer offers survives an
// edit to the latency or the format. Opening the panel marks the insert in use.
class Controller
{
public:
    Controller (HardwareInsertParams& params, std::function<DeviceChannels()> readDevice, bool allowMono);
    ~Controller();

    Controller (const Controller&) = delete;
    Controller& operator= (const Controller&) = delete;

    // Rebuilds the channel lists from the device as it is now; the stored routing stays.
    void refreshDevice();
    // Calls refreshDevice whenever the device manager reports a change, until destroyed
    // or stopFollowing.
    void follow (device::DeviceManager& devices);
    void stopFollowing();

    // Mono is offered on a mono track, and shown wherever an insert already uses it.
    bool monoShown() const;
    const DeviceChannels& device() const noexcept { return shownDevice; }

    HardwareInsertRouting routing() const;
    float outputGainDb() const noexcept;
    float inputGainDb() const noexcept;
    float dryWetPercent() const noexcept;
    int format() const;

    std::string outputText() const;
    std::string inputText() const;
    dusk::MenuModel outputMenu() const;
    dusk::MenuModel inputMenu() const;

    void setOutputGainDb (float db);
    void setInputGainDb (float db);
    void setDryWetPercent (float percent);
    void setLatency (int samples);
    void setFormat (int format);
    // A pick from a box's list, by the id channelMenu gave it.
    void pickOutput (int id);
    void pickInput (int id);

    // Sends the chirp. Ignored while one is out.
    void ping();
    bool pinging() const noexcept { return pingOut; }
    // Picks up the audio thread's answer to a ping, and the measured latency with it.
    // True when the answer arrived in this call.
    bool poll();
    const Status& status() const noexcept { return shownStatus; }

    // Puts back everything the panel has changed since it opened.
    void revert();

    // Folds everything the panel draws into one value.
    std::uint64_t stamp() const;

private:
    std::vector<Choice> outputChoices() const;
    std::vector<Choice> inputChoices() const;
    void publish (const HardwareInsertRouting& routing);

    HardwareInsertParams& params;
    std::function<DeviceChannels()> readDevice;
    bool allowMono = false;
    DeviceChannels shownDevice;
    device::DeviceManager* followed = nullptr;

    bool pingOut = false;
    Status shownStatus;

    HardwareInsertRouting openedRouting;
    float openedOutputGain = 0.0f, openedInputGain = 0.0f, openedDryWet = 1.0f;
};

struct Rect
{
    int x = 0, y = 0, width = 0, height = 0;

    bool contains (float px, float py) const noexcept
    {
        return px >= static_cast<float> (x) && py >= static_cast<float> (y)
            && px < static_cast<float> (x + width) && py < static_cast<float> (y + height);
    }
};

struct Row
{
    std::string caption;
    Rect captionArea;
    Rect control;
};

struct Layout
{
    int width = 0;
    int height = 0;
    Rect title;
    Row outputGain, output, input, inputGain, ping, latency, dryWet, format;
    Rect status;
    // Stereo, Mid/Side and, on a mono track, Mono.
    std::vector<Rect> formats;
    // Empty inline, where the slot's own remove button stands in for them.
    Rect cancel, done;

    std::optional<Rect> area (Control control) const;
};

// A modal panel carries Cancel and Done; one inline in an aux lane does not.
Layout layout (bool monoAllowed, bool modal);
} // namespace duskstudio::hwinsert
