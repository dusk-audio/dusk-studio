#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "session/Session.h"
#include "ui/console/ConsoleTooltips.h"

#include <chrono>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

using namespace duskstudio;
using console::TooltipHover;
using console::TooltipView;

namespace
{
using namespace std::chrono_literals;

struct Shown
{
    std::string text;
    float x = 0.0f, y = 0.0f;
};

// Drives a TooltipHover frame by frame, with its own clock.
struct Hover
{
    Session session;
    console::StripServices services;
    TooltipView view;
    TooltipHover hover;
    TooltipHover::Clock::time_point now {};
    std::vector<Shown> shown;
    int asked = 0;

    void frame (const char* control, bool pressed = false, bool scrolled = false, bool covered = false)
    {
        TooltipHover::Input input;
        input.control = control;
        input.x = 40.0f;
        input.y = 300.0f;
        input.pressed = pressed;
        input.scrolled = scrolled;
        input.covered = covered;
        hover.update (input, now,
                      [this] (std::string_view id)
                      {
                          ++asked;
                          return console::tooltipText (id, session, services, view);
                      },
                      [this] (const std::string& text, float x, float y) { shown.push_back ({ text, x, y }); });
    }

    void wait (std::chrono::milliseconds time) { now += time; }
    std::string last() const { return shown.empty() ? std::string ("(none)") : shown.back().text; }
};

std::string text (const char* id, const Session& session, const console::StripServices& services = {},
                  const TooltipView& view = {})
{
    return console::tooltipText (id, session, services, view);
}
} // namespace

TEST_CASE ("Console tooltips: a control's tooltip waits for the hover delay", "[console][tooltips]")
{
    Hover h;
    REQUIRE (console::kTooltipDelay == 700ms);
    h.frame ("track.2.mute");
    h.wait (699ms);
    h.frame ("track.2.mute");
    CHECK (h.shown.empty());
    CHECK_FALSE (h.hover.due (h.now));

    h.wait (1ms);
    CHECK (h.hover.due (h.now));
    h.frame ("track.2.mute");
    REQUIRE (h.shown.size() == 1);
    CHECK (h.shown[0].text == "Mute (M) - silences this channel at the master");
    CHECK_THAT (h.shown[0].x, Catch::Matchers::WithinAbs (40.0, 1e-6));
    CHECK_THAT (h.shown[0].y, Catch::Matchers::WithinAbs (300.0, 1e-6));
    CHECK (h.hover.shown() == h.shown[0].text);
    CHECK_FALSE (h.hover.due (h.now));

    h.wait (5s);
    h.frame ("track.2.mute");
    CHECK (h.shown.size() == 1);
}

TEST_CASE ("Console tooltips: leaving the control hides its tooltip", "[console][tooltips]")
{
    Hover h;
    h.frame ("track.0.solo");
    h.wait (800ms);
    h.frame ("track.0.solo");
    REQUIRE (h.last() == "Solo (S) - when any channel is soloed, only soloed channels are heard");

    SECTION ("onto another control, whose tooltip waits its own delay")
    {
        h.wait (16ms);
        h.frame ("track.0.phase");
        REQUIRE (h.shown.size() == 2);
        CHECK (h.last().empty());
        h.wait (600ms);
        h.frame ("track.0.phase");
        CHECK (h.shown.size() == 2);
        h.wait (100ms);
        h.frame ("track.0.phase");
        CHECK (h.last() == "Polarity invert - flips the input signal's polarity");
    }
    SECTION ("onto no control")
    {
        h.frame ("");
        CHECK (h.last().empty());
        CHECK (h.hover.shown().empty());
        h.wait (2s);
        h.frame ("");
        CHECK (h.shown.size() == 2);
    }
}

TEST_CASE ("Console tooltips: a press, the wheel or a cover hides the tooltip", "[console][tooltips]")
{
    Hover h;
    h.frame ("bus.1.fader");
    h.wait (700ms);
    h.frame ("bus.1.fader");
    REQUIRE (h.last() == "Bus fader (-90..+12 dB). Double-click for 0 dB; Shift-drag for fine.");

    SECTION ("a press, and it stays hidden on the control after the release")
    {
        h.frame ("bus.1.fader", true);
        CHECK (h.last().empty());
        h.wait (3s);
        h.frame ("bus.1.fader");
        CHECK (h.shown.size() == 2);
        CHECK_FALSE (h.hover.due (h.now));

        h.frame ("bus.1.pan");
        h.wait (700ms);
        h.frame ("bus.1.pan");
        CHECK (h.last() == "Bus pan (L100..C..R100). Double-click for centre; Shift-drag for fine.");
    }
    SECTION ("the wheel")
    {
        h.frame ("bus.1.fader", false, true);
        CHECK (h.last().empty());
        h.wait (3s);
        h.frame ("bus.1.fader");
        CHECK (h.shown.size() == 2);
    }
    SECTION ("a press before the delay passes")
    {
        h.frame ("bus.1.pan");
        h.wait (100ms);
        h.frame ("bus.1.pan", true);
        h.wait (3s);
        h.frame ("bus.1.pan");
        CHECK (h.shown.size() == 2);
        CHECK (h.last().empty());
    }
    SECTION ("an editor or a menu over the console, and the delay starts again after it")
    {
        h.frame ("bus.1.fader", false, false, true);
        CHECK (h.last().empty());
        h.wait (3s);
        h.frame ("bus.1.fader", false, false, true);
        CHECK (h.shown.size() == 2);
        h.frame ("bus.1.fader");
        h.wait (699ms);
        h.frame ("bus.1.fader");
        CHECK (h.shown.size() == 2);
        h.wait (1ms);
        h.frame ("bus.1.fader");
        CHECK (h.last() == "Bus fader (-90..+12 dB). Double-click for 0 dB; Shift-drag for fine.");
    }
    SECTION ("the console's window going")
    {
        h.hover.forget ([&h] (const std::string& t, float x, float y) { h.shown.push_back ({ t, x, y }); });
        CHECK (h.last().empty());
        CHECK (h.hover.shown().empty());
    }
}

TEST_CASE ("Console tooltips: a tooltip goes after its show time and stays down on its control",
           "[console][tooltips]")
{
    CHECK (console::tooltipShowTime (12) == 10s);
    CHECK (console::tooltipShowTime (100) == 10s);
    CHECK (console::tooltipShowTime (150) == 12s);

    Hover h;
    h.frame ("track.1.arm");
    h.wait (700ms);
    h.frame ("track.1.arm");
    REQUIRE (h.last() == "Record arm - press REC on the transport to capture this input");
    h.wait (9999ms);
    CHECK_FALSE (h.hover.due (h.now));
    h.frame ("track.1.arm");
    CHECK (h.shown.size() == 1);

    h.wait (1ms);
    CHECK (h.hover.due (h.now));
    h.frame ("track.1.arm");
    CHECK (h.last().empty());
    CHECK_FALSE (h.hover.due (h.now));
    h.wait (20s);
    h.frame ("track.1.arm");
    CHECK (h.shown.size() == 2);

    h.frame ("track.1.monitor");
    h.wait (700ms);
    h.frame ("track.1.monitor");
    CHECK (h.last().rfind ("Input monitor", 0) == 0);
}

TEST_CASE ("Console tooltips: a control without one is asked once and shows nothing", "[console][tooltips]")
{
    Hover h;
    for (const char* control : { "track.4.meter", "master.vu", "bus.0.peak", "track.4.eq", "nonsense", "track.99.mute",
                                 "track.4.aux.send9", "track.4.bus7" })
    {
        h.asked = 0;
        h.frame (control);
        h.wait (1s);
        h.frame (control);
        h.wait (1s);
        h.frame (control);
        CHECK (h.asked == 1);
        CHECK (h.shown.empty());
        CHECK_FALSE (h.hover.due (h.now));
        h.frame ("");
    }
}

TEST_CASE ("Console tooltips: texts that follow the strip's state", "[console][tooltips]")
{
    Session session;
    auto& track = session.track (3);

    SECTION ("PRINT, FREEZE on a MIDI track, and a frozen track")
    {
        CHECK (text ("track.3.print", session).rfind ("PRINT - when on, the recorded WAV captures", 0) == 0);
        track.regions.resize (1);
        CHECK (text ("track.3.print", session).rfind ("FREEZE - render this track (insert + EQ + comp)", 0) == 0);
        track.recordArmed.store (true);
        CHECK (text ("track.3.print", session).rfind ("PRINT - when on, the recorded WAV captures", 0) == 0);
        track.recordArmed.store (false);
        track.mode.store ((int) Track::Mode::Midi);
        CHECK (text ("track.3.print", session)
               == "FREEZE - render this track (instrument + EQ + comp) to audio and bypass that DSP to free CPU. "
                  "Click again to unfreeze.");
        track.mode.store ((int) Track::Mode::Mono);
        track.frozen.store (true);
        CHECK (text ("track.3.print", session)
               == "FROZEN - the insert + EQ + comp are rendered to audio and bypassed to free CPU. Click to "
                  "unfreeze and edit again.");
    }
    SECTION ("PRINT and FREEZE, with the settings the strip shows on a track that has two sets")
    {
        const auto ends = [&] (const std::string& with)
        {
            const auto said = text ("track.3.print", session);
            return said.size() >= with.size() && said.compare (said.size() - with.size(), with.size(), with) == 0;
        };
        const std::string recording = " The channel shows the settings you record with.";
        const std::string mixing = " The channel shows the settings you mix with. ARM and PRINT, both lit, bring back "
                                   "the ones you record with.";
        track.regions.resize (1);
        track.recordArmed.store (true);
        CHECK (ends (" effects only at playback."));
        track.settingsAside = StripSettings::clean();
        track.recordingSettingsOnStrip = true;
        CHECK (ends (recording));
        CHECK (console::stripSettingsText (track) == recording);
        REQUIRE (track.putSettingsOnStrip (false));
        CHECK (ends (mixing));
        track.recordArmed.store (false);
        CHECK (ends (mixing));
        track.frozen.store (true);
        CHECK (console::stripSettingsText (track).empty());
        track.frozen.store (false);
        track.mode.store ((int) Track::Mode::Midi);
        CHECK (console::stripSettingsText (track).empty());
    }
    SECTION ("the insert slot as it is")
    {
        console::StripResidue residue;
        console::StripServices services;
        int asked = -1;
        services.residue = [&residue, &asked] (int t) { asked = t; return residue; };
        CHECK (text ("track.3.insert", session, services).rfind ("Empty: click to pick a built-in unit", 0) == 0);
        CHECK (asked == 3);
        residue.insertMenu.native = true;
        residue.insertMenu.loaded = true;
        CHECK (text ("track.3.insert", session, services)
               == "Click to toggle the plug-in editor; right-click for Replace / Remove.");
        residue.insertMenu.restoreFailed = true;
        CHECK (text ("track.3.insert", session, services).rfind ("This plug-in is offline", 0) == 0);
        residue.insertLoading = true;
        CHECK (text ("track.3.insert", session, services)
               == "The soundfont is loading. Wait for loading to finish before rendering.");
    }
    SECTION ("the EQ graph button, with and without the timeline")
    {
        TooltipView view;
        CHECK (text ("track.3.eq.graph", session, {}, view) == "Show EQ response graph");
        view.eqGraphShown = true;
        CHECK (text ("track.3.eq.graph", session, {}, view) == "Hide EQ response graph");
        view.timelineShown = true;
        CHECK (text ("track.3.eq.expand", session, {}, view) == "Expand EQ controls");
        view.eqControlsExpanded = true;
        CHECK (text ("track.3.eq.collapse", session, {}, view) == "Collapse EQ controls");
    }
    SECTION ("the tape's + with and without the room for its controls")
    {
        TooltipView view;
        CHECK (text ("master.tape.expand", session, {}, view) == "Increase the strip height to show tape controls");
        view.tapeCanExpand = true;
        CHECK (text ("master.tape.expand", session, {}, view) == "Show tape controls");
        view.tapeControlsShown = true;
        CHECK (text ("master.tape.expand", session, {}, view) == "Hide tape controls");
    }
    SECTION ("the compressor's steps in the plug-in's own text")
    {
        CHECK (text ("track.3.comp.fetRatio", session) == "FET ratio: 4:1 / 8:1 / 12:1 / 20:1 / All");
        console::StripServices services;
        services.compText.text = [] (CompStage stage, CompParamId id, float value)
        {
            const char* who = stage == CompStage::Bus ? "b" : "s";
            const char* what = id == CompParamId::BusMakeup ? "m" : id == CompParamId::BusRatio ? "r" : "x";
            return std::string (who) + what + std::to_string ((int) std::lround (value));
        };
        CHECK (text ("bus.2.comp.ratio", session, services) == "Bus comp ratio (stepped: br0 / br1 / br2).");
        CHECK (text ("master.comp.ratio", session, services) == "Master bus comp ratio (stepped: br0 / br1 / br2).");
        CHECK (text ("bus.2.comp.makeup", session, services)
               == "Bus comp make-up gain (bm0 to bm20). Double-click for bm0; Shift-drag for fine.");
        CHECK (text ("track.3.comp.fetAttack", session, services) == "Attack, sx0 to sx1; higher is faster.");
    }
}

// One control of every kind the JUCE console gave a tooltip, with the text it gave,
// reworded where the native control behaves otherwise.
TEST_CASE ("Console tooltips: every kind of strip control that had a tooltip has one", "[console][tooltips]")
{
    Session session;
    const std::pair<const char*, const char*> expected[] {
        { "track.0.name", "Double-click to rename, right-click for colour" },
        { "track.0.io", "Click to configure track type, audio inputs, MIDI port and channel." },
        { "track.0.monitor", "Input monitor - when on, live input is heard at the master. When off, the track still "
                             "records and meters but is silent." },
        { "track.0.arm", "Record arm - press REC on the transport to capture this input" },
        { "track.0.insert.led", "Insert bypass - green when engaged, click to toggle" },
        { "track.0.eq.enabled", "Click the status light to bypass/engage EQ; click EQ to open the editor; right-click "
                                "for the EQ menu." },
        { "track.0.eq.editor", "Click the status light to bypass/engage EQ; click EQ to open the editor; right-click "
                               "for the EQ menu." },
        { "track.0.eq.digital", "Clean (Multi-Q 2)" },
        { "track.0.eq.eType", "E-Type (brown)" },
        { "track.0.eq.gType", "G-Type (black)" },
        { "track.0.eq.hf.gain", "HF Gain (dB)" },
        { "track.0.eq.lm.frequency", "LM Frequency (Hz)" },
        { "track.0.eq.hm.q", "HM Q (bandwidth)" },
        { "track.0.eq.hpf", "HPF cutoff (turn fully down to bypass)" },
        { "track.0.eq.lpf", "LPF cutoff (turn fully up to bypass)" },
        { "track.0.eq.hpf.enabled", "Enable high-pass filter" },
        { "track.0.eq.lpf.enabled", "Enable low-pass filter" },
        { "track.0.comp.enabled", "Click the status light to bypass/engage compression; click COMP to open the "
                                  "editor; right-click for the COMP menu." },
        { "track.0.comp.editor", "Click the status light to bypass/engage compression; click COMP to open the "
                                 "editor; right-click for the COMP menu." },
        { "track.0.comp.peakReduction", "Peak reduction of the optical compressor. Double-click returns to the "
                                        "default." },
        { "track.0.comp.optoGain", "Gain after the optical cell. Double-click returns to unity." },
        { "track.0.comp.limit", "Switch between Compress and Limit" },
        { "track.0.comp.key", "Sidechain: click to pick the track that drives this compressor, or None; red while a "
                              "track feeds it. SC Listen plays what the detector hears." },
        { "track.0.comp.fetInput", "Input drive into the FET compressor. Double-click returns to the default." },
        { "track.0.comp.fetOutput", "Output gain (dB)" },
        { "track.0.comp.vcaThreshold", "VCA compressor threshold. Double-click returns to the default." },
        { "track.0.comp.vcaOutput", "Output gain (dB)" },
        { "track.0.aux.enabled", "Click the light to bypass/engage AUX sends; click AUX to open the sends editor; "
                                 "right-click for the AUX menu." },
        { "track.0.aux.send2.name", "Double-click to rename this AUX send (e.g. \"Reverb\", \"Delay\"). Renames the "
                                    "aux lane globally so all channel strips show the same name." },
        { "track.0.aux.send2", "AUX 2 send level. Right-click for PRE/POST toggle + MIDI Learn." },
        { "track.0.aux.send4.value", "AUX 4 send level. Right-click for PRE/POST toggle + MIDI Learn." },
        { "track.23.bus3", "Route post-fader signal to BUS 3" },
        { "track.0.pan", "Stereo pan; L100 to R100, C is centre." },
        { "track.0.fader", "Channel fader (dB) - double-click to reset to 0 dB" },
        { "track.0.fader.value", "Channel fader (dB) - double-click to reset to 0 dB" },
        { "track.0.mute", "Mute (M) - silences this channel at the master" },
        { "track.0.phase", "Polarity invert - flips the input signal's polarity" },
        { "track.0.automation", "Automation mode (click to pick: Off / Read / Write / Touch). READ replays the "
                                "recorded ride; WRITE captures fader, pan, mute, solo and send moves; TOUCH replays "
                                "until you grab a control, then captures while held." },

        { "bus.3.name", "Double-click to rename this bus." },
        { "bus.0.eq.editor", "Click the status light to bypass/engage EQ; click EQ to open the editor; right-click "
                             "for the EQ menu." },
        { "bus.0.eq.lf", "Bus EQ low shelf @ 300 Hz (-9..+9 dB). Double-click to reset; Shift-drag for fine." },
        { "bus.0.eq.mid", "Bus EQ mid bell @ 800 Hz, Q 0.7 (-9..+9 dB). Double-click to reset; Shift-drag for fine." },
        { "bus.0.eq.hf.value", "Bus EQ high shelf @ 2 kHz (-9..+9 dB). Double-click to reset; Shift-drag for fine." },
        { "bus.0.eq.hpf", "Bus highpass, 12 dB/oct, 20 Hz..3 kHz; fully down is OFF. Double-click for OFF; "
                          "Shift-drag for fine." },
        { "bus.0.comp.enabled", "Click the status light to bypass/engage compression; click COMP to open the editor; "
                                "right-click for the COMP menu." },
        { "bus.0.comp.threshold", "Bus compressor threshold. Double-click returns to the default." },
        { "bus.0.comp.key", "Sidechain: click to pick the track that drives this compressor, or None; red while a "
                            "track feeds it. SC Listen plays what the detector hears." },
        { "bus.0.automation", "Automation mode (click to pick: Off / Read / Write / Touch). READ replays the recorded "
                              "ride; WRITE captures fader / pan / mute moves; TOUCH replays until you grab a control, "
                              "then captures while held." },

        { "master.eq.enabled", "Click the status light to bypass/engage EQ; click EQ to open the editor; right-click "
                               "for the EQ menu." },
        { "master.eq.lfBoost", "program-EQ LF boost (0..10). Double-click for 0; Shift-drag for fine." },
        { "master.eq.lfAtten", "program-EQ LF attenuate (0..10). Double-click for 0; Shift-drag for fine." },
        { "master.eq.hfBoost", "program-EQ HF boost (0..10). Double-click for 0; Shift-drag for fine." },
        { "master.eq.hfAtten.value", "program-EQ HF attenuate (0..10). Double-click for 0; Shift-drag for fine." },
        { "master.eq.lfFreq", "program-EQ LF frequency (20/30/60/100 Hz). Dragging snaps to the hardware-canonical "
                              "detents." },
        { "master.eq.hfBoostFreq", "program-EQ HF boost frequency (3/4/5/8/10/12/16 kHz). Detent-snapped." },
        { "master.eq.hfAttenFreq", "program-EQ HF attenuate frequency (5/10/20 kHz). Detent-snapped." },
        { "master.comp.editor", "Click the status light to bypass/engage compression; click COMP to open the editor; "
                                "right-click for the COMP menu." },
        { "master.comp.threshold", "Master compressor threshold. Double-click returns to the default." },
        { "master.tape.enabled", "Click the light to bypass/engage tape; click TAPE to open the editor; right-click "
                                 "for the TAPE menu." },
        { "master.tape.input", "Tape input gain" },
        { "master.tape.bias.value", "Tape bias" },
        { "master.tape.output", "Tape output gain" },
        { "master.tape.link", "Link input and output gain in opposite directions." },
        { "master.tape.swiss", "Swiss tape machine" },
        { "master.tape.american", "American tape machine" },
        { "master.tape.speed", "15* means the Swiss deck is running at 15 IPS while 3.75 IPS is stored." },
        { "master.tape.autoBias", "Set bias automatically from the tape type and speed." },
        { "master.fader", "Master fader (-90..+12 dB). Double-click for 0 dB; Shift-drag for fine. Right-click for "
                          "MIDI Learn." },
        { "master.automation", "Master automation: Off / Read / Write / Touch" },
        { "master.mute", "Mute master output" },
        { "master.mono", "Mono-sum the master output (L+R)*0.5 - for mono-compat checks. Stereo when off." },
    };
    for (const auto& [id, want] : expected)
    {
        INFO (id);
        CHECK (text (id, session) == want);
    }
    for (const char* id : { "track.0.print", "track.0.insert", "track.0.eq.graph", "track.0.comp.fetRatio",
                            "track.0.comp.fetAttack", "track.0.comp.fetRelease", "track.0.comp.vcaCompression",
                            "bus.0.comp.attack", "bus.0.comp.release", "bus.0.comp.ratio", "bus.0.comp.makeup",
                            "bus.0.pan", "bus.0.fader", "master.comp.attack", "master.comp.release",
                            "master.comp.ratio", "master.comp.makeup", "master.tape.expand" })
    {
        INFO (id);
        CHECK_FALSE (text (id, session).empty());
    }
}
