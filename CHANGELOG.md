# Changelog

All notable changes to Dusk Studio. Format loosely follows
[Keep a Changelog](https://keepachangelog.com/). Pre-1.0 entries are
back-filled from `git log`; once tags exist this file is the
canonical source.

## [0.18.0] - 2026-12-30

### Added

- **Appearance.** Choose **Dark** or **Light** in Settings. In Light mode,
  use the colour picker or enter a hex value to preview the background
  on the console, menu bar row, transport bar and Settings. **Reset colour**
  restores the soft blue-grey. The channel EQ and its graph, console menus,
  the track input selector, the insert picker, hardware insert dialog, bus EQ
  and aux sends follow the theme, and so does the timeline, expanded or
  collapsed into the mini timeline. The MASTERING and AUX stages stay dark.
  Recent Sessions and New Session use the saved theme at startup. It
  also applies to Keyboard Shortcuts, the audio and MIDI editors,
  the virtual keyboard, SFZ Manager, alerts, freeze and master export
  dialogs.
- **Channel noise gate.** Each channel has a **GATE** module between the
  insert and EQ. The horizontal threshold fader shows the input level in
  green while engaged, with separate **ATK** and **REL** knobs. A bypassed
  gate folds to its header in compact mode. The gate starts bypassed and
  saves its settings with the track. The compact strip shows the
  threshold fader when engaged. Click **GATE** to open all four settings.
- **Compressor sidechain.** Click the **SC** badge at the top right of a
  channel or bus compressor or **SIDECHAIN** in its editor to open a
  scrollable dropdown without dimming the editor. **SIDECHAIN**, **AUTO MAKEUP**
  and **BYPASS** sit at the top right of the editor. You can also right-click
  the **COMP** header and choose **Sidechain**. The list names each track,
  such as **6: Drumloop**. A track feeds the detector after its
  insert, gate, EQ and compressor, so it can drive another compressor while muted
  and its fader moves leave the sidechain level alone. Choices that would
  create a loop are unavailable. The badge turns red with the source track's
  number, the editor's button turns red and names the track, and
  **SC Listen** plays what the engaged compressor hears.
- **Playing the piano roll keyboard.** Clicking a key on the keyboard at the
  left of the piano roll plays it on the region's track, at velocity 100 and
  on the channel the status bar shows. Holding the button sustains the note,
  dragging plays each key the pointer passes, and letting go anywhere ends it.
  The note plays through the track's instrument and strip with the transport
  stopped or rolling, even with **IN** off, and is never recorded or added to
  undo.
- **Live MIDI recovery.** Recording writes current and completed MIDI passes to
  recoverable `.recording.mid` checkpoints without adding audio-thread work.
  A checkpoint is rewritten only when a note or controller has arrived, about
  once a second at most, and stays until its finished take reaches disk. One
  that cannot be written never stops a save; it is retried, and with **MIDI
  Merge** off a loop pass older than the previous takes its region keeps is
  lost at quit if neither its checkpoint nor its take file was written. A
  take file, checkpoint or track file that cannot be written is reported in
  the status bar. First Save carries privately owned checkpoints from an
  unsaved session into its saved folder, and a private folder left empty is
  removed.
- **MIDI recovery files.** A session's MIDI no longer lives only inside
  `session.json`. Each recorded MIDI pass is written to the session's
  `midi/takes/` folder as a Standard MIDI File when it commits, every pass of
  a loop take included. Opening a session, every save and every autosave
  write each MIDI track to `midi/tracks/`: a playing file with the regions
  that play and, when the track has muted regions or previous takes, a takes
  file with those. Take and track files are written on a thread of their own
  and never replaced. On a volume that can neither rename without replacing nor make
  hard links, such as an exFAT drive on macOS, that holds for Dusk Studio's
  own writes only, and the same goes for session backups. Importing a
  track's playing file at the start of the timeline puts its notes back
  where they played.
- **Session backups.** Every save also keeps a copy of `session.json` in the
  session's `backups/` folder, named by the UTC second it was saved in, and a
  `session.json` changed outside a save is kept there before a save replaces
  it. Dusk Studio keeps the 20 newest and the newest of each of the last 30
  days. Opening a backup with **File > Open...** saves it as `session.json` at
  once, unless no copy of the file it replaces can be kept. Save As takes
  `backups/` and `midi/` along.
- **Session won't open.** A session whose `session.json` is missing, cannot
  be read, is damaged or cannot be brought up to date raises an alert that
  says why, offers the session's autosave and newest backup, and names its
  `midi/` folder. The one chosen is saved as `session.json` at once, unless
  no copy of the file it replaces can be kept, which the alert says. A
  backup that fails too offers the next older one. A session saved by a
  newer Dusk Studio raises its own alert. Before, a failed open only showed
  "Load failed" in the status bar. A folder opened from the command line or
  a file manager that holds a session's files but no `session.json` opens
  into this alert. Any other folder without a `session.json` is still
  ignored.
- **Recording and mixing settings.** A track recorded with PRINT on now has
  two sets of channel settings, for the phase switch, insert bypass, gate, EQ
  and compressor. The ones it was recorded through are on the channel while
  **ARM** and **PRINT** are lit in RECORDING, where they act on your input
  alone, so a retake or a punch-in matches the first take. The ones it is
  mixed with start out clean and act on the printed take once, in MIXING, in
  bounces, stems and FREEZE. The session saves both. **PRINT** stays on an
  armed track that holds takes, so you can switch it for a retake; the button
  is **FREEZE** once the track is disarmed, and its tooltip says which
  settings the channel shows.
- **Stalled plug-in count.** The DSP readout ends in `STALL n` when a plug-in
  that stopped responding held a block up for seconds: one that kept a
  Multicore DSP thread busy for more than 2 seconds, or one the audio thread
  was still running after about 3 seconds. A terminal line says which. The
  count turns the readout amber, and the double-click that resets the other
  counters resets it.
- **PHASE switches off.** The **PHASE** header's status light is a switch,
  on by default and saved with the session. Off, nothing is analysed, the
  readings blank and **Mono** is released and greyed out; held minima and
  warnings are kept. Switched on again it starts a fresh analysis window. Lit,
  the light is green with a reading and amber while it waits for one.
- **Experimental native Wayland for source builds.** A source build with
  shared Wayland embedding support can run its main window without Xwayland
  when started with `DUSKSTUDIO_NATIVE_WAYLAND=1`. X11 plug-in editors still
  need Xwayland and open in separate windows. The release downloads keep
  using Xwayland.

### Changed

- **Compact channel strips.** A single PAN row gives the fader and LED meter
  more height. The peak reading is centred directly under the meter.
  Compressor and automation choices open in dropdowns attached to the strip.
- **The MASTERING page draws in DAF.** The waveform, transport, loudness
  readouts, target picker, export menu and export progress dialog use the same
  UI framework as the processing panels. Lists stay over the panels and close
  together when a press lands outside them.
- **The console draws in DAF.** The channel, bus and master strips are one
  DAF view, and the old console is gone. Opto, FET, VCA and Digital have their own
  faces, and buses and the master show the Bus face. The console scrolls
  horizontally when the strips need more room and exposes its controls to
  screen readers through AccessKit. Resting the pointer on a control shows a
  tooltip that says what it does. If its window cannot open, Dusk Studio
  says so once with **Console unavailable** and tries again when you resize
  the window. Building the app now needs DAF and the native UI.
- **VST3 uses Dusk Studio's own host.** Opening an older session migrates VST3
  inserts and their saved component and controller state, on tracks and on
  AUX lanes. **Browse file...** opens VST3 plug-ins in the same host. A slot
  whose saved state cannot be read opens offline with its reference and state
  available for the next save. Controller-only state written by 0.18 is
  readable starting in 0.18.
- **Channel and master EQ.** Channel strips offer the Clean EQ type and
  open the corresponding Multi-Q 2 editor, which switches between **CLEAN**
  and **BRIT** with the two buttons at its top left. The master program EQ uses
  Multi-Q 2's Tube core and opens its Tube editor. The Tube editor's curve
  follows the EQ's response at the session sample rate. With **Effect
  Oversampling** at 1x or 2x it delays the master by 69 samples at 44.1 and
  48 kHz, engaged or bypassed.
- **File > New from template starts a new session.** It asks to save
  unsaved changes, then for a folder, and creates the session there with the
  template's tracks, the way **New** in the Startup dialog does. The session
  you had open is left alone.
- **Every compressor is Multi-Comp 2.** The channel, bus, master and
  mastering compressors use the Multi-Comp 2 v1.0.0 DSP with Studio's
  sidechain controls and 24 dB Auto Makeup range. A channel strip offers
  Opto, FET, VCA and **Digital**. Digital adds adjustable knee, attack,
  release and adaptive release. Lookahead stays at 0 ms to keep tracks
  aligned. The buses and master use Bus mode and the mastering chain
  uses Multiband. **COMP** on a strip, a bus or the
  master opens the plug-in's own editor, which replaces Dusk Studio's old
  compressor panels. The strip knobs use the plug-in's ranges, readouts and
  defaults. On a bus and the
  master only the threshold engages the compressor. VCA attack, release,
  soft knee and detector are gone, as Multi-Comp 2's VCA has none, and so is
  negative make-up on the buses and the master, which runs from 0 to 20 dB.
  The plug-in's settings drawer is not offered, so its settings stay at the
  plug-in's defaults.
- **The multiband compressor's panel.** On the MASTERING page the multiband
  compressor has a panel of its own in place of the plug-in's. A band
  display from 20 Hz to 20 kHz shows each band's stretch in its colour, its
  gain reduction on a 0 to -20 dB scale and the three crossovers, which drag
  sideways and sit where the compressor plays them. Below it the four bands
  sit side by side, each with **ON**, **S** and **BYP** and its **THRESH**,
  **RATIO**, **ATTACK**, **RELEASE** and **MAKEUP** dials, and **MIX**,
  **OUTPUT** and **AUTO MAKEUP** run along the bottom. The last two bands
  that are on stay on, and switching a band off clears its solo. **S** is
  unavailable on a band that does not play. A double-click resets a dial or
  a crossover, and Cmd-click on macOS or Ctrl-click elsewhere types a value.
  Only the **MULTIBAND COMP** header engages the compressor. The **PRESET**
  picker sits under the header, and its list opens inside the panel with
  every preset showing. Picking the name it shows applies that preset again,
  and it reads **Select preset...** again once another session opens.
- **Compressors run at the plug-in's own 2x.** Every compressor runs
  Multi-Comp 2's own 2x oversampling, whatever **Effect Oversampling** is set
  to, because that is where its sound was matched to the plug-in. At 1x
  Effect Oversampling an engaged strip compressor costs about a tenth more
  CPU than the old one did at 48 kHz, and a third less at 96 kHz. A
  compressor that is off is not run at all and costs nothing.
- **Compressor latency only while it is needed.** Multi-Comp 2 delays the
  signal by about 73 samples at 44.1 and 48 kHz and 79 at 96 kHz. The
  strips, the buses and the master each carry that delay only while one of
  their compressors is engaged, on every path through them so the tracks
  stay lined up, and drop it once the transport is stopped with all of them
  off. Switching a compressor in or out while playing never moves the
  timing. Bounces and freezes trim the delay out.
- **MIDI bindings.** Controller presets can select a source bank with CC 0,
  restrict a mapping to a MIDI input and adjust the response curve. The
  TASCAM DP-24 preset maps fader and pan for 24 tracks and the stereo master fader.
  Export writes version 4 to keep plug-in mappings for each bank.
  Presets from versions 1 through 3 still load.
- **Session format 19.** Saves and autosaves protect the mark on takes
  recorded with PRINT, a track's recording and mixing settings, the active insert,
  banked MIDI bindings and Digital compressor settings from older readers. Sessions store
  Multi-Comp 2's settings for every compressor, the mastering multiband's
  band settings included, which were
  lost when a session was reopened before, along with the channel EQ's
  Clean controls and shelf or bell switches and the master EQ's midrange.
  Sessions from earlier versions open with their compressor settings
  converted to Multi-Comp 2's controls. The conversion keeps the settings as
  closely as the new controls allow rather than matching the old sound, so
  an older mix can sound slightly different. A channel EQ band's saved
  frequency is its knob's marking, where it was the frequency the band
  played. Dusk Studio 0.16 cannot open a session saved by 0.18.
- **Strip EQ knobs as on 4K EQ 2.** The channel EQ's band frequency and Q
  knobs, on the strip and in the editor, travel as 4K EQ 2's do: they pass
  through the settings the console was measured at, one at every twentieth
  of their travel. The Q knobs turn the other way: 3 at the left end and 0.5
  at the right, so turning one clockwise widens the band. The band frequency
  knobs carry the console's markings and play them as the plug-in does, so
  the same setting reads and sounds the same on both: a band plays where
  measurements of the console put its marking, which differs from the
  marking and between E and G. LM at 1 kHz peaks near 800 Hz with E and near
  590 Hz with G. A new strip's bands start on the plug-in's defaults, LF
  200 Hz, LM 1 kHz, HM 3 kHz and HF 8 kHz, with each knob straight up. MIDI
  and control surfaces move the markings. Sessions from 0.14 to 0.16 open
  with each band on the marking that plays where it played, or at the end of
  its knob when no marking reaches that far.
- **Built-in units at their plug-ins' newest versions.** DuskVerb 2, Tape
  Echo 2, Tape Machine 2 and Sunset now build from DuskVerb 2 1.1.0, Tape
  Echo 2 1.1.0, Tape Machine 2 1.0.14 and Sunset Circuits 1.1.0. DuskVerb 2
  gains nine engines, **Nonlinear**, **Room**, **Chamber II**, **Vintage
  Plate II**, **Hall II**, **Compact Plate**, **Studio Plate**, **Modulated
  Hall** and **Auditorium**, four Nonlinear presets, 21 factory programs in
  seven new families, and **MIX LOCK**, which keeps Dry / Wet and Bus Mode
  where they are when a preset or **INIT** is recalled. Ten of its earlier
  factory presets play on the new engines and it uses less CPU. Its editor
  is smaller, and **FREEZE** shows only on the engines that have a tail to
  hold: it is hidden on Reverse, Nonlinear and every new engine but Compact
  Plate. Tape Echo 2 gains a **NOISE** knob, which raises its hum and hiss by
  up to 60 dB, and a **HUM** switch for 60 or 50 Hz mains. Its echo, tape and
  spring reverb are refit to measurements of the original unit and it needs
  about a third of the CPU: a session that uses it opens with the same
  settings and sounds different. Sunset reports the same 13 samples of latency
  at every **Oversampling** setting, where it reported none at 1x and more at
  4x than at 2x. The DuskVerb 2 and Tape Echo 2 editors show the version that
  is built in, where they showed 0.1.0 and 1.0.1 whatever it was. Tape
  Machine 2 uses less CPU, morphs over about 60 ms when the machine, the
  speed or the calibration changes, loads a preset without a burst, makes
  Gain Link the exact inverse of Input and aliases less on hot presets. Its
  latency goes from 56 to 87 samples at 44.1 and 48 kHz and is the delay of
  the path it runs, on every signal path: Thru and the plug-in's own Bypass
  hand back the input delayed by as much, after a morph of about 45 ms, so
  switching to them never moves a track against the rest of the mix. Five of
  DuskVerb 2's presets are retuned.
  A MIDI binding on DuskVerb 2's **Algorithm** or on a Sunset mod-matrix
  destination covers the plug-in's longer list of choices, so a controller
  value that picked one engine or destination in 0.16 can pick another:
  re-learn or re-map such a binding.
- **Plug-in and DAF pins.** CI and release builds take DAF from the commit
  in the new `DAF_REV` file instead of the tip of DAF `main`, so a DAF merge
  no longer changes what Dusk Studio builds. A build from a git checkout on
  Linux or macOS warns, when it configures and every time it builds the app
  or the tests, if `DONOR_REV` lacks the newest release tag of a plug-in
  built into Dusk Studio or `DAF_REV` is behind DAF `main`, and names what is
  missing. Configure also warns when the local DAF checkout is at another
  commit. The release workflow runs the same check, `scripts/check-pins.sh`,
  and stops on a pin that is behind. `-DDUSKSTUDIO_PIN_CHECK=OFF` turns the
  warning off.
- **Folders that hold a session's files.** Save As and **New** refuse a
  folder that holds a `session.json`, an autosave, notes, a `midi/` or a
  `backups/` folder, or LV2 plug-in files in `state/lv2/`, where before only a
  `session.json` counted, and a new Untitled session passes over a folder with
  any of the last three as it already did one with a session, an autosave or
  notes. The first save of a session you had never saved moves its MIDI
  recovery files out of its `Untitled` folder.
- **Times in Recover from autosave?** The autosave's and the saved session's
  times are shown in local time to the minute, as in `2026-11-08 14:30`, as
  the **Session won't open** alert shows them.
- **An idle mixer lets the CPU rest.** Multicore DSP woke every worker thread
  for every block, whatever the tracks had to do. A block now goes to the
  workers only when two or more tracks have work, and wakes one worker for
  each busy track past the first, up to all of them, while the rest sleep.
  With one busy track or none the audio thread runs it alone and every
  worker sleeps. Waking a worker no longer takes a lock on the audio thread.
  The thread that sends MIDI out and the thread that writes recordings to
  disk sleep as well, until an output is open or a take is recording. On an 8-core machine
  at 48 kHz with a 512-sample buffer, a stopped session with nothing
  monitored wakes those threads about 2,000 times a second less. A track
  with no plug-in on it that is muted or has no input also costs the audio
  thread about a twentieth of what it did. An LV2 plug-in's worker thread
  sleeps until the plug-in queues work for it, where it woke about 50 times
  a second.
- **Silent instrument and insert tracks rest.** A MIDI track with an
  instrument, or an audio track with an insert plug-in, ran its EQ,
  compressor and oversampler on every block, sounding or not. The plug-in
  still runs every block. Once what it puts out has been silent for the
  strip's tail, the rest of the strip sleeps until the next sound. Sixteen
  instrument tracks with no notes playing cost the audio thread under a third
  of what they did. A compressor that has been working runs on through the
  silence until it has let go, so the next phrase meets it as it does in the
  plug-in: about a second and a half in VCA, seven or eight in Opto and up
  to about twenty in FET. The same holds for an audio track between regions
  and for a bus.
- **Hidden views rest.** The tape strip while the timeline is collapsed, the
  MASTERING page and its overview while another stage shows, and the
  transport bar's display on the stages that do not show it stop their
  refresh work until they are shown again.
- **One dialog for the timeline's prompts.** Naming a marker, labelling a
  region and setting a tempo from a right-click menu open the same dialog as
  a double-click, in the theme you use.
- **Waveforms are ready when the timeline opens.** Regions no longer fill in
  one after another once **TIMELINE** is expanded. Dusk Studio reads their
  waveforms while it is collapsed, after a session opens and after each edit.
- **A still console stays still.** The VU meters, gain-reduction meters, level
  meters, peak readouts and section lights repaint only when what they show
  has changed, so a stopped console with no input no longer redraws them 30
  to 60 times a second. Meters on a console page or view that is hidden rest
  until it is shown again, and Dusk Studio's own timers run from one shared
  tick. The mini timeline rereads the regions twice a second, at once when a
  region is added or removed or a marker changes.
- **Native panels and editors draw only when something changes.** The mini
  timeline, the MASTERING page and its panels, the piano roll, the virtual
  keyboard, the startup window, the audio editor, the audio settings, the
  SFZ Manager, the aux lane's built-in unit panel and the editors of every
  built-in plug-in draw when the pointer moves over them, on a click, a key
  or a window resize, and when what they show changes. Otherwise they draw
  four times a second. Before, every one drew 60 frames a second, so the
  mini timeline kept the main window rendering with the transport stopped,
  and the startup window left open took over half a CPU core on a software
  renderer, where it now takes about a twentieth.
- **One green for "in".** A lit status light or switch said "in" in a
  different colour on each section: gold on a strip's compressor, powder
  blue on a bus's and the master's, tan on the tape, violet on the compact
  AUX button, blue on the mastering EQ, red on the limiter. Every section
  header lights the same green, on the console and on the MASTERING page,
  where PHASE keeps its amber while it waits for a reading. The EQ editors'
  on/off switches and the MASTERING page's **AUTO MAKEUP** light it too, and
  in Multi-Comp 2's editor **AUTO MAKEUP** lights green and **BYPASS** red.
  **IN** and **PRINT** light that green, where they lit cyan and gold;
  **ARM** keeps record red. Off, the three
  read the same grey, where **ARM**'s red label looked armed. A green dot
  and underline mark the selected EQ type below the header. An insert's
  light stays dark on a hardware insert patched to no channel, where it lit
  as if the insert were in. The EQ, COMP and TAPE headers lose the outlined
  pill they drew inside their section's own box. At the eight-strip width
  the Opto and VCA controls sit in the middle of the compressor section,
  where they sat at its top.
- **The channel EQ panel.** The pass filters sit above four rows of
  colour-coded knobs, from **HF** through **HM** and **LM** to **LF**.
  Compact strips show one band at a time. With the timeline closed, the
  graph starts hidden. Use the curve button to show it where space allows.
  Opening the timeline shows a graph preview when it fits. The graph draws
  the combined response as one line, with a dot at each adjusted band's
  frequency.
- **Console finish.** The buses and master sit closer together. Light
  mode gives them darker outlines. EQ, COMP and AUX names centre where
  they fit. Channel compressors have an Opto, FET, VCA and Digital dropdown beside
  **COMP**, and the
  full and compact faces show gain reduction on a row of lamps that fall
  back as the compressor releases. Compact strip buttons have matching
  corners and the insert lines up with the other module rows.
- **The master's tape controls open from the start.** **SWISS** and
  **AMERICAN** sit in a row directly under the **TAPE** header, as the EQ
  type sits under a track's EQ header, and stay there when **-** folds the
  rest of the controls away. Compact mode is unchanged.
- **DSP readout colours.** The readout turns red only for a backend xrun, a
  stream disruption the audio backend reported. An engine overrun on its own,
  load above 85% or a realtime warning turns it amber, since device buffering
  can absorb a late block.

### Fixed

- **MIDI takes could lose notes and controls at Stop.** With MIDI Merge off,
  playing a note again before releasing it keeps both attacks. Long takes
  retain controller events as the queue drains, and a note held through a
  whole loop pass reaches its take file even after that pass leaves the
  region's history. If the input queue overflows and events are lost, the
  track's checkpoints stay available for recovery.
- **Opening a backup or autosave could discard a new take.** If you record
  from a controller or make another edit while the recovery prompt is open,
  you get a chance to save that work before switching sessions. When
  reopening the current folder with an autosave, use Save As to keep both
  versions. Open and New also keep edits made while choosing a folder.
- **A failed Save As could delete another program's file** if it took the
  place of a copy in the new folder. The rollback checks which file it owns.
- **LV2 files needed by a backup could disappear** when its JSON used
  escaped characters. Dusk Studio also keeps older files when a saved
  state cannot be read.
- **An offline mix or master could be silent** with the main output set to
  a pair other than 1-2. A realtime bounce from MASTERING could also play a
  fragment of the earlier mix when it ended. Starting a render during a
  recording is refused so the take can finish.
- **The transport could spoil a running render.** Pressing **Space** during a
  master export stopped the player, and the rest of the file was silent. File >
  Mixdown started a second render on top of the first. While a render runs,
  the transport, undo, stage and bounce commands now wait, from the keyboard,
  the menus, control surfaces and MIDI bindings alike, and a render whose
  playback is disturbed anyway fails and leaves the earlier file in place.
- **Bounce stems could overwrite a file it had not asked about.** A track
  armed from a control surface while the overwrite question was open added its
  stem to the bounce, over any file of that name. The question now comes back
  with the new file in its list.
- **A render could replace a file it had not asked about.** One that another
  program put under a bounce's, stem's or master's name after the question, even
  one of the same length and time, or changed since, was replaced all the same.
  So was the mix a master is rendered from, when the name became a link to it,
  and with two stem names leading to one file the second stem replaced the
  first. Each stops the render now, and every file stays as it was. So does a
  bounce or export over a take that a track of the session plays.
- **Don't Save could delete the only copy of recovered work.** With an autosave
  opened that could not be saved as `session.json` yet, quitting or opening
  another session without saving deleted it. It stays now, and the session
  offers it again.
- **Recovery could roll back a session from a newer Dusk Studio.** With an
  autosave beside it, **Recover from autosave?** came before the version was
  checked, and recovering replaced the newer `session.json`. So did opening
  that autosave, or an older backup from the folder, and saving. The session is
  left alone now, and the alert says to upgrade.
- **An answer could go to the wrong session.** With another session opened from
  the file manager while Dusk Studio asked about a bounce, an export or a failed
  save, the answer acted on that one. It does nothing now.
- **A MIDI take could shorten or drop what it was recorded over.** A take
  longer than the one recorded over it lost its end from the region's previous
  takes, and an event less than a tick from a punch that was off the grid
  could vanish from both the region and its takes. So could the end of a
  previous take when the punch-out fell within a tick of the region's start.
- **Cleanup could delete files of another session.** With `audio/`,
  `audio/freeze/`, `backups/` or `state/` linked to another session's folder,
  Clean out, unfreezing, backup retention and the save-time cleanup of LV2
  files counted that session's files as their own. They leave linked folders
  alone now, and Clean out says why. A save no longer puts an LV2 plug-in's
  files into another session's folder either: it names the plug-in and asks.
  Opening such a session changes nothing there: its LV2 plug-ins read copies.
- **An LV2 editor could show a preset that was never heard.** Picking one in
  the plug-in's own editor, DuskVerb 2's for one, sent a message too long for
  Dusk Studio to pass on. It arrives now and counts as an edit, and a save
  right after it keeps it.
- **A plug-in could fall back to an earlier setting.** An LV2 or VST3 insert
  that is bypassed or asleep takes nothing in while its editor goes on sending.
  A long drag, or presets tried one after the other on a quiet aux, could send
  more than Dusk Studio kept waiting. The newest moves were lost, and the
  plug-in played and saved the older ones. The last value of every control
  arrives now. A VST3 or CLAP plug-in also lost a change made at the moment it
  failed to process, and is given that one again.
- **A knob or a preset could undo the other.** In an LV2 insert that was
  bypassed or asleep, a knob turned after a preset was picked, or turned back
  to where it had been, could be missing from the save and from the sound. Of
  two LV2 presets picked one after the other the first could win. A VST3 preset
  picked in such an insert lost to a knob that a MIDI controller or the editor
  had moved before it. What you set last is what the plug-in plays and saves
  now.
- **A VST3 plug-in's editor could show less than the plug-in did.** In Dusk
  Studio's own host its meters stood still unless the plug-in fed them itself,
  and a control that a MIDI controller moves stayed where it was on screen. A
  new latency that a plug-in built like Dusk Audio's reported went unheard, so
  a track with an older Tape Machine 2 played out of step with the others once
  you bypassed the machine in its editor. All of it arrives now.
- **A VST3 control could show a different value from the one saved.** This
  happened when a plug-in corrected a setting during Save or a preset followed
  a program change before the editor caught up. The next change could also
  leave the session marked as saved.
- **VST3 synths missed polyphonic pressure and program changes.** Dusk Studio
  recorded them and played them back, but its VST3 host passed neither on, nor
  SysEx from a keyboard. All three reach the synth now.
- **A save could leave out a plug-in's change without a word.** A CLAP, VST3,
  LV2 or Audio Unit plug-in that failed to return its settings was saved with
  the earlier ones, and the change counted as saved. So did a change the plug-in
  refused, as a VST3 that could not be restarted may. The save names the plug-in
  and asks now, as it does for one in the sandbox. A plug-in that went offline
  because it could not be restarted is saved with the settings it has, unless it
  refuses a change made since.
- **Clone Track could leave out the last plug-in edit.** One the plug-in had
  yet to take in, such as a change made while the insert was bypassed, was
  missing from the clone. A clone whose plug-in refused the settings played at
  its defaults, and the next save stored those. It is offline now and keeps the
  settings. If a plug-in on either track cannot supply its current settings,
  Dusk Studio stops the clone before it can lose an edit on the destination
  that Undo would need to restore. An LV2 plug-in that keeps files with the
  session, such as a looper, could be offline in the clone, which has copies of
  its own now, also when the plug-in is not installed. Undoing a clone over an
  insert that was offline because its settings could not be read brought the
  plug-in back at its defaults and dropped those settings. It comes back offline
  with them now.
- **Changing sessions could leave an export open on a hidden page.** A
  finished export now closes when another session opens. A browser left
  open in the previous session can no longer load or render the new mix.
- **A plug-in could take over a hardware insert.** Saving and reopening a
  track or aux lane keeps the selected hardware route. Its label, menu and
  controls follow that route even while the previous plug-in is loaded.
  Removing the hardware leaves the track's slot empty. Switching back to
  a plug-in stops the warning about that hardware on an offline bounce.
- **Refusing an instrument could discard the previous effect.** The
  picker keeps the previous insert when it can tell before loading that
  the chosen plug-in is the wrong kind. Changing between audio and MIDI
  cancels incompatible picks and protects inserts still being restored.
- **Banked MIDI Learn could move the first knob on the plug-in.** It now
  learns the control you touched on the track you clicked. Opening an old
  built-in preset updates the knob assignment for its bank alone. If the
  audio device has yet to start, a binding import or export that could mix
  up the old and new knobs asks you to try again once it starts.
  Moving tracks, Undo and Redo also wait if the move could change which
  controls those bindings drive.
- **Clone Track could bring back a previous insert.** Cloning before the
  next save now keeps the plug-in you picked. If a new plug-in failed to
  load and left the slot empty, the copy also leaves it empty. If a plug-in
  is still loading, wait for it to finish and try the clone again.
- **An insert could go missing before the audio device opened.** Save and
  Autosave keep built-in units on tracks and aux lanes. Clone Track and
  Undo keep the inserts that are waiting for the device. Opening an older
  preset keeps its MIDI knobs on the same controls and leaves the session
  clean until you make an edit.
- **A soundfont could finish loading over a cloned insert.** Cloning onto
  the track cancels that load. A pick refused because the track is not ready
  or the plug-in is the wrong kind lets the soundfont finish loading.
- **An old plug-in could return on another computer.** Choosing a new
  plug-in on a track or aux lane could leave an unavailable effect in
  the saved session, even if the slot appeared empty. Opening the session
  on a computer that supported the old effect could bring it back.
- **Clone Track could lose an insert when a session changed computers.** A
  plug-in format unavailable on the second computer could leave the old insert
  on the destination track. It could then play instead of the copy on the
  first computer. A build without LV2 support now stops the clone if either
  track has an LV2 insert, so it can keep the files needed for Undo.
- **An LV2 plug-in could come back with another file.** Two files of one name
  from different folders could change places in it at the second save, and a
  duplicated track could take the wrong one of them. Cloning an offline
  looper over another could also bring back the destination's old loop when
  both used the same file name.
- **An LV2 plug-in's own file could drop out of the session.** A file it had
  written again, such as a new loop, could be missing after the session was
  reopened and saved a few times. With a file in a folder of the plug-in's own,
  every save after a reopen failed for that plug-in.
- **A bounce finished with notes missing when a soundfont lost a sample.** A
  sample that could no longer be read, on an unplugged drive for one, or whose
  file had become shorter, cut its notes short without a word. So did a read
  that failed only once. A sample that failed to open while its instrument
  loaded played wrong, or closed Dusk Studio on the first note, and one that
  was missing when it loaded, or had nothing left behind its header, left its
  notes out. The render now stops and names the track. The soundfont editor
  names files that are missing, those a damaged `.sf2` does not hold and those
  an `.sfz` includes among them, and a bounce, mixdown, stem bounce or freeze
  asks before it goes on without them or without a soundfont that is offline.
- **A bounce finished without a take it could not read.** With a take's file
  gone, or on a drive unplugged part way through, the render was silent there
  and replaced the earlier file. It stops now and names the track.
- **A bounce finished without a plug-in that dropped out.** One that crashed in
  its sandbox, refused the render's sample rate or block size, failed while it
  played, or was bypassed for being slow part way through was left out of the
  rest of the file without a word. So was what an LV2 plug-in plays from a file,
  such as an impulse response, once that file had gone. The render stops now and
  names the track, and an alert names the file. An offline render waits for a
  slow plug-in instead of bypassing it, and no render starts while a plug-in is
  still loading.
- **A failed render's reason was cut off.** The bounce, freeze and master export
  dialogs showed one line of it. All of it shows now, where the bar was.
- **Clearing a soundfont could freeze the window.** With a sample still being
  read from a drive that had stopped answering, Clear and unload waited for
  it. They no longer do.
- **Notes played live could get into a render.** A soundfont note that was
  still sounding when a bounce, freeze or stem render began carried on in the
  file. A key held then, on a keyboard or in the piano roll, silenced every
  note of an instrument that plays only the first of overlapping notes, and a
  pedal held or a wheel moved after **Stop** went into the file. A render starts
  with no note sounding and every controller at rest now.
- **Stop put a soundfont's own knobs back to where its file has them.** They
  went on showing your settings. Now they keep them.
- **Stop could drop out with a large soundfont loaded.** The reset it sends took
  longer than an audio block for an instrument of a thousand regions. It takes a
  fraction of a millisecond now.
- **The piano roll could show an empty grid after recording.** With a take
  recorded over the start of the region it showed, it could end up scrolled past
  the new take on Stop. It keeps its place on the timeline.
- **An SFZ file could close Dusk Studio.** The SFZ engine's internal checks were
  built into release versions and ended the app when one failed. A file that set
  CC 512, one past the last CC there is, was enough. The checks are left out now,
  and the engine ignores such numbers.
- **Some SoundFont instruments were silent.** Notes whose filter is wide open but
  has a resonance came out next to nothing. In the FluidR3 bank those were the
  hi-hats of the standard drum kit, the steel drums, the fiddle and the bright
  grand piano, among others. They sound now.
- **The MASTERING Target list could open twice.** At some UI scales, 80% and
  120% among them, the list closed and opened again a moment after a click, and
  a quick pick was lost. It opens once now.
- **SFZ and SF2 samples could end early in a bounce.** An offline bounce, stem
  bounce or freeze can run faster than the disk delivers samples, and a note
  that got ahead of it lost its tail the first time its sample played. Offline
  renders now wait for the samples.
- **A take recorded with PRINT on was processed twice.** Its file already held
  the channel's insert, gate, EQ and compressor, and playback, bounces and
  freezes ran it through all of them again. It now plays past the ones it was
  recorded through, in time with dry takes on any track. Takes recorded with
  0.17 development builds and earlier carry no mark and play as before. Tick
  **Recorded with PRINT** in the audio region editor's right-click menu to
  mark one. Printed and dry regions do not join into one, and a track with
  takes printed through its hardware insert does not freeze with the insert
  in.
- **Punching in on a track played silence before and after the punch.** The
  track being recorded was silent from the moment Record was pressed, count-in,
  pre-roll and post-roll included, so the part you were playing into was never
  heard. It now plays what it already holds up to the punch-in and again from
  the punch-out, on every loop pass too, whether **IN** is on or off, and on
  MIDI tracks as well. With PRINT on nothing of the old take gets into the new
  one.
- **A MIDI punch played together with the notes it was meant to replace.**
  With **MIDI Merge** off, a take recorded over part of a longer region left
  that region whole, so the old and the new notes sounded at once. The region
  now keeps its notes before and after the take, a pedal or bend held across
  it included, and the part between them becomes a previous take of the new
  region. A loop pass picked from a region's takes also ends with pitch bend
  and expression at rest, and no longer turns the volume to zero.
- **The metronome clicked before a punch-in with the button off.** The
  pre-roll, and the stretch from where Record was pressed to the punch-in,
  always clicked. Both now click while the metronome is on. With **C/I** on,
  the last bar before the punch-in clicks with the metronome off too.
- **Stray, missing and misplaced count-in clicks.** With the metronome off, a
  second count-in started with a click off the beat and the take's first beat
  could click. With no delay in the mix the first click was missing. After a
  tempo change the count-in was a bar of the song's first tempo. It is now the
  bar before the take, at the tempo the song has there, with one click on each
  beat.
- **The metronome clicked twice at a loop's start.** Every wrap added a click
  ahead of the one on the beat, and moving the playhead while playing added
  one where it landed.
- **A realtime mixdown from MASTERING gave no file.** File > Mixdown or Bounce
  in real time, for a session with a hardware insert, captured nothing there and
  ended in an error. The session plays and prints from any stage now.
- **A realtime stem bounce could crash as the audio device changed.** A larger
  buffer size taken just as the bounce began overran the memory it records
  into. A sample rate change at startup could also leave a mix or stems
  marked with the old rate. The bounce stops with an error now and leaves
  the earlier files.
- **A cancelled or failed render deleted the file it was to replace.**
  Cancelling a mixdown, bounce, stem bounce or realtime bounce, quitting
  during one or running out of disk space deleted the earlier file of that
  name, and **MASTERING** lost the mix it had loaded. A render now writes
  beside the file and replaces it only once it is complete, a stem set all
  together, and **MASTERING** has its mix back when you close a render that
  did not finish.
- **Clean out deleted audio that a saved copy of the session still plays.** It
  looked only at the session as it stood, so a backup, the autosave or the
  last save could lose recordings it needs. It now keeps every file one of
  them plays and says how many stay. It also finds freeze renders nothing
  plays any more, and refuses while a render or a DP-24/32 import runs, whose
  files it could have listed.
- **A later freeze replaced the audio an earlier save plays.** Every freeze of
  a track wrote the same file, so a session or backup saved while the track
  was frozen opened with the audio of whichever freeze came last. Each freeze
  now renders to a file of its own.
- **An older session backup opened with its LV2 plug-ins offline.** A backup
  from two or more saves back could not load an LV2 plug-in whose settings had
  changed since, and two failed saves in a row did the same to `session.json`.
  Every backup now opens with the settings it was saved with, and files an LV2
  plug-in stored in the session stay in `state/` for as long as a backup needs
  them, through Save As too. If they are gone the plug-in loads all the same,
  and a new **Missing plug-in files** alert names them.
- **Save As and LV2 plug-ins' files.** A sample or folder of yours that an LV2
  plug-in links to stays a link in the new session, as after any other save.
  Save As copied a linked folder whole and failed when a linked file was gone.
- **A plug-in or soundfont that failed to load on a channel said nothing.** The
  alert opened where the window does not show it, and the editing shortcuts
  stopped working until **Esc** closed it. A plug-in's editor that could not
  open on a channel, and one that failed on an aux lane you had left, did the
  same.
- **An alert hid the one before it.** A session with plug-ins offline and audio
  missing showed only the alert about the audio, and the other was never read.
  Alerts now wait for each other. A Record that no armed track could start
  raised two; it now raises one, which names the tracks and says that nothing
  is being recorded.
- **The first sound after a silence lost its attack.** A track whose audio
  starts later than Play had its first sound faded in over 20 ms, and so did
  a region that starts right where Play is pressed and the first sound of a
  mixdown, bounce or stem. Each now starts at its level, and the bus, aux
  return and master faders stand at their settings from a render's first
  sample. Playback that starts in the middle of a region still fades in.
- **Console input.** Closing a menu or editor clears the dimming immediately.
  If you dismiss an editor by clicking the dimmed area, the console may
  ignore a second click within 300 ms of that press.
- **Keyboard navigation in alerts.** Clicking beside a decision could
  send the next Tab to the main window. Tab now moves between the alert's
  buttons and Return activates the focused button.
- **MASTERING with a screen reader.** On Linux with AccessKit, the Target
  picker reports the selected preset and the compact module picker reports
  the selected module.
- **BRIT channel EQ.** Click **SHOW GRAPH** to see the track's live
  spectrum behind the white EQ response curve during playback.
- **Soundfont editor.** The console stays visible behind the editor. Program
  selection stays available when switching between instruments with and
  without ARIA artwork, even when the editor reopens before its first frame.
- **High frequencies in MASTERING.** At 44.1 kHz the flat EQ and the limiter
  below threshold each attenuated 20 kHz by about 1.14 dB. Wider filters keep
  both within 0.01 dB of unity there. Each adds 40 samples of compensated
  delay, for 80 extra samples in total. Bypass stays aligned with the
  processed signal.
- **Mixer fader release.** Manual fader moves stay visible on release even
  when the audio device has yet to publish a new level. Read and Touch still
  follow active automation lanes.
- **LV2 temporary folders after a crash.** A Dusk Studio or plug-in host
  process that was killed or crashed left its LV2 specification folder in
  the temporary folder. The next launch removes such folders. A folder
  another running copy still holds, or one with no record, is left alone.
- **A damaged session from an earlier version no longer crashes on opening.**
  A `session.json` saved by an earlier version, holding a value nested
  hundreds of thousands of levels deep inside a track, as only a damaged or
  hand-made file does, could run Dusk Studio out of stack while the session
  was converted. The track, bus or aux lane holding it now opens at its
  defaults, as it already did in a session saved in the current format.
- **A drop-down on the MASTERING page leaves every module up.** The loudness
  target list took the limiter and Phase off the screen while it was open,
  and in a compact window the module picker's list took the shown module off,
  though each list covered only a sliver of them. The page's lists now draw
  over the modules, which stay drawn and dim under them. Elsewhere, a list
  that would lie over a native panel or an open plug-in editor, such as on an
  aux lane panel, the MIXING page's mini timeline or a plug-in editor, opens
  above its picker, or over it, where a list below it would lie over one.
  Over its picker a list puts the current choice on the picker, so a second
  click there keeps that choice. A list left open in the multiband, limiter
  or Phase panel now closes at a click anywhere else on the page. It used to
  keep the keyboard, so **Space** did nothing and Down and Return could pick
  an entry out of sight.
- **File, View and Settings** leave the window at full brightness.
  Right-click menus dim the window. In both cases the console, mini
  timeline, MASTERING modules, aux lanes and their editors stay visible.
  Clicking outside the menu closes it without changing a control.
- **Bar 1 on the timeline's ruler.** The starting tempo was printed over the
  bar's number. A bar with a tempo marker now shows the tempo in its place.
- **Tempo prompts on the timeline's ruler.** They showed the tempo rounded to
  a whole number, so opening one on 96.5 BPM and pressing **OK** without
  typing changed the song to 97. They now show up to two decimals, and an
  unchanged tempo stays as it is.
- **Editors left over another stage.** **Cmd/Ctrl+1** to **4** with the
  master's tape editor, a channel strip's DuskVerb 2, Tape Echo 2 or Sunset
  editor, or the piano roll open changed the stage and left the editor and
  its dim over the new page until **Escape**. Changing stage now closes them.
- **Soundfonts that made no sound.** An SFZ or SF2 instrument loaded through
  SFZ Manager, **Browse...** or an opened session plays again. In 0.16.0 it
  stayed silent until the audio device restarted, for example after a buffer
  size change.
- **Takes recorded with PRINT on landed late.** A printed take is the
  channel's output, which trails its input by the channel's delay: the
  compressors' 73 samples at 44.1 and 48 kHz and 79 at 96 kHz while any
  channel compressor is engaged, the EQ at **Effect Oversampling** 2x and 4x,
  an insert plug-in's latency and the track's delay compensation. The take was
  placed as if there were none, so it played late and combed against a dry
  take of the same source. It now lands where the dry take does, and a punch
  window and each loop pass hold what was played in them. PRINT is read when
  Record is pressed, a take keeps the delay it started with, and at Stop a
  printed take ends that delay before a dry one.
- **A bus compressor jumped when its bus was heard again.** Unmuting a bus, or
  un-soloing another, while playing started the bus compressor again from
  rest, so the bus came back for a moment as loud as the compressor's gain
  reduction: 15 dB over its settled level on a bus compressed by 16 dB. The
  compressor now keeps the gain reduction it had while the bus was out.
- **A bus-routed track came back around its bus.** For the 20 ms a track
  routed to a bus takes to fade back in after a mute or a solo, part of it
  went straight to the master instead of through the bus, uncompressed by the
  bus compressor: 7 dB over the settled level on a bus compressed by 16 dB. It
  now fades back in through its bus alone.
- **Mastering multiband compressor on the audio thread.** It allocated
  memory in every block it processed, which the audio thread must never do.
  Multi-Comp 2, which replaces it, does not.
- **Recording after a device stop.** Opening another session before the
  stopped device's recording cleanup runs now commits the take to its
  original session, including its MIDI recovery files.
- **MIDI notes at playback and Stop.** Starting playback inside a region
  sounds its held notes at once. VST3 note tracking survives an audio-device
  restart, so Stop still releases the held keys.
- **Sustain at a loop boundary.** A sustain pedal the regions hold across the
  loop start is lifted at the wrap long enough to release the previous
  pass's notes, even with a one-sample audio block. Before, a VST3 synth
  could see the pedal stay down, and the notes piled up from pass to pass.
- **VST3 synth notes at Stop, and held keys at a loop wrap.** Stop gives each
  note a MIDI region was playing its own note-off before all notes off, so an
  instrument that ignores all notes off, as some VST3 synths do, still stops.
  A loop wrap, a seek or scrub while the transport rolls, and pressing
  **Play** end the notes and pedals the regions were playing. With **IN** on,
  keys you hold, your sustain pedal and the tails still ringing carry on
  across them, as does a key held on the piano roll keyboard, except a key or
  pedal a region plays too on the same channel. One that would have to end
  more than 48 of the regions' notes and pedals at once sends all notes off
  instead, which ends held keys too.
- **An LV2 plug-in whose state file cannot be read.** Saving or restoring an
  LV2 plug-in's state ended Dusk Studio when its `state.ttl` could not be
  read, as when a folder sat in its place or the disk failed. The read now
  fails cleanly and the plug-in keeps the state it has.
- **Plug-in host and scan children.** A sandbox or scan child builds only the
  plug-in format it was started for, so it starts in a few milliseconds
  instead of loading every installed LV2 bundle first, and on Linux its
  temporary folder is removed when the child ends. Before, a child that was
  killed left a `temp_*` folder behind.
- **Sandboxed plug-ins under load.** The sandbox child's audio thread ran at
  normal priority, so a busy machine could make a sandboxed plug-in miss its
  blocks. On Linux it now runs at realtime priority, the priority of Dusk
  Studio's own DSP threads, where your account's realtime limit allows it. On
  macOS and Windows it runs at the priority the system gives audio threads.
  On every OS the child flushes denormal numbers while the plug-in processes.
- **Starting and stopping the audio device.** On Linux the audio thread took
  a lock around every block, the one the device's start and stop take, so a
  start or stop on a busy machine could hold a block up. The PipeWire and
  ALSA audio threads no longer take that lock.
- **Leaving a hardware insert with Multicore DSP on.** For the 20 ms
  crossfade after a track switched away from a hardware insert, a Multicore
  DSP thread could write the insert's send to the device. Two tracks leaving
  inserts on the same outputs at the same moment then wrote them from two
  threads at once. Such a track now stays on the audio thread until its
  crossfade ends.
- **Dense MIDI into a plug-in.** A block with very many MIDI messages at one
  position, as a stuck controller or a burst at a loop boundary can send, was
  copied one message at a time into a sandboxed plug-in's buffer. At 2,048
  messages that took over 4 ms, more than a whole 64-sample block at 48 kHz,
  and now takes about 0.02 ms.
- **PipeWire graphs that change block size or rate.** When another
  application or a PipeWire setting moved the graph to a longer block, Dusk
  Studio went silent with the playhead frozen until the device was reopened,
  and a change of rate went unnoticed. It now keeps playing through a longer
  block and takes the new size once nothing plays or records. Notes played
  in from a MIDI keyboard and MIDI sent to other gear keep their timing to
  the sample through such a block, and no note is left hanging. A new rate
  stops the transport, restarts the engine at that rate and raises the
  **Sample rate changed** alert. On opening, it runs at the rate the graph
  really has.
- **Rate and block size picked on PipeWire.** With the PipeWire graph held
  at another block size, the block size you picked in the audio settings was
  not saved: the graph's was, and the next launch asked for that. The rate
  and block size you pick are now what is saved, even when the graph runs at
  others. The **Sample rate** and **Buffer size** lists show the saved one
  and name the running one beside it, as in **48000 Hz (saved; now running
  44100 Hz)**; picking the running one saves it. **Run Self-Test...** puts
  back the rate and block size you chose. Opening a session updates the
  saved rate only if PipeWire adopts the session's rate.
- **A muted track's fade back in.** A muted or soloed-out track whose chain
  keeps running, as on an armed track with **PRINT** on or a MIDI track with
  an instrument, never finished its 20 ms fade to zero, so it faded back in
  from a level that depended on the block size. It fades in from zero like
  every other track.
- **macOS: the file browser with a share or disk mounted.** With a network
  share or an external disk mounted, the first file browser raised the
  system's volume prompt with no explanation under it, and the window did
  not react until it was answered. The prompt now says why Dusk Studio asks,
  and the browser's panel opens at once, shows its folder when you answer
  and can be closed while it waits.
- **Rate-limit notice.** When an online SFZ repository is rate limited, a
  reset time that has already passed, or lies more than a day away, reads
  "Try again later." instead of a clock time.
- **Web links dropped on the tape strip.** A link dragged from a web browser
  is ignored, even when its address ends in `.wav`, instead of ending in an
  "Unsupported or unreadable audio file" alert. Only existing local files
  import.
- **Pointers added after launch.** On X11 and XWayland, clicks from a mouse or
  tablet plugged in after Dusk Studio started now work.
- **File drops that lost their files.** A drop is no longer lost when the drag
  source leaves before it sends the file list, and a source that leaves
  without ever sending it hears back within three seconds instead of waiting
  on its own timeout.
- **LV2 bundles loaded twice.** Dusk Studio no longer loads every LV2 bundle a
  second time at startup, which filled the log with "Reloading plugin"
  warnings, and its native LV2 scan loads a bundle that two search folders
  reach once. On Linux and macOS, a custom plug-in folder that is also a
  standard LV2 folder is searched once, and **Scan plugins** no longer loads
  every LV2 bundle again. On every platform, scanning again in the same
  session loads only the bundles a custom folder has gained.
- **LV2 plug-ins installed by the distribution.** On openSUSE and Fedora, LV2
  plug-ins installed in the system's `lib64` LV2 folder, such as the
  distribution's sfizz, were missing from the plug-in picker. Dusk Studio's
  LV2 host now uses the system's LV2 library and its standard folders, so a
  scan finds them. The Linux download needs the `liblilv-0-0` and
  `libserd-0-0` packages.
- **Rolling seeks at 192 kHz.** After a seek or Play every track refilled its
  playback window in the same audio block, and the read burst that started
  could stall the CPU for 2 to 3 ms, past a 192 kHz callback's deadline. Each
  track now starts its window at its own phase, so the refills spread over
  about 125 ms.
- **SFZ pack descriptions.** The SFZ Manager joined a pack's two
  descriptions with a space, so they ran together or repeated a sentence.
  The second now starts its own sentence, and a description the other one
  already contains is left out, even when its letter case differs. Both
  rules hold for Greek, Cyrillic, Chinese and Japanese text as well as
  English.
- **Full-width characters in SFZ pack names.** The SFZ Manager drew "?" for
  characters its font lacks, such as the full-width brackets in
  `Model（sfz）`. Full-width letters, digits and punctuation now show as
  their plain forms, so that name reads `Model(sfz)`. Characters with no
  available font show the Unicode replacement mark instead of "?".
- **SFZ program names with "##".** The SFZ Manager's **Program** list and
  its closed preview cut a program name or file path at "##", so
  `Piano ## Soft` read `Piano`. Names now show in full.
- **Audio device names with "##".** Audio Settings now shows the complete
  device name in the Output and Input lists and their closed previews.
- **Dusk Studio's own MIDI ports.** On Linux the MIDI input and output lists
  offered Dusk Studio's own ports, so its MIDI output could be routed back
  into its own input. The lists now leave them out, and Dusk Studio opening or
  closing its own ports no longer rebuilds them. Another copy of Dusk Studio
  running at the same time is still listed.
- **Names in other scripts.** The audio editor, piano roll and Startup
  dialog drew "?" for characters outside Western European Latin, such as
  Greek or Cyrillic, in track, region, take and session names. Those names
  now use the font of the fields they are typed in.
- **Chinese, Japanese and Korean text.** Native panels use installed system
  fonts for Han, kana and Hangul in names, paths and SFZ descriptions. Glyphs
  load as they appear, with a bounded cache per panel; Latin text keeps its
  existing appearance. Characters with no installed font still show the
  replacement mark.
- **Hebrew and Arabic names.** Native panels drew Hebrew and Arabic left to
  right, with Arabic letters unjoined. Names in the Startup dialog, audio
  editor, piano roll, mini timeline strip and SFZ Manager now read right to
  left, with Arabic letters joined, and a name cut to fit keeps its first
  letters. Text fields and the Notepad keep the order you typed.
- **Manual figures.** `docs/capture-screenshots.sh` waits for each native
  panel's frame instead of closing the panel after a fixed delay, so the
  piano roll and audio editor figures are written again on a slow or loaded
  machine. A run that leaves a figure out now fails and names it. The
  figures whose UI changed since their last capture are refreshed.
- **Sandboxed plug-in editors closing on Linux.** The sandboxed plug-in host
  ended when its editor asked the X server about a Dusk Studio window that had
  just gone, which could happen when the editor closed on a busy machine. The
  slot was then bypassed until the plug-in was reloaded. The host now logs
  that error and keeps running. Any other X error still ends it.
- **Sandboxed plug-in editors reopening on Linux.** A sandboxed plug-in's
  editor opened a second time showed an empty frame, because Dusk Studio kept
  showing the window the plug-in had closed. It now shows the plug-in's new
  window every time.
- **Developer ID through macOS packaging.** With the macOS signing secrets
  set, CPack's install stage re-signed the staged app, plug-in host and
  bundled libraries ad hoc, so the DMG sent for notarization had lost its
  Developer ID. The release job now hands its imported identity to that
  stage, which signs them with hardened runtime and a secure timestamp. The
  unsigned route still signs ad hoc.
- **Inch marks in the PDF manual.** MANUAL.pdf printed Tape Machine 2's head
  widths as 1/4, 1/2 and 1, because the manual's body font has no inch mark
  (″) and the PDF build left a blank where a character was missing. The inch
  mark now comes from the same fallback font as the manual's other symbols,
  and any character the manual's fonts lack stops the PDF build instead of
  going missing.
- **A list no longer crashes Dusk Studio on Windows.** Opening a list in one
  of the app's panels while another panel had the keyboard crashed it on
  Windows: on the MASTERING page, one module's list opened after another's
  was enough. Windows moves the keyboard while the panel that asked for it
  is still drawing, and the panel giving it up took the drawing over. Each
  panel now finishes drawing on its own.
- **High-resolution mouse wheels.** On Windows and native Wayland, a wheel
  that reports a notch in several small turns moved a stepped knob in the
  native panels by one step for each of them. The small turns now add up, so
  the knob moves once for each whole notch.
- **Frames drawn twice on macOS.** Some frames of a panel or a built-in
  editor were drawn a second time with the same picture, which cost GPU time.
  Each frame is now drawn once.
- **Blank panels in a virtual Mac.** A Mac without graphics acceleration, such
  as a virtual machine, showed the console and every other native panel empty.
  macOS' software renderer now draws them.
- **Keys in the Startup dialog.** After a click beside the dialog, Up, Down,
  Enter and Escape did nothing until you clicked in it again. They now work
  wherever the last click landed.

## [0.16.0] - 2026-11-01

### Added

- **Mastering phase analysis.** A fourth native panel shows correlation,
  coherence, phase offsets and mono loss across 4 to 64 frequency bands.
  Held minima and warnings retain passages that cancel in mono. Bands, Q and
  averaging save with the session; a temporary Mono monitor leaves exports
  stereo. Compact windows show one mastering module at a time. A resizable,
  frequency-labelled segmented graph, blue rotary controls and concise readouts
  match the mastering console; settling guidance and held warnings open in Details.
- **MIDI Merge.** Matching toggles in the transport and piano-roll toolbar add
  each MIDI performance to an existing region, growing it and keeping its earlier
  notes, controls and takes. Each completed loop pass is one undo step while
  recording continues. The final partial pass is one step too, and Stop keeps an
  undone pass undone.
- **Live notes in the piano roll.** Incoming notes appear while recording, and
  held notes grow until release. The preview leaves the region and undo history
  alone, and the roll follows the region a merge updates.
- **Online SFZ repositories.** Browse SFZ Instruments, Musical Artifacts,
  FreePats and Versilian Studios from the instrument library, see a pack's
  license, and download it to Installed. Any SFZ Instruments repository with
  samples can be downloaded whatever its license. Its license comes from the
  repository's license file, or from the SFZ Instruments community catalog when
  there is none, and unknown, unrecognized, NonCommercial and NoDerivatives
  terms show a warning. SFZ Instruments repositories with SFZ files but no
  samples are refused. Musical Artifacts, FreePats and Versilian Studios offer
  only CC0, CC BY and CC BY-SA packs. A rate-limited repository says when to
  try again.
  SFZ Manager makes HTTPS requests when you browse repositories, view pack
  details, download packs or fetch online artwork. It makes no repository
  requests at startup or during session restore.
  Downloads can pause, resume and cancel; validated partial downloads survive
  a connection failure or quitting. Installed versions coexist, and
  sessions find the same pack on another machine without its old absolute path.
  Missing packs stay offline without downloading on session load. Explicit
  relinking selects an installed version of the same pack and keeps its controls.
  A larger, responsive browser shows source stars or favorites and opens
  published demos before downloading an instrument pack. Both tabs group
  instruments by type, show repository artwork or licensed instrument cutouts,
  and reuse background image caches. The 39-image set adds cello, brass,
  woodwind, bell and other instrument cutouts. Selected programs take precedence
  over collection covers and unrelated repository logos. All instruments shows
  a library overview. Installed search includes program names and
  descriptions without rescanning packs. Each pack counts once per category,
  with ARIA program choices and access to internal mappings. Enter and keypad
  Enter submit searches. ZIP packs use portable stored or deflate compression.
  All repositories is the default search, combining all four sources with separate
  page progress and repository labels; one unavailable source leaves the others'
  results usable. Versilian offers the official VSCO 2 CE and VCSL SFZ releases.
- **Settings tabs and SFZ storage.** A larger panel and graphite/gold tabs match
  the DAW. A Plug-ins page adds custom CLAP, VST3 and LV2 search folders with
  recursive discovery and direct scanning. Top tabs replace the long settings page.
  Downloaded packs default to the platform's application data directory.
  Choose a download folder on an external drive, keep existing packs in place or
  move them after copying and verification. Session instrument references survive
  the move, and disconnected drives are reported. Moves support FAT32 drives and
  keep originals until verification succeeds. Packs in an existing configuration
  folder remain available in place; saved locations retain their folders.
- **Complete MIDI channel controls.** Recording, import, session save and
  playback keep pitch bend, channel and polyphonic pressure, and program changes
  alongside notes and CCs.
- **Offline render quality.** High keeps 4× effect oversampling. Match playback
  uses the session's effect oversampling for faster offline bounces and track
  freezes at 1× or 2×. Realtime hardware bounces keep the playback settings.

### Changed

- **Mastering workspace balance.** A narrower multiband compressor gives more
  room to the limiter and Phase display. Subdued compressor buttons, matching
  header spacing and a tighter playback area give the modules equal prominence.
- **Session format 11.** New saves preserve the complete MIDI channel
  performance and managed SFZ references. Dusk Studio 0.15.1 and earlier cannot
  open them. Keep a copy before saving if you need an older version.
- **Shared audio reader workers.** Three workers fill immutable playback
  windows near the playhead and release distant sample buffers. Rolling seeks
  keep current playback and recording running until the target is ready, and
  automation follows the audio. Loop and offline render paths keep their
  read-ahead coverage.
- **Background instrument replacement.** The current instrument keeps playing
  while its replacement loads. Failed and stale requests leave it in place,
  and retired instruments are destroyed after the audio swap.
- **Native piano roll.** The piano roll uses the native renderer. Locked
  regions allow selection and copying while blocking edits and step recording.
- **MIDI Stop and device changes.** Stop resets controllers, centres pitch bend
  and clears channel pressure on all 16 instrument channels. Explicit MIDI
  rescans wait for Stop. Recording refuses a device change during preparation
  with an alert instead of starting an invalid take.
- **Exact recording offset.** Type a sample value or adjust it one sample at a
  time with minus and plus buttons.
- **SFZ Manager entry point.** The insert chooser opens one manager for online,
  downloaded and local instruments. Its separate Soundfont choice is removed;
  local SFZ, SF2 and ARIA bank files remain available through the manager.
- **MIDI and audio editors.** Matching toolbar and status controls, clearer
  piano keys, larger region menus and a linked-note Glue Selection icon.
- **Settings.** General opens first; Audio includes the processing controls.
  UI scale help is removed. New configurations autosave every two minutes;
  saved intervals stay unchanged.

### Fixed

- **macOS compatibility.** Bundled audio and plug-in hosting libraries now
  honour the documented macOS 11 minimum.
- **Timeline selection.** A new region click keeps its selection when an older
  edit notification is still waiting to be delivered.
- **Custom LV2 loading.** Reusing a format avoids repeated folder walks;
  explicit scans, changed folders and reconnected roots refresh discovery.
- **Piano-roll keypad zoom.** Holding keypad plus or minus repeats zoom.
- **Sandboxed plug-in lifecycle.** Preparation and state changes run on the
  message thread while audio processing is parked, preventing races with
  queued LV2 UI updates when loading or changing the sample rate.
- **LV2 instrument classification.** The fallback host refreshes embedded LV2
  definitions before discovery so instruments retain their MIDI-track identity
  on computers without system LV2 definitions.
- **Windows LV2 folders.** Scanning, loading and saving LV2 plug-ins use Unicode
  file paths, including plug-ins inside custom folders with accented names.
- **Autosave recovery during shutdown.** Recovery actions retain their session
  paths if the dialog is destroyed immediately while message posting is stopped.
- **Empty LV2 state.** Saving a plug-in with no state properties avoids an
  invalid memory operation in the bundled LV2 library.
- **Step-record chords.** Releasing a note rejected by a locked region keeps
  later accepted notes held together at the same position.
- **SFZ controller labels.** Instrument labels remain valid while the editor
  reads them, preventing corrupted captions and possible crashes.
- **SFZ session restoration.** Missing instruments raise one detailed alert
  while preserving their saved references and controls. Resolving an installed
  pack on another computer does not mark an unchanged session as edited. Renders refuse
  pending soundfont loads rather than printing a silent or stale instrument.
- **MIDI recording with tempo changes.** Recorded notes and controls follow the
  tempo map, and MIDI Merge keeps the timing of existing events and takes when
  growing a region. Notes heard on the next loop pass match the committed pass.
- **Insert changes during soundfont loading.** Choosing hardware, replacing an
  insert or removing it cancels an earlier soundfont request, so its completion
  cannot replace the newer choice or convert the track to MIDI.
- **Sandboxed plugin editors on X11.** Editors open when optional window-manager
  properties are absent, and closing an editor leaves its host child alive until
  the plugin is unloaded.
- **Dropdown keyboard navigation.** Home highlights the first dropdown choice
  instead of seeking the transport. Mastering dropdowns retain keyboard focus
  after a covered native panel closes.
- **Windows SFZ paths.** Instruments in long folders can open their SFZ files,
  included files and relative samples beyond the legacy 260-character limit.
- **Sampler buffers.** Empty buffers initialize and copy without undefined
  memory operations.
- **MIDI punch-out.** Linear MIDI takes stop capturing at punch-out with MIDI
  Merge on or off. Post-roll notes and controls stay out of the preview and
  recorded region, and held notes end at the punch boundary. Turning Punch off
  or changing punch-out during a take updates MIDI capture at the next block.
  Notes released after punch-out stay ended if Punch is later switched off.
- **Piano roll controls.** Zoom Fit fits long regions to the full grid width,
  keypad plus and minus zoom again, and shifted bracket shortcuts work with
  hexadecimal window key codes. Note Properties uses the singular for one note.
- **Held virtual keyboard keys on Linux.** A key held past the system's
  auto-repeat delay plays one note. Step record no longer inserts a second
  note, and recording no longer leaves short repeated notes after release.
- **Step record after reopening the virtual keyboard.** Closing and reopening
  the keyboard no longer stacks the next note onto the last chord; it advances
  one snap step, unless the playhead moved while the keyboard was closed.
- **PDC changes during playback.** Tracks already playing without compensation
  wait for silence before adding delay. Silent and muted tracks adopt the new
  compensation when their audio resumes.
- **Sampler shutdown.** File-loading workers use atomic stop flags, removing a
  race when an instrument is replaced or destroyed.
- **Settings dropdown keys.** Open dropdowns keep Home and End for navigating
  their choices, preventing repeated Home events through the main window.
- **SFZ playback volume.** Fresh instruments apply the displayed master volume
  before their first note. The default 0 dB previously left sfizz's −7.35 dB
  initial attenuation in place until the volume control was moved.
- **SFZ instrument captions.** Crowded ARIA skin labels stay centred over their
  controls and fit between adjacent captions, keeping drum-kit text readable.
- **MIDI device refresh preserves audio state.** It keeps a deliberately
  detached callback detached and no longer re-prepares the whole engine,
  changing a no-device import's timeline rate or clearing a finished master
  export's loudness readings. Hot-plug and explicit MIDI refreshes wait until
  an offline bounce, stem export or freeze finishes.
- **MIDI Press bindings.** Press mode fires only when a button goes down, as
  the manual describes: a controller value rising to 64 or more, or a note-on.
  A value repeated while the button is held no longer fires it again. A button
  that sends 127 and never a release value fires once in Press mode; set its
  binding to Toggle.
- **MTC chase.** Chasing MIDI Time Code holds lock with large audio buffers,
  and the re-locate after a master jump lands where the master has rolled to,
  even when the audio files take a while to read.
- **Recovery after a crash.** Starting a new unsaved session preserves the
  previous session's recovery file and notes by choosing another Untitled
  folder, including after more than 99 sessions.
- **A launch with nowhere to keep the session.** The new session no longer
  starts in a sessions folder Dusk Studio cannot write in, where recording
  and autosave failed. When neither the Music folder nor the configuration
  folder can hold it, it starts in a private folder in the system's temporary
  folder. Without a Music folder it used to get no folder at all: recording
  tried to write at the top of the drive and Quit did not ask to save
  changes.
- **Plug-in edits and save prompts.** A change a plug-in reports, whether made
  inside its own editor, through a MIDI binding or by loading a preset, now
  counts as unsaved, so Quit, Open and New ask to save it. This covers CLAP,
  VST3, LV2 and Audio Unit plug-ins, hosted directly or in the sandbox.
  Parameter writes still queued for the audio thread reach the plug-in before
  Save reads its state.
- **Sandboxed plug-in capture failures.** When a sandboxed plug-in cannot
  return its state, Save stops with a Save failed alert naming each slot and
  offering Save anyway or Cancel. Cancel leaves the session's files untouched;
  Save anyway keeps the listed plug-ins at their last saved state and they
  still count as unsaved. A crashed plug-in that changed since its last read
  keeps asking, even after Re-enable plugin (crashed).
- **Autosave contents.** Autosave now records built-in effect and multisample
  controls and which plug-in each slot holds, without interrupting playback.
  Third-party plug-in state is still only captured by a manual Save. Undo back
  to the saved state removes the recovery file this instance wrote, and a
  recovery file left by an earlier run is kept.
- **Failed recovery saves.** If Recover autosave cannot write `session.json`,
  the session stays unsaved, so quitting or switching sessions asks first.
- **Plug-in state on load.** A sandboxed plug-in that falls back to running
  in-process gets its saved state. Unreadable saved state, or VST3 controller
  state the plug-in rejects, keeps the stored copy instead of losing it.
- **Transport for hosted plug-ins.** VST3, CLAP, LV2 and Audio Unit plug-ins,
  sandboxed ones included, receive tempo, time signature, musical position,
  play and record state and the loop range on every block, on channel and aux
  inserts alike. Tempo-map changes keep bar phase.
- **Sandbox and editor stability.** A sandboxed plug-in whose process exits no
  longer takes Dusk Studio down with it on Linux and macOS. Removing an LV2
  plug-in closes its editor before the plug-in is released.
- **Plug-in scanning.** A scan that times out, is cancelled or finishes now
  ends every helper process the scanned plug-in started, so a stray child can
  no longer hang the scan. Quitting during a scan started from Settings no
  longer crashes.
- **Insert bypass timing.** Bypassing a channel insert that adds latency keeps
  the track in time, because the dry signal is delayed to match. This holds
  across plug-in restarts, sandbox fallbacks and freezing.
- **Effect tails.** Channel filters and oversamplers, subgroup DSP and aux cue
  effects run until their tails have drained when the input stops, instead of
  being cut off. An aux cue output keeps playing while the aux return is
  muted.
- **Mastering playback.** A mix at a different sample rate from the device is
  band-limited when resampled, so it no longer aliases. A seek made during
  playback is no longer lost, and an older Play or end-of-file can no longer
  override a newer request.
- **Metronome and tuner.** The click keeps its beat and accents through tempo
  changes. The tuner detects low notes at sample rates above 48 kHz.
- **External MIDI output.** On Linux, notes sent to external MIDI devices play
  at their position in the block rather than at the start of it.
- **MIDI editing and import.** Glue joins only notes on the same MIDI channel.
  Quantize and Duplicate grow the region when notes move past its end. MIDI
  files with 29.97 fps drop-frame timing import at the right speed.
- **Region edits and frozen tracks.** Undo and Redo check a whole step against
  frozen tracks before applying any of it. Holding a region drag blocks Undo,
  Redo and the other edit shortcuts until you release the mouse, and frozen
  regions stay put during a drag. The audio editor's gain and fade fields
  reject input that is not a complete number.
- **Recording finalization.** A take whose final disk write fails keeps only
  the audio that reached the disk. Takes are committed when the PipeWire server
  goes away mid-recording, and recording works in session folders with
  non-ASCII names on Windows.
- **Bounces and generated audio.** Exports, MP3 included, report a failure
  when the file cannot be finished on disk. Join and Reverse refuse a render
  that did not reach the disk. File imports, stereo pairs from DP-24/32
  session imports and SF2 conversions reject output that was not written
  completely.
- **Audio import quality.** Importing a file at a higher sample rate than the
  session filters it before downsampling, so it no longer aliases.
- **Offline renders and freeze.** Offline bounces, stems and freezes ignore the
  playback loop, live MIDI input, sync and control surface traffic. Hardware
  inserts pass dry, aux cue outputs do not print, freeze ignores mute and solo,
  and the render rate follows the session when no device is open.
- **Clean out.** Freeze renders, files reached through a filesystem alias and
  a region waiting on the clipboard are no longer offered for deletion. A file
  the session uses that cannot be looked up raises its own alert and nothing
  is deleted.
- **SFZ library.** A folder that becomes unreadable during a library scan is
  reported instead of closing Dusk Studio. Moving the library keeps an original
  that changed during the copy, and pausing or cancelling after the new folder
  is saved keeps it active.
- **Hardware insert editor.** Reopening a hardware insert's editor shows its
  saved channels instead of an unrouted one, and keeps the saved routing.
- **Linux installer.** The installed launcher works from install paths that
  contain quotes, dollar signs, percent signs or backslashes. A path holding
  both an equals sign and a percent sign is refused.
- **File drops from GNOME Files.** Audio and MIDI files dragged from GNOME
  Files onto the tape strip land there. GNOME hands these drags to Dusk Studio
  with a newer drag-and-drop protocol version than it accepted, and lists the
  files as plain text before the file list, which Dusk Studio read as text.
  The Alt key does not reach Dusk Studio during such a drag, so the files land
  at the playhead.
- **Title bar buttons on KDE.** The main window shows its minimise, maximise
  and close buttons on KDE Plasma. Dusk Studio told the window manager that
  it draws its own title bar, so KDE drew none.
- **License notices.** `LICENSES.txt` now carries the notices for three parts
  of the UI framework that were compiled in without one: the Linux file
  dialog (libSOFD), two helper classes derived from JUCE, and the stb
  libraries that Dear ImGui includes. It also says that the built-in plug-ins
  compile the framework's plug-in core.

## [0.15.1] - 2026-10-11

### Fixed

- **The piano roll shows the new take after you record over its region.** It
  kept showing the earlier take until something else redrew it. After Stop it
  now shows the take the region plays, as the timeline does, and it moves with
  the take when the take lands elsewhere on the track or the pass makes a region
  of its own. Undo and redo of the pass, and Alt+T, update it too: undoing a
  pass that made its own region brings the roll back to the region it showed,
  and the roll closes if the track has no MIDI regions left.
- **Alt+T and Alt+Shift+T step takes with the piano roll open.** They act on
  the region the roll shows; after a recording or an undo they used to do
  nothing until the region was selected again, which the roll did not allow.
- **Playing the virtual keyboard during a take no longer edits the region in
  the piano roll.** Step record put each note into the region as well as the
  take, so the previous take gained the new notes. Step record is now off
  while recording.

## [0.15.0] - 2026-10-10

Takes live on the track now, and the audio editor is where you comp them.

### Added

- **Every recording pass is kept whole as a take on its track.** Takes are
  named Take 1, Take 2 and so on, and later recording never trims one. Only the
  newest pass is placed on the timeline; the regions under it are cut back to
  meet it, and the takes they came from stay complete. Undo right after
  recording removes the takes that pass added.
- **Take lanes in the audio editor.** A track with takes shows one lane per
  take under the regions, newest at the top, with the parts the track plays
  drawn bright. Drag across a lane to put that part of the take on the track,
  or click a take's name to use all of it. Double-click a name to rename the
  take. Each lane has a solo button (S), which plays that take alone at once,
  and Delete, which asks first and takes the take and its regions off the track.
  Every lane edit is one undo step and is saved with the session.
- **Takes are easier to tell apart in the editor.** Each take has a colour,
  shown in its lane and as a stripe with the take's name on every region cut
  from it; an unlabelled region is titled by its take. Lanes scale quiet takes
  up to be readable, grow to fill their part of the editor, and the caption
  above them drags to give the lanes more or less room. The editor opens
  zoomed out to every take, so a punch that starts later shows in its lane.
- **Comp from the keyboard.** In the audio editor, **Down** puts the take in
  the lane below on the focused region (or the selected range) and **Up** the
  one above, each one undo step; **T** solos the take under the pointer or
  the focused region's, and **T** again stops it.
- **Click a take to use it for a section.** In the audio editor's take lanes,
  a click on a take gives it the comp section under the click, as in Logic's
  and Cubase's comping; the sections' dividers run through every lane, and
  hovering outlines the section a click would replace.
- **Drag the seam between two takes.** In the audio editor, the divider where
  one take gives way to the next drags from any take lane or from the take
  stripe along the top of the waveform; both edges move together, the
  crossfade keeps its length, and it is one undo step.
- **Comp edits are heard while playing.** Clicking or dragging a take, Up and
  Down, a seam drag, undo and redo, and a take solo all change what you hear
  within milliseconds while the transport rolls, crossfaded so there is no
  click, instead of at the next Play.
- **Loop a selection from the audio editor.** The waveform's right-click menu
  has Loop region, or Loop selection over a drawn range, which sets the
  transport loop, turns it on and moves the playhead to its start.
- **A take count beside the track name.** The tape strip shows "3 takes" on a
  track with several takes, or "1 take" when its only take has no region on the
  timeline. Click it to open the audio editor on the take lanes.
- **Loop recording keeps up to 1,024 passes per track.** It used to keep the
  nine newest. Passes past the limit are left out, never an earlier one, and the
  alert at Stop says so.
- **The audio region editor is a native panel inside the main window.** It
  keeps the old editor's gestures, keys and menus, adds Reverse to the toolbar
  and the right-click menu, renames a region from its title, and takes typed
  gain and fade values in the status bar. The Auto pill shows an automation lane
  over the waveform for adding, moving, deleting and drawing points.
- **Track names in the tape strip select, rename and move tracks** (#806).
  Click a name to select the track; the console pages to its strip and the
  row lights in the track's colour. Double-click renames in place, one undo
  step. Drag a name up or down to move the track to another row, with
  everything on it: regions, takes, strip settings, insert and automation.
  A track you haven't named shows the number of the row it lands in. A move is
  one undo step, and its undo and redo wait while a menu or a dialog is open,
  since an item picked there could act on whichever track the move put in its
  row. An editor open on a track that moves closes instead. Clicking a name
  used to do nothing.
- **Select several tracks by name.** Shift+click takes in every row shown
  between two names and Cmd/Ctrl+click adds or removes one. **A / S / X** then
  act on all of them: off everywhere when any selected track has the state on,
  otherwise on for all.
- **A track name menu.** Right-click a name to edit every region on the
  selected tracks, audio and MIDI: Loop region span, Split at playhead, Reverse
  regions, Mute / Unmute, Lock / Unlock, Color and Delete regions. Each edit is
  one undo step, and frozen tracks sit it out.

### Changed

- **Sunset opens its own editor** (#808). The built-in Sunset is now the Sunset
  Circuits plug-in, compiled in with its own DSP and editor in place of the
  knob panel: every control, the factory and user presets, and a keyboard that
  plays it. Sessions saved with the knob panel keep their settings. Above 1x,
  its oversampling reports latency, which delay compensation covers.
- **Audio regions no longer cycle takes.** The T 1/N pill, the Takes submenu
  and Alt+T / Alt+Shift+T now work on MIDI regions only; audio takes are chosen
  in the take lanes. MIDI take history is unchanged.
- **Sessions are saved in format v10.** A session from 0.14 loads each region's
  old take history as takes on its track, with the audio files untouched. An
  older build cannot open a v10 session.
- **Dropped files land at the playhead.** A drop on the tape strip used to
  land under the pointer while File → Import used the playhead. Both use the
  playhead now, a line shows where the files will land, and holding **Alt** as
  you drop lands them under the pointer instead.
- **The mastering loudness picker lists one row per target.** Spotify, YouTube
  and Tidal were three rows with the same −14 LUFS / −1 dBTP target; they are
  one row now, beside Apple Music and Broadcast (EBU R128). A session saved
  with the old list opens on the row holding that platform's target.
- **CLAP headers updated to 1.2.10.**
- **Paste in the audio editor lands on the editor's track.** **Cmd+V** puts
  the copy on the track the editor is open on, at the edit cursor. In 0.14 it
  went to the track the region was copied from.

### Fixed

- **Reversing a reversed region plays the original audio again.** It used to
  render the render in reverse, one more "-reversed" file each time. Now the
  region goes back to the audio it reversed, trims included, and names its take
  again.
- **An overdub that partly covered an older take no longer loses the covered
  part.** The older take stays whole on the track (#802).
- **Deleting the top take's region no longer empties the track.** Every take
  stays on the track, and the take count leads back to them (#802).
- **Splitting a region no longer copies its whole take history to both
  halves.** A split has no history to copy; both halves play the same take
  (#802).
- **A recorded take no longer stretches a region past its own audio.** When a
  new take ended or started inside the short crossfade at an older region's
  edge, the recorder could extend that region into the next loop pass or before
  the start of its file. Recording now places a take with the same rule as the
  take lanes.
- **The GR meter and threshold handle stay when the timeline is open** (#807).
  Expanding the timeline compacts the strips, and that used to hide the meter
  and handle beside the fader on every channel strip, bus and the master.
- **The audio editor no longer freezes with no audio device running** (#845).
  With the interface unplugged, or none opened at startup, the editor read time
  at 1 Hz and its ruler drew a number for every one of millions of bars. It now
  keeps the rate the device last ran at, and the ruler numbers only as many bars
  or time stamps as it has room for at any zoom.
- **Delete and Cut on a range no longer remove a different region** (#846).
  After a split or a trim left the focused region holding none of a drawn range,
  Delete or Cut removed the next region on the track whole, locked or not. The
  range now goes when its region no longer covers it, and Delete and Cut take
  only the part of a range the region covers.
- **A 0.14 recording with a punch inside it loads as one whole take** (#849).
  Its take used to cover only the part under the punch, and the pieces of the
  recording either side of the punch named no take. The take now spans the
  whole recording and both pieces name it.
- **The import target picker describes each track truthfully** (#858). An
  audio import called a MIDI track holding regions empty, and a MIDI import
  did the same to an audio track. A track the import would switch to another
  mode now shows that it will switch even when it is recommended, and a track
  that would be switched while it holds regions is never recommended; the
  track you drop on stays selected, and the Switch prompt still asks first.
  The picker also follows an undo made while it is up: Import used to put
  audio on a track the undo had put back in MIDI mode without asking, and now
  asks before switching it. In a window too short for the whole list, the
  track you drop on stays in view. The multi-import picker's **mode will
  flip** marks follow an undo or a redo too, and the single-file picker's rows
  follow a take that lands while it is up.
- **A locked region takes no edit** (#816, #827). In the audio editor Delete,
  Split, Normalize, Reset gain, Reset fades, a typed gain or fade and
  Properties > Delete region all edited a locked region, and so did the
  timeline's right-click Split at playhead and Delete region, and Join in both
  places. All of them leave a locked region alone now.
- **Edits on several selected regions in the audio editor act on the regions
  you picked** (#814, #815). After a split the selection slid onto neighbouring
  regions, so the next Delete, nudge, join or move hit a region that was never
  selected. And dragging a selection left with its first region at the start of
  the timeline moved the others with no undo step.
- **A MIDI note held across a loop end no longer hangs or re-attacks** (#829,
  #830). When a loop ended exactly on an audio block boundary, an instrument
  with no latency got no reset at the wrap, so a note sounding across it rang
  until Stop. With an instrument that reports latency, a wrap could reset it
  twice and re-attack the held notes.
- **Joining regions keeps the crossfades between them** (#850). The joined
  file summed overlapping regions at full level and left their fades out, so
  every comp seam came out at twice its level for the length of the crossfade.
  A join now renders what the regions played: each fade with its shape, and
  each overlap crossfaded as playback crossfades it. A fade at an outer edge
  stays on the joined region, unless another region sounds under it, and then
  it is rendered into the file. Regions that play one unbroken stretch of one
  recording at one gain, such as a comp section switched back to its own take,
  join into one region of that recording with nothing rendered and no fade
  left at the joins.
- **The audio editor keeps its focus when a take lands, and a click gets it
  back** (#851). A recording that stopped with the editor open left it on no
  region, or on a different one, so Delete could remove a region that was never
  picked. The editor now stays on its region, or moves to the take that
  replaced it. With no region in focus a click on a region did nothing; it now
  focuses the region, and a paste focuses the region it pastes.
- **Save and Quit work while the audio editor is open** (#852). **Cmd+S** and
  **Cmd+Q** did nothing there and said nothing. **Cmd+S** now saves,
  **Cmd+Shift+S** opens Save As, **Cmd+Q** quits, asking first about unsaved
  changes, and **Cmd+Y** redoes as **Cmd+Shift+Z** does.
- **A join in the audio editor leaves the joined region in focus.** When an
  unselected region sat between the joined ones in the track's stored order,
  the focus landed on that region instead, and Delete then removed it.
- **The drop line follows Alt.** Pressing or letting go of Alt with files held
  still over the timeline left the line where it was, while the drop landed by
  the key.
- **A locked MIDI region no longer moves on the timeline.** It takes the click
  but not the drag, as a locked audio region does.
- **A multi-file import switches a track's mode as its row says.** A
  destination marked "mode will flip" kept its mode, so a stereo file landed on
  a mono track as mono and a MIDI file landed on an audio track. The import now
  switches the track to the file's mode, and that file's undo switches it back.
- **Undo no longer drops an imported region.** An import had no undo step of
  its own, so undoing a recording or a take-lane edit made on the track before
  it took the imported region away for good. Each imported file is now its own
  undo step. A DP-24/32 import clears the undo history.
- **A join of mono and stereo regions keeps both channels.** The render took
  its channel count from the first region, so a stereo region after a mono one
  lost its right channel. A join is now stereo when any of its regions plays a
  stereo file.
- **The timeline redraws whenever a track's regions change.** It redrew on the
  change messages edits send, and a MIDI take was seen to stay hidden until a
  switch to MIXING. It now also checks every track's regions on its own timer,
  so a region shows within a frame however it got there.
- **Imports with no audio device run at the timeline's rate.** They were
  converted to 48 kHz while the timeline measured time at the rate the device
  last ran at. A Mackie surface's timecode counts at that rate too.
- **A held note no longer sticks when its track stops listening.** Turning IN
  off while the transport rolls, disarming a track that plays the on-screen
  keyboard, or moving a MIDI track's channel off the note's channel used to
  drop the note-off, and the instrument held the note until the transport
  stopped, or for good. The track's instrument now gets an all-notes-off the
  moment it stops taking that input, and notes the timeline is holding are
  played again. Choosing another MIDI input already did this.
- **A plug-in that stops getting a track's MIDI lets go of its notes.** A
  MIDI-playing plug-in left loaded when its track switched to Mono or Stereo,
  or a frozen track's plug-in, never heard the note-offs for keys released in
  the meantime and held those notes. It now gets an all-notes-off.
- **A block of MIDI too dense to deliver no longer leaves notes hanging.**
  When a track's MIDI for one block overflowed what the engine can carry, live
  input on top of a dense timeline, the whole block was dropped, note-offs
  included. The instrument now gets an all-notes-off in its place, and the
  next block plays the timeline's held notes again.
- **The Multicore DSP threads get the audio thread's priority on Linux.**
  Where they ran at normal priority under the realtime audio thread that waits
  for them, anything else busy on the machine, a plug-in editor drawn without
  a graphics card among them, slowed them down and the audio overran waiting.
  On Linux they now run at the audio thread's realtime priority. Without
  realtime permissions they ask RTKit, as PipeWire does for its own audio
  thread, and take a raised priority where RTKit refuses.
- **Changing Multicore DSP keeps every thread at that priority.** RTKit grants
  a user about 25 requests in 20 seconds. Every change to the setting started
  the threads afresh and asked again for each one, so on a machine with many
  cores a change soon after starting could run out and leave some threads at
  normal priority beside realtime ones. The threads now outlast a change, and
  only a new one asks.
- **The ALSA backend's audio thread asks RTKit too.** Where the system does not
  let Dusk Studio set realtime priority itself, the audio thread of the ALSA
  backend ran at normal priority. It now asks RTKit, as the Multicore DSP
  threads do.
- **A plug-in stuck in its block no longer ends Dusk Studio on Linux.** Under
  the limit RTKit and PipeWire set, a realtime thread that computes for 200 ms
  without a break is killed with the whole process, with no crash report and
  no autosave. Dusk Studio now takes the kernel's warning that comes first and
  moves that thread to normal priority: the stall costs dropouts, and the
  session stays open. A Multicore DSP thread goes back to realtime priority
  the next time the transport is stopped. The audio device's own thread stays
  at normal priority until the device is opened again in Settings > Audio. The
  DSP readout counts these warnings, as `RT 1` and up, including one that
  reaches a thread not running at realtime priority and so moves nothing, and
  the log names each thread moved.
- **Large sessions no longer hold gigabytes of memory on Linux.** With
  unlimited locked memory, as the audio group usually has, every thread's
  whole stack was locked in RAM, and playback runs one per region: a
  1,440-region session held over 12 GB while playing. It now holds about
  480 MB, and a 40-region one 120 MB instead of 570 MB.
- **A MIDI region with a long controller take plays its notes.** A region with
  more than about 32,000 controller events, breath or expression held through
  a long take, played nothing at all: each block read the region's controllers
  from the start and ran out of time before it reached a note. Each block now
  reads only the events that fall in it, and on a track of thousands of
  regions only the regions around it.
- **Tempo changes and track moves stay quick with a lot of MIDI.** A tempo
  change copied and re-sorted the events of every MIDI region in the session,
  though only where the regions sit changes, and dragging the tempo did that
  at each step. A track move did the same work with the audio held off. Both
  now keep the events they already have.
- **A sampler instrument lets go of its notes after a mode switch.** A
  multisample (SFZ or SF2) instrument on a track switched to Mono or Stereo
  with a key down, an import's switch undone while playing for one, held that
  note when the track came back to MIDI. It now gets an all-notes-off then, as
  plug-ins already did.
- **Plug-ins keep their note-offs in a dense block of MIDI.** CLAP, VST3, LV2
  and out-of-process plug-ins each had a fixed room for a block's MIDI, and what
  did not fit was dropped from the end, note-offs included, leaving notes
  held. A block that does not fit now keeps every note-off, and every sustain,
  sostenuto or hold pedal coming up, and drops other events first. CLAP, LV2
  and out-of-process plug-ins have more room too; out of process, the room is
  the most a track can send in one block. An out-of-process plug-in also lost
  everything after a sysex message longer than 256 bytes in its block, and now
  gets it all.
- **A MIDI note no longer hangs when the timeline stops playing it.** A note
  that ran past the end of its region never got its note-off, and neither did
  a note sounding when its region was muted, moved, deleted or cut short, its
  take switched, the note edited in the piano roll, the tempo changed, or one
  of those undone or redone. Pressing Record during playback did the same to
  the notes an armed MIDI track was playing. The instrument held them until
  Stop. Each now ends at its region's end or at once, without a reset, so the
  track's other notes play on. A region also no longer plays a note or
  controller that starts past its end.
- **Quick edits during playback can no longer crash the audio.** Two changes
  to one automation lane, MIDI track, hardware insert or MIDI binding inside a
  single audio block, as holding Undo with a large buffer size can make, freed
  what the audio thread was still reading. What a block reads now stays until
  the block ends, however quickly edits arrive.
- **Editing as a stem bounce starts is safe.** The bounce worked out which
  stems to write a second time on its own thread, reading MIDI regions and
  automation an edit could free under it. It now writes the stems it named
  when it started.
- **Dragging a MIDI region while it plays is safe.** The drag wrote the
  region's position while the audio thread read it. The audio thread now gets
  the new position on its own, and the region still plays from where you drag
  it. Changing an audio region's gain or mute while it plays is safe the same
  way.
- **Keys a dialog does not use stay in it** (#858). Any key a dialog, menu or
  editor did not use went on to the main window behind it, so typing in the
  Import browser's file box, pressing **M** with the import target picker up,
  or pressing a key after a click on a dialog's dimmed backdrop could drop a
  marker and open its Name marker prompt over the dialog, toggle the click or
  the count-in, or hide the timeline, and **Tab** could carry the keyboard out
  of the dialog to a control behind it. Every dialog, menu and popup, and the
  EQ, compressor, aux and plug-in editors, now let through only the transport
  keys (**Space**, **R**, **Home**, **.**, **L**, **P**, **[**, **]**,
  **Shift+[**, **Shift+]** and **F11**), Undo, Redo, Save, Save As and Quit,
  however the key reaches the window, and **Tab** goes round the dialog's own
  controls. The editors passed on every key from 0.14, and the file browsers
  leaked them from 0.14. The compressor editor, Utility's knob panel and Audio
  settings follow the same rule: on Windows every key reached the window behind
  them, so **M** dropped a marker behind the compressor editor, and on Linux
  Undo, Redo, Save, Save As and Quit did nothing from inside them. The tuner
  keeps keys the same way, where **Delete** removed the selected region it
  hid and **M** dropped a marker; **U** or **Esc** closes it, and it closes
  the DuskVerb 2, Tape Echo 2, Sunset and Tape Machine 2 editors as it opens
  rather than coming up hidden behind them. The virtual keyboard keeps the
  same keys outside its layout, where **Delete** removed the selected region
  it hid, **A** armed a track and the digits switched banks; **K** or **Esc**
  closes it. It keeps every key in its layout, with or without Cmd: on macOS a
  command chord reaches the window first, so **Cmd+Z** behind it undid an edit
  and **Cmd+B** opened Bounce. Opened over the piano roll, on Linux and macOS
  it still keeps its layout's keys, and the piano roll keeps its own editing
  keys while it has the focus. The Startup dialog lets
  no shortcut through. Letters typed into the Import browser's read-only file
  box no longer start a take or toggle the loop, and **Tab** from its path box
  goes on to the next control.
- **Saving from a file browser no longer strands what was waiting on it**
  (#858). Cmd+S in the Save As browser that the quit prompt's Save opens
  replaced it with another browser, and the quit never heard back: the app
  stayed open with no audio and no autosave. Save and Save As now do nothing
  in a file browser. **Cmd+Q** still works there, and its prompt opens above
  the browser instead of hidden beneath it. Its Save then opens the quit's own
  Save As in the first browser's place and cancels that one, so what waited
  on it backs out: a Startup dialog pick returns to the dialog once the quit's
  browser is gone rather than covering it, and an earlier quit leaves the
  audio and the autosave off for the quit now waiting. Save and Save As are
  also refused while a DP-24/32 import runs, which would have left the
  imported regions pointing into the old session folder.

## [0.14.0] - 2026-09-29

The first five minutes of using Dusk Studio, offline instrument browsing,
quitting cleanly by any route, and a release pipeline that signs what it
publishes.

It also carries the session and plugin recovery, transport MIDI cleanup, native
plugin hosting and release-metadata fixes that were prepared as 0.13.3. That
version was never released, so they ship here.

### Added

- **A one-page quickstart, and a menu item that opens it.** `QUICKSTART.md`
  ships inside every package and **Settings > Quickstart** hands it to whatever
  your system uses for text. The item greys out and says so when the file is not
  installed beside the app.
- **The first session is created from a template.** Choosing **New** in the
  startup dialog offers Blank, Band, Beats and Singer-Songwriter, the same set
  as **File > New from template**, instead of always starting blank.
- **An offline library for installed instruments.** **Library...** in the
  soundfont editor lists the `.sfz` and `.sf2` files already on the machine, so
  loading one does not mean remembering where it lives. The scan is
  depth-capped, survives symlink loops, can be cancelled, and reports roots it
  could not read rather than dropping them. It never reaches the network.
- **First launch picks an input device.** With nothing saved yet, a backend that
  offers a capture device gets one selected alongside the output, so recording
  works without visiting Settings first. An existing configuration is never
  touched.
- **Releases carry a signed checksum file.** `SHA256SUMS` now ships with a
  detached OpenPGP signature beside it, and the manual documents the verify
  command. A tag cannot publish without it.
- **Built-in insert units.** Dusk Studio now ships its own insert units, listed
  in a **Built-In** section pinned to the top of the plugin picker. They are
  compiled into the application, so they need no scan and are available on a
  fresh install with no third-party plugins on the machine. A built-in unit
  loads onto a channel insert or an aux lane slot exactly like a scanned
  plugin, replaces whatever the slot held, reports its latency to delay
  compensation, and saves and restores its settings with the session and
  through Clone Track and its undo. The first unit is **Utility**: gain,
  polarity invert, stereo width and mono sum, all smoothed over 20 ms and
  transparent at their defaults.
- **The built-in suite is complete: five units.** **Utility** (gain, polarity,
  width, mono), **DuskVerb 2** (sixteen reverb engines from plate to shimmer),
  **Tape Echo 2** (the Tape Echo 2 plug-in's own DSP running inside Dusk Studio:
  a three-head tape delay with a spring tank that syncs to the session tempo),
  **Tape Machine 2** (per-channel tape colour on the same engine as the master
  bus) and **Sunset**
  (a six-engine polyphonic synthesiser, the instrument a MIDI track can reach
  with nothing installed).
  On a channel insert, click a loaded unit's slot, or right-click it and choose
  Open editor. On an aux lane, Utility and Sunset keep their controls on
  screen, filling the lane under the slot header as sections of knobs, switch
  banks, drop-down lists and toggles sized to the room the lane has (#596);
  DuskVerb 2, Tape Echo 2 and Tape Machine 2 show their own editors. MIDI
  Learn binds to a built-in unit's controls the way it does to a plugin's.

- **DuskVerb 2 is now the built-in reverb.** It shows its own editor on channel
  inserts and aux lanes, and its presets, INIT and the active side of its A/B
  comparison are saved with the session. Sessions using the old Reverb still
  load under the same unit, at DuskVerb 2's defaults rather than with
  converted settings.

- **Tape Echo 2 brings its own editor.** A built-in unit that is one of Dusk
  Audio's plug-ins now shows the plug-in's own editor rather than a panel of
  knobs: over the dimmed window on a channel insert, and filling the editor area
  on an aux lane, centred and scaled to the lane the way a plug-in's editor sits
  there. It runs in Dusk Studio's process beside the DSP, so its meters and its
  presets are the plug-in's own. A display that cannot carry an embedded child,
  such as native Wayland, says so in place of the editor instead of opening a
  window of its own. The transport keys keep working: the keyboard returns to the
  mixer at the end of every knob move.
- **MIDI Learn reaches a built-in unit's controls.** A learned binding on a
  built-in insert now arrives at the unit, on a channel strip and on an aux lane
  alike; it was resolved and stored but never applied.
- **Each bus has a highpass** (#705). A new HPF knob in the bus EQ section adds
  a 12 dB/octave highpass from 20 Hz to 3 kHz. Fully down is OFF, which is where
  it starts in a session from an earlier version, and the EQ's status light
  bypasses it with the bands. It is a new MIDI binding target. Right-click MIDI
  Learn works on it and, for the first time, on the bus EQ's three band knobs.
- **Every per-strip editor names its strip** (#694). The channel EQ, COMP and
  AUX popups, the bus and master EQ and COMP popups and the compressor editor
  show the strip's name centred on their header row. A rename while an editor
  is open reaches its title, and a name too long for the row is shortened with
  an ellipsis.

### Changed

- **The master tape runs the Tape Machine 2 engine** (#340). It is voiced
  differently from the engine it replaces, and it anti-aliases locally around
  each nonlinear stage at a fixed internal rate, so the engine-wide **Effect
  Oversampling** setting no longer changes it; that setting still drives every
  other oversampled stage. The tape stage now reports a constant 56 samples of
  latency, which delay compensation covers, where it previously reported none
  at 1x.
- **The channel strips run the 4K EQ 2 engine** (#341). Its band curves,
  filter slopes and console character are calibrated against measurements of
  the hardware at each marked position, so it is voiced differently from the
  engine it replaces while the controls and their defaults are unchanged. The
  console character stage no longer adds a noise floor, so a silent channel
  stays silent through it.
- **Stop returns the playhead to where play or record started** (#591). It is
  the new default for **Playhead on Stop**, so Play after a take hears the take.
  Moving the playhead during playback moves the return point with it. Pressing
  Stop while already stopped returns to bar 1 whatever the setting, as the
  quickstart says. A choice saved in Settings before this release is kept. A
  stop that comes from MIDI clock or MTC chase leaves the playhead where the
  master stopped.
- **Arming a track with no input is refused, and says why.** ARM no longer
  lights on an audio track while the open device offers no capture channels,
  because the recording that followed wrote nothing and said nothing. The
  transport bar carries the reason. A device change that takes the inputs away
  disarms audio tracks and raises the same message.
- **The bounce dialog keeps the file name readable.** A path too long for the
  line is shortened in the middle rather than cut off at the right-hand edge,
  the whole path is on the line's tooltip, and **Copy path** puts it on the
  clipboard.
- **Waveforms are drawn from Dusk-owned peak data.** The mastering overview and
  the region editor both render from peaks generated in the background instead
  of JUCE's thumbnail cache. Short files keep fine detail, sample-level
  zoom reads exact column ranges, and the paint path performs no file reads.
  Clicking to seek works while a file is still loading.
- **The tape unit is Tape Machine 2, with the plug-in's own editor** (#296).
  The master tape and the built-in tape insert run the Tape Machine 2 plug-in
  itself and show its editor in place of Dusk Studio's knob panel. On the
  master, click **TAPE** to open it; touching any control engages the tape
  stage, and Escape, a second click on **TAPE** or a click outside closes it.
  Sessions saved with the older Tape unit load into Tape Machine 2 with their
  settings.
- **The Windows installer installs for every account on the PC** (#758). It
  always put the program in Program Files, but registered it for the account
  that ran it only, so other accounts had no shortcuts and no uninstall entry.
  Windows cannot upgrade that kind of install to this one: uninstall the
  earlier **dusk-studio** from **Settings > Apps** first. Sessions and settings
  are kept. An earlier copy in the default folder stops the installer with a
  message saying so.
- **The DP import is named after the machines it reads.** **File > Import DP
  Song (experimental)...** is now **File > Import DP-24/32 Session
  (experimental)...**, and its confirmation and alerts use the same name.
- **The manual and activation checklist caught up with the code.** They document
  all-platform session handoff, Windows Unicode paths, live LV2 editor state,
  and the offline policy for rejected plugin settings; screenshot references
  were refreshed at the same time.
- **The bundled sfizz licence records now match the shipped submodule.** Every
  sfizz revision recorded there names `0bb8aae364dc648c7c55438d17c7564a5d5eaef5`;
  the nested dependency submodules sfizz vendors (Abseil, ghc-filesystem, SIMDe,
  dr_libs and the rest) keep their own recorded revisions. Release-mechanics
  tests reject future drift.
- **The pinned JUCE snapshot is checked for drift too.** Every workflow that
  builds against the Dusk-owned JUCE mirror must agree on `JUCE_TAG` and
  `JUCE_REV`, and both must match the tag and revision `LICENSES.txt` records,
  so a partial bump can no longer ship a Linux build against a JUCE the
  licence records do not name.
- **The de-JUCE ledger now records its real baseline.** The increases
  introduced in #398 are disclosed for `AuxLaneComponent.cpp` (168 to 175),
  `ClapPluginEditorComponent.cpp` (11 to 18), its header (7 to 8), and
  `MainComponent.cpp` (457 to 459). Five stale ceilings were tightened to their
  actual counts so later regressions cannot hide in unused allowance.
- **Joining regions that span more than 12 hours no longer crashes.** The join
  render sizes its mix buffer with 64-bit arithmetic and refuses a span it
  cannot hold, leaving the regions untouched, instead of overflowing the buffer
  length and aborting the app from inside an undoable edit. Every other place
  that sizes an audio buffer now handles that same refusal: an import or a
  reverse render reports the failure and discards its part-written file, and a
  scan or playback scratch that cannot be allocated leaves silence and a line on
  the terminal instead of writing through a buffer that is not there.
- **The real-time peak scan checks for NaN once per buffer** rather than once
  every four samples, trimming roughly 8-12 percent off a scan that runs 56
  times per audio block.

### Fixed

- **LV2 plugins that need the LV2 Worker load** (#780). Dusk's own
  Multi-Comp 2, Multi-Q 2 and DuskVerb 2, and sfizz, need the host to run
  slow jobs for them on a background thread. Dusk Studio did not offer that,
  so on Linux and macOS they failed to load with only "lilv_plugin_instantiate
  failed" in the alert. The native LV2 host now provides the Worker, and an
  offline bounce, freeze or export waits for its work so the file comes out
  the same every time. A plugin that requires an LV2 feature Dusk Studio
  still lacks names it in the alert, and LV2 editors are told the session's
  sample rate instead of assuming 44.1 kHz.
- **Picking a built-in unit opens its editor** (#779). Every other kind of
  insert opened its editor as soon as you picked it, but Utility, DuskVerb 2,
  Tape Echo 2, Tape and Sunset loaded with the editor closed and took a second
  click. Every pick or Replace from the insert picker now opens the unit's
  editor. Reopening a session, undo and redo leave editors closed.
- **The mouse wheel and trackpad scroll lists on macOS** (#781). The plug-in
  picker, the SFZ library, combo box lists, the piano roll, the tape strip and
  the audio region editor dropped the small scroll amounts macOS reports, so a
  wheel click moved a list a few pixels and a trackpad did not move it at all.
  A wheel notch now moves the same distance on every platform: two rows in the
  picker and the SFZ library, one row in a combo box list, one key in the piano
  roll and one row in the tape strip. That is a little further per notch than
  before on Linux and Windows. A trackpad scrolls with your fingers.
- **Windows builds can export MP3** (#757). Every Windows release since
  0.11 shipped WAV-only: the build looked for the LAME library under a name
  the Windows package does not use, and quietly left MP3 bounce and MP3 master
  export out. Release and CI builds on every platform now refuse to build
  without the encoder.
- **The channel EQ plays the frequency its knobs show** (#704). Each band's
  frequency went to the EQ as a position on the console's dial, so the readout
  was wrong and parts of every knob did nothing: the HF shelf at 16 kHz had
  its corner around 6 kHz, and HM stopped moving above 6.4 kHz. A peaking band
  is now centred on its frequency and a shelf has its corner there. The ranges
  now match the EQ's own: LF 30 to 450 Hz, LM 200 Hz to 2.5 kHz, HM 600 Hz to
  7 kHz, HF 1.5 to 16 kHz. Sessions from earlier versions are converted when
  they open: each band keeps the frequency and shape it had until its
  frequency is changed. The one difference is at the very top of the audio
  band at 1x and 2x Effect oversampling, where the EQ no longer cramps
  (below). A band that played outside the new range keeps that frequency, its
  knob resting at the end and showing it, until its frequency is changed. A
  session saved by this version does not open in earlier ones.
- **The channel HPF and LPF are 3 dB down at the frequency their knobs show**
  (#704). They had the same fault as the bands: an HPF set to 80 Hz was 3 dB
  down around 26 Hz, and an LPF at 12 kHz around 19.6 kHz. Their ranges stay
  20 to 300 Hz and 3 to 20 kHz. Sessions from earlier versions are converted
  when they open, and each filter keeps the frequency and slope it had until
  its frequency is changed; at 1x and 2x the top of the LPF, like the bands,
  no longer cramps. An HPF that played above 300 Hz keeps that frequency until
  it is changed, and a filter that played past its OFF end stays on where it
  played, its knob one hertz short of OFF.
- **Clone Track copies the channel LPF and the EQ's on/off switch.** A clone
  took the source's EQ bands and HPF but kept its own LPF and EQ switch, so it
  could sound unlike the source; undoing the clone now puts both back too.
- **Clone Track copies everything the session saves for a track** (#716). A
  clone left behind the insert bypass, the fader group, the compressor type,
  the hardware insert, the MIDI port and MIDI out, and the automation, so it
  played unbypassed, outside the group and with its own old automation. It
  now carries all of them, its insert runs as a plugin or hardware insert the
  way the source's does, and the undo puts every one back. A clone now waits
  for the transport to stop, and a refused clone says why instead of doing
  nothing. The manual has a new **Clone to track** section listing what a
  clone carries.
- **Quitting mid-take asks before the take is lost** (#740). A take still
  recording only joins the session when the transport stops, and the quit
  checked for unsaved changes first, so after a save a quit mid-take read as
  clean and the take was lost. A quit now stops the transport first, which
  commits the take, and then asks.
- **Transport keys do nothing under the quit and session-switch prompts**
  (#747). R or Space pressed while the prompt was up started the transport
  again, and a take started there was lost with the quit. While a prompt
  about unsaved work is open, the window ignores every key but Escape and Tab.
  A control surface or MIDI binding can still record under the prompt, and R
  still works in the Save As browser its Save opens; a save now ends such a
  take before it copies anything, so a Save As takes its audio into the new
  folder instead of pointing at a file left in the old one.
- **A quit during a bounce cancels the render first** (#748). A quit with
  nothing unsaved stopped the transport under a running offline bounce. A
  quit now cancels any running bounce, mixdown, master export or freeze the
  way its Cancel button does, waits for it to stop, and then carries on.
- **A new session keeps out of a session you saved as Untitled** (#741).
  Dusk Studio starts in `~/Music/Dusk Studio/Untitled`. If a real session had
  been saved there, a fresh session's autosave, notes and recorded takes went
  into its folder. A fresh session now starts in the first `Untitled` folder
  that holds no session (`Untitled 2`, and so on). Scenario and self-test runs
  no longer use your Music folder at all (#749): their session starts under
  `DUSKSTUDIO_MUSIC_DIR`, or a private folder removed when the run ends.
- **First launch keeps the output when the chosen input will not open with
  it** (#742). Adding the input closed the working output first, so an input
  that refused left no audio device open and no message. The output now
  reopens on its own, with the "No input device" notice, and the no-device
  alert shows if even that fails.
- **A first launch on macOS opens the output while the microphone prompt is
  up** (#766). Opening the default input raised the prompt, and CoreAudio held
  the whole device until it was answered; left unanswered for about three
  minutes, the open failed with CoreAudio error 10004003 and the app came up
  with no audio device at all. A first launch now opens the output alone and
  asks for microphone access separately, so playback works at once. **Allow**
  adds the input straight away when nothing is playing, recording or
  bouncing and no device was picked in Settings > Audio while the prompt was
  up; otherwise the input is chosen there. **Don't Allow** leaves the input
  out instead of recording silence, and the transport bar says microphone
  access is off and where to turn it on. At startup, an output that fails
  only because of the input it was paired with now opens on its own.
- **A PipeWire device opens only the channels it has.** It reported as many
  input channels as it was asked for, and two when it opened with no capture
  device at all, so ARM accepted tracks on inputs that were not there, they
  recorded silence, and the "No input device" notice stayed away. It now
  reports the capture device's own channels, and none without one, as ALSA
  already did. Outputs are limited the same way: a stereo sink no longer gets
  `playback_3` and higher ports that nothing was connected to. If you patched
  an aux lane's Out 3-4, or the Main output moved off 1-2, through those ports
  by hand, in qpwgraph for example, choose an output device that has those
  channels instead, such as your interface in its Pro Audio profile.
- **Clean out refuses while a take is recording** (#743). The take's file has
  no region until you stop, so Clean out listed it and deleted it. Clean out
  now asks you to stop recording first, both when you choose it and again when
  you press Delete. A session you have never saved is refused too once another
  session has been saved into its folder, rather than offered that session's
  takes to delete.
- **A Save As that fails partway puts the session back** (#744). If the
  notepad or `session.json` could not be written after the audio was copied,
  the session stayed pointed at the new folder while the alert said nothing
  had changed. A failed Save As now restores the session and removes what it
  made in the new folder.
- **Stop never throws a take away** (#746, #766). When Stop found the audio
  thread still writing into the take, it gave up after a fixed number of
  tries, well under a millisecond on a fast machine, and dropped the take;
  the next recording then freed that take's writer while the disk thread
  could still be using it. Stop now waits for the audio thread to finish the
  block it is writing and commits the take.
- **The channel EQ no longer cramps near Nyquist.** At the default 1x Effect
  oversampling a high HM boost used to fall 5 to 7 dB short at 20 kHz. Every
  band now holds its shape up to 20 kHz at 1x, 2x and 4x.
- **The control surface's EQ encoders switch the HPF and reset HF to its
  default.** In EQ assign mode, turning the HPF encoder up from OFF left the
  filter switched off, and pushing it back to OFF left it on. Pushing the HF
  frequency encoder reset the band to 4 kHz; it now goes to 8 kHz, the
  knob's default.
- **MIDI Learn on a channel EQ knob binds that knob's band.** The strip lists
  its bands HF first, and learning on a row bound the band in the mirrored
  position: HF's knobs bound LF, HM's bound LM. Bindings learned that way keep
  the band the MIDI Bindings panel names.
- **A dialog keeps the keyboard when a native panel gives it back.** A dialog
  opened while the virtual keyboard, the audio settings or another native panel
  had the keyboard lost it to the main window a moment later: Return no longer
  pressed the dialog's button, typing went astray, and Escape did nothing until
  the dialog was clicked.
- **Right-clicking a track's name opens its colour menu.** The name label
  said so in its tooltip, but the click stopped at the label; only the empty
  parts of the strip opened the menu.
- **MIDI Bindings > Clear all asks before removing every binding.** It used
  to clear them at once, with no way back.
- **Take cycling and nudges keep going on the selected region** (#701). Every
  edit on the tape strip used to drop the selection, so a second Alt+T,
  Alt+Shift+T or Cmd+Left/Right did nothing until the region was clicked
  again. An edit that leaves the regions in place now keeps the selection;
  undo, redo, split, paste, join and delete still clear it.
- **A normal macOS drag install keeps the quickstart available.** The DMG has
  an Applications shortcut, and `QUICKSTART.md` is also inside the app bundle,
  so **Settings > Quickstart** still works after copying only the app.
- **The macOS first-open directions match current Gatekeeper.** The quickstart
  now sends unsigned-beta users to **Privacy & Security > Open Anyway** after
  the first blocked launch, and the manual uses the names of the shipped DMG
  and app bundle.
- **The quickstart's links work from an installed package** (#626). The copy
  in every package linked the manual and its screenshots by paths that exist
  only in the source tree. It now links them on GitHub at the release tag, and
  the package check fails a Markdown file that links a path the package lacks.
- **Placing loop and punch brackets arms them** (#592). **Set punch in here**
  and **Set punch out here** on the ruler menu, and **Shift+[** / **Shift+]**,
  turn punch on once the in point sits before the out point, as dragging a
  range and choosing **Set punch in / out here** already did, so the take lands
  inside the brackets instead of covering the whole pass. **[** / **]** and
  **Set loop in here** / **Set loop out here** turn loop on the same way. A new
  point that leaves the in point at or after the out point turns the mode off.
  Loop and punch brackets are drawn hollow and faint while their mode is off,
  so a range that is set but not armed shows at a glance.
- **The tape strip keeps its zoom while recording** (#593). It used to zoom out
  to at least a minute when recording started and snap back on stop, so the
  view jumped twice per take. It now holds your zoom and turns the page when the
  playhead reaches the right-hand edge, with or without Chase.
- **A new session's tape strip opens on a one-minute window** (#628). With
  nothing recorded, fitting the view picked the tightest zoom, so the strip
  showed about two seconds of tape and a first take turned the page every two
  seconds. **0** (Fit) on an empty session gives the same minute.
- **Settings > Quickstart works after `install.sh`** (#630). The Linux installer
  now copies `QUICKSTART.md` beside the installed program; the menu item was
  greyed out as not installed.
- **Transport keys and Escape work while a built-in unit's editor is open**
  (#629). DuskVerb 2's and Tape Echo 2's own editors kept every key: on Linux
  whenever the pointer rested on them, on macOS until the app was switched away
  and back, and after any click inside one the shortcuts stayed dead until the
  window was clicked. Keys the editor has no use for now reach Dusk Studio, so
  Space plays and Escape closes the editor; typing in a preset name still goes
  to the editor.
- **A track can no longer record from an input the device does not have**
  (#633). A new session routes each track to the input with its own number, so
  on a one-input device every track after the first showed a recording and then
  kept nothing. ARM now refuses such a track, says which input is missing and
  opens the track's input settings to choose one; inputs the device does not
  offer are greyed out there, and a switch to a smaller device disarms the
  tracks it cannot feed.
- **A freshly loaded instrument plays straight away** (#632). Loading one onto a
  track with no MIDI input binds the on-screen keyboard as before and now turns
  on **IN** too; without it the keyboard played nothing.
- **Logging out no longer skips the unsaved-changes prompt.** A termination
  signal, a logout or a shutdown runs the same staged shutdown as **File >
  Quit**, so the prompt appears and plugin child processes are not left to be
  reaped.
- **A session that has never been saved is not dirty because it autosaved.**
  Creating a session no longer asks whether to save changes that were never
  made.
- **Keyboard shortcuts work without clicking the window first.** Any launch that
  shows no startup dialog left the window with nothing focused, and every
  shortcut in the manual was dead until the user happened to click the canvas.
- **A plugin loaded out of process is not killed moments later.** The sandbox
  child was spawned from a worker thread that exits as soon as the load
  reports success, and on Linux the child's parent-death signal fires when that
  thread exits rather than when the application does.
- **Opening a session while Dusk Studio is running always reaches the running
  copy.** Simultaneous launches could each conclude they were the only one, and
  on macOS a launch that could not reach the running copy started a second
  window and its session was the one that lost work. The slot is claimed with an
  owner lock rather than inferred from a refusal.
- **MIDI files whose header over-counts their tracks import again.** A header
  that includes a vendor chunk in its track count made the reader run past the
  end of the file and fail the whole import, discarding tracks it had already
  parsed. It keeps what it read, which is what the previous reader did.
- **First launch on a PipeWire desktop no longer falls back to ALSA.** With no
  saved device the elected driver is still waking from suspend when the node
  starts streaming, and the first graph cycle lands about 270 ms later. The open
  waited 200 ms and gave up, and the fallback then stuck in the saved
  configuration. The wait now outlasts a cold device, and when the app does
  fall back off the preferred backend the transport bar says so.
- **The PipeWire default device follows the system default.** The first device
  offered was the first non-monitor node in registry order, which could be an
  interface the desktop does not use. The backend now reads PipeWire's own
  default sink and source, keeps the old order as a fallback, and never
  defaults the input to a monitor.
- **Escape closes the audio settings panel on Windows.** The panel never
  receives keyboard input there, so the main window now answers Escape for it,
  the same way clicking outside already did.
- **The transport bar's device notice is readable in a banked session.** The
  bank buttons were drawn over it. It now has a row of its own under the
  controls that exists only while a notice stands.
- **Faders report mute to a screen reader.** A fader could speak a finite gain
  while the signal was already hard-muted, and text set to `-INF dB` was read
  back as 0 dB. The manual's Linux screen-reader claims are corrected to match
  what is implemented.
- **Button labels fit their buttons on a Retina display** (#590). The startup
  dialog's tabs and buttons, the compressor editor's mode buttons, the virtual
  keyboard's steppers and the settings panel's buttons (**Rescan devices**,
  **MIDI Bindings...**, **Run Self-Test...**) drew their text at twice its size
  on a display with a backing scale of 2. The built-in unit editor laid its rows
  out at half size there, so its labels overlapped.
- **A relative donor path configures the tests.** The documented
  `-DDUSK_PLUGINS_PATH=../dusk-donor-pin` failed a tests configure with "Cannot
  find source file". Relative `JUCE_PATH`, `DUSK_PLUGINS_PATH`, `DAF_PATH` and
  `DAF_WIDGETS_PATH` values now resolve against the source tree.
- **The mastering EQ curve follows the band you are moving.** Dragging a
  band's dot, double-clicking it to reset the gain, or turning a band's
  frequency, gain or Q knob left the response curve at its old shape until the
  view was reopened.
- **Linux release builds configure again.** Every Linux tarball build since the
  DAF path was added to the release workflow failed at configure with "syntax
  error near unexpected token `do`", so a tag would have shipped without Linux
  packages. The macOS and Windows jobs were unaffected.
- **The Windows package check reads the MSI it extracted.** The release
  workflow's contents check unpacked the MSI into a Git Bash temporary path
  that the native 7-Zip resolved elsewhere, and read the contract with a
  trailing carriage return per line, so its first real run reported every
  required file missing from a complete installer.
- **The bus EQ plays what its knobs say** (#705). It ran on the channel strip's
  console EQ, so its +/-9 dB marks moved a band about 7 dB, MID sat near 620 Hz
  and the shelves turned over well below their marks. It is now its own clean
  digital tone EQ with no saturation, at exactly its marks: LF shelf at 300 Hz,
  MID bell at 800 Hz (Q 0.7) and HF shelf at 2 kHz, +/-9 dB each, holding its
  shape up to 20 kHz at any sample rate. A bus EQ in a session from an earlier
  version sounds different now, since the same settings play the new curves.
- **Recent sessions in the startup dialog take the mouse** (#706). Clicking a
  recent session did nothing and double-clicking did not open it; only the
  arrow keys moved the selection. A click now selects, a double-click opens,
  and the scroll wheel and slow trackpad scrolling move through a long list.
- **Backing out of a startup pick brings the startup dialog back** (#707).
  Cancelling the file browser, the unsaved-changes prompt or the autosave
  recovery prompt after choosing Open, a New template or a recent session left
  you in the DAW on an empty Untitled session. The dialog now comes back so you
  can pick again. It also comes back when the session cannot be created or
  opened, and the status bar says why. **File > New** and **File > Open** in a
  running session are unchanged.
- **A quit whose Save does not complete leaves Dusk Studio running** (#708).
  Choosing Save at the quit prompt and then cancelling the Save As browser, or
  hitting a failed write, kept the window open with audio stopped and autosave
  off until a restart. Audio and autosave now carry on as they were before
  Quit.
- **EQ and compressor moves from MIDI or a control surface engage their
  section** (#715). A MIDI-learned controller or the Mackie Control encoders
  changed an EQ band or a compressor control but left the section bypassed, so
  nothing changed in the sound. They now engage it the way the on-screen knobs
  do, on channels and buses. An HPF or LPF leaving OFF switches on, and
  turning it back to OFF switches the filter off and leaves the EQ as it is.
  An encoder push that resets a value engages nothing.
- **The mastering compressor lines up with the rest of the mastering chain**
  (#720). It reported the latency of a mode it never runs, so until it was
  first engaged it played 60 samples late, and an export did not trim its
  delay. Both are fixed. **Effect oversampling** does not change the
  mastering chain: its EQ and limiter always run at 4x and the multiband
  compressor at the session rate, which the manual now says.
- **Plugin loads are refused while no audio device is open** (#721).
  **Browse file...** and the picker's in-process plugin rows still loaded a
  plugin with nothing to prepare it against, replacing the one in the slot,
  and with sandboxing on they stayed in-process. They now refuse like the
  native, built-in and soundfont loads, and the slot keeps what it held.
- **The no-device Record alert shows its arrow** (#722). Pressing Record with
  no audio device open showed three stray characters where the arrow between
  Settings and Audio belongs.
- **An OFF aux send reads OFF to a screen reader** (#723). A send turned fully
  down showed "-" on the strip but read "-60.0", an audible level, and typing
  OFF through the accessibility text action set it to 0 dB. The send knobs on
  the strip and in the AUX editor now read and accept OFF, and the manual gives
  the range as OFF, then -59.9 to +6 dB.
- **Open with nothing picked closes the file browser like Cancel** (#724). On
  an account without a Music folder, pressing Open in **File > Import Audio or
  MIDI...** with no file selected tried to import that missing folder and
  raised an unreadable-file alert. Open now hands back only files that exist,
  and otherwise closes as a cancel. A browser asked to start in a missing
  folder starts in the nearest one that exists.
- **Save never writes a file named after a folder** (#731). In the bounce,
  stems, Export master and Save MIDI bindings preset browsers, pressing Save
  with the name box empty, or with the name of an existing folder, wrote the
  file beside that folder under its name. A folder name now opens the folder,
  and an empty name does nothing.
- **Moving to a protected folder no longer freezes the window on macOS**
  (#755). Typing the path of the Desktop or Documents folder into a file
  browser's path box, or opening one from the list, the places menu or the up
  button, froze the whole window until the macOS privacy prompt was answered.
  The browser now opens the folder in the background and moves there once the
  prompt is answered, and the window keeps working meanwhile.
- **A save asks before it replaces a file, and Save As will not replace another
  session** (#732). Bounce master mix, Export master and the MIDI bindings export
  now ask **Replace** or **Cancel** when the file they are about to write already
  exists; they used to replace it without asking. Save As into a folder that
  already holds a different session is refused and changes nothing, and Save
  As to the session's own folder by another path, such as through a link,
  saves in place instead of deleting the audio it was copying. Save As into
  any other folder keeps the files already there: a copy whose name is taken
  gets a numbered name instead of replacing it.
- **A new session never saves over one kept as Untitled** (#734). Dusk Studio
  starts in `~/Music/Dusk Studio/Untitled`. If a session had once been saved
  under that name, Save, Cmd+S and the Save in the quit prompt wrote the fresh
  session over it without asking. A session that has never been saved or
  opened now always goes through Save As.
- **Bus-routed tracks line up with direct ones at 2x and 4x** (#655). With
  Effect oversampling on, tracks routed through a bus trailed direct ones,
  bounces printed about 1 ms late and stems were offset from each other. The
  direct sum and the aux returns are now delayed to match, and bounces, stems
  and Export master trim the delay at their tap, to within a sample.
- **An automation pass replaces only the span it covered** (#656). A WRITE or
  TOUCH pass cut off every point after its first one. The pass now lands over
  the stretch it was recorded on and keeps the ride before and after it, and
  TOUCH glides back to that ride on release. A pass ends the way the mode it
  was recorded in ends it, even if the mode changes first, and a loop wrap or
  a seek ends it.
- **The metronome follows the mix** (#657). It played ahead of the mix by the
  oversampler, bus and tape delays, from 56 samples at 1x to 137 at 4x.
- **Every strip shows its automation mode, and READ locks its automated
  controls** (#658). A mode set somewhere other than the strip's label, such as
  drawing a point that arms READ or a session load setting an aux lane, did not
  show on the label, and READ did not lock the automated controls on every
  strip. It now does on track, bus, master and aux strips.
- **A frozen track plays where it did before it was frozen** (#665). It landed
  26 samples late at 1x and 3 at 2x, and lined up only at 4x. Frozen playback
  now matches the live strip at every factor, with the insert's latency
  counted.
- **The VCA compressor's sidechain high-pass works** (#664). The channel
  compressor's 60 Hz sidechain high-pass in VCA mode did nothing, so bass drove
  the compressor as hard as the rest of the signal.
- **An older session no longer inherits the last session's MIDI sync.**
  Opening a session saved before the MIDI Sync settings existed kept the sync
  source, clock output port and clock-send setting of the session open before
  it. Settings missing from the file now load at their defaults.
- **MIDI bindings presets are checked before they import.** A preset written
  by a newer version is refused rather than partly read, and the alert says
  so: "File is missing, malformed, or written by a newer version of Dusk
  Studio." An entry that names a control no target has is dropped instead of
  bound.
- **Channel inserts show the crashed and stalled labels, and recover** (#681).
  Only aux lanes showed `! <name> (crashed)` and `! <name> (stalled)`; a channel
  insert kept its plain name, and its right-click menu never offered **Re-enable
  plugin** for a crashed plugin. It now does, and on both the plain name comes
  back after Re-enable.
- **Keyboard shortcuts with a modifier work** (#680). Several chords were
  checked in a way that fails whenever a modifier is held, so they did nothing:
  Cmd+Left/Right region nudge on the tape strip, Shift+Left/Right marker jumps,
  Cmd+Left/Right view panning in the piano roll and the region editor, and the
  piano roll's Shift+arrow transpose and nudge. On Linux the piano roll's Q, S,
  V, C, L, Cmd+D, Cmd+L, Cmd+[ and Cmd+] and the window's Cmd+\ were dead too.
- **R reports a take that could not be set up.** Starting a recording with R
  skipped the alert that lists armed tracks whose file could not be created,
  which the Record button shows, so a dropped take went unannounced.
- **Piano roll notes are drawn at the grid length.** A click in Draw mode
  always made a quarter note. It now follows the note-entry grid, and makes a
  quarter note only with snap off.
- **The piano roll's velocity and CC lanes answer where they are drawn.**
  Clicks and drags in both lanes were offset by the height of the scroll bar,
  so they landed on the wrong value or missed the lane.
- **The fader's dB readout takes a typed value.** The manual said to click the
  readout beneath the fader to type a precise level, but the readout could not
  be edited.
- **The input meter's clip indicator holds for a second.** Crossing 0 dBFS now
  lights a red mark at the top of a channel's input meter and holds it for one
  second, as the manual describes.
- **TAP averages the last four intervals.** It averaged three, one fewer than
  the manual says.
- **The plugin picker's alerts reach a screen reader.** The kind mismatch,
  load failed and scan complete alerts had no accessible title or description.
- **Removing or replacing a built-in on an aux lane no longer risks a crash**
  (#652). Tape Echo 2's or DuskVerb 2's editor kept running over the unit after
  it was freed. The editor now closes before the unit goes, on aux lanes and
  channel inserts.
- **Unloading a sandboxed plugin ends its process** (#659). The child process
  kept running until two more sandboxed loads pushed it out, and replacing a
  sandboxed plugin through **Browse file...** left the old one running and
  still receiving the slot's audio.
- **Sunset plays each MIDI event at its place in the block** (#650). Notes
  started at the beginning of the audio block that carried them, and a note
  that started and stopped inside one block did not sound at all.
- **Native panels open at the right size on a mixed-scale Mac.** With a Retina
  display and a 1x display, the startup dialog, compressor editor, mastering EQ
  and limiter, audio settings, notepad and virtual keyboard opened at half or
  double size, clipped, when the window sat on the display without the menu
  bar.
- **Keys pressed in a native panel stay there** (#691). Playing X on the
  virtual keyboard also toggled Mute on the selected track, and A and S armed
  and soloed it; the same happened from every native panel. The transport keys
  a panel forwards on purpose fire once.
- **The mastering EQ and limiter stay up while a drop-down is open** (#697).
  Opening the multiband compressor's PRESET list made both panels vanish until
  the list closed.
- **A mastering mix is let go as soon as it is replaced** (#758). The
  Mastering player kept the last mix it unloaded open until another one loaded,
  and the waveform kept the file it showed open for as long as it showed it. On
  Windows that file could not be renamed, moved or deleted in the meantime. The
  player now closes a mix the moment it is replaced or unloaded, and the
  waveform closes the file once it has drawn the overview.
- **Opening a session loads the mastering mix it saved** (#759). Switching
  sessions stopped the Mastering player but left the previous session's mix
  loaded, so Play on the MASTERING stage played the old session's mix, and on
  Windows its file stayed locked. Opening, creating or recovering a session now
  loads the mix that session saved, stopped at its start. A session without one
  opens with the stage empty. A saved mix that has gone missing leaves the
  stage reading "Failed to load" with its path, and the **Missing audio files**
  alert gives it a paragraph of its own instead of telling you its regions will
  play silent.
- **Save As moves the Mastering player to the copied mix.** Save As copies a
  mix kept in the session folder into the new folder, but the player went on
  with the old folder's file and held it open. It now switches to the copy and
  plays on from where it was.
- **A cancelled Mixdown no longer leaves a broken mix on the MASTERING stage.**
  Mixdown, and a Bounce... or Bounce stems... saved over the mix the MASTERING
  stage had loaded, wrote over that file while the Mastering player still held
  it. A cancel left the player on the half-written render, which played part of
  the mix and then silence under the old mix's name, and on Windows the partial
  file stayed behind. The player now lets go of the mix before the render and
  loads the new file when the finished render is closed. A render that is
  cancelled, or fails after it starts writing, leaves the stage reading "Failed
  to load" with the file's path, and a
  render that cannot start, such as a realtime bounce asked for with the
  transport rolling, leaves the mix loaded where it was.
- **Export master will not write over the mix it renders from** (#760).
  Picking the loaded mix as the export's file, and answering Replace, read the
  mix while the export truncated and rewrote it, so the export came out wrong
  and the mix was gone. A destination that is the loaded mix, by its name,
  without its extension, through a link, or in another case where the
  filesystem ignores case, is now refused before anything asks, with "File is
  the loaded mix", and nothing is written. Mixdown and Bounce... also let go
  of the mix when their file reaches it through a link.
- **Save no longer cuts a master export short.** The Export master progress
  dialog covers only the MASTERING page, so the File menu stayed live under it,
  and Save or Save As during the export silenced the rest of the file. Save and
  Save As are now refused while any render runs, with "Session not saved:
  finish or cancel the render first" in the status bar, and opening another
  session is refused during a master export as it already was during a bounce.
  The refusal to switch sessions now names the render in the way, such as
  "Session not switched: finish or cancel the master export first", instead of
  calling every render a bounce.
- **Saving no longer resets the mastering loudness readings** (#761). Save
  and Save As took the engine off the audio device to read each plug-in's
  settings, and putting it back restarted the whole engine as a device change
  does. That cleared the MASTERING stage's loudness and true-peak readings,
  along with every compressor's envelope and the driver xrun count in the DSP
  readout, and it stopped the transport. Saving now pauses the audio only while
  it reads the plug-ins and leaves the rest as it was, so playback keeps
  rolling. A plug-in whose settings the save reads starts again with the same
  warm-up allowance it gets after a load, so the overrun guard does not bypass
  a reverb or look-ahead limiter for its first blocks back, and delay
  compensation follows the latency it reports afterwards. A change of device,
  rate, block size or Effect oversampling still starts the readings again. A
  finished **Export master...** now leaves Integrated and True Peak on the
  master it rendered instead of clearing them.
- **A new session keeps its sample rate from its first save.** Saving a session
  that had never been saved took the engine off the audio device before it
  recorded the device's rate, so the rate was left out, and reopening the
  session with the device at another rate adopted that rate without a word
  instead of switching back or warning. File > Save and the quit prompt's Save
  now record the rate the device ran at.
- **Delay compensation follows a plug-in in and out of auto-bypass** (#762).
  Re-enabling an auto-bypassed plug-in put it back in the signal path but left
  delay compensation treating it as having no latency, so its track played
  early by that latency until something re-prepared the slot. The other way
  round, a device change or a save while a plug-in was still bypassed made
  compensation delay every other track for a latency the dry slot no longer
  had, and so did a sandboxed plug-in whose crash was noticed between blocks.
  A bypassed plug-in now adds no latency. Re-enable asks an in-process plug-in
  for its latency again, so a look-ahead raised in its editor while it was
  bypassed counts; a plug-in in the out-of-process sandbox cannot be asked
  after it loads and comes back with the latency it reported then. A
  re-enabled plug-in has to run late for four blocks in a row again, not just
  one, before it is bypassed a second time.
- **Delay compensation follows a plug-in that changes its latency while it
  runs** (#764). An in-process plug-in's latency was read only when it loaded,
  when the device changed, at a save and at Re-enable, so raising a look-ahead
  limiter's look-ahead mid-session left its track out of line with the rest
  until one of those came round. The slot now listens for the plug-in's own
  announcement, on whichever thread it makes it, and re-reads the latency
  within a thirtieth of a second; each track's compensation then moves to the
  new value at that track's next silence. A native CLAP plug-in that asks to
  be restarted for a new latency is now restarted, where the request used to
  be ignored. A native VST3 or CLAP restart for a new latency waits for the
  end of a take rather than cut a gap into it, and a plug-in that keeps asking
  is restarted at most twice a second, then held back until it stops, with one
  line in the log. A native VST3 plug-in that changes its inputs or outputs is
  silent until it is restarted, so that restart still runs at once, take or
  no take: it puts a gap of a moment in every take being recorded, where
  waiting would leave the insert silent in what you hear, and in a PRINT take,
  until Stop. One that changes them again as soon as it has been restarted,
  six times running, is taken offline and passes the dry signal (an
  instrument falls silent), and the Plug-in unavailable alert names it; it is
  tried again after a quiet second, or once the take ends. A plug-in in the
  out-of-process sandbox still keeps the latency it reported when it loaded.
- **A render that cannot open its file leaves it alone** (#763). A Mixdown,
  Bounce..., Bounce stems..., Export master... or freeze whose file already
  existed but could not be opened for writing, such as a read-only
  `mixdown.wav` in a writable folder, deleted that file even though it had
  written nothing to it, and did not say why it failed. The file is now left
  exactly as it was, and the render says which file and why, as in
  "Could not write mixdown.wav: Permission denied". A stem bounce that stops at
  a stem it cannot open deletes only the stems it had already opened; before,
  it deleted the refused stem too.
- **A mix that will not load leaves the loaded one in place.** **Load mix...**
  on a file that is not audio unloaded the mix that was playing first. It now
  keeps it, the session still names it, and the source line reads "Failed to
  load" with the picked file's path.
- **A stereo track's right input names the input it records** (#645). The R
  selector and the strip header kept the name of the track's default right
  input after the left input changed, so a track recording In 1 and In 2 could
  read "In 4 (follow)".
- **The Windows quickstart opens without asking for an app** (#634).
  **Settings > Quickstart** handed Windows a `.md` file, which a stock Windows
  11 has no program for. The installer now ships it as `QUICKSTART.txt`.
- **The Optimize automation refusal names Write.** It said a strip in Read or
  Touch could race the audio thread; a strip in Write blocks it too, and the
  alert now says so.
- **Unreadable or rejected plugin settings are preserved.** A damaged native
  plugin state blob now leaves the slot offline and remains unchanged in the
  session. If a plugin rejects saved state, it is unloaded from the strip
  instead of being left active at its defaults and overwriting the only saved
  copy.
- **Transport panic reaches every MIDI routing path.** Panic events still reach
  MIDI tracks while they are muted or excluded by solo, VST3 synths that do not
  map the standard panic controllers receive note-offs for their sounding
  notes, and CLAP instruments receive a choke on every note-input port.
- **Muted MIDI tracks with no instrument no longer burn CPU.** Keeping panic
  events flowing to muted MIDI tracks also kept the full high-pass, EQ and
  compressor chain running on MIDI tracks with no instrument loaded, which have
  nothing to make a sound with. Those tracks skip the chain again; a MIDI track
  that does have an instrument still runs while muted or soloed out so its
  notes can be stopped.
- **CLAP-only voices stop with the transport.** Instruments whose note port does
  not accept raw MIDI now receive a native CLAP choke when transport stops,
  loops, or jumps, including plugins that expose both CLAP and MIDI note ports.
- **Offline native inserts no longer add delay compensation.** An insert that is
  quarantined after a failed reactivation contributes zero latency until it
  successfully returns online, and compensation is recalculated at both
  transitions.
- **Clone Track preserves native plugin state on Linux.** CLAP, LV2, VST3, and
  multisample inserts now clone with their saved settings instead of appearing
  empty or committing a partially restored sampler.
- **Irregular Standard MIDI Files import correctly.** Import now skips vendor
  chunks between tracks, consumes the correct data lengths for system status
  messages, and keeps same-tick retriggers in their original order.
- **Dense MIDI output blocks keep every event.** Per-track output scratch space
  is sized from the source block and stable-sorted without audio-thread
  allocation, instead of dropping the whole block when fixed scratch capacity
  was exceeded.
- **Audio callback registration no longer stalls the audio thread.** Device
  callback fan-out uses immutable atomic snapshots, so adding or removing a
  callback cannot contend with real-time processing on a mutex.
- **Session handoff is cross-platform.** Opening a session while Dusk Studio is
  already running now reuses and activates the existing window on macOS and
  Windows as well as Linux.
- **Windows session handoff can foreground the existing window reliably.** The
  secondary process grants the primary process foreground permission before
  sending the request, with a taskbar flash when Windows still refuses focus.
- **Quitting on Windows and macOS no longer runs queued work mid-teardown.**
  The shutdown sequence no longer dispatches pending window messages on those
  platforms, so timers and queued callbacks cannot fire against a partly torn
  down window, and a second quit arriving mid-sequence is ignored instead of
  restarting it.
- **Two launches after a crash no longer both become the running instance.** On
  Linux and macOS, reclaiming the slot a killed instance left behind is now
  serialised, so one launch cannot delete the socket the other just took and
  end up with two engines and two autosave loops on one session directory.
- **A session path interrupted in transit is discarded.** The Linux and macOS
  handoff is length-framed like the Windows one, so a sender that stalls or
  dies part-way through cannot deliver half of a path for the running instance
  to open as a session.
- **A launch that cannot use the single-instance slot says so.** Missing or
  unusable runtime directories are reported on stderr instead of silently
  starting a second copy, and macOS keys the slot on its own per-user
  temporary directory rather than an inherited `TMPDIR`.
- **Windows checks who is listening before handing over a session.** The
  launching process verifies that the single-instance pipe belongs to the same
  user before sending the session path, and starts unattached if it does not.
- **A second Windows desktop session gets its own instance.** The
  single-instance mutex and pipe are keyed to the same user and desktop
  session, and a listener that fails to start now keeps the slot and reports
  it instead of leaving every later launch to repeat the failure in silence.
- **Windows paths remain Unicode end to end.** Plugin-host launch paths, MP3
  bounce destinations, profile directories, and temporary directories now work
  when the user name or installation path contains non-ASCII characters.
- **macOS no longer opens two windows for one out-of-process plugin editor.** A
  working in-process shell editor is reused without first showing the child
  process fallback window.
- **Sandboxed plugin editor failures no longer strand their window.** On macOS,
  an available shell editor opens even if the child cannot hide its fallback
  window. Linux and Windows release stale embedded windows after a child crash.
- **Windows out-of-process plugin editors stay aligned with their host panel.**
  Embedded child coordinates now account for the top-level window origin and
  display scale after moves and resizes. They also hide beneath application
  dialogs and reattach safely after the parent window is recreated.
- **Sandboxed plugin windows stay responsive on Windows and macOS.** Window
  creation, visibility changes, resizing, and teardown now run on the child
  process's pumping message thread instead of its blocking control thread.
- **A sandboxed plugin's editor closes before the plugin itself.** Releasing or
  replacing an out-of-process plugin dropped it while its editor window was
  still open and repainting, which could crash the child process during
  shutdown or a plugin change. Both paths now close the editor first and free
  the plugin on the thread that owns it. Requests that need that thread also
  give up after a few seconds instead of waiting forever, so a plugin that
  stops responding no longer blocks every later request or drops its settings
  from a saved session.
- **macOS sandbox connections no longer collide on one shared-memory name.**
  The name carried a prefix long enough to crowd out the process id and counter
  that made it unique, so two plugins loading at once could fail to connect, and
  a name left behind by a crash kept every later connection failing until the
  machine was restarted.
- **A macOS sandbox wake backlog no longer lands in one audio callback.** The
  parent usually picks up a finished block without waiting, which leaves the
  child's wake bytes queued; clearing the whole backlog is now spread across
  waits rather than paid for by whichever block happened to arrive late.
- **A macOS sandbox plugin that automates its own parameters no longer bypasses
  itself.** Parameter changes reported by the plugin are handed to the child
  process's message thread instead of being sent to Dusk Studio from whichever
  thread the plugin used, which for a plugin automating every block was the
  thread rendering its audio. Sending from there stalled rendering long enough
  for Dusk Studio to give up on the block and leave the plugin bypassed until
  it was reloaded.
- **A Windows sandbox connection cannot be taken by another local process.**
  The control pipe's name was predictable, so any process on the machine could
  create it first and make Dusk Studio's own attempt fail, which silently
  dropped the plugin back into the main process. The name now carries random
  bits, and the pipe refuses to open a name somebody else already serves.
- **A stalled Windows sandbox link drops instead of desynchronising.** A control
  transfer that stops part-way through a message now marks the connection dead
  rather than resuming in the middle of one, and a control write carries a
  deadline instead of blocking the interface for as long as the child leaves
  the pipe unread.
- **The Windows sandbox child's diagnostics reach Dusk Studio's console.** The
  child was started with no output handles of its own, so everything it
  reported about a failed startup was discarded; start Dusk Studio from a
  console to read it.
- **A Windows sandbox child's exit is handled once.** The child's exit stayed
  readable after it had been collected, so a caller polling for it could run
  crash recovery again on every check.
- **Loading a sandboxed plugin no longer freezes the window.** Starting the
  plugin host and asking it to load waits up to five and thirty seconds
  respectively, and both waits used to happen on the thread that draws the
  application, so a plugin that stalled on startup in its own process could
  lock the interface for over half a minute. Both now happen away from it, and
  a load that fails still falls back to loading the plugin in-process.
- **Quitting while a sandboxed plugin is loading no longer hangs.** Moving the
  load off the drawing thread left the wait at shutdown: closing Dusk Studio
  while a plugin stalled in its own process held the application for up to
  thirty-five seconds per slot, waiting out a load whose result was already
  being thrown away. Those loads are now cancelled and their child processes
  shut down, so quitting costs a fraction of a second, and a load that has
  finished is cleaned up on its own instead of waiting for the next one to start.
  Closing the editor of a plugin that has stopped answering also gives up after a
  fraction of a second instead of five, and a plugin whose own interface stalls
  is no longer mistaken for one that has crashed.
- **A sandboxed plugin whose process is killed drops out for a few buffers, not
  a tenth of a second.** No operating system wait the audio thread uses carries
  news of the child's death, so a killed plugin host used to hold the audio
  thread for the whole hundred-millisecond block timeout before the strip was
  bypassed. The wait is now split into short slices that re-check whether the
  child's connection has closed.
- **Switching sandboxed plugins in quick succession no longer risks a dropout
  or a crash.** Retiring an out-of-process connection now waits for the audio
  thread to leave the plugin's processing call before the connection's shared
  memory is torn down, so several loads, unloads, or re-enables inside one
  block cannot pull the buffer out from under playback. The child process also
  parks its audio worker before swapping a plugin, and a load that fails leaves
  the previously loaded plugin playing instead of silencing the strip.
- **A damaged recent session no longer breaks the startup screen.** Errors while
  scanning its audio directory now leave the format summary unavailable instead
  of escaping through the recent-session list.
- **VST3 bus activation now matches the buffers passed to the plugin.** Optional
  and zero-channel buses remain inactive, while selected buses keep one
  consistent shape through setup and processing.
- **Cancel now stops LV2 and Audio Unit scans too.** Cancellation is checked
  between native plugin bundles and a stopped pass does not publish a partial
  cache.
- **sfizz Rectify no longer reads beyond its SIMD stack input.** The pinned
  sfizz revision includes the bounds fix with no intended sound change.
- **The Tape processor no longer starts from an invalid mode sentinel.** The
  donor DSP pin moves from `69f04318` to `0a1b17f8`, removing first-block
  undefined behaviour while keeping audio output bit-identical.
- **The macOS release now includes the plugin sandbox.** The disk image kept
  its macOS 11 deployment target, but the sandbox's shared-address wake API
  required macOS 14.4, so CMake omitted the plugin-host helper and scans ran
  inside Dusk Studio. The macOS IPC backend now uses a deadline-aware pipe
  signal available on Big Sur, and release verification refuses a disk image
  without the helper.
- **LV2 plugin windows open with the sound's current settings.** Opening or
  reopening an LV2 editor used to leave its controls at the plugin's factory
  defaults even though the restored audio engine was already using the saved
  values. The host now seeds the window from the live parameter state and keeps
  it in sync with MIDI Learn and other host-side changes.
- **LV2 plugin parameters keep the same numbering between launches.** For plugins
  whose parameters are properties rather than ports - anything built with JUCE,
  among others - the host built its parameter list in whatever order the plugin
  library handed the properties over, which is not the same order every time. A
  MIDI control learned to one knob could therefore end up on a different knob
  after a restart. The list is now ordered by each parameter's property URI - the
  identifier the plugin itself gives it, which does not change between launches -
  so a saved binding keeps pointing at the parameter it was learned on. Bindings
  saved by an earlier release may land on the wrong parameter once, and stay put
  after they are re-learned.
- **LV2 file state loads only from the session's own state folder.** A damaged
  or hand-edited session could hand a plugin a file path the host had already
  rejected, or hand it nothing at all, which some plugins read straight into a
  crash. A rejected path now comes back as a path inside the session's state
  folder that does not exist, and the restore is reported as failed. Sessions
  written before Dusk Studio managed LV2 state generations are now read from
  that folder as well, rather than relative to wherever the app was launched.
- **Saving a session with a large LV2 sampler is no longer slow.** Every save
  swept the whole LV2 file store, so a multi-gigabyte sample bank made each save
  take longer the more files it held, even when nothing had changed. The sweep
  now runs when a save actually writes a new copy of a file, and once when the
  session opens. A file rewritten in place inside a single timestamp tick is
  also flushed to disk now, so a power cut cannot leave the current state
  pointing at half-written bytes.
- **A plugin that loses or refuses its settings now says so.** The terminal and
  alert identify the track and format. A plugin that rejects restored state is
  unloaded and left offline so its preserved state cannot be replaced by
  defaults.
- **A CLAP plugin whose window does not appear now says so.** Some plugins put
  their window inside the editor area without making it visible, or build it a
  moment after the host asks them to; either way the editor opened as a blank
  panel with nothing in it. Dusk Studio now makes the plugin's window visible
  itself, keeps watching for one that arrives late, and if the plugin never
  opens a window, the editor area says that instead of staying blank. A plugin
  that reports a failure from its own show step but draws anyway keeps its
  editor rather than losing it, and any reason an editor could not open is
  printed to the terminal and shown in the panel.
- **An aux-lane plugin editor that cannot open now reports why.** When a CLAP,
  LV2, VST3, or Audio Unit insert on an aux lane cannot attach its editor, the
  format, the plugin name, and the plugin's own reason are printed to the
  terminal. The lane raises no dialog: it attaches editors while the mixer is
  being built, including for lanes that are not on screen, and a DSP-only
  plugin with no interface at all is an ordinary case on Linux.
- **Closing a plugin editor on Linux no longer risks a crash.** While an editor
  is torn down, Dusk Studio narrows how X server errors are handled so a stale
  editor window cannot abort the application. That narrowing is now lifted on
  every exit path, including a teardown that fails part-way, so a later
  unrelated X error can no longer bring Dusk Studio down. Closing a window also
  only ever hands focus to another X11 window.

## [0.13.2] - 2026-08-26

### Fixed

- **Plugin settings are restored again when a session is reopened.** Every
  plugin loaded through Dusk Studio's own CLAP, LV2, VST3, Audio Unit and
  multisample hosts came back at its default settings after a save, a quit and
  a reopen, no matter which format it was. The settings were written to
  `session.json` correctly all along; the code that read them back used a
  different, incompatible text encoding to the one that wrote them, so it saw
  nothing and left the plugin untouched. Plugins hosted through the application
  framework were never affected. Sessions saved by an earlier release carry
  usable settings and recover them on this one, in either of the two forms
  earlier releases wrote, with one exception:
  a session that was reopened under the fault and then saved again had its
  stored settings overwritten with the defaults that were on screen at the
  time, and those are gone. Opening a session now hands each plugin its
  settings as it loads, so a session carrying several heavy plugins can take
  a little longer to open, with a brief silence while that happens.
- **A plugin that hangs while being scanned no longer takes the scan with it.**
  Scanning probes each plugin in a separate process so a bad one cannot crash
  Dusk Studio, and gives it 30 seconds before declaring it stuck. That deadline
  could never fire: the code waiting for the child process to say something did
  not come back until the child said it, so a plugin blocking on a licence or
  authorisation dialog it cannot show during discovery held the scan open
  indefinitely. A watchdog now enforces the deadline and ends the plugin so the
  scan moves on, for CLAP and VST3 bundles read by Dusk Studio's own hosts as
  well as for the standard host, which had the same fault. A plugin that
  finishes just as the clock runs out is no longer quarantined for it.
- **The plugin scan can be stopped.** The progress window has a **Cancel**
  button, and Esc does the same: the scan stops at the plugin being probed and
  skips it rather than quarantining it. Plugins found before the stop stay in
  the picker, though a CLAP or VST3 pass through Dusk Studio's own hosts is
  discarded rather than recorded half-finished, so run the scan again when you
  want a complete list. Before this the window could not be dismissed at all,
  so a scan that went wrong left no way into the rest of the application.

## [0.13.1] - 2026-08-24

A packaging and Windows-safety fix release. The 0.13.0 macOS disk image could
not launch on any machine, and both the disk image and the Windows installer
carried Linux desktop-integration files they had no use for. Windows also gains
Dusk Studio's own CLAP and VST3 hosts, which until now were Linux and macOS
only.

### Added

- **Native CLAP and VST3 hosting on Windows.** Both formats now load through
  Dusk Studio's own hosts rather than the application framework's, matching
  Linux and macOS. Plugin paths are handled as Unicode throughout, so an
  installation under a non-ASCII user name loads; scanning searches the
  standard per-user and machine-wide install directories; and plugin editors
  embed as child windows that are told their scale, display DPI times the
  interface zoom, before they are attached. LV2 remains Linux and macOS.

### Fixed

- **The Windows installer now opens the session notepad on basic-display,
  virtual-machine, and Remote Desktop sessions.** The MSI carries a pinned
  Mesa software OpenGL renderer, and the application selects llvmpipe before
  creating its first OpenGL context regardless of how it was launched.
  This avoids both Windows' OpenGL 1.1 `GDI Generic` fallback and the unstable
  Mesa-on-D3D12 Compatibility Pack path. The payload and archive are SHA-256
  verified during CI packaging, and a missing renderer makes packaging fail
  instead of producing another installer with a non-working notepad. Upgrades
  also retire a first-frame failure marker written by an older release.
- **The session notepad was half-size on Retina Macs.** JUCE places its window
  in Cocoa points while the embedded DGL editor expects backing pixels. The
  notepad now uses the parent view's actual backing scale for its bounds and
  font atlas, without changing Windows, Linux or non-Retina sizing.
- **The Windows notepad could end Dusk Studio.** Source builds still refuse a
  display limited to OpenGL 1.1 cleanly. Microsoft's OpenGL Compatibility Pack
  advertises OpenGL 4.6 through Mesa's D3D12 renderer but terminates the host
  while presenting the first frame, so that known-bad renderer is refused too;
  the session and the rest of the application remain open. The installer avoids
  both paths with its bundled llvmpipe renderer. Temporary first-frame stage
  tracing used to place the failures has been removed, while the GL identity
  and actionable failure diagnostics remain.
- **A graphics driver can no longer cost the same session twice.** Refusing a
  renderer by name only helps against drivers somebody has already lost work
  to, and the failure exits cleanly, so there is no error for the notepad to
  catch and act on. Dusk Studio now records which renderer it is about to draw
  the notepad's first frame on and clears that record once a frame completes.
  A run that never comes back leaves it behind, and the next launch declines to
  open the notepad and names the renderer responsible. The notepad can also be
  switched off outright with `notepad_enabled` in `app-config.properties`.
- **macOS: the 0.13.0 disk image could not launch.** The application linked
  four Homebrew libraries by absolute path with none of them copied into the
  bundle, so the loader looked in a location that exists only on the build
  machine, and the install step rewrote the load commands after the signature
  had been sealed, invalidating it. The bundle now carries the whole
  fourteen-library closure with its install names rewritten to point inside
  itself, every binary in it is checked for a load command pointing outside,
  and the installed copy is what gets signed. Nothing in the audio path
  changed; the shipped 0.13.0 binary passes the full self-test once repaired.
- **Desktop-integration files shipped inside the macOS and Windows packages.**
  The `.desktop`, appdata, mime and icon install rules ran on every platform,
  so the disk image carried a `share/` tree beside the application and the
  installer carried one under its install root. Only the Linux packages
  consume those files, and the rules are now Linux-only.

### Changed

- **Release and build tooling.** The asset verifier now expects the six-asset
  layout that releases actually carry, instead of the ten-name layout that
  predates the consolidated checksum file, and the maintainer guide documents
  the six filenames and the single `SHA256SUMS`. The Linux release notes name
  libpipewire as a runtime dependency, which a machine without it needs in
  order to make sense of the loader error. Cutting a release is now driven by
  a `/release` command whose acceptance step requires the packaged artifact to
  be launched on each platform, which is the check 0.13.0 lacked. Dependency
  installation in CI is bounded by a timeout and switches package mirrors
  after a failure, so a sick mirror costs minutes rather than a hung job.
- **macOS sandbox documentation.** The manual described the plugin sandbox in
  terms the macOS build does not deliver; it now says what actually happens.

## [0.13.0] - 2026-08-19

The first release cut from the main line since 0.12 branched. Linux gets a
native PipeWire backend and MIDI hot-plug; macOS gets Dusk Studio's own plugin
hosts for all four formats, Audio Units included. Stems render in a single
pass, a new realtime bounce prints hardware inserts wet instead of dry, loop
recording keeps every pass as its own take, every session now carries a
notepad with a chord chart, and the whole interface zooms from half to double
size. Underneath, the audio device layer, MIDI, audio file I/O and the FFT
stopped going through the application framework and became Dusk Studio's own.

The 0.12.7 fix wave was written on the 0.12 line but never released; those
fixes are ported here and are listed below rather than under a 0.12.7 heading.

### Added

- **Session notepad.** Every session carries a notepad for lyrics and notes,
  opened from the transport bar. It is a page-style document editor - headings,
  bold / italic, bullets, numbering, quotes, task boxes and clickable links,
  with its own undo - and it writes chords over the words they land on: put the
  caret in a syllable, press Ctrl+K, and type. Completions rank diatonic chords
  first once the key is detectable, chord labels stay glued to their syllable
  as the lyric is edited around them, and the transpose buttons shift the whole
  sheet while keeping your own accidental spelling. Sections are markers such
  as `[Chorus]` on their own line. Notes save atomically beside the session as
  a plain `notepad.md` using ChordPro brackets, so the file opens in any
  chord-sheet app and follows the session through Save As. A toolbar button
  flips the page to its Markdown source and back without losing unsaved
  edits. Typing in the notepad never triggers a transport shortcut.
- **Native PipeWire audio backend (Linux).** Dusk Studio now speaks
  libpipewire directly instead of borrowing a JACK compatibility layer.
  PipeWire sinks, sources and duplex nodes list as devices of their own,
  buffer size is requested as a PipeWire quantum, and capture and playback
  share one graph cycle so they stay sample-aligned. The native ALSA backend
  remains as the fallback, including when the saved device is busy at launch.
- **Native Audio Unit hosting (macOS).** AU effects and instruments load
  through Dusk Studio's own host - discovery, rendering, session state and
  Cocoa editor views. Native CLAP, LV2 and VST3 hosting arrives on macOS in
  the same release, editors embedded in-window.
- **MIDI hot-plug (Linux).** Connecting or disconnecting a MIDI interface is
  picked up automatically; the input list refreshes with no manual rescan. A
  refresh that lands mid-take is held until the transport stops, so a take
  never loses its input part-way through.
- **Loop recording stacks takes.** Recording over a loop no longer overwrites
  the previous lap. Each pass lands as its own take, aligned to the loop
  start, and the track keeps the current take plus the last eight passes to
  cycle through from the take badge. Audio and MIDI both stack, punch inside
  the loop included; held notes and controller state carry across the seam so
  a pass never starts mid-phrase, and punch's post-roll no longer stops the
  transport part-way through a loop. A silent audio pass is still selectable -
  it may be the room tone you wanted - while an empty MIDI pass is dropped.
- **Realtime bounce.** Mixdown and stems can play the session through the
  audio device and capture the result, so hardware inserts print wet. Offered
  whenever the session uses a hardware insert; it needs a stopped transport
  and always writes 24-bit WAV at the device rate. Offline renders are
  unchanged and keep their dry-insert warning.
- **Hardware inserts on frozen tracks.** A frozen track is an audio source, so
  its strip now runs a hardware insert like any other - latency-compensated
  from the measured loop, and the latency ping works with the transport
  stopped. Mono hardware inserts gain their own I/O format (single send,
  single return) instead of being modelled as a half-empty pair.
- **UI scale control.** A slider in the audio settings panel zooms the whole
  interface, 0.50x to 2.00x on top of the OS display scaling. The interface
  rescales live as the slider moves, and the value is remembered per machine
  rather than per session. A denser console layout fits a full bank of eight
  strips plus the buses and master on a 1080p display.
- **View menu.** Full Screen (F11) and a Show Timeline toggle.
- **New folder button in the file browser.** Available on every save and
  directory-pick flow; creating a folder navigates into it.

### Changed

- **Stems render in a single pass.** Exporting stems used to re-render the
  whole session once per track with solo isolation, so N stems cost N renders
  and each one heard the master strip reacting to a single track. One render
  now captures every stem at its own tap: tracks post-fader and post-pan with
  no master processing, plus bus-group and aux stems taken at the engine's sum
  points. The whole set shares one latency trim, so the stems stay
  sample-aligned and tracks + buses + aux reconstruct the pre-master mix. A
  stems export defaults into a `stems/` subfolder instead of burying the
  session root, and warns when solo is active.
- **Engine internals.** Audio devices, MIDI in and out, audio file reading and
  writing, timers and message-thread dispatch, the FFT, and the string and
  math utilities are now Dusk Studio's own code rather than the application
  framework's. Behaviour is unchanged by design; this is the groundwork for
  the interface rewrite.
- **Groundwork for signed SFZ catalogs.** Catalog parsing and detached Ed25519
  signature verification now exist and are covered by tests. Verification uses
  trusted keys supplied by its caller; the application does not consume the
  catalog layer yet, and no key is built in. Source builds now need libsodium
  (`libsodium-dev` on Debian and Ubuntu, the vcpkg manifest on Windows).
- **License texts ship with the packages.** The tarball, the deb and rpm,
  the DMG and the MSI now carry `LICENSE` and `LICENSES.txt`, and the
  attribution list credits the notepad's UI stack (DAF, Dear ImGui, pugl and
  the components they embed) along with the CLAP headers. A completeness pass
  then covered the framework's bundled text-shaping, image and codec
  libraries, reproduced every license text that must accompany a binary - the
  AGPLv3 included - recorded per-platform version inventories, corrected the
  framework's license terms and libsndfile's real scope. The Windows
  statically-linked codec chain is now covered at its exact pinned versions -
  the LGPL-2.1 text, FLAC, Ogg, Opus and mpg123 notices read from each
  project's own license file - and the deb and rpm gained a Debian-policy
  copyright record in place of a bare license copy.

### Fixed

- **Session load.** A truncated, hand-edited or older `session.json` could
  keep the previous session's values for anything it left out - an insert
  slot's plugin, its name and colour, the whole mastering and transport
  sections. Every absent key now falls back to the model default. Values that
  are present but corrupt are checked finite and clamped to the range their
  control enforces, across track and bus fader and pan, HPF and LPF frequency,
  the whole compressor block, the EQ bands, the hardware-insert gains and the
  mastering and master floats. A corrupt aux send now resolves to OFF instead
  of unity, so a damaged file no longer opens feedback-loud.
- **MIDI sync settings.** Chase, emit and frame rate were written by the Audio
  Settings panel but never saved, so they reset every time the session was
  reopened. They round-trip now, and fall back to the model default when the
  keys are absent.
- **Console bank switching.** Changing bank left MIDI bank bindings and the
  Mackie surface pointing at the previous eight strips. Resizing the window no
  longer strands the visible page away from the bank the surface is driving,
  and a bank press made during a window drag is no longer swallowed.
- **Compressor makeup on the control surface.** The makeup encoder wrote a
  parameter no processing read, so turning it did nothing and pushing it to
  reset did nothing either. It now drives the active compressor mode's gain,
  the same one a MIDI binding drives. The optical mode's makeup was also
  labelled at half its real value everywhere it appeared, so a reading of
  +12 dB was delivering +24 dB; the numbers now match the gain.
- **Compressor threshold, ratio, attack and release on the control surface.**
  The threshold encoder wrote a parameter no processing read, and the other
  three always wrote the VCA mode's, so in optical and FET modes four of the
  five compressor encoders were silent. Each now drives the active mode's own
  parameter over that mode's real range. Pushing one resets it - threshold to
  no compression, ratio, attack and release to the mode's own default rather
  than VCA's. Attack, release and the VCA ratio also step by a percentage per
  detent instead of a fixed amount, so the fast end of the FET's range is
  reachable and the VCA's long releases and high ratios no longer take
  hundreds of turns. The optical mode has no ratio and no attack or release -
  its curve and timings are the model - so those three encoders leave it
  alone, matching the editor, which hides those knobs. A MIDI binding to the
  compressor threshold follows
  the same mapping: the controller now sweeps threshold in dB in every mode,
  where before it ran backwards in optical mode and moved the FET's input
  drive instead of its threshold. A binding that had been driving that input
  drive leaves it wherever it last wrote it - the value is saved with the
  session and is now reachable only from the strip's FET INPUT knob.
- **Compressor controls that could not reach their range in VCA mode.** The
  ratio knob stopped at 20:1 while the parameter and the manual both go to
  120:1, so a strip set higher from the control surface read back as 20:1 and
  the next touch of the knob wrote that back. The threshold handle on the
  editor's gain-reduction meter ran −60 to 0 dB in every mode, so it could
  not reach VCA's +12 dB and the bottom third of its travel was dead against
  that mode's −38 dB floor. Both now follow the active mode.
- **Cloning a track.** The clone carried every compressor value except the
  FET threshold, which the destination kept from whatever was there before.
- **Joining regions.** A join could land on the wrong slot, cut the merged
  region short, or drop the last region's fade-out; the merge now sizes from
  the latest end across the selection and carries that region's fade. Editing
  or deleting a MIDI region while the transport rolls is also safe now.
- **Loop seam.** The declick ramp silenced the run-up to the loop point
  instead of fading down into it, so every cycle had an audible gap before
  the wrap.
- **Real-time safety.** The tuner's pitch scan, the hardware-insert latency
  ping and the loudness meter's gating scan could each overrun the audio
  callback's budget on a small buffer; all three are now bounded. Empty and
  oversized blocks from the device are guarded, and a channel strip coming out
  of mute no longer replays up to a third of a second of pre-mute audio.
- **Plugin editors.** Replacing a plugin with its editor open could read freed
  memory (CLAP, LV2, VST3, and the macOS AU editor); the editor is now dropped
  with the instance it belongs to. A plugin slot also re-publishes reliably
  after a reload. Going fullscreen, or anything else that rebuilds the main
  window, used to leave a channel's native editor stranded; the editor is
  rebuilt into the new window instead, reopening straight away unless a modal
  is covering it. On Linux, an embedded VST3 view no longer comes back blank or
  off-centre after a resize, and its child windows map correctly.
- **MIDI and soundfonts.** Hung notes no longer lose their tail, CC values no
  longer diverge from what was sent, and several SF2-to-SFZ translation faults
  are corrected. A dense burst that filled the input ring but overflowed a
  smaller downstream buffer used to be dropped whole, note-offs included; every
  buffer along the path now matches the ring.
- **Interface.** Modals opened over the notepad are visible and no longer leak
  keystrokes to the transport; the on-screen keyboard's note keys no longer
  double as transport shortcuts; modal teardown, plugin editor embedding and
  timer shutdown gaps are closed.
- **Narrow windows.** Shrinking the window used to squeeze the faders past
  the point of being playable and let the strips run under the bus and master
  columns. Console sizing is now driven from one place: a page holds as few as
  three channels at the minimum width, the page buttons and their number-key
  shortcuts follow, and the visible page stays in step with the control
  surface's fixed banks of eight across a resize.
- **Input metering while armed.** An armed audio track monitored through the
  interface showed no level in the Recording stage unless IN was enabled, so
  a hardware-monitored input looked dead while it was being played. Arming an
  unfrozen audio track now meters its live pre-fader input; IN remains the
  explicit override, and retained, MIDI and frozen tracks keep their own
  meter source.
- **Opening a session while one is running.** The hand-off to the already-open
  instance could discard unsaved work or let two instances write the same
  session folder.
- **MIDI input shutdown.** Closed a window where a MIDI input could dispatch
  into a callback that had already gone away.
- **Monitoring click in offline renders.** An enabled play-along metronome
  printed into the render; it is a monitoring aid and never prints now.
- **Mastering view playback.** The waveform no longer shimmers as the playhead
  advances, and clicking a button in the view no longer swallows the Space
  play / stop toggle.
- **Audio device changes.** Switching backend no longer raises "Audio device
  disconnected" while you are still choosing an interface. On ALSA, a
  `plughw:` device is no longer mistaken for the raw card of the same number
  and clock-linked to it, and changing the period count now actually reopens
  the device instead of waiting for the next manual switch.
- **Windows plug-in scanning.** The MSI now includes
  `dusk-studio-plugin-host.exe` beside the main application. The helper was
  built but omitted from CMake's install set, so every third-party plug-in was
  left unscanned and the scan completed immediately with a
  sandbox-host-unavailable warning. The Windows packaging script now validates
  the staged install contains both executables before creating the MSI. The
  scanner also mangled plug-in paths containing non-ASCII characters - a
  user name with an accent was enough - so those plug-ins scanned as empty;
  the helper now reads its arguments as UTF-16 and converts them itself. And
  when a scan quarantines files, the report now says how many and where the
  cache lives instead of silently skipping them on every later scan.
- **Windows with a busy ASIO driver.** If the saved audio device could not be
  opened at launch - an ASIO driver held by another application, or powered
  off - Windows was left with no device at all, and every plug-in and
  soundfont load was refused with no explanation. Startup now falls back to
  another backend's default device (without re-entering the driver that just
  failed) and says what happened, including that loading is disabled while no
  device is open.
- **Soundfonts on Windows.** SFZ and SF2 files under paths with non-ASCII
  characters failed to load; file reading and writing now hand the operating
  system proper wide-character paths.
- **Soundfont failure recovery.** An `.sfz` whose samples cannot be found no
  longer "loads" as a silent instrument. A failed first load leaves the slot
  empty and names the missing samples; a failed Reload or Browse keeps the last
  successful file reference and SF2 preset. If a saved SF2 preset is no longer
  playable, Dusk Studio reports the fallback and loads preset 0 so the slot
  remains playable.
- **Notepad on Windows.** The notepad's renderer did not compile under MSVC,
  which would have shipped a Windows build without the release's headline
  feature; the GL functions it needs are now loaded at run time the same way
  the rest of the UI stack does, and the Windows test workflow builds the
  notepad on every push so it cannot regress unnoticed.
- **Package contents.** The deb, rpm, DMG and MSI included the application
  framework's entire source tree, its build tool and its CMake config -
  roughly 65 MB and three thousand files nothing at runtime reads, claiming
  paths a real framework package would own. The install set is now the
  application payload alone.
- **Manual.** The control-surface chapter still described the pre-0.13 bank
  behaviour; it now explains the two axes - screen pages sized by window
  width, the surface's fixed banks of eight - and how they stay in step. The
  notepad chapter matches the shipping editor, the keyboard reference gains
  the notepad shortcuts including the word-motion keys macOS actually uses,
  and the PDF renders the sharp and flat signs instead of dropping them.
- **Build docs.** The source-build instructions referenced a donor checkout
  layout that no longer exists, omitted the submodules and the notepad's UI
  dependencies, and marked packages optional that configure requires; a
  source build now follows them as written.
- **Linux builds.** No workflow installed the PipeWire development package,
  so the probe missed on every runner and the published Linux artifact
  carried the ALSA backend alone - the native PipeWire backend this release
  headlines has never actually shipped in a binary. The Linux builds install
  the package, and a configure that cannot find it now fails outright rather
  than dropping the backend in silence.

## [0.12.6] - 2026-07-25

Beta patch on the 0.12 line: manual recording latency compensation for
interfaces that misreport their round-trip latency.

### Added

- **Manual recording latency offset.** Audio Settings > Advanced gains an
  offset (in samples) applied to every recorded take at placement, for
  interfaces whose reported latency leaves overdubs drifting. Count-in, the
  write gate, and MIDI placement are unaffected; a shift that would cross
  timeline zero trims the take's head instead of playing it late, and a take
  fully consumed by the offset is surfaced rather than silently discarded.
- **Sample readout in the region editor.** The status bar shows the cursor
  position - or range start and length - in raw samples, so a loopback
  calibration recording can be measured directly.

### Fixed

- **Stream leak** when WAV writer creation failed at record start.
- **Import races** in the region editor.
- **Device restarts.** A pending DSP restart now defers to transport stop and
  is consumed at every stop, and teardown around the restart is thread-safe.
  The fallback device choice persists across restarts.

### Changed

- **Audio settings layout.** Advanced rows aligned, effect oversampling on its
  own row, Rescan devices moved into the Audio section.

## [0.12.5] - 2026-07-18

Beta patch: the Windows build of 0.12.4. Same feature set, now compiling on
every platform.

### Fixed

- **Windows build.** 0.12.4 failed to compile on MSVC - a `juce::WeakReference`
  built inside a lambda init-capture, which MSVC rejects and Clang accepts, so
  macOS and Linux were unaffected. Constructed as a named local instead.

## [0.12.4] - 2026-07-18

Beta patch on the 0.12 line: a filterable, program-grouped preset browser for
multi-preset SoundFonts.

### Changed

- **SoundFont preset picker.** Loading a multi-preset `.sf2` (GM/GS/XG) now
  opens a compact, filterable grid instead of one long scrolling dropdown.
  Presets group program-first - an instrument and its bank variants list
  together, drum kits last - each shown as `PPP [bank] Name`. Type to filter by
  name or number; the popup stays short and reads across in columns.

## [0.12.3] - 2026-07-15

Beta patch on the 0.12 line: monitored inputs now feed their aux sends during
playback.

### Fixed

- **Aux sends on a monitored input during playback.** With **IN** engaged,
  pressing PLAY selected only the disk take for channel-strip processing, so
  an audio track's live monitored input - and every aux send fed from it -
  went silent, returning only on Record - so a vocal monitored with reverb
  lost the reverb while playing along, then got it back on record. Live input
  now runs the full channel strip during playback, so
  its sends (headphone reverb/delay while tracking) sound in every transport
  state. The audio twin of the 0.12.1 live-play-along fix.

## [0.12.2] - 2026-07-13

Beta patch on the 0.12 line: fixes a crash when bouncing, rendering stems,
or freezing a track through a CLAP (or VST3/LV2) plugin insert.

### Fixed

- **Mixdown crash with native plugin inserts.** Bouncing to a file, rendering
  stems, or freezing a track could crash when a channel or aux strip hosted a
  CLAP plugin. The offline render detaches the audio device and re-prepares
  the engine, which reaches every hosted plugin's activate/deactivate - the
  CLAP contract (and VST3/LV2) requires those calls on the main thread, but
  they were running on the bounce worker. The re-prepare now marshals to the
  message thread, so the plugin's thread contract is honoured. Shutting down
  mid-bounce can no longer leave a dangling callback either.

## [0.12.1] - 2026-07-12

Beta patch on the 0.12 line: live play-along, control-surface calibration,
and a Windows plugin-scan crash.

### Fixed

- **Live play-along during playback.** An armed, input-monitored instrument
  or MIDI track went silent the moment PLAY was pressed and came back on
  STOP - the playback path never merged live input. With **IN** engaged the
  live controller and on-screen keyboard now sound on top of the timeline
  while the transport rolls.
- **Control-surface fader calibration.** The MCU fader map was linear in dB,
  so a surface's printed **0** landed around -10 dB on screen. Faders now
  follow the standard Mackie taper in MCU mode and for hand-mapped pitchbend
  fader bindings alike: printed 0 means 0.0 dB, full-up +12, and motor
  positions round-trip exactly.
- **Windows plugin-scan crash.** The out-of-process scan sandbox never
  actually engaged on Windows (the helper binary was looked up without its
  .exe suffix), so one bad or unauthorized plugin could take down the whole
  app during a scan. The sandbox now runs; a plugin that hangs on a license
  dialog is quarantined after 30 s with a distinct reason; if the sandbox
  is unavailable, third-party plugins are skipped and reported instead of
  scanned in-process; cancelling a scan no longer blacklists the plugin in
  flight.
- **Deterministic bounces.** Live MIDI input can no longer print into an
  offline bounce, stem render, or track freeze.

### Changed

- **Track input picker.** The I/O popup now carries a title with the track
  name, a caption on every field (Mode, Input L/R, MIDI port, Channel, MIDI
  out), a labelled MIDI-activity LED, equal-width dropdowns, and honest
  wording: the follow-track default reads "In N (follow)" and empty
  selections read "None" everywhere.
- **One interaction grammar for strip sections.** EQ, COMP, AUX and TAPE behave
  identically on channel, bus and master strips, expanded or compact:
  left-click toggles the section, right-click opens its menu (character or
  mode, reset where supported, open editor), double-click opens the editor.
- **Update banner links to Patreon.** The startup dialog's update notice is
  clickable and opens the downloads page.
- Clearer startup messages when no usable display is found (headless vs
  Wayland-without-XWayland vs unreachable X server).
- Mixer-style controllers with a Mackie/MCU emulation mode (Tascam Model 12
  and similar) should use MCU mode rather than hand-mapped MIDI bindings -
  the manual's control-surface chapter now says so and explains why
  (bindings are one-way: no LEDs, no motor feedback, no transport).

## [0.12.0] - 2026-07-11

Beta. The biggest release so far: Linux-native plugin hosting across CLAP,
LV2 and VST3 (effects and instruments), a production-readiness pass over the
whole engine — sample-rate safety, seamless looping, Save As that takes your
audio with it, latency compensation across every path — and new delivery
options for the master. This cut also brings the console EQ on every channel
and bus onto the new-generation EQ core (a subtle, deliberate re-voicing —
see Changed) with a lighter CPU footprint, and fails with clear instructions
instead of a core dump when launched on Wayland without XWayland.

### Added

- **Native plugin hosting on Linux (CLAP / LV2 / VST3).** Effects and
  instruments load through Dusk Studio's own hosts (picker rows **CLAP**,
  **LV2-Native**, **VST3-Native**) instead of the standard hosting layer.
  Editors embed reliably on Wayland desktops, parameters are automatable and
  MIDI-learnable (including "learn last-touched knob"), state persists in the
  session, multi-plugin bundles resolve to the right plugin, and discovery is
  crash-safe (sandboxed scans; native LV2 discovery never executes plugin
  code). Native instruments get full MIDI delivery, a CC bridge, and the
  track-mode flow. LV2 instruments join in this release — if one doesn't
  appear in the instrument picker after updating, run **Scan plugins** once
  (older plugin caches predate LV2 instruments).
- **Session sample rate.** A session remembers the rate its audio was made
  at: opening it switches the device to that rate automatically, and Dusk
  Studio warns loudly when it can't — or when the device rate changes
  mid-session. No more silently detuned projects.
- **Mastering delivery presets.** Export master as 24-bit WAV at the session
  rate, **16-bit 44.1 kHz WAV with TPDF dither** (CD spec), or MP3 320 kbps.
  MP3s now carry a proper Info header so players report duration and seek
  correctly.
- **MIDI soft takeover (pickup).** Settings → General: a bound knob or fader
  stays dormant until it crosses the parameter's current position instead of
  snapping it on first touch. Covers all continuous mixer targets.
- **Autosave cadence.** Settings → General: 15 seconds to 5 minutes.
- **LV2 file-backed state.** A sampler's loaded bank or a convolution
  reverb's impulse response is snapshotted into the session's `state/lv2/`
  folder on save and travels with the session, including through Save As.
- **Send-effect latency compensation.** A latent plugin on an aux return
  (lookahead comp, linear-phase EQ) no longer flams the wet signal against
  the dry mix — the master stage aligns every path, metronome included.
- **Background imports.** DP-song import and SF2/SFZ soundfont loads run on
  worker threads behind progress dialogs with Cancel; the interface stays
  responsive through multi-minute imports and GM-bank loads.
- **DP import decodes time signature.** A song's time signature (numerator /
  denominator) is read from `song.sys` and applied on import, alongside the
  existing tempo / marker / mixer recall.
- **CLAP scan cache.** Scanned CLAP descriptions persist in a sidecar cache,
  so the picker is populated at launch without a re-scan.

### Fixed

- **Save As takes the audio along.** "Save As…" now copies every
  session-owned file (takes, take history, freeze renders, a session-local
  mastering source) into the new folder and rewrites the session to match.
  Previously the new session silently referenced the old folder — deleting
  it lost every region.
- **Seamless looping.** Loop playback no longer drops out at the top of each
  cycle, bleeds material from past the loop point, or skips the loop
  downbeat; the seam gets a short declick ramp.
- **Bounce correctness.** Mixdown length now accounts for MIDI regions and
  frozen tracks (a virtual-instrument song no longer renders as six
  seconds); a cancelled or failed bounce deletes its partial file instead of
  overwriting your last good one; disk-full during the MP3 flush fails the
  bounce instead of reporting success; freezing a track with a latent insert
  no longer bakes that latency in as a delay.
- **Mastering player pitch.** A mix whose sample rate differs from the
  device's is resampled — it used to preview and export fast and sharp.
- **MIDI clock stability.** The emitted clock no longer drifts at fractional
  samples-per-tick tempos; hardware slaved to Dusk Studio stays locked over
  a full song.
- **Undo coverage.** A MIDI overdub that replaces exactly one region is
  undoable; MIDI regions can be deleted from the arrangement (context menu
  and Delete key, both undoable).
- **Session load hardening.** A truncated or hand-edited `session.json` can
  no longer leave the previous session's tracks, buses or aux lanes playing
  under the new session's name; out-of-range automation times and
  non-finite values are clamped on load.
- **Import robustness.** Imports stream in bounded chunks (a long stem no
  longer allocates gigabytes), resample through a windowed-sinc kernel,
  land sample-aligned on the timeline, and no longer overwrite each other
  when two hit the same track within a second. Malformed or crafted `.sf2`
  files are rejected instead of exhausting memory.
- **DP import fader + pan recall.** Channel faders and pan are now read from
  the device's actual mixer array (0xC4) with a calibrated byte-to-dB curve,
  instead of the wrong record offset that recalled unity / centre for every
  track.
- **Transport taps.** REW/FFWD taps jump to the previous/next marker in any
  transport state (stopped taps used to rewind to zero).
- **Tuner pitch accuracy.** The pitch detector read consistently sharp
  (about a semitone at low notes); it now locks on the true period and reads
  within a few cents.
- **Freeze while rolling.** Freezing/unfreezing now requires the transport
  to be stopped — the render used to interrupt a live take.
- **Control surface readout.** The MCU bar/beat display is correct at
  sample rates other than 48 kHz.
- **Text fixes.** UTF-8 punctuation in the import windows no longer renders
  as mojibake; menu-bar tooltips that exceed one line wrap instead of
  clipping.
- **MTC.** SMPTE hours wrap at the 24-hour boundary (the emitted hours field
  stays within the 0-23 spec range).
- **No more popup flash while renaming.** Right-clicking inside a
  double-click rename field (track / bus / aux names, region gain and fades,
  the transport clock) no longer flashes a native menu window on
  X11/Wayland; the in-window behaviour now covers every text field.

### Changed

- **Console EQ engine.** The channel-strip and bus EQ moved to the
  new-generation parallel-summing console core (the engine behind 4K EQ
  version 2). Band interaction and the brown/black voicings track the
  hardware model more closely, and an engaged EQ carries a trace of
  transformer character even when flat. Existing sessions will sound
  slightly different on the strip EQ at the same settings; the compressors
  are bit-identical. The channel EQ/compressor path also costs roughly
  10-20% less CPU.
- **Launching without a display.** On a Wayland session without XWayland,
  Dusk Studio now prints instructions for enabling it and exits cleanly
  instead of crashing (#56). An X11 display (XWayland on Wayland desktops)
  remains a requirement — now stated in the manual.
- **MIDI engine internals.** Device enumeration, input routing and the
  clock/MTC output path were modernised. Behavior is intended to be
  identical; report any regression, especially external clock/MTC timing.
- **Dusk-native UI sweep.** The remaining stock-JUCE dialogs and pickers
  (including the last native alert on the stem-overwrite prompt) now use
  Dusk Studio's in-window equivalents — no more separate OS windows fighting
  Wayland stacking.
- **Update notice.** The "update available" badge moved from the startup
  dialog's sidebar to a banner above the Recent Sessions list.
- **Bus compressor.** Stereo link shares the sidechain across L/R with a
  continuous link amount, verified on both the native and oversampled paths.

## [0.11.1] - 2026-06-24

Patch release on the 0.11 Beta line: top-row layout, a playhead-chase option, an
editor grid, shortcut cleanup, and a batch of fixes.

### Added

- **Chase / Follow playhead.** The timeline and the audio / MIDI editors can
  scroll to keep the playhead in view during playback - a toolbar toggle plus a
  "Follow playhead by default" option in Settings.
- **Bar / beat grid in the region editors.** The audio and MIDI editors draw
  adaptive beat / sub-beat ticks on the ruler and a grid over the content, denser
  as you zoom in.
- **Raspberry Pi (arm64) Linux tarball.** Release builds now publish an aarch64
  tarball alongside x86_64.

### Changed

- **Top-row layout.** The stage selector (RECORDING / MIXING / MASTERING / AUX)
  moved into the menu row; the timeline controls (Snap / zoom / Chase) sit in the
  transport row, grouped with the bank buttons under the stage selector and shown
  only when the timeline is open.
- **Keyboard shortcuts.** Plain number keys 1-4 switch channel banks; Cmd/Ctrl+1
  to 4 switch stages. **T** shows / hides the timeline. **Cmd/Ctrl+E** is the one
  split shortcut everywhere (tape strip, audio editor, piano roll).

### Fixed

- **Audio device busy at startup.** When the saved device is in use or won't
  open, Dusk Studio now falls back to another available device with a notice
  instead of opening a silent session that can't play.
- **ALSA crash** on interfaces with fewer than 32 channels (an out-of-range
  channel index could corrupt the heap).
- **Bounce dialog freeze / crash.** Closing or cancelling a bounce no longer
  blocks the message thread or aborts on teardown.
- **Reopened sessions** no longer show leftover regions from a previously larger
  session.
- **Verbatim audio import.** Imported audio is copied byte-for-byte when its
  sample rate and channel count already match the session - no needless re-encode.
- **MIDI editor playhead** is smooth when zoomed in (fractional-tick positioning).
- **Tape-strip markers** no longer paint over the track-name column when the
  timeline is scrolled.
- **Tooltips** no longer cover the stage selector.
- **Linux app icon.** The desktop entry's StartupWMClass now matches the window
  class, so the dock / taskbar shows the Dusk Studio icon instead of a generic one.

## [0.11.0] - 2026-06-24

Built to a production-grade bar; shipped as a Beta. 1.0.0 is reserved for
the public stable declaration.

### Added

- **MP3 bounce / export.** Bounces and the mastering *Export master* can write
  320 kbps MP3 (CBR via libmp3lame) — name the output `.mp3` instead of `.wav`.
  WAV (stereo 24-bit) stays the default, and stems always stay WAV so they keep
  sample-accurate alignment for re-import. libmp3lame is auto-detected at build
  time; absent, the option is hidden and bounces stay WAV-only.
- **Import DP Song (experimental).** Reads a raw TASCAM DP-24 / DP-24SD / DP-32
  song folder off the SD card and reconstructs the session — each recorded
  fragment onto its own track with the right rate / bit-depth / stereo pairing,
  a confirmation dialog of what was found, and (where decodable from `song.sys`
  / a master mixdown) recovered clip positions, mixer fader/pan/EQ, tempo and
  markers. Marked experimental: parts of the format are reverse-engineered.
- **Plugin-scan validation.** A scan now drops dead entries — an empty / hollow
  `.vst3` bundle or an LV2 whose bundle was uninstalled — so the picker never
  offers a plugin that can't load. Filesystem + live-search-path checks only; no
  plugin is instantiated.
- **Dusk-native audio device selector.** Replaces JUCE's stock device-selector
  with a native backend / output / input / sample-rate / buffer-size picker that
  surfaces device-open errors as in-window alerts (no native popup), and opens
  every device channel so the main-output pair menu finds all active pairs.
- **Multicore DSP setting.** The Audio Settings panel exposes an in-app control
  for parallel strip DSP — Auto (uses spare cores), Off (serial), or a pinned
  worker count — persisted per machine. (`DUSKSTUDIO_AUDIO_WORKERS` still
  overrides it for CI / power users.)
- **Hardware-insert ping while stopped.** The insert chirp test runs with the
  transport stopped and IN off, sending the tone only to the insert's device
  output pair while master / bus / aux stay silent.
- **Transport tempo display.** The transport bar shows the tempo at the playhead
  (tempo-map aware) and edits it through the same undoable prompt as the ruler.
- **Marker rename on creation.** Adding a marker opens a rename prompt immediately.
- **Supporters credits panel.** A "Special Thanks" panel lists the project's
  Patreon / GitHub Sponsors supporters (built only when the credits header is
  present).
- **Mastering-EQ spectrum analyzer.** A real-time FFT overlay on the mastering
  EQ draws the post-EQ spectrum behind the response curve; toggle it with the
  FFT button in the panel's top-left.
- **Mastering-section visual pass.** Higher-contrast knobs (value-arc rings),
  raised-panel / recessed-well depth tiers, idle meter-well scales, a stronger
  loudness cluster, and a waveform with a time ruler, played/unplayed colouring,
  and a clearer playhead. The mastering-EQ low band now defaults to 50 Hz.
- **Optional out-of-process plugin sandbox.** Third-party plugins can run
  in a sandboxed child process on all three OSes (launch with
  `DUSKSTUDIO_USE_OOP_PLUGINS=1`) so a crashing plugin doesn't take the
  session down. In-process remains the default — the cross-process editor
  path added UI latency. Plugin scanning is always sandboxed, and plugin
  instantiation moved off-thread, so loading a heavy synth doesn't freeze
  the UI.
- **Automatic cross-track plugin delay compensation (PDC).** Tracks with
  latency-reporting inserts stay sample-aligned with the rest of the mix.
- **Undo, broadly.** Piano-roll note edits, automation breakpoint edits,
  tape-strip menu edits, tempo-map edits, and track / bus / aux rename +
  colour changes are all undoable.
- **Tempo editing from the ruler.** Right-click the bar ruler to add / edit
  tempo points, drag markers left/right to move them, wider hit zones, and
  the bar-1 anchor stays protected. The separate Grid edit mode is gone.
- **Timeline interaction pass.** Left-click moves the playhead (snapped to
  grid when Snap is on), drag on the ruler sets loop / punch ranges, and the
  Snap on/off + grid-resolution control is back in the tape-strip header.
- **MIDI Learn for per-track EQ frequency + Q** (band gain was already
  mappable).
- **Arrow-key focus across the 24 channel strips**, plus stage / bank
  keyboard shortcuts, tooltips, and an in-app shortcut reference.
- **Song-section display.** The transport shows the current section name
  (from markers) next to the clock.
- **Double-click the DSP readout to reset the xrun counters** after fixing
  whatever caused a dropout.
- **Update notice.** The startup dialog checks for a newer release and
  shows a flashing UPDATE badge in its sidebar when one exists; silent
  when up to date or offline.
- **Multi-output routing (Tascam-style cue/monitor sends).** The audio device
  can open more than two outputs (Audio settings). Each AUX return lane can be
  routed to its own physical output pair for an independent headphone / cue mix,
  fed by the existing per-channel pre-fader sends; the tap is taken before the
  return fader and mute, so those still govern only the fold into the master.
- **Selectable main output pair.** The master mix can be sent to any open output
  pair (Audio settings → Main output), freeing 1-2 for a control-room or cue
  feed. An aux routed to the master's pair sums in.
- **DP-24-style multiband compressor presets.** Nine genre starting points
  (Basic CD, Pop, Pop Rock 1/2, Rock 1/2, Classic, Dance, R&B Hip Hop) in the
  mastering comp header, mapping the three-band chart onto the multiband comp
  with the high-mid band disabled.
- **Piecewise tempo map (Grid edit mode).** Songs can change tempo over time:
  add / drag tempo points on the bar ruler in Grid mode; the bar ruler, grid
  snap, region-editor ruler, BPM control, piano roll, MIDI scheduler and
  metronome all follow the map.
- **Limiter Mode + Stereo-link.** Mastering limiter gains a Mode selector
  (Modern / Transparent / Punchy) shaping hold + release, and a Stereo-link
  toggle (linked GR vs per-channel).
- **Punch pre-roll / post-roll enable toggles** — arm playback before the
  in-point and auto-stop after the out-point.
- **Open a session from the command line / file manager.** Positional session
  path on launch and a running-instance hand-off, with the `.desktop` MIME
  association restored.
- **Portable Linux tarball + installer** replacing the AppImage: a
  run-in-place program directory plus an `install.sh` that registers the
  launcher / icon / MIME (the Reaper model).
- **Raspberry Pi (arm64) build-check CI.**

### Changed

- **Sessions are portable.** Audio file paths are stored relative to the
  session folder; loading re-roots stale absolute paths and lists any file
  it genuinely can't find instead of silently playing silence. Renaming the
  session folder or moving it between machines now just works.
- **Disengaged EQ / comp / tape sections skip their DSP** with click-free
  toggles — lighter CPU on mostly-clean mixes.
- **Take history capped at 8 per region** (was 20).
- **Stage tabs reordered** to RECORDING | MIXING | MASTERING | AUX.
- **Import... renamed to Import Audio or MIDI...**
- **Mastering limiter rebuilt as a true-peak brickwall limiter.** 4×
  oversampled lookahead limiting with a hard inter-sample-peak ceiling,
  monotonic-min gain envelope, and hold + smooth release — replaces the
  previous sample-peak design that pumped like a compressor.
- **Limiter "Threshold" control now makes sense.** Pulling the handle down
  drives more signal into the ceiling (louder, denser) instead of only
  attenuating.
- **Mastering layout rebalanced.** The starved limiter panel gets more width,
  the loudness readouts (TP / M / S / I) group into one cluster, and Export
  master moves up to the header beside Load latest mixdown.
- **Tape-strip track-label column auto-sizes** to the longest track name
  instead of clipping at a fixed width.
- Release CI (Linux / macOS / Windows) gates publishing on the test suite;
  version metadata corrected (24-channel, 0.11.0).

### Fixed

- **DP import offset-recovery works off macOS.** The fragment-to-mixdown onset
  aligner ran its FFT in place, which silently produced garbage on the non-vDSP
  backend used on Linux / Windows — so every fragment came back unplaced. Uses
  distinct in/out buffers now.
- **Shutdown / lifecycle.** The audio engine now removes its MIDI-input callback
  on teardown (a shutdown use-after-free if MIDI arrived mid-close); seven UI
  components stop their refresh timer in their destructor before members tear
  down.
- **Unsaved-changes prompt on more paths.** Open, Open Recent and New-from-
  Template now warn before discarding unsaved work, matching New Session.
- **Edit cursors on Linux/Wayland.** The piano-roll Grab hand and the tape-strip
  scissors now render reliably (the previous hide path failed on some window
  managers); the piano-roll "Key snap" toggle now actually snaps placed/dragged
  notes to the scale; the tape-strip Cut shows a dashed cut-preview line.
- **Session-load validation.** Out-of-range transport / master fields in a
  hand-edited or corrupt `session.json` (zero tempo / beats-per-bar, NaN gains)
  are clamped on load instead of dividing by zero or propagating NaN.
- **MP3 export edges.** A failed writer no longer leaves a 0-byte file behind;
  a typed `.mp3` falls back to WAV on a build without libmp3lame.
- **Metronome count-in clicks land on the beat.** Count-in (negative-playhead)
  pre-roll no longer mis-times its clicks crossing the bar line.
- **Tempo entry works on comma-decimal locales.** The BPM / tempo fields parse
  "127.6" the same on French / German systems as on English ones, and reject
  partial junk ("123abc") instead of silently taking the numeric prefix.
- **Data-integrity hardening.** Session save is now genuinely atomic (a
  crash mid-save can no longer lose both the old and new file); recovering
  from an autosave immediately persists the recovered state instead of
  silently discarding it on quit; a fast stop + re-record within the same
  second can no longer overwrite the previous take's audio.
- **Crash fixes.** Stopping the transport during dense playback could
  free disk readers under the audio callback; quitting with the audio
  settings, plugin scan, or a bounce in progress could tear down dialogs
  after the engine was gone. Both classes closed.
- **Real-time safety.** MIDI clock / MTC and per-track MIDI output are
  delivered through a dedicated thread instead of locking inside the audio
  callback (periodic xruns while rolling with MIDI out engaged); the
  Mastering player no longer reads from disk on the audio thread.
- **Send-effect tails.** Aux reverb / delay tails are no longer cut off
  the moment the dry signal stops.
- **Loading an older session over a newer one** no longer inherits the
  previous session's hardware-insert enable, automation mode, or markers.
- **The chosen audio device setup persists across restarts.**
- **Changing the oversampling factor actually re-prepares the DSP** without
  a full device restart.
- **Declining to save on quit discards the autosave**, so the next launch
  doesn't offer to "recover" the work you chose to drop.
- **Smoother playhead band repaint** (driven by the display vblank).
- **Windows MSI creates Start Menu + desktop shortcuts.**
- **AUX tab no longer flashes plugin-editor windows when opened.**
- **Region editor's Draw tool paints automation without moving the region**,
  and edit-tool cursor glyphs match the OS cursor size.
- **Non-fatal X11 errors raised by plugin editors are swallowed** instead
  of terminating the app (Linux).
- **Mastering comp display.** Gain-reduction meters are now live during
  playback, and applying a preset refreshes the band knobs / crossovers (the
  embedded panel previously only synced on a manual band-click).
- **Audio settings layout** no longer overlaps the Main-output row with the
  sample-rate / buffer controls when many outputs are enabled.
- **Packaging scripts hardened**: gated the destructive `rm -rf` install dir,
  empty-VERSION and missing-source guards, and a special-character-safe rewrite
  of the desktop `Exec=` line.
- **Tempo-map real-time safety**: tempo-map edits during playback are now
  thread-safe and can't corrupt playback, and the bar-1 anchor is protected
  from deletion.
- **File import** retries transient file-lock opens (Windows).

## [0.10.0-beta.1] - 2026-05-29 — first beta

Architectural-audit sprint: every "Working" cell in the README's
Status table is now also reviewed for real-time safety, lifecycle
correctness, cross-platform CI coverage, and documentation parity.
24 commits since 0.9.0, 148 Catch2 tests green across Linux
(amd64 + arm64), macOS, and Windows.

### Added

- **MIDI binding targets (H3, Phase 5a + 5b)** — 10 new mappable
  destinations covering parts of the mixer that previously had no
  MIDI Learn surface:
  - Per-track toggles: EQ on/off, compressor on/off, hardware
    insert bypass
  - Bus EQ band gain (packed bus × band, 3 bands per bus)
  - Master Pultec EQ: low boost, high boost
  - Master bus compressor: threshold, makeup, ratio
  Bank-relative variants of every per-track target keep an 8-fader
  controller useful for the 24-track surface.
- **Accessibility (H4, Phase 4a)** — every channel-strip slider
  now has an accessibility title + domain-formatted value text.
  VoiceOver and Orca read e.g. *"Track 1 Fader, -4.2 dB"* on
  focus. Static text-input dialogs (rename region, rename marker,
  edit label) render inside the main window via the EmbeddedModal
  framework — no native popups that escape the screen reader's
  focus tree.
- **Hot-unplug detection (H5, Phase 4b)** — AudioEngine
  subscribes to AudioDeviceManager change broadcasts; an
  unexpected device disappearance force-stops the transport,
  surfaces a UI alert ("device disconnected"), and leaves the
  session intact in memory + on disk. Reconnect or pick a new
  device and playback resumes.
- **macOS in-process plugin editor + OOP DSP (C6, Phase 3c)** —
  dual-load shell pattern: parent process loads the plugin's
  editor in-process while the OOP child keeps running the DSP.
  Eliminates cross-process NSView reparenting (a research
  problem) and gives Mac users a working OOP plugin pipeline
  without the fragile CARemoteLayer dance. Bidirectional
  parameter mirror over IPC keeps the in-process editor and the
  OOP DSP instance in sync; an atomic loop-breaker flag prevents
  echo storms.
- **Linux arm64 build** — CI now matrices Linux on amd64 +
  arm64 (Raspberry Pi 4 / 5 territory). JUCE's NEON-side
  SIMDNativeOps<long long> alias is patched the same way the SSE
  side is.
- **ThreadSanitizer CI** — Linux sanitizer workflow runs the
  Catch2 suite under TSan on every PR + push. Standing JUCE-
  internal patterns (WaitableEvent / TimeSliceThread /
  AbstractFifo) are suppressed via `tools/tsan_suppressions.txt`;
  Dusk Studio code stays fully instrumented.
- **Windows tests workflow** — Catch2 suite now builds + runs on
  Windows MSVC every push. The IPC-stub round-trip test is
  temporarily hidden on Windows pending a named-pipe timing
  investigation.
- **Schema versioning + migration** — `SessionSerializer`
  format-version is now 2 (was 1). Loaders read v1 + migrate
  forward; tests pin both the safety branch (unknown lower
  version refused) and the v1 → v2 advance.
- **Hash-based autosave dedup (M8)** — autosave timer compares a
  32-bit hash of the volatile-state-stripped JSON instead of a
  full juce::String equality scan. Memory + CPU win on 24-track
  sessions.
- **Patreon + GitHub Sponsors pricing tiers** documented in
  README + MANUAL: $3/$5/$10 Patreon recurring, $27 one-time
  (current major), $49 lifetime (current + next major).
- **First-time-launch walkthrough** in MANUAL for unsigned
  binaries — per-OS macOS Gatekeeper + Windows SmartScreen
  bypass steps.
- **Windows ASIO-first device selection** — the AudioEngine
  pre-registers Windows backends in preference order (ASIO →
  WASAPI exclusive → WASAPI shared → DirectSound), so the default
  device lands on the lowest-latency backend that actually has
  devices. A machine with no ASIO driver falls through to WASAPI
  exclusive instead of an empty device list — onboard-audio users
  still get a usable low-latency default.
- **Out-of-process plugin scanning** — third-party plugin
  discovery (VST3 / LV2 / AU) runs in the `dusk-studio-plugin-host`
  child via a new `--scan` mode, so a plugin that crashes or hangs
  during discovery takes down only the child. The parent times the
  scan out (30 s), kills a hung child, and blacklists the file, so
  a single bad plugin can no longer crash the app on first scan.
  Backed by a dead-man's-pedal that quarantines a culprit if the
  app itself dies mid-scan. Falls back to in-process scanning when
  the host binary is absent.

### Fixed

- **Audio-thread parameter writes (C1, Phase 2)** —
  `PluginSlot::setParamNormalised` no longer calls
  `param->setValue` directly from the audio thread. Real plugins
  observed in the wild (Diva, Massive X, Spitfire BBC SO) take
  std::mutex inside their parameter-change paths. The audio
  thread now pushes into a 256-deep SPSC FIFO; a 30 Hz
  juce::Timer on PluginSlot drains the queue and calls
  setValueNotifyingHost on the message thread. Eliminates a
  long-standing class of CPU-spike-under-MIDI bug.
- **Atomic memory-ordering pairs (C2)** — `syncOutputIdx` audio-
  thread reader switched from relaxed to acquire so it pairs
  cleanly with the message-thread release stores in
  rebuildMidiOutputBank + AudioSettingsPanel.
- **RecordManager UAF on forced teardown (C4 + C5, Phase 1)** —
  `stopRecording` now bails the writer / midiCapture teardown
  when the bounded audioInFlight drain exceeds 1000 yields; the
  next startRecording gates on audioInFlight == 0 to avoid
  overwriting an in-flight slot. Closes a stuck-audio-thread
  UAF.
- **PluginSlot lifetime races (Phase 4c)** — five findings
  closed: ParamWrite epoch-guarded for plugin replace, OOP
  fallback in applyParamWriteOnMessageThread, dtor leak path
  when shell wrapper is outstanding, stale shellInstance on
  plugin swap, ChildParamListener atomic per-param state, shared
  SinkState lifetime for callAsync lambdas. Plus
  ChannelStripComponent shellEditor leak on factory failure.
- **macOS Authenticode helper, Windows SmartScreen bypass docs**
  match shipping behaviour (binaries are unsigned).
- **CI cross-platform issues** — macOS missing JUCE include,
  arm64 GCC `juce::String += unsigned int` ambiguity, MSVC
  M_PI undeclared (Catch2 transitive `<cmath>`), MSVC strict
  lambda capture for constexpr locals, donor-version-dependent
  test assertions hidden via Catch2 `[.]` tag.
- **Gain-reduction meter on silent tracks** — the per-track
  silent-skip fast path now zeroes the GR meter atom on its early
  return, so a silent track reads 0 dB reduction instead of
  holding the last computed value (matches the comp-bypass path).
- **ALSA RT priority with unlimited RLIMIT_RTPRIO** —
  `RLIM_INFINITY` previously narrowed to -1 under a signed cast and
  selected the *lowest* SCHED_RR priority (the opposite of intent);
  it is now treated as the top priority, with unsigned comparison
  otherwise, and logged as "infinity"/"unknown" rather than a
  narrowed int.
- **Plugin editors hidden under modals (all platforms)** — the
  macOS shell-editor and Windows foreign-HWND editor wrappers are
  now tagged so a settings / quit / bounce modal hides them.
  EmbeddedModal's hide is nesting-safe via a per-editor token, so
  closing modals out of order no longer re-shows an editor still
  covered by another modal.
- **Global shortcuts while a modal is open** — Home
  (return-to-zero), `.` (stop + rewind) and F11 (fullscreen) now
  reach the transport from a focused modal or call-out popup,
  alongside the existing Space / R. Destructive edit keys (Delete,
  clipboard, split, nudge) remain gated so they can't act on the
  arrangement hidden behind the modal.

### Changed

- **MANUAL audited** for every user-visible Phase 4 + 5 change.
  New sections: Installing Dusk Studio (per-OS first-launch
  walkthrough), Audio device disconnected mid-session
  (Troubleshooting), Accessibility.
- **README rewritten** with tier table, first-launch link,
  GitHub Issues bug-reporting line. Status-table cleanup
  (mac-OOP-editor now "Working" via the in-process shell;
  notarised DMG still deferred).

### Build & packaging

- **Windows MSI codesigning** (H10, Phase 6) — `scripts/
  package-windows.ps1` learned `-SigningPfxPath` + `-Signing
  PfxPassword` params (alongside the legacy thumbprint path).
  Signs every produced `.exe` BEFORE cpack assembles the MSI so
  the embedded binaries are signed inside the installer payload,
  then signs the MSI itself. windows-build.yml decodes a
  SIGNING_CERT_BASE64 secret into a temp file under
  $env:RUNNER_TEMP, runs the script with the PFX + password,
  zero-overwrites + deletes the temp file on completion
  (success OR failure). Default timestamp authority switched to
  digicert. NOTE: project policy as of v0.10 is to ship
  unsigned — signing infrastructure exists in CI but does not
  fire until secrets are configured.
- **Linux arm64 matrix** added to linux-build.yml. Tests still
  amd64-only to keep CI runtime reasonable.
- **Windows ASIO required for release builds** —
  `DUSKSTUDIO_REQUIRE_ASIO` turns a missing ASIO SDK into a hard
  configure error for release-class builds (single-config
  CMAKE_BUILD_TYPE = Release/RelWithDebInfo/MinSizeRel, and the
  Visual Studio multi-config generator whenever a release config is
  buildable), so a shipping Windows binary can't silently fall back
  to WASAPI-only latency. SDK auto-discovered at `../asiosdk` /
  `$ASIOSDK_PATH` / `-DASIOSDK_PATH=`; override with
  `-DDUSKSTUDIO_REQUIRE_ASIO=OFF` for a deliberate ASIO-less dev
  build (warns + falls back to WASAPI).
- **Plugin-scan wire protocol** extracted to a shared header
  (`PluginScanProtocol.h`) consumed by both the host child and the
  parent, with 5 Catch2 round-trip / crash-path tests.

## [0.9.0] - 2026-05-21 — beta, road to 1.0

### Added
- Phase 4 MIDI tempo semantics
    - `MidiRegion.tempoLock` + `MidiRegion.recordedAtBPM` fields
    - `applyTempoChange(Session&, newBpm, sampleRate)` retimes
      tempo-locked MIDI regions on BPM change; float regions keep
      sample positions and rebuild musical length
    - BPM-change confirmation alert that summarises retime impact
      before applying (skips when no MIDI / no automation)
    - FileImporter anchors imported MIDI regions to the session's
      current BPM so subsequent retime is correct
- `FadeShape::RaisedCosine` + 64-sample raised-cosine punch
  crossfade — replaces the previous 10 ms linear fade for
  click-mask boundaries
- Piano roll: triplet quantize variants (1/8T, 1/16T, 1/32T)
- Transport: `.` (period) stops + rewinds playhead to 0
- `docs/KEYBINDINGS.md` — complete keyboard reference

### Build & packaging
- Version sourced from top-level `VERSION` file
- `scripts/bump-version.sh` writes version + AppStream `<release>`
- CPack generators for `deb`, `rpm`, `WIX`, `DragNDrop`
- `scripts/package-appimage.sh` — Linux AppImage one-shot
- `scripts/package-linux.sh deb|rpm` — distro packages
- `scripts/package-windows.ps1` — MSI via WIX, optional signtool
- `scripts/package-macos.sh` — signed + notarized DMG
- `packaging/macos/entitlements.plist` — Hardened Runtime config
  for OOP plugin host

### Fixed
- Audio thread reads `tempoBpm` with `memory_order_acquire` on the
  MIDI scheduling path; pairs with `applyTempoChange`'s release
  store so a new BPM observation implies new region positions

### Tests
- `tests/session_midi_tempolock_roundtrip.cpp` — serializer
  round-trip + legacy session migration anchor
- `tests/session_apply_tempo_change.cpp` — 120↔60 retime, round
  trip 120-96-120, clamp 30..300
- `tests/transport_state_machine.cpp` — defaults, state
  transitions, playhead arithmetic, loop/punch round-trip
- `FadeShape::RaisedCosine` zero-slope-at-endpoints + 0.5-at-midpoint

### Deferred to post-1.0
- Piano roll: keyboard-strip preview audition (needs RT-safe MIDI
  inject FIFO)
- Piano roll: explicit Overdub toggle (recording already
  history-stacks; toggle is UX)
- macOS cross-process NSView plugin editor embedding (Mac plugin
  windows float as separate native windows; spec-acknowledged
  limitation)

## Pre-0.9 — captured from git log

See `git log` for the full history. Phase milestones:

- **Phase 1a** (live mixer): 16 strips, 4 aux, master Pultec + bus
  comp + tape sat
- **Phase 1b** (send-bus plugin hosting): aux plugin slots, OOP
  scaffolding
- **Phase 2** (recording + session): multitrack, atomic JSON
  save/load, autosave, transport
- **Phase 3** (arrangement + automation): markers, region edits,
  take history, fader/pan/aux/mute automation (Off/Read/Write/Touch),
  bounce/export, undo, **OOP plugin audio path on all 3 OSes**,
  console automation parity (aux + master)
- **MTC** (Phases 1-3): MIDI Time Code receiver + emitter +
  transport chase
- **Rename**: Focal → Dusk Studio (5 phases across identifiers,
  packaging, CMake, namespaces)

---

[0.9.0]: https://github.com/dusk-audio/dusk-studio/releases/tag/v0.9.0
