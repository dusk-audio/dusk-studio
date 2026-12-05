#include "AuxLaneComponent.h"
#include "DuskLabelEditor.h"
#if DUSKSTUDIO_HAS_NATIVE_CLAP
  #include "ClapPluginEditorComponent.h"   // Linux-only native CLAP editor
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
  #include "Lv2PluginEditorComponent.h"    // Linux-only native LV2 editor (suil)
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
  #include "Vst3PluginEditorComponent.h"   // Linux-only native VST3 editor (IPlugView)
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
  #include "AuPluginEditorComponent.h"
#endif
#include "DuskAlerts.h"
#include "DuskContextMenu.h"
#include "EmbeddedModal.h"   // kPluginEditorTag
#include "HardwareInsertModel.h"
#include "PlatformWindowing.h"
#include "PluginPickerHelpers.h"
#include "RepaintGate.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "NativeEditorEmbedScale.h"
 #include "imgui/BuiltinLaneView.h"
 #include "imgui/DuskPanelWindow.h"
 #include "imgui/HardwareInsertView.h"
#endif
#include "../foundation/Text.h"
#include "../dsp/AuxLaneStrip.h"
#include "../dsp/OutputPairRouting.h"
#include "../engine/AudioEngine.h"
#include "../engine/PluginSlot.h"
#include "../engine/Transport.h"
#include "../engine/hosting/NativeRestorePolicy.h"
#include "../session/MidiBindings.h"
#include "../session/ParamEditAction.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

namespace duskstudio
{
namespace
{
// Automatic inline attachment has no user-initiated open to answer. Only an
// explicit editor request supplies an alert callback.
template <typename Editor, typename Instance>
bool attachNativePluginEditor (Editor& editor,
                               Instance& instance,
                               hosting::NativeEditorFormat format,
                               const std::string& pluginName,
                               std::function<void (const std::string&, const std::string&)> alert = {})
{
    juce::String error;
    const bool attached = editor.attach (instance, error);
    return hosting::enforceNativeEditorAttachPolicy (
        attached, format, pluginName, std::string (error.toRawUTF8()),
        [] (const std::string& line)
        {
            std::fputs (line.c_str(), stderr);
            std::fputc ('\n', stderr);
        },
        [alert = std::move (alert)] (const std::string& title, const std::string& message)
        {
            if (alert) alert (title, message);
        });
}

constexpr float kMeterMinDb = -60.0f;
constexpr float kMeterMaxDb =   6.0f;

float dbToMeterFrac (float db) noexcept
{
    if (db <= kMeterMinDb) return 0.0f;
    if (db >= kMeterMaxDb) return 1.0f;
    return (db - kMeterMinDb) / (kMeterMaxDb - kMeterMinDb);
}

juce::Colour meterColourForFrac (float frac) noexcept
{
    // Green up to 0 dB (frac ~0.91), yellow into +3, red into clipping.
    if (frac >= 0.97f) return juce::Colour (0xffd04040);
    if (frac >= 0.91f) return juce::Colour (0xffd0a040);
    return juce::Colour (0xff60c060);
}

#if DUSKSTUDIO_HAS_NATIVE_UI
// A hardware insert owns the editor area even while a unit is still loaded behind it.
bool showsBuiltinView (const AuxLaneStrip& strip, int slotIdx)
{
    return strip.isBuiltinLoaded (slotIdx)
        && strip.insertMode[(size_t) slotIdx].load (std::memory_order_relaxed)
               != AuxLaneStrip::kInsertHardware;
}

// Where a slot's built-in view belongs, from the rectangle its proxy occupies in the lane.
imgui::DuskPanelWindow::Geometry builtinViewGeometry (const AuxLaneComponent& lane,
                                                      const NativePanelProxy& proxy)
{
    auto* const topLevel = lane.getTopLevelComponent();
    if (topLevel == nullptr)
        return {};
    const auto logical = topLevel->getLocalArea (&lane, proxy.getBounds());
    const auto g = embedscale::childGeometryFor (*topLevel, logical);
    return { g.x, g.y, g.width, g.height, g.scale };
}
#endif
} // namespace

class AuxLaneComponent::StripMeter final : public juce::Component
{
public:
    explicit StripMeter (const AuxLaneParams& p) : params (p) { levelsMoved(); }

    // Samples the levels paint() draws, and reports whether what it draws moved.
    // The atoms are raw per-block peaks, so paint() must not read them again.
    bool levelsMoved()
    {
        resampleAtPaint = false;
        shownL = dbToMeterFrac (params.meterPostL.load (std::memory_order_relaxed));
        shownR = dbToMeterFrac (params.meterPostR.load (std::memory_order_relaxed));
        const float h = (float) getHeight();
        auto column = [h] (float frac)
        {
            const float fillH = h * frac;
            return drawnAbove (fillH, 0.0f, fillH);
        };
        auto zone = [] (float frac) { return (frac >= 0.97f ? 1 : 0) + (frac >= 0.91f ? 1 : 0); };
        const bool l = paintedL.changed (column (shownL).key(), kSubPixelRepaint);
        const bool r = paintedR.changed (column (shownR).key(), kSubPixelRepaint);
        const bool looked = paintedLook.changed ((float) (zone (shownL) + 3 * zone (shownR)), 0.0f);
        return l || r || looked;
    }

    // 1 when the left column is drawn lit two thirds of the way down, 0 when
    // it is not, -1 when the meter is too small to tell.
    int leftColumnLitForScenario()
    {
        if (getWidth() < 6 || getHeight() < 30) return -1;
        const auto image = createComponentSnapshot (getLocalBounds());
        const auto pixel = image.getPixelAt (1 + (getWidth() - 2) / 4, getHeight() * 7 / 10);
        const int high = std::max ({ pixel.getRed(), pixel.getGreen(), pixel.getBlue() });
        const int low  = std::min ({ pixel.getRed(), pixel.getGreen(), pixel.getBlue() });
        return high - low > 24 ? 1 : 0;
    }

    // The timer leaves a hidden meter unsampled, so its first paint samples.
    void resampleAtNextPaint() noexcept { resampleAtPaint = true; }

    void paint (juce::Graphics& g) override
    {
        if (resampleAtPaint)
            levelsMoved();
        auto r = getLocalBounds().toFloat();
        g.setColour (juce::Colour (0xff1c1c22));
        g.fillRoundedRectangle (r, 2.0f);
        g.setColour (juce::Colour (0xff34343c));
        g.drawRoundedRectangle (r.reduced (0.5f), 2.0f, 1.0f);

        const float lFrac = shownL;
        const float rFrac = shownR;

        const float w = r.getWidth();
        const float h = r.getHeight();
        const float colW = (w - 2.0f) / 2.0f;

        auto drawCol = [&] (float x, float frac)
        {
            const float fillH = h * frac;
            juce::Rectangle<float> bar (x, h - fillH, colW, fillH);
            g.setColour (meterColourForFrac (frac));
            g.fillRect (bar);
        };

        drawCol (1.0f,          lFrac);
        drawCol (1.0f + colW,   rFrac);

        // Zero-dB tick + -20 dB tick.
        const float zeroY = h * (1.0f - dbToMeterFrac (0.0f));
        g.setColour (juce::Colour (0xc0d04040));
        g.drawLine (0.0f, zeroY, w, zeroY, 1.0f);
        const float minus20Y = h * (1.0f - dbToMeterFrac (-20.0f));
        g.setColour (juce::Colour (0x60ffffff));
        g.drawLine (0.0f, minus20Y, w, minus20Y, 1.0f);

        // L / R glyphs at the bottom so the user can see the bar exists
        // even with no audio coming through.
        g.setColour (juce::Colour (0xff70707a));
        g.setFont (juce::Font (juce::FontOptions (9.0f)));
        g.drawText ("L", juce::Rectangle<float> (1.0f, h - 12.0f, colW, 10.0f),
                    juce::Justification::centred, false);
        g.drawText ("R", juce::Rectangle<float> (1.0f + colW, h - 12.0f, colW, 10.0f),
                    juce::Justification::centred, false);
    }

private:
    const AuxLaneParams& params;
    float shownL = 0.0f, shownR = 0.0f;
    PaintedValue paintedL, paintedR, paintedLook;
    bool resampleAtPaint = false;
};

class AuxLaneComponent::SendSourcePanel final : public juce::Component
{
public:
    SendSourcePanel (Session& s, int laneIdx) : session (s), laneIndex (laneIdx) { rowsChanged(); }

    bool captureRows = false;
    std::vector<std::string> paintedRows;

    // The timer leaves hidden rows unsampled, so their first paint samples.
    void resampleAtNextPaint() noexcept { resampleAtPaint = true; }

    void paint (juce::Graphics& g) override
    {
        if (resampleAtPaint)
            rowsChanged();
        if (captureRows) paintedRows.clear();
        auto bounds = getLocalBounds().toFloat();
        g.setColour (juce::Colour (0xff141418));
        g.fillRoundedRectangle (bounds, 4.0f);
        g.setColour (juce::Colour (0xff2a2a2e));
        g.drawRoundedRectangle (bounds, 4.0f, 1.0f);

        auto inner = getLocalBounds().reduced (8);
        g.setColour (juce::Colour (0xffb0b0b8));
        g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        auto header = inner.removeFromTop (16);
        g.drawText ("SEND SOURCES", header, juce::Justification::centredLeft, false);
        inner.removeFromTop (4);

        const int rowH = std::max (14, inner.getHeight() / Session::kNumTracks);
        g.setFont (juce::Font (juce::FontOptions (11.0f)));

        for (int i = 0; i < Session::kNumTracks; ++i)
        {
            auto row = inner.removeFromTop (rowH);
            if (row.getHeight() <= 0) break;

            const auto& shown = rows[(size_t) i];
            const bool sendOn = shown.sendOn;

            // Track index + colour swatch.
            auto idxArea = row.removeFromLeft (22);
            g.setColour (juce::Colour (shown.colour).withAlpha (sendOn ? 0.9f : 0.35f));
            g.fillRect (idxArea.reduced (2, 4));
            g.setColour (sendOn ? juce::Colours::white : juce::Colour (0xff707078));
            g.drawText (std::to_string (i + 1), idxArea, juce::Justification::centred, false);

            // Track name. Default Dusk Studio sessions name tracks "1".."16" -
            // the colour swatch on the left already shows the index, so
            // promote those defaults to "Trk N" to avoid printing the same
            // digit twice. User-renamed tracks pass through verbatim.
            auto nameArea = row.removeFromLeft (std::max (60, row.getWidth() / 2));
            g.setColour (sendOn ? juce::Colour (0xffe0e0e4) : juce::Colour (0xff606068));
            const auto number = std::to_string (i + 1);
            const auto rawName = dusk::text::trim (shown.name);
            const auto displayName = rawName.empty() || rawName == number ? "Trk " + number
                                                                           : rawName;
            g.drawText (displayName, nameArea.reduced (4, 0),
                        juce::Justification::centredLeft, true);

            // dB readout on the right.
            auto dbArea = row.removeFromRight (52);
            g.setColour (sendOn ? juce::Colour (0xffe0e0e4) : juce::Colour (0xff505058));
            const std::string dbText (shown.dbText);
            g.drawText (dbText, dbArea, juce::Justification::centredRight, false);

            // Meter bar between name and dB.
            auto meterArea = row.reduced (2, 3);
            meterWidth = meterArea.getWidth();
            meterRows[(size_t) i] = { meterArea.getX(), meterArea.getY(),
                                      meterArea.getWidth(), meterArea.getHeight() };
            if (captureRows && getLocalBounds().contains (dbArea))
                paintedRows.push_back (number + "\t" + displayName + "\t" + dbText
                                       + (meterArea.isEmpty() ? "\tno meter" : "\tmeter"));
            if (! meterArea.isEmpty())
            {
                g.setColour (juce::Colour (0xff181820));
                g.fillRect (meterArea);
                if (sendOn)
                {
                    const float inFrac = shown.inFrac;
                    juce::Rectangle<int> fill = meterArea;
                    fill.setWidth (static_cast<int> (
                        std::lround (static_cast<float> (meterArea.getWidth()) * inFrac)));
                    g.setColour (meterColourForFrac (inFrac).withAlpha (0.85f));
                    g.fillRect (fill);
                }
            }
        }
    }

    // Samples every row paint() draws, and reports whether what it draws moved.
    // paint() reads only these samples: the input meters are raw per-block
    // peaks, and a second read would draw a level the change test never saw.
    bool rowsChanged()
    {
        resampleAtPaint = false;
        bool changed = false;
        for (int i = 0; i < Session::kNumTracks; ++i)
        {
            const auto& tr = session.track (i);
            const float liveDb = tr.strip.liveAuxSendDb[(size_t) laneIndex].load (std::memory_order_relaxed);
            const float setDb  = tr.strip.auxSendDb[(size_t) laneIndex].load (std::memory_order_relaxed);
            const float sendDb = liveDb <= ChannelStripParams::kAuxSendOffDb ? setDb : liveDb;
            RowSample now;
            now.sendOn = sendDb > ChannelStripParams::kAuxSendOffDb;
            now.inFrac = dbToMeterFrac (tr.meterInputDb.load (std::memory_order_relaxed));
            if (now.sendOn)
                std::snprintf (now.dbText, sizeof now.dbText, "%.1f dB", static_cast<double> (sendDb));
            now.colour = tr.colour;
            auto& was = rows[(size_t) i];
            if (was.sampled && was.sendOn == now.sendOn
                && std::strcmp (was.dbText, now.dbText) == 0
                && fillOf (was) == fillOf (now) && zoneOf (was) == zoneOf (now)
                && was.colour == now.colour && was.name == tr.name)
                continue;
            now.name = tr.name;
            now.sampled = true;
            was = now;
            changed = true;
        }
        return changed;
    }

    // 1 when a row's meter is drawn lit a third of the way across, 0 when it
    // is not, -1 when the row is not laid out wide enough to tell.
    int rowMeterLitForScenario (int row)
    {
        if (row < 0 || row >= Session::kNumTracks) return -1;
        const auto area = meterRows[(size_t) row];
        if (area[2] < 6 || area[3] < 2) return -1;
        const auto image = createComponentSnapshot (getLocalBounds());
        const auto pixel = image.getPixelAt (area[0] + area[2] * 3 / 10, area[1] + area[3] / 2);
        const int high = std::max ({ pixel.getRed(), pixel.getGreen(), pixel.getBlue() });
        const int low  = std::min ({ pixel.getRed(), pixel.getGreen(), pixel.getBlue() });
        return high - low > 24 ? 1 : 0;
    }

private:
    struct RowSample
    {
        bool sampled = false, sendOn = false;
        float inFrac = 0.0f;
        char dbText[24] = "-inf";
        std::uint32_t colour = 0;
        std::string name;
    };

    // The fill paint() draws for a row, at the meter width it last laid out.
    long fillOf (const RowSample& row) const noexcept
    {
        return row.sendOn ? std::lround (static_cast<float> (meterWidth) * row.inFrac) : -1;
    }
    static int zoneOf (const RowSample& row) noexcept
    {
        return row.sendOn ? (row.inFrac >= 0.97f ? 2 : row.inFrac >= 0.91f ? 1 : 0) : -1;
    }

    Session& session;
    int laneIndex;
    int meterWidth = 0;
    bool resampleAtPaint = false;
    std::array<RowSample, Session::kNumTracks> rows {};
    std::array<std::array<int, 4>, Session::kNumTracks> meterRows {};
};

void AuxLaneComponent::refreshMetersForCapture()
{
    if (stripMeter != nullptr) stripMeter->levelsMoved();
    if (sendPanel != nullptr) sendPanel->rowsChanged();
}

std::array<int, 2> AuxLaneComponent::metersDrawSampleForScenario (int track, float db)
{
    if (stripMeter == nullptr || sendPanel == nullptr || ! isShowing()
        || track < 0 || track >= Session::kNumTracks)
        return { -1, -1 };
    auto& meters = lane.params;
    auto& source = engine.getSession().track (track);
    meters.meterPostL.store (db, std::memory_order_relaxed);
    meters.meterPostR.store (db, std::memory_order_relaxed);
    source.meterInputDb.store (db, std::memory_order_relaxed);
    refreshMetersForCapture();
    meters.meterPostL.store (-100.0f, std::memory_order_relaxed);
    meters.meterPostR.store (-100.0f, std::memory_order_relaxed);
    source.meterInputDb.store (-100.0f, std::memory_order_relaxed);
    return { stripMeter->leftColumnLitForScenario(), sendPanel->rowMeterLitForScenario (track) };
}

std::array<int, 4> AuxLaneComponent::stripMeterBoundsForScenario() const
{
    if (stripMeter == nullptr) return {};
    const auto* top = getTopLevelComponent();
    const auto r = top != nullptr ? top->getLocalArea (stripMeter.get(), stripMeter->getLocalBounds())
                                  : stripMeter->getBounds();
    return { r.getX(), r.getY(), r.getWidth(), r.getHeight() };
}

bool AuxLaneComponent::captureSourcesForScenario (bool enabled)
{
    if (sendPanel == nullptr) return false;
    sendPanel->rowsChanged();
    sendPanel->captureRows = enabled;
    sendPanel->paintedRows.clear();
    sendPanel->repaint();
    return sendPanel->isShowing();
}

std::vector<std::string> AuxLaneComponent::sourceRowsForScenario() const
{
    return sendPanel != nullptr ? sendPanel->paintedRows : std::vector<std::string>();
}

std::vector<std::string> AuxLaneComponent::drawnSourceRowsForScenario()
{
    if (sendPanel == nullptr || sendPanel->getLocalBounds().isEmpty()) return {};
    const bool capturing = std::exchange (sendPanel->captureRows, true);
    (void) sendPanel->createComponentSnapshot (sendPanel->getLocalBounds());
    sendPanel->captureRows = capturing;
    return sendPanel->paintedRows;
}

AuxLaneComponent::AuxLaneComponent (AuxLane& l, AuxLaneStrip& s, int idx,
                                       AudioEngine& e)
    : lane (l), strip (s), engine (e), laneIndex (idx)
{
    // Accessibility floor - screen readers announce the lane as
    // "Aux N" instead of "Component".
    setTitle ("Aux " + std::to_string (idx + 1));
    setDescription ("Aux send/return lane " + std::to_string (idx + 1));

    nameLabel.setText (lane.name, juce::dontSendNotification);
    nameLabel.setJustificationType (juce::Justification::centredLeft);
    nameLabel.setColour (juce::Label::textColourId, juce::Colours::white);
    nameLabel.setFont (juce::Font (juce::FontOptions (14.0f, juce::Font::bold)));
    nameLabel.setEditable (false, true, false);
    disableLabelEditorPopup (nameLabel);
    nameLabel.setColour (juce::Label::backgroundWhenEditingColourId, juce::Colour (0xff202024));
    nameLabel.setColour (juce::Label::textWhenEditingColourId,       juce::Colours::white);
    nameLabel.onTextChange = [this]
    {
        auto txt = nameLabel.getText().trim();
        if (txt.isEmpty())
        {
            nameLabel.setText (lane.name, juce::dontSendNotification);
            return;
        }
        // Cap aux name length - channel strips render this same name above
        // their AUX1-4 send knobs in a narrow column; keeping the cap here
        // ensures the channel-strip displays stay readable.
        constexpr int kAuxNameMaxChars = 12;
        if (txt.length() > kAuxNameMaxChars)
        {
            txt = txt.substring (0, kAuxNameMaxChars);
            nameLabel.setText (txt, juce::dontSendNotification);
        }
        const auto name = txt.toStdString();
        if (name == lane.name) return;
        const auto oldName = lane.name;
        auto& um = engine.getUndoManager();
        um.beginNewTransaction ("Aux name");
        um.perform (new ParamEditAction (
            [&l = lane, name]    { l.name = name; },
            [&l = lane, oldName] { l.name = oldName; }));
    };
    addAndMakeVisible (nameLabel);

    returnFader.setRange (ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb, 0.1);
    returnFader.setSkewFactorFromMidPoint (-12.0);
    returnFader.setValue (lane.params.returnLevelDb.load (std::memory_order_relaxed),
                            juce::dontSendNotification);
    returnFader.setDoubleClickReturnValue (true, 0.0);
    returnFader.setTextValueSuffix (" dB");
    returnFader.onValueChange = [this]
    {
        lane.params.returnLevelDb.store ((float) returnFader.getValue(),
                                           std::memory_order_relaxed);
    };
    // Touch latch: faderTouched gates the audio-thread routing in
    // Touch mode (manual wins while grabbed, lane wins when released).
    // Also handles same-slot Write capture if the user grabs the
    // fader and rides it while in Write mode.
    returnFader.onDragStart = [this]
    {
        lane.params.faderTouched.store (true, std::memory_order_release);
    };
    returnFader.onDragEnd = [this]
    {
        lane.params.faderTouched.store (false, std::memory_order_release);
    };
    // Right-click on fader or mute -> MIDI Learn menu (mouseDown handler
    // checks eventComponent).
    returnFader.addMouseListener (this, false);
    addAndMakeVisible (returnFader);

    muteButton.setClickingTogglesState (true);
    muteButton.setColour (juce::TextButton::buttonOnColourId, juce::Colours::orangered);
    muteButton.setToggleState (lane.params.mute.load (std::memory_order_relaxed),
                                juce::dontSendNotification);
    muteButton.setTooltip ("Mute this AUX return lane");
    muteButton.onClick = [this]
    {
        const bool newState = muteButton.getToggleState();
        lane.params.mute.store (newState, std::memory_order_relaxed);
        // The timer records mute in WRITE too; recording the click as well
        // lands the change where it was made, not up to a tick later.
        if (engine.getTransport().isPlaying()
            && lane.params.automationMode.load (std::memory_order_relaxed) == (int) AutomationMode::Write)
            recordAutomation (AutomationParam::Mute, true, newState ? 1.0f : 0.0f);
    };
    muteButton.addMouseListener (this, false);
    addAndMakeVisible (muteButton);

    // Automation mode button: cycles Off / R / W / T via popup menu.
    // Sits below the mute button on the strip.
    autoModeButton.setTooltip ("Automation mode: Off / Read / Write / Touch");
    autoModeButton.setColour (juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    autoModeButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xff909094));
    autoModeButton.onClick = [this] { showAutoModeMenu(); };
    applyAutoMode (lane.params.automationMode.load (std::memory_order_relaxed));
    addAndMakeVisible (autoModeButton);

    // Cue/headphone output routing. "Master only" = no hardware tap; any other
    // pair sends this aux's processed mix (pre return-fader/mute) to that
    // device output pair. Enable extra outputs in Audio settings first.
    outputPairCombo.setTooltip ("Send this AUX lane to a hardware output pair "
                                  "for a headphone / cue mix. Enable extra outputs "
                                  "in Audio settings first.");
    outputPairCombo.onChange = [this]
    {
        const int id = outputPairCombo.getSelectedId();
        lane.params.outputPair.store (id <= 1 ? -1 : id, std::memory_order_relaxed);
    };
    populateOutputPairCombo();
    addAndMakeVisible (outputPairCombo);

    stripMeter = std::make_unique<StripMeter> (lane.params);
    addAndMakeVisible (stripMeter.get());

    sendPanel = std::make_unique<SendSourcePanel> (engine.getSession(), laneIndex);
    addAndMakeVisible (sendPanel.get());

    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
    {
        auto& s = slots[(size_t) i];

        s.openOrAddButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff222226));
        s.openOrAddButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff5a4880));
        s.openOrAddButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xff9080c0));
        s.openOrAddButton.setColour (juce::TextButton::textColourOnId,  juce::Colours::white);
        s.openOrAddButton.addMouseListener (this, false);   // right-click -> MIDI Learn
        s.openOrAddButton.onClick = [this, i]
        {
            auto& slotRef = strip.getPluginSlot (i);
            if (slotRef.isLoaded() || strip.isNativeClapLoaded (i) || strip.isNativeLv2Loaded (i)
                || strip.isNativeVst3Loaded (i) || strip.isNativeAuLoaded (i)
                || strip.isBuiltinLoaded (i))
            {
                if (usesForeignEditorWindow()) rebuildSlots (i);
                return;
            }
            openPickerForSlot (i);
        };
        addAndMakeVisible (s.openOrAddButton);

        s.bypassButton.setButtonText ("BYP");
        s.bypassButton.setClickingTogglesState (true);
        s.bypassButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffd0a060));
        s.bypassButton.setTooltip ("Bypass this plugin slot");
        s.bypassButton.onClick = [this, i]
        {
            auto& uiRef = slots[(size_t) i];
            const bool on = uiRef.bypassButton.getToggleState();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            if (strip.isNativeClapLoaded (i))
            {
                strip.getNativeClapSlot (i).setBypassed (on);
            }
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
            if (strip.isNativeLv2Loaded (i))
            {
                strip.getNativeLv2Slot (i).setBypassed (on);
            }
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
            if (strip.isNativeVst3Loaded (i))
            {
                strip.getNativeVst3Slot (i).setBypassed (on);
            }
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
            if (strip.isNativeAuLoaded (i))
            {
                strip.getNativeAuSlot (i).setBypassed (on);
            }
            else
#endif
            if (strip.isBuiltinLoaded (i))
            {
                strip.getBuiltinSlot (i).setBypassed (on);
            }
            else
            {
                auto& slotRef = strip.getPluginSlot (i);
                slotRef.setBypassed (on);
                if (slotRef.wasAutoBypassed()) slotRef.clearAutoBypass();
            }
            refreshSlotControls (i);
        };
        addChildComponent (s.bypassButton);

        s.removeButton.setButtonText ("X");
        s.removeButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff402020));
        s.removeButton.setTooltip ("Remove this plugin");
        s.removeButton.onClick = [this, i] { unloadSlot (i); };
        addChildComponent (s.removeButton);

#if DUSKSTUDIO_HAS_NATIVE_UI
        s.builtinProxy.onVisibilityChanged = [this] { scheduleBuiltinViewSync(); };
        addAndMakeVisible (s.builtinProxy);
#endif
    }

    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
        refreshSlotControls (i);
    rebuildSlots();

    // Deeper a11y - name every user-driven control on the lane.
    const auto an = std::to_string (laneIndex + 1);
    returnFader .setTitle ("Aux " + an + " return fader");
    muteButton  .setTitle ("Aux " + an + " mute");
    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
        slots[(size_t) i].openOrAddButton.setTitle (
            "Aux " + an + " plugin slot " + std::to_string (i + 1));

    startTimerHz (30);
}

AuxLaneComponent::~AuxLaneComponent()
{
    // Stop FIRST so the timer thread can't fire on members that are
    // about to destruct. JUCE's Timer base destructor would stop it
    // eventually, but base-class destruction runs AFTER member
    // destruction - leaving a window for a UAF.
    stopTimer();
    for (int p = 0; p < kNumAutomationParams; ++p)
        recordAutomation ((AutomationParam) p, false, 0.0f);
    for (auto& s : slots)
    {
        s.editorModal.closeAndDeleteBodyNow();
       #if DUSKSTUDIO_HAS_NATIVE_UI
        // The framework child reaches back into this lane through its callbacks, so
        // it goes down while the lane is still whole.
        s.builtinWindow.reset();
       #endif
        s.editor.reset();
       #if DUSKSTUDIO_HAS_NATIVE_UI
        s.hwInsertPanel.reset();
        s.hwInsertBody.reset();
       #endif
    }
}

void AuxLaneComponent::timerCallback()
{
    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
    {
        // rebuildSlots only runs on lane edits, so without this the lane would
        // hold an abandoned editor until the next one.
        syncNativeEditorOwnersForSlot (i);
        // A session load swaps or clears the unit without touching the lane.
        if (builtinViewNeedsSync (i))
            scheduleBuiltinViewSync();
    }

    if (shownInLayout (*this))
    {
        syncShownView();
    }
    else
    {
        if (stripMeter != nullptr) stripMeter->resampleAtNextPaint();
        if (sendPanel != nullptr) sendPanel->resampleAtNextPaint();
    }

    // The automation mode's control lock and Write/Touch capture run whether or
    // not the lane shows: MIDI, a control surface or the lane can move a hidden
    // return.
    const int amode = lane.params.automationMode.load (std::memory_order_relaxed);
    applyAutoMode (amode);
    const bool isWrite = amode == (int) AutomationMode::Write;
    const bool isTouch = amode == (int) AutomationMode::Touch;
    const bool playing = engine.getTransport().isPlaying();
    recordAutomation (AutomationParam::FaderDb,
                      playing && (isWrite || (isTouch && lane.params.faderTouched.load (std::memory_order_relaxed))),
                      lane.params.returnLevelDb.load (std::memory_order_relaxed));
    recordAutomation (AutomationParam::Mute, playing && isWrite,
                      lane.params.mute.load (std::memory_order_relaxed) ? 1.0f : 0.0f);
}

void AuxLaneComponent::syncShownView()
{
    if (! nameLabel.isBeingEdited() && nameLabel.getText (false).toStdString() != lane.name)
        nameLabel.setText (lane.name, juce::dontSendNotification);

    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
        refreshSlotControls (i);

    if (stripMeter != nullptr)
    {
        if (! shownInLayout (*stripMeter))
            stripMeter->resampleAtNextPaint();
        else if (stripMeter->levelsMoved())
        {
            countGatedRepaint();
            stripMeter->repaint();
        }
    }
    if (sendPanel != nullptr)
    {
        if (! shownInLayout (*sendPanel))
            sendPanel->resampleAtNextPaint();
        else if (sendPanel->rowsChanged())
        {
            countGatedRepaint();
            sendPanel->repaint();
        }
    }

    // Motor-fader animate, mirroring the per-channel pattern in
    // ChannelStripComponent. Animate is mode-agnostic - gated only on the
    // user not dragging - so a MIDI-bound aux return moves the on-screen
    // fader in Off mode too.
    const int amode = lane.params.automationMode.load (std::memory_order_relaxed);

    {
        const float live    = lane.params.liveReturnLevelDb.load (std::memory_order_relaxed);
        const bool  touched = lane.params.faderTouched.load (std::memory_order_relaxed);
        if (! touched && std::abs (live - displayedLiveReturnLevelDb) > 0.05f)
        {
            displayedLiveReturnLevelDb = live;
            returnFader.setValue (live, juce::dontSendNotification);
        }
        else if (touched)
        {
            displayedLiveReturnLevelDb = live;
        }
    }

    // Mute visual sync - read the manual atom in Off / Write so we
    // don't race against AudioEngine's 1-block-stale liveMute (which
    // used to re-toggle the button right after the user clicked,
    // making mute look stuck). Read / Touch still read the live atom
    // since the engine drives mute from the automation lane there.
    // Mirrors the track-strip fix in ChannelStripComponent.
    {
        const bool laneDrives =
               amode == (int) AutomationMode::Read
            || amode == (int) AutomationMode::Touch;
        const bool effective = laneDrives
            ? lane.params.liveMute.load (std::memory_order_relaxed)
            : lane.params.mute    .load (std::memory_order_relaxed);
        if (muteButton.getToggleState() != effective)
            muteButton.setToggleState (effective, juce::dontSendNotification);
    }

    // Rebuild the output-pair menu when the device's ACTIVE output set changes
    // (e.g. the user enabled/swapped outputs in Audio settings - the physical
    // name count wouldn't move, only the active mask).
    if (auto* dev = engine.getDeviceManager().getCurrentDevice())
        if (dev->getActiveOutputChannels() != lastOutputChannelMask
            || (int) dev->getOutputChannelNames().size() != lastOutputChannelCount)
            populateOutputPairCombo();
}

void AuxLaneComponent::populateOutputPairCombo()
{
    outputPairCombo.clear (juce::dontSendNotification);
    outputPairCombo.addItem ("Master only", 1);

    device::ChannelSet activeMask;
    if (auto* device = engine.getDeviceManager().getCurrentDevice())
    {
        // Only list pairs the engine can write to - both channels must be in the
        // device's active-output set. Offering inactive physical outputs would
        // route a cue to a dead pair (no sound). activeMask is cached so the
        // timer re-populates when the user toggles outputs in Audio settings
        // (getOutputChannelNames().size() wouldn't change there).
        const auto active = device->getActiveOutputChannels();
        const int total = (int) device->getOutputChannelNames().size();
        for (int i = 0; i + 1 < total; i += 2)
            if (active[i] && active[i + 1])
                outputPairCombo.addItem (dusk::text::format ("Out %d-%d", i + 1, i + 2),
                                           outputpair::encodePair (i, i + 1));
        activeMask = active;
        lastOutputChannelCount = total;
    }
    else
    {
        lastOutputChannelCount = -1;
    }
    lastOutputChannelMask = activeMask;

    // Preselect the stored routing; fall back to "Master only" if that pair is
    // no longer present (device changed). dontSendNotification so this doesn't
    // overwrite the param via onChange.
    const int stored = lane.params.outputPair.load (std::memory_order_relaxed);
    int wantId = 1;
    if (stored > 0)
        for (int i = 0; i < outputPairCombo.getNumItems(); ++i)
            if (outputPairCombo.getItemId (i) == stored) { wantId = stored; break; }
    outputPairCombo.setSelectedId (wantId, juce::dontSendNotification);
}

void AuxLaneComponent::showAutoModeMenu()
{
    juce::PopupMenu m;
    const int cur = lane.params.automationMode.load (std::memory_order_relaxed);
    auto add = [&] (int v, const char* label)
    {
        m.addItem (v + 1, label, true, cur == v);
    };
    add ((int) AutomationMode::Off,   "Off");
    add ((int) AutomationMode::Read,  "Read");
    add ((int) AutomationMode::Write, "Write");
    add ((int) AutomationMode::Touch, "Touch");
    juce::Component::SafePointer<AuxLaneComponent> safe (this);
    showContextMenu (m, autoModeButton,
                       [safe] (int picked)
    {
        auto* self = safe.getComponent();
        if (self == nullptr || picked <= 0) return;
        self->setAutoMode ((AutomationMode) (picked - 1));
    });
}

void AuxLaneComponent::setAutoMode (AutomationMode m)
{
    // A pass this mode change ends is spliced on the next timer tick.
    lane.params.automationMode.store ((int) m, std::memory_order_release);
    applyAutoMode ((int) m);
}

void AuxLaneComponent::applyAutoMode (int mode)
{
    const bool interactive = mode != (int) AutomationMode::Read;
    returnFader.setEnabled (interactive);
    muteButton .setEnabled (interactive);
    if (mode == appliedAutoMode) return;
    appliedAutoMode = mode;
    autoModeButton.setButtonText (mode == (int) AutomationMode::Off   ? "Off"
                                   : mode == (int) AutomationMode::Read  ? "R"
                                   : mode == (int) AutomationMode::Write ? "W"
                                                                         : "T");
}

void AuxLaneComponent::recordAutomation (AutomationParam param, bool recording, float value)
{
    auto& recorder = passRecorders[(size_t) param];
    auto& automation = lane.params.automationLanes[(size_t) param];
    if (recording)
    {
        const auto position = engine.getTransport().getAutomationPosition();
        const bool touch = lane.params.automationMode.load (std::memory_order_relaxed) == (int) AutomationMode::Touch;
        recorder.record (automation, position.samples, value,
                         engine.getSession().tempoBpm.load (std::memory_order_relaxed),
                         position.locateSerial,
                         touch ? (std::int64_t) (engine.getCurrentSampleRate()
                                                 * AutomationPassRecorder::kTouchReturnSeconds)
                               : 0);
    }
    else
    {
        recorder.finish (automation);
    }
}

void AuxLaneComponent::refreshSlotControls (int i)
{
    auto& slotRef = strip.getPluginSlot (i);
    auto& ui      = slots[(size_t) i];
    auto nativeLabel = [] (const juce::String& name, bool offline)
    {
        return offline
            ? juce::String (std::string ("\xe2\x9a\xa0 ") + name.toStdString() + " (offline)")
            : name;
    };
    auto setNativeTooltip = [this, &ui, i] (bool offline)
    {
        ui.openOrAddButton.setTooltip (offline
            ? "This plug-in is offline after a restore or reactivation failure. "
              "Its saved reference and state will be preserved; replace or remove "
              "it to recover this slot."
            : usesForeignEditorWindow() && ! strip.isBuiltinLoaded (i)
                ? "Click to open the plug-in editor. Use X to remove it."
                : "Use X to remove this plug-in.");
    };

    const int mode = strip.insertMode[(size_t) i].load (std::memory_order_relaxed);
    if (mode == AuxLaneStrip::kInsertHardware)
    {
        // Hardware-active slot: show the routed channel pair so the user
        // can see at a glance where the lane is patched. Each side
        // (out / in) is formatted independently so a mono routing
        // doesn't print a misleading "L-0".
        const auto routing = lane.hardwareInserts[(size_t) i].routing.current();
        auto formatPair = [] (int l, int r) -> std::string
        {
            if (l < 0 && r < 0) return {};
            if (r < 0)          return dusk::text::format ("%d", l + 1);
            if (l < 0)          return dusk::text::format ("%d", r + 1);
            if (l == r)         return dusk::text::format ("%d", l + 1);
            return dusk::text::format ("%d-%d", l + 1, r + 1);
        };
        const auto out = formatPair (routing.outputChL, routing.outputChR);
        const auto in  = formatPair (routing.inputChL,  routing.inputChR);
        std::string label;
        if (out.empty() && in.empty())
            label = "HW (unrouted)";
        else
            label = "HW: out " + (out.empty() ? std::string ("-") : out)
                  + " / in "   + (in.empty()  ? std::string ("-") : in);
        if (label != ui.displayedName.toStdString())
        {
            ui.displayedName = label;
            ui.openOrAddButton.setButtonText (label);
        }
        ui.bypassButton.setVisible (true);
        ui.bypassButton.setToggleState (false, juce::dontSendNotification);
        ui.removeButton.setVisible (true);
        return;
    }

    // Native CLAP lives in the NativeClapSlot, not the JUCE PluginSlot (which stays
    // empty), so the loaded/offline checks below would hide the header controls. Show
    // the name + remove (X) here. Bypass isn't wired for the native path yet. Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (strip.isNativeClapLoaded (i))
    {
        const auto name = juce::File (strip.getNativeClapSlot (i).getPath())
                              .getFileNameWithoutExtension();
        const bool offline = strip.nativeClapReloadFailed (i);
        const auto label = nativeLabel (name, offline);
        setNativeTooltip (offline);
        if (label != ui.displayedName)
        {
            ui.displayedName = label;
            ui.openOrAddButton.setButtonText (label);
            resized();   // lay out the header strip (name + BYP + X)
        }
        ui.bypassButton.setVisible (true);
        ui.bypassButton.setToggleState (strip.getNativeClapSlot (i).isBypassed(),
                                        juce::dontSendNotification);
        ui.removeButton.setVisible (true);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (strip.isNativeLv2Loaded (i))
    {
        const auto name = juce::File (strip.getNativeLv2Slot (i).getPath())
                              .getFileNameWithoutExtension();
        const bool offline = strip.nativeLv2ReloadFailed (i);
        const auto label = nativeLabel (name, offline);
        setNativeTooltip (offline);
        if (label != ui.displayedName)
        {
            ui.displayedName = label;
            ui.openOrAddButton.setButtonText (label);
            resized();
        }
        ui.bypassButton.setVisible (true);
        ui.bypassButton.setToggleState (strip.getNativeLv2Slot (i).isBypassed(),
                                        juce::dontSendNotification);
        ui.removeButton.setVisible (true);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (strip.isNativeVst3Loaded (i))
    {
        const auto name = juce::File (strip.getNativeVst3Slot (i).getPath())
                              .getFileNameWithoutExtension();
        const bool offline = strip.nativeVst3ReloadFailed (i);
        const auto label = nativeLabel (name, offline);
        setNativeTooltip (offline);
        if (label != ui.displayedName)
        {
            ui.displayedName = label;
            ui.openOrAddButton.setButtonText (label);
            resized();
        }
        ui.bypassButton.setVisible (true);
        ui.bypassButton.setToggleState (strip.getNativeVst3Slot (i).isBypassed(),
                                        juce::dontSendNotification);
        ui.removeButton.setVisible (true);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    if (strip.isNativeAuLoaded (i))
    {
        auto name = juce::String::fromUTF8 (strip.getNativeAuSlot (i).displayName().c_str());
        if (name.isEmpty()) name = "Audio Unit";
        const bool offline = strip.nativeAuReloadFailed (i);
        const auto label = nativeLabel (name, offline);
        setNativeTooltip (offline);
        if (label != ui.displayedName)
        {
            ui.displayedName = label;
            ui.openOrAddButton.setButtonText (label);
            resized();
        }
        ui.bypassButton.setVisible (true);
        ui.bypassButton.setToggleState (strip.getNativeAuSlot (i).isBypassed(),
                                        juce::dontSendNotification);
        ui.removeButton.setVisible (true);
        return;
    }
#endif

    if (strip.isBuiltinLoaded (i))
    {
        const auto name = strip.getBuiltinSlot (i).displayName();
        const bool offline = strip.builtinReloadFailed (i);
        const auto label = nativeLabel (name, offline);
        setNativeTooltip (offline);
        if (label != ui.displayedName)
        {
            ui.displayedName = label;
            ui.openOrAddButton.setButtonText (label);
            resized();
        }
        ui.bypassButton.setVisible (true);
        ui.bypassButton.setToggleState (strip.getBuiltinSlot (i).isBypassed(),
                                        juce::dontSendNotification);
        ui.removeButton.setVisible (true);
        return;
    }

    // A failed load can leave no live instance. Keep the saved native reference
    // visible as an offline row so the user can replace or remove it explicitly.
    if (strip.nativeInsertRestoreFailed (i))
    {
        juce::String name ("native plug-in");
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        if (strip.nativeClapReloadFailed (i))
            name = juce::File (lane.nativeClapPath[(size_t) i])
                       .getFileNameWithoutExtension();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        if (strip.nativeLv2ReloadFailed (i))
            name = juce::File (lane.nativeLv2Path[(size_t) i])
                       .getFileNameWithoutExtension();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        if (strip.nativeVst3ReloadFailed (i))
            name = juce::File (lane.nativeVst3Path[(size_t) i])
                       .getFileNameWithoutExtension();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        if (strip.nativeAuReloadFailed (i))
            name = lane.nativeAuIdentifier[(size_t) i];
#endif
        if (strip.builtinReloadFailed (i))
            name = lane.builtinUnitId[(size_t) i];
        if (name.isEmpty()) name = "native plug-in";
        const auto label = nativeLabel (name, true);
        setNativeTooltip (true);
        if (label != ui.displayedName)
        {
            ui.displayedName = label;
            ui.openOrAddButton.setButtonText (label);
            resized();
        }
        ui.bypassButton.setVisible (false);
        ui.removeButton.setVisible (true);
        return;
    }

    if (slotRef.isLoaded())
    {
        setNativeTooltip (false);
        const auto name = slotRef.getLoadedName();
        // The health labels go through displayedName rather than over the top
        // of it, so Re-enable puts the plain name back instead of leaving the
        // crashed text on a slot that is running again.
        const auto label = slotRef.wasCrashed()       ? "! " + name + " (crashed)"
                         : slotRef.wasAutoBypassed()  ? "! " + name + " (stalled)"
                                                      : name;
        if (label != ui.displayedName)
        {
            ui.displayedName = label;
            ui.openOrAddButton.setButtonText (label);
            // First-time-loaded trigger (mirrors the offline branch
            // below). If we transitioned offline -> loaded, the prior
            // resized() ran the offline layout which skips
            // bypassButton.setBounds - without re-running resized()
            // here the bypass button is visible at the empty layout's
            // zero rectangle and uncliclable.
            resized();
        }
        ui.bypassButton.setVisible (true);
        ui.bypassButton.setToggleState (slotRef.isBypassed(), juce::dontSendNotification);
        ui.removeButton.setVisible (true);
    }
    else if (slotRef.isOffline())
    {
        // Saved-session plugin missing on this host. Preserve the saved
        // name so the user knows what to reinstall; the slot's stashed
        // descXml + state base64 will round-trip on the next save.
        const auto offline = slotRef.getOfflineName();
        const auto label = juce::String (std::string ("\xe2\x9a\xa0 ")
                                         + (offline.isNotEmpty() ? offline.toStdString() : "offline")
                                         + " (offline)");
        if (label != ui.displayedName)
        {
            ui.displayedName = label;
            ui.openOrAddButton.setButtonText (label);
            // First time we enter offline state for this slot - re-run
            // resized() so removeButton gets its header-strip bounds.
            // Without this the button is visible at the prior empty
            // layout's zero rectangle and the user can't dismiss the
            // placeholder.
            resized();
        }
        ui.bypassButton.setVisible (false);
        ui.removeButton.setVisible (true);
    }
    else
    {
        ui.displayedName.clear();
        ui.openOrAddButton.setButtonText ("Click to add an insert");
        ui.bypassButton.setVisible (false);
        ui.removeButton.setVisible (false);
    }
}

void AuxLaneComponent::openPickerForSlot (int slotIdx)
{
    // Unified picker - JUCE formats (VST3/AU/LV2) + native CLAP in one list. CLAP
    // rows route to our native host; the rest to JUCE. Effects only (aux is a return).
    const auto cursor = juce::Desktop::getMousePosition();
    juce::Component::SafePointer<AuxLaneComponent> safe (this);
    // Native CLAP route - Linux-only; empty elsewhere so the picker shows no CLAP rows.
    std::function<void (const juce::File&, const juce::String&)> onClap;
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    onClap = [safe, slotIdx] (const juce::File& clapFile, const juce::String& id)
    {
        if (auto* self = safe.getComponent())
            self->loadNativeClapForSlot (slotIdx, clapFile, id);
    };
#endif
    std::function<void (const juce::File&, const juce::String&)> onLv2;
#if DUSKSTUDIO_HAS_NATIVE_LV2
    onLv2 = [safe, slotIdx] (const juce::File& bundleDir, const juce::String& id)
    {
        if (auto* self = safe.getComponent())
            self->loadNativeLv2ForSlot (slotIdx, bundleDir, id);
    };
#endif
    std::function<void (const juce::File&, const juce::String&)> onVst3;
#if DUSKSTUDIO_HAS_NATIVE_VST3
    onVst3 = [safe, slotIdx] (const juce::File& vst3File, const juce::String& id)
    {
        if (auto* self = safe.getComponent())
            self->loadNativeVst3ForSlot (slotIdx, vst3File, id);
    };
#endif
    std::function<void (const juce::String&)> onAu;
#if DUSKSTUDIO_HAS_NATIVE_AU
    onAu = [safe, slotIdx] (const juce::String& componentId)
    {
        if (auto* self = safe.getComponent())
            self->loadNativeAuForSlot (slotIdx, componentId);
    };
#endif
    auto onBuiltin = [safe, slotIdx] (const std::string& unitId)
    {
        if (auto* self = safe.getComponent())
            self->loadBuiltinForSlot (slotIdx, unitId);
    };
    pluginpicker::openPickerMenu (strip.getPluginSlot (slotIdx),
                                    slots[(size_t) slotIdx].openOrAddButton,
                                    [safe, slotIdx]
                                    {
                                        if (auto* self = safe.getComponent())
                                        {
                                            self->strip.insertMode[(size_t) slotIdx]
                                                .store (AuxLaneStrip::kInsertPlugin,
                                                         std::memory_order_release);

                                            // One host per slot: a successful JUCE load evicts any
                                            // native slot - the audio chain checks natives first, so
                                            // a lingering native would shadow the picked plugin.
                                            const bool hadLiveNative =
                                                self->strip.isNativeClapLoaded (slotIdx)
                                                || self->strip.isNativeLv2Loaded (slotIdx)
                                                || self->strip.isNativeVst3Loaded (slotIdx)
                                                || self->strip.isNativeAuLoaded (slotIdx)
                                                || self->strip.isBuiltinLoaded (slotIdx);
                                            if (self->strip.getPluginSlot (slotIdx).isLoaded()
                                                && (hadLiveNative
                                                    || self->strip.nativeInsertRestoreFailed (
                                                        slotIdx)))
                                            {
                                                self->detachClapEditorForSlot (slotIdx);
                                                self->detachLv2EditorForSlot (slotIdx);
                                                self->detachVst3EditorForSlot (slotIdx);
                                                self->detachAuEditorForSlot (slotIdx);
                                                if (hadLiveNative) self->engine.suspendProcessing();
                                                self->strip.unloadNativeClap (slotIdx);
                                                self->strip.unloadNativeLv2 (slotIdx);
                                                self->strip.unloadNativeVst3 (slotIdx);
                                                self->strip.unloadNativeAu (slotIdx);
                                                self->strip.unloadBuiltin (slotIdx);
                                                if (hadLiveNative) self->engine.resumeProcessing();
                                                self->lane.nativeClapPath[(size_t) slotIdx].clear();
                                                self->lane.nativeClapPluginId[(size_t) slotIdx].clear();
                                                self->lane.nativeClapStateBase64[(size_t) slotIdx].clear();
                                                self->lane.nativeLv2Path[(size_t) slotIdx].clear();
                                                self->lane.nativeLv2PluginId[(size_t) slotIdx].clear();
                                                self->lane.nativeLv2StateBase64[(size_t) slotIdx].clear();
                                                self->lane.nativeVst3Path[(size_t) slotIdx].clear();
                                                self->lane.nativeVst3PluginId[(size_t) slotIdx].clear();
                                                self->lane.nativeVst3StateBase64[(size_t) slotIdx].clear();
                                                self->lane.nativeAuIdentifier[(size_t) slotIdx].clear();
                                                self->lane.nativeAuStateBase64[(size_t) slotIdx].clear();
                                                self->lane.builtinUnitId[(size_t) slotIdx].clear();
                                                self->lane.builtinStateBase64[(size_t) slotIdx].clear();
                                            }

                                            self->refreshSlotControls (slotIdx);
                                            self->rebuildSlots();
                                        }
                                    },
                                    pluginpicker::PluginKind::Effects,
                                    cursor,
                                    [safe, slotIdx]
                                    {
                                        if (auto* self = safe.getComponent())
                                            self->openHardwareInsertEditor (slotIdx);
                                    },
                                    /*suppressSecondaryButtons*/ false,
                                    std::move (onClap),
                                    std::move (onLv2),
                                    std::move (onVst3),
                                    {},
                                    std::move (onAu),
                                    std::move (onBuiltin));
}

void AuxLaneComponent::openHardwareInsertEditor (int slotIdx)
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return;

    // Hardware replaces an offline native placeholder. Remove the preserved
    // native reference here so session save cannot revive it behind the new
    // routing and so the failure flag no longer masks the HW controls.
    if (strip.nativeInsertRestoreFailed (slotIdx))
    {
        const bool hadLiveNative = strip.isNativeClapLoaded (slotIdx)
                                || strip.isNativeLv2Loaded (slotIdx)
                                || strip.isNativeVst3Loaded (slotIdx)
                                || strip.isNativeAuLoaded (slotIdx)
                                || strip.isBuiltinLoaded (slotIdx);
        if (hadLiveNative) engine.suspendProcessing();
        detachClapEditorForSlot (slotIdx);
        detachLv2EditorForSlot (slotIdx);
        detachVst3EditorForSlot (slotIdx);
        detachAuEditorForSlot (slotIdx);
        strip.unloadNativeClap (slotIdx);
        strip.unloadNativeLv2 (slotIdx);
        strip.unloadNativeVst3 (slotIdx);
        strip.unloadNativeAu (slotIdx);
        strip.unloadBuiltin (slotIdx);
        if (hadLiveNative) engine.resumeProcessing();
        lane.nativeClapPath[(size_t) slotIdx].clear();
        lane.nativeClapPluginId[(size_t) slotIdx].clear();
        lane.nativeClapStateBase64[(size_t) slotIdx].clear();
        lane.nativeLv2Path[(size_t) slotIdx].clear();
        lane.nativeLv2PluginId[(size_t) slotIdx].clear();
        lane.nativeLv2StateBase64[(size_t) slotIdx].clear();
        lane.nativeVst3Path[(size_t) slotIdx].clear();
        lane.nativeVst3PluginId[(size_t) slotIdx].clear();
        lane.nativeVst3StateBase64[(size_t) slotIdx].clear();
        lane.nativeAuIdentifier[(size_t) slotIdx].clear();
        lane.nativeAuStateBase64[(size_t) slotIdx].clear();
        lane.builtinUnitId[(size_t) slotIdx].clear();
        lane.builtinStateBase64[(size_t) slotIdx].clear();
    }

    // Flip the lane's slot to Hardware mode immediately so the audio
    // thread's crossfade gate (Phase 3) begins ramping in even before
    // the user touches a control inside the editor.
    strip.insertMode[(size_t) slotIdx].store (AuxLaneStrip::kInsertHardware,
                                                std::memory_order_release);
    refreshSlotControls (slotIdx);
    // rebuildSlots will see the flipped mode and call
    // attachHardwareInsertForSlot, mirroring the plugin-editor inline
    // path. No popup modal.
    rebuildSlots();
}

void AuxLaneComponent::unloadSlot (int slotIdx)
{
    // Defer the whole teardown to next message-loop tick. unloadSlot
    // runs from the remove-button's onClick stack; doing the editor
    // destruction (which for OOP/XEmbed plugins tears down child-
    // process IPC + native windows), plugin instance unload, and
    // rebuild synchronously from inside that click handler has been
    // observed to crash on plugins like Multi-Q whose editor destructor
    // posts further messages that race with the in-flight click event.
    // Letting the click handler unwind first puts the teardown on a
    // clean stack.
    juce::Component::SafePointer<AuxLaneComponent> safe (this);
    dusk::callAsync ([safe, slotIdx]
    {
        auto* self = safe.getComponent();
        if (self == nullptr) return;
        self->detachEditorForSlot (slotIdx);
        self->detachHardwareInsertForSlot (slotIdx);
        const bool hadLiveNative = self->strip.isNativeClapLoaded (slotIdx)
                                || self->strip.isNativeLv2Loaded (slotIdx)
                                || self->strip.isNativeVst3Loaded (slotIdx)
                                || self->strip.isNativeAuLoaded (slotIdx)
                                || self->strip.isBuiltinLoaded (slotIdx);
        const bool hadNativeReference = hadLiveNative
                                     || self->strip.nativeInsertRestoreFailed (slotIdx);
        if (hadLiveNative) self->engine.suspendProcessing();
        // Tear the shared native editors down INSIDE the suspended window: their
        // destructors reach into the instance the audio path is reading.
        self->detachClapEditorForSlot (slotIdx);
        self->detachLv2EditorForSlot (slotIdx);
        self->detachVst3EditorForSlot (slotIdx);
        self->detachAuEditorForSlot (slotIdx);
        self->strip.getPluginSlot (slotIdx).unload();
        if (hadNativeReference)
        {
            self->strip.unloadNativeClap (slotIdx);
            self->strip.unloadNativeLv2 (slotIdx);
            self->strip.unloadNativeVst3 (slotIdx);
            self->strip.unloadNativeAu (slotIdx);
            self->strip.unloadBuiltin (slotIdx);
            if (hadLiveNative) self->engine.resumeProcessing();
            self->lane.nativeClapPath[(size_t) slotIdx].clear();
            self->lane.nativeClapPluginId[(size_t) slotIdx].clear();
            self->lane.nativeClapStateBase64[(size_t) slotIdx].clear();
            self->lane.nativeLv2Path[(size_t) slotIdx].clear();
            self->lane.nativeLv2PluginId[(size_t) slotIdx].clear();
            self->lane.nativeLv2StateBase64[(size_t) slotIdx].clear();
            self->lane.nativeVst3Path[(size_t) slotIdx].clear();
            self->lane.nativeVst3PluginId[(size_t) slotIdx].clear();
            self->lane.nativeVst3StateBase64[(size_t) slotIdx].clear();
            self->lane.nativeAuIdentifier[(size_t) slotIdx].clear();
            self->lane.nativeAuStateBase64[(size_t) slotIdx].clear();
            self->lane.builtinUnitId[(size_t) slotIdx].clear();
            self->lane.builtinStateBase64[(size_t) slotIdx].clear();
        }
        // Clear the model's enabled flag so any consumer that polls
        // lane.hardwareInserts[slotIdx].enabled sees a disabled slot
        // after unload - without this the flag could stay true and
        // confuse session save / routing diagnostics.
        self->lane.hardwareInserts[(size_t) slotIdx].enabled.store (
            false, std::memory_order_release);
        // Flip back to Plugin mode so the next picker open lands in the
        // default code path (and the audio thread stops routing through
        // the hardware-insert crossfade).
        self->strip.insertMode[(size_t) slotIdx].store (
            AuxLaneStrip::kInsertPlugin, std::memory_order_release);
        self->refreshSlotControls (slotIdx);
        self->rebuildSlots();
    });
}

void AuxLaneComponent::attachEditorForSlot (int slotIdx)
{
    auto& ui = slots[(size_t) slotIdx];
    if (ui.editor == nullptr) return;
    if (ui.editor->getParentComponent() == this) return;

    // Tag so EmbeddedModal::show can find + hide this plugin editor
    // for the lifetime of any modal. Plugin editors (OOP / XEmbed / GL)
    // sometimes render above JUCE's modal layer and steal click input;
    // setVisible(false) for the modal's duration forces them under.
    ui.editor->getProperties().set (kPluginEditorTag, true);

    addAndMakeVisible (*ui.editor);
    layoutEditorForSlot (slotIdx);

    // LV2 / OOP plugin editors sometimes finalize their preferred size
    // after a few X11 idle pumps - the bounds reported at
    // createEditorIfNeeded() time are stale. Re-layout after a few
    // delays so the inline embed picks up the final geometry.
    scheduleEditorRefits (slotIdx);
}

void AuxLaneComponent::rebuildSlotsForScenario()
{
    rebuildSlots();
}

void AuxLaneComponent::refreshSlotForScenario (int slotIdx)
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return;
    refreshSlotControls (slotIdx);
}

std::string AuxLaneComponent::slotLabelForScenario (int slotIdx) const
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return {};
    return slots[(size_t) slotIdx].openOrAddButton.getButtonText().toStdString();
}

bool AuxLaneComponent::attachEditorForSlotForScenario (int slotIdx)
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return false;
    attachEditorForSlot (slotIdx);
    const auto& ui = slots[(size_t) slotIdx];
    return ui.editor != nullptr && ui.editor->getParentComponent() == this;
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP
bool AuxLaneComponent::loadNativeClapForSlotForScenario (int slotIdx,
                                                         const std::filesystem::path& clapFile,
                                                         const std::string& pluginId)
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return false;
    loadNativeClapForSlot (slotIdx, juce::File (clapFile.u8string()), pluginId);
    return strip.getNativeClapSlot (slotIdx).isLoaded();
}
#endif

bool AuxLaneComponent::loadBuiltinForSlotForScenario (int slotIdx, const std::string& unitId)
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return false;
    loadBuiltinForSlot (slotIdx, unitId);
    return strip.isBuiltinLoaded (slotIdx)
        && strip.getBuiltinSlot (slotIdx).getPluginId() == unitId;
}

std::string AuxLaneComponent::builtinEditorUnitForScenario (int slotIdx) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return {};
    const auto& ui = slots[(size_t) slotIdx];
    const bool live = (ui.builtinEditorHost != nullptr && ui.builtinEditorHost->isOpen())
                   || (ui.builtinWindow != nullptr && ui.builtinWindow->isOpen());
    return live ? ui.builtinViewUnit : std::string();
   #else
    (void) slotIdx;
    return {};
   #endif
}

void AuxLaneComponent::detachEditorForSlot (int slotIdx)
{
    auto& ui = slots[(size_t) slotIdx];
    if (ui.editor == nullptr) return;
    ui.editorModal.closeAndDeleteBodyNow();
    // editor destructor auto-removes from parent, but be explicit so
    // bounds-changed callbacks during teardown can't fire against a
    // half-destructed editor.
    if (auto* parent = ui.editor->getParentComponent()) parent->removeChildComponent (ui.editor.get());
    ui.editor.reset();
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP
void AuxLaneComponent::loadNativeClapForSlot (int slotIdx, const juce::File& clapFile,
                                              const juce::String& pluginId)
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return;

    // A slot hosts exactly one thing - drop any JUCE plugin / hardware / native-CLAP
    // editor first. The native editor shares the slot's ClapInstance, so it MUST be
    // detached before loadNativeClap destroys that instance - otherwise the stale
    // editor's destructor (in the later rebuildSlots) calls gui->destroy on a freed
    // plugin (use-after-free).
    detachEditorForSlot (slotIdx);
    detachHardwareInsertForSlot (slotIdx);
    detachClapEditorForSlot (slotIdx);
    detachLv2EditorForSlot (slotIdx);
    detachVst3EditorForSlot (slotIdx);
    detachAuEditorForSlot (slotIdx);

    // NativeClapSlot::load is NOT RT-safe (it tears down + rebuilds the instance),
    // so fence the audio thread with the engine process gate around the swap.
    std::string err;
    bool ok = false;
    engine.suspendProcessing();
    strip.getPluginSlot (slotIdx).unload();   // ensure no JUCE plugin lingers
    ok = strip.loadNativeClap (slotIdx, clapFile, err, pluginId);
    if (ok)
        strip.insertMode[(size_t) slotIdx].store (AuxLaneStrip::kInsertPlugin,
                                                   std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[aux clap] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load CLAP plugin",
                       clapFile.getFileNameWithoutExtension() + ":\n" + err);
        // Slot is empty now - drop any persisted refs (incl. a previous plugin's state
        // blob) so a save doesn't carry a stale path/state for a slot the user sees empty.
        lane.nativeClapPath[(size_t) slotIdx].clear();
        lane.nativeClapPluginId[(size_t) slotIdx].clear();
        lane.nativeClapStateBase64[(size_t) slotIdx].clear();
        lane.nativeAuIdentifier[(size_t) slotIdx].clear();
        lane.nativeAuStateBase64[(size_t) slotIdx].clear();
        return;
    }
    lane.nativeClapPath[(size_t) slotIdx]     = clapFile.getFullPathName();
    lane.nativeClapPluginId[(size_t) slotIdx] = strip.getNativeClapSlot (slotIdx).getPluginId();
    // Fresh plugin: don't inherit the previous slot occupant's state blob. The next
    // save re-captures this plugin's real state.
    lane.nativeClapStateBase64[(size_t) slotIdx].clear();
    // The load evicted the other native hosts in this slot - drop their refs too.
    lane.nativeLv2Path[(size_t) slotIdx].clear();
    lane.nativeLv2PluginId[(size_t) slotIdx].clear();
    lane.nativeLv2StateBase64[(size_t) slotIdx].clear();
    lane.nativeVst3Path[(size_t) slotIdx].clear();
    lane.nativeVst3PluginId[(size_t) slotIdx].clear();
    lane.nativeVst3StateBase64[(size_t) slotIdx].clear();
    lane.nativeAuIdentifier[(size_t) slotIdx].clear();
    lane.nativeAuStateBase64[(size_t) slotIdx].clear();
    refreshSlotControls (slotIdx);
    rebuildSlots();
}
#endif // DUSKSTUDIO_HAS_NATIVE_CLAP

#if DUSKSTUDIO_HAS_NATIVE_LV2
void AuxLaneComponent::loadNativeLv2ForSlot (int slotIdx, const juce::File& bundleDir,
                                             const juce::String& pluginId)
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return;

    // A slot hosts exactly one thing - drop any editor first (the CLAP editor
    // references an instance the load below evicts). Mirrors loadNativeClapForSlot.
    detachEditorForSlot (slotIdx);
    detachHardwareInsertForSlot (slotIdx);
    detachClapEditorForSlot (slotIdx);
    detachLv2EditorForSlot (slotIdx);
    detachVst3EditorForSlot (slotIdx);
    detachAuEditorForSlot (slotIdx);

    // NativeLv2Slot::load is NOT RT-safe; fence the audio thread around the swap.
    // loadNativeLv2 itself evicts the CLAP + JUCE occupants.
    std::string err;
    bool ok = false;
    engine.suspendProcessing();
    ok = strip.loadNativeLv2 (slotIdx, bundleDir, err, pluginId);
    if (ok)
        strip.insertMode[(size_t) slotIdx].store (AuxLaneStrip::kInsertPlugin,
                                                   std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[aux lv2] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load LV2 plugin",
                       bundleDir.getFileNameWithoutExtension() + ":\n" + juce::String (err));
        lane.nativeLv2Path[(size_t) slotIdx].clear();
        lane.nativeLv2PluginId[(size_t) slotIdx].clear();
        lane.nativeLv2StateBase64[(size_t) slotIdx].clear();
        lane.nativeAuIdentifier[(size_t) slotIdx].clear();
        lane.nativeAuStateBase64[(size_t) slotIdx].clear();
        return;
    }
    lane.nativeLv2Path[(size_t) slotIdx]     = bundleDir.getFullPathName();
    lane.nativeLv2PluginId[(size_t) slotIdx] = strip.getNativeLv2Slot (slotIdx).getPluginId();
    lane.nativeLv2StateBase64[(size_t) slotIdx].clear();
    lane.nativeClapPath[(size_t) slotIdx].clear();
    lane.nativeClapPluginId[(size_t) slotIdx].clear();
    lane.nativeClapStateBase64[(size_t) slotIdx].clear();
    lane.nativeVst3Path[(size_t) slotIdx].clear();
    lane.nativeVst3PluginId[(size_t) slotIdx].clear();
    lane.nativeVst3StateBase64[(size_t) slotIdx].clear();
    lane.nativeAuIdentifier[(size_t) slotIdx].clear();
    lane.nativeAuStateBase64[(size_t) slotIdx].clear();
    refreshSlotControls (slotIdx);
    rebuildSlots();
}
#endif // DUSKSTUDIO_HAS_NATIVE_LV2

#if DUSKSTUDIO_HAS_NATIVE_VST3
void AuxLaneComponent::loadNativeVst3ForSlot (int slotIdx, const juce::File& vst3File,
                                              const juce::String& pluginId)
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return;

    // A slot hosts exactly one thing - drop any editor first (an open native editor
    // references an instance the load below evicts). Mirrors loadNativeClapForSlot.
    detachEditorForSlot (slotIdx);
    detachHardwareInsertForSlot (slotIdx);
    detachClapEditorForSlot (slotIdx);
    detachLv2EditorForSlot (slotIdx);
    detachVst3EditorForSlot (slotIdx);
    detachAuEditorForSlot (slotIdx);

    // NativeVst3Slot::load is NOT RT-safe; fence the audio thread around the swap.
    // loadNativeVst3 itself evicts the CLAP + LV2 + JUCE occupants.
    std::string err;
    bool ok = false;
    engine.suspendProcessing();
    ok = strip.loadNativeVst3 (slotIdx, vst3File, err, pluginId);
    if (ok)
        strip.insertMode[(size_t) slotIdx].store (AuxLaneStrip::kInsertPlugin,
                                                   std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[aux vst3] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load VST3 plugin",
                       vst3File.getFileNameWithoutExtension() + ":\n" + juce::String (err));
        lane.nativeVst3Path[(size_t) slotIdx].clear();
        lane.nativeVst3PluginId[(size_t) slotIdx].clear();
        lane.nativeVst3StateBase64[(size_t) slotIdx].clear();
        lane.nativeAuIdentifier[(size_t) slotIdx].clear();
        lane.nativeAuStateBase64[(size_t) slotIdx].clear();
        return;
    }
    lane.nativeVst3Path[(size_t) slotIdx]     = vst3File.getFullPathName();
    lane.nativeVst3PluginId[(size_t) slotIdx] = strip.getNativeVst3Slot (slotIdx).getPluginId();
    lane.nativeVst3StateBase64[(size_t) slotIdx].clear();
    lane.nativeClapPath[(size_t) slotIdx].clear();
    lane.nativeClapPluginId[(size_t) slotIdx].clear();
    lane.nativeClapStateBase64[(size_t) slotIdx].clear();
    lane.nativeLv2Path[(size_t) slotIdx].clear();
    lane.nativeLv2PluginId[(size_t) slotIdx].clear();
    lane.nativeLv2StateBase64[(size_t) slotIdx].clear();
    lane.nativeAuIdentifier[(size_t) slotIdx].clear();
    lane.nativeAuStateBase64[(size_t) slotIdx].clear();
    refreshSlotControls (slotIdx);
    rebuildSlots();
}
#endif // DUSKSTUDIO_HAS_NATIVE_VST3

#if DUSKSTUDIO_HAS_NATIVE_AU
void AuxLaneComponent::loadNativeAuForSlot (int slotIdx, const juce::String& componentId)
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return;

    detachEditorForSlot (slotIdx);
    detachHardwareInsertForSlot (slotIdx);
    detachClapEditorForSlot (slotIdx);
    detachLv2EditorForSlot (slotIdx);
    detachVst3EditorForSlot (slotIdx);
    detachAuEditorForSlot (slotIdx);

    std::string err;
    engine.suspendProcessing();
    const bool ok = strip.loadNativeAu (slotIdx, componentId, err);
    if (ok)
        strip.insertMode[(size_t) slotIdx].store (AuxLaneStrip::kInsertPlugin,
                                                  std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[aux au] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load Audio Unit", componentId + ":\n" + juce::String (err));
        lane.pluginDescriptor[(size_t) slotIdx].reset();
        lane.pluginLegacyDescriptionXml[(size_t) slotIdx].clear();
        lane.pluginStateBase64[(size_t) slotIdx].clear();
        lane.nativeAuIdentifier[(size_t) slotIdx].clear();
        lane.nativeAuStateBase64[(size_t) slotIdx].clear();
        lane.nativeClapPath[(size_t) slotIdx].clear();
        lane.nativeClapPluginId[(size_t) slotIdx].clear();
        lane.nativeClapStateBase64[(size_t) slotIdx].clear();
        lane.nativeLv2Path[(size_t) slotIdx].clear();
        lane.nativeLv2PluginId[(size_t) slotIdx].clear();
        lane.nativeLv2StateBase64[(size_t) slotIdx].clear();
        lane.nativeVst3Path[(size_t) slotIdx].clear();
        lane.nativeVst3PluginId[(size_t) slotIdx].clear();
        lane.nativeVst3StateBase64[(size_t) slotIdx].clear();
        refreshSlotControls (slotIdx);
        rebuildSlots();
        return;
    }

    lane.nativeAuIdentifier[(size_t) slotIdx] = juce::String::fromUTF8 (
        strip.getNativeAuSlot (slotIdx).getPluginId().c_str());
    lane.nativeAuStateBase64[(size_t) slotIdx].clear();
    lane.nativeClapPath[(size_t) slotIdx].clear();
    lane.nativeClapPluginId[(size_t) slotIdx].clear();
    lane.nativeClapStateBase64[(size_t) slotIdx].clear();
    lane.nativeLv2Path[(size_t) slotIdx].clear();
    lane.nativeLv2PluginId[(size_t) slotIdx].clear();
    lane.nativeLv2StateBase64[(size_t) slotIdx].clear();
    lane.nativeVst3Path[(size_t) slotIdx].clear();
    lane.nativeVst3PluginId[(size_t) slotIdx].clear();
    lane.nativeVst3StateBase64[(size_t) slotIdx].clear();
    lane.pluginDescriptor[(size_t) slotIdx].reset();
    lane.pluginLegacyDescriptionXml[(size_t) slotIdx].clear();
    lane.pluginStateBase64[(size_t) slotIdx].clear();
    refreshSlotControls (slotIdx);
    rebuildSlots();
}
#endif // DUSKSTUDIO_HAS_NATIVE_AU

void AuxLaneComponent::loadBuiltinForSlot (int slotIdx, const std::string& unitId)
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return;

    detachEditorForSlot (slotIdx);
    detachHardwareInsertForSlot (slotIdx);
    detachClapEditorForSlot (slotIdx);
    detachLv2EditorForSlot (slotIdx);
    detachVst3EditorForSlot (slotIdx);
    detachAuEditorForSlot (slotIdx);

    std::string err;
    engine.suspendProcessing();
    const bool ok = strip.loadBuiltin (slotIdx, unitId, err);
    if (ok)
        strip.insertMode[(size_t) slotIdx].store (AuxLaneStrip::kInsertPlugin,
                                                  std::memory_order_release);
    engine.resumeProcessing();

    // loadBuiltin evicts every other host on the slot before it can fail, so
    // clear all of them either way (matches loadNativeAuForSlot).
    lane.pluginDescriptor[(size_t) slotIdx].reset();
    lane.pluginLegacyDescriptionXml[(size_t) slotIdx].clear();
    lane.pluginStateBase64[(size_t) slotIdx].clear();
    lane.nativeClapPath[(size_t) slotIdx].clear();
    lane.nativeClapPluginId[(size_t) slotIdx].clear();
    lane.nativeClapStateBase64[(size_t) slotIdx].clear();
    lane.nativeLv2Path[(size_t) slotIdx].clear();
    lane.nativeLv2PluginId[(size_t) slotIdx].clear();
    lane.nativeLv2StateBase64[(size_t) slotIdx].clear();
    lane.nativeVst3Path[(size_t) slotIdx].clear();
    lane.nativeVst3PluginId[(size_t) slotIdx].clear();
    lane.nativeVst3StateBase64[(size_t) slotIdx].clear();
    lane.nativeAuIdentifier[(size_t) slotIdx].clear();
    lane.nativeAuStateBase64[(size_t) slotIdx].clear();
    lane.builtinUnitId[(size_t) slotIdx].clear();
    lane.builtinStateBase64[(size_t) slotIdx].clear();

    if (! ok)
    {
        std::fprintf (stderr, "[aux builtin] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load built-in unit", unitId + ":\n" + err);
        refreshSlotControls (slotIdx);
        rebuildSlots();
        return;
    }

    lane.builtinUnitId[(size_t) slotIdx] = strip.getBuiltinSlot (slotIdx).getPluginId();
    refreshSlotControls (slotIdx);
    rebuildSlots();
}

void AuxLaneComponent::scheduleBuiltinViewSync()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (builtinSyncPending)
        return;
    builtinSyncPending = true;
    juce::Component::SafePointer<AuxLaneComponent> safe (this);
    dusk::callAsync ([safe]
    {
        if (auto* self = safe.getComponent())
        {
            self->builtinSyncPending = false;
            self->applyBuiltinViewSync();
        }
    });
   #endif
}

bool AuxLaneComponent::builtinViewNeedsSync (int slotIdx) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    const auto& ui = slots[(size_t) slotIdx];
    const bool shown = showsBuiltinView (strip, slotIdx);
    const bool live = (ui.builtinWindow != nullptr && ui.builtinWindow->isOpen())
                   || (ui.builtinEditorHost != nullptr && ui.builtinEditorHost->isOpen());
    if (live)
        return ! shown || strip.getBuiltinSlot (slotIdx).getPluginId() != ui.builtinViewUnit;
    // A unit whose view failed to open is not retried on every tick; the next lane
    // event or a different unit tries again.
    return shown && strip.getBuiltinSlot (slotIdx).getPluginId() != ui.builtinViewUnit
        && isShowing() && ui.builtinProxy.isVisible();
   #else
    (void) slotIdx;
    return false;
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
imgui::DafEditorHost::Geometry AuxLaneComponent::builtinEditorGeometry (int slotIdx) const
{
    auto* const topLevel = getTopLevelComponent();
    if (topLevel == nullptr)
        return {};

    const auto& ui = slots[(size_t) slotIdx];
    const auto& slot = strip.getBuiltinSlot (slotIdx);
    const int designWidth = (int) slot.pluginEditorWidth();
    const int designHeight = (int) slot.pluginEditorHeight();
    const auto area = topLevel->getLocalArea (this, ui.builtinProxy.getBounds());
    if (designWidth < 2 || designHeight < 2 || area.getWidth() < 2 || area.getHeight() < 2)
        return {};

    // The editor keeps its own size and aspect, centred in the lane's editor area
    // and scaled down when the lane is smaller than it.
    const double fit = std::min (1.0, std::min ((double) area.getWidth() / designWidth,
                                                (double) area.getHeight() / designHeight));
    const auto logical = area.withSizeKeepingCentre (
        (int) std::lround (designWidth * fit), (int) std::lround (designHeight * fit));
    auto geometry = embedscale::childGeometryFor (*topLevel, logical);
    geometry.scale *= fit;
    return { geometry.x, geometry.y, geometry.width, geometry.height, geometry.scale };
}

void AuxLaneComponent::openBuiltinEditorHostForSlot (int slotIdx, std::uintptr_t parentHandle,
                                                     const std::string& unitId)
{
    auto& ui = slots[(size_t) slotIdx];
    // A slot holds one or the other, never both: the unit that was here before may
    // have been drawn from its parameter table.
    ui.builtinWindow.reset();
    // The registration below belongs to the editor this builds; whatever the
    // previous one left is spent.
    ui.builtinEditorRelease.reset();
    auto& host = ui.builtinEditorHost;
    host = std::make_unique<imgui::DafEditorHost> (
        "aux-plugin-editor", "The unit's editor",
        imgui::firstFrameMarkerPath ("aux-plugin-editor"));

    // The lane owns the host and outlives it, and the slot is the strip's, so the
    // wiring reaches both rather than capturing either.
    imgui::DafEditorHost::Unit unit;
    unit.createEditor = [this, slotIdx] (std::uintptr_t parent, std::uint32_t width,
                                         std::uint32_t height, double scale,
                                         builtin::DafEditorCallbacks callbacks,
                                         std::string& error)
    {
        return strip.getBuiltinSlot (slotIdx).createPluginEditor (
            parent, width, height, scale, std::move (callbacks), error);
    };
    unit.paramCount = [this, slotIdx]
        { return strip.getBuiltinSlot (slotIdx).paramCount(); };
    unit.paramValue = [this, slotIdx] (int index)
        { return strip.getBuiltinSlot (slotIdx).getParamValue (index); };
    unit.setParam = [this, slotIdx] (int index, float value)
        { strip.getBuiltinSlot (slotIdx).setParamValue (index, value); };
    unit.noteTouched = [this, slotIdx] (int index)
        { strip.getBuiltinSlot (slotIdx).noteParamTouched (index); };
    host->setUnit (std::move (unit));

    // The host is torn down before the state these reach into, and it drops them
    // before that teardown, so they may hold the lane.
    imgui::DafEditorHost::Callbacks callbacks;
    callbacks.closed = [this, slotIdx]
    {
        auto& slotUi = slots[(size_t) slotIdx];
        // A close the graphics driver forced keeps its unit, so the timer does not
        // reopen into the same failure every few ticks; the next lane event does.
        if (std::exchange (slotUi.builtinCloseRequested, false))
            slotUi.builtinViewUnit.clear();
        else
            slotUi.builtinViewFailure = "The unit's editor closed after a graphics error.";
        repaint();
        scheduleBuiltinViewSync();
    };
    // A click into the editor takes the keyboard with it, so the shell takes it
    // back at the end of every gesture and the transport keys keep working.
    callbacks.gestureEnded = []
    {
        if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
            target->grabKeyboardFocus();
    };
    callbacks.geometry = [this, slotIdx] { return builtinEditorGeometry (slotIdx); };
    host->setCallbacks (std::move (callbacks));

    ui.builtinViewUnit = unitId;
    ui.builtinViewParent = parentHandle;
    if (host->open (parentHandle, builtinEditorGeometry (slotIdx)))
    {
        // The editor dereferences the unit's DSP on every pump, so the slot is
        // told how to end it before it frees that DSP - on this slot's remove,
        // on a replacement, and on whatever a later caller invents. The lane
        // owns the only reference to that teardown, so nothing reaches the lane
        // through it once the lane has gone.
        ui.builtinEditorRelease = std::make_shared<std::function<void()>> (
            [this, slotIdx] { dropBuiltinEditorForSlot (slotIdx); });
        strip.getBuiltinSlot (slotIdx).setInstanceReleaseHook (ui.builtinEditorRelease);

        if (! ui.builtinViewFailure.empty())
        {
            ui.builtinViewFailure.clear();
            repaint();
        }
        return;
    }

    ui.builtinViewFailure = host->lastOpenFailure();
    std::fprintf (stderr, "[aux builtin] %s\n", ui.builtinViewFailure.c_str());
    host.reset();
    repaint();
}

void AuxLaneComponent::dropBuiltinEditorForSlot (int slotIdx)
{
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins) return;
    auto& ui = slots[(size_t) slotIdx];
    ui.builtinEditorRelease.reset();
    if (ui.builtinEditorHost == nullptr) return;

    ui.builtinEditorHost->shutdown();
    ui.builtinEditorHost.reset();
    // The view is gone rather than closing, so the unit it was built for is no
    // longer what the lane is showing; a replacement opens its own.
    ui.builtinViewUnit.clear();
    ui.builtinCloseRequested = false;
    repaint();
    // Whatever takes the slot next - including the same unit again - gets its
    // view from the next sync rather than from the host that just went.
    scheduleBuiltinViewSync();
}
#endif

void AuxLaneComponent::applyBuiltinViewSync()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* const topLevel = getTopLevelComponent();
    const auto parentHandle = topLevel != nullptr ? embedscale::nativeParentHandle (*topLevel) : 0;

    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
    {
        auto& ui = slots[(size_t) i];
        const bool shown = showsBuiltinView (strip, i);
        const std::string unit = shown ? strip.getBuiltinSlot (i).getPluginId() : std::string();
        const bool wanted = shown && parentHandle != 0 && isShowing()
                         && ui.builtinProxy.isVisible() && ! ui.builtinProxy.getBounds().isEmpty();

        if (! shown && ! ui.builtinViewFailure.empty())
        {
            ui.builtinViewFailure.clear();
            repaint();
        }

        auto& host = ui.builtinEditorHost;
        if (host != nullptr && host->isOpen())
        {
            // The plug-in's own editor, built for one unit in one native parent,
            // exactly as the panel window below is.
            if (! wanted || unit != ui.builtinViewUnit || parentHandle != ui.builtinViewParent)
            {
                ui.builtinCloseRequested = true;
                host->close();
            }
            else
                host->setGeometry (builtinEditorGeometry (i));
            continue;
        }

        auto& window = ui.builtinWindow;
        if (window != nullptr && window->isOpen())
        {
            // A view is built for one unit and embedded in one native parent; a close
            // takes two pump ticks, and its closed callback runs this again after.
            if (! wanted || unit != ui.builtinViewUnit || parentHandle != ui.builtinViewParent)
            {
                ui.builtinCloseRequested = true;
                window->close();
            }
            else
                window->setGeometry (builtinViewGeometry (*this, ui.builtinProxy));
            continue;
        }
        if (! wanted)
            continue;

        // A unit that is one of Dusk's own plug-ins shows the plug-in's editor.
        if (strip.getBuiltinSlot (i).hasPluginEditor())
        {
            openBuiltinEditorHostForSlot (i, parentHandle, unit);
            continue;
        }

        ui.builtinEditorRelease.reset();
        ui.builtinEditorHost.reset();
        window = std::make_unique<imgui::DuskPanelWindow> (
            "dusk-studio-aux-builtin", "aux-builtin", "Built-in unit controls");
        window->setTakesKeyboardOnOpen (false);

        imgui::DuskPanelWindow::Callbacks callbacks;
        callbacks.shortcut = [] (imgui::ShellShortcut shortcut)
        {
            return dispatchShellShortcut (shortcut);
        };
        // The window is torn down first in the destructor, and none of its callbacks
        // run during that teardown, so they may hold the lane itself.
        callbacks.closed = [this, i]
        {
            auto& slotUi = slots[(size_t) i];
            // A close the graphics driver forced keeps its unit, so the timer does not
            // reopen into the same failure every few ticks; the next lane event does.
            if (std::exchange (slotUi.builtinCloseRequested, false))
                slotUi.builtinViewUnit.clear();
            else
                slotUi.builtinViewFailure = "Built-in unit controls closed after a graphics error.";
            repaint();
            scheduleBuiltinViewSync();
        };
        callbacks.geometry = [this, i]
        {
            return builtinViewGeometry (*this, slots[(size_t) i].builtinProxy);
        };
        window->setCallbacks (std::move (callbacks));

        auto& slot = strip.getBuiltinSlot (i);
        window->setView (imgui::makeBuiltinLaneView (
            slot, [&slot] (int paramIndex) { slot.noteParamTouched (paramIndex); }));

        ui.builtinViewUnit = unit;
        ui.builtinViewParent = parentHandle;
        if (window->open (parentHandle, builtinViewGeometry (*this, ui.builtinProxy)))
        {
            if (! ui.builtinViewFailure.empty())
            {
                ui.builtinViewFailure.clear();
                repaint();
            }
            continue;
        }
        ui.builtinViewFailure = window->lastOpenFailure();
        std::fprintf (stderr, "[aux builtin] %s\n", ui.builtinViewFailure.c_str());
        window.reset();
        repaint();
    }
   #endif
}

void AuxLaneComponent::detachClapEditorForSlot (int slotIdx)
{
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    auto& ui = slots[(size_t) slotIdx];
    if (ui.clapEditor == nullptr) return;
    ui.editorModal.closeAndDeleteBodyNow();
    if (auto* parent = ui.clapEditor->getParentComponent()) parent->removeChildComponent (ui.clapEditor.get());
    ui.clapEditor.reset();
#else
    (void) slotIdx;
#endif
}

void AuxLaneComponent::detachLv2EditorForSlot (int slotIdx)
{
#if DUSKSTUDIO_HAS_NATIVE_LV2
    auto& ui = slots[(size_t) slotIdx];
    if (ui.lv2Editor == nullptr) return;
    ui.editorModal.closeAndDeleteBodyNow();
    if (auto* parent = ui.lv2Editor->getParentComponent()) parent->removeChildComponent (ui.lv2Editor.get());
    ui.lv2Editor.reset();
#else
    (void) slotIdx;
#endif
}

void AuxLaneComponent::detachVst3EditorForSlot (int slotIdx)
{
#if DUSKSTUDIO_HAS_NATIVE_VST3
    auto& ui = slots[(size_t) slotIdx];
    if (ui.vst3Editor == nullptr) return;
    ui.editorModal.closeAndDeleteBodyNow();
    if (auto* parent = ui.vst3Editor->getParentComponent()) parent->removeChildComponent (ui.vst3Editor.get());
    ui.vst3Editor.reset();
#else
    (void) slotIdx;
#endif
}

void AuxLaneComponent::detachAuEditorForSlot (int slotIdx)
{
#if DUSKSTUDIO_HAS_NATIVE_AU
    auto& ui = slots[(size_t) slotIdx];
    if (ui.auEditor == nullptr) return;
    removeChildComponent (ui.auEditor.get());
    ui.auEditor.reset();
#else
    (void) slotIdx;
#endif
}

void AuxLaneComponent::syncNativeEditorOwnersForSlot (int slotIdx)
{
    [[maybe_unused]] auto& ui = slots[(size_t) slotIdx];
    [[maybe_unused]] auto detach = [&ui] (auto& body)
    {
        if (ui.editorModal.getBody() == &body) ui.editorModal.closeAndDeleteBodyNow();
        if (auto* parent = body.getParentComponent()) parent->removeChildComponent (&body);
    };
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    syncNativeEditorOwner (ui.clapEditor, detach);
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    syncNativeEditorOwner (ui.lv2Editor, detach);
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    syncNativeEditorOwner (ui.vst3Editor, detach);
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    syncNativeEditorOwner (ui.auEditor, detach);
#endif
}

void AuxLaneComponent::dropAllNativeEditors (NativeEditorTeardown teardown)
{
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
    {
        if (auto& ed = slots[(size_t) i].clapEditor; ed != nullptr)
        {
            // Only an exiting process leaks the GUI (u-he hangs in gui->destroy).
            if (teardown == NativeEditorTeardown::LeakForExit)          ed->leakForShutdown();
            else if (teardown == NativeEditorTeardown::AbandonInstance) ed->abandonInstance();
        }
        detachClapEditorForSlot (i);
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
    {
        if (auto& ed = slots[(size_t) i].lv2Editor; ed != nullptr)
        {
            if (teardown == NativeEditorTeardown::LeakForExit)          ed->leakForShutdown();
            else if (teardown == NativeEditorTeardown::AbandonInstance) ed->abandonInstance();
        }
        detachLv2EditorForSlot (i);
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
    {
        // In-process C++ teardown - no leak path needed.
        if (auto& ed = slots[(size_t) i].vst3Editor;
            ed != nullptr && teardown == NativeEditorTeardown::AbandonInstance)
            ed->abandonInstance();
        detachVst3EditorForSlot (i);
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
    {
        if (auto& ed = slots[(size_t) i].auEditor;
            ed != nullptr && teardown == NativeEditorTeardown::AbandonInstance)
            ed->abandonInstance();
        detachAuEditorForSlot (i);
    }
#endif
}

void AuxLaneComponent::hideEditorsKeepingAlive()
{
    // Lane went off-screen (tab switch). Keep the already-realised plugin
    // editor + its hosted GUI resident and just hide it - setVisible(false)
    // unmaps the embedded X11 window, so nothing lingers on-screen, but the
    // next show is a cheap remap rather than a rebuild. Genuine teardown
    // (unload / HW-mode switch / stale instance) still goes through
    // detachEditorForSlot in rebuildSlots.
    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
    {
        auto& ui = slots[(size_t) i];
        ui.editorModal.close();
        // A native child does not hide with the lane; the panel is cheap to build again.
        detachHardwareInsertForSlot (i);
        if (ui.editor == nullptr) continue;
        // If the slot's live instance no longer matches this editor (the plugin
        // was unloaded or swapped while the lane was hidden - e.g. a session
        // load), keeping the invisible editor would let it outlive its
        // processor. Tear it down instead, mirroring rebuildSlots' stale check.
        auto* instance = strip.getPluginSlot (i).getInstance();
        if (instance == nullptr || ui.editor->getAudioProcessor() != instance)
            detachEditorForSlot (i);
        else
            ui.editor->setVisible (false);
    }
    scheduleBuiltinViewSync();
}

void AuxLaneComponent::attachHardwareInsertForSlot (int slotIdx)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto& ui = slots[(size_t) slotIdx];
    // A body whose child is not up - built while the lane was hidden, or closed by a
    // graphics failure - is built again rather than reopened.
    if (ui.hwInsertBody != nullptr && ui.hwInsertBody->nativeWindow() != nullptr) return;
    detachHardwareInsertForSlot (slotIdx);

    auto& devices = engine.getDeviceManager();
    auto controller = std::make_shared<hwinsert::Controller> (
        lane.hardwareInserts[(size_t) slotIdx], [&devices] { return hwinsert::channelsOf (devices); }, false);
    controller->follow (devices);
    // The lane owns the only strong reference to the panel, so the panel calls these
    // only while the lane is whole.
    imgui::HardwareInsertPanel::Host host;
    host.dropList = [this, slotIdx] (dusk::MenuModel menu, int x, int boxTop, int boxBottom,
                                     std::function<void (int)> picked)
    {
        if (auto* body = slots[(size_t) slotIdx].hwInsertBody.get())
            body->dropList (std::move (menu), x, boxTop, boxBottom, std::move (picked));
    };
    host.closeList = [] { dismissContextMenu(); };
    ui.hwInsertPanel = imgui::HardwareInsertPanel::create (std::move (controller), false, std::move (host));

    NativeDialogBody::Spec spec;
    spec.className = "dusk-studio-aux-hardware-insert";
    spec.logTag = "aux-hardware-insert";
    spec.title = "Hardware insert";
    spec.inlinePanel = true;
    ui.hwInsertBody = std::make_unique<NativeDialogBody> (std::move (spec), ui.hwInsertPanel->makeView());
    ui.hwInsertPanel->attachAccessibility (ui.hwInsertBody->accessibility());
    addAndMakeVisible (*ui.hwInsertBody);
    layoutEditorForSlot (slotIdx);
    ui.hwInsertBody->presentSoon();
   #else
    (void) slotIdx;
   #endif
}

std::vector<int> AuxLaneComponent::hardwareInsertPointForScenario (int slotIdx, const std::string& control) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (slotIdx < 0 || slotIdx >= AuxLaneParams::kMaxLanePlugins)
        return {};
    const auto& ui = slots[(size_t) slotIdx];
    auto* top = getTopLevelComponent();
    auto* body = ui.hwInsertBody.get();
    if (top == nullptr || ui.hwInsertPanel == nullptr || body == nullptr || ! body->isShowing()
        || body->nativeWindow() == nullptr)
        return {};
    const auto split = control.find ('@');
    const double across = split == std::string::npos ? 0.5 : std::clamp (std::atof (control.c_str() + split + 1), 0.0, 1.0);
    const auto laid = ui.hwInsertPanel->layout();
    const auto named = hwinsert::controlNamed (control.substr (0, split));
    const auto target = named.has_value() ? laid.area (*named) : std::nullopt;
    if (! target.has_value())
        return {};
    const auto at = top->getLocalPoint (body, body->getLocalBounds().getTopLeft()
                                                  .translated (target->x + (int) std::lround (target->width * across),
                                                               target->y + target->height / 2));
    return { at.x, at.y };
   #else
    (void) slotIdx;
    (void) control;
    return {};
   #endif
}

void AuxLaneComponent::detachHardwareInsertForSlot (int slotIdx)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto& ui = slots[(size_t) slotIdx];
    if (ui.hwInsertPanel != nullptr && ui.hwInsertPanel->listOpen().has_value())
        dismissContextMenu();
    ui.hwInsertPanel.reset();
    if (ui.hwInsertBody == nullptr) return;
    removeChildComponent (ui.hwInsertBody.get());
    ui.hwInsertBody.reset();
   #else
    (void) slotIdx;
   #endif
}

void AuxLaneComponent::layoutEditorForSlot (int slotIdx)
{
    auto& ui = slots[(size_t) slotIdx];

   #if DUSKSTUDIO_HAS_NATIVE_UI
    // A built-in unit's view fills the area under the slot header rather than
    // centring at a preferred size.
    {
        auto area = getCenterArea();
        area.removeFromTop (kSlotHeaderH + 4);
        if (! showsBuiltinView (strip, slotIdx))
            area.setSize (0, 0);
        if (ui.builtinProxy.getBounds() != area)
        {
            ui.builtinProxy.setBounds (area);
            scheduleBuiltinViewSync();
        }
    }
   #endif

    // Plugin editor and hardware-insert editor share the same center
    // area below the slot header; only one is ever attached at a time.
    juce::Component* body = nullptr;
    if (ui.editor != nullptr && ui.editor->getParentComponent() == this)
        body = ui.editor.get();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    else if (ui.clapEditor != nullptr && ui.clapEditor->getParentComponent() == this)
        body = ui.clapEditor.get();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    else if (ui.lv2Editor != nullptr && ui.lv2Editor->getParentComponent() == this)
        body = ui.lv2Editor.get();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    else if (ui.vst3Editor != nullptr && ui.vst3Editor->getParentComponent() == this)
        body = ui.vst3Editor.get();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    else if (ui.auEditor != nullptr && ui.auEditor->getParentComponent() == this)
        body = ui.auEditor.get();
#endif
#if DUSKSTUDIO_HAS_NATIVE_UI
    else if (ui.hwInsertBody != nullptr && ui.hwInsertBody->getParentComponent() == this)
        body = ui.hwInsertBody.get();
#endif
    if (body == nullptr) return;

    auto center = getCenterArea();
    auto& slot = strip.getPluginSlot (slotIdx);
    const int mode = strip.insertMode[(size_t) slotIdx].load (std::memory_order_relaxed);
    if (slot.isLoaded() || slot.isOffline() || mode == AuxLaneStrip::kInsertHardware
        || strip.isNativeClapLoaded (slotIdx) || strip.isNativeLv2Loaded (slotIdx)
        || strip.isNativeVst3Loaded (slotIdx) || strip.isNativeAuLoaded (slotIdx)
        || strip.isBuiltinLoaded (slotIdx))
        center.removeFromTop (kSlotHeaderH + 4);

    if (center.isEmpty()) return;

    const int prefW = body->getWidth();
    const int prefH = body->getHeight();
    if (prefW <= 0 || prefH <= 0) return;

    const int w = std::min (prefW, center.getWidth());
    const int h = std::min (prefH, center.getHeight());
    const int x = center.getX() + (center.getWidth()  - w) / 2;
    const int y = center.getY() + (center.getHeight() - h) / 2;
    body->setBounds (x, y, w, h);
}

void AuxLaneComponent::scheduleEditorRefits (int slotIdx)
{
    for (int delayMs : { 100, 350, 800 })
    {
        juce::Component::SafePointer<AuxLaneComponent> safe (this);
        dusk::Timer::callAfterDelay (delayMs, [safe, slotIdx]
        {
            if (auto* self = safe.getComponent())
                self->layoutEditorForSlot (slotIdx);
        });
    }
}

juce::Rectangle<int> AuxLaneComponent::getStripArea() const noexcept
{
    auto area = getLocalBounds().reduced (6);
    return area.removeFromLeft (kStripWidth);
}

juce::Rectangle<int> AuxLaneComponent::getSendPanelArea() const noexcept
{
    auto area = getLocalBounds().reduced (6);
    return area.removeFromRight (kSendPanelWidth);
}

juce::Rectangle<int> AuxLaneComponent::getCenterArea() const noexcept
{
    auto area = getLocalBounds().reduced (6);
    area.removeFromLeft  (kStripWidth + kColumnGap);
    area.removeFromRight (kSendPanelWidth + kColumnGap);
    return area;
}

bool AuxLaneComponent::usesForeignEditorWindow() const
{
   #if JUCE_LINUX
    if (auto* peer = getPeer())
        return platform::describeEmbeddedParent (
            reinterpret_cast<std::uintptr_t> (peer->getNativeHandle())).backend
                == platform::NativeEmbeddedParent::Backend::wayland;
   #endif
    return false;
}

void AuxLaneComponent::rebuildSlots (int requestedEditor)
{
    const bool floating = usesForeignEditorWindow();
    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
    {
        // Reap editors that abandoned their instance on their own pump tick, so
        // the pass below rebuilds against whatever the slot holds now.
        syncNativeEditorOwnersForSlot (i);

        auto& ui = slots[(size_t) i];
        const int mode = strip.insertMode[(size_t) i].load (std::memory_order_relaxed);
        const bool showForeign = floating && requestedEditor == i;
        auto presentEditor = [this, &ui, i, floating, showForeign] (auto& editor)
        {
            if (floating)
            {
                if (showForeign)
                    ui.editorModal.showBorrowed (*getTopLevelComponent(), editor,
                        [&ui] { ui.editorModal.close(); }, {},
                        EmbeddedModal::BorrowedPresentation::foreignPlugin);
            }
            else
            {
                if (editor.getParentComponent() != this) addAndMakeVisible (editor);
                layoutEditorForSlot (i);
            }
        };
        auto requireForeignDisplay = [parent = getTopLevelComponent(), showForeign]
        {
           #if JUCE_LINUX
            if (showForeign && ! platform::hasUsableX11Display())
            {
                showDuskAlert (*parent, "Plug-in editor needs Xwayland",
                               "Enable Xwayland to open this plug-in's editor. Audio processing can continue without it.");
                return false;
            }
           #else
            (void) parent;
            (void) showForeign;
           #endif
            return true;
        };
        [[maybe_unused]] auto reportEditorFailure = [this, showForeign] (const std::string& title, const std::string& message)
        {
            if (showForeign) showDuskAlert (*getTopLevelComponent(), title.c_str(), message.c_str());
        };

        if (mode == AuxLaneStrip::kInsertHardware)
        {
            // HW mode wins - drop any plugin editor that was attached
            // before the mode flip.
            if (ui.editor != nullptr) detachEditorForSlot (i);
            attachHardwareInsertForSlot (i);
        }
        else
        {
            detachHardwareInsertForSlot (i);

            // Native CLAP slot owns the center editor area when loaded. The editor
            // embeds only when actually shown (ClapPluginEditorComponent gates on
            // isShowing - some plugins abort embedding into a non-viewable parent);
            // its own visibilityChanged maps/unmaps as the tab shows/hides. Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            if (strip.isNativeClapLoaded (i))
            {
                if (ui.editor != nullptr) detachEditorForSlot (i);   // can't coexist
                auto& slot = strip.getNativeClapSlot (i);
                auto* clapInst = slot.getInstance();
                if (getPeer() == nullptr || (floating && ! showForeign)) continue;
                if (! requireForeignDisplay()) return;
                if (ui.clapEditor == nullptr && clapInst != nullptr)
                {
                    auto ed = std::make_unique<ClapPluginEditorComponent>();
                    if (attachNativePluginEditor (
                            *ed, *clapInst, hosting::NativeEditorFormat::Clap,
                            hosting::nativePluginName (slot.getPath(), slot.getPluginId()), reportEditorFailure))
                    {
                        ui.clapEditor = std::move (ed);
                        ui.clapEditor->bindOwner (slot);
                        presentEditor (*ui.clapEditor);
                    }
                }
                else if (ui.clapEditor != nullptr)
                {
                    presentEditor (*ui.clapEditor);
                }
                continue;
            }
            detachClapEditorForSlot (i);   // native unloaded (no-op stub off Linux)
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
            if (strip.isNativeLv2Loaded (i))
            {
                if (ui.editor != nullptr) detachEditorForSlot (i);   // can't coexist
                auto& slot = strip.getNativeLv2Slot (i);
                auto* lv2Inst = slot.getInstance();
                if (getPeer() == nullptr || (floating && ! showForeign)) continue;
                if (! requireForeignDisplay()) return;
                if (ui.lv2Editor == nullptr && lv2Inst != nullptr)
                {
                    auto ed = std::make_unique<Lv2PluginEditorComponent>();
                    if (attachNativePluginEditor (
                            *ed, *lv2Inst, hosting::NativeEditorFormat::Lv2,
                            hosting::nativePluginName (slot.getPath(), slot.getPluginId()), reportEditorFailure))
                    {
                        ui.lv2Editor = std::move (ed);
                        ui.lv2Editor->bindOwner (slot);
                        presentEditor (*ui.lv2Editor);
                    }
                }
                else if (ui.lv2Editor != nullptr)
                {
                    presentEditor (*ui.lv2Editor);
                }
                continue;
            }
            detachLv2EditorForSlot (i);
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
            if (strip.isNativeVst3Loaded (i))
            {
                if (ui.editor != nullptr) detachEditorForSlot (i);   // can't coexist
                auto& slot = strip.getNativeVst3Slot (i);
                auto* vst3Inst = slot.getInstance();
                if (getPeer() == nullptr || (floating && ! showForeign)) continue;
                if (! requireForeignDisplay()) return;
                if (ui.vst3Editor == nullptr && vst3Inst != nullptr)
                {
                    auto ed = std::make_unique<Vst3PluginEditorComponent>();
                    if (attachNativePluginEditor (
                            *ed, *vst3Inst, hosting::NativeEditorFormat::Vst3,
                            hosting::nativePluginName (slot.getPath(), slot.getPluginId()), reportEditorFailure))
                    {
                        ui.vst3Editor = std::move (ed);
                        ui.vst3Editor->bindOwner (slot);
                        presentEditor (*ui.vst3Editor);
                    }
                }
                else if (ui.vst3Editor != nullptr)
                {
                    presentEditor (*ui.vst3Editor);
                }
                continue;
            }
            detachVst3EditorForSlot (i);
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
            if (strip.isNativeAuLoaded (i))
            {
                if (ui.editor != nullptr) detachEditorForSlot (i);
                auto& slot = strip.getNativeAuSlot (i);
                auto* auInst = slot.getInstance();
                if (ui.auEditor == nullptr && auInst != nullptr)
                {
                    auto pluginName = slot.displayName();
                    if (pluginName.empty())
                        pluginName = hosting::nativePluginName (slot.getPath(), slot.getPluginId());
                    auto ed = std::make_unique<AuPluginEditorComponent>();
                    if (attachNativePluginEditor (
                            *ed, *auInst, hosting::NativeEditorFormat::AudioUnit,
                            pluginName))
                    {
                        ui.auEditor = std::move (ed);
                        ui.auEditor->bindOwner (slot);
                        addAndMakeVisible (*ui.auEditor);
                        layoutEditorForSlot (i);
                    }
                }
                else if (ui.auEditor != nullptr)
                {
                    layoutEditorForSlot (i);
                }
                continue;
            }
            detachAuEditorForSlot (i);
#endif

            auto* instance = strip.getPluginSlot (i).getInstance();

            // A kept-alive editor (we hide rather than destroy on tab switch)
            // that no longer matches the slot's live instance - unloaded, or
            // swapped while this lane was hidden - is stale. Tear it down so the
            // block below rebuilds against the current instance.
            if (ui.editor != nullptr
                && (instance == nullptr || ui.editor->getAudioProcessor() != instance))
                detachEditorForSlot (i);

            // Build the editor once this lane is actually on a realised,
            // visible peer. Creating it while hidden (all 4 lanes are built up
            // front; AuxView shows one) maps the plugin's X11 editor window to
            // the root window - a stray top-level flash until it reparents.
            // visibilityChanged() re-runs rebuildSlots when the lane is shown.
            if (instance != nullptr && ui.editor == nullptr && isShowing())
            {
                if (instance->hasEditor())
                {
                    if (floating && ! showForeign) continue;
                    if (! requireForeignDisplay()) return;
                    // Dry-pass this lane while the editor constructs.
                    const juce::SpinLock::ScopedLockType processExclusion (
                        strip.getPluginSlot (i).getProcessLock());
                    platform::withX11PeerCreation ([&]
                    {
                        ui.editor.reset (instance->createEditorIfNeeded());
                    });
                }
                ui.editorIsCustom = ui.editor != nullptr;
                if (ui.editor == nullptr)
                    ui.editor = std::make_unique<juce::GenericAudioProcessorEditor> (*instance);
                if (floating && ui.editorIsCustom) presentEditor (*ui.editor);
                else                             attachEditorForSlot (i);
            }
            else if (instance != nullptr && ui.editor != nullptr && isShowing())
            {
                if (floating && ui.editorIsCustom)
                {
                    if (! requireForeignDisplay()) return;
                    presentEditor (*ui.editor);
                    continue;
                }
                // Kept-alive editor returning on a tab switch: re-show and
                // re-center only. No createEditorIfNeeded, no XWayland reparent,
                // no stale-size refit cycle - this is what makes clicking back
                // to a loaded AUX lane feel instant instead of lagging on
                // GNOME/Wayland (XWayland).
                ui.editor->setVisible (true);
                layoutEditorForSlot (i);
            }
        }
    }
    resized();
    // Any editor built/kept above now lives on the current peer; record it so
    // parentHierarchyChanged can tell a real peer change (must rebuild) from a
    // same-peer visibility/tab change (cheap keep-alive).
    lastSeenPeer = getPeer();
    scheduleBuiltinViewSync();
}

void AuxLaneComponent::visibilityChanged()
{
    // Build the editor lazily on first show (creating it hidden maps the
    // plugin's X11 window to the root window - a stray flash). Once built,
    // keep it alive across tab switches and just hide it: re-showing then
    // costs an X11 remap instead of a full createEditor + reparent + size
    // negotiation, which on GNOME/Wayland (XWayland) was the visible lag when
    // clicking back to a loaded AUX lane.
    refreshEditorsForShowState();
}

void AuxLaneComponent::refreshEditorsForShowState()
{
    if (isShowing())
        rebuildSlots();
    else
        hideEditorsKeepingAlive();
    if (shownInLayout (*this))
        syncShownView();
}

void AuxLaneComponent::parentHierarchyChanged()
{
    // Catches the lane being added to (or removed from) a realised, on-screen
    // window - visibilityChanged alone doesn't fire on the initial desktop
    // attach. Same build-when-showing / hide-when-off-screen policy.
    //
    // A TOP-LEVEL PEER CHANGE (fullscreen toggle recreates the native X11 peer)
    // is different from a tab/stage visibility change: a kept-alive editor's
    // embedded X11 window stays parented to the destroyed peer, and the re-show
    // path only setVisible(true)s it - it never re-embeds. Tear stale editors
    // down so rebuildSlots recreates them against the new peer. detachEditorForSlot
    // is a no-op when no editor exists, so a same-peer change costs nothing.
    // Only act on a real peer CHANGE to a new non-null peer. A transient null
    // (mid-reparent / briefly off-desktop) must NOT tear down kept-alive editors
    // - lastSeenPeer is left intact so the editors survive until the genuine new
    // peer (or the same one) arrives.
    if (auto* peer = getPeer(); peer != nullptr && peer != lastSeenPeer)
    {
        for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
        {
            if (slots[(size_t) i].editorModal.hasSeparatePeer()) continue;
            detachEditorForSlot (i);
            // The native editors' embedded windows (X11 child on Linux, NSView
            // container on macOS) are also parented to the destroyed peer; tear
            // them down so rebuildSlots re-embeds on the new one.
            detachClapEditorForSlot (i);
            detachLv2EditorForSlot (i);
            detachVst3EditorForSlot (i);
            detachAuEditorForSlot (i);
            detachHardwareInsertForSlot (i);
        }
        lastSeenPeer = peer;
    }

    refreshEditorsForShowState();
}

void AuxLaneComponent::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (1.5f);
    g.setColour (juce::Colour (0xff181820));
    g.fillRoundedRectangle (r, 4.0f);
    g.setColour (juce::Colour (lane.colour).withAlpha (0.85f));
    g.fillRoundedRectangle (r.removeFromTop (4.0f), 2.0f);
    g.setColour (juce::Colour (0xff2a2a2e));
    g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (1.5f), 4.0f, 1.0f);

    // Left-strip backplate.
    auto stripCol = getStripArea();
    if (! stripCol.isEmpty())
    {
        g.setColour (juce::Colour (0xff141418));
        g.fillRoundedRectangle (stripCol.toFloat(), 4.0f);
        g.setColour (juce::Colour (0xff2a2a2e));
        g.drawRoundedRectangle (stripCol.toFloat(), 4.0f, 1.0f);
    }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The view's framework child could not open on this display, so its area says why
    // instead of standing empty.
    for (const auto& ui : slots)
        if (! ui.builtinViewFailure.empty())
        {
            g.setColour (juce::Colour (0xff909098));
            g.drawFittedText (ui.builtinViewFailure, ui.builtinProxy.getBounds().reduced (16),
                              juce::Justification::centred, 4);
        }
   #endif
}

void AuxLaneComponent::resized()
{
    // Left column: header row (name + M) + auto-mode row + vertical
    // return fader + meter.
    auto stripCol = getStripArea().reduced (6);
    stripCol.removeFromTop (6);
    {
        auto headerRow = stripCol.removeFromTop (22);
        muteButton.setBounds (headerRow.removeFromRight (28));
        headerRow.removeFromRight (4);
        nameLabel.setBounds (headerRow);
    }
    {
        auto autoRow = stripCol.removeFromTop (18);
        autoModeButton.setBounds (autoRow.removeFromRight (44));
        autoRow.removeFromRight (4);
        outputPairCombo.setBounds (autoRow);
    }
    stripCol.removeFromTop (6);

    // Fader on the left of the column body, meter on the right.
    auto faderArea = stripCol.removeFromLeft (stripCol.getWidth() - 22);
    stripCol.removeFromLeft (4);
    returnFader.setBounds (faderArea);
    if (stripMeter != nullptr) stripMeter->setBounds (stripCol);

    // Center column: plugin slot header + editor-host rect underneath.
    // resized() only lays out slots[0]; extra slots would need their own
    // sub-areas computed off getCenterArea(). The single-slot contract is
    // enforced at compile time so adding kMaxLanePlugins > 1 forces this
    // layout block to be revisited.
    static_assert (AuxLaneParams::kMaxLanePlugins == 1,
                     "AuxLaneComponent::resized assumes a single plugin slot - "
                     "extend the layout block before raising kMaxLanePlugins.");
    auto center = getCenterArea();
    auto& ui = slots[0];
    auto& slot0 = strip.getPluginSlot (0);
    const int mode0 = strip.insertMode[0].load (std::memory_order_relaxed);
    const bool hardware = mode0 == AuxLaneStrip::kInsertHardware;
    // Offline placeholder + hardware-insert mode share the header
    // layout. Without the hardware branch the HW editor would overlap
    // openOrAddButton (which would otherwise fill the entire center),
    // and removeButton - made visible by refreshSlotControls in HW
    // mode - would never get bounds and the user couldn't dismiss
    // the HW insert.
    const bool nativeLoaded = strip.isNativeClapLoaded (0) || strip.isNativeLv2Loaded (0)
                           || strip.isNativeVst3Loaded (0) || strip.isNativeAuLoaded (0)
                           || strip.isBuiltinLoaded (0);
    if (slot0.isLoaded() || slot0.isOffline() || hardware || nativeLoaded
        || strip.nativeInsertRestoreFailed (0))
    {
        auto headerStrip = center.removeFromTop (kSlotHeaderH);
        ui.removeButton.setBounds (headerStrip.removeFromRight (28));
        headerStrip.removeFromRight (4);
        if (slot0.isLoaded() || nativeLoaded)
        {
            ui.bypassButton.setBounds (headerStrip.removeFromRight (44));
            headerStrip.removeFromRight (4);
        }
        ui.openOrAddButton.setBounds (headerStrip);
    }
    else
    {
        ui.openOrAddButton.setBounds (center);
    }

    // Right column: send-source panel fills.
    if (sendPanel != nullptr) sendPanel->setBounds (getSendPanelArea());

    // Inline plugin editor - sits below the slot header in the center
    // column, centered horizontally and vertically inside the remaining
    // area. layoutEditorForSlot is a no-op when the editor isn't
    // attached, so loaded-vs-empty branches above don't need to know.
    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
        layoutEditorForSlot (i);
}

void AuxLaneComponent::childBoundsChanged (juce::Component* child)
{
    // Plugin editors (especially LV2 / OOP) self-resize after their
    // first X11 idle pumps. Re-center inside the editor area when the
    // hosted editor reports a new size.
    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
    {
        auto& ui = slots[(size_t) i];
        juce::Component* body = nullptr;
        if (ui.editor.get() == child) body = ui.editor.get();
        if (body != nullptr)
        {
            // Only re-center if the editor is sized within the area -
            // direct recursion through setBounds is impossible because
            // layoutEditorForSlot pins width/height to jmin(pref,area).
            // Calling setBounds with the same w/h re-emits
            // childBoundsChanged so we guard against repeat layout when
            // x/y already match.
            auto center = getCenterArea();
            auto& slot = strip.getPluginSlot (i);
            const int mode = strip.insertMode[(size_t) i].load (std::memory_order_relaxed);
            if (slot.isLoaded() || slot.isOffline() || mode == AuxLaneStrip::kInsertHardware)
                center.removeFromTop (kSlotHeaderH + 4);
            if (center.isEmpty()) return;

            const int prefW = body->getWidth();
            const int prefH = body->getHeight();
            const int w = std::min (prefW, center.getWidth());
            const int h = std::min (prefH, center.getHeight());
            const int x = center.getX() + (center.getWidth()  - w) / 2;
            const int y = center.getY() + (center.getHeight() - h) / 2;
            if (body->getX() == x && body->getY() == y
                && body->getWidth() == w && body->getHeight() == h)
                return;
            body->setBounds (x, y, w, h);
            return;
        }
    }
}

void AuxLaneComponent::mouseDown (const juce::MouseEvent& e)
{
    if (! e.mods.isPopupMenu()) return;
    auto& session = engine.getSession();
    // Per-control MIDI Learn routes. The strip is registered as a mouse
    // listener on its return fader + mute toggle (see ctor); eventComponent
    // resolves to whichever was right-clicked. Anything else (background
    // pixels, plugin-slot column) is ignored - the strip has no other
    // context menu.
    if (e.eventComponent == &returnFader)
    {
        midilearn::showLearnMenu (returnFader, session,
                                    MidiBindingTarget::AuxLaneFader, laneIndex);
        return;
    }
    if (e.eventComponent == &muteButton)
    {
        midilearn::showLearnMenu (muteButton, session,
                                    MidiBindingTarget::AuxLaneMute, laneIndex);
        return;
    }
    // Slot name button -> learn the plugin parameter the user last moved in the
    // slot's editor. Only offered while some host has a plugin loaded (the
    // resolve site reads that host's last-touched tracker when the MIDI source
    // arrives, so an untouched plugin just cancels the learn).
    for (int i = 0; i < AuxLaneParams::kMaxLanePlugins; ++i)
    {
        auto& ui = slots[(size_t) i];
        if (e.eventComponent != &ui.openOrAddButton) continue;
        const bool loaded = strip.getPluginSlot (i).isLoaded()
                         || strip.isNativeClapLoaded (i)
                         || strip.isNativeLv2Loaded (i)
                         || strip.isNativeVst3Loaded (i)
                         || strip.isNativeAuLoaded (i)
                         || strip.isBuiltinLoaded (i);
        if (loaded)
            midilearn::showLearnMenu (ui.openOrAddButton, session,
                                        MidiBindingTarget::AuxPluginParam, laneIndex);
        return;
    }
}
} // namespace duskstudio
