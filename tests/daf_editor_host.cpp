#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "ui/NativeEmbeddedParent.h"
#include "ui/imgui/DafEditorHost.h"
#include "ui/imgui/PanelCover.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

// The traffic between a built-in unit's own plug-in editor and the unit, driven
// through a stand-in editor so none of it needs a window: values pushed in as they
// change, edits coming back out, the gesture that marks a parameter touched, the
// two-tick close, the synchronous teardown that has to leave nothing holding the
// unit's DSP, an editor that fails in its own pump, and the first-frame marker a
// run that never came back leaves behind.

using duskstudio::imgui::DafEditorHost;
using Catch::Matchers::WithinAbs;

namespace
{
constexpr std::uintptr_t kParent = 0x1234;

// A stand-in for the plug-in's editor: records what the host does to it and lets a
// test drive the editor's side of the conversation.
class FakeEditor final : public duskstudio::builtin::DafEditor
{
public:
    FakeEditor (duskstudio::builtin::DafEditorCallbacks cb, const int* unitDsp)
        : callbacks (std::move (cb)), dsp (unitDsp) {}

    ~FakeEditor() override
    {
        if (duringDestroy) duringDestroy();
        ++destroyed();
    }

    bool setEmbeddedGeometry (int, int, std::uint32_t, std::uint32_t, double) noexcept override { return false; }
    bool setEmbeddedVisible (bool) noexcept override { return false; }
    std::uint64_t completedDisplayCount() const noexcept override { return 0; }

    bool setOffset (int x, int y) noexcept override
    {
        offsetX = x;
        offsetY = y;
        ++offsetCalls;
        return placeable;
    }

    void setSize (std::uint32_t w, std::uint32_t h) override
    {
        sizeW = w;
        sizeH = h;
    }

    // Reads the unit's DSP the way a plug-in's own UI polls the instance
    // pointer it was handed: a pump after that instance is freed is the
    // use-after-free this file exists to keep out.
    bool idle() noexcept override
    {
        ++idles;
        observed = *dsp;
        if (duringIdle)
            duringIdle();
        return alive;
    }

    void parameterChanged (std::uint32_t index, float value) override
    {
        pushed.push_back ({ index, value });
    }

    std::uint32_t width() const noexcept override  { return sizeW; }
    std::uint32_t height() const noexcept override { return sizeH; }
    bool wantsKeyboard() noexcept override
    {
        ++keyboardQuestions;
        return typing;
    }
    std::uintptr_t nativeWindow() const noexcept override { return 0x5a5a; }

    void setHostCover (float dim, bool blocksInput) noexcept override
    {
        coverDim = dim;
        coverBlocks = blocksInput;
    }
    std::uint32_t takeHostCoverPresses() noexcept override { return std::exchange (heldPresses, 0u); }

    // The editor's side: what the plug-in's UI would call.
    void edit (std::uint32_t index, float value) { callbacks.parameterEdited (index, value); }
    void gesture (std::uint32_t index, bool started) { callbacks.gesture (index, started); }

    static int& destroyed() { static int count = 0; return count; }

    struct Push { std::uint32_t index; float value; };

    duskstudio::builtin::DafEditorCallbacks callbacks;
    // What the editor's own loop does on its next turn.
    std::function<void()> duringIdle;
    std::function<void()> duringDestroy;
    const int* dsp = nullptr;
    int observed = 0;
    std::vector<Push> pushed;
    int offsetX = 0, offsetY = 0, offsetCalls = 0, idles = 0;
    std::uint32_t sizeW = 0, sizeH = 0;
    bool placeable = true;
    bool alive = true;
    float coverDim = 0.0f;
    bool coverBlocks = false;
    // Presses the editor's window held back under the host's cover.
    std::uint32_t heldPresses = 0;
    // A field in the editor is open for typing.
    bool typing = false;
    int keyboardQuestions = 0;
};

// A stand-in unit: four controls, the last one an output the unit writes itself,
// an integer control it conforms the way a plug-in would, and the DSP instance
// it hands its editor - owned here exactly as the real unit owns it, so a test
// can free it and see what the editor does next.
struct FakeUnit
{
    std::unique_ptr<int> dsp = std::make_unique<int> (42);
    std::vector<float> values { 0.25f, 1.0f, 0.5f, 0.0f };
    std::vector<int> touched;
    int editorsBuilt = 0;
    bool refuse = false;
    std::string refusal;
    FakeEditor* live = nullptr;

    DafEditorHost::Unit wire()
    {
        DafEditorHost::Unit unit;
        unit.createEditor = [this] (std::uintptr_t, std::uint32_t w, std::uint32_t h, double,
                                    duskstudio::builtin::DafEditorCallbacks callbacks,
                                    std::string& errorOut)
            -> std::unique_ptr<duskstudio::builtin::DafEditor>
        {
            if (refuse)
            {
                errorOut = refusal;
                return nullptr;
            }
            auto editor = std::make_unique<FakeEditor> (std::move (callbacks), dsp.get());
            editor->sizeW = w;
            editor->sizeH = h;
            editor->placeable = placeable;
            live = editor.get();
            ++editorsBuilt;
            return editor;
        };
        unit.paramCount = [this] { return (int) values.size(); };
        unit.paramValue = [this] (int index) { return values[(std::size_t) index]; };
        unit.setParam = [this] (int index, float value)
        {
            // Control 1 is an integer, as a plug-in's mode switch would be.
            values[(std::size_t) index] = index == 1 ? std::round (value) : value;
        };
        unit.noteTouched = [this] (int index) { touched.push_back (index); };
        return unit;
    }

    bool placeable = true;
};

DafEditorHost::Geometry geometryAt (int x, int y, std::uint32_t w, std::uint32_t h,
                                    double scale = 1.0)
{
    return { x, y, w, h, scale };
}

// ctest runs cases as parallel processes, so the name has to be claimed by the
// creation itself rather than merely be unlikely.
std::filesystem::path makeTempDir()
{
    std::random_device entropy;
    for (int attempt = 0; attempt < 64; ++attempt)
    {
        const auto candidate = std::filesystem::temp_directory_path()
                             / ("dusk-daf-editor-host-" + std::to_string (entropy()));
        std::error_code ec;
        if (std::filesystem::create_directory (candidate, ec))
            return candidate;
    }
    FAIL ("could not create a temporary directory");
    return {};
}

struct Rig
{
    explicit Rig (std::filesystem::path marker = {})
        : host ("daf-editor-test", "Tape Echo 2", std::move (marker), /*pumpIntervalMs*/ 0)
    {
        host.setUnit (unit.wire());

        DafEditorHost::Callbacks callbacks;
        callbacks.closed = [this] { ++closes; };
        callbacks.geometry = [this] { return wanted; };
        host.setCallbacks (std::move (callbacks));
    }

    FakeUnit unit;
    DafEditorHost host;
    DafEditorHost::Geometry wanted = geometryAt (10, 20, 900, 340);
    int closes = 0;
};

#if defined (__linux__)
std::uintptr_t keptPressesIn = 0;
#endif
std::uintptr_t raisedChild = 0;
std::vector<std::pair<std::uintptr_t, std::uintptr_t>> keyboardReleases;
bool keyboardRests = false;
} // namespace

// Stands in for the one that asks Win32.
void duskstudio::platform::raiseChildOverSiblings (std::uintptr_t nativeChild) { raisedChild = nativeChild; }

TEST_CASE ("a plug-in editor opens over the panels around it", "[builtin][daf][editor]")
{
    Rig rig;
    raisedChild = 0;
    REQUIRE (rig.host.open (kParent, rig.wanted));
    REQUIRE (raisedChild == rig.unit.live->nativeWindow());

    // A new display scale builds the window again, which puts it back at the bottom.
    raisedChild = 0;
    rig.host.setGeometry (geometryAt (10, 20, 900, 340, 2.0));
    REQUIRE (rig.unit.editorsBuilt == 2);
    REQUIRE (raisedChild == rig.unit.live->nativeWindow());
}

// Stands in for the one that asks the window system.
void duskstudio::platform::releaseKeyboardFromChild (std::uintptr_t nativeChild, std::uintptr_t nativeParent)
{
    keyboardReleases.push_back ({ nativeChild, nativeParent });
    keyboardRests = false;
}
bool duskstudio::platform::keyboardRestsInChild (std::uintptr_t) { return keyboardRests; }

TEST_CASE ("a plug-in editor hands the keyboard back as it goes", "[builtin][daf][editor]")
{
    Rig rig;
    keyboardReleases.clear();
    REQUIRE (rig.host.open (kParent, rig.wanted));
    REQUIRE (keyboardReleases.empty());
    const auto child = rig.unit.live->nativeWindow();

    SECTION ("closed") { rig.host.close(); rig.host.tick(); }
    SECTION ("shut down") { rig.host.shutdown(); }

    REQUIRE (keyboardReleases.size() == 1);
    REQUIRE (keyboardReleases.front().first == child);
    REQUIRE (keyboardReleases.front().second == kParent);
}

TEST_CASE ("a plug-in editor hands back the keyboard a press left in it", "[builtin][daf][editor]")
{
    Rig rig;
    keyboardReleases.clear();
    keyboardRests = false;
    REQUIRE (rig.host.open (kParent, rig.wanted));
    auto& editor = *rig.unit.live;
    rig.host.tick();
    REQUIRE (keyboardReleases.empty());
    REQUIRE (editor.keyboardQuestions == 0);

    SECTION ("with no field open")
    {
        keyboardRests = true;
        rig.host.tick();
        REQUIRE (keyboardReleases.size() == 1);
        REQUIRE (keyboardReleases.front().first == editor.nativeWindow());
        REQUIRE (keyboardReleases.front().second == kParent);

        // A second press before the next turn takes it again.
        keyboardRests = true;
        rig.host.tick();
        REQUIRE (keyboardReleases.size() == 2);
    }
    SECTION ("but not while a field is open")
    {
        editor.typing = true;
        keyboardRests = true;
        for (int turn = 0; turn < 3; ++turn)
            rig.host.tick();
        REQUIRE (keyboardReleases.empty());
        REQUIRE (editor.keyboardQuestions == 1);

        // The next press closes the field.
        keyboardRests = false;
        rig.host.tick();
        editor.typing = false;
        keyboardRests = true;
        rig.host.tick();
        REQUIRE (keyboardReleases.size() == 1);
    }
}

#if defined (__linux__)
// Stands in for the one that asks the X server.
void duskstudio::platform::keepPressesInChild (std::uintptr_t nativeChild) { keptPressesIn = nativeChild; }

TEST_CASE ("a plug-in editor keeps its presses from the window around it", "[builtin][daf][editor]")
{
    Rig rig;
    keptPressesIn = 0;
    REQUIRE (rig.host.open (kParent, rig.wanted));
    REQUIRE (keptPressesIn == rig.unit.live->nativeWindow());
}
#endif

TEST_CASE ("a plug-in editor host pushes every value in when it opens", "[builtin][daf][editor]")
{
    Rig rig;
    REQUIRE (rig.host.open (kParent, rig.wanted));
    REQUIRE (rig.host.isOpen());
    REQUIRE (rig.unit.live->offsetCalls == 1);
    REQUIRE (rig.unit.live->offsetX == 10);
    // Before the editor's first pump, which can draw its first frame, and
    // again after it, over whatever the editor seeded itself with there.
    REQUIRE (rig.unit.live->idles == 0);
    REQUIRE (rig.unit.live->pushed.size() == rig.unit.values.size());
    REQUIRE (rig.host.shownValueForScenario (2).has_value());

    rig.host.tick();
    REQUIRE (rig.unit.live->idles == 1);
    REQUIRE (rig.unit.live->pushed.size() == 2 * rig.unit.values.size());
    for (std::size_t i = 0; i < rig.unit.live->pushed.size(); ++i)
        REQUIRE_THAT (rig.unit.live->pushed[i].value,
                      WithinAbs (rig.unit.values[i % rig.unit.values.size()], 1e-9));

    // Only what changed afterwards, meters included: the unit writes control 3.
    rig.unit.live->pushed.clear();
    rig.host.tick();
    REQUIRE (rig.unit.live->pushed.empty());

    rig.unit.values[3] = 0.8f;
    rig.host.tick();
    REQUIRE (rig.unit.live->pushed.size() == 1);
    REQUIRE (rig.unit.live->pushed[0].index == 3u);
    REQUIRE_THAT (rig.unit.live->pushed[0].value, WithinAbs (0.8, 1e-6));
}

TEST_CASE ("a plug-in editor dims under a shell menu and a press on it ends the menu",
           "[builtin][daf][editor]")
{
    Rig rig;
    REQUIRE (rig.host.open (kParent, rig.wanted));
    std::optional<float> menuDim;
    int dismissals = 0;
    auto menu = std::make_unique<duskstudio::imgui::PanelCover> ([&menuDim] { return menuDim; },
                                                                 [&dismissals] { ++dismissals; });
    // A cover not up yet covers nothing.
    rig.host.tick();
    REQUIRE_THAT (rig.unit.live->coverDim, WithinAbs (0.0, 1e-9));
    REQUIRE_FALSE (rig.unit.live->coverBlocks);

    SECTION ("a dropdown intercepts the outside press without dimming the editor") { menuDim = 0.0f; }
    SECTION ("a regular menu dims the editor") { menuDim = 0.82f; }
    REQUIRE (menuDim.has_value());
    rig.host.tick();
    REQUIRE_THAT (rig.unit.live->coverDim, WithinAbs (*menuDim, 1e-6));
    REQUIRE (rig.unit.live->coverBlocks);
    REQUIRE_THAT (rig.host.coverForScenario(), WithinAbs (*menuDim, 1e-6));

    // A press the editor held back ends the menu, once.
    rig.unit.live->heldPresses = 1;
    rig.host.tick();
    REQUIRE (dismissals == 1);
    rig.host.tick();
    REQUIRE (dismissals == 1);

    // The press that ended a menu can reach the editor after the menu has gone.
    menu.reset();
    rig.host.tick();
    REQUIRE_THAT (rig.unit.live->coverDim, WithinAbs (0.0, 1e-9));
    REQUIRE (rig.unit.live->coverBlocks);
    REQUIRE_THAT (rig.host.coverForScenario(), WithinAbs (0.0, 1e-9));
}

TEST_CASE ("a plug-in editor opened over a shell menu is not under it", "[builtin][daf][editor]")
{
    int dismissals = 0;
    const duskstudio::imgui::PanelCover menu ([] { return 0.82f; }, [&dismissals] { ++dismissals; });
    Rig rig;
    REQUIRE (rig.host.open (kParent, rig.wanted));
    rig.host.tick();
    REQUIRE_THAT (rig.unit.live->coverDim, WithinAbs (0.0, 1e-9));
    REQUIRE_FALSE (rig.unit.live->coverBlocks);
    REQUIRE_THAT (rig.host.coverForScenario(), WithinAbs (0.0, 1e-9));

    // A press on it is the editor's own and leaves the menu up.
    rig.unit.live->heldPresses = 1;
    rig.host.tick();
    REQUIRE (dismissals == 0);
}

TEST_CASE ("every open plug-in editor hears of a shell menu before any of them pumps",
           "[builtin][daf][editor]")
{
    Rig pumping;
    Rig other;
    REQUIRE (pumping.host.open (kParent, pumping.wanted));
    REQUIRE (other.host.open (kParent, other.wanted));
    const duskstudio::imgui::PanelCover menu ([] { return 0.82f; }, [] {});

    // On Wayland one pump hands every editor on the shared connection its events.
    pumping.host.tick();
    REQUIRE_THAT (other.unit.live->coverDim, WithinAbs (0.82, 1e-6));
    REQUIRE (other.unit.live->coverBlocks);
    REQUIRE (other.unit.live->idles == 0);
}

TEST_CASE ("an edit in a plug-in editor reaches the unit and does not come back",
           "[builtin][daf][editor]")
{
    Rig rig;
    REQUIRE (rig.host.open (kParent, rig.wanted));
    rig.host.tick();
    rig.unit.live->pushed.clear();

    rig.unit.live->edit (0, 0.75f);
    REQUIRE_THAT (rig.unit.values[0], WithinAbs (0.75, 1e-9));

    // The control the user is working is not written back into.
    rig.host.tick();
    REQUIRE (rig.unit.live->pushed.empty());

    // A control the unit conforms is pushed back, because what it holds is not
    // what the editor sent.
    rig.unit.live->edit (1, 2.4f);
    REQUIRE_THAT (rig.unit.values[1], WithinAbs (2.0, 1e-9));
    rig.host.tick();
    REQUIRE (rig.unit.live->pushed.empty());
}

TEST_CASE ("a gesture marks the parameter touched once, as it opens", "[builtin][daf][editor]")
{
    Rig rig;
    REQUIRE (rig.host.open (kParent, rig.wanted));

    rig.unit.live->gesture (2, true);
    REQUIRE (rig.unit.touched == std::vector<int> { 2 });

    rig.unit.live->gesture (2, false);
    REQUIRE (rig.unit.touched == std::vector<int> { 2 });
}

TEST_CASE ("a program loaded inside the editor's own loop marks no touch", "[builtin][daf][editor]")
{
    Rig rig;
    REQUIRE (rig.host.open (kParent, rig.wanted));
    rig.host.tick();
    auto& editor = *rig.unit.live;

    // A preset picked in the editor, or a MIDI program change synced into it,
    // works every control in one turn of the editor's loop, a gesture apiece.
    // The values land, but nothing was touched by hand.
    editor.duringIdle = [&editor]
    {
        for (std::uint32_t i = 0; i < 3; ++i)
        {
            editor.gesture (i, true);
            editor.edit (i, 0.5f);
            editor.gesture (i, false);
        }
    };
    rig.host.tick();
    REQUIRE_THAT (rig.unit.values[2], WithinAbs (0.5, 1e-9));
    REQUIRE (rig.unit.touched.empty());

    // A hand works one control at a time, inside one turn or across several.
    editor.duringIdle = [&editor]
    {
        editor.gesture (2, true);
        editor.edit (2, 0.75f);
        editor.gesture (2, false);
    };
    rig.host.tick();
    REQUIRE (rig.unit.touched == std::vector<int> { 2 });

    editor.duringIdle = [&editor]
    {
        editor.gesture (0, true);
        editor.edit (0, 0.1f);
    };
    rig.host.tick();
    REQUIRE (rig.unit.touched == std::vector<int> { 2, 0 });
    editor.duringIdle = [&editor] { editor.gesture (0, false); };
    rig.host.tick();
    REQUIRE (rig.unit.touched == std::vector<int> { 2, 0 });
    editor.duringIdle = nullptr;
}

TEST_CASE ("a plug-in editor host follows the geometry it is given", "[builtin][daf][editor]")
{
    Rig rig;
    REQUIRE (rig.host.open (kParent, rig.wanted));
    rig.host.tick();

    rig.wanted = geometryAt (40, 50, 600, 226);
    rig.host.tick();
    REQUIRE (rig.unit.live->sizeW == 600u);
    REQUIRE (rig.unit.live->offsetX == 40);
    REQUIRE (rig.unit.editorsBuilt == 1);

    // A display-scale change cannot be applied to a built window, so the editor
    // is rebuilt for it.
    rig.wanted = geometryAt (40, 50, 600, 226, 2.0);
    rig.host.tick();
    REQUIRE (rig.unit.editorsBuilt == 2);
    REQUIRE (rig.host.isOpen());
}

TEST_CASE ("a plug-in editor closes over two ticks and reopens", "[builtin][daf][editor]")
{
    Rig rig;
    const int before = FakeEditor::destroyed();
    REQUIRE (rig.host.open (kParent, rig.wanted));
    rig.host.tick();

    rig.host.close();
    REQUIRE (rig.host.isOpen());
    rig.host.tick();
    REQUIRE (FakeEditor::destroyed() == before + 1);
    REQUIRE (rig.closes == 0);

    rig.host.tick();
    REQUIRE (rig.closes == 1);
    REQUIRE_FALSE (rig.host.isOpen());

    REQUIRE (rig.host.open (kParent, rig.wanted));
    rig.host.tick();
    REQUIRE (rig.unit.editorsBuilt == 2);
    REQUIRE (rig.unit.live->idles == 1);
}

TEST_CASE ("a plug-in editor host hands its editor back before the unit's DSP goes",
           "[builtin][daf][editor]")
{
    // close() only asks for a teardown two pump ticks away, so a caller that
    // frees the unit after calling it leaves a stale editor pumping over freed
    // memory. shutdown() is what the removal and replacement paths use instead.
    SECTION ("the unit is removed")
    {
        Rig rig;
        const int before = FakeEditor::destroyed();
        REQUIRE (rig.host.open (kParent, rig.wanted));
        rig.host.tick();

        rig.host.shutdown();
        REQUIRE (FakeEditor::destroyed() == before + 1);
        REQUIRE_FALSE (rig.host.isOpen());

        rig.unit.dsp.reset();
        rig.host.tick();
        // The caller asked for this, so it is not told about it as a close.
        REQUIRE (rig.closes == 0);
    }

    SECTION ("the unit is replaced by the same unit")
    {
        Rig rig;
        REQUIRE (rig.host.open (kParent, rig.wanted));
        rig.host.tick();

        rig.host.shutdown();
        // The successor can land on the address the old instance was freed
        // from, which is why the editor goes first rather than being reused.
        rig.unit.dsp = std::make_unique<int> (7);
        REQUIRE (rig.host.open (kParent, rig.wanted));
        rig.host.tick();

        REQUIRE (rig.unit.editorsBuilt == 2);
        REQUIRE (rig.unit.live->dsp == rig.unit.dsp.get());
        REQUIRE (rig.unit.live->observed == 7);
    }

    SECTION ("the editor was already on its way out")
    {
        Rig rig;
        REQUIRE (rig.host.open (kParent, rig.wanted));
        rig.host.tick();

        rig.host.close();
        rig.host.shutdown();
        rig.unit.dsp.reset();

        // The pending close is spent, so no later tick pumps or reports one.
        rig.host.tick();
        rig.host.tick();
        REQUIRE (rig.closes == 0);
        REQUIRE_FALSE (rig.host.isOpen());
    }

    SECTION ("an editor ends its open gesture during destruction")
    {
        Rig rig;
        REQUIRE (rig.host.open (kParent, rig.wanted));
        rig.unit.live->duringDestroy = [&] { rig.unit.live->gesture (0, false); };
        rig.host.shutdown();
        REQUIRE (rig.unit.touched.empty());
    }
}

TEST_CASE ("a synchronous teardown is idempotent and leaves the host reusable",
           "[builtin][daf][editor]")
{
    Rig rig;
    rig.host.shutdown();
    REQUIRE_FALSE (rig.host.isOpen());

    REQUIRE (rig.host.open (kParent, rig.wanted));
    rig.host.tick();
    const int before = FakeEditor::destroyed();
    rig.host.shutdown();
    rig.host.shutdown();
    REQUIRE (FakeEditor::destroyed() == before + 1);

    REQUIRE (rig.host.open (kParent, rig.wanted));
    rig.host.tick();
    REQUIRE (rig.host.isOpen());
    REQUIRE (rig.unit.editorsBuilt == 2);
    REQUIRE (rig.unit.live->idles == 1);
}

TEST_CASE ("a plug-in editor host names its editor's window only while it is open",
           "[builtin][daf][editor]")
{
    Rig rig;
    REQUIRE (rig.host.nativeWindow() == 0u);

    REQUIRE (rig.host.open (kParent, rig.wanted));
    rig.host.tick();
    REQUIRE (rig.host.nativeWindow() == 0x5a5au);

    // A window on its way down is not one to read.
    rig.host.close();
    REQUIRE (rig.host.nativeWindow() == 0u);
    rig.host.tick();
    rig.host.tick();
    REQUIRE_FALSE (rig.host.isOpen());
    REQUIRE (rig.host.nativeWindow() == 0u);
}

TEST_CASE ("an editor that fails inside its own pump takes itself down",
           "[builtin][daf][editor]")
{
    Rig rig;
    REQUIRE (rig.host.open (kParent, rig.wanted));
    rig.host.tick();

    rig.unit.live->alive = false;
    rig.host.tick();
    REQUIRE (rig.closes == 1);
    REQUIRE_FALSE (rig.host.isOpen());

    // Nothing is pumped afterwards, and a later tick is harmless.
    rig.host.tick();
    REQUIRE (rig.closes == 1);
}

TEST_CASE ("a plug-in editor host refuses what it cannot open", "[builtin][daf][editor]")
{
    SECTION ("a parent that is not ready")
    {
        Rig rig;
        REQUIRE_FALSE (rig.host.open (0, rig.wanted));
        REQUIRE_FALSE (rig.host.isOpen());
    }

    SECTION ("a plug-in that cannot build one")
    {
        Rig rig;
        rig.unit.refuse = true;
        rig.unit.refusal = "cannot embed (no context).";
        REQUIRE_FALSE (rig.host.open (kParent, rig.wanted));
        REQUIRE (rig.host.lastOpenFailure().find ("cannot embed (no context).")
                 != std::string::npos);
    }

    SECTION ("a display backend that cannot place an embedded child")
    {
        Rig rig;
        rig.unit.placeable = false;
        const int before = FakeEditor::destroyed();
        REQUIRE_FALSE (rig.host.open (kParent, rig.wanted));
        REQUIRE (FakeEditor::destroyed() == before + 1);
        REQUIRE (rig.host.lastOpenFailure().find ("display backend") != std::string::npos);
        REQUIRE_FALSE (rig.host.isOpen());
    }
}

TEST_CASE ("a first-frame marker refuses the editor until it is deleted",
           "[builtin][daf][editor]")
{
    const auto dir = makeTempDir();
    const auto marker = dir / "daf-editor-first-frame";
    {
        std::ofstream out (marker);
        out << "this display\n";
    }

    {
        Rig rig (marker);
        REQUIRE_FALSE (rig.host.open (kParent, rig.wanted));
        REQUIRE (rig.host.lastOpenFailure().find ("first frame") != std::string::npos);
        REQUIRE (rig.unit.editorsBuilt == 0);
    }

    std::error_code ec;
    std::filesystem::remove (marker, ec);

    {
        Rig rig (marker);
        REQUIRE (rig.host.open (kParent, rig.wanted));
        // Armed while the first frame is in flight, and gone once one completes.
        REQUIRE (std::filesystem::exists (marker));
        rig.host.tick();
        REQUIRE_FALSE (std::filesystem::exists (marker));
    }

    // A unit taken away before its editor ever drew is not a run that never came
    // back, so it leaves nothing for the next launch to refuse an editor over.
    {
        Rig rig (marker);
        REQUIRE (rig.host.open (kParent, rig.wanted));
        REQUIRE (std::filesystem::exists (marker));
        rig.host.shutdown();
        REQUIRE_FALSE (std::filesystem::exists (marker));
    }

    {
        Rig rig (marker);
        REQUIRE (rig.host.open (kParent, rig.wanted));
        rig.unit.live->alive = false;
        rig.host.tick();
        REQUIRE_FALSE (rig.host.isOpen());
        REQUIRE (rig.closes == 1);
        REQUIRE (std::filesystem::exists (marker));
        rig.host.shutdown();
        REQUIRE (std::filesystem::exists (marker));
        REQUIRE_FALSE (rig.host.open (kParent, rig.wanted));
    }

    std::filesystem::remove_all (dir, ec);
}
