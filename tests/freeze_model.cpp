#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "ui/FreezeModel.h"

#include <cstddef>
#include <memory>
#include <string>
#include <utility>

namespace fz = duskstudio::freeze;
using Catch::Matchers::WithinAbs;

namespace
{
struct Worker
{
    std::string prepareError, startError, error;
    bool running = false;
    bool cancelled = false;
    float progress = 0.0f;
    int prepares = 0, starts = 0, cancels = 0, commits = 0;
    bool destroyed = false;
};

class FakeRender final : public fz::Render
{
public:
    explicit FakeRender (std::shared_ptr<Worker> w) : worker (std::move (w)) {}

    ~FakeRender() override
    {
        worker->destroyed = true;
    }

    std::string prepare() override
    {
        ++worker->prepares;
        return worker->prepareError;
    }

    std::string start() override
    {
        ++worker->starts;
        worker->running = worker->startError.empty();
        return worker->startError;
    }

    bool running() const override { return worker->running; }
    float progress() const override { return worker->progress; }
    std::string error() const override { return worker->error; }
    bool cancelled() const override { return worker->cancelled; }
    void cancel() override { ++worker->cancels; }
    void commit() override { ++worker->commits; }

private:
    std::shared_ptr<Worker> worker;
};

struct Rig
{
    std::shared_ptr<Worker> worker = std::make_shared<Worker>();
    std::unique_ptr<fz::Controller> controller;

    explicit Rig (bool instrument = false, std::string name = "Bass")
        : controller (std::make_unique<fz::Controller> (std::make_unique<FakeRender> (worker), std::move (name),
                                                        instrument))
    {
    }

    void stop (std::string error = {}, bool cancelled = false)
    {
        worker->running = false;
        worker->error = std::move (error);
        worker->cancelled = cancelled;
    }
};

// A freeze whose panel is up, handed over as the panel hands it when it goes.
struct RetireRig
{
    std::shared_ptr<Worker> worker = std::make_shared<Worker>();
    std::shared_ptr<fz::Controller> controller =
        std::make_shared<fz::Controller> (std::make_unique<FakeRender> (worker), "Bass", false);
    const std::size_t listedBefore = duskstudio::hostedRenders().size();

    RetireRig() { controller->begin(); }

    void retire (fz::Retired& retired)
    {
        auto& render = *controller;
        retired.keep (std::move (controller), std::make_unique<duskstudio::HostedRender> (render));
    }

    bool listed() const { return duskstudio::hostedRenders().size() == listedBefore + 1; }

    void stop (std::string error = {}, bool cancelled = false)
    {
        worker->running = false;
        worker->error = std::move (error);
        worker->cancelled = cancelled;
    }
};
} // namespace

TEST_CASE ("A freeze that writes its file commits once before the panel closes", "[freeze]")
{
    Rig rig;
    auto& c = *rig.controller;
    c.begin();
    REQUIRE (rig.worker->prepares == 1);
    REQUIRE (rig.worker->starts == 1);
    CHECK (c.phase() == fz::Phase::rendering);
    CHECK (c.title() == "Freezing Bass...");
    CHECK (c.status() == "Rendering insert + EQ + comp to audio...");
    CHECK (std::string (c.buttonLabel()) == "Cancel");
    CHECK (c.isRenderRunning());
    CHECK (c.hasUnfinishedRender());
    CHECK (std::string (c.renderName()) == "freeze");

    rig.worker->progress = 0.4f;
    CHECK (c.poll());
    CHECK_THAT (c.progress(), WithinAbs (0.4, 1e-6));
    CHECK_FALSE (c.poll());

    rig.stop();
    CHECK_FALSE (c.isRenderRunning());
    CHECK (c.hasUnfinishedRender());
    CHECK (c.poll());
    CHECK (rig.worker->commits == 1);
    CHECK (c.committed());
    CHECK (c.phase() == fz::Phase::frozen);
    CHECK (c.title() == "Track frozen");
    CHECK (c.status() == "Insert + EQ + comp bypassed - playing from rendered audio.");
    CHECK_THAT (c.progress(), WithinAbs (1.0, 1e-6));
    CHECK (std::string (c.buttonLabel()) == "Close");
    CHECK_FALSE (c.hasUnfinishedRender());

    CHECK_FALSE (c.poll());
    CHECK (c.press());
    CHECK (rig.worker->commits == 1);
}

TEST_CASE ("A frozen MIDI track says the instrument was baked", "[freeze]")
{
    Rig rig (true);
    auto& c = *rig.controller;
    c.begin();
    CHECK (c.status() == "Rendering instrument + insert + EQ + comp to audio...");
    rig.stop();
    c.poll();
    CHECK (c.status() == "Instrument bypassed - playing from rendered audio.");
}

TEST_CASE ("Cancel asks the render to stop and the panel stays until it has", "[freeze]")
{
    Rig rig;
    auto& c = *rig.controller;
    c.begin();
    rig.worker->progress = 0.25f;
    c.poll();

    CHECK_FALSE (c.press());
    CHECK (rig.worker->cancels == 1);
    CHECK (c.phase() == fz::Phase::cancelling);
    CHECK (c.status() == "Cancelling...");
    CHECK_FALSE (c.buttonEnabled());
    CHECK (std::string (c.buttonLabel()) == "Cancel");
    CHECK (c.hasUnfinishedRender());

    rig.stop ("Cancelled", true);
    CHECK (c.poll());
    CHECK (c.phase() == fz::Phase::cancelled);
    CHECK (c.title() == "Freeze cancelled");
    CHECK (c.status() == "No file was written.");
    CHECK (rig.worker->commits == 0);
    CHECK (c.buttonEnabled());
    CHECK (std::string (c.buttonLabel()) == "Close");
    CHECK_FALSE (c.hasUnfinishedRender());
    CHECK (c.press());
    CHECK (rig.worker->commits == 0);
}

TEST_CASE ("cancelRender does what Cancel does and nothing once the render has stopped", "[freeze]")
{
    Rig rig;
    auto& c = *rig.controller;
    c.begin();
    c.cancelRender();
    CHECK (rig.worker->cancels == 1);
    CHECK (c.phase() == fz::Phase::cancelling);
    rig.stop ("Cancelled", true);
    c.cancelRender();
    CHECK (rig.worker->cancels == 1);
}

TEST_CASE ("A render that failed says why and commits nothing", "[freeze]")
{
    Rig rig;
    auto& c = *rig.controller;
    c.begin();
    rig.stop ("Disk full");
    CHECK (c.poll());
    CHECK (c.phase() == fz::Phase::failed);
    CHECK (c.title() == "Freeze failed");
    CHECK (c.status() == "Disk full");
    CHECK (rig.worker->commits == 0);
    CHECK (c.press());
}

TEST_CASE ("A track the engine refuses fails before any render starts", "[freeze]")
{
    Rig rig;
    rig.worker->prepareError = "Track has no content to freeze";
    auto& c = *rig.controller;
    c.begin();
    CHECK (rig.worker->starts == 0);
    CHECK (c.phase() == fz::Phase::failed);
    CHECK (c.title() == "Freeze failed");
    CHECK (c.status() == "Track has no content to freeze");
    CHECK_FALSE (c.isRenderRunning());
    CHECK_FALSE (c.hasUnfinishedRender());
    CHECK (std::string (c.buttonLabel()) == "Close");
    CHECK_FALSE (c.poll());
    CHECK (c.press());
    CHECK (rig.worker->commits == 0);
}

TEST_CASE ("A render that would not start says why", "[freeze]")
{
    Rig rig;
    rig.worker->startError = "Could not start the freeze render thread";
    auto& c = *rig.controller;
    c.begin();
    CHECK (c.phase() == fz::Phase::failed);
    CHECK (c.status() == "Could not start the freeze render thread");
    CHECK_FALSE (c.hasUnfinishedRender());
    CHECK_FALSE (c.poll());
    CHECK (rig.worker->commits == 0);
}

TEST_CASE ("Cancel pressed after the render finished between polls still commits", "[freeze]")
{
    Rig rig;
    auto& c = *rig.controller;
    c.begin();
    rig.stop();
    CHECK (std::string (c.buttonLabel()) == "Cancel");
    CHECK (c.press());
    CHECK (rig.worker->cancels == 0);
    CHECK (rig.worker->commits == 1);
    CHECK (c.phase() == fz::Phase::frozen);
}

TEST_CASE ("Dropping the controller mid-render cancels it and lets the render go at once", "[freeze]")
{
    Rig rig;
    rig.controller->begin();
    rig.controller.reset();
    CHECK (rig.worker->cancels == 1);
    CHECK (rig.worker->destroyed);
    CHECK (rig.worker->commits == 0);
}

TEST_CASE ("Dropping the controller after the render stopped neither cancels nor commits", "[freeze]")
{
    Rig rig;
    rig.controller->begin();
    rig.stop();
    rig.controller.reset();
    CHECK (rig.worker->cancels == 0);
    CHECK (rig.worker->commits == 0);
    CHECK (rig.worker->destroyed);
}

TEST_CASE ("The freeze panel names its button for what it does now", "[freeze]")
{
    Rig rig;
    auto& c = *rig.controller;
    c.begin();
    const auto laid = fz::layout();
    REQUIRE (fz::controlNamed (c, "cancel").has_value());
    CHECK (fz::controlNamed (c, "cancel")->x == laid.button.x);
    CHECK_FALSE (fz::controlNamed (c, "close").has_value());
    CHECK (fz::controlNamed (c, "bar")->width == laid.bar.width);
    CHECK_FALSE (fz::controlNamed (c, "done").has_value());
    rig.stop();
    c.poll();
    CHECK_FALSE (fz::controlNamed (c, "cancel").has_value());
    CHECK (fz::controlNamed (c, "close").has_value());

    CHECK (laid.button.x + laid.button.width <= laid.width);
    CHECK (laid.button.y + laid.button.height <= laid.height);
    CHECK (laid.bar.y >= laid.status.y + laid.status.height);
    CHECK (laid.button.y >= laid.bar.y + laid.bar.height);
}

TEST_CASE ("A freeze whose panel went is cancelled and stays listed until its render has stopped", "[freeze]")
{
    RetireRig rig;
    fz::Retired retired;
    rig.retire (retired);
    CHECK (rig.worker->cancels == 1);
    CHECK_FALSE (rig.worker->destroyed);
    CHECK (rig.listed());
    CHECK (retired.stopping());

    retired.poll();
    CHECK_FALSE (rig.worker->destroyed);
    CHECK (rig.listed());

    rig.stop ("Cancelled", true);
    retired.poll();
    CHECK (rig.worker->destroyed);
    CHECK_FALSE (rig.listed());
    CHECK_FALSE (retired.stopping());
    CHECK (rig.worker->commits == 0);
}

TEST_CASE ("A freeze that wrote its file before its panel went still commits", "[freeze]")
{
    RetireRig rig;
    rig.stop();
    fz::Retired retired;
    rig.retire (retired);
    CHECK (rig.worker->cancels == 0);
    CHECK (rig.worker->commits == 1);
    CHECK (rig.worker->destroyed);
    CHECK_FALSE (rig.listed());
    CHECK_FALSE (retired.stopping());
}

TEST_CASE ("A freeze that wrote its file before the cancel landed commits once it is taken in", "[freeze]")
{
    RetireRig rig;
    fz::Retired retired;
    rig.retire (retired);
    REQUIRE (rig.worker->cancels == 1);
    rig.stop();
    retired.poll();
    CHECK (rig.worker->commits == 1);
    CHECK (rig.worker->destroyed);
    CHECK_FALSE (rig.listed());
}

TEST_CASE ("A freeze still stopping when its keeper goes is cancelled and let go", "[freeze]")
{
    RetireRig rig;
    {
        fz::Retired retired;
        rig.retire (retired);
        CHECK (rig.listed());
    }
    CHECK (rig.worker->cancels >= 1);
    CHECK (rig.worker->destroyed);
    CHECK (rig.worker->commits == 0);
    CHECK_FALSE (rig.listed());
}
