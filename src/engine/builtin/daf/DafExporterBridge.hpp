#pragma once

// Compiled only into a DAF unit's own static library, against that plug-in's
// DafPluginInfo.h and inside the DAF namespace the library defines.
#if ! defined (DAF_PLUGIN_TARGET_STATIC) || ! defined (DAF_NAMESPACE)
 #error "a DAF unit bridge needs its library's static target and DAF namespace"
#endif

#include "../DafPlugin.h"

#include "src/DafPluginInternal.hpp"

#if DUSKSTUDIO_DAF_UNIT_EDITOR
 #include "src/DafUIInternal.hpp"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

START_NAMESPACE_DAF

#if DUSKSTUDIO_DAF_UNIT_EDITOR
// The plug-in's own editor over DAF's UIExporter, which owns its window and its
// event loop. The host places it, drives that loop and feeds it parameter values.
class ExporterEditor final : public duskstudio::builtin::DafEditor
{
public:
    ExporterEditor (duskstudio::builtin::DafEditorCallbacks hostCallbacks,
                    const uintptr_t nativeParent, const double sampleRate, void* const dsp,
                    const uint32_t width, const uint32_t height, const double scaleFactor)
        : callbacks (std::move (hostCallbacks)),
          ui (this, nativeParent, sampleRate, editParamCallback, setParamCallback,
              setStateCallback, sendNoteCallback, setSizeCallback, nullptr, nullptr, dsp,
              scaleFactor,
              DGL_NAMESPACE::Application::kTypeAuto, 0, 0xffffffff, "dusk-studio-daf-unit"
             #if DUSKSTUDIO_HAS_SHARED_WAYLAND
              , DAF_UI_WINDOW_SYSTEM, static_cast<DGL_NAMESPACE::Application*> (callbacks.hostApplication.get())
             #endif
              )
    {
        ui.setWindowSizeFromHost (width, height);
    }

    ~ExporterEditor() override { ui.quit(); }

    bool setOffset (const int x, const int y) noexcept override
    {
        return ui.setWindowEmbeddedOffset (x, y);
    }

    void setSize (const uint32_t width, const uint32_t height) override
    {
        ui.setWindowSizeFromHost (width, height);
    }

   #if DUSKSTUDIO_HAS_SHARED_WAYLAND
    bool setEmbeddedGeometry (int x, int y, uint32_t width, uint32_t height,
                              double userScale) noexcept override
    {
        try { return ui.setWindowEmbeddedSurfaceGeometry (x, y, width, height, userScale); }
        catch (...) { return false; }
    }

    bool setEmbeddedVisible (bool visible) noexcept override
    {
        try { return ui.setWindowEmbeddedVisible (visible); }
        catch (...) { return false; }
    }
   #else
    bool setEmbeddedGeometry (int, int, uint32_t, uint32_t, double) noexcept override { return false; }
    bool setEmbeddedVisible (bool) noexcept override { return false; }
   #endif

    uint64_t completedDisplayCount() const noexcept override { return ui.getCompletedDisplayCount(); }

    // A graphics driver that fails inside the editor's own event loop throws out
    // of it. The host closes the editor instead of losing the application.
    bool idle() noexcept override
    {
        try
        {
            return ui.plugin_idle();
        }
        catch (...)
        {
            return false;
        }
    }

    void parameterChanged (const uint32_t index, const float value) override
    {
        ui.parameterChanged (index, value);
    }

    // The UI answers every key it is offered with whether a field in it is open. This
    // offers the release of no key, which leaves nothing for it to act on.
    bool wantsKeyboard() noexcept override
    {
        try { return ui.handlePluginKeyboardVST (false, true, 0, 0, 0); }
        catch (...) { return false; }
    }

    uint32_t width() const noexcept override  { return ui.getWidth(); }
    uint32_t height() const noexcept override { return ui.getHeight(); }
    uintptr_t nativeWindow() const noexcept override { return ui.getNativeWindowHandle(); }

    void setHostCover (const float dim, const bool blocksInput) noexcept override
    {
        ui.setHostCover (dim, blocksInput);
    }

    uint32_t takeHostCoverPresses() noexcept override { return ui.takeHostCoverPresses(); }

   #if DAF_PLUGIN_WANT_STATE
    void stateChanged (const char* const key, const char* const value)
    {
        ui.stateChanged (key, value);
    }
   #endif

private:
    static void editParamCallback (void* const ptr, const uint32_t index, const bool started)
    {
        auto& self = *static_cast<ExporterEditor*> (ptr);
        if (self.callbacks.gesture)
            self.callbacks.gesture (index, started);
    }

    static void setParamCallback (void* const ptr, const uint32_t index, const float value)
    {
        auto& self = *static_cast<ExporterEditor*> (ptr);
        if (self.callbacks.parameterEdited)
            self.callbacks.parameterEdited (index, value);
    }

    static void setStateCallback (void* const ptr, const char* const key,
                                  const char* const value)
    {
        auto& self = *static_cast<ExporterEditor*> (ptr);
        if (key != nullptr && value != nullptr && self.callbacks.stateEdited)
            self.callbacks.stateEdited (key, value);
    }

    static void sendNoteCallback (void* const ptr, const uint8_t channel, const uint8_t note,
                                  const uint8_t velocity)
    {
        auto& self = *static_cast<ExporterEditor*> (ptr);
        if (self.callbacks.noteSent)
            self.callbacks.noteSent (channel, note, velocity);
    }

    static void setSizeCallback (void* const ptr, const uint width, const uint height)
    {
        auto& self = *static_cast<ExporterEditor*> (ptr);
        if (self.callbacks.sizeRequested)
            self.callbacks.sizeRequested (width, height);
    }

    duskstudio::builtin::DafEditorCallbacks callbacks;
    UIExporter ui;
};
#endif

// DafPlugin over DAF's PluginExporter, the object every DAF format wrapper
// drives. The static target builds the plug-in with no format wrapper, so this
// class is its wrapper.
class ExporterBridge final : public duskstudio::builtin::DafPlugin
{
public:
    // hiddenSymbols names parameters the plug-in shows a host but its own editor
    // does not, which Dusk Studio's control lists then leave out as well.
    explicit ExporterBridge (std::initializer_list<const char*> hiddenSymbols = {})
        : exporter (stageConstruction(), nullptr, nullptr, nullptr)
    {
        const uint32_t count = exporter.getParameterCount();
        descs.resize (count);
        for (uint32_t i = 0; i < count; ++i)
        {
            auto& d = descs[i];
            const ParameterRanges& ranges = exporter.getParameterRanges (i);
            const uint32_t hints = exporter.getParameterHints (i);
            d.symbol       = exporter.getParameterSymbol (i).buffer();
            d.name         = exporter.getParameterName (i).buffer();
            d.unit         = exporter.getParameterUnit (i).buffer();
            d.minValue     = ranges.min;
            d.maxValue     = ranges.max;
            d.defaultValue = ranges.def;
            d.isOutput     = (hints & kParameterIsOutput) != 0;
            d.isHidden     = (hints & kParameterIsHidden) != 0
                          || std::any_of (hiddenSymbols.begin(), hiddenSymbols.end(),
                                          [&d] (const char* symbol) { return d.symbol == symbol; });
            d.isBoolean    = (hints & kParameterIsBoolean) != 0;
            d.isInteger    = (hints & kParameterIsInteger) != 0;

            const ParameterEnumerationValues& e = exporter.getParameterEnumValues (i);
            if (e.restrictedMode && e.values != nullptr)
            {
                for (uint8_t v = 0; v < e.count; ++v)
                {
                    d.enumValues.push_back (e.values[v].value);
                    d.enumLabels.push_back (e.values[v].label.buffer());
                }
            }
        }

       #if DAF_PLUGIN_WANT_STATE && DAF_PLUGIN_WANT_FULL_STATE
        const uint32_t stateCount = exporter.getStateCount();
        stateKeys.reserve (stateCount);
        stateDefaults.reserve (stateCount);
        for (uint32_t i = 0; i < stateCount; ++i)
        {
            stateKeys.emplace_back (exporter.getStateKey (i).buffer());
            stateDefaults.emplace_back (exporter.getStateDefaultValue (i).buffer());
        }
       #endif
    }

    ~ExporterBridge() override { exporter.deactivateIfNeeded(); }

    const std::vector<duskstudio::builtin::DafParamDesc>& params() const noexcept override
    {
        return descs;
    }

    int numInputs() const noexcept override  { return DAF_PLUGIN_NUM_INPUTS; }
    int numOutputs() const noexcept override { return DAF_PLUGIN_NUM_OUTPUTS; }

    void activate (double sampleRate, int maxBlockFrames) override
    {
        exporter.deactivateIfNeeded();
        exporter.setSampleRate (sampleRate, true);
        exporter.setBufferSize ((uint32_t) maxBlockFrames, true);
        exporter.activate();
    }

    void deactivate() override { exporter.deactivateIfNeeded(); }

    float getParameterValue (uint32_t index) const noexcept override
    {
        return exporter.getParameterValue (index);
    }

    void setParameterValue (uint32_t index, float value) noexcept override
    {
        exporter.setParameterValue (index, value);
    }

    bool getParameterValueText (uint32_t index, float value, char* text,
                                uint32_t capacity) const noexcept override
    {
        if (index >= descs.size() || text == nullptr || capacity == 0)
            return false;
        try
        {
            return exporter.getParameterValueText (index, value, text, capacity);
        }
        catch (...)
        {
            return false;
        }
    }

    bool getParameterValueFromText (uint32_t index, const char* text,
                                    float& value) const noexcept override
    {
        if (index >= descs.size() || text == nullptr)
            return false;
        try
        {
            return exporter.getParameterValueFromText (index, text, value);
        }
        catch (...)
        {
            return false;
        }
    }

    uint32_t getStateCount() const noexcept override
    {
        return (uint32_t) stateKeys.size();
    }

    const std::string& getStateKey (uint32_t index) const noexcept override
    {
        return stateKeys[index];
    }

    const std::string& getStateDefaultValue (uint32_t index) const noexcept override
    {
        return stateDefaults[index];
    }

    bool isParameterSnapshotState (const std::string& key) const noexcept override
    {
       #if DAF_PLUGIN_WANT_STATE && DAF_PLUGIN_WANT_FULL_STATE
        return exporter.isParameterSnapshotState (key.c_str());
       #else
        (void) key;
        return false;
       #endif
    }

    std::string getStateValue (const std::string& key) const override
    {
       #if DAF_PLUGIN_WANT_STATE && DAF_PLUGIN_WANT_FULL_STATE
        return exporter.getStateValue (key.c_str()).buffer();
       #else
        (void) key;
        return {};
       #endif
    }

    void setState (const std::string& key, const std::string& value) override
    {
       #if DAF_PLUGIN_WANT_STATE
        exporter.setState (key.c_str(), value.c_str());
       #else
        (void) key;
        (void) value;
       #endif
    }

    void setTimePosition (const dusk::TransportPosition& position) noexcept override
    {
       #if DAF_PLUGIN_WANT_TIMEPOS
        exporter.setTimePosition (toTimePosition (position));
       #else
        (void) position;
       #endif
    }

    bool isInstrument() const noexcept override { return DAF_PLUGIN_IS_SYNTH; }

    void run (const float* const* inputs, float* const* outputs, uint32_t frames,
              const duskstudio::builtin::DafMidiEvent* events,
              uint32_t eventCount) noexcept override
    {
       #if DAF_PLUGIN_WANT_MIDI_INPUT
        const uint32_t count = std::min<uint32_t> (eventCount, (uint32_t) midiEvents.size());
        for (uint32_t i = 0; i < count; ++i)
        {
            MidiEvent& m = midiEvents[i];
            m.frame = events[i].frame;
            m.size = events[i].size;
            std::copy (events[i].data, events[i].data + events[i].size, m.data);
            m.dataExt = nullptr;
        }
        exporter.run (const_cast<const float**> (inputs), const_cast<float**> (outputs), frames,
                      midiEvents.data(), count);
       #else
        (void) events;
        (void) eventCount;
        exporter.run (const_cast<const float**> (inputs), const_cast<float**> (outputs), frames);
       #endif
    }

    int latencySamples() const noexcept override
    {
       #if DAF_PLUGIN_WANT_LATENCY
        return (int) exporter.getLatency();
       #else
        return 0;
       #endif
    }

    bool hasEditor() const noexcept override
    {
       #if DUSKSTUDIO_DAF_UNIT_EDITOR
        return DAF_PLUGIN_HAS_UI;
       #else
        return false;
       #endif
    }

    uint32_t editorWidth() const noexcept override  { return kEditorWidth; }
    uint32_t editorHeight() const noexcept override { return kEditorHeight; }

    // The plug-in object itself, for a bridge that reaches the plug-in's own
    // host access functions.
    void* instancePointer() const noexcept { return exporter.getInstancePointer(); }

    std::unique_ptr<duskstudio::builtin::DafEditor> createEditor (
        const uintptr_t nativeParent, const uint32_t width, const uint32_t height,
        const double scaleFactor, duskstudio::builtin::DafEditorCallbacks callbacks,
        std::string& errorOut) override
    {
       #if DUSKSTUDIO_DAF_UNIT_EDITOR
        try
        {
            void* instance = callbacks.usePluginDirectAccess ? exporter.getInstancePointer() : nullptr;
            auto editor = std::make_unique<ExporterEditor> (
                std::move (callbacks), nativeParent, exporter.getSampleRate(),
                instance, width, height, scaleFactor);
           #if DAF_PLUGIN_WANT_STATE && DAF_PLUGIN_WANT_FULL_STATE
            // An editor keeps its own copy of some state, DuskVerb 2's MIX LOCK
            // for one, and learns it only by being told: the plug-in's format
            // wrappers hand a new editor every state value, and so does this.
            for (const auto& key : stateKeys)
                editor->stateChanged (key.c_str(), exporter.getStateValue (key.c_str()).buffer());
           #endif
            return editor;
        }
        catch (const std::exception& error)
        {
            errorOut = std::string ("cannot embed (") + error.what() + ").";
        }
        catch (...)
        {
            errorOut = "cannot embed.";
        }
       #else
        (void) nativeParent; (void) width; (void) height; (void) scaleFactor;
        (void) callbacks;
        errorOut = "this build was made without the built-in unit editors.";
       #endif
        return nullptr;
    }

private:
   #if defined (DAF_UI_DEFAULT_WIDTH) && defined (DAF_UI_DEFAULT_HEIGHT)
    static constexpr uint32_t kEditorWidth  = DAF_UI_DEFAULT_WIDTH;
    static constexpr uint32_t kEditorHeight = DAF_UI_DEFAULT_HEIGHT;
   #else
    static constexpr uint32_t kEditorWidth  = 0;
    static constexpr uint32_t kEditorHeight = 0;
   #endif

    // PluginExporter's constructor creates the plug-in, which reads the rate and
    // block size DAF stages in these globals. activate() replaces both.
    static void* stageConstruction() noexcept
    {
        d_nextBufferSize = 512;
        d_nextSampleRate = 48000.0;
        return nullptr;
    }

   #if DAF_PLUGIN_WANT_TIMEPOS
    static constexpr double kTicksPerBeat = 1920.0;

    static TimePosition toTimePosition (const dusk::TransportPosition& position) noexcept
    {
        TimePosition tp;
        tp.playing = position.isPlaying || position.isRecording;
        tp.frame   = position.timeInSamples > 0 ? (uint64_t) position.timeInSamples : 0;

        const double beatsPerBar = (double) position.timeSignatureNumerator;
        const double beatType    = (double) position.timeSignatureDenominator;
        if (position.bpm > 0.0 && beatsPerBar > 0.0 && beatType > 0.0)
        {
            // ppq counts quarter notes, and a DAF beat is one 1/beatType note.
            const double beats = std::max (0.0, position.ppqPosition) * beatType / 4.0;
            const double bar   = std::floor (beats / beatsPerBar);
            const double inBar = beats - bar * beatsPerBar;
            const double beat  = std::floor (inBar);

            tp.bbt.valid          = true;
            tp.bbt.bar            = (int32_t) bar + 1;
            tp.bbt.beat           = (int32_t) beat + 1;
            tp.bbt.tick           = (inBar - beat) * kTicksPerBeat;
            tp.bbt.barStartTick   = bar * beatsPerBar * kTicksPerBeat;
            tp.bbt.beatsPerBar    = (float) beatsPerBar;
            tp.bbt.beatType       = (float) beatType;
            tp.bbt.ticksPerBeat   = kTicksPerBeat;
            tp.bbt.beatsPerMinute = position.bpm;
        }
        return tp;
    }
   #endif

    PluginExporter exporter;
   #if DAF_PLUGIN_WANT_MIDI_INPUT
    std::array<MidiEvent, duskstudio::builtin::DafMidiEvent::kMaxPerBlock> midiEvents {};
   #endif
    std::vector<duskstudio::builtin::DafParamDesc> descs;
    std::vector<std::string> stateKeys;
    std::vector<std::string> stateDefaults;
};

END_NAMESPACE_DAF
