#pragma once

#include "RenderInProgress.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

// A track freeze as its progress panel runs it: the render on its worker, what the
// panel reads while it runs and once it stops, the commit, and where everything sits,
// in design pixels.
namespace duskstudio::freeze
{
// The render a freeze drives. The strip binds it to the engine; a test binds a fake.
class Render
{
public:
    virtual ~Render() = default;

    // Checks the track and picks the file the render writes. Empty, or why the track
    // cannot freeze.
    virtual std::string prepare() = 0;
    // Starts the render on its worker. Empty, or why it did not start.
    virtual std::string start() = 0;
    virtual bool running() const = 0;
    virtual float progress() const = 0;
    // Once the worker has stopped: empty when the file was written.
    virtual std::string error() const = 0;
    virtual bool cancelled() const = 0;
    // Asks the worker to stop at its next block and returns at once.
    virtual void cancel() = 0;
    // Plays the track from the file the render wrote and bypasses what it baked.
    virtual void commit() = 0;
};

enum class Phase
{
    rendering,
    cancelling,
    frozen,
    cancelled,
    failed
};

class Controller final : public RenderInProgress
{
public:
    // `instrument` picks the MIDI track's wording over the audio track's.
    Controller (std::unique_ptr<Render> render, std::string trackName, bool instrument);
    // Cancels a render still running and waits for its worker; nothing is committed.
    ~Controller() override;

    Controller (const Controller&) = delete;
    Controller& operator= (const Controller&) = delete;

    // Checks the track and starts the render, or lands in the failed phase saying why.
    void begin();
    // Takes in a render that has stopped, once, committing one that wrote its file.
    // True when what the panel shows changed.
    bool poll();
    // Calls poll twenty times a second on the message thread until the result is in.
    void pollOnTimer();
    // The panel's button: Cancel while the render runs, Close once it has stopped.
    // True when the panel should close.
    bool press();

    Phase phase() const noexcept { return shown; }
    bool finished() const noexcept { return shown != Phase::rendering && shown != Phase::cancelling; }
    const std::string& title() const noexcept { return titleText; }
    const std::string& status() const noexcept { return statusText; }
    float progress() const noexcept { return shownProgress; }
    // "Cancel" or "Close".
    const char* buttonLabel() const noexcept { return finished() ? "Close" : "Cancel"; }
    // Off while a cancel the user asked for is on its way.
    bool buttonEnabled() const noexcept { return shown != Phase::cancelling; }
    bool committed() const noexcept { return commitDone; }

    bool isRenderRunning() const override;
    bool hasUnfinishedRender() const override;
    void cancelRender() override;
    const char* renderName() const override { return "freeze"; }

private:
    class Poller;

    void fail (std::string why);

    std::unique_ptr<Render> render;
    std::unique_ptr<Poller> poller;
    std::string trackName;
    bool instrument = false;
    bool started = false;
    bool commitDone = false;
    Phase shown = Phase::rendering;
    std::string titleText, statusText;
    float shownProgress = 0.0f;
};

// The freezes whose panel went before their render had been taken in: its child closed
// by itself, or something closed it over a running render. Each one still running is
// cancelled, and kept, still listed in hostedRenders, until its worker has stopped and
// handed the engine back, so a quit, a save, an autosave, a session switch and a track
// move wait for it as they did while the panel was up. A render that wrote its file
// before the cancel landed still commits. It then goes on the message thread, which its
// worker no longer waits on. Message thread only.
class Retired final
{
public:
    Retired();
    // A kept render still running is cancelled and its worker joined here; every path
    // that destroys the keeper waits for hostedRenders to finish first.
    ~Retired();

    Retired (const Retired&) = delete;
    Retired& operator= (const Retired&) = delete;

    // Cancels the render if it still runs, and takes it in if it has stopped; keeps it
    // until it has been taken in.
    void keep (std::shared_ptr<Controller> controller, std::unique_ptr<HostedRender> listing);
    // Takes in the kept renders that have stopped and lets them go.
    void poll();
    // Calls poll twenty times a second on the message thread until none is kept.
    void pollOnTimer();
    // A render it keeps has not been let go yet, and may still own the engine.
    bool stopping() const;

private:
    class Poller;
    struct Kept
    {
        std::shared_ptr<Controller> controller;
        std::unique_ptr<HostedRender> listing;
    };

    std::vector<Kept> kept;
    std::unique_ptr<Poller> poller;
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

struct Layout
{
    int width = 0;
    int height = 0;
    Rect title, status, bar, button;
};

// A freeze that failed says why in a sentence or two, which take the bar's room.
Layout layout (bool failed = false);

// "title", "status", "bar" while it shows, and "cancel" or "close" for the button as it
// reads now.
std::optional<Rect> controlNamed (const Controller& controller, const std::string& name);
} // namespace duskstudio::freeze
