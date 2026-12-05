#pragma once

#include "ChannelStripView.h"
#include "../ChannelEqResponse.h"

#include <memory>

namespace duskstudio::console
{
// The channel strip's EQ, in the strip's eq slot: the header with its engage
// light and editor, the Digital, E-Type and G-Type row, the response graph, the
// four bands with their legends, the LF and HF shelf/bell switches, and the two
// filters. In compact mode it shows one band, or only the pill and the type row.
class EqSection final : public StripSection
{
public:
    void layoutInput (ChannelLayoutInput& input) const override;
    void draw (StripContext& strip) override;
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model, int track) const override;

    // What the header's graph button does: shows or hides the response graph, or,
    // with the timeline shown, expands or collapses the EQ controls.
    void toggleGraph (bool timelineShown) noexcept;
    bool graphShown() const noexcept { return showGraph; }
    bool controlsExpanded() const noexcept { return expanded; }

    // The band compact mode shows, 0 HF to 3 LF.
    void selectBand (int band) noexcept;
    int compactBand() const noexcept { return band; }

private:
    void drawPanel (StripContext& strip);
    void drawHeader (StripContext& strip);
    void drawTypeRow (StripContext& strip);
    void drawGraph (StripContext& strip);
    void drawBands (StripContext& strip);
    void drawFilters (StripContext& strip);
    void openMenu (StripContext& strip);
    void send (StripContext& strip, Parameter::Kind kind, int sub, float amount) const;

    ChannelEqResponse response;
    bool showGraph = false;
    bool expanded = false;
    int band = 3; // LF, the leftmost
    float drawnRate = 0.0f;
    std::shared_ptr<char> alive = std::make_shared<char>();
};
} // namespace duskstudio::console
