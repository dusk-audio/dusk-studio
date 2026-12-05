#pragma once

#include "BusStripView.h"
#include "ChannelStripView.h"
#include "MasterStripView.h"

// The compressor faces of the native console: Opto, FET and VCA on a channel
// strip, the Bus face on a bus and on the master. Each fills the strip's COMP slot
// with the face's header, needle meter and controls, or in compact mode one pill
// with a gain reduction readout, and draws the gain reduction column beside the
// fader, whose handle sets the threshold.
namespace duskstudio::console
{
// A press on a gain reduction column and the double-click that may follow it.
struct ColumnGesture
{
    bool bypassedBeforePress = false;
    bool resetHeld = false;
};

class CompSection final : public StripSection
{
public:
    void layoutInput (ChannelLayoutInput& input) const override;
    void draw (StripContext& strip) override;
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model, int track) const override;

private:
    // The Opto face's PEAK REDUCTION caption, on one line and its second word
    // alone, in design pixels; measured by the first frame that draws it.
    float peakReductionWidth = 0.0f, reductionWidth = 0.0f;
    ColumnGesture columnGesture;
};

class BusCompSection final : public BusSection
{
public:
    void draw (BusContext& bus) override;
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model, int bus) const override;

private:
    ColumnGesture columnGesture;
};

class MasterCompSection final : public MasterSection
{
public:
    void draw (MasterContext& master) override;
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model,
                const ConsoleController& controller) const override;

private:
    ColumnGesture columnGesture;
};
} // namespace duskstudio::console
