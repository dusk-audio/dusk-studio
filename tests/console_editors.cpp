#include <catch2/catch_test_macros.hpp>

#include "ui/console/ConsoleEditors.h"

#include <algorithm>
#include <array>
#include <functional>
#include <utility>
#include <vector>

using namespace duskstudio;
using namespace duskstudio::console;

namespace
{
constexpr EditorRef kTrackEq { EditorKind::channelEq, 0 };
constexpr EditorRef kTrackComp { EditorKind::channelComp, 0 };
constexpr EditorRef kBusComp { EditorKind::busComp, 1 };
constexpr EditorRef kBusEq { EditorKind::busEq, 2 };
constexpr EditorRef kMasterTape { EditorKind::masterTape, 0 };
constexpr EditorRef kInput { EditorKind::channelInput, 3 };
constexpr EditorRef kHardwareInsert { EditorKind::channelHardwareInsert, 3 };
constexpr EditorRef kFreeze { EditorKind::channelFreeze, 3 };

// The editors the host has up, and what the service asked of it.
struct Rig
{
    std::vector<EditorRef> up;
    std::vector<EditorRef> refused;
    std::vector<EditorRef> cancelled;
    int opens = 0;
    // The shell's modal hook, which every editor's own open runs.
    std::function<void()> beforeOpen;
    ConsoleEditors editors { backend() };

    EditorBackend backend()
    {
        EditorBackend b;
        b.open = [this] (EditorRef editor)
        {
            ++opens;
            if (beforeOpen) beforeOpen();
            if (std::find (refused.begin(), refused.end(), editor) != refused.end()) return false;
            up.push_back (editor);
            return true;
        };
        b.close = [this] (EditorRef editor)
        {
            up.erase (std::remove (up.begin(), up.end(), editor), up.end());
            // The unit editor's close takes the SFZ Manager over the same insert with it.
            if (editor.kind == EditorKind::channelUnit)
                up.erase (std::remove (up.begin(), up.end(), EditorRef { EditorKind::sfzLibrary, editor.index }),
                          up.end());
        };
        b.isOpen = [this] (EditorRef editor) { return std::find (up.begin(), up.end(), editor) != up.end(); };
        b.cancel = [this, close = b.close] (EditorRef editor)
        {
            cancelled.push_back (editor);
            close (editor);
        };
        return b;
    }
};
} // namespace

TEST_CASE ("Console editors: one is up at a time", "[console][editors]")
{
    Rig rig;
    REQUIRE (rig.editors.open (kTrackEq));
    REQUIRE (rig.editors.open (kBusComp));
    CHECK_FALSE (rig.editors.isOpen (kTrackEq));
    CHECK (rig.up == std::vector<EditorRef> { kBusComp });

    SECTION ("opening the one that is up opens nothing new")
    {
        const int opens = rig.opens;
        CHECK (rig.editors.open (kBusComp));
        CHECK (rig.opens == opens);
    }
    SECTION ("a label click toggles")
    {
        CHECK_FALSE (rig.editors.toggle (kBusComp));
        CHECK (rig.up.empty());
        CHECK (rig.editors.toggle (kTrackComp));
        CHECK (rig.up == std::vector<EditorRef> { kTrackComp });
    }
    SECTION ("an open that fails leaves nothing up and nothing to dismiss")
    {
        rig.refused.push_back (kMasterTape);
        CHECK_FALSE (rig.editors.open (kMasterTape));
        CHECK (rig.up.empty());
        CHECK_FALSE (rig.editors.top().has_value());
    }
    SECTION ("the shell's modal hook inside the open does not lose the new editor")
    {
        rig.beforeOpen = [&rig] { rig.editors.closeAll(); };
        REQUIRE (rig.editors.open (kTrackComp));
        CHECK (rig.up == std::vector<EditorRef> { kTrackComp });
        CHECK (rig.editors.top() == kTrackComp);
    }
}

TEST_CASE ("Console editors: Escape closes the top editor and leaves the ones with their own Escape",
           "[console][editors]")
{
    Rig rig;
    CHECK_FALSE (rig.editors.closeTopEditor());

    SECTION ("the one up")
    {
        REQUIRE (rig.editors.open ({ EditorKind::channelUnit, 7 }));
        CHECK (rig.editors.closeTopEditor());
        CHECK (rig.up.empty());
        CHECK_FALSE (rig.editors.closeTopEditor());
    }
    SECTION ("editors opened past the service go master first, then buses, then strips in order")
    {
        rig.up = { { EditorKind::channelComp, 3 }, { EditorKind::channelEq, 9 }, kBusComp, kMasterTape };
        REQUIRE (rig.editors.closeTopEditor());
        CHECK (rig.up == std::vector<EditorRef> { { EditorKind::channelComp, 3 }, { EditorKind::channelEq, 9 }, kBusComp });
        REQUIRE (rig.editors.closeTopEditor());
        REQUIRE (rig.editors.closeTopEditor());
        CHECK (rig.up == std::vector<EditorRef> { { EditorKind::channelEq, 9 } });
    }
    SECTION ("the one opened through the service goes before those opened past it")
    {
        REQUIRE (rig.editors.open ({ EditorKind::channelEq, 12 }));
        rig.up.push_back (kMasterTape);
        REQUIRE (rig.editors.closeTopEditor());
        CHECK (rig.up == std::vector<EditorRef> { kMasterTape });
    }
    SECTION ("the bus EQ and the SFZ Manager take their own Escape")
    {
        REQUIRE (rig.editors.open (kBusEq));
        CHECK_FALSE (rig.editors.closeTopEditor());
        REQUIRE (rig.editors.open ({ EditorKind::sfzLibrary, 4 }));
        CHECK_FALSE (rig.editors.closeTopEditor());
        CHECK (rig.editors.top() == EditorRef { EditorKind::sfzLibrary, 4 });
    }
    SECTION ("an editor that closed itself is no longer the top")
    {
        REQUIRE (rig.editors.open (kTrackComp));
        rig.up.clear();
        CHECK_FALSE (rig.editors.top().has_value());
        CHECK_FALSE (rig.editors.closeTopEditor());
    }
}

TEST_CASE ("Console editors: a modal or a new session closes every editor but the bus EQ", "[console][editors]")
{
    Rig rig;
    REQUIRE (rig.editors.open (kTrackEq));
    rig.up.push_back (kMasterTape);
    rig.up.push_back ({ EditorKind::sfzLibrary, 5 });
    rig.up.push_back (kBusEq);
    rig.editors.closeAll();
    CHECK (rig.up == std::vector<EditorRef> { kBusEq });
    CHECK_FALSE (rig.editors.closeTopEditor());
}

TEST_CASE ("Console editors: a track move closes the editors over the strips that move", "[console][editors]")
{
    Rig rig;
    std::array<int, TrackMovePlan::kNumTracks> newToOld {};
    for (int t = 0; t < TrackMovePlan::kNumTracks; ++t) newToOld[(size_t) t] = t;
    std::swap (newToOld[0], newToOld[1]);
    const auto plan = trackMoveFromNewToOld (newToOld);
    REQUIRE (plan.has_value());

    SECTION ("an editor on a moving track closes")
    {
        REQUIRE (rig.editors.open ({ EditorKind::channelComp, 1 }));
        rig.editors.closeForTrackMove (*plan);
        CHECK (rig.up.empty());
    }
    SECTION ("an editor on a track that stays follows it, as does a bus or master editor")
    {
        for (const auto editor : { EditorRef { EditorKind::channelEq, 5 }, kBusComp, kMasterTape })
        {
            REQUIRE (rig.editors.open (editor));
            rig.editors.closeForTrackMove (*plan);
            CHECK (rig.up == std::vector<EditorRef> { editor });
        }
    }
}

TEST_CASE ("Console editors: a strip that goes takes its editors with it", "[console][editors]")
{
    Rig rig;
    rig.up = { { EditorKind::channelEq, 4 }, { EditorKind::sfzLibrary, 4 }, { EditorKind::channelUnit, 4 },
               { EditorKind::channelSends, 4 }, { EditorKind::channelInput, 4 }, { EditorKind::channelComp, 6 },
               kBusComp };
    rig.editors.closeTrack (4);
    CHECK (rig.up == std::vector<EditorRef> { { EditorKind::channelComp, 6 }, kBusComp });
}

TEST_CASE ("Console editors: a dialog stays up under a modal and goes with the session", "[console][editors]")
{
    Rig rig;
    for (const auto dialog : { kInput, kHardwareInsert, kFreeze })
    {
        REQUIRE (rig.editors.open (dialog));
        rig.up.push_back (kMasterTape);
        rig.editors.closeForModal();
        CHECK (rig.up == std::vector<EditorRef> { dialog });
        CHECK (rig.editors.top() == dialog);
        rig.editors.closeAll();
        CHECK (rig.up.empty());
    }

    SECTION ("opening a dialog closes the editor that was up, as any editor does")
    {
        REQUIRE (rig.editors.open (kTrackEq));
        REQUIRE (rig.editors.open (kInput));
        CHECK (rig.up == std::vector<EditorRef> { kInput });
    }
    SECTION ("the shell's modal hook inside a dialog's open keeps it")
    {
        rig.beforeOpen = [&rig] { rig.editors.closeForModal(); };
        REQUIRE (rig.editors.open (kHardwareInsert));
        CHECK (rig.editors.top() == kHardwareInsert);
    }
}

TEST_CASE ("Console editors: an editor a list drops over stays up under it, and only then", "[console][editors]")
{
    Rig rig;
    REQUIRE (rig.editors.open (kTrackEq));
    rig.editors.keepUnderList (kTrackEq);
    rig.editors.closeForModal();
    CHECK (rig.up == std::vector<EditorRef> { kTrackEq });
    CHECK (rig.editors.top() == kTrackEq);
    rig.editors.keepUnderList (kBusComp);
    rig.editors.closeForModal();
    CHECK (rig.up.empty());
    REQUIRE (rig.editors.open (kTrackEq));
    rig.editors.keepUnderList (std::nullopt);
    rig.editors.closeForModal();
    CHECK (rig.up.empty());
    REQUIRE (rig.editors.open (kTrackEq));
    rig.editors.keepUnderList (kTrackEq);
    rig.editors.closeAll();
    CHECK (rig.up.empty());
}

TEST_CASE ("Console editors: a press outside closes every dialog but the freeze panel", "[console][editors]")
{
    Rig rig;
    for (const auto closes : { kTrackEq, kInput, kHardwareInsert })
    {
        REQUIRE (rig.editors.open (closes));
        rig.editors.pressOutside (closes);
        CHECK (rig.up.empty());
    }
    REQUIRE (rig.editors.open (kFreeze));
    rig.editors.pressOutside (kFreeze);
    CHECK (rig.up == std::vector<EditorRef> { kFreeze });
    CHECK (rig.cancelled.empty());
}

TEST_CASE ("Console editors: Escape cancels a dialog and leaves the freeze panel to its button", "[console][editors]")
{
    Rig rig;
    REQUIRE (rig.editors.open (kHardwareInsert));
    CHECK (rig.editors.closeTopEditor());
    CHECK (rig.up.empty());
    CHECK (rig.cancelled == std::vector<EditorRef> { kHardwareInsert });
    CHECK_FALSE (rig.editors.top().has_value());

    REQUIRE (rig.editors.open (kFreeze));
    CHECK_FALSE (rig.editors.closeTopEditor());
    CHECK (rig.up == std::vector<EditorRef> { kFreeze });
    CHECK (rig.editors.top() == kFreeze);
}
