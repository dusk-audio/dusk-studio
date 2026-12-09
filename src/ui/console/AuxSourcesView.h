#pragma once

#include "AuxLaneModel.h"
#include "../a11y/AccessibleTree.h"
#include "../imgui/DuskPanelWindow.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::a11y { class AccessibilityBridge; }

namespace duskstudio::console
{
// The AUX stage's Sources panel, drawn natively in the lane's right column: every
// channel's row, with its colour and number, its name, its input meter while it
// sends to the lane and its send level. It reads and changes nothing else.
class AuxSourcesView final : public imgui::DuskPanelView
{
public:
    explicit AuxSourcesView (std::shared_ptr<auxlane::SourcesModel> model);

    ImVec2 preferredSize() const override;
    void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2 size) override;
    bool wantsPlate() const override { return false; }
    bool marksMissingGlyphs() const override { return true; }
    bool drawsBoldCaptions() const override { return true; }
    bool escapeDismisses() const override { return false; }
    std::optional<std::uint64_t> liveStamp() override;

    // "header", or "row.N", "row.N.meter" and "row.N.value" for track N from 1.
    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override;
    bool controlPointForScenario (const std::string& control, ImVec2& point, float position) const override;

    // While on, each frame keeps its rows as it drew them, as auxSourceRowText reads.
    void captureRowsForScenario (bool enabled);
    const std::vector<std::string>& drawnRowsForScenario() const noexcept { return drawnRows; }
    // The meter fill the last frame drew on a track's row, 0 to 1; -1 where it drew
    // no fill or no row.
    float drawnLevelForScenario (int track) const;

private:
    ImVec2 at (int x, int y) const noexcept;

    std::shared_ptr<auxlane::SourcesModel> model;
    auxlane::SourcesLayout laid;
    ImVec2 drawnOrigin { 0.0f, 0.0f };
    float drawnScale = 0.0f;
    bool capturing = false;
    std::vector<std::string> drawnRows;
    std::vector<float> drawnLevels;
};

// A row as the panel draws it, "N", the name, the send level and "meter" or "no
// meter", tab separated.
std::string auxSourceRowText (const auxlane::SourcesModel& model, int track);
// The panel for assistive technology: a group over one text node per row, which
// reads the row's name and its send level.
std::vector<a11y::Node> auxSourcesNodes (const auxlane::SourcesModel& model);
void attachAuxSourcesAccessibility (a11y::AccessibilityBridge& bridge, std::shared_ptr<auxlane::SourcesModel> model);
} // namespace duskstudio::console
