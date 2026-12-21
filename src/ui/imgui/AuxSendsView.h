#pragma once

#include "DuskPanelWindow.h"
#include "../console/ConsoleController.h"

#include <array>
#include <functional>
#include <string>

namespace duskstudio::imgui
{
struct AuxSendsActions
{
    // A send's level in what the strip stores, the OFF sentinel included, inside
    // a gesture as the console controller takes it.
    std::function<void (int send, console::Gesture gesture, float db)> send;
    std::function<void (int lane, const std::string& name)> rename;
};

// The AUX sends panel compact mode opens from a strip's AUX pill: the track's name
// over its four sends at an editing size, each under its aux name, which a
// double-click renames for every strip, with its level caption below. The knobs
// follow automation and MIDI as the strip's do, and READ locks them.
class AuxSendsView final : public DuskPanelView
{
public:
    AuxSendsView (const Session& session, int track, AuxSendsActions actions);

    ImVec2 preferredSize() const override { return { 260.0f, 150.0f }; }
    void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2 size) override;
    float dimAlpha() const override { return 0.82f; }
    bool followsAppearance() const override { return true; }
    bool drawsBoldCaptions() const override { return true; }
    bool escapeDismisses() const override { return ! capturesKeyboard(); }
    bool capturesKeyboard() const override { return renaming >= 0 || entry.editing != 0; }
    void sessionReplaced() override;
    std::optional<std::uint64_t> liveStamp() override;

    // "send1" to "send4", "send1.name" and "send1.value".
    bool controlPointForScenario (const std::string& control, ImVec2& point, float position) const override;
    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override;

    int track() const noexcept { return trackIndex; }

private:
    struct Column
    {
        ImVec2 nameTl, nameBr, knobTl, knobBr, valueTl, valueBr;
    };

    void drawColumn (DuskWidgets::Context& ctx, int send, const Column& column);
    float shownDb (int send) const noexcept;
    bool locked() const noexcept;
    void startRename (int lane);
    bool rectFor (const std::string& control, ImVec2& min, ImVec2& max) const;

    const Session& session;
    int trackIndex;
    AuxSendsActions actions;
    std::array<Column, ChannelStripParams::kNumAuxSends> columns {};
    std::array<bool, ChannelStripParams::kNumAuxSends> held {};
    DuskWidgets::EntryState entry;
    int renaming = -1;
    bool renameFocus = false;
    std::array<char, 64> nameBuffer {};
};
} // namespace duskstudio::imgui
