---
title: "Dusk Studio — User Manual"
subtitle: "A portastudio for the desktop"
author: "Dusk Audio"
date: "2026"
documentclass: report
geometry: margin=1in
fontsize: 11pt
toc: true
toc-depth: 3
numbersections: true
colorlinks: true
---

\newpage

# About this manual

Dusk Studio is a deliberately constrained, portastudio-style digital audio workstation. It records up to 24 tracks of audio or MIDI, runs every track through a fixed signal chain inspired by classic analog consoles, and bounces a finished mix to a stereo WAV. It does not host a thousand plug-ins on a thousand tracks. It does not have tabbed views or hidden panels. Everything is on screen, all the time.

This manual covers Dusk Studio (Beta). It is written for musicians and engineers who want a reference for every control, every shortcut, and every workflow the program supports. Read it cover to cover the first time and skim by section thereafter.

## What's in the box

Dusk Studio includes:

- 24 tracks of audio or MIDI recording, paged on screen to fit the window and addressed by a control surface in three banks of 8.
- Each channel runs through phase invert, insert, noise gate, HPF, 4-band EQ, LPF, compressor (Opto/FET/VCA/Digital), pan, and fader before routing to master, buses, and aux sends.
- Four aux return lanes, each with one plugin or hardware insert slot.
- Four mix buses, each with a 3-band tone EQ, a highpass and a console-style bus compressor.
- A master bus with tape saturation, a tube program EQ, bus compressor, and mono-sum check.
- A dedicated mastering stage with 5-band digital EQ, multiband compressor, brick-wall limiter, BS.1770 loudness metering, and multiband phase analysis with a Mono monitor.
- VST3, LV2, AU, and CLAP plugin hosting, with optional out-of-process sandboxing for crash isolation. CLAP and VST3 — effects and instruments — run through Dusk Studio's own native hosts on Linux, macOS, and Windows; LV2 does on Linux and macOS, and Audio Units do on macOS. On Windows, LV2 plugins load through the standard plugin host.
- External hardware insert per channel and per aux, with automatic latency measurement.
- A multi-sampler that plays `.sfz` files and `.sf2` SoundFonts on MIDI tracks, both through the built-in sfizz engine (SF2 files are converted to SFZ on load — no external synth required).
- MIDI Clock and MIDI Time Code chase and emit.
- Mackie Control surfaces and MIDI bindings for controllers with multiple banks.
- A piano roll for MIDI editing and an audio region editor with non-destructive trim, fade, and gain.
- Every recording pass kept whole as a take on its track, with take lanes in the audio region editor for building a comp from the best parts.
- Session save/load with automatic autosave every two minutes by default, atomic-write protection, a backup of every save, and every MIDI track and recorded pass kept as Standard MIDI Files.

## What it deliberately does not have

- No more than 24 tracks. The limit is fixed.
- No reorderable signal chain. EQ is always before the compressor; the compressor is always before the fader. No chains of seventeen plugins on a single channel.
- No sample-level audio editing. Regions can be moved, split, trimmed, faded, normalised, and gained. The waveform itself is not editable.
- Console-style automation. Ride the fader, pan, mute, or an aux send with Write/Touch/Read and the program records the move during playback. For touch-up, the audio region editor's breakpoint lane lets you add, drag, and delete points, or draw a freehand stroke with the Draw tool to lay a run of points at once. Segments stay linear between points; no spline/bezier shaping.
- No preferences sprawl. The only preferences panel is for audio device configuration.
- No tabs, no hidden panes, no project-explorer-trees-within-trees.

If a feature mainly adds configurability or options, it is not in Dusk Studio. Fixed, finite, commit-first.

\newpage

# Quick Guide

This chapter walks an empty session all the way to a finished bounce. If you have never opened Dusk Studio before, follow it in order. If you are returning, skim the headings.

## Install and first launch

Install per your platform. On first launch, Dusk Studio opens a blank session called `Untitled` (`Untitled 2` when the first folder contains a saved session, recovery file, notes, MIDI recovery files or backups) and the **Startup** dialog asks whether you want to create a new session in a chosen folder or open a recent one. Pick **New** and it offers the starting points (**Blank**, **Band**, **Beats**, **Singer-Songwriter**), then name your session and click through. If you back out of the file browser, the unsaved-changes prompt or the autosave recovery prompt after picking **New**, the **Open** tab or a recent session, the Startup dialog comes back so you can pick again. It also comes back when **Save** in the unsaved-changes prompt does not complete, and when the session cannot be created or opened. In that last case the status bar says why, and a session that cannot be opened first raises the **Session won't open** alert (or **Session needs a newer Dusk Studio**); the Startup dialog comes back once you answer it with **Cancel** or **OK**. To open a recent session, click it or move to it with the Up and Down arrow keys and press **Open** (or Enter), or double-click it; the scroll wheel moves through a long list. The same templates are on **File > New from template** once a session is open.

You can also open an existing session directly: pass its `session.json` (or the session folder) on the command line — `DuskStudio path/to/session.json` — or double-click a `session.json` in your file manager (Linux file-type association is installed with the app). A folder opens only when it holds a session's files: its `session.json`, autosave, notes, `midi/` or `backups/`. Any other folder is ignored. On Linux, macOS, and Windows, if Dusk Studio is already running, the session opens in the existing window rather than in a second copy of the app. The window comes forward on Linux and macOS; on Windows it comes forward when the operating system's focus policy permits, and otherwise the existing window is restored and its taskbar button flashes for you to click. Either way playback stops and any take in progress is committed to the session you were working on, and if that session then has unsaved changes you get the same **Save / Don't Save / Cancel** prompt as **File > Open**. **Cancel** leaves the other session unopened and keeps you in the one you were in — with the transport stopped and the finished take in place, so save it if you want to keep it. A switch is refused outright while a bounce, mixdown, stem bounce, master export or freeze is running, or while another prompt is open; the status bar says which, for example "Session not switched: finish or cancel the mixdown first".

The Startup dialog also performs a quick update check against the public repository: if a release newer than your build exists, a flashing **Update available** banner with the new version number appears above the Recent Sessions list. The check is silent when you're up to date or offline, and nothing is sent beyond the request itself.

![The Startup dialog, listing the sessions you last worked on.](docs/images/qg-01-startup.png)

The main window is laid out top to bottom: menu bar, stage selector (RECORDING / MIXING / MASTERING / AUX), bank selector, transport bar, tape strip toggle, console. The console fills the rest of the window with 24 channel strips, 4 buses, and the master.

## Pick an audio device

Open **Settings → Settings...**, then select the **Audio** tab. Choose your interface, sample rate, and block size. 48 kHz at 256 samples is a safe default; drop to 128 if your hardware can keep up and you need lower monitoring latency.

![Audio settings tab with device, sample rate and block size controls.](docs/images/qg-02-audio-settings.png)

On Linux, the graph appears as "PipeWire" and raw hardware as "ALSA"; pick whichever owns your interface. On macOS, both Core Audio devices and any AVB / aggregate devices show up. On Windows, ASIO drivers appear ahead of WASAPI.

If your interface has more than two inputs, the channel pickers on each track's input block will populate automatically; no extra routing dialog is needed.

## Arm a track and check levels

Switch to **RECORDING** stage. Click the **ARM** button on track 1. The button lights red and the **Input** picker becomes active. Leave the input on `−2: follow track index` if your guitar is plugged into interface input 1, or pick a specific input if it is somewhere else. Play the source and watch the input meter on the strip; ARM shows the live pre-fader level even when monitoring is off.

Click **IN** only when you also want to hear that live input through Dusk Studio. If your interface is already direct-monitoring the source, leave IN off to avoid hearing the direct and software-monitor paths together. Use the gain knob on your interface (not the channel fader) to push peaks to roughly −12 dBFS. The strip's clip indicator at the top of the input meter lights red and holds for one second any time you cross 0 dBFS — back off.

![Channel strip 1 armed with an input selected, IN off, and the live input meter visible.](docs/images/qg-03-arm-track.png)

If you want to track _through_ the channel's EQ and compressor, also engage **PRINT**. The recorded file will contain the post-effects signal. The take plays back past those effects, so nothing is applied twice. With PRINT off (the default) you can tweak EQ and compression after the take without re-recording. PRINT shows on an audio track that is **empty or armed**. On one that holds a take and is not armed, and on every MIDI track, the button is **FREEZE** instead (render the track to audio and bypass its DSP to save CPU — see [ARM, IN, PRINT/FREEZE](#arm-in-printfreeze-recording-stage)).

## Record

Hit **R** or click the transport's record button. Playback starts, the record indicator flashes, and a region begins drawing into the tape strip on track 1. Stop with **Space** when you are done.

![Recording console with live input meters on the armed tracks.](docs/images/qg-04-record-rolling.png)

If you do not like the take, **Cmd+Z** undoes the recording and **Cmd+Shift+Z** brings it back. If you record again over it instead, the first pass stays on the track as a take. Click the **2 takes** badge beside the track name to open the audio editor on the take lanes, where you can hear it again or put it back.

## Overdub

Disarm track 1. Arm track 2, pick the right input, and record over the playback of track 1. Repeat for as many tracks as you need; Dusk Studio can record 8 inputs at once.

![The Kick and Snare strips show the IN and ARM buttons used to set up an overdub.](docs/images/qg-05-overdub.png)

To punch in over a specific section of an already-recorded track, set the punch in and out points (**Shift+[** and **Shift+]**). Punch turns on by itself once the in point sits before the out point. Arm the track and press record before the punch in point. Dusk Studio will start recording at the punch in point and stop at the punch out point automatically.

## Mix

Switch to **MIXING** stage. Each strip's `I/O` button gives way to its aux send knobs. Now you have full visibility of:

- Insert slot (one plugin or one hardware insert per channel).
- HPF / LPF.
- 4-band EQ.
- Compressor (Opto / FET / VCA / Digital, selected from the dropdown beside **COMP**).
- Four aux sends (post-fader by default; right-click any send knob to flip pre-fader).
- Pan and fader.
- Bus assigns (right-click the fader area).

![MIXING stage with four aux sends below each channel compressor.](docs/images/qg-06-mixing-stage.png)

Mix top-down: shape EQ first, then ride the compressor, then balance with faders. Save your aux sends for finishing touches (reverb on aux 1, tape delay on aux 2, etc.).

For console-style automation, click the small mode label below a fader and pick OFF, READ, WRITE or TOUCH from the menu. WRITE records every move during playback; TOUCH only writes while you are physically touching the control. Neither records while a take is recording.

## Bounce

When the mix is where you want it, hit **Cmd+B** to open the bounce dialog. Pick a destination filename — name it `.wav` for a stereo 24-bit WAV (the default) or `.mp3` for a 320 kbps MP3, both at the session sample rate. It renders offline as fast as the CPU allows and lands in the session folder by default.

![Bounce dialog with a destination filename.](docs/images/qg-07-bounce-dialog.png)

If you want the bounce to also pass through a mastering chain (5-band EQ, multiband compressor, brickwall limiter, LUFS metering), switch to **MASTERING** stage, click **Load latest mixdown** to pull in the bounce you just made (it looks for `mixdown.wav`, then `bounce.wav`, the bounce dialog's default name), dial the chain in, then **Export master…** to render the final file. The **PHASE** panel checks stereo correlation by frequency band; its **Mono** switch lets you hear the fold-down without changing the exported file.

That is the whole loop: arm → record → overdub → mix → bounce. Everything below in this manual is a deeper reference on one of those steps.

\newpage

# Names and Functions of Parts

This chapter is a visual reference. Every numbered callout on the figures below corresponds to a row in the table beneath the figure. If you are looking for "what does this knob do", this is the chapter to skim.

## The main window

![The main window, six horizontal bands.](docs/images/np-01-main-window.png)

| #   | Name              | Description                                                                                                                       |
| --- | ----------------- | --------------------------------------------------------------------------------------------------------------------------------- |
| 1   | Menu bar          | `File`, `View`, and `Settings` menus. View includes fullscreen and timeline visibility. The window stays at full brightness while these menus are open. Click outside a menu to close it without activating the control underneath. |
| 2   | Stage selector    | Four buttons: **RECORDING**, **MIXING**, **MASTERING**, **AUX** (Cmd/Ctrl+1 to 4). Picks which view fills the console area.            |
| 3   | Bank selector     | The visible page of channel strips. A maximized 1920×1080 window at 100% scaling shows `1-8`, `9-16`, or `17-24`; narrower windows use smaller ranges such as `1-3`, `4-6`, .... Switch pages with the plain number keys 1 to 8. Only visible when the window is too narrow to show all 24 at once. |
| 4   | Transport bar     | Play, record, loop, punch, BPM, time signature, clock, tuner. See the next figure for the inventory.                              |
| 5   | Tape strip toggle | `▾ TIMELINE` / `▴ TAPE`. Collapses or expands the timeline view below the bar.                                                     |
| 6   | Console view      | Holds 24 channel strips, 4 buses, and the master strip. Replaced by the aux lane or mastering chain when those stages are active. |

## The transport bar

![Transport bar callouts.](docs/images/np-02-transport-bar.png)

| #   | Name             | Description                                                                      |
| --- | ---------------- | -------------------------------------------------------------------------------- |
| 1   | Stop             | Halts playback or recording and returns the playhead to where play or record started. Press again to return to bar 1. |
| 2   | Rewind           | Short press jumps to the previous marker or bar 1; hold for 10× scrub backwards. |
| 3   | Play             | Toggles playback. Snaps to loop start if loop is on and the playhead is outside. |
| 4   | Forward          | Short press jumps to the next marker; hold for 10× scrub forwards.               |
| 5   | Record           | Toggles record. Requires at least one armed track.                               |
| 6   | Loop             | Toggles loop playback between the loop brackets.                                 |
| 7   | Punch            | Toggles automatic punch in / punch out using the punch brackets.                 |
| 8   | Virtual keyboard | Opens the on-screen MIDI keyboard overlay.                                       |
| 9   | Notepad          | Opens the session notepad — lyrics, chords, and session notes, saved with the session. |
| 10  | Metronome        | Click on / off. Right-click for the click settings.                              |
| 11  | C/I              | Count-in toggle. One bar of click before record starts.                          |
| 12  | BPM              | Tempo at the playhead. Double-click to set it directly (in a session with tempo changes, edits the change governing the playhead); or set the tempo from the timeline ruler. **TAP** sets the starting tempo. |
| 13  | TAP              | Tap repeatedly to set the **starting** tempo from your wrist.                    |
| 14  | Time signature   | Click to choose. Custom signatures supported.                                    |
| 15  | Clock display    | Bars.Beats.Ticks or mm:ss.mmm; right-click to flip.                              |
| 16  | Tuner            | Opens the chromatic tuner against the selected input.                            |
| 17  | TIMELINE / TAPE   | Same as the tape strip toggle below the bar.                                     |
| 18  | − / + / Fit      | Timeline zoom out / in / fit-to-window (in the timeline toolbar above the tape strip, shown when the timeline is expanded). |

**MIDI Merge**, beside the clock display and in the piano-roll toolbar, layers a MIDI recording into an existing region. Both buttons share the same setting. It starts off, is saved with the session and cannot change during recording. See *MIDI Merge* under Recording.

In compact mode (window narrower than 1850 px) labels shorten: `TIMELINE` becomes `▾` and the time-format toggle hides; right-click the clock display to flip format instead.

## The channel strip — MIXING stage

![Channel strip with all mixing-stage controls labelled.](docs/images/np-03-channel-strip-mixing.png)

| #   | Name                | Description                                                                                                 |
| --- | ------------------- | ----------------------------------------------------------------------------------------------------------- |
| 1   | Name                | Double-click to rename; right-click for the eight track colours.                                            |
| 2   | Insert slot         | One plugin or one hardware insert. 20 ms crossfade between modes.                                           |
| 3   | HPF                 | High-pass filter, 20–300 Hz. LED green when on.                                                             |
| 4   | LPF                 | Low-pass filter, 3 kHz–20 kHz.                                                                              |
| 5   | 4-band EQ           | LF and HF switch between shelf and bell. LM and HM are bell bands. Click the left status light to bypass or engage, click **EQ** to open Multi-Q 2, or right-click the header for the EQ menu. |
| 6   | Compressor          | Multi-Comp 2's Opto / FET / VCA / Digital. Click the header's left status light to bypass or engage, click **COMP** to open Multi-Comp 2's editor, pick the mode from the dropdown at the header's right end, or right-click the header for the COMP menu (reset, open editor, sidechain). |
| 7   | Aux 1 send          | Post-fader by default; right-click to flip pre-fader.                                                       |
| 8   | Aux 2 send          |                                                                                                             |
| 9   | Aux 3 send          |                                                                                                             |
| 10  | Aux 4 send          |                                                                                                             |
| 11  | Pan                 | Equal-power, 3 dB centre dip.                                                                               |
| 12  | Fader               | −∞ to +12 dB. Click the dB readout to type; right-click for MIDI Learn.                                     |
| 13  | Mute / Solo / Phase | M (red), S (blue), Ø (yellow). Solo is solo-in-place and additive.                                          |
| 14  | Bus assigns         | Right-click the fader area for the bus menu.                                                                |
| 15  | Meters              | Level meter (right of the fader): pre-fader input while monitoring (IN), post-fader output on playback. |
| 16  | Fader group         | Right-click the strip → **Fader group...** to join one of 8 groups. A coloured **G1…G8** chip appears in the name row.  |
| 17  | Gate                | Between Insert and EQ. Click the lamp to engage or bypass. Click **GATE** to open the metered threshold fader and **ATK** and **REL** knobs. |

### Fader groups

Assign a strip to one of eight fader groups (right-click the strip → **Fader group...** → *Group 1–8*, or *None* to leave). Members of a group move together: dragging any member's fader — or moving it from a control surface or MIDI — shifts every other member by the same dB amount, so the group's relative balance is preserved. The lowest-numbered track in a group is the **master** and shows a filled chip; the rest show an outlined chip in the same colour. Moving tracks in the tape strip can make another member the lowest-numbered one, and so the master. Groups link the **fader only** — mute, solo, and pan stay per-track — and a group can span banks and buses. Group membership is saved with the session.

## The channel strip — RECORDING stage

![Same strip in RECORDING stage with the input block visible.](docs/images/np-04-channel-strip-recording.png)

| #   | Name             | Description                                                                                                   |
| --- | ---------------- | ------------------------------------------------------------------------------------------------------------- |
| 1   | I/O button       | The track's mode and inputs. Click it for the input settings: **Mode** (**Mono**, **Stereo** or **MIDI**), then the audio inputs, or the MIDI port, channel and output. **In N (follow)** matches input N to track N. |
| 2   | ARM / IN / PRINT&nbsp;·&nbsp;FREEZE | ARM marks for record. IN enables input monitoring. PRINT (audio track, empty or armed) commits EQ + comp + insert to the recorded file. On a track that holds a take and is not armed, and on MIDI tracks, the button is FREEZE: render to audio + bypass the DSP to save CPU. |
| 3   | Activity lamp    | In a MIDI track's input settings: blinks green when MIDI arrives on the chosen channel.                       |

## The bus strip

![Bus strip callouts.](docs/images/np-05-bus-strip.png)

| #   | Name           | Description                                                              |
| --- | -------------- | ------------------------------------------------------------------------ |
| 1   | Name           | Right-click to rename.                                                   |
| 2   | Tone EQ        | HPF, then LF shelf / MID bell / HF shelf, ±9 dB per band.                |
| 3   | Bus compressor | Multi-Comp 2's Bus mode. Threshold, ratio, attack, release (with Auto), make-up, and a row of gain-reduction lamps. |
| 4   | Pan            | Same equal-power law as channel strips.                                  |
| 5   | Fader          | −∞ to +12 dB.                                                            |
| 6   | Mute / Solo    | Same additive solo-in-place rule as channels.                            |
| 7   | Peak meter     | Post-fader L/R.                                                          |
| 8   | VU meter       | Post-fader stereo RMS with a 300 ms time constant and 0 VU at −18 dBFS RMS. |

## The master strip

![Master strip callouts.](docs/images/np-06-master-strip.png)

| #   | Name                  | Description                                                                                      |
| --- | --------------------- | ------------------------------------------------------------------------------------------------ |
| 1   | Program EQ            | Tube-saturated low + high program EQ. Click the left status light to bypass/engage, click **EQ** to open the editor, or right-click anywhere for the EQ menu (reset, open editor). |
| 2   | Master bus compressor | Multi-Comp 2's Bus mode, as on the buses, typically used slower. Click the left status light to bypass/engage, click **COMP** to open the editor, or right-click anywhere for the COMP menu (reset, open editor). |
| 3   | Tape saturation       | Reel-to-reel model, anti-aliased internally at a fixed rate rather than following the global Effect Oversampling setting. Click the left status light to bypass/engage, click **TAPE** to open the editor, or right-click anywhere for the TAPE menu. |
| 4   | Master fader          | −∞ to +12 dB.                                                                                    |
| 5   | Mono                  | Sums L+R to mono on both legs for phase / single-speaker checks.                                 |
| 6   | Peak meters           | Post-output L/R.                                                                                 |
| 7   | VU meters             | Post-output stereo RMS with a 300 ms time constant and 0 VU at −18 dBFS RMS.                          |
| 8   | GR lamps              | Master compressor gain reduction, on the row of lamps under the compressor's controls.           |

## The AUX view

![One aux lane shown full-width.](docs/images/np-07-aux-view.png)

| #   | Name                | Description                                                                         |
| --- | ------------------- | ----------------------------------------------------------------------------------- |
| 1   | Lane selector       | Aux 1 / 2 / 3 / 4 buttons across the top.                                           |
| 2   | Name                | Double-click the lane title to rename.                                              |
| 3   | Mute / Return fader | Mute the entire lane; fader sets return-into-master level.                          |
| 4   | Insert slot         | One plugin or one hardware insert per lane.                                         |
| 5   | Output meter        | Pre-master return level.                                                            |
| 6   | Sources panel       | Every channel's send to this aux, with its level and a small meter; ones not sending dim. |

## The MASTERING view

![The MASTERING page: the loading buttons, the transport and loudness row, the waveform and the four modules.](docs/images/np-08-mastering-view.png)

| #   | Name              | Description                                                                                 |
| --- | ----------------- | ------------------------------------------------------------------------------------------- |
| 1   | File picker       | Load a stereo WAV, AIFF, or FLAC; **Load latest mixdown** loads `mixdown.wav` from the session folder, or `bounce.wav` if there is none. |
| 2   | Transport         | Rewind, **Play** and **Stop** for the loaded file, and its clock. Recording is disabled in this stage. |
| 3   | Waveform          | Stereo overview with the playhead.                                                          |
| 4   | 5-band digital EQ | Low shelf / 3 peaks / high shelf, ±12 dB per band.                                          |
| 5   | Multiband compressor | Multi-Comp 2's Multiband mode: four bands with independent dynamics controls. |
| 6   | Brickwall limiter | True-peak, 4× oversampled lookahead (see the mastering chapter).                            |
| 7   | Phase module     | Post-limiter correlation, coherence, timing and mono compatibility by frequency band.       |
| 8   | Loudness readouts | True Peak (4× oversampled) and momentary, short-term and integrated LUFS (BS.1770), with **Reset I** and the loudness **Target** beside them. |
| 9   | Export master…    | Renders the chain offline to a stereo file.                                                 |

## The tape strip

![Tape strip with regions, markers, and brackets.](docs/images/np-09-tape-strip.png)

| #   | Name               | Description                                                     |
| --- | ------------------ | --------------------------------------------------------------- |
| 1   | Ruler              | Bars and beats. **Left-click to move the playhead**; right-click for tempo / loop / punch / markers. |
| 2   | Region             | Audio or MIDI clip. Drag to move, drag the edges to trim.       |
| 3   | Region edge handle | Trim handle. Hold Cmd to nudge by snap.                         |
| 4   | Marker             | Drop with **M**, drag to move, right-click to rename or delete. |
| 5   | Loop bracket       | Set with **[** / **]** or from the ruler's right-click menu; loop turns on once the in point sits before the out point. Drawn hollow while loop is off. |
| 6   | Punch bracket      | Set with **Shift+[** / **Shift+]** or from the ruler's right-click menu; punch turns on once the in point sits before the out point. Drawn hollow while punch is off. |

**Left-click anywhere on the timeline moves the playhead there** (the ruler or empty track space). Regions still respond to clicks — click to select, drag a body to move, drag an edge to trim — and **double-click a region to open the full editor**. Click a track's name in the left column to select that track and bring its strip into the mixer; **Shift+click** or **Cmd/Ctrl+click** more names to select several tracks, and right-click a name for a menu that edits every region on the selected tracks. Double-click the name to rename the track, or drag it up or down to move the track to another row. Everything else (split, delete, set tempo, set loop / punch) is on the **right-click** menu.

## The audio region editor

![Region editor modal.](docs/images/np-10-region-editor.png)

| #   | Name              | Description                                                                     |
| --- | ----------------- | ------------------------------------------------------------------------------- |
| 1   | Waveform          | Region content, with the source-file context dimmed before / after trim points. |
| 2   | Fade handle       | Drag in from each edge to set fade-in or fade-out length.                       |
| 3   | Trim handle       | Region in / out trims (non-destructive).                                        |
| 4   | Gain line         | Drag for −24 to +12 dB region gain.                                             |
| 5   | Edit-mode toolbar | Grab / Range / Cut / Draw. **G** = Grab, **R** = Range, **C** = Cut. (Tempo is edited by right-clicking the main timeline ruler, not from here.) |
| 6   | Take lanes        | One lane per take under the regions, newest at the top, on a track with takes. Click or drag in a lane to put that take on the track; each lane has a solo button (**S**) and **Delete**. |

## The piano roll

![Piano roll modal.](docs/images/np-11-piano-roll.png)

| #   | Name            | Description                                                                       |
| --- | --------------- | --------------------------------------------------------------------------------- |
| 1   | Keyboard        | Labels C rows with pitch names.                                                   |
| 2   | Note grid       | Click an empty cell to create a note at the active velocity.                      |
| 3   | Selected note   | Highlighted in the grid; **Vel: N** appears in the status bar. Drag to move; drag edges to trim. |
| 4   | Velocity strip  | Drag the per-note bars to set velocity per note.                                  |
| 5   | CC lane         | Pick a controller with **L**; draw events with the mouse.                         |
| 6   | Scale highlight | Set root + mode with **S**. Rows outside the scale are dimmed in the grid.        |

\newpage

# Getting started

If you have just downloaded Dusk Studio and want to be recording rather than
reading, [QUICKSTART.md](QUICKSTART.md) is the five-minute version of this
chapter. Everything below is the long form.

## System requirements

- **Linux**: PipeWire (recommended) or ALSA. Dusk Studio talks to the PipeWire graph directly through its own backend, so the client shows up as "Dusk Studio" and reports its node latency to the graph; ALSA reaches the raw hardware for exclusive low-latency use. By default, an X11 display is required: on a Wayland desktop this means XWayland (present and enabled by default on GNOME and KDE; compositors like sway, niri and labwc can run without it - enable it there, or Dusk Studio will refuse to start with a message pointing here).
- **Experimental native Wayland**: source builds with shared Wayland embedding support can opt in with `DUSKSTUDIO_NATIVE_WAYLAND=1 DuskStudio`. The main window can run without Xwayland. Desktop launchers must supply an activation token to bring an existing window forward; terminal launches without one remain subject to the compositor's focus policy. X11 plug-in editors still need Xwayland and open in separate windows. Without it, opening one shows **Plug-in editor needs Xwayland**: "Enable Xwayland to open this plug-in's editor. Audio processing can continue without it." The released configuration continues to use Xwayland.
- **macOS**: 11 (Big Sur) or later, Apple Silicon. The released DMG includes the out-of-process plugin sandbox while retaining this deployment target.
- **Windows**: Windows 10 or later, ASIO driver recommended.
- **The notepad** needs OpenGL 3. The Windows installer includes a CPU-based
  Mesa llvmpipe renderer and the packaged application selects it automatically,
  so the notepad also works in virtual machines, Remote Desktop
  sessions, and systems whose basic display adapter offers only OpenGL 1.1.
  Source builds on Windows and builds on Linux or macOS continue to use the
  display's OpenGL driver. An unsupported driver is refused cleanly and the
  rest of the application remains available. The packaged renderer applies to
  every OpenGL surface in Dusk Studio, including third-party plugin editors,
  and uses the CPU. On a machine with a vendor OpenGL 3 driver, an advanced
  user can remove `opengl32.dll` and `libgallium_wgl.dll` from the installation
  folder to restore hardware OpenGL; repairing or reinstalling Dusk Studio
  restores the software fallback.
- **If the notepad ever takes Dusk Studio down with it**, it will not do so twice. A graphics driver that ends the application while the notepad is drawing its first frame leaves a marker behind, and the next launch refuses the notepad and names the renderer that did it. Upgrading to the packaged llvmpipe renderer automatically clears a marker written by an older release; markers created afterward remain guarded even if the renderer changes again. After any other graphics-driver change, delete the `notepad-first-frame` file in Dusk Studio's configuration folder to retry. Any build that encounters Mesa's GL-on-D3D12 OpenGL Compatibility Pack refuses it because it is known to end the application; install the graphics vendor's OpenGL driver instead. To keep the notepad switched off permanently, set `notepad_enabled=0` in `app-config.properties` in that same folder.

Any modern multi-core CPU (Intel, AMD, or Apple Silicon) is sufficient for a 24-track session at 48 kHz. With **Multicore DSP** set to Auto (the default — see the *Audio* tab under *Settings → Settings...*), the channel-strip work is shared across the available cores, so lower-power multi-core machines handle larger sessions more comfortably. The EQ on every channel and the master EQ are oversampled when **Effect Oversampling** is raised, which costs CPU, most at 4× (keep it at 1× on low-power machines). The master EQ runs oversampled at 1× too below 88.2 kHz, and the compressors always run at their own 2×.

## Installing Dusk Studio

Beta builds are **ad-hoc signed on macOS and unsigned on Windows**: no Apple Developer ID and no Windows Authenticode certificate is configured, so macOS Gatekeeper and Windows SmartScreen warn on first launch. The warning is expected and the bypass is quick, under 30 seconds per OS, but it is required the first time.

The source on GitHub is GPL-3.0; anyone who prefers to skip the warning can build from source.

### Linux (tarball)

1. Download `dusk-studio-<version>-Linux-<arch>.tar.xz` from the Patreon post or the private releases repo.
2. Extract it in the download folder:
   ```bash
   tar xf dusk-studio-*-Linux-*.tar.xz
   ```
   This unpacks a `dusk-studio-<version>-Linux-<arch>/` directory holding a portable `DuskStudio/` program folder plus `install.sh`.
3. Run it in place — no install required:
   ```bash
   cd dusk-studio-*-Linux-*
   ./DuskStudio/DuskStudio
   ```
4. Or install it for a menu entry, a `DuskStudio` launcher on your `PATH`, and the `session.json` file association:
   ```bash
   ./install.sh                # user install to ~/.local (no root)
   sudo ./install.sh --system  # system-wide to /opt + /usr/local
   ```
   Remove a previous install with `./install.sh --uninstall` (add `sudo` for a system install).

No signing dance. Linux desktops run the binary directly.

### macOS (DMG / .app)

Current beta DMGs are not notarized. On recent macOS releases, the first-open approval is in System Settings rather than the app's right-click menu.

1. Double-click the downloaded `dusk-studio-<version>-macOS-arm64.dmg` to mount it.
2. Drag **DuskStudio.app** onto the **Applications** shortcut in the DMG window.
3. Open **DuskStudio.app** from Applications once. macOS shows *"DuskStudio" Not Opened - Apple could not verify "DuskStudio" is free of malware*. Click **Done** (not Move to Trash); the attempt is what unlocks the next step.
4. Open **System Settings → Privacy & Security** and scroll to the **Security** section.
5. Next to *"DuskStudio" was blocked to protect your Mac*, click **Open Anyway**.
6. In the *Open "DuskStudio"?* dialog, click **Open Anyway**.
7. Approve with Touch ID or an administrator password.
8. Dusk Studio then asks for microphone access. The window opens behind the prompt with playback working, and until you answer the transport bar says **Waiting for microphone access. Answer the macOS prompt to record.** Click **Allow** and the input is added straight away, as long as nothing is playing, recording or bouncing and you have not picked a device in the **Audio** tab under **Settings → Settings...** in the meantime; otherwise choose the input there. If you click **Don't Allow**, Dusk Studio opens no input and the transport bar says **Microphone access is off. Allow Dusk Studio in System Settings > Privacy & Security > Microphone to record.** Turn it on there later, then quit and reopen Dusk Studio.
9. Subsequent launches work normally; macOS only asks once per build.

With a network share or an external disk mounted, macOS also asks whether Dusk Studio may access files on a network volume, or on a removable volume, the first time you open a file browser (**Open**, **Save As**, **Import**): the browser lists those volumes among its places. The browser's panel opens empty behind the prompt and shows its folder once you answer, whichever answer you give; **Cancel** and **Esc** work in the meantime. macOS asks this once per build too.

If you later install a newer build (different binary hash), the bypass dance repeats once for that new build.

**If the icon shows in the Dock but the app never opens (and you have to force-quit):** you are almost certainly launching it from the mounted DMG or your Downloads folder. An ad-hoc-signed app run from a quarantined location can hang at launch on Apple Silicon. Fix: make sure **DuskStudio.app** is in `/Applications` (step 2) and launch it from there - not from the DMG. If it still hangs, clear the quarantine flag in Terminal, then launch again:

```bash
xattr -dr com.apple.quarantine "/Applications/DuskStudio.app"
```

### Windows (MSI installer)

Windows SmartScreen blocks unsigned MSIs by default. The bypass is one click but it's hidden behind a small link.

1. Double-click the downloaded `dusk-studio-<version>-Windows-x64.msi`.
2. SmartScreen shows: *"Windows protected your PC"* with a **Don't run** button.
3. Click the small **More info** link near the top of the dialog. SmartScreen expands to show *"App: dusk-studio-<version>-Windows-x64.msi / Publisher: Unknown publisher"*.
4. A new **Run anyway** button appears at the bottom — click it.
5. The MSI installer runs normally. Accept the install location (`C:\Program Files\Dusk Studio` by default) and finish. Windows asks for administrator permission, because Dusk Studio is installed for every account on the PC.
6. Launch Dusk Studio from the **Start menu** (under *Dusk Studio*) or the **desktop shortcut** the installer creates. Every account on the PC gets both, and the uninstall entry (listed as *dusk-studio* in **Settings > Apps**) is there for every account too.

**Upgrading from 0.13 or earlier.** Those installers registered Dusk Studio for the account that installed it only, and Windows cannot upgrade that install to one for every account. Uninstall *dusk-studio* from **Settings > Apps**, signed in as the account that installed it, then run the new installer. Your sessions and settings are kept. If the earlier copy is in the default folder and you skip this step, the installer stops and says the same.

Windows SmartScreen treats every new MSI hash as untrusted on first download; reputation builds up across installations over time but reset on every new release. The MORE INFO → RUN ANYWAY two-click bypass is consistent across builds.

Non-ASCII Windows paths are supported throughout these workflows. Dusk Studio and its plugin-host helper can run from a custom install folder containing Unicode characters; profile, configuration, and temporary folders are resolved without narrowing their names; and MP3 bounces can be written to Unicode directories and filenames.

### Verifying your download

Every release ships one `SHA256SUMS` file covering every asset - both Linux tarballs, the macOS DMG, the Windows MSI and `MANUAL.pdf`. Download it next to whichever file you grabbed. `--ignore-missing` checks the files you actually have instead of failing on the ones you skipped:

```bash
# Linux + macOS
shasum -a 256 --ignore-missing -c SHA256SUMS
```

```pwsh
# Windows PowerShell
Get-FileHash -Algorithm SHA256 dusk-studio-*-Windows-x64.msi
# Compare against that file's line in the published SHA256SUMS.
```

From 0.14 on, `SHA256SUMS` ships with a detached OpenPGP signature, `SHA256SUMS.asc`. The public key that made it is not a release asset: it is kept in the source repository at `packaging/release-signing.pub`, so download it from the tag that matches your release. Before you import the key, compare its fingerprint with the one printed on the project site. Import only if the two agree, then check the signature before you check the hashes:

```bash
VERSION=X.Y.Z   # the release you downloaded; Settings → About Dusk Studio shows it
curl -fsSLO "https://raw.githubusercontent.com/dusk-audio/dusk-studio/v$VERSION/packaging/release-signing.pub"
gpg --show-keys --with-fingerprint release-signing.pub
# Compare the fingerprint line with the one published on the project site.
gpg --import release-signing.pub
gpg --verify SHA256SUMS.asc SHA256SUMS
```

The checksums tell you the download arrived intact. The signature is what tells you the checksums came from us, so a signature that does not verify matters more than a hash that does.

Verification protects against a bit-flipped download or a man-in-the-middle attack on the release attachment.

## First launch

On first launch Dusk Studio opens a blank session named `Untitled`, or `Untitled 2` when the first folder contains a saved session, recovery file, notes, MIDI recovery files or backups. The window is divided, top to bottom, into:

- A thin menu bar (File, View, and Settings).
- A row of large coloured buttons for the four stages: **RECORDING**, **MIXING**, **MASTERING**, **AUX** (keys **Cmd/Ctrl+1–4**).
- A bank selector (only visible when the window is too narrow to show all 24 channel strips at once).
- The transport bar.
- The tape strip (the timeline view), collapsed by default.
- The console view, showing the 24 channel strips (paged when the window is too narrow for all of them), 4 buses, and the master strip.

Press **RECORDING** to focus the channel strips on input routing and arm controls. Press **MIXING** to focus them on send levels and inserts. Press **MASTERING** to load a finished mix and run it through the mastering chain. Press **AUX** to see the four aux lanes, their inserts, and their send sources.

## Configuring audio

Open **Settings → Settings...**, then select the **Audio** tab to choose your audio device. The tabs across the top open General, Audio, Control Surface, MIDI Bindings, MIDI Sync, SFZ Library, Plug-ins and Appearance. The panel remembers the last tab while Dusk Studio is open.

### Appearance

Choose **Dark** or **Light** under **Theme**. Dark uses the graphite background and is the default. Light uses a soft blue-grey background with dark labels and outlines around the buses.

The **Recent Sessions** and **New Session** screens use your saved theme when Dusk Studio starts. **Keyboard Shortcuts**, the audio and MIDI editors, the virtual keyboard, **SFZ Manager**, alerts, freeze and master export dialogs also follow the theme.

On the console, the theme applies to the channel EQ and its graph, menus, the track input selector, insert picker, **BUS EQ**, **AUX** sends and hardware insert dialog. The **MASTERING** and **AUX** stages stay dark.

The tape strip follows the theme in both of its forms: the names, ruler, rows and regions of the expanded **TIMELINE**, and the mini timeline it collapses into.

In Light mode, use **Light background** to choose a colour or type a six-digit hex value. Settings, the console, the timeline, the transport bar and the menu bar row above it update as you adjust it. Dusk Studio lightens dark colours to keep labels readable. **Reset colour** restores the blue-grey background. Dusk Studio remembers the theme and colour on this machine.

### General

- **UI scale**: a global zoom factor for the entire interface. The interface previews changes live while you adjust the slider; the final value is saved per-machine when you release it. On macOS the window keeps its size on screen: zooming in never makes it grow, so a large scale on a small window gives the console less room rather than pushing the window past the display. On Linux and Windows the window keeps the console's minimum size at every scale, so zooming in on a small window can make it grow.
- **Expand tape strip by default**: show the tape strip on every app launch. Per-machine; takes effect on next launch.
- **Follow playhead by default**: start the timeline and the audio / MIDI editors with Chase engaged, so the view scrolls to keep the playhead in sight during playback. Per-machine; takes effect on next launch.
- **Playhead on Stop**: where the playhead lands when you press Stop. **Return to where play or record started** is the default: the playhead goes back to where playback or the take began, or to where you last moved it during playback, so Play hears the take you just made. A punch take begins at the punch-in point and a loop take at the loop start; count-in and pre-roll do not count. The other choices are **Stay where it is (pause)**, **Return to start (rewind to 0)** and **Return to last clicked point**. Pressing Stop while already stopped returns to bar 1 whatever this says. Per-machine; takes effect immediately.
- **MIDI soft takeover (pickup)**: when on, a knob or fader bound with MIDI Learn stays dormant until the physical control crosses the parameter's current position, instead of snapping the parameter on first touch. Applies to continuous mixer targets (faders, pans, sends, EQ, comp, master); plugin-parameter bindings always track directly. Per-machine; takes effect immediately.
- **Autosave every**: the crash-recovery autosave cadence, 15 seconds to 5 minutes (default 2 minutes; saved intervals are kept). Per-machine; applies when the Settings panel closes.
- **Scan plugins on startup**: re-run the plugin scanner every time Dusk Studio launches. Off by default; large plugin collections take 10–30 seconds to scan.

### Audio

- **Device**: lists every backend driver Dusk Studio detected. On Linux, PipeWire graph nodes appear under "PipeWire"; ALSA devices appear separately. On Windows, ASIO is preferred and selected by default when an ASIO driver is present; if none is installed, Dusk Studio falls back to "Windows Audio (Exclusive Mode)" for low latency, then shared "Windows Audio", then "DirectSound". Install your interface's ASIO driver (or ASIO4ALL) for best latency. Changes apply immediately — there is no Save button — and the device you pick is remembered across restarts (per machine, not per session).
- **Sample rate**: any rate the device supports. 44.1 kHz, 48 kHz, 88.2 kHz, 96 kHz are common. A session remembers the rate its audio was made at: opening it tries to switch the device to that rate automatically, and Dusk Studio warns if it can't (or if you change the rate mid-session) — recorded tracks play at the wrong speed and pitch until the device runs at the session's rate.
- **Block size**: smaller blocks give lower latency but cost more CPU per sample. 256 or 512 samples is a good starting point.
- **What is saved for next time**: on PipeWire, the rate and block size you pick in Settings, even while the graph runs at others. Opening a session saves its sample rate only if PipeWire switches to it. The other backends save the rate and block size the device opened at, which a driver can round from the ones you picked.
- **On PipeWire** the graph has the last word on rate and block size: Dusk Studio asks for the ones you pick and follows the graph's actual clock. While the graph runs at another rate or block size than the saved one, the list shows the saved one as selected and names the running one beside it: **48000 Hz (saved; now running 44100 Hz)**. Pick the running one from the list to save it instead. The running block size shown updates once playback and recording have stopped. If another application or a PipeWire setting moves the graph to another block size or rate while Dusk Studio runs, it follows; see [Audio device changes rate or block size mid-session](#audio-device-changes-rate-or-block-size-mid-session). A move like that leaves the saved setup alone, so Dusk Studio asks for that again next time.
- **Periods (Linux/ALSA only)**: how many buffers the ALSA driver keeps in flight. Two is the lowest-latency safe value; three or more is more robust on a busy machine.
- **Active output channels**: the master mix uses outputs 1-2. If your interface has more outputs, tick the extra pairs here to open them — each pair then becomes selectable as an aux lane's **Output** (a headphone / cue feed). Off by default; the master stays stereo until you enable more.
- **Main output**: which physical pair the master mix goes to. **1-2 (default)** in most rigs; move it to another pair (e.g. when you want outputs 1-2 free for a control-room or cue feed). Only pairs the device currently has open are listed. If an aux lane is routed to the same pair as the master, the two sum on that pair.
- **Rescan devices**: re-enumerates every backend and every MIDI port, useful if you plugged in a USB interface after launch. MIDI port enumeration waits until the transport stops. MIDI controllers on Linux do not need it; see [MIDI hot-plug](#midi-hot-plug).
- **First launch only**: with nothing saved yet, Dusk Studio picks an input device alongside the output when the backend offers one, so recording works without a trip to this panel first. It never touches a configuration you have already made: if you chose no input on purpose, it stays that way. If the device will not open with that input (a capture device on another card can refuse the output's sample rate, or be busy), Dusk Studio reopens the output on its own so playback keeps working, and when that output has no inputs of its own the transport bar says **No input device. Choose one in Settings > Audio.** until you pick one here. If even the output will not reopen, you get the same warning as when [no audio device opens at startup](#audio-device-in-use-or-wont-open-at-startup). At startup, when an open that pairs the output with an input fails as a whole, Dusk Studio opens that output on its own rather than leaving you with no device. On macOS the input waits for the microphone prompt: the output opens first, and the input follows once you click **Allow** (see the macOS steps under [Installing Dusk Studio](#installing-dusk-studio)).

- **Effect Oversampling**: 1×, 2×, or 4×. Defaults to 1× (native). Raises the internal sample rate of every channel EQ and of the master EQ. The master EQ's modelled networks run at 88.2 kHz or more whatever **Effect Oversampling** is set to: at 44.1 and 48 kHz they run at 2× at the 1× setting as well, so there only 4× raises them. Reduces aliasing on saturation stages at the cost of CPU, most at 4×. Each oversampled channel EQ stage adds about half a millisecond of delay at 2× and 4×. The master EQ delays the mix by 69 samples at 44.1 and 48 kHz at every setting, and from 88.2 kHz by 11 samples at 1× and 69 at 2× and 4×. Delay compensation is told of every one of these delays: it keeps tracks, buses and aux returns lined up, bounces trim them out, and a take recorded with **PRINT** on is placed without them. The compressors, the bus EQ, the master tape and the mastering chain ignore this setting: every compressor is Multi-Comp 2 and always runs at the plug-in's own 2× (see *Compressor* under The channel strip), the bus EQ is never oversampled, the tape anti-aliases locally at a fixed internal rate, and the mastering EQ and limiter always run at 4×.
- **Render quality**: **High (4× oversampling)** is the default for offline bounces, mixdowns, stem bounces, master exports and track freezes. **Match playback (faster)** uses the session's current **Effect Oversampling** setting instead, reducing work at 1× or 2×; at 4× it is the same quality. Render speed still depends on the processors in the session. Saved per-machine. Realtime hardware bounces always use the playback settings.
- **Multicore DSP**: spreads the per-block DSP of the 24 channel strips across several CPU cores instead of running them all on the single audio thread. **Auto** (default) uses *cores − 2* worker threads on machines with 4 or more cores — leaving one core for the interface and one for the operating system — and falls back to single-core on smaller machines. **Off** forces the single-core path; you can also pin an explicit worker count. This is a **per-machine** setting: it is stored on this computer and is **not** saved in the session, so a project made on a many-core workstation will not overload a smaller machine (a 4-core Raspberry Pi 5, say) when you open it there. The bus, aux, and master stages always run on the audio thread; only the channel strips fan out, and on a quad-core machine that heavy strip work runs roughly three times faster. Hosted plugins on those strips process on the worker threads too; in the unlikely event a specific plugin misbehaves with this enabled, switch it Off. In each block the strips with work to do are shared out over the audio thread and the worker threads, one thread per strip until every thread has some, and a worker thread left without one stays asleep. A block in which only one strip has work to do, or none has, runs on the audio thread alone, and every worker thread stays asleep. With the transport stopped, a strip has work when its track monitors input that is not silent or has just fallen silent, while a filter's tail or the compressor's release runs out, and in every block when it is a MIDI track with a plug-in loaded or a monitored audio track with a plug-in in its insert.
- **Recording offset**: a manual correction, in samples, subtracted from where each newly recorded audio take is placed on the timeline. Use it when your monitoring path adds a round-trip delay that isn't already reported — analog converters, an external effects loop, or a plugin that under-reports its latency — so what you played lands back in time instead of slightly late. A positive value pulls takes earlier; the take is never moved before sample 0 — a take that would land entirely before it is discarded with a warning. It affects **audio** takes only — MIDI is captured with no converter delay and is left where it was played. **To calibrate**: route your interface's output back into an input (a physical loopback cable, or the same converter you monitor through), record the metronome click for a few bars, then open the take in the audio editor and read off, in samples, how far the recorded click sits after the beat it should land on. Type that number and press Enter, or use **-** and **+** to change it one sample at a time. Values are limited to -192,000 through 192,000 samples. The value is **per-machine** — it describes this desk's I/O latency, not the session — and applies to the next take, no restart needed.
- **Run Self-Test...**: runs Dusk Studio's headless audio engine against a synthetic test signal and reports pass/fail. The suite includes a determinism check that the multicore mix matches the single-core mix sample-for-sample (within floating-point rounding). As with the bindings panel, the settings panel steps out of the way while the self-test is open and comes back when you close it.

### Control surface

- **MCU Control Surface Input** and **MCU Control Surface Output**: pick the MIDI ports your Mackie Control surface is connected to. Selecting both enables motorised-fader feedback and LED state mirroring.

### MIDI bindings

A single button opens the **MIDI Bindings** panel, which lists every CC-to-control mapping you have learned. You can remove any binding, clear them all, or export and import a binding preset as JSON. The settings panel steps out of the way while it is open and comes back when you close it.

### MIDI sync

- **Sync source input**: the MIDI input port to chase Clock or MTC from. Choose `(none)` to disable chase.
- **Chase transport (Start/Stop)**: enables transport chase on MIDI Start (FA) and Stop (FC).
- **Sync output**: the MIDI output port to emit Clock or MTC on.
- **Emit clock**: emit 24 PPQN MIDI Clock when Dusk Studio is playing.
- **Chase MTC**: chase SMPTE position from incoming MIDI Time Code quarter-frame messages.
- **Emit MTC**: emit MTC quarter-frame messages.
- **MTC frame rate**: 24, 25, 29.97 drop-frame, or 30 frames per second.

All seven are saved with the session, so a project that syncs to an external clock reopens ready to sync.

### SFZ Library

**SFZ download location** shows the folder used for downloaded instrument packs. **Change folder...** lets you select an existing folder on this computer or an external drive. With **Move existing installed packs** unchecked, only future downloads use the new folder; existing packs remain available from their previous folders.

Check **Move existing installed packs** before changing folders to relocate the current library too. Unload managed instruments first. Dusk Studio copies and verifies the packs before removing their originals, and keeps their portable session references intact. If an original changes during the move, its files are kept and a diagnostic explains the result; check both locations before removing either copy yourself. Recording or rendering pauses the operation, including final verification; resume or cancel it from this tab afterwards. A removal already in progress finishes for the current pack. Once the new location is saved, pausing or cancelling keeps it active and preserves any originals awaiting cleanup. An unavailable external drive is reported rather than replaced with an empty local library. Reconnect it to use its instruments, or choose another folder for future downloads.

### Plug-ins

**Add folder...** adds a custom plug-in search folder for this computer. CLAP, VST3 and LV2 scans include its subfolders as well as the standard platform locations. Added folders are remembered across restarts; adding the same folder again keeps one entry. Audio Units use macOS registration independently of this list.

Choose **Scan plugins** to discover newly installed plug-ins. The scan can be cancelled, keeping completed results, and Settings returns after its completion notice closes. **Remove** takes a folder out of future scans without deleting files or unloading a plug-in already in use. Restart Dusk Studio after removing an LV2 folder to clear its loaded discovery metadata. Unavailable folders stay in the list; reconnect them before scanning.

\newpage

# The interface

## Window layout

The window is structured as a stack of horizontal bands.

```
┌───────────────────────────────────────────────────────┐
│ File   Settings              Session name      CPU…   │  Menu bar
├───────────────────────────────────────────────────────┤
│  RECORDING   MIXING   MASTERING   AUX                 │  Stage selector
├───────────────────────────────────────────────────────┤
│             1-8          9-16          17-24          │  Bank selector (1080p)
├───────────────────────────────────────────────────────┤
│ ◀◀  ▶  ▶▶  ●  ⟳  ◉   CLK ♩=120 4/4 00:01:23         │  Transport bar
├───────────────────────────────────────────────────────┤
│  ▾ TIMELINE                                            │  Tape strip toggle
├───────────────────────────────────────────────────────┤
│                                                       │
│      [ ConsoleView, AuxView, or MasteringView ]       │
│                                                       │
└───────────────────────────────────────────────────────┘
```

The bank selector appears only when the window is too narrow for all 24 strips, and it pages the console by whatever does fit — as few as three strips on the narrowest window, never more than eight pages. At 1902 px of console width or more (the normal maximized 1920×1080 layout at 100% scaling), the console uses its EightUp density and the three pages are `1-8`, `9-16`, and `17-24`. Each button names its range when space permits: in compact layouts the label is the bare range, `1-3`; at full size it reads `BANK 1  (1-8)`. At the tightest button width only the page number is shown; its tooltip still gives the channel range. Wider windows eventually return to the comfortable strip spacing.

A control surface's bank is a separate, fixed axis: eight strips at a time, tracks 1–8, 9–16, or 17–24. In EightUp the screen pages and hardware banks align exactly. At other window widths they remain separate axes but stay in step: picking a page moves the surface to the bank holding that page's first track, and **Bank Left** / **Bank Right** on the surface moves the page to the one holding that bank's first track. When every strip fits on screen there is no page to pick, so the surface — and the bank-relative MIDI bindings that follow it — stays where you left it.

Modal dialogs (audio settings, plugin picker, region editor, piano roll, import target picker) appear centered over a darkened workspace. Press **Esc** or click outside the modal to dismiss.

The Startup dialog, audio editor, piano roll, Settings, SFZ Manager and Notepad can display Chinese, Japanese and Korean text using fonts installed on your computer. If a character has no available font, it appears as a replacement mark. Hebrew and Arabic names read right to left in the Startup dialog, audio editor, piano roll, mini timeline strip and SFZ Manager, with Arabic letters joined. A name too long for its space keeps its first letters. Text fields and the Notepad keep the order you typed.

The readout in the menu bar's right corner shows the device state (`Audio: 48 kHz 5.3 ms`) and the engine load (`DSP: 12% (0/0)`). The parenthesised pair shows engine-side overruns / backend (driver) xruns. The first counts blocks whose processing took longer than one buffer's audio duration. Device buffering can absorb a late block, so an engine overrun alone does not establish an audible dropout. The second counts stream underrun, overrun or recovery events reported by the audio backend.

The segment turns red when the backend counter is non-zero, whatever the other readings show: the audio backend reported a stream disruption. It turns amber when the engine counter is non-zero and the backend counter is zero, when load passes 85%, or when the `RT` or `STALL` count described below appears. Amber marks a risk, not a reported disruption. Neither counter measures whether a dropout was audible. **Double-click the DSP readout to reset the counters** so you can watch for fresh events; the segment returns to its normal colour unless load is still above 85%.

On Linux the readout can also show `RT 1` (or a higher count). Under the limit RTKit and PipeWire set, a plug-in that holds a realtime audio thread for about 200 ms without a break has the system end Dusk Studio. Instead, the thread is moved to normal priority on the kernel's warning shortly before that, and the count says how many of those warnings came. A warning that reaches a thread not running at realtime priority moves nothing, but it is counted too. A Multicore DSP thread goes back to realtime priority by itself the next time the transport is stopped. The audio device's own thread stays at normal priority, so dropouts are more likely, until you open the device again in the **Audio** tab under **Settings → Settings...**. The double-click resets this count too.

The readout can also end in `STALL 1` (or a higher count). It counts the blocks held up by a plug-in that stopped responding while it processed audio: a block that waited more than 2 seconds for a Multicore DSP thread to finish its channel strips, and a block the audio thread runs itself that has still not finished after about 3 seconds. The audio stops for as long as each lasts. A terminal line beginning `[Dusk Studio/AudioEngine] DSP lane STALLED` (with how many blocks since the last such line) or `[Dusk Studio/AudioEngine] callback STUCK` says which it was. The double-click resets this count too. When the counts make the readout long, it takes room from the `Audio:` readout beside it, so a count is never the part cut off.

## The four stages

Only one stage is visible at a time. RECORDING, MIXING and AUX share the mix engine, so audio keeps flowing when switching among them. MASTERING has a separate playback path; entering or leaving it stops playback.

- **RECORDING** shows each channel strip's input source, arm button, monitor toggle, and "print" toggle (for whether EQ and compression are committed to the recorded file or kept live).
- **MIXING** replaces the input block with the channel's four aux send knobs. Inserts and EQ stay on screen.
- **MASTERING** swaps the console view for the mastering chain, including a file picker for loading a finished mix.
- **AUX** swaps the console view for the four aux return lanes, with a full-width view of each lane's plugin chain.

**Settings → Quickstart** opens the one-page quickstart that ships with the app, in whatever your system uses for text; it is greyed out and says so when that file is not installed.

Press **Cmd/Ctrl+1 / 2 / 3 / 4** to jump straight to RECORDING / MIXING / MASTERING / AUX. The bank selector has the plain number keys **1 through 8**, so a modified digit changes stage and a plain digit changes the visible page of strips. Hovering any tab or bank button shows its shortcut, and **?** opens a full keyboard-shortcut list (also under **Settings → Keyboard Shortcuts**).

Switching into or out of MASTERING force-stops the transport. The mix engine and the mastering engine cannot run at the same time. Changing stage also closes the notepad, saving it — the two cannot share the window. It closes an editor open over the page as well: a compressor editor, the master's tape editor, a channel strip's built-in unit editor or the piano roll, so none stays over the new page. A bank key leaves a strip's editor open, even when it banks that strip out of view.

## The transport bar

From left to right:

- **Stop** (■). Halts playback or recording and silences held notes in hosted
  instruments even when their tracks are muted or excluded by solo. Each note a
  MIDI region was playing gets its note-off first, so an instrument that
  ignores all notes off still stops it; then Stop sends all notes off, a
  controller reset, centred pitch bend and zero channel pressure on all MIDI
  channels. The playhead goes back to where playback or the take began, or
  wherever **Playhead on Stop**
  in Settings sends it. Press Stop again while stopped to return to bar 1. A stop
  that comes from MIDI clock or MTC chase leaves the playhead where the master
  stopped.
- **Rewind** (◀◀). Brief press jumps to the previous marker; if there is no previous marker, jumps to bar 1. Hold for more than 400 milliseconds to scrub backwards at 10× speed.
- **Play** (▶). Toggles play. If loop is enabled and the playhead is outside the loop region, the playhead snaps to the loop start before playback begins. A region plays at its level from its first sample; playback that begins inside a region fades in over 20 milliseconds so it does not click.
- **Forward** (▶▶). Brief press jumps to the next marker (no overshoot past the last one). Hold to scrub forward at 10× speed.
- **Record** (●). Toggles record. Requires at least one track armed.
- **Loop** (⟳). Toggles loop playback.
- **Punch** (◉). Toggles punch recording. Right-click to enable/disable pre-roll and post-roll and set their seconds.
- **Virtual keyboard** (⌨). Opens an on-screen MIDI keyboard — see below.
- **Notepad**. Opens the session notepad — see below.
- **Metronome** (♩). Toggles the click. Right-click to choose when it sounds: **Click while recording**, **Only during count-in**, which keeps it out of the take, and **Click while playing**. **Polyphonic clicks** in the same menu lets a click ring out under the next one.
- **C/I**. Toggles count-in (one bar of click before record starts).
- **BPM**. The tempo at the playhead (it follows tempo-map changes). Double-click it to set the tempo directly (in a session with tempo changes, this edits the change governing the playhead); you can also set it from the timeline ruler. **TAP** sets the starting tempo.
- **TAP**. Click on each beat; Dusk Studio averages the last four intervals and sets the tempo. A gap longer than two seconds starts a new tap sequence.
- **Time signature**. Click to choose from common signatures or enter a custom one.
- **Clock display**. Shows the current playhead position. Right-click to flip between **Bars.Beats.Ticks** (e.g. `5.2.120`) and **mm:ss.mmm** (e.g. `01:23.456`).
- **MIDI Merge**. Adds recorded MIDI to an existing region. Saved with the session, off by default and unavailable during a take. Each completed merged loop pass is one undo step while recording continues.
- **Tuner**. Opens a chromatic tuner that listens to the selected input.
- **▾ TIMELINE / ▴ TAPE**. Collapses or expands the tape strip below the console.

When the timeline is expanded, a toolbar row sits directly above the tape strip:

- **Snap**. Global grid snap toggle, with a resolution button beside it. When on, region drags, trims, pastes, marker / loop / punch / tempo moves snap to the chosen grid resolution.
- **−** / **+** / **Fit**. Timeline zoom out, in, and fit-to-window.
- **Chase**. When on, the timeline scrolls during playback to keep the playhead in view. Its launch default is set by **Follow playhead by default** in Settings. While recording the timeline always follows the playhead, Chase or not.

In compact mode (window narrower than 1850 pixels), `TIMELINE` becomes `▾` and the time-format toggle hides; right-click the clock display to flip format instead.

## The virtual keyboard

![The virtual MIDI keyboard, with the typing letter printed on each key it plays.](docs/images/vkb-01-virtual-keyboard.png)

The ⌨ button (or **K**) opens an on-screen MIDI keyboard. It belongs to the transport bar, not to any one view: it opens in any stage, with or without the piano roll. It appears as a MIDI source called **Virtual Keyboard (Dusk Studio)** in each track's MIDI input picker, and loading an instrument onto a track with no input bound selects it automatically and turns on **IN**, so the instrument is playable straight away.

Each key is labelled with the typing letter that plays it, and every C is labelled with its octave. **Oct -** / **Oct +** and the **Up** / **Down** arrows move the octave, **Ch -** / **Ch +** and **Left** / **Right** move the MIDI channel, and you can click or drag across the keys with the mouse for a glissando. While it is open, every letter and digit in its layout belongs to the keyboard rather than to the shortcuts — **P** and **R** play their notes instead of toggling punch and record, at any octave (shift the octave high enough that a key runs past the top of the MIDI range and it simply does nothing). Of the keys outside the layout it lets through what a dialog does, so **Space**, **Home**, **.**, **L**, **[** / **]** and **F11** keep driving the transport while the editing and track keys behind it, such as **Delete**, **A** and the bank digits, do nothing. **K** or **Esc** closes the keyboard, as do the ⌨ button and a click outside it. However it closes, the shortcuts work again at once, with no click on the window first.

## The notepad

A document editor for lyrics and session notes, opened from the transport bar.
There is one view, the **chart**, and you type straight onto it: formatting is
shown in place, headings use document typography, links are underlined, and
bullets, numbering, quotes, and clickable task boxes render as real document
elements. Use the toolbar or Ctrl+B / Ctrl+I to set the typing style at the
caret or format a selection; Ctrl+Z undoes and Ctrl+Y or Ctrl+Shift+Z redoes
both text and formatting. On macOS, Cmd works wherever Ctrl is listed for a
command, link activation included; word motion and word delete are the
exception and stay on Ctrl or Option. Numbered and bulleted lists continue when
you press Enter, and a second Enter on an empty list item returns to body text.
Ctrl-click an `http`, `https`, or `mailto` link to open it. Selection and
navigation follow the usual conventions: double-click selects a word,
triple-click a line, Ctrl+arrow jumps by word, Home, End, and Page Up/Down move
within the page, Ctrl+A selects everything, and cut, copy, and paste use the
system clipboard.

**Chords over lyrics.** Put the caret in the word a chord lands on and press
Ctrl+K, or use the chord toolbar button: a bracketed slot opens above that word.
Type the chord name and press Enter to commit it, Esc to cancel, or commit an
empty name to remove it. The slot shows ranked completions; use Up/Down to
choose one and Tab to accept it. When the notepad can detect a key, diatonic
chords come first; otherwise the choices are alphabetical. Ctrl+Shift+K repeats
the preceding chord at the caret. Clicking elsewhere, reaching for a toolbar
button, and closing the notepad all commit the slot the same way Enter does,
including the completion it is showing. Click a chord label to edit it again;
each label answers for the space it occupies, so two chords a syllable apart
are both reachable. Chords float above their syllable and move with the lyric
as you edit around them. The transpose buttons shift every chord in the notepad
by a semitone, spelled with the notepad's existing accidental preference so that
transposing away and back returns your own spelling. Notes are stored as
ChordPro brackets in `notepad.md` (`[Am]like this`), so the file opens in any
chord-sheet app; bracketed text that is not a chord name, such as `[Chorus]`,
stays literal.

**Sections.** The **Section** button opens a short list — Intro, Verse,
Pre-chorus, Chorus, Bridge, Solo, Outro — and the label you pick is written as a
marker such as `[Chorus]` on its own line above the caret. The list is a
shortcut, not a vocabulary: markers are plain text, so typing one by hand is the
same thing, and any bracketed word that is not a chord name stays literal.
Rename a marker by editing its label in the chart. The label has to stay a
label, so an edit that would put a bracket inside it, or turn it into a chord
name, is refused and the marker is left as it was. To remove one, put the caret
on the marker line, click **Section**, and choose **Remove current section** —
it only appears when the caret is on a marker — or select and delete the label
directly. The chart shows only the section label; the compatible `notepad.md`
file keeps its brackets visible.

The songwriter-focused toolbar keeps chord and section insertion,
transposition, lyric and title styles, bold, italic, undo and redo, and the
chord-spelling preference visible. Spelling is three buttons — **Auto**, **♯**,
**♭**. Auto follows the accidentals already written in the song; the other two
force sharps or flats. Whichever is lit is what transposition and the chord
completions spell with. Undo and redo dim when there is nothing to undo or redo,
and the transpose buttons dim until the notepad holds a chord. The footer shows
the current save state, the latest save time when available, the `notepad.md`
filename, section count, unique chord count, and the detected key when enough
chords identify one.

**Source** at the end of the toolbar swaps the chart for the raw `notepad.md`
text, so ChordPro brackets, section markers and Markdown can be typed or pasted
directly. The toolbar's chart controls step aside while source view is up,
leaving **Source** lit as the way back; clicking it again returns to the chart.
Edits made in source view land in the notepad as a single undo step. **Esc**
closes the notepad from source view rather than reverting the text.

Click the dimmed area outside the notepad to close it. The notepad also closes
itself whenever something else needs the window — an alert, a stage switch, or
the quit prompt — saving as it goes, except on quit, where the notes wait for
your Save / Don't Save answer like the rest of the session. The header, toolbar,
and footer stay fixed; mouse-wheel scrolling moves only the note within its
writing area. Notes are saved atomically to the compatible `notepad.md` file
when the notepad closes and on every session save; they follow the session on
Save As. A never-saved session whose folder holds another session keeps them
beside its autosave instead (see Autosave). A failed
sidecar write remains dirty and can be retried by
saving the session again; it blocks a session switch instead of discarding the
outgoing notes. Typing in the notepad never triggers transport shortcuts.

\newpage

# The channel strip

Every track is processed by an identical channel strip. The order is fixed; you cannot reorder blocks. From top to bottom of the signal flow:

<!-- Source: src/dsp/ChannelStrip.cpp::processAndAccumulate
     Stages: phase invert → insert → runGate → runEq (HPF, EQ, LPF) →
             runCompressor → pan + fader + bus/master/aux branching.
     Verify on any DSP-order change. -->

```text
input → phase invert → insert (plugin OR hardware) → gate → HPF → 4-band EQ →
LPF → compressor → pan → fader ─┬─► master    (when no bus is assigned)
                                 ├─► bus 1..4  (exclusive with master:
                                 │              a bus assignment removes
                                 │              the direct master send)
                                 └─► aux 1..4 sends
                                       (each send is independently pre-fader
                                       or post-fader)
```

Mute, Solo, and the input-monitor (IN) toggle gate the entire accumulation — when the track is muted or soloed-out, nothing reaches master, bus, or aux.

This is the order the audio actually flows. On screen, controls are arranged for ergonomics — the fader is at the bottom, the EQ in the middle — but the underlying chain never changes.

EQ, COMP, and compact AUX headers give the status light and the label separate click targets. Click the light to bypass or engage the section. Click the label to open its editor. Right-click the header for its menu. The EQ and AUX labels, and the bus and master COMP labels, sit centred where there is room. The channel COMP label sits beside its status light, with the mode dropdown and sidechain badge at the header's right end. Engaged sections have a solid green light and bypassed sections have a dark, hollow light. The compact AUX bypass mutes all four sends and keeps their individual levels, so engaging it restores the previous send mix.

Rest the pointer on a control of a channel, bus or master strip and after a moment a tooltip says what it does. It shows outside the strips, above or below the console. It goes when the pointer moves to another part of the console or leaves the console, when you press a mouse button or turn the wheel, while an editor or a menu is open over the console, and by itself after about ten seconds, a little longer for a long one.

The channel EQ toolbar shows the track name and follows a rename while the editor is open. The AUX editor puts the track name at the top. **COMP** opens Multi-Comp 2's own editor.

## Track name and colour

Double-click the name label at the top of the strip to rename the track, or double-click the track's name in the tape strip's left column. Right-click the name, or any empty part of the strip, to pick one of eight track colours. The colour appears as the strip's accent and on every region that track owns in the tape strip.

## Clone to track

Right-click the name, or any empty part of the strip, and choose **Clone to track...** and then a destination track. The list shows each track's number and name, such as **6: Drumloop**, or **Track 6** while the track keeps its default name. The destination becomes a copy of this track, and one undo puts back everything it held before.

The copy carries everything the session saves for the track, so it sounds and behaves like the source and still does after a save and reopen:

- The mode and colour, and the name with **(copy)** after it.
- The fader, pan, mute, solo, phase, fader group, bus assigns, and aux sends with their pre/post taps and bypass. The copy joins the source's fader group.
- The gate, HPF, LPF, EQ and compressor, including the compressor type, **Sidechain** and **SC Listen**, and both sets of them when the track has recording and mixing settings (see *Print mode*). If the sidechain would point to the destination itself or form a loop through other tracks, the copy uses **None**.
- The insert: the plugin or built-in unit with its settings, the insert bypass, or a hardware insert with its settings. A hardware insert keeps the same interface outputs and inputs, so both tracks feed the same outboard gear and each hears what comes back. Give the copy its own pair in **Edit hardware insert...** if you have one to spare. An LV2 plugin that keeps files with the session, such as a looper's recording, gets copies of its own. A plugin that is offline, because it is not installed or its settings could not be read, is offline in the copy too, and both keep those settings and files.
- The inputs, ARM, IN and PRINT, and on a MIDI track the MIDI port, channel and MIDI out.
- The regions, the track's takes (with new ids of their own), and the MIDI regions with their take history.
- The automation mode and every automation lane. The copy's lanes are its own, so editing them leaves the source's alone.

Stop the transport and unfreeze both tracks before cloning. If a plug-in is still loading or cannot supply its current settings, the clone stops before changing the destination. If a MIDI binding on the destination needs an older preset's parameter numbers, let the audio device start first. A clone also needs to keep the LV2 files for the copy and for Undo. On Windows and other builds without LV2 support, use a build with LV2 support if either track has an LV2 insert. See **Can't clone track** in *Messages*.

Undo brings back an offline insert with the settings the session holds for it. Undo and Redo work during playback. If a plug-in is loading on the destination, you can retry once it finishes. If the session cannot put the LV2 files back, retry once its folder is writable.

## Input block (RECORDING stage)

In the RECORDING stage each strip shows a small **I/O** button that reads the track's mode and inputs, for example `Mono In 1 (follow)`, `Stereo In 1 (follow) / In 2 (follow)` or `MIDI Keystation · Ch 3`. Click it to open the track's input settings, a dialog titled with the track name and **Input**, such as **Vox — Input**. It has a row for each setting the mode uses, each with its caption: **Mode**, then **Input** in Mono mode, **Input L** and **Input R** in Stereo mode, or **MIDI port**, **Channel** and **MIDI out** in MIDI mode. The dialog grows or shrinks to the rows the mode you pick uses.

Click a row to open its list, click a choice to pick it, and click the row again to close the list; the current choice has a green dot. Tab moves between the rows, and Return, Up or Down opens the list of the row Tab moved to, or of **Mode** before you press Tab, where Up, Down and Return pick as in any menu. A click elsewhere in the dialog closes an open list. Escape, or a click outside the dialog, closes it. A list taller than the window takes the window's height and scrolls with the mouse wheel or the arrow keys.

In the MIXING stage the button gives way to the four AUX send knobs. Switch back to RECORDING to change a track's inputs.

- **Mode**: **Mono**, **Stereo**, or **MIDI**. Determines whether the track records one audio channel, two audio channels, or MIDI events. Choosing **MIDI** turns off the hardware insert and keeps its routing for the next time you use it.
- **Input** (Mono mode): the audio device input to record from. The default, shown as **In N (follow)** (e.g. `In 1 (follow)` on track 1), means track 1 reads device input 1, track 2 reads device input 2, and so on. Choose a specific input, shown as **In N (fixed)**, to override, or **None** for no input. An input the audio device does not have stays in the list, greyed, so a session made on a bigger interface still shows what it was set to.
- **Input L / Input R** (Stereo mode): the left and right device inputs. **Input R**'s follow choice reads the input after the one **Input L** resolves to.
- **MIDI port** (MIDI mode): which MIDI input to record from, or **None**.
- **Channel** (MIDI mode): **Omni** (all 16 channels) or a single channel filter.
- **MIDI out** (MIDI mode): optional external MIDI output to drive a hardware synth as you play, or **None**.
- **Activity** lamp (MIDI mode): at the dialog's top right, blinks green when MIDI arrives on the chosen channel.

A note you are holding ends when the track stops listening to it: choosing another **MIDI port**, setting **Channel** to one the note is not on, turning **IN** off while the transport rolls, or disarming a track that plays the on-screen keyboard sends the track's instrument all notes off. Notes the timeline is holding sound again at once. Opening the channel up to **Omni** leaves held notes alone. The same goes for a plug-in that stops getting the track's MIDI at all: switched to **Mono** or **Stereo** with the plug-in still loaded, it gets all notes off the first time it runs as an effect, or when the track goes back to MIDI if it never ran, and a frozen track's plug-in gets it when you unfreeze. With **IN** on, a loop wrap, a seek or scrub while the transport rolls, and pressing **Play** leave a note you hold, and your sustain pedal, alone, unless a region plays the same key or holds the pedal on the same channel, or more than 48 of the regions' notes and pedals have to end at once (see **Loop recording**); **Stop** ends them. With **IN** off the track stops listening to its input once the transport rolls, so pressing **Play** ends a held note as turning **IN** off does.

## ARM, IN, PRINT/FREEZE (RECORDING stage)

- **ARM**: light red when on. Marks the track for recording on the next Record press and shows its live pre-fader input level in the Recording stage; it does not make that input audible.
  - ARM refuses to light on an audio track while the open audio device offers no input channels, because a recording that follows would write nothing. The transport bar says so: **No input device. Choose one in Settings > Audio.** Pick an input there and ARM works again. A device change that takes the inputs away disarms the audio tracks and raises the same message, so ARM is never lit over a device that cannot feed it. MIDI tracks record from a MIDI input and are not affected.
  - ARM also refuses on an audio track whose input the device does not have, or that is set to **None**. A new session routes each track to the input with its own number, so on a device with one input (a laptop microphone, say) every track after the first starts out pointing at an input that is not there. Clicking ARM on such a track says which input is missing and opens the track's input settings; choose an input, then arm it again. Inputs the current device does not offer are greyed out in that list. Switching to a device with fewer inputs disarms the tracks it cannot feed.
- **IN**: input monitor, green when on. When on, you hear the live input through the channel strip. Useful for tracking with effects.
- **PRINT** (audio tracks that are empty or armed) lights green and commits the channel's insert, gate, EQ, and compressor to the recorded file. Leave it off to record dry and adjust these controls after the take. A take recorded with it plays back past them (see *Print mode*).
- **FREEZE** (MIDI tracks, and audio tracks that hold a take and are not armed): the same button reads **FREEZE**. Click it to render the track to an audio file and bypass the DSP that produced it, to reclaim CPU — the frozen track plays back from the rendered audio with the fader, pan, and aux sends still live so you can keep mixing. While it renders, a panel shows its progress. **Cancel** stops the render and writes nothing; once the render has stopped the button reads **Close**, and a successful freeze is already in place when it does. Tab puts the keyboard on the button, Return or Space presses it, and Esc presses it from anywhere in the panel. A click outside the panel does not close it. The button turns to a snowflake while frozen; click it again to unfreeze (the rendered file is discarded). Frozen state is saved with the session, and every freeze renders to a file of its own, so a backup saved while the track was frozen opens with the audio it was saved with, or with the track live when that file has been discarded since. A frozen track is locked — unfreeze first to edit, re-record, or change its mode.
  - On a **MIDI track** freeze bakes the instrument plugin plus the channel gate, EQ, and compressor. This frees CPU once you're happy with a part.
  - On an **audio track** the PRINT button becomes FREEZE once the track holds a recorded take, and is PRINT again while the track is armed. Freeze bakes the recorded audio through its insert, gate, EQ, and compressor, and saves CPU by skipping these effects on playback. A take recorded with PRINT is baked past the ones it was printed through.
  - A frozen track still accepts a **hardware insert**: the baked audio is a source like any other, so you can route it through outboard gear (its measured loop latency is compensated as usual). That insert keeps working on the frozen track, so takes that were printed through it would go through it twice: such a track refuses to freeze until you bypass the insert. On a frozen MIDI track, the picker offers effects because the instrument is baked into the audio. If you use hardware while frozen, unfreezing or opening the session without the frozen file switches back to the live instrument and keeps the routing for later. Choosing another plugin in that slot changes which plugin will be available when you unfreeze. A plugin insert added while frozen doesn't process until you unfreeze (the frozen audio plays through untouched).

## Insert slot

Each channel has one insert slot, which can hold either a plugin or a hardware insert (configured via the Settings or right-click menu). Switching between plugin and hardware uses a 20-millisecond crossfade, so the change is inaudible.

Save and Autosave remember which insert you selected on a track or aux lane. When hardware is active, the slot label, click and menu follow the hardware routing even if a plugin is still loaded. **Remove hardware insert** leaves the track's slot empty when you reopen the session. Older sessions without a saved selection open with the plugin if one was saved, then fall back to enabled hardware if the slot has no plugin.

- Click the empty slot (it reads **Insert**) and choose **Plugin (VST3 / CLAP / LV2 / AU)** to open the plugin picker.
- Right-click an empty slot for **Add insert...**. A loaded plugin offers **Open editor** (or **Close editor**), **Replace insert...**, and **Remove plugin**. A hardware insert offers **Edit hardware insert...**, **Replace insert...**, and **Remove hardware insert**. Choose **Hardware Insert** in the Add or Replace chooser to configure outboard gear.
- When a plugin is loaded, the slot shows its name. Its editor opens as soon as you pick it; after that, click the slot to open the editor again.
- The LED on the slot's left edge bypasses the insert: green when engaged, dark when bypassed, click to toggle (same grammar as the EQ and COMP LEDs). It stays dark, and a click on it does nothing, while the slot is empty or holds a hardware insert patched to no output and no input. The insert keeps processing while bypassed, so re-engaging is click-free. A track with recording and mixing settings has a bypass in each (see *Print mode*).

The insert feeds the gate and the rest of the channel's tone shaping.

## Noise gate (GATE)

Use the gate to silence background noise between notes or phrases. It listens to the signal after the insert and before EQ. Click the lamp beside **GATE** to engage or bypass it. Compact mode shows the threshold fader while the lamp is on and folds to the header while the lamp is off. Click **GATE** in either layout to open an enlarged gate face with its lamp, threshold fader, **ATK**, and **REL**. The track name is centered above the face. Changes apply as you make them. Click the dimmed area outside the editor or press Escape to close it. The bar inside the threshold fader shows the input peak in green while engaged and grey while bypassed. The gate starts bypassed on new tracks and in sessions saved before it was available. The session saves the lamp state and all three settings.

- Drag the threshold fader left or right to set the level that opens the gate, from −80 to 0 dBFS. The header shows the setting. The default is −40 dBFS.
- Turn **ATK** to set the time to open 90% of the way, from 0.1 to 100 ms. The default is 1 ms.
- Turn **REL** to set how long the gain takes to fall by 20 dB, from 10 to 2,000 ms. The default is 150 ms.

Double-click the threshold fader, **ATK**, or **REL** to return it to its default.

On a stereo track, the louder side opens both channels together. The signal must fall 3 dB below the threshold for 20 ms before the gate starts closing. It fades to silence if the signal stays below that level.

## HPF (high-pass filter)

- **Enable**. Click **HP** on the left of the filter row above the EQ bands. The switch lights green and engages the EQ. Click again to turn the filter off and keep its cutoff frequency.
- **Frequency**. 20 to 300 Hz, the frequency where the filter is 3 dB down. Turning the knob down to 20 Hz switches the filter off. The HPF rolls off at 12 dB per octave in **E-Type** and 18 in **G-Type**. In **Clean** it starts at 12, and Multi-Q 2's slope control sets it from 6 to 96.

A modest HPF (60–80 Hz on vocals, 100 Hz on most instruments, 30 Hz on bass) cleans up rumble before it hits the EQ.

## LPF (low-pass filter)

- **Enable**. Click **LP** on the right of the filter row above the EQ bands. This works like **HP**.
- **Frequency**. 3 kHz to 20 kHz, again the 3 dB point. Turning the knob up to 20 kHz switches the filter off. The LPF rolls off at 12 dB per octave, and in **Clean** Multi-Q 2's slope control sets it as for the HPF.

Useful for taming hi-hat bleed, cymbal harshness on a mic that's picking up too much top, or muffling a track you want pushed to the back of the mix.

Sessions saved by earlier versions are converted when they open. Each filter keeps the frequency and slope it had until its frequency is changed (knob, MIDI or control surface). The one difference is at the very top of the audio band at 1× and 2× **Effect oversampling**, where the LPF, like the EQ bands, no longer cramps (see the 4-band EQ below). An HPF that played above 300 Hz keeps that frequency: the knob rests at the top and shows it, and the filter moves into the range only when its frequency is changed. A filter that played past its OFF end stays on where it played, its knob one hertz short of OFF. A filter that was left switched on at its OFF end stays on there, and its knob shows 20 Hz or 20 kHz rather than OFF.

## 4-band parametric EQ

![The channel EQ editor — HPF, LPF, and four parametric bands.](docs/images/fx-01-eq.png)

A four-band EQ with a clean type and two British console types. Click the header's left status light to bypass or engage it. Click **EQ** to open the native Multi-Q 2 editor. Right-click the header for the EQ type, **Reset EQ**, and **Open editor...**. Pick a type just below the header. A green dot and underline mark the selected type. All three choices stay available in narrow strips, with shorter labels to fit.

- **Clean** uses Multi-Q 2's clean digital processing for the four shared bands and HP/LP. The frequency readouts give the filters' actual frequencies in Hz.
- **E-Type** has the brown character and a slightly more aggressive midrange. This is the default.
- **G-Type** has the black character and a smoother high band.

Multi-Q 2 opens to **BRIT** for either console voicing or **CLEAN** for the clean strip EQ. Click **CLEAN** or **BRIT** at the top left to switch types. In **BRIT**, choose **BROWN (E)** or **BLACK (G)**. Selecting **BRIT** recalls the last console voicing. Switching modes preserves the shared frequencies, gains, Q settings, pass-filter switches and shelf/bell settings for comparison.

The Brit graph starts collapsed. Click **SHOW GRAPH** to see the track's live spectrum behind the white EQ response curve. With all bands flat, the white line stays at 0 dB while the blue trace follows the audio. The Clean graph stays open with its input and output meters. Both graphs preview the current settings while the EQ is bypassed. Click outside the editor or press **Escape** to close it.

Select one of the six bands below the Clean graph to open its detail controls. Each maps to the corresponding strip filter. Clean settings such as band routing, dynamics, and pass-filter slope remain saved when you switch to **BRIT**. The oversampling indicator follows the global **Effect Oversampling** setting. **Reset EQ** resets both the Clean settings and the shared strip controls.

With the timeline closed, each track's response graph starts hidden. Where the strip has room, click the curve button in the EQ header to show or hide it. One line shows the combined response, white in the Dark theme and black in Light. Each adjusted band puts a dot in its own color on the line, at the band's frequency. The grid covers -18 to +18 dB in 6 dB steps, with a stronger line at 0 dB.

Below the filters, the four rows run from **HF** (cyan) at the top through **HM** (green) and **LM** (amber) to **LF** (red) at the bottom. Each row starts with **Gain** and **Freq**. The third control sets **Q** for the two mid bands. On **HF** and **LF**, click the curve button to switch between shelf and bell. The bell lights green. The knobs match the band color, with each value directly below its knob.

In Compact, click a band heading or choose a band from the header menu. The underlined heading marks the band you are editing. Its row shows **Gain**, **Freq** and either **Q** or **Shape**. Both pass filters stay above the band headings. Their **HP** and **LP** switches light green while engaged, and each cutoff reads **OFF** while its filter is out.

The four bands are:

| Band   | Type       | Freq range     | Default freq | Gain   | Q range |
| ------ | ---------- | -------------- | ------------ | ------ | ------- |
| **LF** | Shelf or bell | 30–450 Hz      | 200 Hz       | ±15 dB | n/a     |
| **LM** | Peaking    | 200 Hz–2.5 kHz | 1 kHz        | ±15 dB | 0.4–4.0 |
| **HM** | Peaking    | 600 Hz–7 kHz   | 3 kHz        | ±15 dB | 0.4–4.0 |
| **HF** | Shelf or bell | 1.5–16 kHz     | 8 kHz        | ±15 dB | n/a     |

In **E-Type** and **G-Type**, the frequency knobs use the measured 4K EQ 2 console markings. In **E-Type**, LM at 1 kHz peaks near 800 Hz and HF at 8 kHz has its corner near 2.7 kHz. In **G-Type**, LM at 1 kHz peaks near 590 Hz. Mode changes preserve the knob settings and crossfade the sound between Digital and the console EQ. From 3 dB of boost or cut, roughly half to two-thirds of a console shelf's boost or cut is in at its corner, and nearly all of it two octaves further out. As on the console, gain moves a peaking band's centre, by up to about 2.5%.

Sessions saved by earlier versions are converted when they open. A band saved by 0.14 to 0.16 moves to the marking that plays where it played, with the track's saturation character, so it keeps its frequency. A band that played further out than any marking on its knob reaches, such as an **E** HF shelf with its corner above about 6 kHz, moves to that end of the knob, the nearest it can play. A band saved before 0.14 keeps its setting, at the end of its knob if it was further out, and plays as it did, apart from the very top of the audio band at 1× and 2× **Effect oversampling**, where the EQ no longer cramps (below).

Each knob is a rotary slider. Drag up to turn it clockwise, down to turn it back. Use a vertical drag for gain or a horizontal drag for frequency. Click the value below a knob to enter a precise setting.

Gain and frequency rise clockwise. A Q knob runs the other way: 3, its narrowest, at the left end and 0.5, its broadest, at the right, so turning it clockwise widens the band. The frequency and Q knobs pass through the settings the console was measured at, one at every twentieth of their travel, and sweep evenly between them, on the strip and in the editor alike, as the knobs of the 4K EQ 2 plug-in do. Pointing straight up, LF reads 200 Hz, LM 1 kHz, HM 3 kHz, HF 8 kHz and a Q knob 1.5. A Q below 0.5 or above 3, set by MIDI, a control surface or an earlier version, keeps playing while its knob rests at the nearer end, until the knob is turned.

The EQ does not cramp near Nyquist at any **Effect oversampling** setting, the default 1× included: a band set high keeps its shape up to 20 kHz. At a 44.1 kHz session rate, 2× and 4× take about 1 dB off the very top of the band, around 20 kHz, in each oversampled stage, whatever the EQ is set to; at 48 kHz they do not.

The E-Type and G-Type shapes and console character are calibrated against measurements of the hardware. That light console color stays active when the EQ bands are bypassed in either console mode. Digital uses the clean filter path.

## Compressor

![The channel compressor editor in VCA mode.](docs/images/fx-02-comp.png)

The channel compressor is Dusk Audio's Multi-Comp 2 plug-in, compiled into Dusk Studio and running the plug-in's own DSP, so a setting sounds the same here as in the plug-in. A channel strip offers four of its modes, **Opto**, **FET**, **VCA** and **Digital**, one at a time. Settings are remembered per mode: switch from FET back to Opto and your Opto settings are exactly as you left them.

The header reads **COMP** beside its status light, and the dropdown at its right end names the mode, **OPTO**, **FET**, **VCA** or **DIGITAL**, including when bypassed. Click it to choose from those four names in a list that fits the longest name and is at least as wide as the dropdown. The list highlights the current mode. Where a compact or narrow header has no room for the name, the dropdown keeps its arrow and opens the same list. Click **COMP** to open the editor and the left status light to bypass or engage the compressor. Right-click anywhere on the header for **Reset comp**, **Open editor...** and **Sidechain**. **Reset comp** returns every compressor setting of the strip, in all four modes, to the plug-in's defaults, and leaves the mode and the status light as they are. Engaging and bypassing crossfade over 20 ms.

**Sidechain.** Click the **SC** badge on a channel or bus compressor or **SIDECHAIN** in its editor to open the source dropdown. Scroll to see more tracks. If the list opens against a blank background, move the pointer along its top or bottom edge to scroll. Press **Escape** or click outside the list to close it. You can also right-click the compressor's header and open **Sidechain**. **None** uses the compressor's own input. Choose a track to feed the detector from it. The list shows each track's number and name, such as **6: Drumloop**, or **Track 6** while the track keeps its default name. Choices that would create a loop are unavailable; for a track with recording and mixing settings (see *Print mode*) both count. While a track feeds the sidechain the badge turns red and shows its number, **SC2** for Track 2. The compact header shows the active badge at its right edge. The editor's button turns red too and names the track, such as **SC 6: Drumloop**. With the compressor engaged, **SC Listen** plays what its detector hears. The badge is outlined in white while Listen is on.

The sidechain signal is taken after the source track's insert, gate, EQ and compressor, before its fader, pan, mute and solo. You can ride the source fader or mute the source while it continues to drive the detector. A frozen source supplies its printed audio. Delay compensation aligns the sidechain and the destination signal. The session saves the sidechain source and Listen switch and follows a moved source.

Every mode draws on the strip's own colour, as each section of a strip does. Gain reduction appears on a row of lamps below the controls in the full face and below the **COMP** header in compact mode. Each lamp sits under its mark in dB, from 1 on the right to 20 on the left. The row lights from the right as the reduction grows, with green up to 6 dB, yellow up to 10 dB, and red above that. The lamps fall back as the compressor lets go, and go dark when its input falls silent or it is bypassed.

- **Opto** has **REDUCTION**, **GAIN** and the **COMPRESS** / **LIMIT** switch.
- **FET** has **INPUT**, **ATTACK**, **RELEASE**, and **OUTPUT** in one row. Click a ratio in the **RATIO** bank below to select it.
- **VCA** has **THRESH**, **COMPRESSION** and **OUTPUT**.
- **Digital** has **THRESH**, **RATIO** and **OUTPUT**.

Each of these is one of Multi-Comp 2's own controls: it travels the plug-in's whole range, reads as the plug-in prints it, and a double-click returns it to the plug-in's default. Every knob takes a vertical drag; hold **Shift** while dragging for fine adjustment, and use the scroll wheel for small steps. Moving a knob engages the compressor, and so does switching **LIMIT** on; switching it off does not. A double-click on the mode's main knob, **REDUCTION**, **INPUT** or **THRESH**, returns only that control to its default and leaves the status light alone. Right-click that knob, or the mode's **GAIN** or **OUTPUT** knob, to MIDI Learn it.

**The editor.** **COMP** opens Multi-Comp 2's own editor over a dimmed window, scaled down if the window is too small to hold it. The channel compressor shows the track name centered above the editor and follows a rename while open. The tabs along its top, **OPTO**, **FET BLACK**, **VCA** and **DIGITAL**, pick the mode as the strip's dropdown does. **AUTO MAKEUP** replaces the face's own make-up or output control with an automatic one, and that control dims and stops turning while it is on: it matches the output's level to the input's, measured over about two seconds, by as much as 24 dB either way, and reaches that level within about a second of playback starting. **BYPASS** is the same switch as the status light. On a channel or bus compressor, **SIDECHAIN**, **AUTO MAKEUP** and **BYPASS** sit at the top right. Click **SIDECHAIN** to open the source dropdown. The editor stays open at full brightness while you choose a track. The editor opens on the compressor's settings as they stand, **BYPASS** included, whether or not the track has played since they changed. The face holds the mode's controls the strip has no room for as well, among them **MIX**, the sidechain filter (**SC HP** on Opto, **PULL/SC** on VCA) and the meter switches. Picking a tab leaves the status light alone. Turning a knob engages the compressor, as on the strip. Click outside the editor or press **Escape** to close it. The plug-in's settings drawer is not offered: stereo link, drive, the sidechain EQ, true peak, analog noise and the FET's threshold, transient and curve stay at the plug-in's defaults, and a FET threshold carried over from an older session keeps playing with no control of its own.

**Oversampling and latency.** The compressor always runs at Multi-Comp 2's own 2× oversampling, whatever **Effect Oversampling** is set to: that is the setting its sound was matched to the plug-in at. A bypassed compressor is not run at all. While any channel's compressor is engaged, every channel carries the compressor's delay, about 73 samples at 44.1 and 48 kHz and 79 at 96 kHz, so the tracks stay lined up whichever of them are compressed. The delay stays until the transport is stopped with every channel's compressor bypassed, so switching one in or out while playing never moves the timing; the first compressor engaged fades in once the delay is in place. Delay compensation covers it, bounces and freezes trim it out, and a take recorded with **PRINT** on is placed without it (see *Print mode* under Recording).

Sessions saved by earlier versions are converted when they open: each compressor's settings move to Multi-Comp 2's controls as closely as those controls allow, so an older mix can sound slightly different through them.

### Opto

A program-dependent optical compressor.

- **REDUCTION**: the plug-in's peak reduction, 0 to 100, from no reduction to the most. 0 by default.
- **GAIN**: the gain after the optical cell, on the plug-in's 0 to 100 scale. Unity reads 20, the default.
- **LIMIT**: switches the cell from compressing to limiting, a firmer action. Off by default.

Opto has no ratio, attack or release: the optical model sets them, and its attack and release follow the program. Good on vocals, bass, and any source where you want compression to be felt but not heard.

### FET

A fast solid-state compressor, shown as **FET BLACK** in the editor.

- **INPUT**: −20 to +40 dB of drive into the compressor. More input compresses harder. 0 dB by default.
- **RATIO**: a stepped selector, **4:1**, **8:1**, **12:1**, **20:1** or **All** (the all-ratios-engaged "all-in" mode, extremely aggressive, almost a distortion effect). 4:1 by default.
- **ATTACK** and **RELEASE**: the plug-in's numbered dials, 1.0 to 7.0, with higher values acting faster. Attack reads 2.0 and release 3.0 by default.
- **OUTPUT**: −20 to +20 dB. 0 dB by default.

Drive the FET with **INPUT** and set its level with **OUTPUT**. The FET is the right tool for drums, electric guitar, and anything where you want compression to be heard. The "All" setting is famously useful on parallel drum buses.

### VCA

A clean, predictable compressor.

- **THRESH**: −55 to 0 dB. −27 dB by default. Above this, compression begins.
- **COMPRESSION**: the ratio from 1.0:1 to **INF**. About 4.2:1 by default.
- **OUTPUT**: −20 to +20 dB. 0 dB by default.

The VCA has no attack or release control. The VCA face in the editor has a **PULL/SC** switch under its threshold, out by default. Out, the compressor hears lows and mids alike. In, it tilts the sidechain so lows drive the compressor less and mids and highs drive it more, which keeps bass from pumping it.

The row of lamps under the controls shows real-time reduction in dB, regardless of mode.

### Digital

Choose **DIGITAL** for direct control over the compression curve and timing. Set **THRESH** and **RATIO** on the strip, then use **OUTPUT** to match the level. Open **COMP** to adjust **KNEE**, **ATTACK** and **RELEASE**. A wider knee brings in compression more gradually around the threshold. **ADAPTIVE RELEASE** lets the release time respond to the signal.

Digital remembers its own **MIX** setting. **LOOKAHEAD** stays at 0 ms so switching modes keeps the tracks aligned.

## Aux sends (MIXING stage)

In the MIXING stage, four grey send knobs take the place of the input block. The coloured label above each knob identifies its destination aux.

- **Range**: **OFF**, then −59.9 to +6 dB. The bottom of the knob's travel, where it would read −60 dB, is OFF: the send is silent, its caption shows `−` and a screen reader reads `OFF`.
- **Pre / post fader**: right-click the knob to toggle. Post-fader is the default. In compact mode, click the **AUX** button's left status light to bypass/restore all four sends without losing their levels, click the **AUX** label to open the editor, or right-click anywhere on it for the per-send pre/post toggles plus **Reset sends** and **Open AUX editor...**.

Pre-fader sends are used for headphone cue mixes: the singer can hear their voice at the same level even when you pull their fader down. Post-fader sends are used for effects: when you pull the channel fader down, the reverb level falls with it.

## Pan

A rotary knob. Centre is unity; full left is −1.0, full right is +1.0. The pan law is equal-power, with a 3 dB centre dip on each leg so that panning a mono source from left to right keeps perceived loudness constant.

Stereo tracks pan by adjusting the balance between L and R channels rather than by re-summing. A hard-left pan on a stereo track silences the R channel.

## Fader

A vertical fader with a range of **−∞ dB** (true mute, below −90 dB floor) to **+12 dB**. Unity is at 0 dB.

- Drag the fader to ride the level.
- Click the dB readout beneath the fader to type a precise value.
- Right-click to enter MIDI Learn mode (the next CC you move binds to this fader).

Click the mode label below the fader to open its dropdown with **Off**, **Read**, **Write**, and **Touch**. **Off** and **Write** keep the fader where you release it. **Read** follows recorded automation. **Write** records automation continuously during playback. **Touch** records while you hold the fader during playback and resumes the recorded lane when you release it. Write and Touch pause automation recording during takes.

## Mute, Solo, Phase

Below the fader:

- **M** (mute). Lights red when on.
- **S** (solo). Lights yellow when on. Solo is **solo-in-place, additive**: every un-soloed track is muted while any track is soloed; soloing multiple tracks plays them all together. There is no PFL or AFL mode.
- **Ø** (phase invert). Lights yellow when on. Inverts the polarity of the channel's audio before the insert.

A track that is heard again after a mute or a solo while playing fades back in over 20 ms, through its bus alone when it is routed to one, and its compressor keeps the gain reduction it had while the track was out, so the track comes back at the level the compressor was holding it to.

## Bus assigns

Click **1** through **4** beside the fader to toggle each bus. The buttons run from the **0 dB** mark down to **−∞**.

Each channel can be routed to any combination of the four mix buses. Right-click the fader area for a bus-assign menu. Bus routing is **exclusive with the master send**: as soon as a channel is assigned to one or more buses, its direct send to master is removed and the signal reaches master only via the bus (which sums into master through its own fader and processing). With every bus deassigned, the channel sends directly to master as normal. This prevents the same signal arriving at master twice (once direct, once via the bus) and the +3 dB doubling that would otherwise occur.

## Meters

- **Level meter** (right of the fader): peak level in dBFS, with a brief peak-hold and a numeric readout below it. Two columns for stereo tracks. In the Recording stage it shows **pre-fader input** when an audio track is armed or IN is engaged, so you can set record levels without enabling software monitoring. Otherwise it shows **post-fader output** (the track's contribution to the mix); Mixing remains post-fader unless IN is explicitly on. Bus and master meters are always post-fader output.

A short red bar at the top of the input meter indicates a clip on that track. The bar holds for one second before clearing.

\newpage

# The bus strips

Between the channel strips and the master strip are four bus strips. They are smaller than the channels but follow a similar grammar. Each bus has an automation dropdown above its mute and solo buttons for the bus fader, pan, and mute.

## Signal flow

<!-- Source: src/dsp/BusStrip.cpp::processInPlace
     HPF + tone EQ (:127, src/dsp/BusToneEq.cpp::process) → comp (:135) →
     pan × fader (:150–:154).
     Mute is applied at AudioEngine sum-into-master, not inside BusStrip. -->

```text
bus input (sum of assigned channels) → HPF → tone EQ → bus compressor →
pan → fader → master   (mute and solo gate the sum into master)
```

## Tone EQ

A clean digital tone control for the whole bus, separate from the channel strip's console EQ. It adds no saturation, and each band plays exactly what its knob says. The three bands sit at fixed frequencies with wide, gentle curves, and a highpass sits in front of them.

- **HPF**: 12 dB/octave highpass, 3 dB down at the frequency shown, from 20 Hz to 3 kHz. Fully down is **OFF**, the default.
- **LF**: low shelf at 300 Hz, ±9 dB.
- **MID**: bell at 800 Hz, Q 0.7, ±9 dB.
- **HF**: high shelf at 2 kHz, ±9 dB.

MID's gain is its level at 800 Hz. A shelf's gain is the level it reaches beyond its frequency, and at the frequency itself it is half way: +9 dB on LF is +4.5 dB at 300 Hz and the full +9 dB by 60 Hz, and +9 dB on HF is +4.5 dB at 2 kHz and the full +9 dB above 10 kHz. The shelves rise smoothly, with no bump past their level.

The EQ's status light bypasses the HPF with the bands, and moving any band knob or turning the HPF up off OFF engages the EQ. Moves glide over 20 ms, so turning a knob never clicks, and an EQ with every band at 0 dB and the HPF off passes the signal untouched. The curves keep their shape up to 20 kHz at every sample rate; the bus EQ is never oversampled and adds no delay.

## Bus compressor

The bus and master strips run Multi-Comp 2's Bus mode. The regular **COMP** face has Threshold, Attack, Release, and Makeup, clickable ratio buttons below the dials, and under them the same row of gain-reduction lamps as the channel faces. In compact mode the lamps sit below the **COMP** header. The bus output VU above the EQ shows the output level.

- **THRESH**: −30 to +15 dB. Dragging it engages the compressor. The default is 0 dB.
- **RAT**: 2:1, 4:1 or 10:1. 2:1 by default.
- **ATK**: 0.1ms, 0.3ms, 1ms, 3ms, 10ms or 30ms. 1ms by default.
- **REL**: 0.1s, 0.3s, 0.6s, 1.2s or Auto, a program-dependent release. 0.3s by default.
- **MAK**: make-up gain, 0.0 dB to 20.0 dB. 0.0 dB by default.

Adjusting ratio, attack, release, and make-up leaves the status light as it is. A double-click returns a knob to the plug-in's default. Right-click the header for **Reset comp** and **Open editor...**. Click the **COMP** label to open Multi-Comp 2's Bus face over a dimmed window. Besides the controls above it holds **SC FILTER**, **MIX**, the **HR** headroom trim and **AUTO FADE** with its **RATE**, and its **IN** switch is the status light. Click outside it or press **Escape** to close it.

As on the channel strips, the bus compressors run at Multi-Comp 2's own 2× whatever **Effect Oversampling** is set to, and a bypassed one is not run. While any bus compressor is engaged, every bus carries its delay, and so do the tracks and aux returns that reach the master directly, until the transport is stopped with every bus compressor bypassed.

A 2:1 ratio with a 10ms attack and Auto release is a classic drum-bus setting. A 4:1 with a slower attack glues a full mix.

## Pan, fader, mute, solo

Identical in function to the channel strip versions. Bus solos follow the same additive solo-in-place rule. A bus compressor likewise keeps its gain reduction while its bus is muted or soloed out.

## Meters

Each bus shows post-fader stereo peak and RMS. The analog VU uses a 300 ms RMS time constant, with 0 VU at −18 dBFS RMS. The compressor's gain reduction shows on the lamps of its own face.

\newpage

# The master strip

The rightmost strip is the same width as a bus strip. It receives the sum of every channel that is not routed exclusively through a bus, plus every bus's output and every aux return.

## Signal flow

<!-- Source: src/dsp/MasterBus.cpp::processInPlace
     program EQ (:189, :195) → bus comp (:213) →
     tape (:283) → fader (:322) → mono sum (:325–:329). -->

```text
master input → program EQ → master bus compressor → tape saturation → master fader → mono sum → output
```

## Tape saturation

The master tape is Dusk Audio's Tape Machine 2 plug-in, compiled into Dusk Studio and running the plug-in's own DSP, so a setting sounds the same here as in the plug-in.

- **Bypass / engage**: click the left status light to toggle the tape stage in or out of the signal path. The editor's **BYPASS** switch is the same switch.
- **Strip controls**. The regular master strip shows the tape controls under the **TAPE** header from the start. Select **SWISS** or **AMERICAN** beside **TAPE**. Both deck selectors stay available when the controls are folded away. Click **-** at the right end of the header to fold the controls away and **+** to show them again. **+** is greyed out when the strip is too short to show them and still leave the fader its room. **INPUT** sets input drive and **OUTPUT** sets playback gain. Click the lock to link the gain knobs so turning either moves the other by the same amount in the opposite direction. Unlocking restores the independent output setting. The **SPEED (IPS)** dropdown selects tape speed. The Swiss deck shows **15\*** when it runs at 15 IPS with 3.75 IPS saved. Switch **AUTO BIAS** off to adjust the center **BIAS** dial by hand. Compact mode folds the controls away.
- **Open the editor**: click the **TAPE** label, or right-click anywhere on the split button and choose **Open editor...**. The tape editor opens over a dimmed window. Its toolbar is labeled **MASTER** and holds the preset browser, bypass and advanced controls. The editor scales down to fit the window. Click outside it, click **TAPE** again or press **Escape** to dismiss it. It holds the machine (Swiss or American), tape speed and formulation, signal path, EQ standard and calibration, input drive, bias, high/low-pass filters, wow, flutter, noise and output level, **Auto cal**, the editor's **AUTO BIAS** (calibrates bias for the selected tape type and speed; disables the Bias knob), and **Auto comp**, its **GAIN LINK** (sets Output to the exact opposite of Input, so the gain added going in is taken off coming out; what the tape itself does to the level stays, so a loud source driven hard comes out lower as the tape compresses; overrides Output). The American deck adds its head width and its crosstalk, wow-and-flutter and transformer switches, and the **ADVANCED** page holds the repro-head EQ. Touching any control engages the tape stage.
- **Presets**: the editor's preset bar holds the plug-in's factory presets and any you save yourself. Every setting, a preset's included, is saved with the session.
- **VU meters**. Both views show the left and right record level after **INPUT** gain. A sine reaching the tape at −12 dBFS peak reads 0 VU. The needles return to rest when the Master tape stage is bypassed.

- **Oversampling**: the tape engine anti-aliases locally around each of its nonlinear stages and runs a fixed internal rate, so the engine-wide **Effect Oversampling** setting in the Audio Device panel no longer changes it. That setting still drives every other oversampled stage. The tape stage reports a constant 87 samples of latency at 44.1 and 48 kHz (a few more at higher sample rates), the same on every signal path, Thru included, which delay compensation covers.

![The tape-machine editor.](docs/images/fx-03-tape.png)

Tape saturation is the right tool to glue a mix together. A light application thickens the low-mids, rounds the transients, and adds a touch of harmonic colour.

## Program EQ

The program EQ uses the Multi-Q 2 Tube core. The regular master strip groups the low-frequency controls in the top row and the high-frequency controls in the row below. **HF BST** is paired with **+ FREQ** for high boost, and **HF CUT** is paired with **- FREQ** for high attenuation. Compact mode shows the EQ header. Click its status light to bypass or engage the EQ. Click **EQ** to open Multi-Q 2's Tube editor with the Program and Midrange modules, **HF Bandwidth**, and **Output** trim. Click **SHOW GRAPH** to see the EQ response at the session sample rate. The graph starts hidden each time the editor opens. The editor uses the same Program EQ settings as the strip.

Right-click the EQ header for **Reset EQ** and **Open editor...**. **Reset EQ** puts the boost and cut amounts at 0 and the frequencies at 60 Hz, 8k and 10k, returns the Midrange module and **Output** to their defaults, and leaves the status light as it is. A double-click on a knob returns it to the same default. A right-click on **LF BOOST** or **HF BST** offers MIDI Learn, as it does on the fader.

- **LF Boost** and **LF Atten**: a low shelf with separately controllable boost and cut. The classic boost-and-cut trick — boosting and cutting at the same low frequency — creates a notch above the boost band and a slight bass lift.
- **LF Boost Freq**: 20, 30, 60, or 100 Hz.
- **HF Boost**: a peaking boost band, 0–10 scale.
- **HF Boost Freq**: 3, 4, 5, 8, 10, 12, or 16 kHz.
- **HF Bandwidth**: Sharp (0) to Broad (1). 0.5 is the default. A saved value above 1 remains in effect until the knob is edited.
- **HF Atten**: a high-shelf cut, 0–10 scale.
- **HF Atten Freq**: 5, 10, or 20 kHz.
- **Output**: ±12 dB.
- **Midrange**: use **POWER** to engage the second module, then choose frequencies and amounts for the low peak, dip, and high peak. It starts powered off in new and older sessions. In the rack editor, **IN** switches the Midrange filter network independently of the module's amplifier.

The program EQ adds harmonics as you push the boosts harder. Its tubes run at the modelled unit's own drive, which has no control of its own. With the boost, cut and output controls at 0, engaging the EQ adds about 1.15 dB at 1 kHz, as in Multi-Q 2's Tube mode.

The EQ's modelled networks run at 88.2 kHz or more whatever **Effect Oversampling** is set to, so at 44.1 and 48 kHz they are oversampled even at 1×. The EQ delays the mix by 69 samples at 44.1 and 48 kHz, engaged or bypassed, and reports that delay to delay compensation, so switching it never moves the timing and bounces trim it out. Engaging or bypassing it crossfades over 20 ms, so the switch never clicks. Engaged after it has been out for longer than that fade, it waits out its own delay before it fades in.

## Master bus compressor

Multi-Comp 2's Bus mode uses the same face, controls, ranges and defaults as the bus strips (see *Bus compressor*). A 10 ms attack, Auto release, a 2:1 or 4:1 ratio, and 1–3 dB of gain reduction on peaks are typical slower settings. Click the left status light to bypass or engage, click the **COMP** label to open the editor, or right-click the header for the COMP menu. Moving the threshold knob engages the compressor. While it is engaged the master carries its delay, until the transport is stopped with it bypassed.

## Master fader

Same range as channel and bus faders: −∞ to +12 dB.

## Mono

A small **MONO/STEREO** button below the master fader. When pushed, the master output is summed to mono on both channels. Use this to check that your mix translates to a single-speaker environment without phase cancellations.

## Output meters

The peak and RMS VUs read the left and right master outputs after the fader and mono sum. The analog VU uses a 300 ms RMS time constant, with 0 VU at −18 dBFS RMS. The compressor's gain reduction shows on the lamps of its own face.

\newpage

# Aux lanes

The **AUX** stage swaps the console view for a single full-width aux lane. Four selector buttons at the top choose which aux you are looking at.

## Aux lane layout

Each lane is divided into three columns:

```
┌─────────┬───────────────────────────────┬──────────────┐
│ Return  │  Plugin / hardware insert      │  Sources     │
│ strip   │  chain                         │  panel       │
│ (M, ▲)  │                                │              │
└─────────┴───────────────────────────────┴──────────────┘
```

### Return strip (left column)

- **Name** label. Double-click the lane's top title to rename, type the new name (up to 12 characters) and press Return; Escape keeps the old one.
- **Mute** button.
- **Return fader**: −∞ to +12 dB. This is the level of the aux's processed output into the master. Double-click it to return to 0 dB. Click the readout under it to type a level, then press Return.
- **Output meter**: pre-master return level.
- **Automation mode**: the button opens a menu with **Off**, **Read**, **Write**, and **Touch**. READ locks the return fader and Mute to the lane's automation.
- Right-click the return fader or Mute for **MIDI Learn**.
- **Keyboard**: Tab moves between the name, Mute, the automation mode, Output and the return fader, and Return or Space presses the control ringed. On the return fader, Up and Down move it by 0.5 dB, 0.1 dB with Shift, and Space still starts and stops playback.
- **Output**: where this aux lane's processed mix is sent. **Master only** (default) folds it into the main mix as usual. Pick a hardware pair (Out 1-2, Out 3-4, …) to also send the lane to that physical output — a headphone / cue feed. The hardware tap is taken *before* the return fader and Mute, so those still govern only the fold into the master while the cue keeps playing. Build the cue from each channel's **pre-fader** aux send (right-click a send knob to flip it pre-fader) so riding the main mix doesn't change what the performer hears. Enable the extra outputs first in **Audio settings** (the Output menu lists whatever output pairs the device currently has open).

### Plugin chain (centre column)

Each aux lane has one insert slot. Click **Click to add an insert** to open the picker, then choose a plugin or **Hardware Insert**. To change the insert, click **X** on its header first. Right-click a loaded plugin for MIDI Learn. The slot uses a 20 ms crossfade between modes.

A plugin's own editor sits under the slot header. A built-in unit's controls fill that whole area instead; see *Editing a unit* under *Built-in insert units*.

In the experimental native Wayland mode, click the slot header to open an X11 plugin editor in a separate window. Leaving the AUX stage closes that window; click the slot header to reopen it. An automatic inline editor attach failure is logged without a dialog; an explicit editor open reports a failure on screen.

Common uses:

- Reverb on aux 1.
- Tape delay on aux 2.
- Mid-side analog summing through a hardware EQ on aux 3.
- Headphone-cue chorus on aux 4.

### Sources panel (right column)

Lists all 24 channels with their send to this aux. A channel that sends shows its send level and a small meter of its input; a channel whose send is off dims and reads **-inf**. Useful for debugging "where is that signal coming from?" and for adjusting cue mixes in one place.

\newpage

# The mastering stage

![The mastering chain: the EQ, the multiband compressor, the limiter and Phase, each with every control on show.](docs/images/mm-02-mastering-chain.png)

The **MASTERING** stage is a separate signal path. It does not play your tracks; it plays a single stereo audio file through a dedicated mastering chain. Switching into or out of MASTERING force-stops the transport, because the mix engine and the mastering engine cannot run simultaneously.

## Loading a mix

- **Load mix...**: opens the file browser, **Load mix to master**, in the window, listing WAV, AIFF and FLAC files. It starts in the folder of the mix the session names, or in the session folder.
- **Load latest mixdown**: loads `mixdown.wav` from the session folder (what **Mixdown** writes), or `bounce.wav`, the bounce dialog's default name, if there is no mixdown. With neither there, the line beside the buttons reads "No mixdown.wav or bounce.wav in session dir".

The line beside the buttons names the loaded file and its folder, such as `mixdown.wav  (My Song/)`, or reads "No mix loaded". A file that will not load leaves the mix you had loaded in place, still playing if it was, and the line reads "Failed to load: [path]" with the file you picked until the source changes.

## Transport

A row under the buttons with **|<<**, which goes back to the start, **Play** and **Stop**, a clock in minutes, seconds and milliseconds, and the gain reduction of the multiband compressor and of the limiter, each in dB: **Comp GR** and **Lim GR**. **Play** is greyed out until a mix is loaded and while it plays, and **Stop** while it is stopped. The **spacebar** toggles play/stop of the loaded mix (it drives the mastering player here, not the multitrack transport).

## Waveform

A full-width overview of the loaded file, one lane per channel, with a time ruler along its bottom. The part already played is drawn brighter, up to the playhead, a red line. Click anywhere on the waveform to move the playhead there; a stopped mix stays stopped.

## Mastering chain

The digital EQ, the multiband compressor, the limiter and the **PHASE** panel each switch on and off from the status light in their header. **PHASE** measures the stereo output after the limiter. Every control of every module is on the page; none of them waits behind a click. In a compact window, the picker above the panels shows one full-width module at a time: **Digital EQ**, **Multiband compressor**, **Limiter** or **Phase**.

An open list never takes a module off the page. The lists of the multiband presets, the limiter's **Mode** and the Phase display open inside their own panel, and the other modules stay as they are. A click anywhere else on the page closes such a list without picking from it, and the keys go back to the transport, so **Space** plays. **Target**, the compact picker and **Export master...** open a menu under the button. The modules stay on the page under that menu, dimmed, and take no click or scroll while it is open. A click anywhere on the page, in a module included, closes the menu without picking from it and does nothing else, so a second click on **Target** or the compact picker keeps the current choice.

Wide windows give the EQ and the compressor's four band columns most of the width, and share the rest between the limiter meters and the Phase frequency display. The panels share header height and spacing.

### Digital 5-band EQ

A clean digital mastering EQ. A real-time spectrum analyzer (FFT)
draws the post-EQ frequency content behind the response curve; toggle it with
the **FFT** button in the panel's top-left.
The EQ and limiter each add 67 samples of filter delay. Export compensates for both delays and the limiter lookahead. Bypass passes the dry stereo signal at the same delay as the EQ.

| Band | Type       | Default freq | Gain   | Q       |
| ---- | ---------- | ------------ | ------ | ------- |
| 0    | Low shelf  | 50 Hz        | ±12 dB | n/a     |
| 1    | Peaking    | 250 Hz       | ±12 dB | 0.3–6.0 |
| 2    | Peaking    | 1 kHz        | ±12 dB | 0.3–6.0 |
| 3    | Peaking    | 4 kHz        | ±12 dB | 0.3–6.0 |
| 4    | High shelf | 12 kHz       | ±12 dB | n/a     |

### Multiband compressor

Multi-Comp 2's Multiband mode: four frequency bands, Low, Low-Mid, High-Mid and High, split by three crossovers, each band with its own dynamics controls. The bus compressor settings do not apply to this stage.

Every control is on the page. Click the **MULTIBAND COMP** header, its status light or its label, to engage or bypass the compressor. Nothing else switches it: the band controls, **MIX**, **OUTPUT**, **AUTO MAKEUP** and the presets leave it engaged or bypassed as it was, so you can set it up while it is out.

Under the header and the preset picker is the band display, 20 Hz to 20 kHz from left to right. Each band that plays fills its stretch of the display in its colour, and its gain-reduction bar hangs from the top on a 0 to −20 dB scale. Three crossover handles, labelled with their frequency, sit along the bottom: drag one sideways to move that split. The display draws each crossover where the compressor plays it. The compressor keeps every crossover at least 1.5 times the one below, so a crossover set closer than that to the one below it plays, and is drawn, at 1.5 times that one. A band that is off has no stretch of its own: the band beside it is drawn across it, and the crossover that no longer splits anything turns dashed. A bypassed band's stretch is dimmed and reads **BYP**; a soloed band is outlined and reads **SOLO**. With the compressor bypassed the display reads **BYPASS**, and the bars and readouts rest at 0.

Below the display, the four band columns sit side by side: **LOW**, **LOW-MID**, **HIGH-MID** and **HIGH**. Each shows its band's gain reduction in dB beside the name, then three switches and five dials:

- **ON** switches the band on or off. At least two bands stay on: with only two left, their **ON** switches are locked. Switching a band off also clears its solo.
- **S** solos the band. It is unavailable on a band that does not play.
- **BYP** bypasses the band, which then passes unprocessed.
- **THRESH**, **RATIO**, **ATTACK**, **RELEASE** and **MAKEUP** set its dynamics.

Along the bottom are **MIX**, the blend of the compressed and the dry signal, **OUTPUT**, and **AUTO MAKEUP**, which matches the output's level to the input's, measured over about two seconds, by as much as 24 dB either way, and reaches that level within about a second of playback starting. Drag or scroll a dial. Double-click a dial or a crossover handle to put it back to its default, and Cmd-click it on macOS (Ctrl-click elsewhere) to type a value. Every band setting is saved with the session.

The compressor runs at Multi-Comp 2's own 2×. Its delay is part of the chain's latency whether it is in or out, and while it is out the plug-in does not run.

**Presets** (the **PRESET** dropdown under the header, which reads **Select preset...** until you pick one): nine genre starting points transcribed from a hardware portastudio's multiband compression chart: Basic CD, Pop, Pop Rock 1/2, Rock 1/2, Classic, Dance, R&B Hip Hop. The chart has three bands. Picking a preset writes its Low, Mid and High bands, with their threshold, ratio, attack, release and makeup, into Low, Low-Mid and High, sets the crossovers from the chart's two splits, switches High-Mid off and turns **AUTO MAKEUP** off. **MIX** and **OUTPUT** keep their values. The list opens inside the compressor's panel and shows every preset at once, and the other modules stay drawn while it is open. The panel shows the new settings at once. It is a one-shot apply: the picked name stays showing when you change a band afterwards, picking that name again applies the preset again, and the picker reads **Select preset...** again once another session opens.

### Brickwall limiter

The limiter is on by default. Click the **LIMITER** header to bypass or engage it. Bypass passes the dry stereo signal at the same delay, including lookahead. Live transitions blend the dry and limited signals.

The outside meters show left and right sample peaks at the **INPUT** and **OUTPUT**. The input LEDs turn from amber to white above the threshold. The red **CLIP** light stays on when an input sample exceeds 0 dBFS. Click the light or the **CLIP** label once to turn it off and clear the held input peak. The next overload lights it again. The centre **GR** meter fills downwards as the limiter reduces gain. A number and a pale line hold each meter’s maximum. Double-click a number to clear that meter’s peak. Clearing the input peak also clears **CLIP**. **Reset I** clears all three peaks.

- Drag **Thresh** from 0 to −20 dB to add up to 20 dB of input gain. Lower settings drive more of the signal into limiting.
- Drag **Ceiling** to set the output sample ceiling from −12 to 0 dB. The default is **−0.3 dB**. The limiter uses 4× oversampling to estimate peaks between samples. Reconstructed peaks can exceed the selected ceiling.
- The **Release** dial sets the recovery time from 10 to 1000 ms. Recovery depends on the signal and takes longer after deep, sustained reduction.
- The **Lookahead** dial sets how far ahead the limiter detects a peak, from 0.1 to 10 ms. The default is **2 ms**. Increasing it gives the limiter more time to respond and adds output latency.
- **LINK** applies the same gain reduction to both channels. It is on by default. Switch it off to limit each channel independently.
- **MODE** changes the hold and release behaviour. **Modern** is the balanced default, **Transparent** recovers faster and **Punchy** holds reduction longer.

Below the controls, **I LUFS** shows integrated loudness, **S LUFS** shows short-term loudness and **dBTP** shows the measured true peak.

With the limiter on for an offline master export, the decoded WAV samples stay within one PCM quantization step above **Ceiling** for 24-bit WAV and two steps for the 16-bit CD preset with dither. This limit applies to the largest absolute decoded sample across both channels. Reconstruction and MP3 encoding can produce different peaks.

### Phase module

The **PHASE** panel measures the post-limiter stereo signal without changing it or adding latency. It refreshes at 30 Hz while the mastering view is visible. Its on and off switch and its analysis settings save in the session; readings, held values, warnings, the selected display mode and the **Mono** monitor switch do not.

Click the **PHASE** header, its status light or its label, to switch the module on or off. It is on by default. Lit, the light is green while there is a reading and amber while it waits for one. Off, nothing is analysed: the readings show **--**, the graph reads **PHASE is off**, and **Mono** is released and greyed out until **PHASE** is on again. The held minima and warnings are kept for when it comes back, and **Bands**, **Q**, **Average**, the display mode and **Reset** still work. Switched back on, it starts a fresh analysis window, and **Mono** stays off until you switch it on.

- **Bands**: 4 to 64 logarithmic frequency bands from 20 Hz to 20 kHz, default **16**. Frequencies above the device's Nyquist limit are unavailable.
- **Q**: **0.25 to 8**, default **2**. Higher values select narrower frequency regions; lower values give wider overlapping bands.
- **Average**: **50 to 5000 ms**, default **500 ms**. This is the correlation time constant. A longer setting steadies the reading.
- **Reset** clears held correlation minima and sticky warnings.

**Correlation** shows segmented bars from -1 to +1 against a labelled logarithmic frequency axis. Positive values shade from yellow to green; negative values draw red, and a pale mark holds each minimum. The graph grows with the panel height. The smaller **Overall** bar and its readout measure the full available frequency range directly, so a healthy overall reading can still accompany a negative band. Click a band to read its frequency range, correlation, held minimum and **Mono loss**. Drag or scroll the blue **Bands**, **Q** and **Average** knobs; double-click a knob to restore its default, or Cmd-click its value on macOS (Ctrl-click elsewhere) to type. Expand **Details** for timing guidance and individual held warnings. Scroll the panel in a short window.

A band that stays below zero for 250 ms of analyzed audio gets a sticky red marker and increases the held warning count. **Details** lists each **Out of phase: [low] to [high] Hz** warning. Silence alone does not create a warning. Warnings and minima survive seeks, stage changes and native-panel recreation; **Reset**, loading another source, or changing the band count clears them. Changing Q or the device rate starts the current estimates again while preserving held results. Missing reader blocks, interrupted playback and discarded backlogs also start a fresh analysis window. The panel reads **Warming up** until enough new audio has arrived.

Choose **Coherence / time** for magnitude-squared coherence bars from 0 to 1; expand **Details** for the selected band's timing readings. High coherence means the channels share a stable relationship. Low coherence can be normal stereo width. Coherence needs sustained audio across independent FFT windows; it uses an averaging time of at least eight FFT windows, so it can take much longer to settle than **Average**, especially at low frequencies and high Q. **Details** shows the actual FFT window and coherence averaging time; silence or a single brief sound cannot establish confidence.

**Wrapped offset** expresses the L/R phase angle as milliseconds and cannot identify a unique delay. A single tone is ambiguous. **Fitted R lag** needs sustained coherent energy across enough frequencies and can remain unavailable on music or changing noise. Positive values mean R lags L. The supported fitted range is plus or minus one-sixth of the FFT window, shown in milliseconds; treat it as a bounded estimate, since larger delays can alias. The panel does not correct timing or polarity.

**Mono loss** compares the energy of `(L+R)/2` with the mean stereo-channel energy. Identical channels read **0 dB**; more negative values mean more loss when folded. A polarity-inverted pair approaches complete cancellation. A signal on only one channel reads about **-3 dB**, with correlation and coherence unavailable. The **Overall** mono figure gives the same comparison across the full available range.

**Mono** folds live monitoring to `(L+R)/2`, with a short smooth transition. The analysis tap and loudness meters stay stereo, and exported or bounced files are unchanged. This temporary monitor setting remains in effect until you switch it off or quit; it is not written to the session. Analysis pauses during master export and starts a fresh window afterwards.

## Loudness metering

The right of the transport row shows four loudness readouts, each a dash until there is a reading:

- **TP**: True Peak in dBTP (4× oversampled).
- **M**: Momentary LUFS (400 ms window).
- **S**: Short-Term LUFS (3 second window).
- **I**: Integrated LUFS (entire program, gated per BS.1770).

The **Target** picker beside them offers one row per loudness target: **Off**, **Spotify / YouTube / Tidal** (−14 LUFS / −1 dBTP), **Apple Music** (−16 LUFS / −1 dBTP), and **Broadcast (EBU R128)** (−23 LUFS / −1 dBTP). With a target picked, the **I** cell turns green within 0.5 LU of it, yellow within 2 LU and red beyond, and the **TP** cell turns green at or under the target's ceiling and red over it. **Off** leaves both neutral. Pressing **Reset I** clears the integrated reading so you can re-measure from a known point.

The integrated reading measures up to an hour of material loud enough to count. Silence and anything below −70 LUFS is discarded by the standard's gate and does not use up that hour, so leaving the meter running between takes costs you nothing. Past the hour it holds where it is rather than continuing to absorb material, so for anything longer, reset it and measure the section you actually care about.

Saving the session, with **Save** or **Save As…**, leaves all four readings as they are. They start again when you press **Reset I**, load another mix or open another session, and whenever the audio engine restarts, for instance for a change of audio device, sample rate, block size or **Effect oversampling**, or to render offline. The one exception is a finished **Export master…**: afterwards **Integrated** and **True Peak** show the whole master it rendered.

## Exporting the master

**Export master…** renders the mastering chain offline. With no mix loaded it only puts "Load a mix first, then export." on the line beside the buttons. Otherwise it opens the **Export master as** menu under the button: pick a delivery preset first, **WAV 24-bit — session rate** (archive/streaming), **WAV 16-bit 44.1 kHz — dithered (CD)**, with TPDF dither, or **MP3 320 kbps**, then a destination (defaults to `master.wav` / `master.mp3` in the session folder), which asks before replacing a file that is already there. It will not replace the mix it is rendering from, since the export reads the mix while it writes: a destination that is the loaded mix, by its name, without its extension, through a link, or in another case where the filesystem ignores case, is refused before anything asks, with the alert "File is the loaded mix": "This file is the mix the master is rendered from: [file name]. Exporting over it would destroy the mix, so nothing was exported and nothing was changed. Choose another name for the master." The mix stays loaded, untouched. A progress dialog, **Exporting master...**, shows the output path and a bar. The render runs as fast as the CPU allows. **Cancel** stops it, and any previous file at the destination stays intact if the export is cancelled or fails. A file there that has changed since you agreed to replace it is not replaced: the export stops and says so. A successful export publishes the finished file at the destination. When it is done, the dialog names the file it wrote, **Copy path** puts its full path on the clipboard, and **Close** puts the dialog away.

Opening another session dismisses a finished export. If you still have the **Load mix…** or **Export master…** browser open from the previous session, choosing a file there has no effect on the new session.

If the progress window cannot open, Dusk Studio reports "The progress window could not open. The export did not start." and leaves the destination untouched. Hover over a shortened path to read it in full. If **Copy path** reports "The clipboard is unavailable.", the exported file is still on disk.

\newpage

# Recording

![Eight tracks armed simultaneously in RECORDING stage.](docs/images/rec-01-arm-multiple.png)

The recording workflow in Dusk Studio is intentionally simple. There are five steps.

1. Switch to the **RECORDING** stage.
2. Choose each track's input source.
3. Click **ARM** on every track you want to record.
4. Optionally enable count-in, punch, or loop.
5. Press **Record** on the transport.

## Setting the input

For an audio track, the **Input** list in the input settings holds **In N (follow)**, **None**, and **In 1 (fixed)** to **In 24 (fixed)**; inputs your audio device does not have are greyed. The default, **In N (follow)**, makes track 1 read input 1, track 2 read input 2, and so on — useful when you're tracking a band live and you have wired the patch bay one-for-one.

For a stereo track, you select two inputs (left and right) independently.

For a MIDI track, you select a MIDI input port and a channel filter. The activity lamp at the input settings' top right blinks each time a MIDI message arrives, so you can confirm your controller is talking to the right track.

### MIDI hot-plug

On Linux, plugging in a MIDI controller while Dusk Studio is running is enough — the new port appears in the input dropdowns by itself, and tracks whose saved port just came back re-attach to it.

The MIDI port lists on Linux leave out Dusk Studio's own ports, so its MIDI output cannot loop back into its own input. Another copy of Dusk Studio running at the same time is listed like any other program.

The one rule: the port list is only rebuilt while the transport is **stopped**. Plug something in mid-take and nothing happens until you hit stop, at which point it appears. That is deliberate. Rebuilding the port list briefly interrupts audio, so a controller waking up — or a USB hub blinking — can never put a hole in a take you are recording.

On macOS and Windows, use **Rescan devices** in Audio Settings after plugging a controller in.

Pressing **Rescan devices** during playback or recording also defers MIDI port enumeration until Stop, so it cannot interrupt the take.

## Arming a track

Click **ARM**. The button lights red. Until at least one track is armed, Record does not start a take and shows **Cannot record**, explaining that no track is armed.

## Monitor mode

Click **IN** to monitor the live input through the channel strip. When the IN light is on, you hear yourself in real time, processed by the channel's EQ and compressor (and any plugin you have loaded on the insert).

**IN** adds your input to what the track plays. On a track that already holds a take you hear the take and yourself together, in playback and before and after a punch. With **IN** off nothing of the input is heard, and the track still plays its take wherever the recording captures nothing.

A MIDI track that holds regions of its own plays them the same way. While it records with **IN** off, its instrument plays those regions alone and does not hear your keys; the recording and the track's **MIDI out** port still get them. Turn **IN** on to hear yourself. With **MIDI Merge** on you hear your keys while you record, whatever **IN** is set to (see *MIDI Merge*).

## Print mode

Click **PRINT** to record through the channel's insert, gate, EQ, and compressor. Leave it off to record dry and adjust these effects after the take. PRINT is off by default. The button is there on an audio track that is empty or armed; on one that holds a take and is not armed it reads **FREEZE**, so arm the track to switch PRINT.

A printed take already holds what the channel did to it, so it plays past the insert, gate, EQ and compressor it was recorded through, straight to the fader and pan. Nothing is applied twice, in playback, in a bounce or in a freeze.

**Recording settings and mixing settings.** Once everything on a track was recorded with PRINT, its channel has two sets of settings for the phase switch, the insert's bypass, the gate, the EQ and the compressor with its sidechain:

- The **recording settings** are the ones the takes were printed through. The channel shows them while **ARM** and **PRINT** are both lit in the RECORDING stage. They act on your input alone, and the track plays its takes past them, so a retake or a punch-in goes through the sound you tracked with. Change them before you press Record if you want another sound.
- The **mixing settings** are on the channel the rest of the time: with ARM or PRINT off, and in the MIXING, AUX and MASTERING stages. They start out clean, with everything switched off and the insert bypassed, and act on the printed takes once. Bounces, stems and FREEZE always use them, whatever is armed.

The channel changes over when you press ARM or PRINT or go to another stage, and does so without a click while the song plays. The tooltip of the PRINT button says which of the two the channel shows. Record pressed in another stage with ARM and PRINT lit prints through the recording settings too; the mixing settings come back when the take ends. The fader, pan, mute, solo, bus assigns, aux sends, fader group and automation are the same in both. The session saves both sets.

The insert itself is shared: each set only remembers whether it is bypassed. A plugin you pick while mixing is bypassed in the recording settings, so it does not get into the next take, and the other way round. A plugin that is in both has one set of controls, so turning them in the mix changes what the next retake prints, and so does replacing it.

A track that holds a dry take too has one set of settings. Its printed takes play past them and its dry takes through them. While ARM and PRINT are lit in RECORDING its dry takes play past them as well, so that they act on your input alone. To treat the printed takes in the mix, move the dry ones to another track. A printed take moved to another track plays through that track's channel like any other recording.

The channel goes back to one set when the printed takes are deleted or their recording is undone, as long as you have not touched the mixing settings.

**Takes from earlier versions.** Takes say how they were recorded since Dusk Studio 0.18. A take printed with an earlier version does not, so it plays through the channel as it did there, and what was printed is applied again. To put that right, right-click the take in the audio region editor and tick **Recorded with PRINT**; the item is under **Properties** too. The mark covers the take and every region cut from it, and says that they were printed through the settings the track records with now, so the channel gets its mixing settings as it does after a new printed take. Clear the tick on a dry take that was marked by mistake. The mark is one undo step.

A channel's EQ adds a little of the console's colour even when it is switched out. Printed takes have it already, so a channel with mixing settings that plays printed takes only adds none until you switch its EQ in.

The channel delays what passes through it: by the compressors' 73 samples at 44.1 and 48 kHz and 79 at 96 kHz while any channel compressor is engaged, by the EQ at 2× and 4× **Effect Oversampling**, by an insert plugin's latency and by the track's delay compensation (see *Latency compensation*). A printed take is placed with that delay taken out, so it lands on the timeline where a dry take of the same input lands, to the sample. At 4× the EQ's delay is 26.5 samples, and the take is placed to the nearest sample. A punch window holds what you played inside it, and each loop pass holds what you played in that pass, up to the wrap.

PRINT is read when you press Record: switching it during a take changes the next take, not this one. Pressing Record while playing pauses the audio for a moment, and the channel's compressor keeps the gain reduction it had through it, so a take printed through it starts at the level it was compressing to.

A take keeps the delay the channel had when it started recording, so it never jumps. The count-in, the pre-roll and the stretch before a punch-in record nothing, so a delay that changes in them is the take's delay from its first sample. If the delay changes during the take, the rest of the take lands later or earlier by the difference: engaging the first channel compressor while recording, for instance, puts the rest of the take 73 samples late at 48 kHz. Engage the compressor before the take starts recording; its delay then stays until the transport is stopped with every channel compressor bypassed.

When you press Stop, what you played in the last moments is still inside the channel, so a printed take ends that much earlier than a dry take of the same input: by the channel's delay, 73 samples or about 1.5 ms at 48 kHz with a compressor engaged.

## Count-in

Toggle **C/I** on the transport bar. The next time you press Record, the metronome will click for one full bar before recording actually starts. The playhead rolls back by one bar so that the first recorded sample lines up with the intended start position.

The count-in always uses the metronome click, even if you have the click disabled for normal playback. It clicks once on each beat of that bar, at the tempo the song has there, and with the metronome off it ends with the bar: the first beat of the take is silent. A track being recorded plays what it already holds during the count-in, up to the sample the recording starts on.

## Punch recording

To overdub a specific section without erasing material before or after:

1. Set the **punch in** and **punch out** points. Drag across the timeline ruler and choose **Set punch in / out here**, or right-click the ruler at each point and choose **Set punch in here** and **Set punch out here**. You can also press **Shift+[** and **Shift+]** at the playhead. Every way turns punch on as soon as the in point sits before the out point.
2. Check that the **Punch** button on the transport bar is lit. **P** or the button turns punch off and on again without moving the brackets.
3. Right-click the **Punch** button to set the **pre-roll** seconds (how much existing material plays back before the punch-in) and the **post-roll** seconds (how long the transport keeps rolling past the punch-out before auto-stopping). Each has an enable toggle in the same menu, so you can switch a roll off without losing its seconds value. Post-roll defaults to 0 (off).
4. Press Record. Playback begins at the pre-roll position, or where the playhead already is if that is further back. The track plays what it already holds up to the punch-in, and again from the punch-out, so you hear the part you are playing into. The stretch before the punch-in clicks while the metronome is on, whatever its right-click menu says about recording; with **C/I** on, the last bar before the punch-in clicks with the metronome off too. Recording begins exactly at the punch-in sample and ends exactly at the punch-out sample, on a track with **PRINT** on too. The audio before and after is untouched.

You can also right-click the ruler to set the punch in and out points separately. Punch arms automatically once the in point is before the out point; equal points leave it off.

When the new take begins, a 64-sample raised-cosine fade-in shapes its edge against the existing material. When the new take ends, a 64-sample fade-out shapes the other edge. The result is a click-free splice.

While you record, the old take fades out over 64 samples from the punch-in and back in over 64 samples from the punch-out. Between them it is silent, and you hear your input alone with **IN** on, or nothing with it off. The old take never gets into the new one: with **PRINT** on it plays past the insert, gate, EQ and compressor, which work on your input alone. On a MIDI track the notes of the old regions end at the punch-in, and a note they still hold at the punch-out sounds again there; with **MIDI Merge** on they play on through the punch instead. An edit you make to the track while it records is heard wherever the old take plays.

## Loop recording

To repeat a section while you experiment:

1. Set the loop region with the **[** and **]** keys at the desired in and out positions. Loop turns on as soon as the in point sits before the out point.
2. Check that the **Loop** button on the transport bar is lit. **L** or the button turns loop off and on again without moving the brackets.
3. Press Play (for loop playback) or Record (for loop recording).

In loop play, the transport wraps at the loop boundary indefinitely. At each wrap a MIDI track ends only what its regions were playing: their notes stop with note-offs, and a pedal, mod wheel, expression, pitch bend or pressure the regions moved goes back to its default unless the loop start sets it again. Notes the regions hold across the loop start sound again, and a pedal the loop start holds goes back down just after their notes have ended. With **IN** on, keys you hold through the track's input, your own sustain pedal, and the release and reverb tails still ringing carry on across the wrap. An instrument has one key of each pitch and one sustain pedal per channel, so a key a region is playing too, on the same channel, ends with the region's note, and your pedal comes up with the regions' own when they hold one on your channel. A seek or scrub while the transport rolls, and pressing Play with **IN** on, do the same. A wrap, seek or Play that would have to end more than 48 of the regions' notes and pedals at once sends all notes off and all sound off on every channel instead, and that ends what you hold too. Loop recording also wraps and creates a new take on each pass. On an audio track every pass is kept as a take on the track, up to **1,024 passes** in one loop take, and the newest pass is placed on the timeline; pick between the passes in the audio editor's take lanes. With **PRINT** on, a pass holds what you played in it up to the wrap, though the channel delivers the last moments of it after the transport has wrapped. With **MIDI Merge** off, a MIDI track keeps the current pass plus up to **8 previous passes** attached to one range-aligned region, so you can cycle performances after stopping. A last pass you stop part way through is the one on the timeline, and the rest of the loop stays empty until you pick a longer pass from the region's takes. With **MIDI Merge** on, each pass adds its performance to the region instead. A loop must be at least 128 samples long to record.

With Punch enabled, each pass records only the overlap between the loop and punch ranges, and plays what the track held when you pressed Record over the rest of the loop. Pressing Record anywhere inside the loop aligns the gesture to that effective capture start before count-in or pre-roll begins, so every pass covers the same timeline range. Punch post-roll auto-stop is suspended during loop recording; press Stop when you are finished.

Silent audio passes remain available as takes. Empty MIDI passes are omitted because they contain no note or controller performance to recall.

## MIDI Merge

**MIDI Merge** on the transport bar or piano-roll toolbar adds a MIDI performance to an existing unlocked region instead of replacing its notes and controls. It starts off and is saved with the session. Set it before recording; it cannot be changed during a take. Audio recording works as before.

An overlapping region keeps its notes, channel controls and previous takes. A pass that overlaps several regions joins the one it starts in, or the first one it reaches if it starts before them all. Recording beyond either edge grows it without moving the existing performance or its previous takes in time. Incoming MIDI is audible while recording with Merge on even when **IN** is off, alongside the existing region. If there is no region to merge into, the pass creates one. Recorded notes join playback on the next loop pass, including a note at the loop start. In loop recording, each completed pass is one undo step, available while the transport is still rolling. Stopping adds the final partial pass as one step. Undoing a pass removes only that pass; Stop does not put it back. A pass with no recorded events adds no undo step.

MIDI recording keeps notes, control changes, 14-bit pitch bend, channel pressure, polyphonic pressure and program changes. They are saved and played back with the region. The piano roll's CC lane edits control changes; the other channel controls play back unchanged.

## Where files are saved

When you save a session, Dusk Studio creates a folder structure:

```
MySession/
├── session.json
└── audio/
    ├── track01_20260526-143025.wav
    ├── track02_20260526-143025.wav
    └── ...
```

A session you have not saved yet records into the `audio/` folder of `~/Music/Dusk Studio/Untitled` (or the first `Untitled N` without a saved session, recovery file, notes, MIDI recovery files or backups), and **Save As** copies its takes into the folder you choose.

Every recorded audio file is a **24-bit WAV** at the session's sample rate. Filenames include the track number and a timestamp so re-recording the same track on the same day still produces distinct files.

MIDI tracks keep their notes and channel controls embedded in `session.json`. The session's `midi/` folder also keeps them as Standard MIDI Files, called MIDI recovery files, so a damaged `session.json` does not take the MIDI with it. Each recorded MIDI pass is written to `midi/takes/` as a file of its own, at **Stop** with **MIDI Merge** off and as each pass is merged with it on. That includes every pass of a loop take, even the ones older than the 8 previous takes its region keeps. Opening a session, every save and every autosave write each MIDI track's files to `midi/tracks/`: a playing file with the regions that play, as they play now, when a region of the track plays, and a takes file with the muted regions and every region's previous takes, when the track has a muted region or a previous take. Each is written only when it differs from the newest one of its kind there, so opening a session again unchanged writes nothing, and Dusk Studio never replaces a finished file in `midi/takes/` or `midi/tracks/`. When you undo back to the saved session after an autosave, the autosave is removed and the track's files are written again, so the newest ones hold the saved session. Files written in the same second are numbered `_002`, `_003` and on, and once a second has 999 the names go on in the seconds after it, so sorting by name keeps them in the order they were made. **Save As** takes `midi/` along to the new folder. The first save of a session you had never saved moves its MIDI recovery files out of its `Untitled` folder, so that folder can hold the next new session. *Backups and recovery* under *Saving and loading sessions* says how to get MIDI back from these files.

## Takes

Every recording pass on an audio track is kept on that track as a take, named **Take 1**, **Take 2** and so on in recording order. A take is the whole pass. Recording over it later never trims it, so no take loses audio. A new take is numbered one past the highest **Take N** on the track, so a take you renamed does not count, and deleting a take never renumbers the others.

Only the newest pass is placed on the timeline. Where it lands over older regions, those regions are cut back to meet it with a short crossfade at each join, and a region it covers completely leaves the timeline. The takes those regions came from stay whole on the track, so any part of them can be put back from the take lanes in the audio region editor (see *Take lanes* in that chapter).

- A punch inside an older region splits that region around it. Both pieces keep playing the older take.
- Splitting or deleting a region leaves its take on the track. **Undo** puts the region back.
- **Undo** right after recording removes the new region and the takes that pass added. **Redo** brings them back.

When a track has two or more takes, the tape strip shows the count, for example **3 takes**, beside the track name. A track with one take and no region on the timeline shows **1 take**, so a take whose region you deleted is still easy to reach. Click the count to open the audio editor on the track's take lanes. A frozen track refuses with **Track is frozen**; unfreeze it first.

A region names its take only while it plays that take's audio. **Reverse region** and a join that has to render a new file make a region that names no take (reversing it back names the take again), and a pasted region keeps naming its take only on a track that holds that take.

A region that names no take (an imported file, a reversed or rendered region, or a region an older session loads without one) first becomes a take of its own when something is recorded or put from a take lane over it, so the audio cut away from it can be put back. It gets a lane in the audio editor like any other take.

With **MIDI Merge** off, a MIDI take replaces what it was recorded over. An older region that reaches past either end of the take keeps its notes and controls there, and is one region on each side of a punch. A note under way at the punch-in ends at it, and one still held at the punch-out sounds again from it, as you heard it while recording. A pedal, pitch bend, pressure, mod wheel or expression held across the punch returns to rest at the punch-in and is set again at the punch-out. What the take covered becomes a previous take of the new region, and **Undo** puts the older region back in one step.

MIDI tracks keep their own take history. Each MIDI region holds up to **8 previous takes**; see *Take count and MIDI take cycling* under The tape strip. Merging preserves that history while adding to the current performance.

Sessions saved by Dusk Studio 0.14 load with each region's old take history as takes on its track, numbered oldest first. The audio files are not touched. Sessions and autosaves use format 19 to protect the choice of plug-in or hardware on each insert, the mark on takes recorded with PRINT, a track's recording and mixing settings, banked MIDI bindings and Digital compressor settings. The six EQ filters keep their Digital controls. Format 13 sessions retain their shared EQ settings and drop the two Digital-only bands. Keep a copy before saving if you still need a build that reads only format 18 or earlier.

Opening a newer format leaves the current session in place and raises the **Session needs a newer Dusk Studio** alert. The status bar reports **Session format [file version] is newer than supported format [supported version]. Upgrade Dusk Studio to open: [session name]**.

## Recording errors

If Dusk Studio can't open a file for writing (full disk, permission denied, missing audio directory), the error is captured at record start and displayed as an alert before the take begins, listing the affected tracks. You don't lose a take thinking it was captured.

If the audio device changes while Record starts, the take does not start. The alert says **Recording could not start because the audio device changed. Check Audio Settings, then press Record again.**

If something goes wrong mid-take (ring-buffer overrun on a stressed disk, MIDI FIFO overflow), an alert appears when you press Stop. The portion of the take that was written successfully is preserved. In a loop take, a pass that hit a failed write is dropped whole, and the other passes are kept.

A loop take keeps up to 1,024 passes per track. Passes past that are not recorded, and the same alert at Stop lists the track with "loop passes not recorded (past 1,024 in one take)". Every earlier pass is kept.

\newpage

# The tape strip

![Tape strip with regions, markers, and a loop bracket.](docs/images/np-09-tape-strip.png)

The tape strip is Dusk Studio's timeline view. It is collapsed by default. Click **▾ TIMELINE** at the top right of the transport bar (or the small drawer-handle below the bar) to expand it.

When expanded, the channel strips automatically compact so that the timeline gets vertical space. When there is room, the channel EQ shows its header, mode selectors, and response graph. A short strip shows the active EQ type in its header to leave room for the fader and meter. Click **EQ** or the graph to open the full editor. Click the down arrow to show the band selectors and inline controls when the strip has room. Click the up arrow to return to the graph preview. Each channel, bus and master compressor shows a numbered gain-reduction lamp row below its header. Click **COMP** to open its full editor. The compact channel shows the PAN knob and value on one row, leaving space for the fader and LED meter. The peak value is centred under the meter.

## Layout

```
            time ruler  | ◀ playhead
┌──────────┬─────────────────────────────┐
│ Track 1  │ ▓▓▓▓▓▓░░░░░  ▓▓▓▓▓▓▓▓░░░░░░ │
│ Track 2  │ ░░░  ░░░░░░  ▓▓▓▓▓▓▓▓▓▓▓░░ │
│ Track 3  │           ░░░░  ░░░  ░░░░░ │  (MIDI region)
│ Track 4  │ ▓▓▓▓▓▓▓▓▓▓▓░░░░  ░░░░░░░░░ │
└──────────┴─────────────────────────────┘
```

The left column shows each track's colour and name (its number until you name it). The right area is the timeline canvas.

Click a name to select that track. A moment later, once the click can no longer become a double-click, the console pages to its channel strip and puts the gold focus ring on it, so the **A / S / X** shortcuts act on it. The selected track's row is lit in its colour whichever way you picked it: its name here, one of its audio regions, or its channel strip.

To select several tracks, **Shift+click** a name to take in every row shown between it and the name you last clicked without Shift (a track hidden between them stays out), or **Cmd/Ctrl+click** names to add them to the selection or take them out. These clicks leave the console where it is. Every selected row is lit, and **A / S / X** act on all of them: when any selected track already has that state on, the key turns it off on every selected track, and otherwise turns it on for all of them. A track that can't be armed (a frozen track, or an audio track with no input) stays off, and never keeps **A** from disarming the rest. Right-click a name for the [track name menu](#track-name-menu).

Double-click a name to rename the track in place. **Enter**, or clicking anywhere else, keeps the new name; **Escape** keeps the old one. An empty name falls back to the track number, and **Cmd/Ctrl+Z** undoes a rename.

Drag a name up or down to move the track to another row. A line shows where it will land, and the tracks between its old row and the new one each shift one slot to make room. Everything on the track goes with it: name, colour, regions and takes, channel strip settings, the insert with its plug-in's current state, and automation. A track you haven't named shows the number of the row it lands in. A take solo stays on its track, and so does an audio editor that is open when you undo or redo a move. Every track that changes row, the shifted ones included, keeps the input it had: an input that followed the track number becomes that same input, fixed, so the track still records from the same channel. Drag one of several selected names and they all move together as one block, in their order. With **ALL** off, a drop between two shown rows lands right after the upper one, so the hidden tracks under that row stay under the moved track; a drop just above a row that is moving leaves the tracks where they are. **Escape** cancels the drag, and a click that doesn't drag still selects the track as before. After the drop the console pages to the moved track.

A move is one undo step, and its undo sets the inputs it fixed back to following the track number. It clears the undo history from before it, though, because those steps name tracks by their number. The move's undo and redo wait while a menu or a dialog is open, since it may be acting on a track by its row. An open editor doesn't hold them up: a plug-in editor or a strip's EQ, aux, I/O or hardware insert panel closes if its track changes row, and stays open otherwise. Stop playback before moving tracks, unfreeze any frozen track that would move or shift, and let a plug-in that is still loading on one of them finish: otherwise the move is refused with [Can't move tracks](#cant-move-tracks). Plug-in parameter and track MIDI controller bindings stay on the track number, so after a move they drive whichever track now sits there.

## The ruler

The top band shows bars and beats (when the clock display is in Bars mode) or minutes and seconds (when in Time mode). Below the bar/beat band is a pill row showing markers and loop/punch brackets.

Click the ruler to seek the playhead. Drag across the ruler, then choose **Set loop here** or **Set punch in / out here** from the menu. **Cancel** leaves the ranges unchanged.

## Regions

Audio regions show the waveform of the source audio inside the region's trim. Dusk Studio reads the waveforms in the background, also while the **TIMELINE** is collapsed, so they are there when you expand it. Right after you open a large session the last ones can take a few seconds to appear. MIDI regions draw notes at their positions and pitches, with each mark spanning the note's duration inside the region. The left edge of each region is its start and the right edge is its end.

A MIDI region plays only what lies inside it. A note that runs past the right edge stops at the edge, and a note that starts after it does not play. A note still sounding at a loop end stops there, without cutting the notes you play live.

An edit made while a MIDI track plays never leaves a note hanging. Mute, move or delete a region, switch its take, edit its notes in the piano roll, change the tempo, or undo or redo any of these, and each sounding note the timeline no longer plays where the transport is gets its note-off at once. While the regions left still hold a sustain pedal there, the note rings on under it as any released note does, until that pedal comes up; when the edit takes the pedal away (its region muted, moved, deleted or cut short), the pedal comes up after the note-off and the note ends. The same goes for an edit that stops no note: a pedal, mod wheel, expression, pitch bend or pressure the regions held there and no longer hold goes back to its default, so notes released earlier stop ringing under a pedal that is gone. The track's other notes play on, and a note the edit leaves under the transport ends where it now ends. Pressing **Record** during playback stops the notes an armed MIDI track was playing and lets its regions' pedal up. A pedal you hold on the same channel comes up with it.

### Selecting and moving

- Click a region to select it. Other regions deselect.
- **Cmd+click** (Linux/Mac) or **Ctrl+click** (Windows) toggles selection — useful for moving multiple regions together.
- Drag a region body to move it. With **SNAP** on, it snaps to the grid resolution. A locked region, audio or MIDI, takes the click but doesn't move.
- Drag the left or right edge to trim.
- Drag the pink fade discs in the top corners to set fade-in / fade-out lengths.

The selection stays on a region while you edit it, so you can nudge it again, or press **Alt+T** on a MIDI region, without clicking it first. Undo, redo, and anything that adds or removes regions (split, paste, duplicate, join, delete) clear the selection.

While you hold a region drag, Undo, Redo, Cut, Paste, Split, Duplicate, Delete and the nudge shortcuts do nothing. Release the mouse before using them.

### Splitting

Position the playhead and press **Cmd/Ctrl+E** to split the selected region at the playhead. Or right-click and choose **Split**. (**T** shows / hides the timeline.)

### Duplicating

**Cmd+D** clones the selected region and places the copy immediately after the original.

### Nudging

**Cmd+←** / **Cmd+→** nudges the region by one beat. Hold **Shift** to nudge by a bar.

### Right-click menu

A right-click on any region shows a context menu:

- **Loop region**: set the transport loop to span the region's boundaries.
- **Split at playhead**.
- **Join selected regions** (enabled when two or more regions are selected): glue them into one. Regions that together play one unbroken stretch of one recording at one gain become a single region of it, with no fade left at the joins. Otherwise the join renders a new file that plays as the regions did, fades and crossfades included. The file is stereo when any of the joined regions plays a stereo file, so it sounds the same on a mono track or a stereo one. Regions recorded with PRINT join only with regions that were printed through the same settings.
- **Label**: type a custom name.
- **Mute** the region (silences it without deleting it).
- **Lock** the region (prevents accidental edits).
- **Reverse region** (non-destructive: renders a reversed copy into `takes/` and points the region at it; undoable). Reversing a reversed region plays the original audio forward again, trimmed the same way, without rendering anything.
- **Color**: a palette of 8 accent hues plus **Reset to track colour**.
- **Delete region**.

On a locked region, **Split at playhead** and **Delete region** are unavailable, and **Join selected regions** is unavailable while any of the selected regions is locked, or when some were recorded with PRINT and others were not.

Normalize is not on this menu — it lives in the audio region editor (double-click the region).

A MIDI region's menu has **Loop region**, the label, **Mute**, **Lock**, a **Takes** submenu when the region has more than one take, **Color** and **Delete region**.

### Track name menu

A right-click on a track's name in the left column acts on every region, audio and MIDI, on the selected tracks. If the track you right-click isn't selected, it becomes the only selected track first. The menu's header reads **Track** and the track's number, or counts the tracks. Frozen tracks sit the whole menu out: their regions aren't counted, offered or changed. Every item that edits regions is one undo step; **Loop region span** sets the transport loop, which undo doesn't cover:

- **Loop region span**: set the transport loop from the earliest region start to the latest region end.
- **Split at playhead**: split every audio region the playhead crosses.
- **Reverse regions**: reverse every audio region, as **Reverse region** does.
- **Mute regions** / **Unmute regions**: the item reads **Unmute regions** when more than half of the regions are already muted.
- **Lock regions** / **Unlock regions**: the same, for locking.
- **Color**: the region palette, with **Reset to track colour**. It colours the regions, not the tracks.
- **Delete regions**.

Split, reverse and delete skip locked regions. The region-only items (join, label and a MIDI region's takes) stay on the region menu.

### Take count and MIDI take cycling

An audio track's takes are reached from the take count beside its name, for example **3 takes**, which opens the audio editor on the track's take lanes (see *Takes* under Recording). Audio regions have no take submenu and no take cycling.

A MIDI region with more than one take shows a **T 1/N** pill in its top-left corner. Right-click it and pick from the **Takes** submenu, or select it and press **Alt+T** for the next take and **Alt+Shift+T** for the previous one. With the piano roll open, the keys step the region the roll shows.

## Markers

Press **M** to drop a marker at the current playhead. A marker pill appears in the ruler's lower band, and a naming prompt opens with the auto-generated name pre-selected — type the real name and press Enter, or press Escape to keep the default. Adding a marker from the ruler's right-click menu prompts the same way.

- Drag a marker pill to move it.
- Right-click for **Rename** and **Delete**.
- **Rewind** and **Forward** transport buttons jump to the previous and next marker.

Once a song has markers, the mini timeline strip (shown below the transport when the **TIMELINE** is collapsed) draws a tick for **every** marker and name flags where space permits, with the **current section** — the most recent marker at or before the playhead — brightened, or darkened in Light mode. It tracks the arrangement as you play. Click a marker (tick or name) to jump to it; **double-click** a marker to rename it.

## Loop and punch brackets

Loop and punch ranges show as coloured brackets in the ruler, with a tinted band across the tracks.

- **Green**: loop start and loop end.
- **Red**: punch in and punch out.

A bracket is drawn solid while its mode is on. While the mode is off a set bracket stays on screen, drawn hollow and faint, so you can see at a glance that the range is set but not armed.

Drag the bracket ends to adjust. The keyboard shortcuts **[** and **]** set the loop in and out at the current playhead. Hold **Shift** to set punch in and out instead. The ruler's right-click menu has **Set loop in here**, **Set loop out here**, **Set punch in here** and **Set punch out here**. Brackets placed with these keys or the menu turn their mode on once the in point sits before the out point, and off again if a new point leaves the in point at or after the out point. **Clear loop** and **Clear punch** remove the brackets and turn the mode off.

## Zoom

- **−** / **=** (or **+**): zoom out, zoom in.
- **0**: zoom to fit the entire timeline width.
- **Cmd/Ctrl+mouse wheel** over the timeline: zoom around the cursor.

Recording keeps your zoom. When the playhead reaches the right-hand edge the view turns the page, so the take you are recording stays in sight whether or not **Chase** is on. If Stop sends the playhead out of sight, the view goes back to it.

## Drag-and-drop import

Drop audio or MIDI files onto the tape strip: WAV, AIFF, FLAC or MIDI files on this computer. A link dragged from a web browser is not a file, so the strip ignores it, even when its address ends in `.wav`. The files land at the playhead, the same place **File → Import Audio or MIDI…** puts them; hold **Alt** as you drop to land them where the pointer is instead. On GNOME with Wayland, where Dusk Studio runs through XWayland, a drag from GNOME Files or another Wayland app arrives without the Alt key, so those files land at the playhead. While you hold files over the strip, a line shows where they will land, as long as that spot is in view on the timeline. If you drop one file, the **Import target picker** opens to confirm the destination track. If you drop several, the **Multi-import target picker** opens with one row per file, each row showing the file name and a destination dropdown. Use **Auto-assign** to assign files to tracks in order; **Clear** removes those assignments. You can choose each destination manually. Each file needs a distinct track. A destination whose mode doesn't suit its file is marked `mode will flip`, and importing switches that track to the file's mode: Mono or Stereo for an audio file by its channels, MIDI for a MIDI file.

The Import target picker lists every track with its mode and what it holds, audio and MIDI regions alike; a track reads **empty** only when it has neither. Tracks already in the file's mode come first, empty ones before the rest. The tracks the import would switch follow, greyed, again empty ones first, each marked **will switch to Mono**, **Stereo** or **MIDI**. **RECOMMENDED** marks the track you dropped the file on. When you import from the File menu, or the import would switch the track you dropped on while it holds regions, it marks the top track of the list instead. A track the import would switch while it holds regions is never recommended, so when every track is like that, none is marked. The track you dropped the file on starts selected either way, and **Import** goes to the selected track. A track that would switch asks **Switch track to [mode]?** before anything changes.

Each imported file is its own undo step: **Cmd/Ctrl+Z** takes its region off the track again, a track that took the file's name gets its number back, and a track the import switched to another mode gets its old mode back.

**File → Import Audio or MIDI…** (or **Cmd+I**) picks the files in a file browser instead and opens the same pickers. Pressing **Open** there without picking a file closes the browser, the same as **Cancel**.

## Import DP-24/32 Session (experimental)

**File → Import DP-24/32 Session (experimental)…** reads a raw TASCAM DP-24 / DP-24SD / DP-32 song folder straight off the SD card — for when the device is gone and you can't run its own AudioDepot export. Choose any WAV or `.sys` file inside a `MUSIC/<SongName>/` folder and it reconstructs the session: each recorded audio fragment lands on its own track, with the correct sample rate, bit depth and stereo pairing. Pressing **Open** without picking a file closes the browser, the same as **Cancel**.

A confirmation dialog first shows what was found — track count, format, stereo pairs, and any warnings — before anything is imported.

It is marked **experimental** because parts of the DP file format are reverse-engineered:

- **Track grouping**: each `ZZ####` fragment is imported onto its own track, *not* grouped back into the device's original tracks (the fragment-to-track table isn't stored in a form we can read). Discarded takes are skipped.
- **Timeline placement**: clip start positions are recovered from `song.sys` (and, when an in-folder master mixdown is present, by onset-aligning fragments to it) where they decode confidently; otherwise a clip lands at song start, which is correct for a full-length take. Re-check positions after import.
- **Mixer recall** (fader / pan / 3-band EQ) is decoded where present and applied to tracks **by order** — the device's channel-to-track mapping isn't stored, so re-check assignments. Song **tempo**, **time signature**, and **markers** are decoded where present and applied to the session as a whole (they are not track-scoped).

The import can't be undone, and it clears the undo history.

\newpage

# The audio region editor

![Region editor modal over a region with fades.](docs/images/ed-04-region-editor-modal.png)

Double-click an audio region in the tape strip to open the audio region editor. It opens inside the main window over a dimmed backdrop and shows every region on the track, with the one you opened in focus. On a track with takes it opens zoomed out to show every take, so a take that starts later still shows in its lane; **0** zooms to the focused region. Press **Esc** or click outside to close. **Esc** during a drag cancels the drag instead, putting back what it changed, and the editor stays open. Other keys do nothing until you let go. A recording on the track that stops while you drag a region, from a punch that ends on its own, a Stop sent over MIDI or a sync stop, cancels the drag the way **Esc** does before the take lands: the take goes down over the region as it was before the drag, undoing the take brings that region back, and letting go records nothing. A take that lands on the track while the editor is up leaves the editor on the region it had in focus. If the take replaced that region, the take's region comes into focus instead, with no range and nothing else selected. While the editor is up, a key it has no use for does nothing: **S**, **M**, a page digit and the timeline's other shortcuts never reach the timeline behind it. **Space**, **.**, **L**, **P** and **F11** still work, **Cmd+S** saves the session, **Cmd+Shift+S** closes the editor to open Save As, **Cmd+Q** quits as it does with the editor closed, asking first about unsaved changes, and **?** closes the editor to open the shortcut list. While a readout or a name is open for typing, every key goes to it: **Cmd+S** saves nothing and **Cmd+Q** does not quit. Holding a key does its job once, so holding **Delete** deletes one region; only **Left** and **Right** (which nudge the selected regions), the zoom keys, **Cmd+Z**, **Cmd+Shift+Z** and **Cmd+Y** repeat while held. An alert or another panel that opens while the editor is up closes the editor first, so nothing opens hidden behind it. Clicking a track's take count opens the same editor on its take lanes, and it opens that way even when no region on the track plays.

## What's editable

- **Trim** the start or end (non-destructively — the underlying file is untouched).
- **Fade in** and **fade out** curves and lengths.
- **Gain** adjustment (−24 to +12 dB, non-destructive).
- **Position** of the region on the timeline.

A locked region takes none of these edits. The editor won't split, normalize, reverse, join or delete it either: those buttons and menu items are unavailable, its gain and fade readouts don't open for typing, and **Delete** passes it by when other regions are selected with it. Its mute, lock, label and colour still change. A frozen track refuses every region edit until you unfreeze it.

You **cannot** edit individual samples. There is no zoom-to-sample, no spectral edit and no destructive trim, and the **Draw** tool's pencil draws automation, never audio. The portastudio philosophy is that you commit to good takes and work non-destructively from there.

## Layout

The top is a row of icon buttons. Hover over one for its name and shortcut:

- **Undo / Redo** (also **Cmd+Z**, and **Cmd+Shift+Z** or **Cmd+Y**).
- **Split** at the edit cursor (also **Cmd/Ctrl+E**; unavailable on a locked region or a frozen track).
- **Normalize** (sets the region's gain so its peak lands just below 0 dBFS, within the gain limits, whatever gain it had before; pressing it again changes nothing; unavailable on a locked region or a frozen track).
- **Reverse** (the same non-destructive reverse as the tape strip's **Reverse region**; unavailable on a locked region or a frozen track).
- **Properties** (label, mute, lock, PRINT mark, colour and delete actions, with file name, sample rate, channel count and length shown below).
- **Grab**, **Range**, **Cut**, **Draw**, then the editor's own **Snap** toggle, set apart from the timeline's, and the grid resolution, which the editor shares with the timeline: picking one here changes the timeline's too.
- **Auto: Off**, which picks an automation lane to show over the waveform (see *Editing breakpoints in the region editor* under Mixing).
- The track name and the region's title. Double-click the title to rename the region in place; Enter keeps the new name, Esc keeps the old one, and accepting the title as shown (the take's name, or the file name for a region with no named take) leaves the region unlabelled.
- **Chase** and **Zoom out / Zoom in / Zoom fit** at the right (also **−**, **+**, **0**). Zoom in stops at one sample per pixel; **Zoom fit** shows the whole region however long it is. Resizing the window keeps the zoom and the edit cursor where they are; **Zoom fit** fits the view to the new size.

The region editor's edit-mode toolbar offers **Grab**, **Range**, **Cut**, **Draw**. Most editing uses Grab. Range lets you highlight a time band for split or fade-fit. The range belongs to the region you drew it on: clicking another region with Grab or Cut clears it, and so does a split or a trim that leaves the region holding none of it. Cut splits the region at every click. Draw is the automation pencil: with an automation lane selected (see below) it draws a freehand breakpoint curve; with no lane selected it does nothing (it never moves the region).

**Tempo** is edited on the **timeline ruler** (the top band of the tape strip), in any edit mode — it's where the tempo map is edited (the transport BPM field shows the tempo at the playhead; double-click it to set that tempo directly — in a session with tempo changes it edits the change governing the playhead). **Double-click a tempo marker (its triangle or BPM number) to change its value**; double-click the dimmed bar-1 handle to set the starting tempo. **Drag a tempo marker left or right to move it** (it snaps to the grid when SNAP is on; the bar-1 starting tempo stays anchored). **Right-click** the ruler for the full menu: its *Tempo* section offers **Set tempo here…** on an empty spot (adds a tempo change at that bar — type the BPM); **Set tempo… / Delete tempo** on an existing marker (right-clicking anywhere in the ruler column under the number lands on it); and **Set starting tempo…** on the bar-1 handle before any changes exist. A bar with a tempo marker shows the tempo in place of its number. The bar grid re-flows to follow, and **MIDI playback and the metronome track the tempo changes** too. The first change you add seeds a point at bar 1 from the starting tempo, so the bars before it keep that tempo. (Audio regions are never time-stretched — only MIDI follows the tempo map.)

The **Snap** toggle and its grid-resolution button sit in the header, to the left of the zoom (− / + / Fit) cluster — visible whenever the **TIMELINE** is open. Click **Snap** to turn grid snapping on/off; click the resolution button (e.g. *1/4 Note*) to pick the grid (Bar, 1/2, 1/4, 1/8, 1/16, 1/32, plus triplet and dotted variants). The setting is saved with the session.

Below the toolbar:

- **Bar/beat ruler** for the region. Zoomed out, it numbers every second bar, then every fourth, eighth and so on, so the numbers stay apart; with the display set to time rather than bars, its stamps step up from seconds to minutes and hours the same way. It reads the same with no audio device running.
- **Waveform area** showing the region centred, with adjacent regions on the same track faded so splits don't shift the view.
- **Take lanes** under the waveform when the track has takes (see *Take lanes* below).
- **Status bar** at the bottom showing position, gain, fade lengths, a raw sample readout (`smp`: the cursor's timeline sample, or a range's start and length in samples), mute and lock toggles. Double-click the gain or fade readout to type a value; fades take `in / out` in milliseconds.

## Editing gestures

- **Click on the waveform**: place the edit cursor. The cursor snaps to the grid if Snap is on.
- **Drag the fade-in disc** (top-left): extend the fade-in length.
- **Right-click the fade-in disc**: choose the curve shape — **Linear**, **Equal-power**, **S-curve**, **Exponential**, or **Logarithmic**.
- **Drag the fade-out disc** (top-right): extend the fade-out length.
- **Drag the trim-start handle**: shorten from the start.
- **Drag the trim-end handle**: shorten from the end.
- **Drag the gain line** (the solid green line through the waveform): adjusts the region's gain from −24 to +12 dB. Its value chip and the status bar display the level.
- **Shift+drag** on the waveform: select a time range (yellow highlight).
- **Cmd/Ctrl+]** / **Cmd/Ctrl+[**: navigate to the next / previous region on the same track without closing the modal.
- **Delete**: delete the selected range when one is active; otherwise delete the selected region or regions, leaving any that are locked.

## Menus

Right-click the waveform for **Loop region** (or **Loop selection** with a range drawn, looping the range; with several regions selected it loops from the first to the last), which sets the transport loop, turns looping on and moves the playhead to its start; then **Split at edit cursor**, **Cut range**, **Join selected regions**, **Reset gain (0 dB)**, **Reset fades**, **Mute** / **Unmute**, **Lock** / **Unlock**, **Recorded with PRINT** and **Reverse**. **Recorded with PRINT** is ticked on a take that was, and a click marks the selected regions as recorded with it or without it (see *Print mode* under Recording); it works on a locked region and is unavailable on a frozen track. **Split at edit cursor**, **Cut range**, **Reset gain (0 dB)**, **Reset fades** and **Reverse** are unavailable on a locked region or a frozen track, and **Join selected regions** while any of the selected regions is locked, when some were recorded with PRINT and others were not, or while the track is frozen. Right-click a fade disc for its curve shape.

The **Properties** button opens a menu headed with the track and region number: **Add label...** (or **Rename label...**), **Mute region**, **Lock region**, **Recorded with PRINT**, **Color** and **Delete region**, with the file name, sample rate, channel count and length below. **Delete region** is unavailable on a locked region or a frozen track.

## Take lanes

![Audio editor with three take lanes under a comp drawn from all three.](docs/images/ed-06-take-lanes.png)

When the track has takes, each take gets a lane under the waveform, newest at the top, on the same time axis as the regions above. A lane shows the take's colour, its name, its length, a solo button (**S**) and a **Delete** button. The parts of a take the track plays are drawn bright in the take's colour, with a line along their top edge; the rest of the take is dimmed. Each lane scales its take to fill the lane, by up to 12 dB, so a quiet take is as easy to read as a loud one. The caption above the lanes counts the takes and says what to do: "Click a take to use it for that section, drag across it to pick any range, or drag a divider to move a split."

The regions the track plays are its comp, and each one is a section: lines at every section's edges run down through all the lanes, so every lane shows the same sections.

Every region on the track that plays a take carries a stripe in that take's colour along its top, with the take's name when the region is wide enough, and an unlabelled region's title is its take's name. The lanes grow to fill their share of the editor, up to a height, and scroll when there are more than fit. Drag the caption up or down to give the lanes more or less of the editor; double-click it to put it back.

- **Click a take** inside a section to have that take play the whole section, or the part of it the take covers (**Switch take**). Hovering a lane outlines the section a click would replace and says "Use Take 2 here". Clicking where the take has no audio says so in the caption. In a gap between sections, a click fills the gap from that take.
- **Drag across a lane** to put that part of the take on the track, replacing whatever played there, with a short crossfade at each end. The span snaps to the grid when the editor's **Snap** is on; hold **Cmd/Ctrl** to drag off the grid. The undo step is **Promote take range**.
- **Click a take's name** to put the whole take on the track (**Promote take**). The promote waits out the double-click time, and a drag started before then cancels it.
- **Double-click a take's name** to rename it. Enter keeps the new name, Esc the old one (**Rename take**).
- **S** solos that take: the track plays only that take, in place of its regions, heard at once whether the transport is stopped or rolling. The playhead stays where it is, and the caption reads "Solo "Take 2": the track plays only this take." Click **S** again to stop, also heard at once. Soloing another lane replaces it, and closing the editor or deleting the take ends it. Bounce, mixdown and freeze never hear a solo.
- **Down** puts the take in the lane below on the focused region, and **Up** the take in the lane above, stepping only through takes that cover all of the region (**Switch take**). With a range selected, only the range changes. Past the last lane the caption says "No older take covers all of this." (or "No newer take...") and nothing changes.
- **Drag a divider** to move where one take gives way to the next. Point at the join in any lane, or in the take stripe along the top of the waveform, where the cursor turns to a double arrow and a line marks the seam through every lane, and drag left or right. Where a fade disc sits on the join, the disc takes the drag; point above it in the stripe, or in a lane, to move the seam. Both regions move their edge together and the crossfade keeps its length; the seam stops where either take runs out. The undo step is **Move comp seam**.
- **T** solos the take in the lane under the pointer, or the focused region's take when the pointer is not over a lane, as **S** does. **T** again stops it.
- **Delete** asks "Delete this take and the regions cut from it?" in the lane, with **Delete** and **Cancel**. Deleting takes the take and every region cut from it off the track. **Undo** puts both back (**Delete take**).

Every lane edit is one undo step and is saved with the session. While the transport rolls, each edit, its undo and redo, and a solo are heard straight away: the track crosses from what it played to the new comp over about ten milliseconds, so there is no click and no need to stop and play again. A track that is recording is left as it is until you stop. An edit that cannot go ahead says why in the caption instead:

- "A locked region is in the way. Unlock it to use this part of the take."
- "A region cut from this take is locked. Unlock it to delete the take."
- "Unfreeze this track to change its takes."

A track with takes but no region shows "No region plays on this track" in the waveform area, above "Click or drag across a take below to put it on the track." Whenever no region is in focus, clicking a region in the waveform area focuses it, and **Cmd+V** pastes at the playhead and focuses the pasted region.

To build a comp, see *Splicing a vocal comp from multiple takes* in Tips and recipes.

\newpage

# The piano roll

![Piano roll with MIDI notes and the velocity lane.](docs/images/ed-05-piano-roll-full.png)

Double-click a MIDI region to open the piano roll as a centred modal.

A locked region stays visible and selectable, and its notes can be copied. Editing, deleting and step recording are blocked. Use the bottom-row **Lock** checkbox or the region menu to unlock it before editing.

## Layout

```
┌──────────────────────────────────────────┐
│  toolbar (undo, split, glue, quantize…)  │
├──────────────────────────────────────────┤
│  bar/beat ruler                          │
├──────────┬───────────────────────────────┤
│ keyboard │    note grid                  │
│ C5       │    ▮▮          ▮  ▮▮        │
│ C4       │       ▮▮       ▮      ▮     │
│ C3       │          ▮▮▮▮              │
├──────────┴───────────────────────────────┤
│  velocity strip                          │
├──────────────────────────────────────────┤
│  CC lane (optional)                      │
├──────────────────────────────────────────┤
│  status bar                              │
└──────────────────────────────────────────┘
```

Snap resolution sits beside **Snap** in the toolbar; **Chase** and the zoom controls sit at the right. The status bar holds the **Notes** and **Colour** dropdowns, **Key snap**, and the **Mute** and **Lock** checkboxes.

## Playing the keyboard

Click a key on the keyboard at the left of the grid to hear it. The note plays at velocity 100, the velocity a drawn note gets, on the channel shown after **ch** in the status bar. Hold the button to sustain the note, and let go anywhere to end it. As you drag, the key under the pointer plays, and the last one ends as the next one starts. Drag out over the grid and the note follows the pointer's height.

The note goes to the region's track and no other, whatever the track's **MIDI port**, **Channel** and **ARM** are set to. It plays through the track's instrument and its strip as the region's own notes do, so the track's mute and solo apply. You hear it with the transport stopped, even with **IN** off, and during playback. Playing the keyboard does not make the track's live MIDI input heard with **IN** off. In the **MASTERING** stage the keyboard plays nothing.

Nothing you play here is recorded, even while you record on the track: it never becomes a note in the region or in a take, and it adds no undo step.

A note you are holding ends when you let go, when the piano roll closes, when you switch to another window and when you stop the transport. During playback a loop jumping back leaves it sounding, as it leaves a key held on a MIDI controller.

A frozen track starts no note from the keyboard, so on a frozen track it plays nothing.

## Creating notes

In **Draw** mode (**D**), click an empty grid cell to create a note at that pitch and tick. With snap on, the note starts at the nearest grid line; with snap off, it starts exactly where you click. Its length follows the current note-entry grid; with snap off, it defaults to a quarter note. The note's velocity defaults to 100.

## Selecting and moving

- Click a note to select it.
- **Shift+click** toggles a note in or out of the selection.
- **Cmd/Ctrl+click** toggles selection.
- Drag a selected note's body to move it (snaps to the enabled grid).
- Drag a selected note's right edge to resize.
- Drag in empty grid space to rubber-band select.
- **Backspace** or **Delete** deletes the selection.

## Transposing and nudging

- **↑** / **↓**: transpose ±1 semitone.
- **Shift+↑** / **Shift+↓**: transpose ±1 octave.
- **←** / **→**: nudge ±1 grid step.
- **Shift+←** / **Shift+→**: nudge ±1 beat.

## Velocity

The velocity strip below the grid shows one vertical bar per note. Drag the top of a bar to adjust velocity (1–127). The colour of the bar reflects the value.

The strip is resizable — drag its top edge up or down. Scroll-wheel inside the strip to zoom the value axis.

## CC editing

Open the **CC lane** below the velocity strip. Press **L** to cycle the controller: CC 1 (Mod Wheel), 7 (Volume), 11 (Expression), 64 (Sustain), and 74 (Filter). The default is CC 1. Each CC event is a vertical bar; drag to adjust value, click empty grid to add a new event.

The CC lane is also resizable.

## Quantize and scale

- **Q**: opens a quantize popup with full-strength straight and triplet grids, plus 50% and 75% strength choices.
- **S**: opens a scale picker. Pick a root and a scale (Major, Minor, modes). Non-scale notes display dimmed.
- **L**: cycles the active CC controller in the CC lane (1, 7, 11, 64, 74).

The note-creation grid is set from the toolbar dropdown; there is no keyboard shortcut to cycle it.

- **C**: cycles the note colour mode (Pitch, Velocity, Channel).

## Zoom and scroll

- **=** / **−**: zoom in / out.
- **Zoom fit** toolbar button: zoom to fit the region.
- **Mouse wheel**: scroll vertically across the 128-key range.
- **Cmd/Ctrl+wheel**: horizontal zoom.
- **Shift+wheel**: horizontal scroll.

## Step record

With the piano roll open, virtual-keyboard notes enter at the transport playhead. Notes held together share that position. After all keys are released, the first note of the next chord advances the playhead by one snap step before inserting. This is the fastest way to enter a chord progression without playing in real time.

Closing and reopening the keyboard keeps the step: the next note still advances one snap step. If you move the playhead while the keyboard is closed, the next note enters at the new position instead.

Step record is off while the transport is recording: the keyboard's notes enter the recorded performance. They do not become separate step-record edits of the region the roll shows.

The keyboard is a transport-bar tool rather than part of the piano roll. With the piano roll open, press **K** to open it over the roll; the ⌨ button sits under the piano roll's dim, and a click there closes the piano roll instead. While it is open it takes over the letter and digit keys in its layout, and **K** again closes it. See *The virtual keyboard* for the details.

## Recording with the piano roll open

Use **MIDI Merge** beside **Snap** in the piano-roll toolbar to change the same session setting as the transport button. Both buttons stay in sync, including after reopening the editor, and are disabled during recording.

The roll draws incoming notes while recording, and a held note grows until you release it. Velocity and the selected CC controller also appear as preview bars in their lanes. These bars cannot be dragged. This preview follows the recording playhead without editing the region or creating undo steps. With **MIDI Merge** on, completed loop passes update the merged region while recording continues, and the roll follows that region. With **MIDI Merge** off, a pass that covers the whole region the roll shows becomes a new take of that region, and on Stop the roll shows the new take, as the timeline does; undo and redo of the pass switch the roll between the takes. A pass over part of that region, or beside it, takes the roll to the region it made, and undoing the pass brings the roll back to the region it showed before. If an undo leaves the track with no MIDI regions, the roll closes. **Alt+T** / **Alt+Shift+T** step through the takes of the region the roll shows.

## Navigation

- **Cmd/Ctrl+]** / **Cmd/Ctrl+[**: jump to the next / previous MIDI region on the same track.

\newpage

# Mixing

![The automation mode below the channel fader is set to WRITE.](docs/images/mm-01-automation-modes.png)

Mixing is the act of balancing your tracks, shaping them with EQ and dynamics, placing them in the stereo field, and gluing the whole thing together on the buses and master.

## A suggested order of operations

1. **Switch to MIXING stage** so the channel strips show send knobs instead of the input block.
2. **Roll the song.** Hit Play and listen all the way through with all faders at unity. Make a mental list of what is too loud, too quiet, too dull, too sharp.
3. **Set rough levels.** Pull faders until the rough balance is right. Do not boost faders above unity if you can avoid it; if a track is too quiet, ask whether the source recording is too quiet first.
4. **Pan.** Place each track in the stereo field. Hard-pan things that occur naturally on one side (drum overheads, double-tracked guitars). Centre things that are foundational (kick, snare, bass, vocal).
5. **HPF every track that doesn't need lows.** Vocals, guitars, and most overdubs need a 60–100 Hz high-pass. Kick and bass don't; everything else probably does.
6. **EQ.** Cut before you boost. If something is muddy, find the muddy frequency and pull it down before you reach for a top-end boost.
7. **Compress.** Use the Opto on smooth sources (vocals, bass), the FET on transients (drums, guitars), the VCA when you need precision.
8. **Bus routing.** Assign drums to bus 1, vocals to bus 2, etc. Tighten the buses with the console-style compressor (2:1 ratio, 10ms attack, Auto release, 1–3 dB of reduction).
9. **Aux sends.** Route what needs reverb to aux 1, what needs delay to aux 2.
10. **Master bus.** Glue the whole mix with the master compressor and program EQ. Add a touch of tape if it needs body.
11. **Listen on multiple systems.** Check the **MONO** button on the master strip. Check headphones, laptop speakers, the car. Adjust.

## Aux sends in detail

In the MIXING stage, each channel's four send knobs appear where the input block was in RECORDING. The strip and the AUX editor use grey knobs with colour-coded destination labels.

- **Post-fader** (default): pulling the channel fader down also pulls the send level down. Use for effects (reverb, delay) so the wet level stays proportional to the dry.
- **Pre-fader**: the send is independent of the channel fader. Use for cue mixes (you can mute the channel in the main mix while still sending it to the headphone aux).

Right-click a send knob to toggle pre/post. In compact mode the aux sends collapse into a single **AUX** pill — right-click it for the same per-send pre/post toggles, plus **Reset sends** and **Open AUX editor...**.

## Bus routing

Right-click anywhere in the channel strip's fader area for the bus-assign menu. Assigning to a bus **replaces** the channel's direct send to master — the channel reaches master only through the bus once assigned, and the bus's own fader, EQ, and compressor sit in series with the signal. Deassign every bus to send directly to master again. This exclusive routing prevents the same channel arriving at master twice (which would produce a +3 dB doubling).

## Solo and PFL

Dusk Studio's solo is **solo-in-place, additive**:

- Press **S** on any track to solo it. Every other track is muted while any track is soloed.
- Press **S** on a second track to add it to the solo set.
- Press **S** again to remove it.

The track's input-monitor **IN** button listens through the channel strip, including its insert, gate, EQ, and compressor. To audition one track in isolation, solo it and pull the rest of the mix down. Adjust or bypass effects on the strip to change what you hear while monitoring.

## Automation

Each channel strip, each bus, each aux return, and the master strip have an automation mode button below the fader. Click it to pick a mode:

- **OFF**: the fader does what you do. No recording, no playback of past rides.
- **READ**: previously recorded automation drives the fader during playback. The automated controls are locked, and nothing you do is recorded.
- **WRITE**: every fader movement is recorded for as long as playback runs. Existing automation in the region played over is overwritten.
- **TOUCH**: while you are touching the fader during playback, your movement is recorded. When you let go, the automation reverts to the previously recorded value via a short ramp. A value you type into a readout, a click on a send knob or a **Reset to off** is a touch that lets go at once: it is recorded where you make it, then ramps back the same way.

The same modes apply to pan, mute, and solo. Pan rides like the fader; mute and solo are discrete on/off toggles, so they record only in WRITE (in READ/TOUCH the recorded lane drives them). On a bus the automatable controls are the fader, pan, and mute (bus solo is manual-only).

WRITE and TOUCH record during playback only. Channel strips, buses, aux returns and the master write nothing while a take is recording, and pressing **Record** during playback ends the pass there. To record a mix move, play the song back with the strip in WRITE or TOUCH.

Dusk Studio's automation is console-first: you ride the controls and the program writes what you did. For touch-up, the audio region editor exposes a per-parameter breakpoint lane - add, drag, and delete points individually, or switch to the Draw tool and draw a freehand stroke to lay a run of points at once. Segments stay linear between points; there is no spline/bezier shaping.

### Editing breakpoints in the region editor

Double-click an audio region to open its editor. The **Auto: Off** button at the top of the editor picks which parameter the lane edits - **Fader (dB)**, **Pan**, **Mute**, **Solo**, or **Aux 1-4** - or **Off** to hide the lane and edit the region normally. With a lane active, its points draw over the waveform:

- **Click empty space** - add a breakpoint at the click. It snaps when the editor's Snap is on; hold **Cmd/Ctrl** to place it off-grid.
- **Drag a point** - move it in time and value.
- **Right-click a point** - delete it.
- **Draw tool** - pick **Draw** in the edit-mode toolbar, then drag across the lane to paint a freehand curve. It lays a run of breakpoints along the stroke (overwriting any automation under it) and thins them to a clean set when you release. Hold **Cmd/Ctrl** to draw off-grid.

A few rules:

- **Transport must be stopped.** The audio thread reads the lane live during playback, so editing is disabled while rolling.
- **Mute and Solo are on/off lanes** - their points snap to 0 or 1.
- **Drawing a point changes OFF or WRITE to READ** so the lane plays back on the next Play; an existing READ or TOUCH mode is preserved.
- Segments between points are **linear**; there is no curve/spline shaping.

\newpage

# Plugins

![The plugin picker on an effect slot, with the built-in units on top.](docs/images/pl-01-plugin-picker.png)

## Plugin formats

Dusk Studio scans and hosts:

- **VST3** on Linux, macOS, and Windows. Effects AND instruments load through Dusk Studio's own native VST3 host (rows tagged **VST3-Native**) on all three. VST3 never loads through the standard plugin host: a session that saved a VST3 there reopens it in the native host, and **Browse file...** loads a `.vst3` through the native host too.
- **LV2** on Linux, macOS, and Windows. On Linux and macOS, effects and instruments load through Dusk Studio's own native LV2 host (rows tagged **LV2-Native**). On Windows there is no native LV2 host, so LV2 plugins load through the standard plugin host as rows tagged **LV2**. If a plugin update adds new instruments, run **Scan plugins** for them to appear.
- **CLAP** on Linux, macOS, and Windows, through the native host — effects and instruments.
- **AU** on macOS only, through Dusk Studio's native Audio Unit host — effects and instruments.
- **Native multi-sampler** (`.sfz`, `.sf2`, and ARIA `.bank.xml` files via the built-in sfizz engine — SF2 is converted to SFZ on load, while a bank manifest opens its first program) on all platforms.

There is no VST2 support. See *Native plugin hosting (Linux, macOS, and Windows)* below for what the native hosts change.

## Scanning

Dusk Studio does not automatically scan plugins on first launch. On a channel, click an empty **Insert** slot and choose **Plugin (VST3 / CLAP / LV2 / AU)**. On an aux lane, **Click to add an insert** opens the picker directly. In the picker, click **Scan plugins**. Scanning takes 10–30 seconds for a large collection and runs behind a progress window naming the plugin being probed, so the app stays responsive rather than appearing to hang. Click **Cancel** there, or press Esc, to stop early. The plugin currently being probed is skipped and results from completed scans stay in the picker. CLAP, VST3, LV2, and Audio Unit passes can all stop early; an interrupted native-format pass is discarded rather than publishing a partial cache, so that format's earlier results stand until you run **Scan plugins** again. A pass that cannot read part of a plug-in folder, for example a drive that fails mid-scan, keeps the earlier results the same way and notes it in the session log. The LV2 and Audio Unit passes read manifests or registry metadata rather than plugin code, and check for cancellation between discovered entries.

Plugin scan results are cached in:

- Linux: `~/.config/Dusk Studio/plugin-cache.xml`
- macOS: `~/Library/Dusk Studio/plugin-cache.xml`
- Windows: `%APPDATA%\Dusk Studio\plugin-cache.xml`

The native hosts keep their own sidecar caches next to it (`clap-cache.json` and `vst3-native-cache.json` on every OS, `lv2-native-cache.json` on Linux and macOS, `au-native-cache.json` on macOS), rebuilt by the same **Scan plugins** button. Existing XML sidecars are used as a fallback whenever the matching JSON cache cannot be loaded, including when it is absent, malformed, or unusable; subsequent scans write JSON. The native LV2 scan reads only the bundles' manifests, and the native AU scan reads the macOS Audio Component registry metadata; neither scan instantiates plugin code, so a broken plugin cannot crash that scan and is simply skipped (or reported when you try to load it).

To re-scan on every launch, open **Settings → Settings...**, select **General**, and enable **Scan plugins on startup**. It uses the same progress window, cancels the same way, and reports what it found to the session log rather than to an alert.

A plugin that never finishes being probed — most often one waiting on a licence or authorisation dialog it cannot show during a scan — is given 30 seconds and then ended, so the scan moves on to the next one. A standard-host plugin is quarantined at that point and skipped by every later scan; the alert at the end of a **Scan plugins** run says how many are quarantined and which file to delete to probe them again. CLAP and VST3 bundles read by Dusk Studio's own hosts are only skipped, and are probed again on the next scan.

## Loading a plugin

In the **plugin picker** modal:

- Use the filter field at the top to narrow by name.
- The list is grouped under manufacturer headings. Click **Group: Maker** to switch to grouping by plugin type; click **Group: Type** to return to manufacturer grouping. The **Built-In** section stays at the top.
- Each row shows the plugin name and its format (VST3 / LV2 / AudioUnit / CLAP / LV2-Native / VST3-Native / Built-In).
- Click a row to load it. The picker closes and the loaded plugin or built-in unit opens its editor straight away, whatever its format, so there is no second click. On an aux lane the editor is the one under the slot header. A plugin that has no editor still loads.
- Scroll the list with the mouse wheel or a trackpad.
- Press **Esc**, click outside the picker or click **Close** to close it without loading anything. While you are typing in the filter, **Esc** leaves the filter and keeps what you typed; a second **Esc** closes the picker. **Tab** moves between the filter and the buttons, and **Return** or **Space** presses the button with the focus ring.

Both the effect and instrument pickers list VST3 plugins as **VST3-Native** rows on every OS, and LV2 plugins as **LV2-Native** rows on Linux and macOS — the same plugins, hosted by Dusk Studio's native hosts instead of the standard one. On macOS, Audio Units appear once as native **AudioUnit** rows. There are no duplicate standard-host rows for these formats. On Windows, LV2 plugins appear as standard-host **LV2** rows.

Only a pick opens a channel insert's editor. Reopening a session, undo and redo load the insert with its editor closed.

The picker filters by intent: only effect plugins appear when you're loading onto a channel insert or aux lane; only instruments appear when you're loading onto a MIDI track.

A **Built-In** section sits at the top of the list, above the manufacturer groups, and stays there whichever grouping you pick. Those rows are Dusk Studio's own units. They are compiled into the application, so they need no scan, they are present on a fresh install with nothing else on the machine, and they are identical on Linux, macOS and Windows. See *Built-in insert units* below.

The insert chooser and the bottom of the picker also provide these actions where applicable:

- **Hardware Insert**: configure the slot as an external hardware insert instead of a plugin.
- **SFZ Manager...**: browse downloaded instruments, online repositories and local soundfont files. Loading an instrument on an audio track converts the track to MIDI; see *Multi-sample instruments*.
- **Browse file...**: load a plugin by file path (useful for plugins not yet in the scan cache). A `.vst3` loads through the native VST3 host: the first effect in it on an effect slot, the first instrument on an instrument slot.
- **Scan plugins**: re-scan.

## Built-in insert units

Dusk Studio ships its own insert units. They load into a channel insert slot or an aux lane slot exactly like a scanned plugin: the same picker, the same Replace and Remove actions, the same bypass, and the same delay compensation. Only one insert host runs per slot, so loading a built-in unit replaces whatever the slot held, and loading a plugin replaces the built-in unit.

Settings are saved with the session and restored when you reopen it, and they travel with **Clone to track...** and its undo. A built-in unit needs nothing installed and cannot go offline the way a missing plugin does.

### Utility

A clean gain and stereo-image tool. Reach for it to trim a level without touching the fader, to flip an out-of-phase mic, to check a mix in mono, or to narrow a stereo source that is fighting the centre.

| Control | Range | Default | What it does |
|---|---|---|---|
| Gain | −60 dB to +24 dB | 0 dB | Output level. At the bottom of the range the unit is silent rather than very quiet. |
| Polarity | Off / On | Off | Inverts both channels. Useful on a mic that is out of phase with another. |
| Width | 0% to 200% | 100% | Stereo width. 100% passes left and right through untouched, 0% collapses to the centre, and above 100% pushes the sides wider. |
| Mono | Off / On | Off | Sums left and right to the centre. Width has no effect once Mono is on, because the sum has already removed the sides. |

The controls are applied in the order polarity, width, mono, gain. Every one of them is smoothed over 20 milliseconds, so moving a control never clicks. At its defaults the unit passes audio through unchanged and adds no latency.

![The Utility unit's editor.](docs/images/bi-01-utility.png)

### DuskVerb 2

Dusk Audio's DuskVerb 2 plug-in is Dusk Studio's built-in reverb. Its engine menu offers twenty-one plate, room, chamber, hall, auditorium, spring, gated, reverse, shimmer and nonlinear engines, which run on the plug-in's own DSP and editor, so a setting sounds the same here as in the plug-in. Controls change labels or availability where an engine needs them; click **?** in the editor for its complete engine-specific reference.

| Section | Controls and ranges | What they do |
|---|---|---|
| Engine | **Algorithm**: 21 engines | Chooses the reverb topology. |
| Input | **Pre-Delay**: 0 to 250 ms; **Pre-Delay Sync**: Free, 1/32, 1/16, 1/8, 1/4, 1/2 or 1/1; **Saturation**: 0 to 100% | Separates the source from the tail, optionally follows session tempo, and adds colour before the reverb. |
| Filter | **Low Cut**: 5 to 500 Hz; **High Cut**: 1 to 20 kHz; **Mono Below**: 20 to 300 Hz; **Mono Depth**: 0 to 100% | Shapes what reaches the reverb and controls the low-frequency stereo content. |
| Decay / Size | **Decay**: 0.2 to 30 s; **Size**: 0 to 100% | Sets the tail length and scale of the selected space. |
| Output | **Dry / Wet**: 0 to 100%; **Width**: 0 to 200%; **Trim**: −48 to +48 dB; **Bus Mode**: Off / On | Balances and trims the output. Bus Mode makes the output fully wet without losing the Dry / Wet setting. |
| Early Reflections | **Level**, **Size** and **Diffusion**: 0 to 100% | Sets the level, scale and density of the early reflections. Labels can vary by engine. |
| Damping | **Bass Multiply**, **Mid Multiply**: 0.3 to 2.5; **Treble Multiply**: 0.1 to 1.5; **Low Crossover**: 200 Hz to 4 kHz; **High Crossover**: 1 to 12 kHz | Shapes how long different frequency bands decay. |
| Modulation | **Depth**: 0 to 100%; **Rate**: 0.1 to 10 Hz | Adds movement to the tail, with engine-specific labels where applicable. |
| Macro | **Tone**: −1 to +1; **Character**, **Duck**: 0 to 100% | Provides broad dark-to-bright, movement/grit and wet-ducking adjustments. |
| Holds and modes | **Freeze**, **Gate**, **Tonal Correction**: Off / On | Freeze holds the tail, and is hidden on the engines that have no tail loop to hold: Reverse, Nonlinear, Room, Chamber II, Vintage Plate II, Hall II, Studio Plate, Modulated Hall and Auditorium. Gate and Tonal Correction appear on the engines that support them. |

DuskVerb 2 keeps the plug-in's own defaults everywhere. Its first factory preset has **Mix (Dry / Wet) at 35%**, so a freshly loaded instance is audible. On an aux lane, turn on **Bus Mode** for a 100% wet return. **MIX LOCK**, under the **BUS** switch, keeps Dry / Wet and Bus Mode where they are when you recall a preset or **INIT**, so a return stays fully wet while you audition presets. **A** and **B** still bring back the complete sound. Its setting is saved with the session.

The unit reports zero latency. Its tail can run for more than 30 seconds at the longest Decay settings, and an aux lane keeps processing for as long as its return remains audible.

Presets and **INIT** in DuskVerb 2's editor are saved with the session, as is whichever of **A** and **B** is active when you save. The other comparison slot lasts as long as the session is open, and comes back holding the saved sound when you reopen it. Sessions saved with the old built-in Reverb still load under the same unit, but they return at DuskVerb 2's defaults; the old Reverb settings are not converted.

![The DuskVerb 2 unit's editor.](docs/images/bi-02-reverb.png)

### Tape Echo 2

Dusk Audio's Tape Echo 2 plug-in, compiled into Dusk Studio and running the plug-in's own DSP, so a setting sounds the same here as in the plug-in. A three-head tape echo with a spring tank, modelled on the classic transport: the record EQ and the tape saturation sit inside the feedback loop, so each repeat darkens and compresses rather than simply getting quieter. It loads at the plug-in's own defaults, with Echo Volume and Mix at halfway, so a freshly loaded Tape Echo 2 echoes straight away.

| Control | Range | Default | What it does |
|---|---|---|---|
| Mode | 1 to 12 | 1 | The twelve-position selector: which of the three heads play, and whether the spring tank does. Modes 5 to 11 add the spring; 12 is the spring alone. |
| Repeat Rate | 0 to 1 | 0 | Motor speed. 0 is the longest delay (177 ms on head 1), 1 the shortest (69 ms). |
| Intensity | 0 to 1 | 0 | Feedback. Above about 0.75 the loop self-oscillates, which is the point. |
| Echo Volume | 0 to 1 | 0.5 | Level of the playback heads. |
| Reverb Volume | 0 to 1 | 0 | Level of the spring tank. |
| Mix | 0 to 1 | 0.5 | Dry against wet. Both play at full level at 0.5; 0 is dry only and 1 is wet only. |
| Input Volume | 0 to 1 | 0.5 | Preamp drive into the tape, unity at the midpoint. Higher saturates. |
| Output Volume | 0 to 1 | 0.5 | Trim after the mix: −20 dB at 0, unity at 0.5, +20 dB at 1. |
| Bass / Treble | −1 to +1 | 0 | Shelves on the echo path. |
| Wow & Flutter | 0 to 1 | 0 | Transport instability. |
| Tape Age | New / Used / Old | Used | Worn tape: hiss, extra wow, high-frequency loss and level wobble. Even new tape carries a hiss floor, around −113 dBFS. |
| Noise | 0 to 1 | 0 | Raises the tape and electronics noise, hum, machine bed and hiss together, by up to 60 dB; the editor's **NOISE** knob shows the lift in dB. At 0 the noise sits at its quiet captured level. Tape Age still scales it. |
| Hum Frequency | 60 Hz / 50 Hz | 60 Hz | The mains hum in that noise, the editor's **HUM** switch. Set it to match your region. It is not stored in presets, so recalling one leaves it where you set it. |
| Echo Pan / Reverb Pan | 0 to 1 | 0.5 | Where the repeats and the spring sit, from left to right. |
| Input Send | Off / On | On | Feeds the input to the tape. Off lets what is already on the tape play out, the dub move. |
| Tempo Sync | Off / On | Off | Locks the first active head to the session tempo. |
| Echo Rate Note | 1 to 11 | 5 | With Tempo Sync on, the note the first active head repeats at. A note the motor cannot reach at the session tempo stays at the motor's limit, as the hardware's does. |
| Bypass | Off / On | Off | The plug-in's own bypass. On fades the effect out, passes the input through untouched and clears the tape. |

The unit reports no latency. Its settings are saved with the session as the plug-in's own parameter values, and its editor is the plug-in's own.

![The Tape Echo 2 unit's editor.](docs/images/bi-03-tape-echo.png)

### Tape Machine 2

Dusk Audio's Tape Machine 2 plug-in, the same one the master tape runs, compiled into Dusk Studio with the plug-in's own DSP and editor. Per-channel tape colour: two decks, four speeds, four tape formulations and both EQ standards.

| Control | Range | Default | What it does |
|---|---|---|---|
| Machine | Swiss / American | Swiss | Which deck is modelled. |
| Speed | 7.5 / 15 / 30 / 3.75 IPS | 15 IPS | Tape speed. Slower is warmer and less extended. |
| Tape | four formulations | the first | Tape formulation. Each has its own saturation character and headroom. |
| Path | Repro / Sync / Input / Thru | Repro | Which head the signal comes off. **Thru** is the input unchanged, delayed by the unit's latency, the way pulling the tape out would be. Switching to or from it is a morph of about 45 ms, with no click or gap. |
| EQ | NAB / CCIR | NAB | Replay equalisation standard. |
| Input | −12 dB to +12 dB | 0 dB | Level onto the tape. This is the drive control. |
| Bias | 0% to 100% | 50% | Bias current. 50 is optimal; away from it loses top end and adds distortion. |
| Calibration | +3 / +6 / +7.5 / +9 dB | +3 dB | Reference fluxivity. |
| Output | −12 dB to +12 dB | 0 dB | Level off the tape. |
| Low Cut / High Cut | 20 Hz to 500 Hz / 3 kHz to 20 kHz | 20 Hz / 20 kHz | Filters on the output. |
| Wow / Flutter | 0% to 100% | 7% / 3% | Transport instability. |
| Noise | 0% to 100% | 0% | Tape hiss. |
| Auto Cal / Auto Comp | Off / On | On | The editor's **AUTO BIAS** and **GAIN LINK**. Auto Cal sets the bias for the tape and speed itself and ignores the Bias knob. Auto Comp sets Output to the exact opposite of Input and ignores the Output knob: the gain added going in comes off coming out, and what the tape does to the level stays, so a loud source driven hard comes out a few dB lower. |
| Head Width | 1/4″ / 1/2″ / 1″ | 1/2″ | The American deck's head stack. Ignored on the Swiss deck. |
| Crosstalk / Wow & Flutter / Transformer | Off / On | On | The American deck's front-panel switches. Ignored on the Swiss deck. |
| Repro EQ | −12 dB to +12 dB | 0 dB | The **ADVANCED** page's repro-head LF, LMF, HMF and HF bands. |
| Bypass | Off / On | Off | The plug-in's own bypass. |

The editor's preset bar holds the plug-in's factory presets and any you save yourself. The unit reports **87 samples** of latency at 44.1 and 48 kHz (91 at 88.2 kHz, 92 at 96, 100 at 176.4 and 102 at 192), the same on every path: on Thru and on the plug-in's own Bypass the signal is delayed by as much, so switching never moves the track against the rest of the mix. Delay compensation covers it. Its settings are saved with the session as the plug-in's own parameter values. Sessions saved with the older knob-panel Tape unit load into Tape Machine 2 with their settings.

![The Tape Machine 2 unit's editor.](docs/images/bi-04-tape.png)

### Sunset

Dusk Audio's Sunset Circuits plug-in, compiled into Dusk Studio with the plug-in's own DSP and editor. A polyphonic synthesiser: six engines (Cosmos, Oracle, Mono, Modular, Prism and Acid), each with its own oscillators, filter, envelopes, LFOs, modulation matrix and effects, plus unison, glide and an arpeggiator. It is an **instrument**, so it appears only on a MIDI track's picker, and loading it converts an audio track to MIDI the way a soundfont does.

Every control the plug-in has is in its editor, and the editor's preset menu holds the plug-in's factory presets and any you save yourself. The keyboard in the editor plays the instrument: click a key to hear it. Its **Oversampling** switch (1x, 2x or 4x, 2x by default) does not change the latency: the unit reports the same 13 samples at every setting, which delay compensation covers. Its settings are saved with the session as the plug-in's own parameter values. Sessions saved with the older knob-panel Sunset load with their settings, and everything that panel did not have starts at the plug-in's defaults. A setting the panel saved between two steps plays the step the panel played, except PB Range, which takes the nearest whole semitone. MIDI bindings learned on the panel's knobs stay on the controls they were learned on.

It responds to note velocity, pitch bend, the mod wheel, the sustain pedal and channel and polyphonic aftertouch, and it stops cleanly when the transport does. A MIDI program change loads the factory preset with that number, counting from 0, and the session saves the preset it loaded.

![The Sunset instrument's editor.](docs/images/bi-05-sunset.png)

### Editing a unit

Picking a unit from the picker opens its editor. After that, on a channel insert, click the loaded unit's slot, or right-click it and choose **Open editor**. The editor opens over a dimmed window. Click outside it, click the slot again or press **Escape** to dismiss it.

**DuskVerb 2, Tape Echo 2, Tape Machine 2 and Sunset open their plug-ins' own editors**, the same editors their VST3, CLAP and AU builds show, at the size each plug-in asks for, scaled down if the window is too small to hold it. Utility has no editor of its own, so Dusk Studio draws it from its parameter table as a panel of knobs and toggles. The panel closes when another unit takes the slot, or Utility is loaded into it again, as an undo or redo behind the panel can do.

On an aux lane there is nothing to open: the unit's controls are always on screen, filling the lane under the slot header. DuskVerb 2, Tape Echo 2 and Tape Machine 2 sit there as their own editors, centred and scaled down to fit the lane while keeping their shape, the way a plug-in's editor does. The knob panels are grouped the way the unit's front panel would be: Utility shows Level and Image. Their knobs grow with the lane, and in a smaller window the sections stack into more rows to keep them as large as the space allows. Only a lane too small for the smallest knobs scales the whole panel down.

On a knob panel, drag a knob up or down to change it (hold **Shift** for finer steps), scroll over it, or double-click it to return it to its default. Click a toggle to switch it on or off. A dialog can hide the controls until it closes. File, View and Settings leave the editor at full brightness. A right-click menu dims it. Clicking the editor dismisses the menu.

Unlike a third-party plug-in's editor, the editors DuskVerb 2, Tape Echo 2, Tape Machine 2 and Sunset open leave the keyboard with the main window, so every shortcut keeps working while one is open, not just the transport keys. Multi-Comp 2's editors on the strips, buses, master and mastering stage do the same. While you type a value or a name in one of them, the keys go to that field. Every other key goes to the main window, wherever you last clicked, so **Space** and **R** still reach the transport. Utility's knob panel is a dialog: while it is open only the transport keys, Undo, Redo, Save, Save As and Quit work (see [Notes on shortcut design](#notes-on-shortcut-design)).

**MIDI Learn** works on a built-in unit the way it does on a plugin, including every learnable control in a unit's own editor: move the control you want, in its editor or on its knob panel, then right-click the slot, choose **MIDI Learn last-touched parameter**, and choose **MIDI Learn (this track)...** in the next menu. On an aux lane the slot's right-click menu calls it **MIDI Learn (this track)...**.

## Opening the editor

Click the loaded plugin's slot to open its editor. The editor appears as a centred modal with a dimmed backdrop; press **Esc** or click outside to dismiss. There is no user option to detach it into a floating window.

This holds on all platforms, including the macOS out-of-process sandbox. Rather than reparenting the sandbox child's native window into the main window (cross-process NSView embedding, which Dusk Studio deliberately does not use), macOS hosts the editor **in-process** against a lightweight "shell" instance of the plugin while the plugin's DSP keeps running in the sandbox child; knob moves are mirrored between the shell editor and the running child in both directions. If the plugin cannot be instantiated in-process for editing (its file has moved, or it refuses a second instance), the editor falls back to a floating window owned by the sandbox child — that fallback window is not dimmed by other modals and is closed from its own controls.

## Native plugin hosting (Linux, macOS, and Windows)

CLAP and VST3 plugins — effects and instruments — are hosted by Dusk Studio's own plugin hosts on Linux, macOS, and Windows; LV2 is on Linux and macOS. On Windows, LV2 plugins use the standard plugin host instead. Audio Units use the native host on macOS too. The native hosts own the format lifecycle and editor embedding directly; on Linux this also sidesteps the standard layer's UI breakage on Wayland desktops.

In practice the differences are small:

- Rows tagged **CLAP**, **LV2-Native**, **VST3-Native**, or **AudioUnit** in the picker load through the native hosts; everything else about picking, replacing, and removing is identical.
- Editors open the same way (centred modal on channel slots, inline on aux lanes) and their settings persist in the session like any other plugin.
- Each time an **LV2-Native** editor opens or reopens, its controls are seeded from the running plugin's live parameter values. Host-side changes, including MIDI Learn, continue to update the open editor. Picking a preset in an editor such as DuskVerb 2's counts as an edit, and you can save as soon as you pick it, even with playback stopped or the insert bypassed.
- **LV2-Native** plugins that hand slow jobs to a background thread through the LV2 Worker get one of their own. Dusk's Multi-Comp 2, Multi-Q 2 and DuskVerb 2 need it to load at all, and samplers use it to load their banks. An offline bounce, stem bounce, freeze or master export waits for that work at every block, so an offline render of the same session gives the same audio every time. A 16-bit WAV is the exception: its dither noise is randomised afresh on each render, so two renders differ in the lowest bit. 24-bit WAV and MP3 renders are not dithered. A realtime bounce plays through the audio interface at normal speed and does not wait, so the work lands when it would during playback. An LV2 plugin that requires an LV2 feature Dusk Studio does not provide does not load, and the alert names the missing feature.
- Native-hosted plugins always run in-process; the OOP sandbox does not apply to them. Native LV2 and Audio Unit discovery do not instantiate plugin code; CLAP and native VST3 discovery load each module to read its factory, like any host's VST3 scan.
- Insert latency reported by a native-hosted plugin feeds plugin delay compensation like any other insert.
- A slot holds one plugin regardless of host: loading a CLAP, an LV2-Native, a VST3-Native, an AudioUnit, or a standard-host plugin into the same slot replaces whatever was there.

One caveat: a plugin's saved state does not generally transfer between hosting layers. If a session carried a plugin under the standard LV2 host and you load the same plugin as a native row (or vice versa), it starts from its defaults — set it up once and save. Sessions that carried a VST3 or an Audio Unit under the standard host are the exception: Dusk Studio moves the plugin to the native host on first load, with the component and controller state the standard host saved for a VST3 and the component identifier and property-list state for an Audio Unit, and the next save writes only the native form. A VST3 whose saved state cannot be read stays offline instead, its reference and state kept for the next save.

**LV2-Native** plugins can use files as well as settings. A file the plugin writes itself, such as a looper's recording, is stored in the session's `state/lv2/` folder at each save and goes along through **Save As**. A file of yours, such as a sampler's bank or a convolution reverb's impulse response, stays where it is, and the folder holds only a link to it: to open the session on another computer, take that file along and put it at the same path. The folder holds the files of the last two saves, and those of an older save for as long as `session.json`, its autosave or a session backup needs them. Treat it as part of the session like `audio/`.

## Out-of-process sandboxing

Dusk Studio can run plugins in a child process (the **OOP** sandbox), so that a crashing plugin does not take the whole DAW with it.

OOP is supported on:

- **Linux**: always.
- **Windows**: always.
- **macOS**: always. The plugin **editor** is hosted in-process via a shell instance and embeds as a centred modal like the other platforms — see *Opening the editor* above.

Plugins run **in-process by default** — it gives the most responsive plugin editors and the lowest CPU cost. To run third-party binary plugins in the OOP sandbox instead, launch with `DUSKSTUDIO_USE_OOP_PLUGINS=1`; a plugin that crashes or hangs then takes down only the host child, not Dusk Studio. The switch reaches standard-host rows only. Native rows — **CLAP** and **VST3-Native** on every OS, **LV2-Native** on Linux and macOS, plus **AudioUnit** on macOS — always run in-process and ignore it, as *Native plugin hosting* above says. VST3 plug-ins never run in the sandbox, including a VST3 a session saved from the standard host: they load through the native VST3 host. If the `dusk-studio-plugin-host` binary is missing the loader falls back to in-process automatically. Standard-host plugin **scanning** runs in the sandboxed child, so a plugin that crashes while being probed is blacklisted instead of crashing the app; native scanning follows the format-specific rules described under *Scanning*. The released macOS DMG includes the child, so standard-host scanning is sandboxed there too. (Dusk Studio's own bundled plugins always run in-process.)

The sandbox child runs the plugin on one audio thread for as long as the child lives, and asks for that thread the realtime scheduling Dusk Studio's own DSP threads get:

- **Linux**: realtime priority, the same priority as Dusk Studio's own DSP threads, where your account's realtime priority limit (`ulimit -r`) allows it. Where that limit is 0, as on a desktop that hands out realtime only through RTKit, the plugin runs at normal priority: RTKit serves a small number of processes per user, and Dusk Studio keeps those for its own audio threads.
- **Windows**: the thread joins the Pro Audio task of the Multimedia Class Scheduler Service (MMCSS), as Dusk Studio's DSP threads do. If Windows refuses, the thread runs at time-critical priority, the highest a normal program's thread can have.
- **macOS**: the thread takes the realtime time-constraint policy for the length of one audio buffer, as Dusk Studio's DSP threads do, and takes it again when the buffer size or sample rate changes. Unlike those threads, it does not join the audio device's workgroup.

The child says once in Dusk Studio's console output what its audio thread got, and the plugin loads and plays either way. On every OS the child flushes denormal numbers to zero while the plugin processes, as Dusk Studio does for its own processing.

When a plugin crashes in OOP mode:

- The slot auto-bypasses and shows `! <name> (crashed)` in place of the plugin name. It passes its track through dry and adds no delay, so delay compensation stops making room for the plugin's latency. **Re-enable plugin (crashed)** drops the dead child without starting a new one, so the latency stays out of compensation until you reload the plugin.
- The plugin's last-known state (parameters, preset) is preserved in the session and will be re-applied when you reload the plugin.
- You can load a different plugin to clear the slot.

The OOP child process is named `dusk-studio-plugin-host` and lives next to the main Dusk Studio binary. Each loaded OOP plugin runs in its own child process, and that process exits as soon as the plugin is unloaded or replaced.

## Auto-bypass on overrun

Plugins have a CPU time budget: 60% of the buffer time when in-process, 85% when out-of-process. If a plugin exceeds this for four consecutive blocks, it is automatically bypassed and the slot shows a warning. Right-click the slot and choose **Re-enable plugin** to restore. The first sixteen blocks after a plugin loads, after the audio device changes, or after a save has read the plugin's settings, are exempt: reverbs, look-ahead limiters and oversamplers all do real work before they settle. Changing the buffer size does not lift a bypass on its own, so a plugin stays bypassed until you re-enable it. An offline render waits for a slow plugin instead of bypassing it.

A bypassed plugin passes its track through dry, so it adds no delay, and delay compensation stops holding the other tracks back for it. When you re-enable it, compensation makes room for its latency again. A plugin running in-process is asked for its latency at that moment, so a change made while it was bypassed counts: a look-ahead raised in its editor, a different audio device, or a save. A plugin in the OOP sandbox cannot be asked again after it loads, so it comes back with the latency it reported when it was loaded; reload it after a change that moves its latency. A re-enabled plugin is bypassed again only after another four late blocks in a row.

## Plugin state in sessions

When you save a session, each loaded plugin's identity (description XML — UID, format, file path) and full state blob (the plugin's `getStateInformation` bytes, base64-encoded) are written to `session.json`.

If a native plugin has no state to return during a save, the save still completes and the terminal identifies the slot with a line such as `[Dusk Studio/session] track VST3 1 saved no state; keeping the matching stored copy`. An earlier state is retained only when it belongs to that same plugin; otherwise the line ends with `no matching stored copy retained`.

A change a plugin reports to Dusk Studio counts as an unsaved change until the next successful Save: a parameter moved in its own editor or through a MIDI binding, a preset it loads, or any other change it marks as part of its state. That holds during playback too, without interrupting it. A change the plugin makes while Save reads its state is not taken as saved, so the session still asks. A plugin that changes its state without reporting it is only kept by an explicit Save. A session you open starts with nothing unsaved, including a plugin whose saved state is applied once the audio device starts.

If a plugin cannot return its state, Save stops with a **Save failed** alert naming each track or aux slot, plugin and reason, and asks what to do. That includes a native plugin that reports a failure or refuses the latest changes made in it, an LV2 plugin whose state or a file it uses cannot be written to the session's folder, a sandboxed plugin whose child stops answering, and one whose child has crashed after the plugin changed since Dusk Studio last read its state, whether or not you have chosen **Re-enable plugin (crashed)** since. A plugin that is silent only because the audio device's buffer is larger than the sandbox can carry is still read and saved as usual, edits made while it was silent included. So is a native plugin that is offline because it could not be restarted, unless it refuses the changes made in it since. **Cancel** saves nothing: the existing session, recovery file and Save As destination are preserved. **Save anyway** saves the session with the last saved state of each plugin listed, so the changes made in it since are lost, and saves every other plugin's current state as usual. One that only refused its latest changes loses just those. A listed plugin keeps that state even if it could be read by then. If another plugin fails while Save anyway runs, the alert comes back listing it too. A quit or session switch that was waiting on the Save then goes on. The listed plugins still count as unsaved, so a later quit asks again. If Save stopped an active take first, that take remains committed in memory and on disk. Choosing another folder does not get around the failure.

When you load a session:

- If the plugin is found on the system, it is loaded and the saved state is applied.
- If the plugin is missing or moved, the slot shows `⚠ <name> (offline)`, with the saved plugin name. The saved description and state are preserved; the next session save round-trips them unmodified, so you do not lose the data by opening a session on a machine without that plugin installed. Reinstall the plugin and reload to restore.
- If the saved state is unreadable or the plugin rejects it, Dusk Studio unloads the plugin and leaves the slot offline. A rejection writes a terminal line such as `[Dusk Studio/session] track VST3 1 rejected its saved state (4096 bytes); slot left offline to preserve the saved state`, and the **Plug-in unavailable** alert lists the track or aux slot, plugin name, format, and exact reason. The original plugin reference and state text remain in the session and survive later saves instead of being replaced by the plugin's defaults. A copy made with **Clone to track...** whose plugin rejects the state is left offline the same way, without the alert.
- If files that an **LV2-Native** plugin's saved state uses are gone, the plugin loads with its saved settings, and the **Missing plug-in files** alert names the files.

## Multi-sample instruments

Click a track's **Insert** slot and choose **SFZ Manager...** to load an instrument through the **sfizz** engine. To open a file already on your computer, choose **Local SFZ folders**, then pick an instrument or use **Open local file...** for an `.sfz`, `.sf2` or `.bank.xml` file. If the track is not already MIDI, Dusk Studio converts it automatically. An ARIA bank manifest resolves to the bank's first program. Most SoundFont and SFZ instrument libraries work directly. The processor exposes three runtime overrides:

- **Master volume**: −60 to +12 dB, defaulting to 0 dB.
- **Master tune**: −100 to +100 cents.
- **Polyphony cap**: 1 to 256 voices.

If you clone another track onto this one while a soundfont is loading, the clone cancels the load. If you pick a plug-in and the picker refuses it because the track is not ready or the plug-in is the wrong kind, the soundfont continues loading.

During playback, long samples are read from disk as they play. An offline bounce, stem bounce or freeze waits for them, so every note sounds to its end however fast the render runs. **Cancel** ends such a wait at once. A realtime bounce plays at normal speed and does not wait.

Click a loaded instrument’s **Insert** slot to open its Soundfont editor. The console stays visible and dimmed behind it. When the instrument supplies an ARIA skin, its artwork and controls appear in the editor. Use **Program** to switch between instruments in a multi-program ARIA bank.

The **Program** list shows duplicate SFZ entries once, using the first entry’s name and skin. On macOS, entries with the same canonical path count as duplicates. This includes symbolic links and differences in capitalization on case-insensitive volumes. Hard links with different paths remain separate choices. Windows ignores capitalization when comparing SFZ paths. On Linux, normalized SFZ paths must match exactly.

### Instrument library

**SFZ Manager...** in the soundfont editor or a track's Insert menu opens the manager. The **Installed** tab lists downloaded instrument packs, and **Online** browses SFZ instruments from community repositories. **Local SFZ folders** opens the folder library for `.sfz` and `.sf2` files already on this computer; its **Open local file...** button also accepts ARIA `.bank.xml` manifests. **Browse...** in the soundfont editor opens a file directly.

![SFZ Manager Installed tab with a downloaded pack and its programs.](docs/images/ms-03-sfz-installed.png)

Both tabs have an instrument preview above a grouped browser. Choose **Piano**, **Drum Kit**, **Acoustic Guitar** or another category to narrow the current list; **All instruments** restores it and shows a library overview illustration until you select an instrument. On smaller windows the category list becomes a dropdown. **Installed** lists each downloaded pack once, and category counts count packs rather than SFZ files. **Search installed instruments** matches pack names, program names and saved descriptions without rescanning. Select a pack and choose its **Program**: when an ARIA bank declares its programs, the normal list uses those declarations and hides internal mapping fragments. **Show all SFZ files** exposes the full extracted file list when needed. Without usable bank metadata, all discovered SFZ candidates remain available.

The preview uses repository artwork from GitHub raw/user-content hosts or Musical Artifacts' own hosts when the source declares a suitable image. Redirects must stay on those hosts. Otherwise it selects a licensed instrument cutout from the instrument name, using its path and saved metadata when the name is generic. The bundled set includes cello, upright bass, several brass and woodwind instruments, bells, mallets, guitars and world instruments. A known instrument name takes precedence over folder names. Packs containing different instruments use the selected program’s cutout instead of applying one pack cover to every program; logos and interface diagrams are excluded. Image decoding and downloads run in the background, with bounded memory and disk caches. Installed and cached browsing reuse saved images without network requests; an uncached or unavailable image uses the category cutout. Older installations without saved artwork metadata use the same category for their list grouping and cutout, including patches with generic filenames. Image credits are included in **LICENSES.txt**.

![Local SFZ folders](docs/images/ms-02-sfz-library.png)

The local folder library looks in a short list of standard locations for your platform, plus any folder you add with **Add folder...**. On Linux that includes the directories distribution packages install into, so a machine with a packaged General MIDI bank shows something the first time it opens. Your added folders are remembered per machine, not per session.

Type in the filter box to narrow the list by instrument or folder name; clearing it brings the whole list back without rescanning. **Rescan** picks up instruments added since the panel opened.

Scanning happens only when you open the panel, press **Rescan**, or add a folder. It never runs at startup or while a session loads, and it never reaches the network: the local folder list is a view of your own disk. A folder that has gone missing or cannot be read is listed as such at the top rather than silently contributing nothing.

In **Online**, **All repositories** is selected by default: enter an optional search, then press **Search** or Enter to search **SFZ Instruments**, **Musical Artifacts**, **FreePats** and **Versilian Studios**. Choose a repository to narrow the search. Search includes descriptions supplied by the source. SFZ Instruments also uses its community catalog descriptions, so searching for **Brushes** can find **Swirly Drums**. Each result names its repository. Editing the search keeps the last results visible until you submit it. **Previous** and **Next** move between result pages, keeping each repository's progress independently. If one repository is unavailable or rate-limited, its error appears while results from the others remain available. A rate-limited repository says when to try again, or asks you to try again later when the source does not say. **Browse cached** searches saved listings without contacting the repositories and reports any missing cache.

**FreePats** offers its Creative Commons instrument repositories. **Versilian Studios** offers the official **VSCO 2 Community Edition** and **Versilian Community Sample Library** collections, using their latest stable SFZ releases. Round-robin sampling varies by instrument and articulation; a collection's inclusion does not mean every patch has round robins.

![SFZ Manager Online tab with repository results and license details.](docs/images/ms-04-sfz-online.png)

Recent GitHub metadata may be reused for five minutes to reduce repository requests; community catalog descriptions may be reused for six hours. Saved repository responses are limited to 64 MiB and 256 entries. Responses older than 30 days are removed as the library updates, so **Browse cached** may require a new online search for an older listing. Repository and artwork caches stay in the platform's Dusk Studio data directory, even when the library uses an external drive.

The default downloaded library is `~/.local/share/Dusk Studio/sfz-library` on Linux (`XDG_DATA_HOME` overrides `~/.local/share`), `%LOCALAPPDATA%\Dusk Studio\sfz-library` on Windows, and `~/Library/Application Support/Dusk Studio/sfz-library` on macOS. The **SFZ Library** tab in **Settings → Settings...** lets you choose another folder, including an external drive.

Packs already stored in the configuration folder remain available in place. New downloads use the data folder unless you have already chosen a download location; saved locations keep their existing folders.

Select a pack on the left to see its license, contents and download action on the right. **Declared license** reports the source's license declaration. Every SFZ Instruments repository with samples can be downloaded, whatever its license; the license is shown for your information and never blocks the download. Dusk Studio shows the repository's license file when it recognizes it, including Creative Commons licenses with NonCommercial or NoDerivatives terms, CC0 and the Unlicense. Terms it does not recognize appear as **Declared license: not recognized** with their text. A repository with no license file shows the license the SFZ Instruments community catalog lists for it, such as Public Domain, or the catalog's value as written when Dusk Studio does not recognize it. With neither, the pack shows **License: not stated**. The note under the license appears in a warning colour for unknown and unrecognized licenses, where it asks you to check the terms before you use or share the samples, and for NonCommercial and NoDerivatives restrictions. Musical Artifacts, FreePats and Versilian Studios packs are offered only under CC0, CC BY and CC BY-SA; NonCommercial and NoDerivatives packs from those sources are refused, including when their restrictions are discovered on selection. Previously installed instruments remain available under their original licenses. Read the displayed attribution and ShareAlike requirements before using a pack. A pack's size can be unknown until it downloads.

For Musical Artifacts, FreePats and Versilian Studios packs, installation checks `LICENSE`, `LICENCE` and `COPYING` documents, licensing directories and `.license` or `.licence` sample sidecars. Conflicting or unrecognized declarations are refused. A pack can contain at most 32 such documents, with a 200,000-byte limit per document and a 2 MiB combined limit. For GitHub packs with a license file, the extracted primary license must match the document shown before download. SFZ Instruments repositories that have SFZ files but no samples, or no SFZ files at all, cannot be downloaded.

At startup, the library removes abandoned installation folders and temporary repository and artwork files when no running owner holds their directory. Reusable partial downloads and files that cannot be inspected safely are kept. Installed packs and repair rollback folders are preserved.

GitHub stars and Musical Artifacts favorites appear when supplied by the source. These counts indicate popularity, not a sound-quality rating. **Listen to demo** opens a published audio or video demo in your browser without downloading or installing the instrument pack. **More demos** lists additional demos when available. Some packs have no published demo; the library then displays **No source demo available.** If you decide against a downloaded pack, unload its instruments from the current session and use **Remove** in **Installed**.

**Version and download details** shows the source revision and archive verification information. The library adapts to the main window's available space, with separate scrolling for the pack list and details. Download progress and pause, resume or error messages appear in its status bar.

**Not enough disk space** means the library could not create or finish writing its files, or extraction needs more free space. Free space and retry; if the library could not initialize, restart Dusk Studio first. **Instrument pack verification failed** means a download failed a digest, ZIP integrity or transfer-length check, installed files differ from their installation record, or a library move failed its copied-file checks. For a failed move, keep the originals and choose another destination. For a failed download, download that version again; if it fails again, check the pack's source. Both messages keep the original diagnostic below the heading.

In **Installed**, select a pack and press **Verify installed files** to check its files against the digest recorded when it was installed. This works offline, downloads nothing and leaves the files and receipt unchanged. Progress appears below **Verifying installed files...**; success reports **Installed files match the installation record.** Older installations without a recorded file digest remain usable, but verification is unavailable. Recording, bounce and freeze pause the check; **Resume** restarts the scan, and **Cancel** leaves installed files untouched. Verification compares files with the local installation record; it does not authenticate that record with the source.

Downloads use direct HTTPS connections to public addresses; SFZ requests do not use environment proxy settings. SFZ Instruments, FreePats and Versilian Studios archives are pinned to a GitHub commit; GitHub does not supply an archive SHA-256, so Dusk Studio computes one for the local installation receipt. Musical Artifacts downloads are checked against the published SHA-256 when one is available. ZIP packs must use stored or deflate compression on every platform. Entries exceeding a 1000:1 expansion ratio are refused. Before extraction, the library checks free space for the declared contents, file overhead and a 64 MiB reserve. Files appear in **Installed** only after installation finishes; another application can still consume space during installation.

Library work pauses during recording, bounce or freeze. Press **Resume** afterwards to continue; it does not resume by itself. Partial downloads and their validators survive a connection failure or quitting the app. A completed download is also kept if extraction runs out of disk space. Free space and choose **Download** for the same version to retry extraction without downloading the archive again. An unfinished download continues through a validated range request; if the source changed, it starts again. Downloads have no total time limit, but a stalled connection fails. **Cancel** removes the unfinished download. In **Installed**, select an instrument and press **Load** to put it on the track. **Remove** deletes a pack only when the current session and pending loads are not using it.

Switching to Mastering or losing the audio device ends the take and releases the recording pause. Queued instrument loads can proceed when a working audio device is available; paused library work still waits for **Resume**.

Installed versions coexist. A session references the exact source, pack, version, archive digest and instrument path, so another computer can resolve the same installed pack without matching the original absolute path. If that pack is missing, the slot stays offline and keeps its reference. Reconnect its library drive, or open **SFZ Manager**, select an installed version of the same source and pack, choose its **Program**, then press **Relink this slot**. Relinking explicitly changes the saved version and keeps the instrument controls; the sound may differ between versions. A failed or cancelled relink preserves the old reference. Opening a session never downloads instruments or browses a repository. Files opened directly remain file references unless they belong to a known installed pack.

Instrument replacement is prepared in the background while the current instrument keeps playing. A failed replacement leaves it playing, and an older request cannot replace a newer selection. Session instruments also load in the background. A pending slot reads **[name] (loading)** until loading finishes. If restored instruments fail, one **Plug-in unavailable** alert lists their tracks and exact reasons after the session's instrument loads settle; saved references and controls stay intact. Opening another session cancels unfinished instrument loads; their failures do not raise alerts.

Downloading the same pack version again repairs a missing or damaged installation receipt. An installation with a valid receipt is reused, including any changed samples. To replace files after a failed installed-file check, first keep any edits you need, unload the pack's instruments, then use **Remove** and **Download** again.

When a `.sf2` holds more than one preset (most GM/GS/XG SoundFonts do), a **preset picker** appears. Click it to open a filterable browser: start typing to filter presets by name or number, or read across the columns. Presets are grouped program-first — an instrument and its bank variations list together, drum kits last — each shown as `program [bank] name`.

The loaded file path and the chosen preset are saved with the session. If that preset can no longer be loaded, Dusk Studio reports the problem and falls back to preset 0 so the slot remains playable.

If a soundfont can't be loaded — a corrupt file, an `.sfz` that only includes other files and finds none of them, or one with none of its `sample=` files to be found or read — the editor shows the reason. A failed first load leaves the slot empty; a failed Reload or Browse keeps the last successful file reference and remembers its SF2 preset for Reload or session restore, while Reload and Clear remain available.

A soundfont that finds only some of its files loads and plays what it has. The editor says how many are missing and names the first of them, for example "(2 files could not be loaded: A4.wav, B4.wav)". Put them back and press **Reload**. In a damaged `.sf2` these are the samples whose data is not in the file, and only an undamaged copy of it brings them back. Before a render that plays the track, Dusk Studio asks whether to go on without them; see *Soundfont files missing* in *Messages*.

\newpage

# Hardware inserts

![Hardware insert panel with the input and output pickers, the Ping button, and Cancel and Done.](docs/images/pl-04-hw-insert.png)

A hardware insert routes a channel or aux's signal out through one of your audio interface's outputs, into an external piece of gear (a compressor, EQ, tape echo, guitar pedalboard, anything), and back in through one of the interface's inputs. The returned signal continues through the channel's chain as if the hardware were a plugin.

## Configuring an insert

On a channel, right-click the slot, choose **Add insert...** or **Replace insert...**, then **Hardware Insert**. On an aux lane, click the empty slot and choose **Hardware Insert**. If a plugin occupies the aux slot, click its **X** first.

On a channel the panel opens as a dialog over the window, with **Cancel**, which puts back everything you changed since it opened, and **Done**. **Escape** is **Cancel**; a click outside the dialog closes it as **Done** does. On an aux lane the panel sits in the lane's slot area instead, with no **Cancel** or **Done**, and Escape leaves it alone: the slot's remove button takes the insert out. Every control acts as you move it. The panel's controls:

- **Output Volume**: a level trim on the send side, -24 to +12 dB in 0.1 dB steps. Double-click it to return to 0 dB.
- **Output**: which audio device output the channel's pre-insert signal is sent to. Stereo and Mid/Side send to an output pair; Mono sends to a single output (see **Format** below).
- **Input**: which audio device input the returned signal is read from.
- **Input Volume**: a level trim on the return side, -24 to +12 dB. Double-click it to return to 0 dB.
- **Latency Detection**: the **Ping** button and the line that reports its result (see [Auto-measuring latency](#auto-measuring-latency)).
- **Latency Offset**: the round-trip delay through the external gear, 0 to 16384 samples. Determines the dry-path delay applied to the rest of the mix so the hardware insert remains time-aligned. Double-click it to return to 0.
- **Dry/Wet**: 0 % plays only the dry signal (insert bypassed), 100 % plays only the returned wet signal. Useful for parallel processing.
- **Format**: **Stereo** or **Mid/Side**. Mid/Side encodes the signal so that the hardware EQ processes the mid and side components independently. On a **mono track** a third option, **Mono**, patches a single output and a single return — the natural hookup for one-channel outboard like a mono compressor or a pedal — and the channel lists offer individual channels instead of pairs. Switching format keeps a patch the new format can use and clears one it cannot.

A click on **Output** or **Input** drops its list, with a dot on the current patch; a click on the box again closes it. Ctrl-click a slider to type its value. Tab and Shift+Tab move through every control, **Ping**, **Cancel** and **Done** included, and a ring marks the one the keyboard is on once you have pressed a key. On a level Tab selects the value for you to type over; Return or Space opens a box's list or presses a button. A box whose patch the current audio device does not have reads, for example, `3-4  (not on this device)`, and keeps that patch until you pick another; with no audio device open both boxes read `(no audio device)`.

## Auto-measuring latency

Click the **Ping** button. Dusk Studio plays a short chirp through the send, captures the return, and measures the round-trip latency by cross-correlation.

The status label shows one of:

- `Measuring...`
- `Detected: N sam (X.XX ms)` — measurement succeeded, the value is filled in.
- `No input signal - check routing / device.` — the selected return input is unavailable or invalid, so capture cannot run.
- `Ping failed - check level / cables.` — the return input is valid, but the capture was silent, too quiet, or contained no clear correlation peak.

Measurement time varies with sample rate and block size; the tested range is roughly 1.1 seconds at 48 kHz and 1.6 seconds at 96 kHz with 64-sample blocks. Correlation is spread across audio callbacks so it stays within its processing budget; smaller buffers use more callbacks, with fractional work carried between them.

Run the ping after any change to your interface routing or your external gear's settings. There is no automatic re-ping on session load; you ping when you set up the insert and re-ping if anything in the chain changes.

## Latency compensation

The measured latency is stored per insert and applied as an internal delay line inside the hardware insert slot itself, so that the signal returning from external gear lines up with where it left the channel. **Cross-track plugin delay compensation (PDC) is automatic**: Dusk Studio finds the deepest insert latency in the session (any track's plugin or hardware insert) and delays every other track to match, so a track with a lookahead/linear-phase plugin stays sample-aligned with the rest. It applies on every route (master, buses, aux) and is trimmed out of bounces and stems so rendered files still start at sample 0. MIDI instrument tracks are already aligned via the note-scheduling pre-shift, so they count as zero added latency. Compensation follows a plugin that changes its latency while it runs, a look-ahead raised in its editor for example: an in-process plugin within a thirtieth of a second of reporting the change, a native VST3 or CLAP plugin once Dusk Studio has restarted it at the plugin's request, and a native LV2 plugin as soon as it reports the change. A restart suspends the audio for a moment, so a restart for a new latency that is asked for while recording waits until you stop, and a plugin that keeps asking for one is restarted at most twice a second, then held back until it stops asking. The plugin keeps playing, at its old latency, while it waits. A native VST3 plugin that changes its inputs or outputs, a sidechain or a channel layout switched in its editor for example, is silent until it has been restarted, so it is restarted at once, on the next tick of the engine's plugin timer (30 a second), while recording too. That restart puts a gap of a moment in every take being recorded, not only one on the plugin's own track. Waiting would instead leave the insert or aux return silent in what you hear, and in a take recorded with **PRINT** on, until you stop. A plugin that changes them again within half a second of each of six restarts in a row is taken offline instead. It passes the dry signal, which for an instrument means silence, and the Plug-in unavailable alert names it the first time. Once it has made no change for a second it is restarted and comes back, or when the take ends if you are recording. If it changes them again within half a second of that restart, it stays offline until you load it again or reopen the session, or until the audio engine restarts, for instance for a change of audio device, sample rate, block size or **Effect oversampling**, or for an offline mixdown, bounce, stem bounce or freeze. Each track whose compensation changes moves to it at its next silence, so the change never clicks. A plugin in the OOP sandbox keeps the latency it reported when it loaded; reload it after a change that moves its latency. Aux-lane plugin latency is compensated at the master: the dry mix waits for the deepest aux-lane latency so the wet returns land aligned, and that wait changes only while the transport is stopped.

The compressors carry a delay of their own, about 73 samples at 44.1 and 48 kHz and 79 at 96 kHz, which each stage of the mixer holds as one: the channel strips, the buses and the master. A stage carries it only while one of its compressors is engaged, and then on every path through it, compressed or not, so everything stays lined up. It leaves once the transport is stopped with every compressor of that stage bypassed, so switching a compressor in or out while playing never moves the timing. It fades out over 20 ms after the stop, and if you start the transport again before that fade ends, the delay is back in full from the first sample played. Bounces and freezes trim it out. The mastering chain carries its compressor's delay whether the compressor is in or out.

A take recorded with **PRINT** on is the channel's output, so it carries the channel's delays: its insert's latency, its delay compensation, its oversampled EQ and the compressors' delay. It is placed with them taken out and lands where a dry take of the same input lands; see *Print mode* under Recording.

\newpage

# Sync to external gear

*(Screenshot pending: the MTC frame-rate dropdown, open, showing all four rates.)*

## MIDI Clock

To slave Dusk Studio to an external master (drum machine, sequencer, or another DAW):

1. Open **Settings → Settings...**, then select the **MIDI Sync** tab.
2. Set **Sync source input** to the MIDI port the master is sending Clock on.
3. Enable **Chase transport (Start/Stop)** if you want Dusk Studio to also follow the master's transport.

Dusk Studio derives its tempo from incoming F8 clock bytes, averaged over the last 24 ticks. Big jumps (>50% drift) are treated as glitches and skipped.

To be the master and emit Clock for downstream gear:

1. Set **Sync output** to the MIDI port the slave is listening on.
2. Enable **Emit clock**.

Dusk Studio emits 24 PPQN MIDI Clock plus FA (Start) and FC (Stop) bytes when the transport rolls.

You can be a master and a slave simultaneously — different ports for input and output. Avoid feedback loops by not looping the same physical port back.

## MIDI Time Code

To slave to SMPTE time code (MTC):

1. Set **Sync source input** to the MTC source.
2. Enable **Chase MTC**.

Dusk Studio decodes quarter-frame messages into SMPTE time, applies a +2 frame compensation for transmission delay, and supports 24, 25, 29.97 drop-frame, and 30 fps frame rates.

To emit MTC:

1. Set **Sync output** to the destination.
2. Enable **Emit MTC**.
3. Pick **MTC frame rate**.

Dusk Studio emits quarter-frame messages while rolling, plus a full-frame sysex on transport edges and large playhead jumps.

## Mackie Control surfaces

Use these settings for a surface running in Mackie Control mode.

1. Open **Settings → Settings...**, then select the **Control Surface** tab.
2. Set **MCU Control Surface Input** to the surface's MIDI output.
3. Set **MCU Control Surface Output** to the surface's MIDI input.

Once connected:

- **Motorised faders** mirror Dusk Studio's channel and master faders.
- The **eight strip faders** drive the active bank (tracks 1–8, 9–16, or 17–24).
- **Bank Left** / **Bank Right** step the bank by 8.
- At EightUp density, the surface's three banks match the console pages exactly: 1–8, 9–16, and 17–24. At other widths they are separate axes kept in step: a bank step moves the page to the one holding that bank's first track, and picking a page moves the surface the other way. With all 24 strips on screen there is no page to pick, and the surface keeps whichever bank you left it on.
- **Channel Left** / **Channel Right** step the selected channel by 1.
- **Mute / Solo / Arm / Select** buttons mirror and drive the on-screen buttons. LEDs reflect state.
- **V-pot** rotaries drive pan, sends, the channel EQ, or compressor depending on the **assign mode**. Press **Pan**, **Send** (repeated presses cycle sends 1–4), **EQ**, or the **Track** button (mapped to the compressor in Dusk Studio) to switch. The surface's **Plugin** and **Inst** assign buttons are not mapped.
- In **EQ** assign mode the encoders act on the *selected* channel: 1 = HPF frequency, 2 = LF gain, 3 = LF frequency, 4 = LM gain, 5 = LM frequency, 6 = HM gain, 7 = HF gain, 8 = HF frequency. Turning an encoder engages the channel's EQ if it was bypassed, as moving the knob does. Turning the HPF encoder up from OFF switches the HPF on and engages the EQ, and turning it back down to OFF switches the HPF off and leaves the EQ engaged. Pushing an encoder resets it to its knob's default without engaging the EQ: the HPF to OFF, switched off; a gain to 0 dB; LF to 200 Hz, LM to 1 kHz, HF to 8 kHz. An HPF that a converted older session holds past its knob's range stays there when turned further out, and steps in from the end of the range when turned back.
- In **compressor** assign mode the encoders act on the *selected* channel: 1 = threshold, 2 = ratio, 3 = attack, 4 = release, 5 = makeup. Each moves the control the active mode plays for that role across the plug-in's whole range: the threshold is Opto's peak reduction, FET's input or the threshold in VCA and Digital, and turning it right means less compression in every mode; the ratio is **RATIO** in FET and Digital or **COMPRESSION** in VCA. Turning an encoder engages the compressor if it was bypassed, as the strip's knobs do. Pushing an encoder returns its control to the plug-in's default without engaging the compressor. Opto has no ratio, attack or release, and VCA no attack or release, so those encoders do nothing in those modes. A continuous control moves a hundredth of its range per detent. The FET ratio is a five-position switch, so its encoder moves one position per turn of the wrist however fast you spin it.
- **Transport buttons** map to Play, Stop, Record, Rewind, Forward, Loop.
- **Jog wheel** scrubs the playhead.
- **Touch sense** drives Touch automation: touching a fader on the surface puts it into touch-write mode while you hold it. Grabbing and letting go of the same fader on screen meanwhile does not end it; the pass ends when both have let go.

**Prefer MCU mode over manual MIDI mapping.** Mixer-style controllers with an
MCU or "Mackie Control" emulation mode (Tascam Model 12, Behringer X-Touch,
and similar) should be switched to that mode and selected here — not
hand-mapped through MIDI bindings. MIDI bindings are one-way: they can drive
Dusk Studio, but Dusk Studio cannot light the controller's Mute/Solo/Record
LEDs, move its motor faders, or reach transport features like Rewind/Forward
— those exist only in MCU mode. On the transport: **Rewind/Forward tap to
jump between markers and hold to scrub**; they are not a continuous tape
shuttle. The fader scale follows the Mackie taper, so the printed **0**
position on the surface matches 0 dB on screen.

\newpage

# MIDI bindings

![MIDI Bindings panel populated with several learned bindings.](docs/images/sync-01-mcu-bindings.png)

In addition to MCU support, any control in Dusk Studio can be bound to a MIDI CC, note, or pitch-bend from any controller.

## Learning a binding

1. Right-click the control you want to bind (a fader, pan, knob, mute button, etc.).
2. Choose **MIDI Learn**.
3. Move the corresponding control on your MIDI controller.

The binding is captured and immediately active. The next time that CC arrives, the control responds.

A bound EQ or compressor control acts as its knob does. Moving a channel or bus EQ band, or turning a highpass up off OFF, engages that EQ if it was bypassed, and moving a channel compressor's threshold or makeup engages that compressor. Each moves the control for the active mode across the plug-in's whole range, just like the strip's **REDUCTION**, **INPUT** or **THRESH** knob and its **GAIN** or **OUTPUT** knob. The master compressor's threshold, makeup and ratio bindings move Multi-Comp 2's Bus-mode controls across their ranges and leave the master compressor's status light as it is.

**Plugin parameters**: right-click a loaded insert slot and choose **MIDI Learn last-touched parameter**. Move the target knob in the plugin's own editor first, then trigger your controller — the binding targets whichever parameter you touched last. This works for standard-host plugins and for every native host (CLAP and VST3-Native on every OS, LV2-Native on Linux and macOS, and AudioUnit on macOS), including LV2 plugins whose parameters are atom "patch" properties (JUCE-built LV2s, notably).

For **MIDI Learn (follow bank, position 1)...** through **position 8**, the parameter comes from the insert you clicked, even if you change banks before moving the controller. When an older built-in preset opens with a different knob order, the binding follows that knob in its bank. If that knob no longer exists, the binding stays inactive in that bank. The other banks keep their assignments.

When a VST3 insert moves from the standard host to VST3-Native, its learned control follows the original parameter. A binding whose parameter cannot be identified stays inactive and can be learned again.

A binding to an LV2 patch property saved by an earlier build may come back pointing at a different parameter of the same plugin, because the recorded parameter order was not stable between launches. Re-learn it once and it stays put.

## Trigger types

Dusk Studio recognises four kinds of incoming messages:

- **CC** (control change): the data value (0–127) drives a continuous control.
- **Note**: a key press triggers a discrete control (a button).
- **Pitch bend**: 14-bit value (0–16383) drives a continuous control.
- **MMC** (Mackie sysex transport commands): Play, Stop, Record, Locate, etc.

## Button modes

Discrete bindings (mute, solo, arm, transport buttons) can be set to one of two button modes:

- **Press**: triggers on the rising edge only (CC ≥ 64, or note on with velocity ≥ 1). Use for momentary buttons.
- **Toggle**: triggers on every message. Use for latching foot-switches.

Right-click the binding in the MIDI Bindings panel to change its mode.

## Available targets

- **Transport**: Play, Stop, Record, Toggle play/stop.
- **Per-track**: Mute, Solo, Arm.
- **Per-track continuous**: Fader (dB), Pan.
- **Per-track DSP**: HPF frequency, EQ band gain (4 bands), EQ band frequency (4 bands), EQ band Q (the two bell bands, LM / HM), compressor threshold, compressor makeup.
- **Per-track toggles**: EQ on/off, compressor on/off, hardware insert bypass, aux-send pre/post.
- **Per-track plugin parameter**: any indexed parameter on the loaded plugin.
- **Per-bus**: Fader, Pan, Mute, Solo, EQ band gain (LF / MID / HF — 3 bands), HPF frequency.
- **Per-aux**: Fader, Mute, plugin parameter.
- **Master**: Fader, EQ low boost, EQ high boost, compressor threshold, compressor makeup, compressor ratio.
- **Per-track aux send**: send level for each of the four aux destinations.
- **Bank-relative variants**: Fader, Pan, Mute, Solo, Arm, aux-send level, HPF frequency, EQ band gain, frequency and Q, compressor threshold and makeup, and plugin parameter each have a `(banked)` counterpart addressed by position 1–8 within the active bank, so one 8-fader controller reaches all 24 tracks. The active bank is the surface's fixed bank of 8 — tracks 1–8, 9–16, or 17–24 — not the console's visible page, which is as wide as the window allows. **Bank Left** / **Bank Right** moves it, and so does picking a page in the bank selector, which jumps the surface to the bank holding that page's first track. With all 24 strips on screen there is no page to pick and the bindings follow the surface alone.

## The MIDI Bindings panel

Open **Settings → Settings...**, select the **MIDI Bindings** tab, then click **MIDI Bindings...** to open the panel.

Each row shows:

- The bound target (e.g., "Track 3 Fader").
- The source (e.g., "CC 7 on Device X, channel 1").
- A **Remove** button.

At the bottom:

- **Export...** writes the entire binding set to a JSON file. If that file is already there, it asks before replacing it.
- **Import...** loads a binding set from JSON (replaces the current set).
- **Clear all** removes every binding (with confirmation).

Export writes a version 4 preset so each bank keeps its own plug-in parameter mapping, including controls that are inactive in that bank. Import also reads versions 1 through 3. Keep the original preset if you need it in an older build.

When you open a session with older built-in units, start the audio device before transferring their MIDI bindings. If a knob has moved, Dusk Studio waits for the unit to load before it can match that knob to the right control. You can still transfer presets that don't use those controls.

## Controllers with MIDI banks

A controller can send Bank Select (CC 0) before a knob or fader value. A bindings preset can assign the same channel and CC to a different target in each bank. These banks belong to the sending MIDI port and are independent of the console page. A banked control waits for its first Bank Select after a preset change or reconnection. Mapped controller messages stay out of the recorded MIDI. Notes, timecode and unrelated controls still pass through. A button mapped in two banks is pressed in each of them on its own, and letting it go releases it in every bank.

For a TASCAM DP-24, connect MIDI OUT to the interface's MIDI IN and enable control change transmission. Leave both MCU ports at **(none)** for the DP-24. Keep the interface as **MIDI Sync Source** if it also carries timecode.

Download [TASCAM DP-24.json](https://raw.githubusercontent.com/dusk-audio/dusk-studio/main/presets/midi/TASCAM%20DP-24.json). Open **Settings → Settings... → MIDI Bindings → MIDI Bindings...**. Use **Export...** to back up existing mappings first. **Import...** loads the file and replaces the whole binding set. To reassign a mapped knob or fader, choose **MIDI Learn** on the new target and move the control. Studio keeps its input, bank and response curve. Save the session to keep the mappings.

The preset maps fader and pan for tracks 1–24 plus the stereo master fader. A paired fader controls both track numbers when the recorder sends both values. Track faders reach +6 dB and the stereo master reaches 0 dB. The preset listens on all MIDI inputs. To restrict a mapping to one device, set its optional `controller.input` to the port identifier. In the preset, `bank_channel` is the channel sending CC 0 (1–16) and `bank` is the required value (0–127). An optional `curve` lists pairs of incoming CC values and target positions from 0 to 1. The first CC value must be 0, the last 127, and values must increase between them.

\newpage

# Saving and loading sessions

*(Screenshot pending: the session folder contents on disk, in a file manager.)*

## Where sessions live

A Dusk Studio session is a folder, not a single file. The folder contains:

```
MySession/
├── session.json
├── audio/
│   ├── track01_20260526-143025.wav
│   └── …
├── backups/
│   ├── 20260526-143512Z_session.json
│   └── …
└── midi/
    ├── takes/
    └── tracks/
```

`session.json` holds every parameter, region, marker, plugin description, and plugin state in JSON form. `audio/` holds the recorded WAVs and any audio files you imported. `backups/` holds a copy of `session.json` from each save, and `midi/` holds the session's MIDI as Standard MIDI Files; *Backups and recovery* describes both. Other files appear when the session needs them: `session.json.autosave` once an autosave catches changes the last save does not have (see *Autosave*), `notepad.md` once the session has notes, and a `state/` folder once a track or an aux lane has an LV2 plug-in.

Because the session is a folder, you can copy or back up a session by copying the whole directory. Move it to another machine and the relative paths to the audio files remain valid.

## Save commands

- **File → Save** (or **Cmd+S**): write the current session over the existing `session.json`. The write is atomic — a temporary file is written and fsynced to disk, then renamed over the target. A crash during a save never produces a corrupted file. The audio pauses for a moment while Dusk Studio reads each plug-in's settings, then carries on where it was: playback keeps rolling, every compressor keeps the gain reduction it had, and the loudness readings on the **MASTERING** stage are left as they were. **Save As…** does the same. A session that has never been saved or opened, such as the `Untitled` session Dusk Studio starts with, has no `session.json` of its own yet, so Save opens the Save As browser instead, even when a session you once saved as `Untitled` already sits in that folder.
- **File → Save As…** (or **Cmd+Shift+S**): pick a new session directory. The audio files are copied to the new directory's `audio/` folder. A mastering mix kept in the session folder is copied along, and the **MASTERING** stage carries on with the copy from where it was, still playing if it was playing. If the Save As fails partway, for example when the notes or `session.json` cannot be written, the session stays in its old folder exactly as it was, and Dusk Studio takes back the copies it made. If another program has put a different file in place of a copy, that file stays. Use a different folder if a leftover `session.json.tmp` or `notepad.md.tmp` blocks the save.
- **File → Open…** (or **Cmd+O**): load a session by choosing its `session.json` file.
- **File → New from template**: start a new session with tracks pre-named and colour-coded for a common workflow. It works like **File → New session...** and **New** in the Startup dialog: if the open session has unsaved changes, "Save changes before starting a new session?" comes first, then the "Name your new session" browser asks for the new session's folder. Dusk Studio creates the session there and opens it, and leaves the session you had open in its folder as it was. The built-in templates are **Blank** (numbered tracks), **Band** (Kick / Snare / Drums OH / Bass / Gtr 1 / Gtr 2 / Keys / Lead Vox / BG Vox), **Beats** (Kick / Snare / Hat / Perc / 808 / Pad / Lead / Vox), and **Singer-Songwriter** (Vocal / Ac Gtr L / Ac Gtr R / Bass / Synth / Drums). Templates set each track's name, colour and type (mono, stereo or MIDI); they don't add plugins or audio. A new session needs a folder that holds no session's files, so **New** refuses one with a `session.json`, an autosave, notes, a `midi/` or a `backups/` folder in it, or whose contents cannot be checked; nothing is changed and the status bar says "A session already exists at: [folder name]".

## Autosave

Every 2 minutes by default, if anything has changed since the last save, Dusk Studio writes a recovery file, `session.json.autosave`, next to the canonical `session.json` (it does **not** overwrite `session.json` — a manual Save is still what updates the real session file). The autosave is atomic (same temp-file-and-rename pattern) and silent — it never interrupts playback or recording. Idle sessions are skipped via a content hash, so the file isn't rewritten when nothing meaningful changed. Choose another interval with **Autosave every** in the **General** tab under **Settings → Settings...**. A saved interval, including 30 seconds, keeps its value.

A session that has never been saved or opened, such as the `Untitled` session Dusk Studio starts with, keeps its autosave, notes, takes and finished MIDI recovery files in its own folder. Live MIDI checkpoints use the private folder described under *MIDI recovery files*. A new launch chooses `Untitled` or the first `Untitled N` without a saved session, recovery file, notes, MIDI recovery files, backups or LV2 plugin files, the same files that make Save As and **New** refuse a folder. Existing recovery, notes and MIDI recovery files stay in their original folder, even after more than 99 unsaved sessions. After **Don't Save** on a session whose MIDI recovery files were written, from a recorded take or from an autosave of drawn or imported MIDI, those files stay in its folder, so the next new session starts in the next `Untitled N`. The first save of a never-saved session moves its MIDI recovery files to the folder it is saved in, so its `Untitled` folder can be used again. If another session's `session.json` appears in that folder meanwhile, new autosaves, notes and MIDI recovery files go to the private `unsaved-session` folder instead. Save As carries those MIDI files into the new session folder without taking the foreign session's backups or plug-in state. A folder containing only an `audio/` directory can still be reused when Dusk Studio can write in both. If the usual session location is unavailable, Dusk Studio looks for a free folder under `unsaved-session` in its configuration folder. If neither can hold the session, it starts in a new private folder in the system's temporary folder. The system may clear that folder, so save the session to keep it.

If a `session.json` appears in the new session's folder anyway, its autosave and notes go to the `unsaved-session` folder in Dusk Studio's configuration folder instead. **Don't Save** and **Save As** leave the other session's autosave where it is, Save As does not take its plug-in state along, and Save As into that folder is refused like any folder that holds another session.

A crashed never-saved session still has no `session.json` to open and gets no automatic recovery prompt. Its recovery file is preserved across relaunches. To recover it, find its original `Untitled` (or `Untitled N`) folder, rename `session.json.autosave` to `session.json`, then open that file. Keep the folder's `audio/` directory with it: the autosave places those takes on the timeline.

For a saved session, reopening it after a crash or power loss detects the autosave file and offers to recover. Choosing **Recover autosave** immediately writes the recovered state to `session.json` (and only then removes the autosave), so the recovered work is on disk even if you quit right after. The `session.json` it replaces is kept in `backups/` first. If that copy or the write fails, the **Save failed** alert says why, `session.json` and the autosave stay, the autosave keeps following your edits, and the session counts as unsaved until a save succeeds, so quitting or switching sessions asks first. **Don't Save** leaves the autosave there too, and the session offers it again the next time you open it. A manual Save deletes the autosave, so a leftover autosave that differs from `session.json` is the signal that a recovery point exists.

Autosave refreshes mixer, tape, built-in effect and multisample controls without interrupting playback. Third-party plugin state remains at its last successful manual Save or load, so use Save after changing a third-party plugin, including edits made inside its own editor. Such edits still count as unsaved changes: quitting, opening another session or starting a new one asks you to save them, even when nothing else changed. After a plugin capture fails, the session continues to ask about saving and keeps any existing recovery file until a save or load succeeds.

## What's in a session

A session captures everything user-visible:

- Tracks: names, colours, modes, armed state, input sources, channel strip parameters.
- Regions: file paths, timeline positions, lengths, source offsets, fades, gains, labels, colours, locks, mutes, the take each one plays, and a MIDI region's take history.
- Takes: every take on each track, with its name, file and place on the timeline.
- Mixer: aux lane names and contents, bus parameters, master parameters.
- Plugins: descriptions and state blobs for every loaded plugin.
- Transport: loop and punch points, BPM, time signature. (The playhead position itself is not persisted; sessions reopen at bar 1.)
- Markers: positions, names, colours.
- MIDI bindings.
- MIDI sync source/output, MCU port identifiers.
- The currently loaded mastering source file (if any), which loads on the **MASTERING** stage again when the session opens. A session without one opens with that stage empty. If the file has gone missing, the stage stays empty, reads "Failed to load: [path]", and the *Missing audio files* alert names the file.

## Backups and recovery

A session keeps three kinds of copies of itself, so a crash, a damaged `session.json` or a save you regret does not cost you the session:

- The autosave, `session.json.autosave`, holds the changes made since the last save; see *Autosave*.
- `backups/` holds a copy of `session.json` from each save.
- `midi/` holds the session's MIDI as Standard MIDI Files, which other MIDI software reads too.

Dusk Studio never writes a backup, a take file or a track file over a file that is already there, even one another program creates under the same name at the same moment. A live checkpoint in `midi/recording/` takes a name no file has when it is first written, and from then on replaces only its own earlier copy. A few volumes, such as an exFAT drive on macOS, can neither rename a file without replacing one nor make hard links, which that needs. There Dusk Studio checks that the name is free just before it moves a new file into place. That keeps it from replacing any file it can see, but a file another program makes in that instant could be replaced.

When `session.json` will not open, the **Session won't open** alert offers the autosave and the newest backup. See *Messages*.

If a controller changes the session or starts a take while you choose a file in **Open** or name a **New** session, Dusk Studio stops the take and keeps the current session open. The status bar reads "Session not switched: the current session changed. Save or try again." You can save the changes or repeat the command to decide whether to keep them.

If you reopen the current folder and it has an autosave, automatic saves pause while you choose a recovery file. If you make changes and try to open a version, the current session stays open. The status bar reads "Session not switched: autosave paused. Use Save As to keep both versions." **Save As…** keeps the new work in another folder and leaves the original autosave available. **Save** in the current folder discards that autosave. Automatic saves resume when you save or switch sessions.

### Session backups

Every save also keeps a copy of the `session.json` it wrote in the session's `backups/` folder, named by the time it was saved in UTC, such as `20261108-143005Z_session.json` (a second copy in the same second ends `_002`, and so on), so sorting by name puts them in the order they were saved, and the newest backup is your last save unless that save could not write its backup, for example on a full disk; such a failure does not stop the save. A `session.json` that changed without a save, such as one edited by hand, one saved by an older Dusk Studio, or a damaged one, is kept there too, named by the time of the save that replaces it. **New Session** keeps a copy of the session it creates, and **Save As** takes `backups/` along to the new folder with what those backups use from the session: the session-local audio, and the files in `state/`. An autosave keeps no backup. If the clock moves backwards, new filenames continue after the newest existing backup, using the next copy number or second, so their names still sort in save order. Until the clock catches up, those filename times can be ahead of the clock. Dusk Studio never replaces a backup. It keeps the 20 newest and, of older ones, the newest of each of the last 30 days, and removes the rest; it never removes any other file in `backups/`, and none at all when `backups/` is a link to another folder. When the link leads to the `backups/` of another session, Dusk Studio keeps no backups of this session there and offers none from there, so the two sessions' backups never mix. Put a folder in the link's place, or use **Save As**, to have them kept again. When the link leads to a folder that no other session uses, **Save As** copies the backups in it into a `backups/` folder of the new session. **File → Clean out unreferenced files...** keeps every audio file a backup plays. Delete a backup you no longer want to let it free the audio only that backup uses.

To go back to a backup, open it with **File → Open…** and choose the file in `backups/`, or choose **Open Newest Backup** when a session will not open (see **Session won't open** under *Messages*). Either way the backup opens as the session in its folder, is saved as `session.json` at once, and the `session.json` it replaces is kept in `backups/`. If Dusk Studio cannot read the existing file in full or cannot keep a copy, it leaves that file in place and shows **Save failed**. The recovered session stays open and unsaved. Restore read access or free up space and save again, or use **Save As** to save elsewhere. A backup opened from the command line or your file manager is kept until it has opened, even when the unsaved-changes prompt saves the session it belongs to first and that save would otherwise remove it as one too many.

A backup brings every plug-in back with the settings it had at that save. An LV2 plug-in that had stored files with the session then, such as a looper's recording, gets those back as well: they stay in `state/` for as long as a backup needs them. If you deleted them, the plug-in still loads with its settings, and the **Missing plug-in files** alert names what is gone (see *Messages*).

### MIDI recovery files

While recording, `midi/recording/` keeps a live `.recording.mid` checkpoint for each pass with notes or controllers of its own. About once a second the disk worker rewrites the current pass's checkpoint if a note or controller has arrived since its last write, and it writes each completed loop pass at once. A crash can lose events since the latest completed write. Each checkpoint is a Standard MIDI File that ends where the recording was when it was written, with held notes closed there, so a note held through a crash ends at that point; import it at the start of the timeline to recover that pass. Stop and MIDI Merge replace a checkpoint with its finished file in `midi/takes/` only after that file reaches disk. If the final write fails, the checkpoint stays. With **MIDI Merge** off, a MIDI overflow that costs you events also leaves the track's checkpoints in place. Check them for events missing from the finished take. Before copying recovery files, Save As waits for the disk worker to finish what Stop handed it. A checkpoint that could not be written does not stop the save: Dusk Studio keeps trying to write it in its original folder while you record, at Save As and when you quit. The session holds every pass its regions keep, but with **MIDI Merge** off a loop pass older than the 8 previous takes its region keeps is only in its take file and its checkpoint, so if neither has been written by the time Dusk Studio quits, that pass is lost. When a take file, a checkpoint or a track file cannot be written, the status bar says "MIDI recovery file not written for track [number]: [reason]", and its tooltip names the file or folder that failed. A checkpoint that goes on failing the same way is not reported again.

For a session never saved or opened, live checkpoints use a separate folder under `unsaved-session/recordings/` in Dusk Studio's configuration folder, inside that folder's `midi/recording/`. This keeps them safe if another session claims the `Untitled` folder. The first Save takes any surviving checkpoints into the saved session, including when saving in the current folder. Later saves leave the private folder alone. After a crash or **Don't Save**, those private checkpoints remain available for manual import; reopening Dusk Studio does not import them automatically. If that private folder cannot be made, the take records without live checkpoints and only the terminal says so, with a line such as `[Dusk Studio/RecordManager] track 1: live MIDI recovery could not start.`; its take files are still written at **Stop**, or as each pass merges with **MIDI Merge** on, and reported like any other when they cannot be. A private folder with nothing left in it, because nothing was recorded or the first Save took its checkpoints, is removed once no pass is still waiting to be written there.

`midi/takes/` holds each MIDI pass you record. `midi/tracks/` gets a new playing file for a MIDI track when a region of it plays, and a new takes file when it has a muted region or a previous take, whenever opening the session, a save or an autosave finds that file's MIDI changed since the newest one of its kind; see *Where files are saved* under *Recording*. A name starts with the UTC time the file was written, then the track number and name, as in `20261108-143005Z_track07_Keys.mid`. If the clock moves backwards, each track's new files continue after its newest file of that kind, using the next copy number or second; their filename times can stay ahead of the clock until it catches up. A track's playing file holds the regions that play, as they play. Its takes file, ending `.takes.mid`, holds the muted regions and every region's previous takes, each as a track of its own named after its region and take.

To get a track's MIDI back, press **Home** to move the playhead to the start of the timeline, then import the track's newest playing file with **File → Import Audio or MIDI…** onto a MIDI track. A track whose regions were all muted or deleted gets no new playing file, so its newest one can hold notes the track no longer played; a newer takes file, or a session backup, shows what changed. Its notes and controllers land on the bars and beats where they played, and play at the same times when the session has the tempo it had then. The import reads no tempo from the file, so in a new session set the tempo first, and add any tempo changes the session had on the timeline ruler; the file carries its tempo map up to its last note, and other MIDI software can show it. The import also merges all of a file's tracks into one region, so a takes file would bring every take in on top of the others. To get one take back, import its pass from `midi/takes/`, or open the takes file in other MIDI software and pick the take there.

### Copying a session

Because sessions are self-contained folders, backup is just a copy:

```
cp -r MySession ~/Backups/MySession-20260526
```

The copy takes `backups/` and `midi/` along. For larger archives, `tar czf` the folder and store the tarball.

\newpage

# Bouncing and exporting

![Bounce dialog with a destination filename.](docs/images/bnc-01-bounce-dialog.png)

## Bouncing the mix

To export your finished mix as a stereo audio file:

1. From any stage, choose **File → Bounce…** (or **Cmd/Ctrl+B**).
2. A file browser opens at the session folder; pick or rename the destination WAV and confirm. If a file of that name is already there, Dusk Studio asks before replacing it.
3. A progress dialog renders the project offline. **Cancel** stops the render.
4. When it finishes the dialog names the file it wrote. Long paths are shortened in the middle so the file name stays readable; hover the line for the whole path, or use **Copy path** to put it on the clipboard.

The output is **stereo 24-bit WAV at the session sample rate** by default (or a 320 kbps MP3 if you name the file `.mp3`), with a fixed 5-second tail so reverb and compression ringouts decay naturally.

Dusk Studio detaches from the realtime audio device and renders the project offline as fast as the CPU allows. When the bounce completes, the audio device is automatically re-attached. The stereo file carries the master mix whichever output pair you use for monitoring.

Finish your take before starting a bounce, mixdown, stem bounce, master export or freeze. An offline render requested during a take reports "Stop recording before rendering." A realtime bounce reports "Stop the transport before a realtime bounce" while the transport is running. Recording continues until you stop it.

**Render quality** in the **Audio** tab under **Settings → Settings...** controls offline processing. **High (4× oversampling)** keeps the existing quality; **Match playback (faster)** uses the current **Effect Oversampling** setting, including for track freeze. It reduces oversampling work at 1× or 2× rather than changing playback speed. At 4× the two choices are equivalent.

A render writes to a temporary file beside its target and replaces the target only once it is complete. Cancel it, quit during it or run out of disk space, and the file it was to replace is exactly as it was. The files of a stem bounce are replaced together, when every stem is complete. A freeze writes a new file, and deletes it if the freeze does not finish.

A render that cannot write one of its files, such as a read-only `mixdown.wav`, stops there, and its dialog reads "Could not write [file]: [reason]". A render replaces only the files you agreed to, and **Mixdown** the `mixdown.wav` that was there when it started, so it also stops for a file that has appeared or changed since, or that another program has put another file in place of, even one of the same length and time (on Windows, a FAT or exFAT drive cannot tell those two apart), for a name that has become a link to a file that is not there or to the mix a master is rendered from, and for a stem whose name leads to the same file as another stem's. It never replaces an audio file that a track of the session plays, such as a take in the **audio** folder. One that finishes but cannot take a file's place, because another program changed that file or took its name while the render ran, reads "Could not replace [file]: [reason]" and leaves every file as it was.

If Dusk Studio crashes or is killed during a render, the temporary file stays beside the target, in a folder whose name starts with `.dusk-render-`. You can delete that folder.

If a soundfont is still loading, a bounce, mixdown, stem bounce, master export or freeze cannot start: "Wait for soundfont loading to finish, then render again." A plugin that is still loading holds them up the same way, with "Wait for plug-in loading to finish, then render again." Wait for it to finish loading and retry; existing output files stay untouched. Soundfonts load only while an audio device is open, so with none open the refusal reads "Soundfonts cannot finish loading with no audio device open. Open Settings → Audio and select a device, then render again."

A sample that cannot be read, such as one on a drive that has been unplugged since its instrument loaded, stops a render that plays it, and the earlier file stays as it was: "A sample of the soundfont on track [N] could not be read. Check that the drive holding its files is connected, choose Reload in the soundfont's editor, then render again." So does a note that needs a file its soundfont was loaded without, unless you agreed to render without it; see *Soundfont files missing* in *Messages*. A take whose file is gone, or stops reading part way, stops a render that plays it too: "An audio file on track [N] could not be read. Check that the drive holding its files is connected, then render again." To render without that track, mute it. A region that reaches past the end of its file, because it was drawn out or the file has become shorter since, plays silence there and does not stop a render. A track that plays only through muted buses and muted aux returns does not stop a mix either; it does stop a stem bounce, which gives it a stem of its own. A muted track still stops the render when it keys a compressor that is on, on a bus or track that is heard. A freeze stops only for the track it prints and, while that track's compressor is on, the tracks that key it.

A plugin that drops out while a render plays through it stops the render too, and the earlier file stays as it was: "The plug-in on track [N] stopped during the render. Load it again, or bypass or remove it to render without it.", or "on aux [N]". A plugin drops out when it crashes in the OOP sandbox, when it refuses the render's sample rate or block size, when it reports an error for audio or notes it was given or while it is still sounding and, in a realtime bounce, when it is auto-bypassed. The same tracks count as for a sample that cannot be read; in anything but a freeze, so does an aux return once something is sent to it or its plugin sounds by itself, up to the end of its tail. Turning a track or a return all the way down does not take it out of the mix; mute it for that. A plugin that was offline or auto-bypassed before the render began does not stop it: the file has the track as you were hearing it, without the plugin.

An offline render and a freeze start an **LV2-Native** plugin again, and it reads its files again. If one has gone since, such as an impulse response on a drive that has been unplugged, the render stops in the same way and the earlier file stays: "The plug-in on track [N] could not find every file it uses. Put the files back and open the session again, or render again to go without them.", or "on aux [N]". The **Missing plug-in files** alert names the files. For files stored with the session it includes any subfolders, so you can distinguish two samples with the same name. A plugin that already lacked them when the render began does not stop it.

While a bounce, mixdown, stem bounce, master export or freeze is rendering, **Save** and **Save As…** do nothing but put "Session not saved: finish or cancel the render first" in the status bar, since saving pauses the audio engine the render is using. While a DP-24/32 import runs they do the same with "Session not saved: finish or cancel the DP import first", since the import writes into the session's audio folder as it was when the import started. **Clean out unreferenced files...** waits for both as well, with "Nothing cleaned out: finish or cancel the render first" or "Nothing cleaned out: finish or cancel the DP import first".

A render starts with no note sounding and every controller at rest, as after **Stop**: a key or pedal you hold on a MIDI keyboard as it begins, a key held in the piano roll, a note that still rings or a wheel you moved since leaves nothing in the file. The articulation you last chose with a soundfont's keyswitch stays chosen, so the file has the one you were hearing. Effects play on through the start of a realtime bounce, so an echo or reverb that still rings then is in the file; let it end first.

One render runs at a time, and it plays the session, so nothing else may move the playhead or change the song under it. Until it ends, **Mixdown**, **Bounce…** and **Bounce stems…** answer with "Mixdown not started: finish or cancel the render first", "Bounce not started: …" or "Stem bounce not started: …", and **Undo** and **Redo** with "Nothing undone: …" or "Nothing redone: …". The transport shortcuts, the mastering player's buttons, the stage buttons, and Play, Stop, Record and locate from a control surface or a MIDI binding do nothing; **F11** still works. Should playback be stopped or moved all the same, an offline render fails with "Playback was stopped or moved during the render", and a realtime bounce that is stopped fails with "Transport stopped during the realtime bounce" or, when the audio device changed, "Audio device changed during the realtime bounce". The earlier file stays as it was.

When **Mixdown**, **Bounce…** or **Bounce stems…** writes over the file loaded as the mix on the **MASTERING** stage, the stage lets go of the mix while the render runs and loads it again when you close the render: the new file, or the one it left in place if it was cancelled or failed. A render that cannot start, such as a realtime bounce asked for while the transport is rolling, leaves the mix loaded where it was.

Quitting while a bounce, mixdown, master export or freeze is rendering cancels the render, just as **Cancel** does, so no file is written or replaced. Dusk Studio waits for the render to stop and the audio device to come back, then quits, asking first if the session has unsaved changes. Cancelling that question leaves Dusk Studio open, but the render stays cancelled.

The File menu has three bounce commands:

- **Bounce…** — render the full master mix to a WAV you choose.
- **Mixdown** — one-shot render to `mixdown.wav` in the session folder. It replaces the file of that name without asking. Click **Close** in the completion dialog to switch to the MASTERING stage with that file loaded.
- **Bounce stems…** — render every stem in a single offline pass: one WAV per track with content (named `<base>_<NN>_<track>.wav`), plus one per bus group any of those tracks route into (`<base>_bus<N>_<name>.wav`) and one per aux lane they send to (`<base>_aux<N>_<name>.wav`). The file browser opens in a `stems/` subfolder of the session so a full set doesn't crowd the session root; pick any other location if you prefer. Warns before overwriting any existing stem files, and asks again if a track armed or renamed from a control surface in the meantime would add another one.

  A track stem is that track's post-fader output — its full processed signal, without master-strip processing — so the whole set is mutually sample-aligned and track + bus + aux stems together reconstruct the pre-master mix. A track routed to a bus appears both as its own stem and (processed) inside the bus stem; re-import one or the other, not both. Mute and solo print as heard, so a muted track writes a silent stem.

If a session uses **hardware inserts**, an offline render cannot run the external loop (it is detached from the audio interface), so those inserts would print dry. Bounce and stem flows therefore ask whether to run a **realtime bounce** instead: the session plays once through the interface at normal speed and the capture streams to disk, printing the hardware exactly as you hear it (minus the monitoring click, which never prints). Realtime bounces are always WAV, render at the device sample rate, and need the transport stopped to start. They run from any stage; started from **MASTERING**, one stops the mix that plays there and you hear the session instead. If the audio device or its buffer size changes before one ends, it stops with "Audio device changed during the realtime bounce" and leaves the earlier file as it was. Choosing **Offline** keeps the fast render with the dry-insert warning. Because the transport genuinely rolls, MIDI Clock / MTC keep transmitting during a realtime bounce — chase-synced external gear starts with it, which is exactly what you want when that gear is part of the sound.

The metronome never prints in any bounce: it is a monitoring aid, mixed in after the point every render captures.

## Bouncing the master vs the mastering chain

- **Bounce master mix**: captures the post-master-fader stereo output of the live mix (channels → buses → master → output).
- **Bounce mastering chain**: from the MASTERING stage, **Export master…** captures the post-limiter output of the mastering chain on the loaded source file.

## Where bounces go

If you open another session while choosing a destination for **Bounce…** or **Bounce stems…**, the old browser cannot start a render. Start the bounce again from the new session.

By default, bounces are written to the session folder itself (the same directory that holds `session.json`). The bounce dialog opens a file browser there so you can rename or redirect each export; **New folder…** in its bottom-left corner creates a subfolder and jumps into it, handy for keeping stem sets together. **Save** never writes a file named after a folder: typing the name of an existing folder and pressing **Save** opens that folder so you can name the file inside it, and **Save** with the name box empty does nothing. The Export master and Save MIDI bindings preset browsers work the same way. All three ask before replacing a file that is already there, and they check the name the file is really written under, so typing `mix` asks about `mix.wav`, and a realtime bounce named `.mp3` asks about the `.wav` it writes. The mastering stage's **Load latest mixdown** button loads `mixdown.wav` from the session folder, or `bounce.wav` if there is no mixdown; a bounce saved under any other name opens with **Load mix…** instead.

\newpage

# Keyboard reference

Shortcuts use **Cmd** on macOS and **Ctrl** on Linux and Windows unless noted.

## File

| Shortcut        | Action               |
| --------------- | -------------------- |
| **Cmd+N**       | New session…         |
| **Cmd+O**       | Open session…        |
| **Cmd+S**       | Save session         |
| **Cmd+Shift+S** | Save As…             |
| **Cmd+I**       | Import Audio or MIDI… |
| **Cmd+B**       | Bounce…              |
| **Cmd+Q**       | Quit                 |

## Edit

| Shortcut                    | Action                                 |
| --------------------------- | -------------------------------------- |
| **Cmd+Z**                   | Undo                                   |
| **Cmd+Shift+Z** / **Cmd+Y** | Redo                                   |
| **Cmd+C**                   | Copy selected region                   |
| **Cmd+X**                   | Cut selected region                    |
| **Cmd+V**                   | Paste at playhead                      |
| **Cmd+D**                   | Duplicate selected region              |
| **Delete** / **Backspace**  | Delete selected region                 |
| **Cmd+E**                   | Split selected region at playhead      |
| **Cmd+←**                   | Nudge selected region one beat earlier |
| **Cmd+→**                   | Nudge selected region one beat later   |
| **Cmd+Shift+←**             | Nudge by one bar (earlier)             |
| **Cmd+Shift+→**             | Nudge by one bar (later)               |
| **Alt+T**                   | Next take on the selected MIDI region, or the one the piano roll shows |
| **Alt+Shift+T**             | Previous take on the selected MIDI region, or the one the piano roll shows |

## Transport

| Shortcut    | Action                        |
| ----------- | ----------------------------- |
| **Space**   | Play / Stop                   |
| **R**       | Record (requires armed track) |
| **Home**    | Seek to start                 |
| **.**       | Stop and seek to start        |
| **L**       | Toggle loop                   |
| **P**       | Toggle punch                  |
| **C**       | Toggle metronome              |
| **M**       | Drop marker at playhead       |
| **[**       | Set loop start at playhead; arms loop once in is before out |
| **]**       | Set loop end at playhead; arms loop once in is before out |
| **Shift+[** | Set punch in at playhead; arms punch once in is before out |
| **Shift+]** | Set punch out at playhead; arms punch once in is before out |
| **K**       | Toggle virtual MIDI keyboard  |
| **Shift+←/→** | Previous / next marker (Rewind / Forward tap) |
| **B**       | Tap tempo                     |
| **Shift+C** | Toggle count-in               |
| **F**       | Toggle time / bars display    |
| **Shift+M** | Time signature menu           |
| **U**       | Tuner (selected track)        |

## Tracks

| Shortcut | Action                        |
| -------- | ----------------------------- |
| **A**    | Toggle ARM on selected tracks  |
| **S**    | Toggle SOLO on selected tracks |
| **X**    | Toggle MUTE on selected tracks |

## Stages & banks

| Shortcut             | Action                                  |
| -------------------- | --------------------------------------- |
| **Cmd+1 … Cmd+4**    | Recording / Mixing / Mastering / Aux    |
| **1 … 8**            | Select strip page 1 to 8 (bank selector) |

## Timeline

| Shortcut              | Action                            |
| --------------------- | --------------------------------- |
| **T**                 | Show / hide timeline (tape strip) |
| **=** / **+**         | Zoom in                           |
| **−**                 | Zoom out                          |
| **0**                 | Zoom fit                          |
| **Cmd+wheel**         | Zoom around cursor |
| **Wheel** / **Shift+wheel** | Scroll rows when they overflow; otherwise scroll horizontally when zoomed in |

## Region editor

| Shortcut              | Action                                             |
| --------------------- | -------------------------------------------------- |
| **Cmd+E**             | Split at edit cursor                               |
| **G** / **R** / **C** | Grab (move / select) / Range / Cut edit mode. **G** also works in the piano roll |
| **Cmd+]** / **Cmd+[** | Next / previous region                             |
| **←** / **→**         | Nudge the selected regions one beat (**Shift** = one bar) |
| **Cmd+←** / **Cmd+→** | Scroll the view a quarter of its width             |
| **Home** / **End**    | Scroll to the start / end                          |
| **[** / **]**         | Set the loop in / out point at the edit cursor (**Shift** = punch in / out) |
| **F** / **Shift+F**   | Fade in / fade out over the selected range         |
| **Delete**            | Delete the selected regions, or the selected range |
| **Cmd+C** / **Cmd+X** / **Cmd+V** | Copy / cut the selected range, or the focused region; paste onto this track at the edit cursor |
| **=** / **−** / **0** | Zoom in / zoom out / zoom fit                      |
| **Down** / **Up**     | Put the take in the lane below / above on the focused region, or on the selected range |
| **T**                 | Solo the take under the pointer, or the focused region's; again to stop |
| **Esc**               | Close modal                                        |

## Piano roll

The piano roll handles its editing keys before the window's other shortcuts; the table below lists them.

| Shortcut                          | Action                                                       |
| --------------------------------- | ------------------------------------------------------------ |
| **↑** / **↓**                     | Transpose selected notes ±1 semitone                         |
| **Shift+↑** / **Shift+↓**         | Transpose selected notes ±1 octave                           |
| **←** / **→**                     | Nudge selected notes ±1 grid step                            |
| **Shift+←** / **Shift+→**         | Nudge selected notes ±1 beat                                 |
| **Q**                             | Quantize popup                                               |
| **S**                             | Scale picker popup                                           |
| **V**                             | Velocity popup (set / humanise)                              |
| **G** / **D**                     | Grab (move / select) or Draw (note entry) edit mode          |
| **Shift+G**                       | Glue selected contiguous notes of the same pitch and channel |
| **L**                             | Cycle active CC controller in CC lane (1 / 7 / 11 / 64 / 74) |
| **C**                             | Cycle colour mode (Pitch / Velocity / Channel)               |
| **Cmd+A**                         | Select all notes in region                                   |
| **Cmd+C** / **Cmd+X** / **Cmd+V** | Copy / cut / paste selected notes                            |
| **Cmd+D**                         | Duplicate selected notes                                     |
| **Cmd+Z**                         | Undo last note edit                                          |
| **Cmd+←** / **Cmd+→**             | Pan the view horizontally                                    |
| **Home** / **End**                | Jump view to region start / end                              |
| **Cmd+]** / **Cmd+[**             | Next / previous MIDI region                                  |
| **[** / **]**                     | Set the loop in / out point at the edit cursor (**Shift** = punch in / out) |
| **Esc**                           | Close a popup first; otherwise clear the selection, then close the roll |

## Notepad

The notepad takes every keypress while it is open, so no transport shortcut
fires as you type.

| Shortcut                             | Action                                               |
| ------------------------------------ | ---------------------------------------------------- |
| **Cmd+B**                            | Bold the selection, or the typing style at the caret |
| **Cmd+I**                            | Italicise the selection, or the typing style         |
| **Cmd+K**                            | Open a chord slot above the word at the caret        |
| **Cmd+Shift+K**                      | Repeat the preceding chord at the caret              |
| **Cmd+Z**                            | Undo                                                 |
| **Cmd+Y** / **Cmd+Shift+Z**          | Redo                                                 |
| **Cmd+A**                            | Select all                                           |
| **Cmd+C** / **Cmd+X** / **Cmd+V**    | Copy / cut / paste                                   |
| **Cmd+click**                        | Open an `http`, `https`, or `mailto` link            |
| **Ctrl+←** / **Ctrl+→**              | Move by word                                         |
| **Ctrl+Backspace** / **Ctrl+Delete** | Delete the word before / after the caret             |
| **Home** / **End**                   | Start / end of the wrapped row                       |
| **Cmd+Home** / **Cmd+End**           | Start / end of the chart                             |
| **Page Up** / **Page Down**          | Move a page up / down                                |
| **Tab**                              | Insert a tab — the chart owns the key, so it never moves focus |

The two word rows are the exception to the chapter's Cmd/Ctrl convention: word
motion and word delete are **Ctrl** or **Option** on every platform, macOS
included. Cmd moves and deletes one character there.

An open chord slot takes the keys instead:

| Shortcut      | Action                                          |
| ------------- | ----------------------------------------------- |
| **Enter**     | Commit the chord, or the highlighted completion |
| **Esc**       | Cancel the slot                                 |
| **↑** / **↓** | Move through the completions                    |
| **Tab**       | Accept the highlighted completion               |

## Window

| Shortcut       | Action                          |
| -------------- | ------------------------------- |
| **F11**        | Toggle fullscreen               |
| **Cmd+\\**     | Show / hide the tape strip (TIMELINE) |
| **Esc**        | Close current modal             |

## Menus

A right-click menu or a menu-bar menu takes these keys while it is open. The keys every menu lets through, listed under the notes below, still reach the window.

| Shortcut         | Action                                          |
| ---------------- | ----------------------------------------------- |
| **Up / Down**    | Move through the menu's rows                    |
| **Return**       | Pick the highlighted row, or open its submenu   |
| **Right**        | Open the highlighted submenu                    |
| **Left**         | Close the submenu, back to the menu it came from |
| **Esc**          | Close the submenu, or the menu                  |

A click outside a menu closes it. With a submenu open, the click closes the submenu and leaves its menu up.

## Alerts

An alert or a confirmation takes these keys while it is up. The keys every dialog lets through, listed under the notes below, still reach the window unless the alert decides what happens to your session.

| Shortcut              | Action                                                                          |
| --------------------- | ------------------------------------------------------------------------------- |
| **Return**            | Press the button **Tab** moved to; otherwise **OK**, or the action on the right |
| **Tab / Shift+Tab**   | Move between the buttons                                                        |
| **Esc**               | Press the leftmost button, **OK** or **Cancel**                                 |

A click outside the alert does what **Esc** does. An alert that asks you to choose between several actions, such as the unsaved-changes prompt, and a confirmation of something that cannot be undone, such as replacing a file, take neither **Esc** nor a click outside, and **Return** presses only a button **Tab** has moved to. A text prompt, such as a rename, opens with its text selected, so typing replaces it. Every key types into it, **Space** included, and **Cmd+C**, **Cmd+X** and **Cmd+V** copy, cut and paste. **Return** accepts what you typed, with any spaces at either end removed, and **Esc** cancels.

## Notes on shortcut design

- Shortcuts that would conflict with a focused text field always defer to the text field. You can edit a track label or type into the BPM spinner without accidentally arming a track or starting playback. An open dropdown keeps its navigation keys too: Home and End highlight its first and last choices, and Enter selects the highlighted choice. Audio settings dropdowns also keep session shortcuts until the dropdown closes.
- **M** drops a marker at the playhead, not mute; per-track mute is **X** to avoid the clash with the marker action.
- Plain **B** taps tempo; **Cmd+B** triggers Bounce (Logic convention).
- While a prompt that decides what happens to your session is up, no shortcut works: the unsaved-changes prompt when you quit, open or start another session, **Recover from autosave?**, **Session won't open**, **Session needs a newer Dusk Studio**, and the Startup dialog, which decides which session there is to work on. **Space** and **R** do nothing until you answer it. A control surface or a MIDI binding can still start a take behind it, and so can **R** in the Save As browser that **Save** opens for a session you have never saved; **Save** stops that take first and saves it with the session. **Escape** still does whatever that prompt allows.
- Every other dialog, menu and popup lets through only these keys: **Space**, **R**, **Home**, **.**, **L**, **P**, **[**, **]**, **Shift+[**, **Shift+]** and **F11**, then **Cmd+Z**, **Cmd+Shift+Z** and **Cmd+Y** (Undo and Redo), **Cmd+S** (Save), **Cmd+Shift+S** (Save As) and **Cmd+Q** (Quit). So do the EQ, aux and plug-in editors that open over the window, Utility's knob panel, **Audio settings** and the tuner, whether you last clicked in them or not; **U** or **Esc** closes the tuner. A browser or prompt that Save, Save As or Quit brings up closes Utility's knob panel and Audio settings first, so it is not hidden behind them, and one that comes up over a file browser, such as the quit prompt **Cmd+Q** raises there, opens above it. A dialog keeps every other key to itself, even after a click on the dimmed window behind it: **M**, **C** or **T** typed into a file browser or the import target picker does nothing behind it, and **Tab** moves only between its own controls. In a file browser **Cmd+S** and **Cmd+Shift+S** do nothing either: answer the browser first. The Import browser's **file:** box lists the files you have picked and takes no typing, the transport keys included; to go to another folder, type it into the path box at the top and press Enter.
- A few windows keep rules of their own. The audio region editor and the notepad give theirs with them. The piano roll takes the keys it uses and leaves every other shortcut working, so **K** still opens the virtual keyboard for step entry. The virtual keyboard plays a note on every letter and digit in its layout, with or without **Cmd**, so while it is up **Cmd+Z**, **Cmd+S**, **Cmd+Q** and **Cmd+B** play notes instead of acting on the session; of the keys outside its layout it lets through only the transport keys above, and **K** or **Esc** closes it. Opened over the piano roll, on Linux and macOS it still keeps the keys in its layout, and the piano roll keeps its own editing keys while it has the focus. The SoundFont preset picker filters as you type and lets no shortcut through, Undo, Save and Quit included, until you pick a preset or close it. The editors DuskVerb 2, Tape Echo 2, Tape Machine 2 and Sunset open, and Multi-Comp 2's compressor editors, leave every shortcut working while they are open. The virtual keyboard (**K**), the tuner (**U**) and dialogs close these editors before opening. Menus leave the editor on screen. A click on the editor dismisses the menu. One open over the console also closes when the stage changes, and so does the piano roll, which leaves **Cmd+1** to **4** working. An editor drawn inside an aux lane steps aside while the tuner is up and comes back when it closes.

\newpage

# Tips and recipes

## A clean vocal chain

1. **HPF** at 80–100 Hz to remove low-frequency rumble.
2. **EQ**: a 2–4 dB cut at the muddy frequency (usually 200–400 Hz) and a 1–2 dB shelf boost above 8 kHz for air.
3. **Compressor → Opto** with the peak reduction around 40, and **MAK** raised until the level matches the bypassed sound. Should pull 3–5 dB on peaks.
4. **Aux 1** send (post-fader) at −12 dB to a reverb on the aux lane.
5. **Aux 2** send (post-fader) at −18 dB to a delay on the aux lane.

## Glued drums on a bus

1. Route every drum channel to **Bus 1** (right-click → bus assigns).
2. On Bus 1, enable the bus compressor: **4:1 ratio**, **10ms attack**, release at **Auto**. Set the threshold to pull 2–3 dB on the loudest hits.
3. Boost the bus EQ's **HF** band 1–2 dB at 8 kHz to bring out the cymbals.

## Mastering for streaming

1. Switch to the **MASTERING** stage and **Load latest mixdown**.
2. Switch on **MASTERING EQ**, **MULTIBAND COMP** and **LIMITER** from the lights in their headers.
3. On the EQ, a 1–2 dB shelf boost at 10 kHz and a 0.5–1 dB cut at 250 Hz is a safe starting point.
4. On the multiband compressor, aim for 0.5–1 dB of reduction on peaks in each band. Slow attack (30 ms), slow release (250 ms), 2:1.
5. Start with the limiter ceiling at **−1.0 dB**. Pull the **Threshold** handle down until the integrated LUFS reads −14 (Spotify and YouTube) or −16 (Apple Music), but stop as soon as the limiter is regularly pulling more than 2 dB. Check the measured true peak against your target.
6. Use the **loudness target** picker to colour-code the readouts and confirm you're within target.

## Headphone cue mix for tracking

Each aux return lane can be sent to its own physical output pair (see the aux lane's **Output** control above), so you can build a discrete cue / monitor mix that is independent of the main mix. Enable the extra outputs in **Audio settings** first.

1. Send each tracking channel **pre-fader** to **Aux 4** (right-click a send knob to flip it pre-fader).
2. Set the **Aux 4** lane's **Output** to a separate physical output pair (the headphone amp). The tap is taken before the return fader and Mute, so riding the main mix doesn't change what the performer hears.
3. Adjust each channel's aux 4 send to balance what the performer hears, independently of what you hear on the main mix.

## Parallel compression on drums

1. Send the drum bus to **Aux 1** at unity, pre-fader.
2. On Aux 1, load a heavy FET-style compressor (or use a plugin) with the ratio at **All buttons in** and a fast attack.
3. Bring the Aux 1 return up underneath the drum bus until the drums punch.

## Splicing a vocal comp from multiple takes

1. Record three or four passes over the same section, or loop-record it. Every pass stays on the track as a take.
2. Click the take count beside the track name to open the audio editor on the take lanes. Press a lane's **S** to hear that take alone.
3. Click the name of the best overall take to put all of it on the track.
4. For each phrase another take sings better, drag across that phrase in its lane. Snap to the beat, or hold **Cmd/Ctrl** to drag from breath to breath.
5. The bright parts of each lane show where every piece came from. Drag again on any lane to change your mind, and use the fade discs to smooth a join.

\newpage

# Troubleshooting

![A plugin slot in the `⚠ <name> (offline)` state after the original plugin couldn't be re-instantiated.](docs/images/ts-02-plugin-offline.png)

## "! <name> (crashed)"

A plugin running in the OOP sandbox has exited. The slot is auto-bypassed and the plugin's state is preserved.

- Right-click the slot and choose **Re-enable plugin (crashed)** to clear the crash. It drops the dead child without starting a new one; to relaunch the plugin with its saved state, save the session and open it again.
- Changes made in the plugin since Dusk Studio last read its state went with the child. Saving then raises **Save failed** for it, before or after Re-enable: **Save anyway** keeps the state read before those changes, and the plugin still counts as unsaved.
- If the plugin keeps crashing on a specific session, try loading it without OOP (launch Dusk Studio without `DUSKSTUDIO_USE_OOP_PLUGINS=1`) to see if the in-process path is more stable.
- Some plugins are not RT-safe and may misbehave; replace with a different plugin if reloading does not help.
- On Windows, start Dusk Studio from a console (or redirect its output to a file) to capture the child's own diagnostics — the sandbox child writes to the console it inherits from Dusk Studio.

## "⚠ <name> (offline)"

The session references a plugin Dusk Studio cannot find on this machine.

- The saved state is preserved — the next session save will round-trip it intact.
- Install the missing plugin (or run a fresh plugin scan if it is already installed) and reload the session. The slot will populate.

## "CLAP editor unavailable"

A CLAP plugin's editor could not be shown, and the panel says which step failed instead of standing empty. The wording after the heading is the reason:

- **the plugin opened no window** (Linux only) - the plugin took the editor area and then put nothing in it. Nothing is wrong with the audio side: bypass the editor and the plugin still processes. Check the terminal output for the `[clap editor]` lines. Try the same plugin's VST3 or LV2 build if it ships one.
- **gui set_parent() failed**, **plugin has no embedded-X11 GUI**, or a similar step name - the plugin refused to hand over its editor. Plugins that only offer a floating window of their own are not embeddable and report this.

On Linux, launching Dusk Studio from a terminal prints the full embed sequence, including the plugin's own window geometry, which is what a bug report about a blank editor needs.

## Auto-bypass

A plugin is using more than 60% (or 85% in OOP mode) of the audio buffer time for four blocks in a row, and has been bypassed for safety.

- Right-click the slot and choose **Re-enable plugin**.
- If it auto-bypasses again, the plugin is too expensive for the current buffer size. Raise the buffer size in the **Audio** tab under **Settings → Settings...**, or use a less expensive plugin.

## Pops, clicks, or glitches

- Raise the audio device's block size in the **Audio** tab under **Settings → Settings...**.
- On Linux, raise the ALSA period count from 2 to 3.
- Reduce the effect oversampling to 1× in the **Audio** tab under **Settings → Settings...**.
- Check that no track is clipping (red bar at the top of the input meter).
- Close other CPU-heavy programs.

## "Ping failed - check level / cables."

The hardware-insert latency ping could not find a correlation peak.

- Confirm the output cable is going to the external gear's input, and the gear's output is going to the input cable.
- Raise the output volume on the hardware insert.
- Raise the input gain on your audio interface.
- Confirm the external gear is powered and not in bypass.

## Session won't open

When `session.json` is missing, cannot be read or does not read as a session, the **Session won't open** alert says why and offers the session's autosave and newest backup when it has them; see *Messages*. Opening either saves it as `session.json` at once if the previous file is absent or a copy can be kept. Otherwise it opens unsaved. Use **Save As** to keep it in another folder. The alert also names the session's `midi/` folder when it has one, where its MIDI is kept as Standard MIDI Files.

- To go back further than the newest backup, open an older one from the session's `backups/` folder with **File → Open…**; see *Backups and recovery*.
- When nothing opens, the session's material is still in its folder: the audio in `audio/` and the MIDI in `midi/tracks/` and `midi/takes/`. Start a new session and import them; *Backups and recovery* says how to put the MIDI back where it played.
- A session that was never saved has no `session.json` and no backups. If it crashed, open its autosave as *Autosave* describes.
- A session saved by a newer Dusk Studio raises **Session needs a newer Dusk Studio** instead. Open it with that version.

## Missing audio files

- If you moved or renamed individual files in the `audio/` folder, the regions that reference them will be silent, and a render that plays one stops. Restore the file names.
- If you moved the session folder to another machine, the relative paths inside `session.json` should still resolve because every reference is relative to the session folder.

## Audio device disconnected mid-session

If your audio interface goes away while Dusk Studio is running — USB cable yanked, OS audio service restart, exclusive-mode plugin from another app stealing the device — the engine detects the loss within a couple of message-loop ticks and:

- Stops the transport (any in-flight recording is committed safely; no take is lost).
- Surfaces a banner: *"The active audio device has disconnected. Open Audio Settings to select a new device."*
- Leaves your session untouched on disk and in memory.

Reconnect the interface (or pick a different device in the **Audio** tab under **Settings → Settings...**), and the engine re-prepares every channel strip and aux at the new sample rate / block size automatically. No restart required.

If the disconnect happened during a take, the WAV that was being written is committed up to the last full audio block. The region is added to your timeline at the take start position — same as if you'd pressed Stop manually. The session save / autosave path is independent of the audio device.

## Audio device changes rate or block size mid-session

On PipeWire, another application or a PipeWire setting (`clock.force-quantum`, `clock.force-rate`) can move the whole graph to another block size or sample rate while Dusk Studio is running. Dusk Studio notices within a few blocks and follows:

- **A larger block size** keeps playing and recording without a gap: the engine takes each longer block in pieces of the size it was set up for. It changes to the new size once all playback and recording, including mastering playback, have stopped. Switching block size takes a moment of silence. Notes played in from a MIDI keyboard and MIDI sent out to other gear keep their timing through the longer blocks. A smaller block size waits the same way.
- **A new sample rate** stops the transport at once and the engine restarts at the new rate. A take in progress is kept up to where it stopped; Dusk Studio stops within a fraction of a second of the change, so the very end of that take was captured at the new rate. The **Sample rate changed** alert says so; see *Messages*.

The ones you chose stay saved for next time. In the **Audio** tab under **Settings → Settings...**, **Sample rate** and **Buffer size** keep showing them, each with the one the engine has adopted beside it, as in **48000 Hz (saved; now running 44100 Hz)**; a pending block size appears there after playback and recording stop. To save the adopted one instead, pick it from the list. To go back, undo whatever forced the change, for instance `pw-metadata -n settings 0 clock.force-rate 0`; Dusk Studio follows the graph back the same way.

## Audio device in use, or won't open at startup

If the interface saved in your settings is held by another application when Dusk Studio launches — PipeWire or the JACK/PipeWire server, an ASIO driver another DAW already opened, a screen recorder, or browser audio holding the device in exclusive mode — Dusk Studio can't open it. Rather than load a silent, dead session, it recovers and tells you what happened:

- On Linux it tries the PipeWire backend, then each ALSA device in turn. PipeWire can still reach an interface that another PipeWire client is using, since they share the graph; but if something holds the raw ALSA device exclusively (a JACK server, or an app talking to the hardware directly), PipeWire is locked out too and the fallback moves on.
- On any platform, the last resort is the default device of every other backend that is present — on Windows that's what carries you off a busy or powered-down ASIO driver onto shared Windows Audio. Shared and exclusive Windows backends can expose the same endpoint name; Dusk Studio still detects the backend change.
- When the backend has nothing else to offer (macOS has CoreAudio alone), Dusk Studio opens its default output without an input, since an input that fails takes the output it was paired with down too.
- If that lands on a **different** working device or backend, you keep working and see *"Your saved audio setup for … could not be opened … Audio has switched to …"*. Your saved setup is **not** changed — it's tried again on the next launch once you free it.
- If nothing opens, you get a clear warning. With no device open the playhead and meters won't move, recording is disabled, and plugin and soundfont loading is refused — the channel strips take their sample rate and block size from the running device, so there is nothing to prepare an insert against until one opens. The timeline and the piano roll still show and edit the session, timed at the rate the device last ran at; with none since launch, at the rate the session was saved at (48 kHz for a new one). Files you import are converted to that rate, and a Mackie surface's timecode counts at it.

Click **Open Audio Settings** in the warning to go directly to the **Audio** tab. If you chose **Continue**, you can reach the same tab under **Settings → Settings...**. Free the device in the other app (or run `pactl suspend-sink <sink-name> 1` to release a PipeWire/PulseAudio hold), then select it again. Your saved setup returns automatically next launch once it's free.

# Accessibility

Dusk Studio targets functional accessibility for screen reader users. The 24-channel strip is dense; the goal is for a screen reader to identify each control's role and read its current value without the user having to guess.

## Current support

- Channel faders, pan, HPF/LPF, mute, solo, record arm, input monitor, insert slots and aux sends have track-specific accessible names. Several continuous controls report formatted values such as `-4.2 dB`, `L42`, `OFF` and `4:1`. Channel faders report `-INF dB` throughout the hard-mute range, at or below −90 dB. An aux send turned fully down reports `OFF`, and its text-value action accepts `OFF` or a level in dB. A screen reader's text-value action can send `-INF` or `-INF dB` to set the fader to its muted minimum; the fader has no editable text box.
- Aux return faders, aux mute buttons and aux plugin slots have lane-specific names. Transport buttons are named Play, Stop, Record, Rewind and Fast forward. Standard sliders and buttons expose their tooltip text as accessible help.
- The popup menu exposes its active option and an activation action. Keyboard navigation updates the active-option announcement; this is not a separately navigable accessible item for every painted row.
- macOS and Windows have platform accessibility support for the existing component controls. The native panels, among them the console and the AUX stage's return strip and Sources panel, publish their controls to the platform's accessibility API through AccessKit in builds made with it. Coverage and focus behavior still need hands-on screen-reader verification.
- In the console, screen readers can adjust the **Console horizontal scrollbar** when the console is wider than the view.
- The channel EQ offers actions to open its editor, toggle its graph or compact controls, and open its menu. A focus request can move among channel, bus and master controls.
- On Linux with AccessKit, screen readers can read the selected **Target** in **MASTERING** and open its menu. In compact mode, **Mastering module** reports the selected module.
- On Linux, the native panels reach AT-SPI screen readers such as Orca through the same bridge. The remaining component controls do not, so the Linux application is not yet accessible as a whole.

## What's still rough

- Naming and formatted-value coverage is incomplete, particularly in the EQ editors, bus and master strips. Modal keyboard focus handling does not guarantee that a screen reader is confined to the active dialog or returns to the expected control after dismissal.
- In the **Recording** and **Mixing** stages, **Left / Right arrows** move a gold focus ring across the 24 channel strips, automatically flipping the visible page as you cross a boundary. The focused strip is the target for the **A / S / X** (arm / solo / mute) shortcuts, so you can walk the mixer and toggle states without the mouse. (Clicking a strip, or a track's name in the tape strip, moves the ring too.)
- Region drag-and-drop on the timeline relies on mouse gestures. Region edit actions (split, trim, fade, gain) are all available via the keyboard reference; the drag-to-move case is the gap.
- Plugin editors provide their own accessibility support; coverage varies by vendor and plugin format.

## Filing issues

If a control has the wrong title, an unreadable value, or doesn't surface to your screen reader at all, please [file an issue on GitHub](https://github.com/dusk-audio/dusk-studio/issues) with your OS + screen reader version. Accessibility regressions are treated as bugs, not feature requests.

\newpage

# Messages

A dictionary of every alert, confirmation, and inline status banner Dusk Studio can show. Use this chapter as a reference when a dialog you don't recognise appears, or when you want to know exactly what each button does. When there is more than one alert to read, each waits until you close the one before it. An alert that only says why a window or panel could not open is not listed.

The format for each entry:

- **Title** — the dialog's title bar text.
- **When** — what action or condition triggers it.
- **Text** — the verbatim message body. Bracketed `[fields]` are filled in at runtime.
- **Buttons** — the user options. The leftmost button is the default for Esc / click-outside.
- **Action** — what to do next.

## Recording

### Cannot record

- **When**: You press **Record** when there is nothing to record or nowhere to record it: no track is armed, no audio device is open, or the loop is too short or lies outside the punch range. Also when the audio device changed as the take was about to start.
- **Text**: "No track is armed. Click ARM on the strip you want to record into, then press Record again.", "No audio device is open. Open Settings → Audio and select a device before recording.", "Loop recording could not start. The loop must be at least 128 samples long.", "Loop recording could not start. The punch range must overlap the active loop." or "Recording could not start because the audio device changed. Check Audio Settings, then press Record again."
- **Buttons**: OK.
- **Action**: Do what the text asks, then press **Record** again. Nothing was recorded.

### Recording setup failed

- **When**: One or more armed tracks couldn't start recording (disk full, write permission missing, corrupted audio folder).
- **Text**: "These armed tracks could not start recording: Tracks [list]. Common causes: disk full, missing write permission on the session's audio folder, or a corrupted audio directory. The other armed tracks are recording normally; the listed tracks are NOT capturing audio. Stop the transport and check the session folder before continuing." When none of the armed tracks could start, it ends "Nothing is being recorded. Check the session folder, then press Record again." instead.
- **Buttons**: OK.
- **Action**: Stop the transport if it is recording. Free disk space, fix permissions, or repair the audio folder, then press Record again.

### Recording errors

- **When**: A take finishes, but at least one track had a write error or MIDI overflow mid-take.
- **Text**: "The last take captured with errors. Listed tracks may be partial or missing audio / MIDI data:" and then one line per problem, "Track [n] - [what went wrong] ([count])", where what went wrong is "WAV write failed (disk full / I/O error)", "take discarded (recording offset exceeds its length)", "loop passes not recorded (past 1,024 in one take)" or "MIDI events dropped (capture buffer full)". When a WAV write failed the alert ends "Check the session's audio folder for free space and the session log for I/O details before continuing."
- **Buttons**: OK.
- **Action**: After a failed WAV write, check disk space and the session log. The partial take is kept as a take on its track, with every earlier take (in a loop take, a pass that hit the failed write is dropped and the other passes are kept), so you can choose what plays in the audio editor's take lanes and re-record the bad parts. A track listed with "loop passes not recorded (past 1,024 in one take)" kept its first 1,024 passes and left the rest out. A take discarded for the recording offset would have landed entirely before the start of the timeline; see **Recording offset** under *Configuring audio*. Dropped MIDI events are missing from that take's MIDI region; record the part again if they matter.

## Session

### Recover from autosave?

- **When**: App startup finds an autosave file newer than `session.json`, meaning Dusk Studio probably crashed. A `session.json` from a newer Dusk Studio raises **Session needs a newer Dusk Studio** instead.
- **Text**: "An autosave file is newer than the saved session at [path]. Autosave: [time]. Saved: [time]. Dusk Studio probably exited unexpectedly. Recover the newer autosave, or load the saved session and discard it?"
- **Buttons**: **Recover autosave** / **Load saved session** / **Cancel**.
- **Action**: Recover unless you remember explicitly discarding work since the last save. If you change the current session while this prompt is open, Dusk Studio asks about saving those changes before switching to another folder. When reopening the current folder, it keeps the session open and pauses autosave so you can use **Save As…** to keep both versions.

### Session won't open

- **When**: A session you open, from **File → Open…**, **File → Recent Sessions**, the Startup dialog, the command line or your file manager, cannot be loaded: its `session.json` is not there, cannot be read, does not read as a session, or is from an older Dusk Studio and could not be brought up to date. It also comes up when an autosave or backup you chose, in this alert or in **Recover from autosave?**, does not open.
- **Text**: "Dusk Studio could not open this session file: [path]. [reason]" where the reason is "The file is not there.", "The file could not be read. Check that you have permission to read it.", "The file is damaged and does not read as a session." or "The file is from an older Dusk Studio and could not be brought up to date." When there is something to open instead it goes on "You can open one of these instead:" with "The autosave, from [time]" and "The newest backup, from [time]" ("The next older backup, from [time]" once a backup has failed to open; ", from [time]" is left out when the time cannot be read), then "Opening one saves it as session.json at once.", or "Opening one does not save it yet, because no copy of the session.json it would replace can be kept." when that file cannot be read or `backups/` cannot take a copy, "Opening the backup discards the autosave." when the session folder has an autosave and a backup is offered, and, when the file that would not open can be read and is one of the session's backups or a `session.json` of which a copy can be kept, "The file that would not open is kept in backups/." With nothing to offer it says "There is no autosave or backup to open instead." When the session has a `midi/` folder it ends "The session's MIDI is also kept as Standard MIDI Files in: [folder]." Times are your local time.
- **Buttons**: **Open Autosave** (when the session folder has an autosave that has not failed to open) / **Open Newest Backup** (when it has a backup; **Open Older Backup** once a backup has failed to open) / **Cancel**. **OK** when there is nothing to offer.
- **Action**: **Open Newest Backup** goes back to your last save and discards the autosave, as **Load saved session** does in **Recover from autosave?**; **Open Autosave** goes back to the edits since your last save that the autosave caught. If a controller starts a take or you edit the current session while the alert is open, Dusk Studio stops any recording and asks about saving the new work before switching. **Cancel** at that question keeps you in the current session. If you made changes while reopening the current folder and it has an autosave, Dusk Studio stays in the current session and pauses autosave instead. Use **Save As…** to keep both versions. Otherwise Dusk Studio opens the recovery file you choose and tries to save it as `session.json`. If it cannot read or keep a copy of the previous file, see **Save failed** below. If it does not open either, this alert comes back for it, and never offers a file that has already failed since you opened the session: once the autosave has failed it is not offered again, and once a backup has failed the only backup offered is the newest one older than every backup that has failed, with **Open Older Backup**. A backup holding the same bytes as the file that would not open is passed over too. **Cancel** or **OK** leaves the session you had open as it was, and the Startup dialog comes back if you opened from it. While the alert is up no keyboard shortcut works and no other session opens. When nothing opens, see *Session won't open* under *Troubleshooting*.

### Session needs a newer Dusk Studio

- **When**: The `session.json` you open was saved by a newer version of Dusk Studio, in a session format this version does not read. Also when you open an autosave or a backup from the folder of such a session, whatever its own format.
- **Text**: "This session was saved by a newer version of Dusk Studio: [path]. It is in session format [file format], and this version reads formats up to [supported format]. Upgrade Dusk Studio to open it. Nothing was changed."
- **Buttons**: OK.
- **Action**: Open the session with the newer Dusk Studio. The alert offers no backup or autosave: opening an older state here would roll the session back, and the next save would replace the newer file. To go back to an older state on purpose, move the newer `session.json` out of the folder first. The session you had open stays as it was.

### Save changes before quitting?

- **When**: You quit with unsaved changes. Quitting stops the transport before it checks, so a take still recording is committed and counts as unsaved even if you saved just before it started. A bounce, mixdown, master export or freeze still rendering is cancelled first, as its **Cancel** button would, and the prompt waits until it has stopped. Logging out, shutting the machine down, or stopping the app from a terminal counts as quitting: the prompt appears then too, and the session waits on your answer.
- **Text**: "Your session has unsaved changes since the last manual save. If you don't save, those changes are discarded."
- **Buttons**: **Save** / **Don't Save** / **Cancel**.
- **Action**: Save unless you specifically want to discard. **Save** stops a take that a control surface or a MIDI binding started while the prompt was up, or that started in the Save As browser, and saves it with the session. If the save does not complete, because you cancel the Save As browser that a never-saved session opens, pick a folder that already holds another session, or the write fails, Dusk Studio stays open as it was, with audio running and autosave on, and you can carry on or quit again. **Cancel** keeps Dusk Studio open with the transport stopped and any take the quit committed in place, so save it if you want to keep it.

### Save failed

- **When**: `session.json` couldn't be written (disk full, permission denied, folder moved out from under the app), a plugin could not return its current state, the session's `state/` folder is a link to another session's, where an LV2 plugin would store its files, or an autosave or backup you opened would replace a `session.json` of which no copy could be kept in `backups/`. A session of which only an autosave or backups are left counts as another session too.
- **Text**: "Dusk Studio could not write the session file: [path]. Common causes: disk full, missing write permission, or the parent folder was moved since the session was opened. The session is unchanged in memory; try Save As to a different location."
- **Plugin capture text**: "Dusk Studio could not capture plug-in state:" followed by one "[Track n or Aux n slot m] - [plugin]: [reason]" line per failing plugin, then "Save anyway saves the session with the last saved state of each plug-in listed, so any changes made in it since are lost. Cancel saves nothing, and the session's files and saved plug-in state stay as they are."
- **Opened autosave or backup text**: "The autosave or backup you opened is not saved as session.json yet. A copy of the session.json it would replace has to be kept first, and none could be made in: [folder]. Check that you can read session.json, that the disk has space, that you can write in that folder and that it is not a link to another session's, then save again. Or use Save As to keep this version in another folder."
- **Buttons**: OK for a file-write failure, and for an opened autosave or backup. **Save anyway** / **Cancel** for a plugin capture failure.
- **Action**: For a file-write failure, use **Save As…** to land the session somewhere writable. For an opened autosave or backup, the `session.json` that was there is still in place, so nothing is lost: do what the alert says, or open `session.json` again to go back to it. For a plugin capture failure, **Cancel** and resolve the named plugin's failure if you can, then save again. A session whose `state/` folder links to another session's gets one of its own from **Save As…**. Opening it changes nothing in the other session: its plugins read copies of what is there. Choose **Save anyway** when you cannot and would rather keep everything else: the listed plugins go back to their last saved state on the next load. If another plugin fails while Save anyway runs, the alert comes back listing it too. Do not quit before saving; your in-memory state is intact.

### Notepad save failed

- **When**: The session's notes couldn't be written to `notepad.md`, when you save or when you open another session.
- **Text**: "Dusk Studio could not write: [path]. The session was not saved. Your notes are still open in memory. Check disk space and folder permissions, then save again." When you open another session: "Dusk Studio could not write the current session's notepad, so it did not switch sessions - loading now would discard your notes. They are still open in memory. If this session has never been saved, save it first; otherwise check disk space and folder permissions, then try again."
- **Buttons**: OK.
- **Action**: Free disk space or fix the folder's permissions, then save again, or use **Save As…** to land the session somewhere writable.

### Folder holds another session

- **When**: Save As, including the Save As that Save opens for a session that has never been saved, names a folder that already holds another session's files: a `session.json`, an autosave, notes, a `midi/` or a `backups/` folder, or LV2 plugin files in `state/lv2/`, even with no `session.json` beside them. A folder whose contents cannot be checked counts as holding them. Saving there would mix this session's backups, MIDI recovery files and plugin files with the other session's, and the backups and plugin files kept there would be pruned.
- **Text**: "This folder already holds another session: [folder]. Saving here would replace it, so nothing was saved and nothing was changed. Choose a new name, or a folder without a session."
- **Buttons**: OK.
- **Action**: Save As again under a new name. Your session stays open as it was; if the Save came from quitting or switching sessions, that is abandoned too, just as if you had cancelled it.

### Missing audio files

- **When**: A loaded session references audio files that can't be found — even after Dusk Studio tried re-rooting each path against the session's `audio/` folder — or the mastering mix it had loaded is missing.
- **Text**: For regions and takes: "These audio files referenced by the session could not be found: [list]. Their regions will play silent. If the session folder was moved, copy the files back into its audio/ subfolder and reload the session." For the mastering mix, as its own paragraph (the whole alert when nothing else is missing): "The mastering mix this session had loaded could not be found: [path]. The MASTERING stage opens without a mix. Put the file back and reload the session, or load another mix."
- **Buttons**: OK.
- **Action**: Put the listed files into the session's `audio/` folder (the file name is what matters) and reload. Put a missing mix back at the path shown and reload, or use **Load mix...** on the **MASTERING** stage. Until a file is back, a render that plays it stops; mute its region to render without it.

### Clean out

**File → Clean out unreferenced files...** offers to delete the .wav files in the session's `audio/` folder, and the freeze renders in `audio/freeze/`, that nothing plays any more. It keeps what the session plays as it stands: its regions, takes, frozen tracks and loaded mastering mix, and a region waiting on the clipboard. It also keeps what `session.json`, its autosave and every backup in `backups/` play, so each of those still opens complete afterwards. Chosen while a render or a DP-24/32 import runs it deletes nothing and says so in the status bar (see *Bouncing the mix*).

Nine variants:

- **Recording**: "Stop recording before cleaning out. The take being recorded has no region pointing at its file until you stop, so Clean out would count it as unreferenced and delete it." — Buttons: OK. The same alert takes the place of the deletion when a take starts, from a control surface or a MIDI binding, while the confirmation below is open; nothing is deleted.
- **Folder holds another session**: "Save this session before cleaning out. Another session has since been saved in the folder this one records into, and Clean out would count that session's recordings as unreferenced and delete them." — Buttons: OK. Shown for a session you have never saved when a `session.json` has appeared in its `Untitled` folder since it started. Save it somewhere of its own with **Save As…**, then Clean out works on that folder.
- **Cannot read the directory**: "Could not read this session's audio directory, so there is no telling what is unreferenced. Check the folder's permissions and that its drive is still connected, then try again." — Buttons: OK.
- **Cannot check a file the session uses**: "Could not check one of the audio files this session uses, so there is no telling what is unreferenced. Check that the drive holding it is still connected and that its folder can be opened, then try again." — Buttons: OK. Shown when a region, a take, a freeze render, the loaded mastering mix or a region waiting on the clipboard names a file that cannot be looked up, such as one on a network mount that stopped answering or behind a symbolic link that loops back on itself.
- **Cannot read a saved copy**: "Could not read [file] in this session's folder, so there is no telling which audio it still plays. Check its permissions. If it is damaged, move it out of the folder, then try again." — Buttons: OK. [file] is `session.json`, its autosave, one of the backups or the `backups` folder itself.
- **Linked folder**: "The [folder] folder of this session is a link to another folder. Other sessions may use the files in it, so nothing was deleted." — Buttons: OK. [folder] is `audio` or `audio/freeze`, and a link is a symbolic link or, on Windows, a junction. For the same reason, unfreezing a track leaves its render in a linked folder, and a save leaves older plug-in files in a linked `state/` folder. Clean out in the session the folder belongs to cannot know what other sessions play from it.
- **No audio directory**: "This session has no audio directory yet, so there's nothing to clean." — Buttons: OK.
- **No unreferenced files**: "No unreferenced files found. The audio directory is already clean." When only saved copies still play some, it reads "No unreferenced files found. [N] file(s) totalling [size] MB stay: this session has let go of them, but its last save, its autosave or a backup in backups/ still plays them. To free them, save the session, delete the backups you no longer want, then clean out again." — Buttons: OK.
- **Confirm delete**: "Found [N] unreferenced .wav file(s) totalling [size] MB. No region, take or frozen track points at them any more. Deleting cannot be undone, and the session's undo history will be cleared (undone edits may still reference these files)." When saved copies still play others, it adds "[N] more file(s) totalling [size] MB stay: this session has let go of them, but its last save, its autosave or a backup in backups/ still plays them." — Buttons: **Delete** (destructive, red) / **Cancel**.
- **Action**: Confirm only if you have backed up anything you might still want. Deleting also clears the undo stack, so finish any edits you might want to undo first.

### Optimize automation

Two variants:

- **Automation active**: "Stop playback before optimising automation. The optimiser rewrites every lane's point data; running it while the audio thread may be reading the lanes is unsafe." (Or the equivalent "Set every strip's automation mode to Off before optimising. …" when the transport is stopped but any track, aux lane or the master is still in Read, Touch or Write.) — Buttons: OK.
- **Success**: "Thinned [before] automation points down to [after]." — Buttons: OK.
- **Action**: Stop playback and set all strips to **Off** mode, then retry.

### Plug-in unavailable

- **When**: A plug-in could not be loaded, rejected saved state, or failed to reactivate for a new device or offline-render sample rate/buffer size. Also the first time a native VST3 plug-in is taken offline for changing its inputs or outputs again as soon as it was restarted (see Hardware inserts, Latency compensation).
- **Text**: "These plug-ins could not be loaded, restored, or reactivated and are offline. Saved references and state were preserved where available: [per-plugin: location — plugin name [format]: exact failure reason]. Resolve the reported error. For a saved-state failure, correct the plug-in installation or compatibility issue and reload the session. For a device or render-rate failure, restore a supported audio setting or remove and reload the plug-in."
- **Buttons**: OK.
- **Action**: Follow the reason shown for that slot. Saved references and state for offline plug-ins round-trip through the next save, and one that failed to reactivate is saved with the settings it has; reactivation failures also recover automatically if a later device configuration succeeds. A plug-in that fails to reactivate for an offline render stops that render if it plays in it. A plug-in taken offline for changing its inputs or outputs comes back on its own once it stops, or when the take ends if you are recording, as Hardware inserts, Latency compensation describes.

### Missing plug-in files

- **When**: Opening a session or a backup loaded an LV2 plug-in with its saved settings, but files it used are gone: a file of yours that was moved, deleted or is on a drive that is not connected, or one the plug-in had stored in the session's `state/` folder. Also when files have gone since and the plug-in is started again, for an offline render or for another sample rate or buffer size.
- **Text**: "These plug-ins loaded with their saved settings, but without every file they use: [per-plugin: location — plugin name [LV2]: file names not found]. Put a file shown with its folder back there and open the session again. Load any other file again in the plug-in." It names up to four files for each plug-in, and how many more there are.
- **Buttons**: OK.
- **Action**: A file shown with its folder is one of yours. Once it is back at that path, opening the session finds it, even if you saved the session without it. One shown by its name alone was stored in the session: load it again in the plug-in, or copy `state/` back from a copy of the session folder.

### About Dusk Studio

- **When**: Settings → About Dusk Studio.
- **Text**: "Dusk Studio [version]. Portastudio-style DAW. Built [date] [time]."
- **Buttons**: OK (or click outside / Esc).

### Supporters

- **When**: Settings → Supporters.
- **Shows**: the Patreon supporters who fund development, grouped under Patrons, Supporters, Founding Supporters and Past Supporters. Scrolls when the list outgrows the panel.
- **Buttons**: Close (or click outside / Esc).

## Import / Export

### Import

- **Stop playback**: "Stop playback before importing files." — Buttons: OK.
- **Unsupported format**: "Unsupported or unreadable audio file: [filename]" — Buttons: OK. The browser and the tape only offer audio file types, so this is a file with an audio extension that cannot be read.
- **Import failed**: titled "Import audio failed", with the importer's message, for example "Audio file reports an empty or invalid stream" — Buttons: OK.
- **MIDI unreadable**: "Could not read MIDI file." — Buttons: OK.
- **MIDI batch failure**: "[error message from MIDI importer]" — Buttons: OK.

### Overwrite stems?

- **When**: **Bounce stems...** would write over stems that are already there.
- **Text**: "These stem files already exist and will be overwritten: [list]. Continue?"
- **Buttons**: **Overwrite** (destructive, red) / **Cancel**.
- **Action**: Cancel writes nothing; bounce again under another name to keep the old stems. The question comes back with a longer list when a track armed or renamed from a control surface while it was open adds a stem that is already there, and when a listed file changes.

### Soundfont files missing

- **When**: You start a mixdown, a bounce, a stem bounce or a track freeze, and a soundfont on a track it plays was loaded without some of the files it names, or is offline. A muted track is left out unless its mute is automated. A freeze plays its own track and, while that track's compressor is on, the tracks that key it.
- **Text**: "Notes that need these files will be silent. To hear them, cancel and put the files back. Then choose Reload in the soundfont's editor, or open the session again for a soundfont that is offline." Then a "Track [N] ([name]): [files]" line for each soundfont, with its first three files and how many more there are, or "the whole soundfont (offline)".
- **Buttons**: **Render without them** / **Cancel**.
- **Action**: Cancel, put the files back where the soundfont looks for them and press **Reload** in its editor. Some soundfonts are published without every file they name; choose **Render without them** for those. Dusk Studio asks again only after the soundfont is loaded again, as when the session is reopened. For a soundfont that is offline it asks before every render. After an answer to this question, or to another one before a render, Dusk Studio looks again. It asks about a soundfont that went offline or a track that was unmuted in the meantime, and about a soundfont it could not tell of before because another was still loading.

### Hardware inserts in session

- **When**: You start a mixdown, a bounce or a stem bounce while a hardware insert is in use.
- **Text**: "An offline bounce cannot run external gear, so hardware inserts print dry. A realtime bounce plays the session once through the interface and prints them."
- **Buttons**: **Realtime** / **Offline**.
- **Action**: Choose **Realtime** to hear the outboard gear in the file, **Offline** for a fast bounce without it.

### Replace file?

- **When**: Bounce, Export master or Save MIDI bindings preset would write a file that is already there. Export master onto the loaded mix gets **File is the loaded mix** instead.
- **Text**: "This file already exists and will be replaced: [file name]. Continue?" A realtime bounce named `.mp3` adds "Realtime bounces are always written as WAV." before the question.
- **Buttons**: **Replace** (destructive, red) / **Cancel**.
- **Action**: Replace writes over the file. Cancel writes nothing and leaves the file as it was; pick again under another name.

### File is the loaded mix

- **When**: Export master would write over the mix the **MASTERING** stage has loaded: its own name, the name without its extension, a link to it, or another case of it where the filesystem ignores case.
- **Text**: "This file is the mix the master is rendered from: [file name]. Exporting over it would destroy the mix, so nothing was exported and nothing was changed. Choose another name for the master."
- **Buttons**: OK.
- **Action**: Export again under another name. The mix stays loaded and plays as before.

### Switch track to [mode]?

- **When**: You drop a file whose channel layout or MIDI/audio status differs from the destination track's current mode.
- **Text**: "Track [N] is currently in [current mode] mode. Importing this [file type] file will switch the track to [target mode] mode. Proceed?"
- **Buttons**: **Switch** / **Cancel**.
- **Action**: Confirm if you intended a mode change; otherwise cancel and pick a different destination.

### MIDI bindings export / import failed

- **Export**: "Could not write to [path]" — disk full or permission denied.
- **Import**: "Could not read bindings from [path]. File is missing, malformed, or written by a newer version of Dusk Studio." — bad JSON, a missing file, or a preset whose format version this build does not read.
- **Import or export** may report "An older built-in is waiting for the audio device to start. Try again after it starts." Start the device, then retry the transfer. The failed attempt leaves your bindings and the file untouched.
- **Buttons**: OK.

## Plugins

### Plugin kind mismatch

- **When**: You try to drop an instrument plugin onto an effect slot or vice versa.
- **Text**: "This slot expects an [instrument/effect] plugin but the chosen file is an [effect/instrument]. The chosen plugin was not loaded. Use a MIDI track for instrument plugins and an audio track for effect plugins."
- **Buttons**: OK.

### Plugin load failed

- **When**: The picked plugin file failed to instantiate or parse.
- **Text**: "[plugin-supplied error message, or 'Unknown error']"
- **Buttons**: OK.
- **Action**: Reinstall the plugin or pick a different one. Check the session log for the underlying error.

### Couldn't load [plug-in]

- **When**: What you picked for a channel insert or an aux slot could not be loaded. The title says what it was: "Couldn't load CLAP plugin", "Couldn't load LV2 plugin", "Couldn't load VST3 plugin", "Couldn't load Audio Unit", "Couldn't load built-in unit" or "Couldn't load soundfont".
- **Text**: "[name]: [reason]", or the reason alone for a soundfont.
- **Buttons**: OK.
- **Action**: Fix what the reason names, or pick something else. If the channel strip or aux lane is not prepared yet, it keeps the previous settings. A soundfont that fails to load leaves the old instrument playing. Other load failures clear the previous plug-in. If hardware was selected, it stays selected.

### Bank load failed

- **When**: The soundfont you opened is a `.bank.xml` that lists no program Dusk Studio can load.
- **Text**: "Bank manifest had no programs."
- **Buttons**: OK.
- **Action**: Open one of the pack's `.sfz` files instead.

### Couldn't relink soundfont

- **When**: **Relink this slot** in the **SFZ Manager** could not bring an offline slot back with the pack and program you selected.
- **Text**: The reason, or "Select an installed version of the same pack for an offline slot. Its saved instrument state must be readable."
- **Buttons**: OK.
- **Action**: The slot stays offline and keeps its reference. Select an installed version of the same source and pack, as *Instrument library* describes, and press **Relink this slot** again.

### Couldn't open [format] editor

- **When**: A CLAP, LV2, VST3 or Audio Unit plug-in did not put its editor in Dusk Studio's window.
- **Text**: "[plug-in] [[format]]: [reason]"
- **Buttons**: OK.
- **Action**: The plug-in keeps processing; only its editor is unavailable. Another format of the same plug-in may open one.

### Plug-in editor needs Xwayland

- **When**: In experimental native Wayland mode (see System requirements), you open an X11 plug-in editor from a channel insert or an aux lane slot and no Xwayland display is reachable. No editor opens.
- **Text**: "Enable Xwayland to open this plug-in's editor. Audio processing can continue without it."
- **Buttons**: OK (or click outside / Esc).
- **Action**: The plug-in keeps processing; only its editor is unavailable. Enable Xwayland in the compositor and start Dusk Studio again from that session, or launch it without `DUSKSTUDIO_NATIVE_WAYLAND=1`.

### Plugin scan complete

- **When**: The scanner finishes (startup-auto or manual).
- **Text**: title "Plugin scan complete", body "1 new plugin added." (singular) or "N new plugins added." (plural). A cancelled scan titles "Plugin scan cancelled" and reports what it added before you stopped it. A scan started from the picker then shows an alert with the same title and the body "Added N plugins to the picker. (Total known: M)" ("1 plugin" when one was added), which also says when the scan was stopped early, when the scanning sandbox was unavailable, and how many plugins are quarantined.
- **Buttons**: **Cancel** while scanning, then none — the dialog holds briefly, then closes itself.

### Plugin slot labels (inline, not a dialog)

- `! <name> (crashed)` — the plugin has crashed. Right-click → **Re-enable plugin (crashed)** to retry.
- `! <name> (stalled)` — the plugin exceeded its CPU budget for several consecutive blocks and was auto-bypassed. Right-click → **Re-enable plugin (auto-bypassed)** to retry.

## Hardware insert

The hardware-insert ping reports its result inline on the editor (not a modal), colour-coded:

- **No input signal** (red): "No input signal - check routing / device." — the selected return input is unavailable or invalid, so capture cannot run.
- **Ping failed** (red): "Ping failed - check level / cables." — the return input is valid, but the capture was silent, too quiet, or contained no clear correlation peak.
- **Success** (green): "Detected: [N] sam ([X.XX] ms)" — measurement succeeded; latency is filled in.

## Tempo

### Confirm tempo change

- **When**: You change BPM while the session contains tempo-locked MIDI regions, floating MIDI regions, or automation points.
- **Text**: "Change tempo from [old] to [new] BPM? [impact summary]. Audio regions and markers are NOT retimed."
- **Buttons**: **Apply** / **Cancel**.
- **Action**: Confirm only after reviewing what will be retimed. Audio regions stay put at their sample positions, so a tempo change can break time alignment between audio and MIDI; redo the audio takes if necessary.

## Channel strip

### No input for [track]

- **When**: You press **ARM** on a track whose input the audio device does not have, or that has no input selected.
- **Text**: "[track] records from In [n], and the audio device has [count] input(s). Choose an input for this track, then arm it again." or "[track] has no input selected. Choose one, then arm the track again."
- **Buttons**: OK, which opens the track's input settings.
- **Action**: Pick an input the device has, then arm the track.

### Insert still loading

When you change between audio and MIDI, Dusk Studio may need to finish restoring a saved insert before it can tell whether that insert belongs in the new mode. The track stays in its current mode and keeps the saved settings.

The message reads "Let the insert finish loading before switching between audio and MIDI. Start the audio device if it is stopped." Click **OK**, then try again once the insert has loaded.

### Track is frozen

- **When**: You arm a frozen track, pick another mode for it, or open one of its regions in the audio editor or the piano roll.
- **Text**: "Unfreeze this track to record.", "Unfreeze this track before changing its mode.", "Unfreeze this track to edit its audio." or "Unfreeze this track to edit its MIDI."
- **Buttons**: OK.
- **Action**: Click the snowflake on the strip to unfreeze the track, then try again.

### Recording in progress

- **When**: You pick another mode for a track while recording.
- **Text**: "Stop recording before changing this track's mode."
- **Buttons**: OK.

### Can't clone track

- **When**: You choose **Clone to track...** while the transport is playing or recording, a track is frozen, a plug-in is still loading or cannot supply its settings, or the session cannot keep the LV2 files needed for the copy or for Undo.
- **Text**: "Stop playback, then clone the track again.", "Unfreeze the track, then clone it again. A frozen track can't be cloned or cloned onto." or "A plug-in on one of these tracks could not provide its current settings. Check both inserts and try again."
- **Buttons**: OK.
- **Action**: Stop the transport, unfreeze the track or wait for the plug-ins on both tracks to finish loading and check their settings, then clone again. If you opened an older session with MIDI bindings, start the audio device first. If either track has an LV2 insert, clone it on a build with LV2 support. If the session's `state/` folder is read-only or links to another session, use **Save As…** to make a writable copy first. The destination track has not changed.

### Transport is rolling

- **When**: You press **FREEZE**, or the snowflake on a frozen track, while the transport is playing or recording.
- **Text**: "Stop playback or recording before freezing or unfreezing a track."
- **Buttons**: OK.
- **Action**: Stop the transport, then press the button again.

### Freeze

- **When**: You press **FREEZE** while a freeze that was cancelled, or whose panel closed, is still stopping.
- **Text**: "The cancelled freeze is still stopping. Try again in a moment."
- **Buttons**: OK.
- **Action**: Wait a moment, then try again. A render that had already finished when it was cancelled is kept as the track's freeze.

### Freeze failed

- **When**: The freeze panel opens on a track that cannot be frozen, or its render fails. The panel says why. The text below is for a track that holds takes printed through the hardware insert its channel has in.
- **Text**: "Takes recorded with PRINT already hold this track's hardware insert, and the insert keeps working on a frozen track, so they would go through it twice. Bypass the insert first."
- **Buttons**: **Close**.
- **Action**: Click the insert's LED to bypass it, then press **FREEZE** again. Nothing was rendered.

## Tape strip

### Can't move tracks

- **When**: You drop a dragged track name, or undo or redo a track move, while the transport is playing or recording, while a frozen track would move or shift, while a plug-in is still loading into a track that would move or shift, or while a render's dialog is open. Undo and redo of a move are also refused while a menu or any other dialog is open.
- **Text**: "Stop playback, then move the tracks again." (Or "Unfreeze track [N], then move the tracks again. A frozen track can't be moved or shifted." when a frozen track is in the way, "Wait for the plug-in to finish loading, then move the tracks again." while a plug-in loads, or "Close the [render] dialog, then move the tracks again." while the bounce, stem bounce, mixdown, master export or freeze dialog is open, or "Close the open menu or dialog, then undo the move again." for an undo or a redo with a menu or another dialog open. For an undo or a redo, "move the tracks again" reads "undo the move again" or "redo the move again".)
- **Buttons**: OK.
- **Action**: Stop the transport, unfreeze the track, wait for the plug-in, or close the dialog or menu, then try again. If an older plug-in needs to match its MIDI bindings to the current controls, start the audio device first. Nothing moved, and the undo history is as it was.

## Startup

### Empty recents

- **When**: First launch or after the recents list has been cleared.
- **Text**: "No recent sessions yet." (inline label in the Startup dialog, not a modal).
- **Action**: Choose **New** or **Open** from the same dialog.

### Console unavailable

- **When**: The console's window cannot open, for example when the display cannot give it a graphics surface. Dusk Studio shows this once for each failure and prints the reason to the terminal.
- **Text**: "The console's window could not open. Dusk Studio tries again when you resize the window."
- **Buttons**: OK.
- **Action**: Resize the window to try again. If the console still does not open, check the graphics driver.

## Audio device

### Audio device unavailable

- **When**: Dusk Studio starts and the audio device in your settings can't be opened. See *Audio device in use, or won't open at startup* under *Troubleshooting*.
- **Text**: When another device opened instead: "Your saved audio setup for [device] could not be opened - it may be in use by another application (another DAW, browser audio, or anything holding an exclusive driver) or no longer available. Audio has switched to [device] so you can keep working. To use your original setup, free it in the other app, then reselect it in Audio Settings. Dusk Studio did not change your saved setup - it will be tried again next launch." When none did, it starts "No audio device could be opened." and ends "The playhead and meters will not move, recording is disabled, and plugins and soundfonts cannot be loaded until a device is open. Free the device in the other app, then open Audio Settings and select one."
- **Buttons**: **Open Audio Settings** / **Continue**.
- **Action**: Free the device in the other application, then select it in the **Audio** tab.

### Audio device disconnected

- **When**: The audio device goes away while Dusk Studio runs. See *Audio device disconnected mid-session* under *Troubleshooting*.
- **Text**: "The active audio device has disconnected. Open Audio Settings to select a new device."
- **Buttons**: OK.
- **Action**: Reconnect it, or pick another device in the **Audio** tab. A take in progress is kept up to where it stopped.

### Audio device error

- **When**: A device, rate, buffer size or period count you pick in the **Audio** tab is refused by the driver.
- **Text**: The driver's reason. For the period count: "Could not reopen the audio device with [n] periods: [reason]" and then what Dusk Studio went back to.
- **Buttons**: OK.
- **Action**: Pick another setting. The tab shows what is in use.

### Sample-rate mismatch

- **When**: The device runs at another rate than the session's audio was made at: you open a session and the device can't be switched to its rate, or you change the rate in the **Audio** tab.
- **Text**: On opening: "This session's audio was made at [session rate] Hz, but the audio device is running at [device rate] Hz and could not be switched. Every recorded track will play at the wrong speed and pitch until the device runs at the session's rate. Pick a device or rate of [session rate] Hz in Settings, or expect to re-record." After a change: "The audio device now runs at [device rate] Hz but this session's audio was made at [session rate] Hz. Recorded tracks will play at the wrong speed and pitch, and new recordings will not match the old ones. Switch the device back to [session rate] Hz in Settings unless this is deliberate."
- **Buttons**: OK.
- **Action**: Set the device to the session's rate before you record or mix.

### Sample rate changed

- **When**: On PipeWire, another application or a PipeWire setting moved the audio graph to another sample rate while Dusk Studio was running, and Dusk Studio followed it. See *Audio device changes rate or block size mid-session* under *Troubleshooting*.
- **Text**: "Another application or a system audio setting changed the audio device's sample rate from [old rate] Hz to [new rate] Hz, so Dusk Studio now runs at [new rate] Hz. A change of rate stops the transport; a take in progress is kept up to where it stopped." When the session's audio was made at another rate it goes on: "This session's audio was made at [session rate] Hz: recorded tracks play at the wrong speed and pitch until the device runs at [session rate] Hz again."
- **Buttons**: OK.
- **Action**: If the change was not yours, undo it where it was made (for a PipeWire setting, `pw-metadata -n settings 0 clock.force-rate 0`), and Dusk Studio follows the graph back. A take stopped by the change is on its track up to where it stopped.

\newpage

# Appendix A — Parameter ranges and defaults

## Channel strip

| Block    | Param          | Range                         | Default  |
| -------- | -------------- | ----------------------------- | -------- |
| Phase    | Invert         | Off / On                      | Off      |
| Insert   | Mode           | Empty / Plugin / Hardware     | Plugin   |
| Gate     | IN             | Off / On                      | Off      |
| Gate     | THRESH         | −80 to 0 dBFS                 | −40 dBFS |
| Gate     | ATK            | 0.1–100 ms                    | 1 ms     |
| Gate     | REL            | 10–2,000 ms                   | 150 ms   |
| HPF      | Enable         | Off / On                      | Off      |
| HPF      | Frequency (−3 dB) | 20–300 Hz                  | 20 Hz    |
| LPF      | Enable         | Off / On                      | Off      |
| LPF      | Frequency (−3 dB) | 3–20 kHz                   | 20 kHz   |
| EQ       | Enable         | Off / On                      | Off      |
| EQ       | Mode           | E (brown) / G (black)         | E        |
| EQ LF    | Frequency      | 30–450 Hz                     | 200 Hz   |
| EQ LF    | Gain           | ±15 dB                        | 0 dB     |
| EQ LM    | Frequency      | 200 Hz–2.5 kHz                | 1 kHz    |
| EQ LM    | Gain           | ±15 dB                        | 0 dB     |
| EQ LM    | Q              | 0.4–4.0                       | 0.7      |
| EQ HM    | Frequency      | 600 Hz–7 kHz                  | 3 kHz    |
| EQ HM    | Gain           | ±15 dB                        | 0 dB     |
| EQ HM    | Q              | 0.4–4.0                       | 0.7      |
| EQ HF    | Frequency      | 1.5–16 kHz                    | 8 kHz    |
| EQ HF    | Gain           | ±15 dB                        | 0 dB     |
| Comp     | Enable         | Off / On                      | Off      |
| Comp     | Mode           | Opto / FET / VCA / Digital    | Opto     |
| Comp     | Auto makeup    | Off / On                      | Off      |
| Comp     | Mix            | 0–100%                        | 100%     |
| Opto     | Reduction      | 0–100                         | 0        |
| Opto     | Gain (MAK)     | 0–100, unity reads 20         | 20       |
| Opto     | Limit          | Off / On                      | Off      |
| FET      | Input          | −20 to +40 dB                 | 0 dB     |
| FET      | Ratio          | 4:1 / 8:1 / 12:1 / 20:1 / All | 4:1      |
| FET      | Attack         | 1.0–7.0, higher is faster     | 2.0      |
| FET      | Release        | 1.0–7.0, higher is faster     | 3.0      |
| FET      | Output (MAK)   | −20 to +20 dB                 | 0 dB     |
| VCA      | Threshold      | −55 to 0 dB                   | −27 dB   |
| VCA      | Compression (RAT) | 1.0:1 to INF               | about 4.2:1 |
| VCA      | Output (MAK)   | −20 to +20 dB                 | 0 dB     |
| Digital  | Threshold      | −60 to 0 dB                   | −20 dB   |
| Digital  | Ratio          | 1:1 to 100:1                  | 4:1      |
| Digital  | Knee           | 0–20 dB                       | 6 dB     |
| Digital  | Attack         | 0.01–500 ms                   | 10 ms    |
| Digital  | Release        | 1–5000 ms                     | 100 ms   |
| Digital  | Adaptive release | Off / On                    | Off      |
| Digital  | Mix            | 0–100%                        | 100%     |
| Digital  | Output         | −24 to +24 dB                 | 0 dB     |
| Send 1–4 | Level          | OFF, or −59.9 to +6 dB                 | OFF      |
| Send 1–4 | Pre/Post       | Pre / Post                    | Post     |
| Pan      | Position       | −1.0 to +1.0                  | 0        |
| Fader    | Level          | −∞ to +12 dB                  | 0 dB     |
| Mute     | On/Off         | Off / On                      | Off      |
| Solo     | On/Off         | Off / On                      | Off      |
| Bus 1–4  | Assign         | Off / On                      | Off      |

## Bus strip

| Block  | Param        | Range         | Default |
| ------ | ------------ | ------------- | ------- |
| EQ     | Enable       | Off / On      | Off     |
| EQ HPF | Enable       | Off / On      | Off     |
| EQ HPF | Frequency    | 20 Hz–3 kHz   | 20 Hz   |
| EQ LF  | Gain         | ±9 dB         | 0 dB    |
| EQ MID | Gain         | ±9 dB         | 0 dB    |
| EQ HF  | Gain         | ±9 dB         | 0 dB    |
| Comp   | Enable       | Off / On      | Off     |
| Comp   | Threshold    | −30 to +15 dB | 0 dB    |
| Comp   | Ratio        | 2:1 / 4:1 / 10:1 | 2:1  |
| Comp   | Attack       | 0.1ms / 0.3ms / 1ms / 3ms / 10ms / 30ms | 1ms |
| Comp   | Release      | 0.1s / 0.3s / 0.6s / 1.2s / Auto | 0.3s |
| Comp   | Make-up      | 0–20 dB       | 0 dB    |
| Comp   | Mix          | 0–100%        | 100%    |
| Comp   | Auto makeup  | Off / On      | Off     |
| Comp   | Auto fade    | Off / On      | Off     |
| Pan    | Position     | −1.0 to +1.0  | 0       |
| Fader  | Level        | −∞ to +12 dB  | 0 dB    |
| Mute   | On/Off       | Off / On      | Off     |
| Solo   | On/Off       | Off / On      | Off     |

## Aux return lane

| Block        | Param  | Range                     | Default |
| ------------ | ------ | ------------------------- | ------- |
| Insert       | Mode   | Empty / Plugin / Hardware | Empty   |
| Return fader | Level  | −∞ to +12 dB              | 0 dB    |
| Mute         | On/Off | Off / On                  | Off     |

## Master bus

| Block        | Param         | Range                      | Default |
| ------------ | ------------- | -------------------------- | ------- |
| Tape         | Enable        | Off / On                   | Off     |
| Program EQ   | Enable        | Off / On                   | Off     |
| Program EQ   | LF Boost      | 0–10                       | 0       |
| Program EQ   | LF Atten      | 0–10                       | 0       |
| Program EQ   | LF Freq       | 20 / 30 / 60 / 100 Hz      | 60 Hz   |
| Program EQ   | HF Boost      | 0–10                       | 0       |
| Program EQ   | HF Freq       | 3, 4, 5, 8, 10, 12, 16 kHz | 8 kHz   |
| Program EQ   | HF Bandwidth  | 0–10                       | 0.5     |
| Program EQ   | HF Atten      | 0–10                       | 0       |
| Program EQ   | HF Atten Freq | 5, 10, 20 kHz              | 10 kHz  |
| Comp         | Enable        | Off / On                   | Off     |
| Comp         | Threshold     | −30 to +15 dB              | 0 dB    |
| Comp         | Ratio         | 2:1 / 4:1 / 10:1           | 2:1     |
| Comp         | Attack        | 0.1ms / 0.3ms / 1ms / 3ms / 10ms / 30ms | 1ms |
| Comp         | Release       | 0.1s / 0.3s / 0.6s / 1.2s / Auto | 0.3s |
| Comp         | Make-up       | 0–20 dB                    | 0 dB    |
| Comp         | Mix           | 0–100%                     | 100%    |
| Comp         | Auto makeup   | Off / On                   | Off     |
| Comp         | Auto fade     | Off / On                   | Off     |
| Master fader | Level         | −∞ to +12 dB               | 0 dB    |
| Mono         | Off / On      | Off / On                   | Off     |

## Mastering chain

| Block     | Param                            | Range         | Default     |
| --------- | -------------------------------- | ------------- | ----------- |
| EQ        | Enable                           | Off / On      | Off         |
| EQ band 0 | Low shelf, 50 Hz, ±12 dB         |               | 0 dB        |
| EQ band 1 | Peaking, 250 Hz, ±12 dB, Q 0.3–6 |               | 0 dB, Q 1.0 |
| EQ band 2 | Peaking, 1 kHz, ±12 dB, Q 0.3–6  |               | 0 dB, Q 1.0 |
| EQ band 3 | Peaking, 4 kHz, ±12 dB, Q 0.3–6  |               | 0 dB, Q 1.0 |
| EQ band 4 | High shelf, 12 kHz, ±12 dB       |               | 0 dB        |
| Comp      | Enable                           | Off / On      | Off         |
| Limiter   | Enable                           | Off / On      | On          |
| Limiter   | Ceiling                          | −12 to 0 dB   | −0.3 dB     |
| Limiter   | Drive                            | 0 to +20 dB   | 0 dB        |
| Limiter   | Release                          | 10–1000 ms     | 100 ms      |
| Phase     | Enabled                          | Off / On      | On          |
| Phase     | Bands                            | 4–64          | 16          |
| Phase     | Q                                | 0.25–8        | 2           |
| Phase     | Average                          | 50–5000 ms    | 500 ms      |
| Phase     | Display                          | Correlation / Coherence / time | Correlation |
| Phase     | Mono monitor                     | Off / On      | Off         |
| Phase     | Reset                            | Clear minima and warnings |             |

The multiband compressor is Multi-Comp 2's Multiband mode, with four bands: Low, Low-Mid, High-Mid and High. These are the ranges of the controls on the MASTERING page; the DSP keeps each crossover at least 1.5 times the preceding crossover. The page keeps at least two bands enabled by locking the last two on; a session that holds fewer plays the bands it has on, made up to two with the lowest of the others. Every multiband setting is saved with the session.

| Multiband control | Range | Default |
| ----------------- | ----- | ------- |
| Crossover 1 | 20–500 Hz | 200 Hz |
| Crossover 2 | 200 Hz–5 kHz | 2 kHz |
| Crossover 3 | 2–16 kHz | 8 kHz |
| Each band: enable | Off / On | On |
| Each band: solo | Off / On | Off |
| Each band: bypass | Off / On | Off |
| Each band: threshold | −60 to 0 dB | −20 dB |
| Each band: ratio | 1:1–20:1 | 4:1 |
| Each band: attack | 0.1–100 ms | 10 ms |
| Each band: release | 10–1000 ms | 100 ms |
| Each band: makeup | −12 to +12 dB | 0 dB |
| Output | −24 to +24 dB | 0 dB |
| Mix | 0–100% | 100% |
| Auto makeup | Off / On | Off |

\newpage

# Appendix B — File formats

| Artifact             | Format                                                                                                                     |
| -------------------- | -------------------------------------------------------------------------------------------------------------------------- |
| Session              | JSON, atomic write                                                                                                         |
| Recorded audio       | 24-bit PCM WAV, session sample rate                                                                                        |
| Imported audio       | copied as-is into session/audio/ when rate and channels match, otherwise 24-bit WAV                                        |
| Recorded MIDI        | embedded in session.json, and as Standard MIDI Files: each pass in session/midi/takes/, each track in session/midi/tracks/ |
| Session backups      | a copy of session.json at each save, in session/backups/, the 20 newest and one a day for 30 days                         |
| Plugin scan cache    | XML, plus a JSON sidecar per native format, per-user config directory                                                      |
| MIDI bindings export | JSON                                                                                                                       |
| Bounce               | 24-bit PCM WAV, session sample rate                                                                                        |

\newpage

# Appendix C — Glossary

**Aux lane.** A return path that receives sends from any number of channels, processes them through one plugin or hardware insert, and feeds the result into the master. Four aux lanes total.

**Bank.** A group of 8 channels — tracks 1–8, 9–16, or 17–24 — addressed by a Mackie Control surface's eight strips and by bank-relative MIDI bindings. Three banks cover the full 24 channels. Distinct from a console page, though the two move together.

**Bounce.** Offline rendering of the project to a stereo audio file.

**Brickwall limiter.** A lookahead processor used as the final stage of mastering. It estimates peaks between samples with oversampling and caps the output samples at the selected ceiling.

**Bus.** A summing point for multiple channels. Dusk Studio has four buses.

**Count-in.** A configurable number of clicks before recording starts.

**FET compressor.** A solid-state compressor in the classic fast-FET tradition, with very fast attack and a discrete ratio selector.

**LUFS.** Loudness Units, Full Scale. A perceptual loudness measurement defined by ITU BS.1770.

**Mackie Control (MCU).** A protocol for control surfaces with motorised faders and bank-of-eight ergonomics.

**Mastering chain.** A separate signal flow that processes a finished mix file through dedicated EQ, compression, and limiting, followed by loudness and multiband phase analysis.

**OOP plugin sandbox.** Out-of-process plugin hosting. Each loaded plugin runs in a child process so a crash does not take the DAW with it.

**Opto compressor.** A compressor whose gain reduction is performed by a photo-resistor, in the classic optical tradition.

**Page (console).** The set of channel strips on screen at once, chosen by the bank selector. As narrow as three strips, never more than eight pages; a window wide enough for all 24 has a single page and no selector. Independent of the fixed bank of 8.

**Program EQ.** A passive program-EQ topology with separately controllable boost and cut at the same frequency.

**Punch in / punch out.** Pre-set in and out positions that constrain recording to a specific window.

**Region.** A piece of audio or MIDI placed on the timeline at a specific position.

**SIP (solo-in-place).** A solo mode in which un-soloed tracks are silenced from the main mix output (as opposed to PFL, which only affects monitoring).

**Take.** A single recording pass, kept whole on its track. Regions play parts of takes, and the take lanes in the audio region editor choose which parts. A MIDI region keeps up to 8 previous takes of its own.

**Tape strip.** Dusk Studio's timeline canvas.

**VCA compressor.** A compressor with a Voltage-Controlled Amplifier as the gain element. Clean and predictable; Multi-Comp 2's VCA has a threshold and a compression control and no attack or release control.

---

*Dusk Studio — a portastudio for the desktop.*
