#include <catch2/catch_test_macros.hpp>

#include "foundation/UndoManager.h"
#include "session/ParamEditAction.h"
#include "session/Session.h"
#include "ui/console/StripActions.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace duskstudio;

namespace
{
struct ShownAlert
{
    std::string title;
    std::string message;
    std::function<void()> onDismiss;
};

struct Probe
{
    Session session;
    dusk::UndoManager undo;
    std::vector<ShownAlert> alerts;
    std::vector<int> inputSettingsOpened;
    CloneTrackAction::Refusal refusal = CloneTrackAction::Refusal::None;
    bool canPerform = true;
    std::vector<std::pair<int, int>> clonesMade;
    console::StripActions actions { session, hooks() };

    Probe()
    {
        session.deviceCaptureChannels.store (2, std::memory_order_relaxed);
        session.track (5).mode.store ((int) Track::Mode::Mono, std::memory_order_relaxed);
        session.track (5).name = "Gtr";
    }

    bool armed (int track) const { return session.track (track).recordArmed.load (std::memory_order_relaxed); }

    console::StripActionHooks hooks()
    {
        console::StripActionHooks h;
        h.alert = [this] (const std::string& title, const std::string& message, std::function<void()> onDismiss)
        {
            alerts.push_back ({ title, message, std::move (onDismiss) });
        };
        h.openInputSettings = [this] (int track) { inputSettingsOpened.push_back (track); };
        h.cloneRefusal = [this] (int, int) { return refusal; };
        h.makeClone = [this] (int source, int destination) -> std::unique_ptr<dusk::UndoableAction>
        {
            clonesMade.emplace_back (source, destination);
            return std::make_unique<ParamEditAction> ([] {}, [] {});
        };
        h.perform = [this] (const std::string& transaction, std::unique_ptr<dusk::UndoableAction> action)
        {
            undo.beginNewTransaction (transaction);
            return canPerform && undo.perform (action.release());
        };
        return h;
    }
};
} // namespace

TEST_CASE ("Strip ARM refuses a frozen track and says why")
{
    Probe p;
    p.session.track (5).inputSource.store (0, std::memory_order_relaxed);
    p.session.track (5).frozen.store (true, std::memory_order_relaxed);

    p.actions.toggleArm (5);

    CHECK_FALSE (p.armed (5));
    REQUIRE (p.alerts.size() == 1);
    CHECK (p.alerts[0].title == "Track is frozen");
    CHECK (p.alerts[0].message == "Unfreeze this track to record.");
}

TEST_CASE ("Strip ARM arms a recordable track and disarms it again, without an alert")
{
    Probe p;
    p.session.track (5).inputSource.store (1, std::memory_order_relaxed);

    p.actions.toggleArm (5);
    CHECK (p.armed (5));
    p.actions.toggleArm (5);
    CHECK_FALSE (p.armed (5));
    CHECK (p.alerts.empty());
}

TEST_CASE ("Strip ARM names the input the device lacks and dismissing opens the input settings")
{
    Probe p;

    SECTION ("an input past the device's capture width")
    {
        p.session.track (5).inputSource.store (-2, std::memory_order_relaxed);
        p.actions.toggleArm (5);
        REQUIRE (p.alerts.size() == 1);
        CHECK (p.alerts[0].title == "No input for Gtr");
        CHECK (p.alerts[0].message
               == "Gtr records from In 6, and the audio device has 2 input(s). "
                  "Choose an input for this track, then arm it again.");
    }
    SECTION ("no input selected")
    {
        p.session.track (5).inputSource.store (-1, std::memory_order_relaxed);
        p.actions.toggleArm (5);
        REQUIRE (p.alerts.size() == 1);
        CHECK (p.alerts[0].message == "Gtr has no input selected. Choose one, then arm the track again.");
    }

    CHECK_FALSE (p.armed (5));
    CHECK (p.inputSettingsOpened.empty());
    REQUIRE (p.alerts[0].onDismiss);
    p.alerts[0].onDismiss();
    CHECK (p.inputSettingsOpened == std::vector<int> { 5 });
}

TEST_CASE ("Strip ARM stays quiet when the device offers no inputs at all")
{
    Probe p;
    p.session.deviceCaptureChannels.store (0, std::memory_order_relaxed);

    p.actions.toggleArm (5);

    CHECK_FALSE (p.armed (5));
    CHECK (p.alerts.empty());
}

TEST_CASE ("Strip clone refuses with the reason and leaves the undo history alone")
{
    Probe p;

    SECTION ("frozen")
    {
        p.refusal = CloneTrackAction::Refusal::Frozen;
        CHECK_FALSE (p.actions.clone (5, 6));
        REQUIRE (p.alerts.size() == 1);
        CHECK (p.alerts[0].message
               == "Unfreeze the track, then clone it again. A frozen track can't be cloned or cloned onto.");
    }
    SECTION ("playing")
    {
        p.refusal = CloneTrackAction::Refusal::Playing;
        CHECK_FALSE (p.actions.clone (5, 6));
        REQUIRE (p.alerts.size() == 1);
        CHECK (p.alerts[0].message == "Stop playback, then clone the track again.");
    }

    SECTION ("the plug-in state could not be captured")
    {
        p.canPerform = false;
        CHECK_FALSE (p.actions.clone (5, 6));
        REQUIRE (p.alerts.size() == 1);
        CHECK (p.alerts[0].message == "A plug-in on one of these tracks could not provide its current settings. "
                                      "Check both inserts and try again.");
    }

    REQUIRE (p.alerts.size() == 1);
    CHECK (p.alerts[0].title == "Can't clone track");
    CHECK (p.clonesMade.size() == (p.canPerform ? 0u : 1u));
    CHECK_FALSE (p.undo.canUndo());
}

TEST_CASE ("Strip clone performs one \"Clone track\" step when nothing refuses")
{
    Probe p;

    CHECK (p.actions.clone (5, 6));

    CHECK (p.alerts.empty());
    CHECK (p.clonesMade == std::vector<std::pair<int, int>> { { 5, 6 } });
    CHECK (p.undo.getUndoDescription() == "Clone track");
}

TEST_CASE ("Strip colour is one undoable \"Track colour\" step")
{
    Probe p;
    const auto before = p.session.track (5).colour;
    const std::uint32_t red = 0xffd03030;

    p.actions.colour (5, red);
    CHECK (p.session.track (5).colour == red);
    CHECK (p.undo.getUndoDescription() == "Track colour");

    p.actions.colour (5, red);
    CHECK (p.undo.getUndoDescriptions().size() == 1);

    p.undo.undo();
    CHECK (p.session.track (5).colour == before);
}
