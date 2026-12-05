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

// The editors the host has up, and what the service asked of it.
struct Rig
{
    std::vector<EditorRef> up;
    std::vector<EditorRef> refused;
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
               { EditorKind::channelSends, 4 }, { EditorKind::channelComp, 6 }, kBusComp };
    rig.editors.closeTrack (4);
    CHECK (rig.up == std::vector<EditorRef> { { EditorKind::channelComp, 6 }, kBusComp });
}
