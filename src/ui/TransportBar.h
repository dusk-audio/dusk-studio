#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../engine/AudioEngine.h"
#include "../foundation/MessageThread.h"
#include "RepaintGate.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace duskstudio
{
// Real-mixer look - dark disc with coloured rim that lights up when
// the button is the active state, vector icon (square / triangle /
// disc) centred. Reuses Button base for click/hover/state.
class TransportIconButton final : public juce::Button
{
public:
    enum class Icon { Stop, Play, Record, Rewind, Forward, Loop, Punch, Keyboard,
                       Notepad, Bars, TimeClock, Metronome, Tuner };

    TransportIconButton (const juce::String& name, Icon icon, juce::Colour activeColour);

    // Used by timeFormatToggle to flip clock <-> bar/beat without rebuilding.
    void setIcon (Icon newIcon) noexcept
    {
        if (newIcon == iconType) return;
        iconType = newIcon;
        repaint();
    }

    void paintButton (juce::Graphics&, bool isMouseOver, bool isButtonDown) override;

    // Polled by the scrub timer for 10× playhead motion. Public so the
    // timer doesn't need to friend the bar.
    bool isHeldDown() const noexcept { return heldDown; }

protected:
    void buttonStateChanged() override;

private:
    Icon iconType;
    juce::Colour activeColour;
    bool heldDown = false;
};

class TransportBar final : public juce::Component, private dusk::Timer
{
public:
    explicit TransportBar (AudioEngine& engineRef);
    ~TransportBar() override;

    // Re-reads what the bar should say about the audio device and repaints if
    // it changed. The timer calls this; the capture harness calls it directly,
    // because it sleeps between frames rather than pumping the message loop.
    void refreshDeviceNotice();

    // Height of the notice row at the bottom of the bar, 0 when nothing is
    // standing. The parent adds this to the row it gives the bar, and keeps its
    // own overlays (bank buttons, header cluster) in the controls above it.
    int noticeRowHeight() const noexcept { return deviceNotice.empty() ? 0 : kNoticeRowH; }

    // A notice row deep enough for one line of the bar's 11.5px notice font.
    static constexpr int kNoticeRowH = 22;

    void paint (juce::Graphics&) override;
    void resized() override;
    // Catches right-clicks routed up from child buttons via
    // addMouseListener - jumpback button's preset menu uses this.
    void mouseDown (const juce::MouseEvent&) override;
    // Double-click on the BPM readout opens the tempo prompt.
    void mouseDoubleClick (const juce::MouseEvent&) override;

    // Hidden when MainComponent overlays stage + bank buttons on top.
    void setHintVisible (bool visible);

    // Keyboard-shortcut entry points (MainComponent::keyPressed) - same
    // code paths as the corresponding buttons.
    void tapTempo();
    void openTimeSigMenu();
    void toggleTimeFormat();

    bool clickTimeFormatForScenario()
    {
        if (! timeFormatToggle.isShowing()) return false;
        timeFormatToggle.triggerClick();
        return true;
    }
    bool clickRecordForScenario()
    {
        if (! recordButton.isShowing() || ! recordButton.isEnabled()) return false;
        recordButton.triggerClick();
        return true;
    }
    bool clickMidiMergeForScenario()
    {
        if (! midiMergeToggle.isShowing() || ! midiMergeToggle.isEnabled()) return false;
        midiMergeToggle.triggerClick();
        return true;
    }
    const auto& midiMergeButtonForScenario() const noexcept { return midiMergeToggle; }
    // The toggle's mean painted colour as ARGB, in whatever state it holds now.
    std::uint32_t midiMergePaintForScenario();
    bool clickKeyboardForScenario()
    {
        if (! keyboardButton.isShowing()) return false;
        keyboardButton.triggerClick();
        return true;
    }
    std::string clockTextForScenario() const { return clockLabel.getText().toStdString(); }
    // The time the last tap was stamped with, on the clock onTap reads; 0 before any.
    std::int64_t lastTapForScenario() const
    {
        return tapStampCount > 0 ? tapStamps[(size_t) (tapStampCount - 1)] : 0;
    }
    auto bpmPointForScenario() const { return bpmValue.getBounds().getCentre(); }
    auto punchPointForScenario() const { return punchButton.getBounds().getCentre(); }

    // Hard-coding tuner X from outside is fragile - the right-anchored
    // cluster (BPM / tap / time-sig / mode toggles) shifts the tuner
    // left by ~376 px in expanded mode and ~280 px in compact mode.
    int getTunerLeftX() const noexcept { return tuneButton.getX(); }

    // Left edge of the complete right-side utility cluster. The notepad sits
    // immediately before the tuner, so overlays must stop here rather than at
    // the tuner itself.
    int getUtilityClusterLeftX() const noexcept { return notepadButton.getX(); }

    // Right edge of the left cluster, which ends with MIDI Merge after the
    // clock. MainComponent keeps the centred bank overlay right of this.
    int getLeftClusterRightX() const noexcept { return midiMergeToggle.getRight(); }

    // Below this width SNAP->S, TIMELINE->chevron, the clock shrinks, and
    // MainComponent's bank overlay uses its compact layout so the transport
    // and centered overlay keep clear of each other as the window narrows.
    static constexpr int kCompactTransportWidth = 1850;

    // After engine.stop() drains, RecordManager populates
    // getLastRecordErrors with mid-take failures (WAV write returned
    // false / MIDI FIFO overflow). Surfaces as AlertWindow so the user
    // knows the take is partial before relying on it. Safe no-op when
    // no errors are pending.
    void notifyRecordStopped();
    void surfaceRecordSetupFailures();

    // Re-sync the cached time-signature button text from session.beatsPerBar /
    // beatUnit. Call after changing the time signature outside this bar (e.g. a
    // DP song import) - the 20 Hz refresh does not touch this button.
    void refreshTimeSigButton();

private:
    void timerCallback() override;
    // What the timer does for the bar's own display: the device notice, the
    // clock and the button states. It is skipped while the bar is hidden; the
    // timer runs on for the control surface's keys, the transport's requests
    // and MIDI learn, which no stage switches off.
    void syncShownView();
    void refreshColours();
    std::uint32_t lightPanel = 0;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;
    void showStateChanged();
    MeterTimerCount displayCount;
    bool catchUpTick = false;
    void refreshButtonStates();

    // MCU REW/FFWD reuse the on-screen Rewind/Forward tap behaviour so the
    // control surface and the on-screen buttons never diverge.
    void rewindTap();
    void forwardTap();

    AudioEngine& engine;

    // Set from the timer: what the bar should say about the audio device, or
    // empty for nothing. Covers an open device with no capture channels (why
    // arming does nothing) and a startup that fell back off the preferred
    // backend. Not a modal: both also arrive on a device change, where there is
    // no click to answer.
    std::string deviceNotice;
    TransportIconButton stopButton   { "Stop",     TransportIconButton::Icon::Stop,
                                        juce::Colour (0xffd0d0d0) };
    TransportIconButton rewButton    { "Rewind",   TransportIconButton::Icon::Rewind,
                                        juce::Colour (0xffd0d0d0) };
    TransportIconButton playButton   { "Play",     TransportIconButton::Icon::Play,
                                        juce::Colour (0xff60c060) };
    TransportIconButton ffwdButton   { "Forward",  TransportIconButton::Icon::Forward,
                                        juce::Colour (0xffd0d0d0) };
    TransportIconButton recordButton { "Record",   TransportIconButton::Icon::Record,
                                        juce::Colour (0xffd03030) };
    TransportIconButton loopButton    { "Loop",    TransportIconButton::Icon::Loop,
                                          juce::Colour (0xff3aa860) };
    TransportIconButton punchButton   { "Punch",   TransportIconButton::Icon::Punch,
                                          juce::Colour (0xffd05a5a) };
    TransportIconButton keyboardButton { "VKB",    TransportIconButton::Icon::Keyboard,
                                          juce::Colour (0xff7fa0d0) };
    TransportIconButton notepadButton  { "Notepad", TransportIconButton::Icon::Notepad,
                                          juce::Colour (0xffd0b070) };

    // < threshold = brief press (marker jump / stop modifier on mouse-up).
    // >= threshold = hold (scrub timer drives playhead until release).
    // Kept well above natural single-click duration (~100-300 ms) so a
    // deliberate tap is never misread as a scrub-hold and swallowed.
    static constexpr int kHoldThresholdMs   = 400;
    static constexpr float kScrubMultiplier = 10.0f;
    std::int64_t rewPressedAtMs  = 0;
    std::int64_t ffwdPressedAtMs = 0;
    bool        rewIsScrubbing  = false;
    bool        ffwdIsScrubbing = false;
    // MCU REW/FFWD mirror the above, edge-detected from session.mcu held-flags.
    std::int64_t mcuRewPressedAtMs  = 0;
    std::int64_t mcuFfwdPressedAtMs = 0;
    bool        mcuRewIsScrubbing  = false;
    bool        mcuFfwdIsScrubbing = false;
    // Last press-counter value seen by the timer, to catch taps that fall
    // entirely between two polls (see Session::McuSessionState).
    std::uint32_t mcuRewLastPressCount  = 0;
    std::uint32_t mcuFfwdLastPressCount = 0;
    std::int64_t lastScrubTickMs = 0;
    TransportIconButton clickToggle { "Metronome",
                                          TransportIconButton::Icon::Metronome,
                                          juce::Colour (0xff60c060) };
    juce::TextButton countInToggle { "C/I" };
    decltype(countInToggle) midiMergeToggle { "MIDI Merge" };
    juce::Label      bpmCaption;
    juce::Label      bpmValue;
    juce::TextButton tapButton      { "TAP" };
    // "N/M". Click opens common-time presets + Custom... for an
    // AlertWindow numerator/denominator input.
    juce::TextButton timeSigButton  { "4/4" };
    void showTimeSigMenu();
    void promptCustomTimeSig();
    void applyTimeSig (int numerator, int denominator);
    TransportIconButton tuneButton  { "Tune",
                                          TransportIconButton::Icon::Tuner,
                                          juce::Colour (0xff70d0a0) };

    void syncCompactLabels (bool compact);
    // Right-click PUNCH opens pre-roll / post-roll pickers + an
    // explanation banner.
    void showPunchSettingsMenu();
    // Right-click metronome toggles four flags (click-while-recording /
    // only-during-count-in / click-while-playing / polyphonic).
    void showMetronomeSettingsMenu();

    static constexpr int kTapWindow      = 5;
    static constexpr int kTapTimeoutMs   = 2000;
    std::array<std::int64_t, kTapWindow> tapStamps {};
    int  tapStampCount = 0;
    void onTap();

    // Tallies tempo-locked + float MIDI regions + automation points
    // across every lane. Non-zero totals = AlertWindow before applying.
    // Zero totals apply directly. oldBpm restored on cancel so the
    // spinner doesn't lie about the active tempo.
    void confirmAndApplyBpm (float newBpm, float oldBpm);

    // Double-click on the BPM readout. Constant-tempo sessions edit the
    // session tempo (with the usual retime confirm); tempo-mapped sessions
    // edit the point governing the playhead - the value the readout shows.
    void promptEditTempoAtPlayhead();

    juce::TextButton tapeToggle    { juce::CharPointer_UTF8 ("\xe2\x96\xbe TIMELINE") };  // "▾ TIMELINE"
    juce::Label      clockLabel;
    // Label always shows the format the user will get on click (so
    // looking at bars shows "TIME"). Hidden in compact mode - right-
    // click on clockLabel is the always-available fallback.
    // Icon flips inverse of active mode so it shows "what you'll get
    // on click".
    TransportIconButton timeFormatToggle { "Time/Bars toggle",
                                              TransportIconButton::Icon::TimeClock,
                                              juce::Colour (0xff7080a0) };
    // Clock's right-click fires the same code path as the button's
    // onClick.
    std::function<void()> flipTimeModeOnClock { [] {} };
    juce::Label      hintLabel;

public:
    // Set by MainComponent. Fires after toggle flip; bool = new state.
    std::function<void (bool)> onTapeStripToggle;
    std::function<void()> onAppearanceChange;
    bool usesLightColours() const noexcept { return lightPanel != 0; }

    // Sync the TIMELINE button's visual state from outside (keyboard
    // shortcut path). dontSendNotification - caller updates the rest of
    // the chain (tapeStrip visibility, console compact mode) directly.
    void setTapeToggleVisualState (bool expanded) noexcept
    {
        tapeToggle.setToggleState (expanded, juce::dontSendNotification);
        // Refresh the chevron/label too, otherwise a keyboard toggle leaves
        // the arrow pointing the wrong way until the next resize.
        syncCompactLabels (getWidth() < kCompactTransportWidth);
    }

    // MainComponent owns the tuner overlay (similar to piano roll
    // modal) so this stays decoupled from track-selection lookup.
    std::function<void()> onTunerToggle;

    // MainComponent owns the virtual keyboard panel.
    std::function<void()> onVirtualKeyboardToggle;

    // MainComponent owns the DAF notepad embedded in its native parent window.
    std::function<void()> onNotepadToggle;

    void setTapeStripExpanded (bool expanded);
    bool isTapeStripExpanded() const;
};
} // namespace duskstudio
