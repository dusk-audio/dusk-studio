#pragma once

#include "../../foundation/TransportPosition.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace duskstudio::builtin
{
// One parameter of a DAF plug-in, as the plug-in declared it.
struct DafParamDesc
{
    std::string symbol;
    std::string name;
    std::string unit;
    float minValue     = 0.0f;
    float maxValue     = 1.0f;
    float defaultValue = 0.0f;
    bool isOutput  = false;
    bool isHidden  = false;
    bool isBoolean = false;
    bool isInteger = false;
    // A restricted enumeration: the only values the parameter takes, ascending.
    std::vector<float>       enumValues;
    std::vector<std::string> enumLabels;
};

// A control of the knob unit a DAF plug-in replaced under the same unit id, and
// the plug-in parameter that took it over, so a session saved with the knob unit
// restores into the plug-in. The ranges must agree. `truncates` marks a control
// whose fraction the knob unit's DSP dropped, so a saved fraction restores as
// the step it played rather than the nearest one.
struct LegacyParam
{
    const char* knobId;
    const char* symbol;
    bool truncates = false;
};

// A short MIDI message for an instrument plug-in, at its frame in the block.
// Longer messages (system exclusive) do not reach a built-in plug-in, and nor do
// events past kMaxPerBlock in one block.
struct DafMidiEvent
{
    static constexpr std::uint32_t kMaxBytes = 3;
    static constexpr std::uint32_t kMaxPerBlock = 512;

    std::uint32_t frame = 0;
    std::uint32_t size = 0;
    std::uint8_t data[kMaxBytes] {};
};

// What a plug-in's editor tells the host as the user works it. Message thread.
struct DafEditorCallbacks
{
    // A control's gesture opening and closing, which is how the host learns which
    // parameter was touched last.
    std::function<void (std::uint32_t index, bool started)> gesture;
    std::function<void (std::uint32_t index, float value)> parameterEdited;
    std::function<void (const std::string& key, const std::string& value)> stateEdited;
    // The editor asking for a size of its own.
    std::function<void (std::uint32_t width, std::uint32_t height)> sizeRequested;
    // A note played on the editor's own keyboard; velocity zero releases it.
    std::function<void (std::uint8_t channel, std::uint8_t note, std::uint8_t velocity)> noteSent;
    // Aliases the host application and retains its display owner through editor teardown.
    std::shared_ptr<void> hostApplication;
    bool usePluginDirectAccess = true;
};

// A plug-in's own editor, embedded in a native parent the host owns. Every call is
// message-thread, and the editor is destroyed by releasing it.
class DafEditor
{
public:
    virtual ~DafEditor() = default;

    // Place the editor inside its parent. False when the backend cannot embed it.
    virtual bool setOffset (int x, int y) noexcept = 0;
    virtual void setSize (std::uint32_t width, std::uint32_t height) = 0;
    // Wayland geometry is in surface coordinates; user scale excludes output scale.
    virtual bool setEmbeddedGeometry (int x, int y, std::uint32_t width,
                                      std::uint32_t height, double userScale) noexcept = 0;
    virtual bool setEmbeddedVisible (bool visible) noexcept = 0;
    virtual std::uint64_t completedDisplayCount() const noexcept = 0;

    // One turn of the editor's own event loop. False once it has quit or its
    // graphics stack failed, and the host closes it.
    virtual bool idle() noexcept = 0;

    // Tell the editor a parameter's value, including the plug-in's output meters.
    virtual void parameterChanged (std::uint32_t index, float value) = 0;

    virtual std::uint32_t width() const noexcept = 0;
    virtual std::uint32_t height() const noexcept = 0;

    // True while a value or a name is being typed in the editor, the only time it has a
    // use for the keys.
    virtual bool wantsKeyboard() noexcept = 0;

    // The editor's own native window, for reading its pixels back; zero when it
    // has none.
    virtual std::uintptr_t nativeWindow() const noexcept { return 0; }

    // A shell surface the host cannot draw above, such as a menu, is over the
    // editor: dim it by `dim`, and while `blocksInput` hold presses and the wheel
    // back from its controls, counting the presses for takeHostCoverPresses().
    virtual void setHostCover (float dim, bool blocksInput) noexcept = 0;
    // The presses held back since the last call.
    virtual std::uint32_t takeHostCoverPresses() noexcept = 0;
};

// One of Dusk's own DAF plug-ins compiled into the app, reached through a plain
// interface so that no DAF header reaches past the plug-in's bridge. Each bridge
// is compiled against its plug-in's DafPluginInfo.h inside a DAF namespace of its
// own, which is what lets several plug-ins share one program.
//
// Threading follows DAF's PluginExporter: activate / deactivate and host state
// save/load are message-thread with audio fenced; setParameterValue,
// setTimePosition and run belong to the audio thread. A stateful unit editor may
// call setState concurrently with run, so every stateful plug-in compiled through
// this bridge must publish editor state to its DSP without blocking the reader.
class DafPlugin
{
public:
    virtual ~DafPlugin() = default;

    virtual const std::vector<DafParamDesc>& params() const noexcept = 0;
    virtual int numInputs() const noexcept = 0;
    virtual int numOutputs() const noexcept = 0;
    // An instrument plays MIDI, and takes no audio in.
    virtual bool isInstrument() const noexcept = 0;

    virtual void activate (double sampleRate, int maxBlockFrames) = 0;
    virtual void deactivate() = 0;

    virtual float getParameterValue (std::uint32_t index) const noexcept = 0;
    virtual void  setParameterValue (std::uint32_t index, float value) noexcept = 0;

    // The plug-in's own text for a value of a parameter, in its host domain,
    // written into text with its terminator. False when the plug-in prints no
    // text of its own for that parameter, or the text does not fit. The
    // plug-in's formatter may allocate, so never the audio thread.
    virtual bool getParameterValueText (std::uint32_t, float, char*, std::uint32_t) const noexcept
    {
        return false;
    }

    // Text typed for a parameter back to a host value, as the plug-in reads it.
    // False when the plug-in reads no text of its own for that parameter or
    // this text does not parse. Never the audio thread.
    virtual bool getParameterValueFromText (std::uint32_t, const char*, float&) const noexcept
    {
        return false;
    }

    // Full-state access. A plug-in without DAF full state reports a count of zero.
    virtual std::uint32_t getStateCount() const noexcept = 0;
    virtual const std::string& getStateKey (std::uint32_t index) const noexcept = 0;
    virtual const std::string& getStateDefaultValue (std::uint32_t index) const noexcept = 0;
    virtual bool isParameterSnapshotState (const std::string& key) const noexcept = 0;
    virtual std::string getStateValue (const std::string& key) const = 0;
    virtual void setState (const std::string& key, const std::string& value) = 0;
    virtual void  setTimePosition (const dusk::TransportPosition& position) noexcept = 0;
    // events are ordered by frame, each inside the block. A plug-in that takes
    // no MIDI ignores them.
    virtual void  run (const float* const* inputs, float* const* outputs,
                       std::uint32_t frames, const DafMidiEvent* events,
                       std::uint32_t eventCount) noexcept = 0;

    virtual int latencySamples() const noexcept = 0;

    // False for a plug-in with no editor, and for a build that left the editor
    // half out. The size is the editor's own, in its design pixels.
    virtual bool hasEditor() const noexcept = 0;
    virtual std::uint32_t editorWidth() const noexcept = 0;
    virtual std::uint32_t editorHeight() const noexcept = 0;

    // Null with errorOut set when there is no editor to build or the display
    // cannot carry one.
    virtual std::unique_ptr<DafEditor> createEditor (std::uintptr_t nativeParent,
                                                     std::uint32_t width,
                                                     std::uint32_t height,
                                                     double scaleFactor,
                                                     DafEditorCallbacks callbacks,
                                                     std::string& errorOut) = 0;
};

// Defined by each plug-in's bridge, in the builds that compile it.
std::unique_ptr<DafPlugin> createTapeEcho2();
std::unique_ptr<DafPlugin> createDuskVerb2();
std::unique_ptr<DafPlugin> createTapeMachine2();
std::unique_ptr<DafPlugin> createSunset();

// The linear stereo record-level envelope displayed by the Tape Machine 2 editor.
std::array<float, 2> tapeMachineInputVu (const DafPlugin& tape) noexcept;

// Multi-Comp 2, the compressor the mixer's strips, buses and master each hold;
// not an insertable unit. Bit n of faceMask lets its editor's mode row offer
// mode n.
std::unique_ptr<DafPlugin> createMultiComp2 (std::uint32_t faceMask);

// The plug-in object inside a plug-in createMultiComp2 made, which the two
// calls below take; null for any other plug-in. Finding it is a cast across
// the bridge, so it is resolved once, off the audio thread, and kept: the
// object lives as long as the plug-in.
void* multiComp2Instance (DafPlugin& multiComp2) noexcept;

// Gives that plug-in a mono (1) or stereo (2) main layout and an external key
// of keyChannels (0 to 2): run() reads inputs[0 .. channels - 1] and writes
// outputs[0 .. channels - 1], and takes the key from inputs[2] (and inputs[3]
// on a stereo key) in a block that passes them non-null while the plug-in's
// External Sidechain is on; with them null it keys itself. Message thread,
// plug-in deactivated. Nothing for a null instance.
void setMultiComp2Layout (void* instance, int channels, int keyChannels) noexcept;

// Puts that plug-in back to the rest its activation leaves, parameters,
// layout and latency kept, without deactivating it. Audio thread, between two
// run() calls: a plain call that allocates nothing and takes no lock. Nothing
// for a null instance.
void resetMultiComp2 (void* instance) noexcept;

// A parameter of that plug-in as its own editor reads it back from the plug-in
// rather than from the values its host hands it: the value the plug-in holds,
// the three crossovers as its DSP orders them. Any thread; 0 for a null
// instance.
float multiComp2EditorValue (void* instance, std::uint32_t index) noexcept;

// Where that plug-in's Bus FADE stands, 0 (none) to 1 (faded out). Any
// thread; 0 for a null instance.
float multiComp2BusFadePosition (void* instance) noexcept;

// A button that plug-in's editor adds to its mode row, left of AUTO MAKEUP, as
// Multi-Comp 2's MultiCompHostButton. The editor calls state as it draws: it
// writes the caption, NUL-terminated within captionSize bytes, and returns true
// while the button is lit; an empty caption hides the button. pressed gets the
// press point and the window's size, all in the editor window's pixels. Both
// run on the editor's thread with context handed back unchanged.
struct MultiComp2HostButton
{
    void* context = nullptr;
    bool (*state) (void* context, char* caption, std::size_t captionSize) = nullptr;
    void (*pressed) (void* context, float x, float y, float width, float height) = nullptr;
};

// Gives that plug-in's editor the button, copied, or takes it away for a null
// button. The caller keeps context valid until it takes the button away with
// no editor frame running. Message thread; nothing for a null instance.
void setMultiComp2HostButton (void* instance, const MultiComp2HostButton* button) noexcept;
} // namespace duskstudio::builtin
