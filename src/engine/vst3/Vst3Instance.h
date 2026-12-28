#pragma once

#include "../hosting/INativeInstance.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::vst3
{
class Vst3Bundle;
class Vst3HostContext;

// One VST3 plugin instance driven through the host-agnostic INativeInstance -
// the third implementer after CLAP and LV2, so a plugin slot hosts all formats
// through one pointer. Mirrors ClapInstance/Lv2Instance: create from a bundle +
// class UID, activate at a fixed sample rate / max block, process audio.
// Component + edit controller are both instantiated and connected at create()
// (the controller side feeds state, the editor, and later parameter automation).
//
// Setup/teardown are message-thread and fenced by the caller when live;
// processBlock is the sole audio-thread entry. SDK types stay behind the pImpl.
class Vst3Instance : public hosting::INativeInstance
{
public:
    // One plugin parameter (snapshot of Vst::ParameterInfo at create()).
    // Values are VST3-normalized (0..1).
    struct ParamInfo
    {
        uint32_t    id = 0;   // Vst::ParamID
        std::string name;
        double      defaultValue = 0.0;
        int         stepCount    = 0;      // 0 = continuous
        bool        canAutomate  = true;
        bool        isReadOnly   = false;
        bool        isProgram    = false;
    };

    Vst3Instance();
    ~Vst3Instance() override;
    Vst3Instance (const Vst3Instance&)            = delete;
    Vst3Instance& operator= (const Vst3Instance&) = delete;

    // Resolve `classId` (the factory class UID string) in `bundle`, instantiate
    // component + controller, negotiate buses, and build the PortLayout. The
    // bundle owns the module backing the vtables - it MUST outlive this instance.
    bool create (const Vst3Bundle& bundle, const std::string& classId, std::string& errorOut);

    const hosting::PortLayout& portLayout() const noexcept override;

    bool activate (double sampleRate, int maxBlockFrames, std::string& errorOut) override;
    void deactivate() override;
    bool reactivate (double sampleRate, int maxBlockFrames, std::string& errorOut) override;
    bool isActive() const noexcept override;

    void processBlock (const hosting::PortBuffers& io) noexcept override;
    bool lastBlockFailed() const noexcept override;

    bool saveState (std::vector<uint8_t>& out) const override;
    bool loadState (const std::vector<uint8_t>& in) override;

    // Steps for editor edits, setDirty, a restart announcing new parameter values
    // or MIDI assignments, accepted host writes and their application, a
    // processor-reported change to a writable parameter, and a restore.
    std::uint64_t stateRevision() const noexcept override;

    // Hands the queued parameter changes to the processor in zero-sample process
    // calls. An inactive instance is activated for them alone; one never set up
    // keeps them queued and returns false.
    bool flushPendingWrites() override;

    // Parameters (message thread). Enumerated once at create().
    int              paramCount() const noexcept;
    const ParamInfo* paramInfo (int index) const noexcept;
    // Message thread. Old sessions stored the ordinal in the grouped
    // parameter tree. Missing entries cannot be bound to writable controls.
    std::vector<std::optional<std::uint32_t>> legacyParameterOrder() const;
    bool getParamValue (uint32_t id, double& out) const;
    bool paramValueToText (uint32_t id, double value, std::string& out) const;

    // Queue a normalized parameter change. Message thread.
    // Reaches the processor via IParameterChanges on the next audio block, and the
    // controller immediately so an open editor tracks the move. Editor-originated
    // edits (IComponentHandler::performEdit) join the same queue - without that a
    // spec-compliant plugin's knob moves never reach its processor. A read-only
    // parameter is left alone.
    void setParamValue (uint32_t id, double value) noexcept;

    // Message thread, from the engine's drain timer. An insert that runs no blocks
    // takes no changes in, so more can be queued than its next block takes: the rest
    // follows from here. So do the values of a preset the plug-in announced from a
    // thread of its own, behind those queued before it. The other way, the edit
    // controller hears here what the processor reported, meters included, and what a
    // mapped MIDI controller gave it.
    void moveWaitingChanges();

    // The editor asked to resize through IPlugFrame (message thread). The active
    // Vst3Editor installs a handler returning whether the host honoured it.
    void setResizeViewHandler (std::function<bool (int, int)> fn);

    // Borrow the editor's IPlugView while it is open so teardown can clear its
    // host frame before the controller and host context are destroyed.
    void setActiveEditorView (void* view) noexcept;

    // MIDI Learn: index (into paramInfo order) of the parameter the user last
    // moved in the plugin's editor (performEdit). -1 when nothing has been
    // touched. Message thread.
    int lastTouchedParamIndex() const noexcept;

    // True once after the plugin signalled kLatencyChanged or kReloadComponent
    // (restartComponent). The caller reactivates the instance under the engine gate
    // and recomputes PDC - VST3 only re-reads latency across a setActive cycle.
    bool consumeLatencyChanged() noexcept;

    // kIoChanged blocks processBlock until the engine has fenced the audio
    // thread and rebuilt the bus arrays. activate() drops one that leaves the
    // buses it read as they were.
    bool ioChangePending() const noexcept;
    bool consumeIoChanged() noexcept;

    // Message thread: re-snapshot the parameter surface / MIDI-CC map if the
    // plugin signalled kParamTitlesChanged / kMidiCCAssignmentChanged. Called
    // from the engine's drain timer.
    void refreshParamInfoIfChanged();

    // How many (channel, controller) pairs the plugin maps to parameters via
    // IMidiMapping. 0 = no CC bridge (the plugin takes no MIDI controllers).
    int midiCcMappingCount() const noexcept;

    int getLatencySamples() const noexcept override;

    // The host context this instance hands to the plugin (component handler,
    // run loop, plug frame) - the editor layer pumps and extends it.
    Vst3HostContext&       getHost()       noexcept;
    const Vst3HostContext& getHost() const noexcept;

    // Steinberg::Vst::IEditController* (opaque - the editor layer casts back).
    // Null until create() succeeds; rare plugins expose no controller at all.
    void* editController() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace duskstudio::vst3
