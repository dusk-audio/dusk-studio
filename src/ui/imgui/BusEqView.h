#pragma once

#include "DuskPanelWindow.h"
#include "../console/ConsoleParameters.h"

#include <array>
#include <functional>

namespace duskstudio::imgui
{
struct BusEqActions
{
    // A write to the bus's tone EQ, which the console controller applies.
    std::function<void (const console::Parameter& parameter, float amount)> set;
};

// The bus tone EQ at an editing size, which the native console opens from the
// EQ header of a bus strip: the bus's name with the EQ switch beside it, over the
// highpass and the three band gains, each with its reading below.
class BusEqView final : public DuskPanelView
{
public:
    BusEqView (const Session& session, int bus, BusEqActions actions);

    ImVec2 preferredSize() const override { return { 380.0f, 154.0f }; }
    bool followsAppearance() const override { return true; }
    bool drawsBoldCaptions() const override { return true; }
    void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2 size) override;
    float dimAlpha() const override { return 0.82f; }
    std::optional<std::uint64_t> liveStamp() override;

    // "enable", then "hpf", "lf", "mid" and "hf" with ".value" for the reading.
    bool controlPointForScenario (const std::string& control, ImVec2& point, float position) const override;
    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override;

    int bus() const noexcept { return busIndex; }

private:
    struct Column
    {
        ImVec2 knobTl, knobBr, valueTl, valueBr;
    };

    bool rectFor (const std::string& control, ImVec2& min, ImVec2& max) const;

    const Session& session;
    int busIndex;
    BusEqActions actions;
    ImVec2 enableTl {}, enableBr {};
    std::array<Column, 4> columns {};
};
} // namespace duskstudio::imgui
