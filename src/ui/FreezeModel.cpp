#include "FreezeModel.h"
#include "../foundation/MessageThread.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace duskstudio::freeze
{
class Controller::Poller final : public dusk::Timer
{
public:
    explicit Poller (Controller& c) : owner (c) {}

private:
    void timerCallback() override
    {
        owner.poll();
        if (owner.finished())
            stopTimer();
    }

    Controller& owner;
};

Controller::Controller (std::unique_ptr<Render> r, std::string name, bool isInstrument)
    : render (std::move (r)), trackName (std::move (name)), instrument (isInstrument)
{
}

Controller::~Controller()
{
    poller.reset();
    if (render != nullptr && started && render->running())
        render->cancel();
    render.reset();
}

void Controller::fail (std::string why)
{
    shown = Phase::failed;
    titleText = "Freeze failed";
    statusText = std::move (why);
}

void Controller::begin()
{
    if (render == nullptr || started || finished())
        return;
    if (auto why = render->prepare(); ! why.empty())
    {
        fail (std::move (why));
        return;
    }
    titleText = "Freezing " + trackName + "...";
    statusText = instrument ? "Rendering instrument + insert + EQ + comp to audio..."
                            : "Rendering insert + EQ + comp to audio...";
    started = true;
    if (auto why = render->start(); ! why.empty())
        fail (std::move (why));
}

bool Controller::poll()
{
    if (render == nullptr || ! started || finished())
        return false;
    const float now = render->progress();
    const bool moved = std::abs (now - shownProgress) > 0.0f;
    shownProgress = now;
    if (render->running())
        return moved;

    const auto error = render->error();
    if (error.empty())
    {
        if (! commitDone)
        {
            render->commit();
            commitDone = true;
        }
        shown = Phase::frozen;
        titleText = "Track frozen";
        statusText = instrument ? "Instrument bypassed - playing from rendered audio."
                                : "Insert + EQ + comp bypassed - playing from rendered audio.";
        shownProgress = 1.0f;
    }
    else if (render->cancelled())
    {
        shown = Phase::cancelled;
        titleText = "Freeze cancelled";
        statusText = "No file was written.";
    }
    else
    {
        fail (error);
    }
    return true;
}

void Controller::pollOnTimer()
{
    if (finished())
        return;
    if (poller == nullptr)
        poller = std::make_unique<Poller> (*this);
    poller->startTimerHz (20);
}

bool Controller::press()
{
    // The worker hands the engine back on the message thread as it stops, so a cancel
    // only asks and returns; the next poll finds it stopped and the button turns to Close.
    if (isRenderRunning())
    {
        cancelRender();
        return false;
    }
    // A render that finished between two polls still commits before the panel goes.
    poll();
    return true;
}

bool Controller::isRenderRunning() const
{
    return render != nullptr && started && render->running();
}

bool Controller::hasUnfinishedRender() const
{
    return started && ! finished();
}

void Controller::cancelRender()
{
    if (! isRenderRunning())
        return;
    shown = Phase::cancelling;
    statusText = "Cancelling...";
    render->cancel();
}

class Retired::Poller final : public dusk::Timer
{
public:
    explicit Poller (Retired& r) : owner (r) {}

private:
    void timerCallback() override { owner.poll(); }

    Retired& owner;
};

Retired::Retired() = default;
Retired::~Retired() = default;

void Retired::keep (std::shared_ptr<Controller> controller, std::unique_ptr<HostedRender> listing)
{
    if (controller == nullptr)
        return;
    controller->cancelRender();
    controller->poll();
    if (! controller->hasUnfinishedRender())
        return;
    kept.push_back ({ std::move (controller), std::move (listing) });
}

void Retired::poll()
{
    for (auto& entry : kept)
        entry.controller->poll();
    kept.erase (std::remove_if (kept.begin(), kept.end(),
                                [] (const Kept& entry) { return ! entry.controller->hasUnfinishedRender(); }),
                kept.end());
    if (kept.empty() && poller != nullptr)
        poller->stopTimer();
}

void Retired::pollOnTimer()
{
    if (kept.empty())
        return;
    if (poller == nullptr)
        poller = std::make_unique<Poller> (*this);
    if (! poller->isTimerRunning())
        poller->startTimerHz (20);
}

bool Retired::stopping() const
{
    return ! kept.empty();
}

Layout layout (bool failed)
{
    Layout laid;
    laid.width = 440;
    laid.height = 150;
    laid.title = { 16, 16, 408, 24 };
    laid.status = { 16, 44, 408, failed ? 56 : 20 };
    if (! failed) laid.bar = { 16, 76, 408, 24 };
    laid.button = { 334, 104, 90, 30 };
    return laid;
}

std::optional<Rect> controlNamed (const Controller& controller, const std::string& name)
{
    const bool failed = controller.phase() == Phase::failed;
    const auto laid = layout (failed);
    if (name == "title") return laid.title;
    if (name == "status") return laid.status;
    if (name == "bar" && ! failed) return laid.bar;
    if ((name == "cancel" && ! controller.finished()) || (name == "close" && controller.finished()))
        return laid.button;
    return std::nullopt;
}
} // namespace duskstudio::freeze
