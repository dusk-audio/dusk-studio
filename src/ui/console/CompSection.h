#pragma once

#include "BusStripView.h"
#include "ChannelStripView.h"
#include "MasterStripView.h"

// The compressor faces of the native console: Opto, FET, VCA and Digital on a channel
// strip, the Bus face on a bus and on the master. Each fills the strip's COMP slot
// with the face's header, controls and gain reduction ladder, or in compact mode
// one pill with a gain reduction readout.
namespace duskstudio::console
{
class CompSection final : public StripSection
{
public:
    void draw (StripContext& strip) override;
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model, int track) const override;

private:
    DuskWidgets::GeometryStamp unlitLadder;
};

class BusCompSection final : public BusSection
{
public:
    void draw (BusContext& bus) override;
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model, int bus) const override;

private:
    DuskWidgets::GeometryStamp unlitLadder;
};

class MasterCompSection final : public MasterSection
{
public:
    void draw (MasterContext& master) override;
    void stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model,
                const ConsoleController& controller) const override;

private:
    DuskWidgets::GeometryStamp unlitLadder;
};
} // namespace duskstudio::console
