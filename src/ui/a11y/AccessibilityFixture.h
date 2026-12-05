#pragma once

#include "../imgui/DuskPanelWindow.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// A native panel with a toggle, a button, a slider, a status line and a list
// scrolled part way, whose tree the platform's assistive technology reads: what
// a probe drives from outside the process (scripts/regress/a11y-probe.sh on
// Linux). It writes "ready" into its directory once the tree is up, appends
// each request it acts on to actions.tsv, and is finished when the probe
// writes "done" there.
namespace duskstudio::a11y
{
class AccessibilityFixture final
{
public:
    static constexpr const char* kLogTag = "a11y-fixture";
    static constexpr const char* kTitle = "Dusk Studio accessibility fixture";

    explicit AccessibilityFixture (std::filesystem::path directory);
    ~AccessibilityFixture();

    imgui::DuskPanelWindow::PlateSize plateSize() const;
    bool open (std::uintptr_t nativeParent, imgui::DuskPanelWindow::Geometry geometry,
               std::function<imgui::DuskPanelWindow::Geometry()> follow);
    void close();
    bool isOpen() const noexcept;

    // Whether the native child exists and the bridge holds it.
    bool attached() const noexcept;
    bool probeFinished() const;
    // "id<TAB>action<TAB>value", one per request acted on.
    std::vector<std::string> actions() const;

    struct State;

private:
    std::filesystem::path directory;
    std::shared_ptr<State> state;
    imgui::DuskPanelWindow window;
};
} // namespace duskstudio::a11y
