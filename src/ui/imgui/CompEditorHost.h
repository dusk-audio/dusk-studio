#pragma once

#include "DafEditorHost.h"
#include "../../session/CompParams.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace duskstudio
{
class MultiCompStage;
}

namespace duskstudio::imgui
{
// The session values behind one compressor, which its editor reads and writes.
struct CompEditorTarget
{
    CompParams* comp = nullptr;
    std::atomic<bool>* engaged = nullptr;
    // A channel strip's mode and its picked flag; null on a bus and the master.
    std::atomic<int>* stripMode = nullptr;
    std::atomic<bool>* modePicked = nullptr;
    // Set where the face engages the compressor from one control only (the bus
    // and master threshold knob). Unset, every control but the mode and the
    // bypass engages it, except a switch turned off, as on the channel strip.
    std::optional<CompParamId> engagedOnlyBy;
};

// A button in the editor's mode row, left of AUTO MAKEUP, which Multi-Comp 2
// draws only for a host that gives it one.
struct CompEditorButton
{
    // The caption, and true while the button is lit; read as the editor draws.
    // An empty caption hides the button.
    std::function<bool (std::string& caption)> state;
    // The button bounds in the native parent's units and the time the press began.
    // Posted, so it runs after the editor's frame.
    std::function<void (int left, int top, int bottom, std::optional<std::chrono::steady_clock::time_point> downAt)> pressed;
};

// What the editor shows for one of the plug-in's parameter indices.
float compEditorValue (const MultiCompStage& stage, const CompEditorTarget& target, int index) noexcept;

// An edit the editor made, stored where the strip face, MIDI and a control
// surface read it, with the engage and mode-picked side effects the faces have.
void compEditorEdit (const MultiCompStage& stage, const CompEditorTarget& target,
                     int index, float value) noexcept;

// One compressor's Multi-Comp 2 editor: the plug-in's own face, hosted by a
// DafEditorHost over a native parent and driving the session through the
// stage's mapping. The editor's meters read the instance it was built from, so
// it is built from the stage processing the compressor's audio, and rebuilt in
// place, the popup kept up, when another stage takes over (a channel strip
// changing width). The engine owns every stage for the life of the app.
class CompEditorHost final
{
public:
    CompEditorHost (std::function<MultiCompStage&()> runningStage, CompEditorTarget target,
                    std::function<std::string()> trackName = {});
    ~CompEditorHost();

    // closed runs once the editor has gone, whether asked to or forced by a
    // graphics failure or a rebuild that could not open. titlePressed runs on a
    // press on the track's name above the editor, which takes the keyboard.
    void setCallbacks (DafEditorHost::Callbacks callbacks, std::function<void()> titlePressed = {});

    // The editor's own button; set it before the editor first opens.
    void setButton (CompEditorButton button);

    // The design size of the editor the running stage builds.
    std::uint32_t designWidth() const;
    std::uint32_t designHeight() const;

    bool open (std::uintptr_t nativeParent, DafEditorHost::Geometry geometry);
    const std::string& lastOpenFailure() const noexcept;
    void close();
    void shutdown();
    bool isOpen() const noexcept;
    bool hasRenderedFrame() const noexcept;
    std::uintptr_t nativeWindow() const noexcept;

    // The stage the open editor draws; null while none is open.
    const MultiCompStage* shownStage() const noexcept;

    // True while a value is being typed in the open editor.
    bool typingForScenario() const;
    // By the plug-in's parameter symbol: work one control through the
    // callbacks the editor was handed, and read what the editor shows.
    bool editForScenario (const std::string& symbol, float value);
    std::optional<float> shownValueForScenario (const std::string& symbol) const;
    // The caption the open editor's button was last given, and whether it was
    // lit; empty while no editor is open or none has asked.
    std::optional<std::pair<std::string, bool>> buttonForScenario() const;
    // Where the open editor sits, as its geometry callback last said; empty
    // while none is open.
    std::optional<DafEditorHost::Geometry> geometryForScenario() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace duskstudio::imgui
