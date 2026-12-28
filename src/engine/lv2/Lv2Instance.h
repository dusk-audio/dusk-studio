#pragma once

#include "../hosting/INativeInstance.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace duskstudio::lv2
{
class Lv2Bundle;

// One LV2 plugin instance driven through the host-agnostic INativeInstance, so a
// plugin slot hosts CLAP, VST3 and LV2 alike. Mirrors ClapInstance: create + init
// from a bundle + URI, activate at a fixed sample rate / block, process audio.
// lilv/lv2 stay behind a pImpl so this header pulls in no LV2 headers.
//
// LV2 fixes the sample rate at instantiate (unlike CLAP's activate), so reactivate
// re-instantiates the plugin, carrying the full state across (control ports + the
// plugin's state:interface blob via saveState/loadState - lilv state serialized
// as Turtle). The suil editor attaches through the opaque accessors below.
class Lv2Instance : public hosting::INativeInstance
{
public:
    // One plugin parameter: an input control port, or a patch:writable float
    // property (JUCE-built LV2s expose ONLY the latter). Values are in the
    // parameter's own units (min..max), like CLAP. `id` is opaque - port index
    // for control ports, a marked property token for patch properties; round-trip
    // it through get/setParamValue, don't interpret it.
    struct ParamInfo
    {
        uint32_t    id = 0;
        std::string name;
        float       minValue = 0.0f, maxValue = 1.0f, defaultValue = 0.0f;
        bool        stepped = false;           // toggled / integer / enumeration
        bool        isPatchProperty = false;   // written as a patch:Set atom, not a port
    };

    struct UiParameterEvent
    {
        uint32_t portIndex = 0;
        uint32_t protocol = 0;
        uint32_t sizeBytes = 0;
        float value = 0.0f;
        alignas (uint64_t) std::array<uint8_t, 128> data {};
    };

    Lv2Instance();
    ~Lv2Instance() override;
    Lv2Instance (const Lv2Instance&)            = delete;
    Lv2Instance& operator= (const Lv2Instance&) = delete;

    // Resolve `uri` in `bundle`, classify its ports, and build the PortLayout. The
    // bundle owns the LilvWorld backing the plugin, so it MUST outlive this instance.
    // False (+ errorOut) on failure.
    bool create (const Lv2Bundle& bundle, const std::string& uri, std::string& errorOut);

    const hosting::PortLayout& portLayout() const noexcept override;

    bool activate (double sampleRate, int maxBlockFrames, std::string& errorOut) override;
    void deactivate() override;
    bool reactivate (double sampleRate, int maxBlockFrames, std::string& errorOut) override;
    bool isActive() const noexcept override;

    void processBlock (const hosting::PortBuffers& io) noexcept override;

    bool saveState (std::vector<uint8_t>& out) const override;
    bool loadState (const std::vector<uint8_t>& in) override;

    // Steps for a host or UI write that changes an input control port or a
    // patch property, any other patch edit from the UI, a queued edit reaching
    // run(), the plug-in's state:StateChanged or a patch value it reports
    // changed (outside a patch:Get answer), and a restore.
    std::uint64_t stateRevision() const noexcept override;

    // Delivers queued patch and UI atoms in zero-frame runs, and with them the
    // control ports to a plug-in that saves a state of its own, and folds what
    // the plug-in reported back into the read-back before returning. Without a
    // live plug-in instance the atoms wait for the next one and this is false.
    bool flushPendingWrites() override;

    // Session-scoped directory for FILE-BACKED plugin state (a sampler's
    // loaded bank, a convolution IR). Empty = blob-only save (control ports
    // + in-memory state:interface - the pre-file-state behaviour). Set by
    // the engine before saveState/loadState. saveState stages a new generation,
    // then rotates <dir>/prev <- <dir>/cur only after serialization succeeds;
    // loadState resolves the blob's abstract paths against cur/. When a link makes
    // the directory another session's (statepaths::otherSessionHolding), nothing in
    // it changes: loadState works on a copy and saveState fails.
    void setStateDirectory (const std::filesystem::path& dir);

    // A folder for a state that belongs to no slot, for Undo and a duplicated track.
    // A slot's next save moves on the files a state names in the slot's own folder.
    // As the state directory of a saveState() it gets copies of them, and it stays
    // until the program ends. Empty when it cannot be made. Message thread.
    static std::filesystem::path makeStateCopyFolder();
    // Copies there what `state` was saved with in a slot's folder, which does not
    // change. False when it has files for it that cannot be copied.
    static bool copyStateFiles (const std::filesystem::path& slotDir, const std::vector<uint8_t>& state,
                                const std::filesystem::path& copyDir);
    // Puts what such a folder has in a slot's folder, for a slot whose plug-in is offline
    // and saves nothing there itself. False when it cannot be written, or is another
    // session's.
    static bool keepStateFiles (const std::filesystem::path& copyDir, const std::filesystem::path& slotDir);

    // After an accepted loadState: the files its state uses that are not there,
    // by the name or path the user knows them under. The plug-in has its
    // settings and runs without them. One of the user's that is there again when
    // the state is saved, or when the editor is given a file, is left out from then.
    const std::vector<std::string>& missingStateFiles() const noexcept;

    int getLatencySamples() const noexcept override;

    // Editor support (message thread; opaque so this header stays lilv-free)
    // The LilvPlugin*, the live LilvInstance* (null when inactive), and this
    // instance's URID map/unmap LV2_Features - the UI must share the plugin's
    // URID space, so the editor forwards these instead of building its own.
    void*       lilvWorld()        const noexcept;
    const void* lilvPlugin()       const noexcept;
    void*       lilvInstance()     const noexcept;
    // Bumped every time the LilvInstance is destroyed (deactivate, reactivate,
    // teardown). An embedded UI compares this against the epoch it captured at
    // embed time to detect that its instance-access handles went stale.
    std::uint64_t instanceEpoch() const noexcept;
    // Message thread: close every UI before its instance-access handle is freed.
    void addEditorReleaseHook (std::weak_ptr<std::function<void()>> hook);
    void*       uridMapFeature()   const noexcept;
    void*       uridUnmapFeature() const noexcept;
    // The options feature (sample rate, block lengths) the plugin was given.
    // Stable for this instance's lifetime; the values follow each activate.
    void*       optionsFeature()   const noexcept;

    // Joins the LV2 Worker thread without deactivating the plugin.
    void stopHelperThreads() noexcept override;

    // UI -> plugin control-port write (ui:floatProtocol). Only input control
    // ports accept writes. The audio thread applies them before the next run().
    void setControlPortValue (uint32_t portIndex, float value) noexcept;
    // Same, from the plugin's OWN editor - also stamps the MIDI Learn
    // last-touched tracker (host-initiated writes must not self-stamp).
    void setControlPortValueFromUi (uint32_t portIndex, float value) noexcept;
    // Port index for the suil port-index-by-symbol callback; -1 when unknown.
    int portIndexForSymbol (const char* symbol) const noexcept;

    // Message thread (engine drain timer): hand on the messages that waited for
    // room in the queue, and fold the plugin's outgoing patch:Set / patch:Put
    // responses into the read-back shadow, so plugin-side property changes (a
    // preset loaded in its own UI) don't leave getParamValue stale.
    void drainPatchFeedback();

    // ui:eventTransfer writes from the plugin's own editor (message thread):
    // forwarded onto the control atom input port so the DSP hears them without
    // relying on the instance-access shortcut, and patch:Set events stamp the
    // MIDI Learn last-touched tracker + the patch read-back shadow.
    uint32_t uiEventTransferUrid() const noexcept;
    void forwardUiAtomEvent (const void* atomData, uint32_t sizeBytes) noexcept;

    // Host -> UI parameter events. Control ports use protocol 0 with a float;
    // patch properties use eventTransfer with a patch:Set on the designated
    // control atom output. Payloads remain opaque here so editors need no LV2
    // atom headers and suil is called only from their message-thread pump.
    int  uiParameterEventCount() const noexcept;
    bool currentUiParameterEvent (int index, UiParameterEvent& out) const;
    void requestPatchParameterValuesForUi() noexcept;

    // Parameters (message thread). Enumerated once at create().
    int              paramCount() const noexcept;
    const ParamInfo* paramInfo (int index) const noexcept;
    // Patch properties read back the last host/UI-written value or the latest
    // patch:Set / patch:Put response drained from the plugin.
    bool getParamValue (uint32_t paramId, double& out) const;
    // Clamps to the parameter's range; control ports stage through
    // setControlPortValue, patch properties as a patch:Set atom on the control
    // atom port (applied at the top of the next process block).
    void setParamValue (uint32_t paramId, double value) noexcept;
    // Index (into paramInfo order) of the port the user last moved in the
    // plugin's own UI; -1 when nothing has been touched.
    int lastTouchedParamIndex() const noexcept;

private:
    bool saveStateBlobOnly (std::vector<uint8_t>& out) const;
    // restoreRan: the plug-in was handed the state, whatever it made of it.
    bool loadStateInternal (const std::vector<uint8_t>& in,
                            bool recoverFileGeneration, bool& restoreRan);
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace duskstudio::lv2
