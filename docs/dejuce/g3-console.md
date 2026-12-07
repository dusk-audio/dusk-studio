# De-JUCE - G3, the console on DAF

This is the execution spec for phase G3 of the [GUI tower](gui-plan.md): the
whole console, channel strips, buses, master and the AUX stage's columns, moves
from JUCE components to one embedded DAF window in milestone 0.18. It records
the architecture, the feature inventory, the accessibility and harness work, the
chunk order and the bar each chunk has to clear. The campaign map is
[campaign.md](campaign.md); the accessibility floor is
[accessibility-plan.md](accessibility-plan.md).

Resume phrase: "GUI tower, phase G3, chunk <id>". Read this file, then the
chunk's row in section 8, then the files that row names.

Source references name functions and blocks rather than line numbers, which
drift with every edit. Counts and sizes are as of commit f2b44092.

## Status

R1, C1 and C2 have landed on the 0.18 milestone branch. The DAF console is the
only console. The rest of this spec is the plan as it was written, kept for its
reasoning; where it says the JUCE strips still do something, this section wins.

- **C1.** Every build with the native UI shows the DAF console, and
  `DUSKSTUDIO_NATIVE_CONSOLE` is gone from the app, the GUI cases and the
  regression scripts. There is no JUCE fallback: when the console's window
  cannot open, or closes by itself on a parent that is still there, the console
  logs why and raises a "Console unavailable" alert once per parent. It tries
  the same parent again after its area is resized, at most once a second
  through a drag and once more after the drag ends. An app tree needs DAF and
  `DUSKSTUDIO_ENABLE_NATIVE_UI=ON`; configure stops with an error that names
  the fix (D8). A tree configured with `DUSKSTUDIO_BUILD_TESTS=ON` may turn the
  native UI off, and leaves the `DuskStudio` target out of its default build.
  `ConsoleView.cpp` refuses to compile without the native UI. The three-platform
  prepush and Marc's manual pass are the release gate and are not recorded here.
- **R1.** `console/InsertHosting.h` is the JUCE-free interface through which the
  console, the GUI harness and the screenshot run reach one track's insert.
  `console/ModuleEditors` opens the channel EQ, COMP and built-in unit editors,
  the SFZ Manager, the bus compressor and the master Tube EQ, compressor and
  tape editors. The bus EQ is the console's own panel (`imgui/BusEqView`).
  `console/StripActions` handles ARM and its refusal alerts, track colour and
  clone. Item 2005 (MIDI Learn on the insert menu) is the console's own learn
  menu.
- **Residue (9.2, option A).** `ChannelStripComponent` is an invisible JUCE
  child per track that keeps only the insert slot and its loaders, plug-in
  editor hosting for every format with the peer-recreation reopen, and the
  multisample editor. Its 30 Hz timer keeps its order: crash cleanup, editor
  close, then the reopen.
- **Strip dialogs (option A).** The input settings, the hardware insert panel
  and the freeze panel left the residue and its `EmbeddedModal` stand-ins. Each
  is a JUCE-free console class over `console/PanelDialog`, which hosts one
  native `DuskPanelWindow` under the console's dim: `console/IoPanel`,
  `console/HardwareInsertDialog` and `console/FreezePanel`. `ConsoleEditors`
  opens them as the editor kinds `channelInput`, `channelHardwareInsert` and
  `channelFreeze`, one up at a time with the module editors. What the modal
  stack gave them, they now get from the console:
  - **Lists.** A box drops its list through the shell's native menus, placed
    from the panel's geometry. `DropListLatch` keeps the X11 rule that a press
    landing just after the window's own watch closed a list does not open it
    again.
  - **Modal behaviour.** A dialog uses the dialog shell keys. A modal opening
    over it, or a stage change, leaves it up (`ConsoleEditors::closeForModal`),
    and it steps aside while the modal covers the window, following the console
    surface proxy. A new session closes it. A press outside closes the input
    settings, and keeps the hardware insert's changes as Done does. Escape
    closes the input settings and cancels the hardware insert through
    `EditorBackend::cancel`. The freeze panel ends only on its own button.
  - **Accessibility.** Each window's bridge carries the dialog's title and
    scale, with the same action handlers as before.
  - **Still JUCE on this path.** The dialog classes are JUCE-free, the path is
    not: a box's list opens through `showContextMenu` in the shared JUCE
    `EmbeddedModal` that `DuskContextMenu` keeps, the dim under a dialog is
    `ConsoleView`'s JUCE `DimOverlay` with `PluginEditorHider`, and
    `placeChild` and `consoleGeometry` place the window through JUCE's
    `getTopLevelComponent` and `getLocalArea`. They leave with the console's
    menus and dim.
  - **Renders.** The freeze panel owns its `freeze::Controller` and lists it in
    `hostedRenders`, so a quit, a session switch, a save, an autosave or a track
    move sees the running freeze as it saw one in the modal stack. Closing the
    panel before the render was taken in hands it to `freeze::Retired`, which
    cancels it and keeps it listed until its worker has handed the engine back
    through the message thread, commits a render that wrote its file first, and
    then lets it go. Nothing joins the worker on the message thread while it can
    still need that thread.

  The engine's freeze API takes `std::filesystem::path` and `std::string`, and
  `Track::midiInputIdentifier` and `midiOutputIdentifier` are `std::string`.
  `AudioEngine::commitFreeze` still builds the JUCE `File` that
  `AudioRegion::file` holds. After A3 (2db91ccb) the gate reports 135 files and
  4,617 uses; `ChannelStripComponent` is listed at 62 + 15 and `ConsoleView` at
  2 + 1.
- **C2.** `BusComponent`, `MasterStripComponent`, `AnalogVuMeter`,
  `CompMeterStrip`, `SplitModuleButton.h`, `CompBypassLed.h` and
  `imgui/ChannelEqLegend.h` are deleted, with everything the channel strip
  drew. `ConsoleView` lost its JUCE-console branches and the focus ring it
  painted over the JUCE strips. The hidden JUCE in `ChannelStripComponent`,
  `ScreenshotCapture` and `GuiScenarios.cpp` is spelled out and counted. At
  e064550e the gate reports 135 files and 4,636 uses; `ChannelStripComponent`
  is listed at 67 + 15 and `ConsoleView` at 2 + 1.

## 1. Decisions

Marc decided these on 2026-12-04. They override anything older in
[gui-plan.md](gui-plan.md) or [accessibility-plan.md](accessibility-plan.md).

| Id | Question | Decision |
|---|---|---|
| D1 | Accessibility on macOS and Windows once the JUCE console is gone | AccessKit on Linux, macOS and Windows, fed by `ConsoleSemantics`. A Rust toolchain goes on the macOS and Windows build hosts and in CI, and AccessKit is linked statically. |
| D2 | JUCE modals that remain over the console | The console steps aside (hides) for third-party plug-in editors and other JUCE modals until H6/G5. The 0.82 dim floor stays. |
| D3 | Native menus and alerts | In 0.18 and a prerequisite for the flip, shared with #1052. |
| D4 | Plug-in picker | Ported to a native view in 0.18. |
| D5 | AUX stage | In 0.18: two native columns (the return strip and the Sources panel) around a JUCE editor well. |
| D6 | Session names and colours | The G6 type migration is pulled forward: track, bus, aux lane and master names become `std::string` (UTF-8), colours a 32-bit ARGB integer, across session, serializer and every caller. |
| D7 | Compressor faces (#1060) | Approved from native captures before C2. |
| D8 | Native UI | Mandatory for the app target. `DUSKSTUDIO_ENABLE_NATIVE_UI=OFF` remains only for test-only trees. |
| D9 | Budgets and cutover | 8% of one core for the full console, 5% for one 8-strip bank, 12% while interacting at 60 Hz; a console safety frame of at least 1 s; the idle wake-up ceiling of 259 unchanged. Flip the default, then delete the JUCE console and its allowlist entries in 0.18 right after Marc's manual pass. |

D1 replaces the 2026-09-08 rule that G3 waits for the accessibility bridge before
it starts. The bridge is now G3 work (chunks A1 to A3), and its parity and
desktop checks gate the cutover (C1), not the first chunk.

## 2. Starting point

At f2b44092 the gate reports 150 files and 6,328 uses; the allowlist ceilings sum
to 6,462.

| Console file | Lines (.cpp + .h) | Allowlist (.cpp + .h) |
|---|---|---|
| `ChannelStripComponent` | 7,902 + 740 | 575 + 92 |
| `AuxLaneComponent` | 2,812 + 294 | 146 + 28 |
| `MasterStripComponent` | 2,305 + 244 | 265 + 55 |
| `BusComponent` | 1,679 + 201 | 234 + 45 |
| `SplitModuleButton.h` | 967 | 41 |
| `AnalogVuMeter` | 851 + 137 | 111 + 7 |
| `CompMeterStrip` | 536 + 155 | 53 + 14 |
| `ConsoleView` | 387 + 173 | 4 + 4 |

About 19,400 lines in all. Commit a1a432ce (Channel EQ gains a Digital type and
Multi-Q 2's editor) touched 90 files (+7,347 lines) and passed the gate by
aliasing JUCE types and by handing a JUCE `Graphics` around as `void*` to paint
raster images. CLAUDE.md forbids passing the gate that way. G3 rebuilds that
painting on DAF rather than extending it.

## 3. Architecture

### 3.1 Three layers, one native window

1. **Model and controller**, JUCE-free and ImGui-free, in `src/ui/console/`,
   tested with Catch2.
   - `ConsoleModel` holds bank and page state (reusing the JUCE-free
     `BankMapping.h` and `ConsoleLayout.h`), the focused strip, the compact,
     mixing and timeline flags, and per-strip display state sampled at 30 Hz:
     meter ballistics, peak readouts, the gain-reduction needle step, VU
     deflection and the values automation currently drives.
   - `ConsoleController` is a `dusk::Timer` that runs whether or not the console
     is shown. It takes over the jobs the JUCE strips' timers do today, including
     while hidden: automation pass capture (`ChannelStripComponent::timerCallback`,
     and the mute and solo click capture in the constructor), insert-button
     refresh and editor reaping, MIDI activity clear-on-read, fader-group drag
     anchors, and the 20 Hz MCU bank poll in `ConsoleView`.
   - The controller executes one command queue. Pointer input, scenario actions
     and accessibility actions all go through it.
2. **View.** `ConsoleSurface` is a `DuskPanelView` in `src/ui/console/` (DAF and
   DuskWidgets, no JUCE). It draws the 24 channel strips (one page or all), the
   4 buses, the master, the focus ring, and the in-window menus and dropdowns.
3. **Host at the JUCE boundary.**
   - `ConsoleView.{h,cpp}` keeps its public API, so MainComponent's calls stay as
     they are: bank and width functions, `setBank`, `focusStrip`, `moveFocus`,
     the compact and mixing setters, `closeTrackEditors`, `followTrackMove`,
     `dropAllPluginEditors`.
   - It becomes a placeholder component that owns one inline `DuskPanelWindow`
     ("console", `wantsPlate()` false, `setTakesKeyboardOnOpen(false)`) and a
     `NativePanelProxy`.
   - It implements a JUCE-free `ShellServices` struct of `std::function`s: child
     geometry, the native parent and its latch, cover and dim, key forwarding,
     focus hand-back, tooltips, and the pressed signal that closes open JUCE
     lists.
   - Precedents: `MiniTimelineStrip.cpp` (geometry, key forwarding, focus
     hand-back, tooltip bridge) and `MasteringView.cpp` (the proxy pattern and
     the pressed signal).

### 3.2 Window, backends, build

- `DuskImGuiHost` opens an X11 child window, or a Wayland subsurface through
  `SharedWaylandApplication` when the shell runs native Wayland. One binary
  covers both.
- The shell runs on Xwayland unless `DUSKSTUDIO_NATIVE_WAYLAND=1`
  (`src/Main.cpp`), so on GNOME the console is an X11 child under Xwayland by
  default. A console with no XWayland at all arrives when native-Wayland shell
  mode becomes the default, which is a separate decision or G5.
- Validation covers all three paths: native Wayland, Xwayland, and pure X11 on
  Xvfb.
- With no JUCE console left, the native UI is mandatory for the app target (D8).
  `DUSKSTUDIO_ENABLE_NATIVE_UI` stops defaulting from the presence of DAF for the
  app; OFF stays possible for test-only trees.

### 3.3 Stacking against JUCE surfaces

A framework child is opaque and paints above every JUCE component. Three rules
follow.

1. **The console sits at the bottom of the native-child stack.**
   - `raiseAboveSiblings` acts only on Windows. On X11 and Wayland, stacking
     follows creation order.
   - X11 recreates the child on a scale change, which would put the console
     above an open Settings panel while UI scale previews.
   - A small DAF window API puts an embedded child at the bottom or top of the
     stack: `XLowerWindow`/`XRaiseWindow` on X11, `wl_subsurface.place_above`
     plus a parent commit on Wayland, `HWND_BOTTOM`/`HWND_TOP` on Win32, view
     ordering on macOS. The host applies "bottom" after every open and every
     recreation.
2. **The console dims itself.** JUCE's `DimOverlay` cannot reach over a native
   child. While a native modal or editor is open, the console draws a dim at that
   surface's alpha, and a press on the console counts as an outside press that
   dismisses the surface. The shell's `DimOverlay` covers the JUCE regions, as
   in G2.
3. **The console steps aside for any JUCE modal that remains** (D2).
   - The proxy carries `kPluginEditorTag` (`EmbeddedModal.h`), so
     `PluginEditorHider` takes a hide token from it.
   - The host maps the token to `Window::setEmbeddedVisible(false)`, which keeps
     the GL context, the font atlas and the ImGui state, so the console comes
     back at once. The mastering panels close and reopen instead; the console
     does not.
   - `beforeModalShown` keeps closing console-owned native editors.

### 3.4 Surfaces that can cover the console

| Surface | Today | In G3 |
|---|---|---|
| Strip, bus and master menus: colour, rename, clone, group, insert, EQ/COMP/AUX/TAPE section menus, automation mode, aux PRE/POST | `showContextMenu` into an EmbeddedModal (`showColourMenu`, `showPluginSlotMenu`, `show*SectionMenu`, `showAutoModeMenu`) | In-window ImGui popups drawn from a JUCE-free `MenuModel` |
| MIDI learn menu (13 control kinds on a strip, plus bus and master) | `midilearn::showLearnMenu` builds a JUCE popup menu (`MidiBindings.cpp`), shown through MainComponent's hook | JUCE-free `buildLearnMenu()` returning a `MenuModel`; the JUCE adapter stays for TransportBar until G4 |
| I/O config popup, AUX sends panel, hardware insert editor, freeze progress, bus EQ panel | JUCE bodies: `IoConfigPopup`, `AuxSendsCompactPanel`, `HardwareInsertEditor`, `FreezeDialog`, `BusEqEditorPanel` | Native `DuskPanelView` modals in a `DuskPanelWindow` |
| Module editors: Multi-Q 2 EQ, Multi-Comp 2, built-in units and the SFZ library, master Tube EQ, comp and tape | Native already, each wrapped in per-file JUCE glue (`DimOverlay` plus `PluginEditorHider`) | One JUCE-free `ConsoleEditors` service plus a host cover |
| Alerts and confirms (about 100 call sites, 38 in MainComponent, 32 in the channel strip) | `DuskAlerts` in an EmbeddedModal | Native presentation with the existing signatures (D3, prerequisite for the flip) |
| Menu-bar dropdowns, tape-strip and transport menus | `DuskContextMenu` | Native popup window: menu, then `MenuModel`, then native view (D3, prerequisite, shared with #1052) |
| Plug-in picker | JUCE `PluginPickerPanel` | Native view (D4) |
| Third-party and JUCE-hosted plug-in editors, multisample editor, file browser, MIDI bindings, self-test, shortcuts, supporters, plug-in scan, bounce and mixdown, import pickers, tuner, AuxView rename, DuskComboBox lists from the tape strip and transport | JUCE | The console steps aside until H6/G5 (D2) |

### 3.5 Focus, keyboard, shortcuts

- **The console never takes the keyboard on open.** It asks for focus only when
  a text field opens (track name, value entry, aux send name) or an in-window
  menu opens.
- **Focus goes back to the shell after a press.** If a press leaves no field or
  menu open, the console returns focus to the shell on the next tick, with the
  mini timeline's pattern (grab the peer's focus, then the shell's keyboard
  focus). Mutter moves focus into the child on every press under Xwayland, so
  without this the shell's shortcuts stop after the first click.
- **Keys that still land in the child are forwarded in full:** bank digits,
  Left/Right, A/S/X, T, '?', Cmd+1..4 and the transport keys. The subset that
  dialogs forward (`ShellShortcut.h`) is not enough for the console.
  - Forwarding is posted async and suppressed while
    `PluginEditorHider::hasActiveSurface()`.
  - It reuses the mini timeline's key bridge, factored for sharing inside the
    mini timeline's own files so it adds no JUCE anywhere.
- **Windows children never hold the keyboard.** Text entry there goes through
  `offerShellKey`, as the SFZ library and Settings already do.
- **Escape.** While a field is being edited, Escape stays in the view
  (`escapeDismisses()` false).
- **Shell-to-console calls stay on the host API:** Left/Right and digits from
  MainComponent, the tape label click, and track move. MainComponent's Escape
  loop over open editors collapses to `console.closeTopEditor()`.
- **Shortcut gate.** `DuskWidgets::shortcutsAvailable` decides when the view
  keeps a key ([gui-plan.md](gui-plan.md) section 4.2).
- **Tooltips.** The view reports text and position; the host shows it in the
  shell's tooltip band through the mini timeline's tooltip bridge.
- **Presses close JUCE lists.** A press inside the console calls
  `ShellServices::pressed`, which runs
  `DuskComboBox::dismissOpenListForOutsidePress`.

### 3.6 DPI and scale

- Child geometry comes from `embedscale::childGeometryFor`: X11 takes physical
  pixels, Wayland uses `setEmbeddedSurfaceGeometry` with a user scale, Cocoa
  takes points.
- Layout works in `ConsoleLayout.h` design pixels; the draw scale is the window
  scale.
- Fonts and the baked knob domes (`KnobAtlas`) are rebuilt on a scale change.
- Track names use a face with a CJK fallback, as the audio editor does
  (`marksMissingGlyphs`).
- Verify at UI scale 0.5 to 2.0 against display scale 1, 1.25 and 2, and check
  the GL maximum framebuffer size for a 24-strip window at 2x on a wide display.

### 3.7 Resize, paging, stages, lifetime

- Banks and density come from `makeStripGeometry` (`ConsoleLayout.h`) at the
  window's logical width, with show-all and 8-up density.
- Auto-compact (height under 820 or channel width under 110, today in
  `ConsoleView.cpp`) moves into the model.
- MainComponent keeps calling `synchroniseBankStateForWidth` before it lays out
  the bank buttons.
- Stage switches hide the window (`setEmbeddedVisible`) rather than close it.
- Session load no longer rebuilds the console. It calls
  `console.sessionReplaced()`, and the window survives. File > New from
  template creates and loads a new session, so it takes the same path.
- Fullscreen recreates the peer. The console reopens against the new peer
  through the parent latch and goes back to the bottom of the stack.
- Shutdown closes the console window before the peer is torn down.

### 3.8 Rendering on demand

- G1 baseline ([gui-plan.md](gui-plan.md) section 2.2): with baked domes, 24
  strips fell from 616,756 to 70,420 vertices a frame, and from 45.6% to 5.2% of
  a core at the 30 Hz idle rate.
- `DuskPanelWindow` already paces frames: 60 Hz for 750 ms after input, about
  30 Hz while `liveStamp()` changes, and a 250 ms safety floor.
- **Console stamp.** A hash of the model's quantised display state: meter bar
  pixel extents (the `LevelMeterDraw.h` gates), the needle step (1024 steps,
  redraw every 4), VU deflection, every displayed value, name, colour and flag,
  and the bank, focus and cover state.
- **Ballistics step in the controller tick, never in a draw.** Value text is
  cached when the value changes; nothing is formatted per frame.
- **By state:**
  - Silence: no frames but the safety floor. `DuskPanelView::frameFloor()` gives
    the console a floor of 1 s or more, which holds the idle wake-up ceiling of
    259 (`tools/idle-wakeup-budget.tsv`) where llvmpipe floor frames already cost
    83 a second.
  - Playback: about 30 fps.
  - Pointer interaction: 60 fps.
- **Budget (D9):** the full console (24 + 4 + 1 strips, 5120x1200, hardware GL,
  meters moving) at no more than 8% of one core at 30 Hz; one 8-strip bank at no
  more than 5%; no more than 12% at 60 Hz while interacting.
- Cached draw lists (G1's lever 1) only if a measurement misses the budget.
- Scenario runs draw continuously (`harnessDrawsContinuously`), which costs on
  llvmpipe. The console opts into on-demand frames under the harness.

### 3.9 AUX stage (D5)

`AuxLaneComponent` embeds third-party editors (X11 children) in the lane's
centre, and a native window over them would fight them for the top of the stack.
So the stage gets two native column surfaces, the return strip (150 px) and the
Sources panel (280 px). The centre slot header and editor well stay JUCE until
H6/G5, and so does the AuxView selector row.

## 4. Feature inventory

### 4.1 What a1a432ce left: reuse or rebuild

Reused as they are:

- `CompressorNeedle.h`: the needle law and the `DuskAccessBridge` reads.
- `ChannelEqResponse.h`: the 96-point curve math.
- `session/ChannelDigitalControls.h`, `session/ChannelDigitalEqState.h`,
  `dsp/ChannelDigitalEq.*`.
- The native Multi-Q 2 editor (`imgui/ChannelEqDafEditor.h`,
  `engine/builtin/daf/MultiQChannel*`).
- The `ConsoleLayout.h` changes.
- Plain data held in JUCE files, extracted to a JUCE-free
  `src/ui/console/CompFacePalette.h` (G3-01): the `FaceColours` table, the face
  geometry (height 140, meter 96x44, control cells at +70, footer at +116) and
  the needle steps.

Rebuilt on DAF:

- In `SplitModuleButton.h`: `paintFaceCoat`, `paintNeedleMeter`, the threshold
  jewels, the EQ mode, opto LIMIT and ratio-bank look-and-feels, and the compact
  pill meter.
- In the channel strip: `paintEqSection` and `paintEqGraph`, the Digital/E/G
  buttons, the HP/LP switches and the shelf and bell cells.
- `imgui/ChannelEqLegend.h`, which paints JUCE raster images through
  `NativeRasterShell.h` and `ScreenshotCapture.cpp` (the JUCE `Graphics` passed
  as `void*`).
- In `MasterStripComponent`: the two-row Tube EQ with the mid section, and the
  tape module with its record VUs.
- `AnalogVuMeter` and the bus strip's additions.

`imgui/TapeRegionPreviews.h` belongs to G4, so `NativeRasterShell.h` and the
raster code in `ScreenshotCapture.cpp` stay until G4.

### 4.2 Channel strip

Key: kit = an existing DuskWidgets widget; kit+ = a kit extension from section
4.4; app = a composite in `src/ui/console/`.

- **Body:** colour bar and rounded border; group chip G1 to G8, filled for the
  group's master; focus ring `0xd0a050`. Kit `panel` plus app drawing.
- **Name:** double-click renames with the undo name "Track name"; right-click
  opens the colour menu; renames from elsewhere show at once. Kit `textField`
  over the `std::string` names of D6.
- **I/O summary button** opens a native I/O panel: Mono/Stereo/MIDI, input L/R
  follow/none/fixed, MIDI in, channel and out, the MIDI LED, and a rebuild on
  hot-plug. Kit `textButton` and `formCombo`.
- **IN, ARM, PRINT/FREEZE.** IN lights `0x60d060`, ARM is red. An ARM refusal
  raises its alert. PRINT becomes FREEZE by mode and title
  (`refreshPrintButtonForMode`); freeze opens the native progress panel. Kit
  `textButton`.
- **Insert slot:** label states (`refreshPluginSlotButton`); click opens the
  editor, the picker or the hardware insert editor; right-click opens the slot
  menu; the bypass LED lights only when the slot is occupied and routed. Kit
  `textButton` plus an app LED.
- **EQ:**
  - header with LED, editor and menu: kit+ `modulePill` with right-click;
  - Digital/E/G type with full and short labels (`layoutEqModeButtons`): kit
    `buttonBank`;
  - the graph toggles (curve, collapse, expand);
  - 4 bands of gain, frequency and Q with the travel laws of `EqKnobTravel.h`:
    kit+ `knob` with a custom `Range` law;
  - LF and HF shelf/bell cells, paint-only today, which gain a toggle role;
  - the compact single-band view with band select and legends;
  - HPF and LPF with OFF at the ends and "8k" parsing, and the HP/LP switches:
    kit `knob` plus a kit+ toggle plate;
  - the response graph as app polylines;
  - the timeline preview and expand;
  - the EQ menu.
- **COMP** (#1060), an app composite over kit `needleMeter`, `knob` and
  `buttonBank`:
  - a face per mode: header text, gain-reduction needle, Opto silver, FET black,
    VCA, Bus;
  - Opto: PEAK REDUCTION (wraps), GAIN, LIMIT/COMPRESS;
  - FET: IN, ATK, REL, OUT and a ratio bank from 4:1 to All;
  - VCA: THRESH, COMPRESSION, OUTPUT and the threshold jewels;
  - narrow captions below 132 px;
  - value text from the plug-in (`engine.compValueText`, `compValueFromText`);
  - a reset does not engage the compressor (`CompressorKnob`);
  - learn: threshold on the primary knob and the meter, makeup on three knobs;
  - menu: mode, reset, editor.
- **Gain-reduction column** with the threshold handle on the right, range -60 to
  0, right-click learn. Kit `gainReduction` with its handle.
- **AUX sends:** 4 staggered knobs with an amber outline when pre-fader and an
  OFF sentinel; index labels renamed globally, 12 characters at most; captions
  with PRE; right-click menu with PRE/POST, Reset and two learn entries; touch
  flags and a display driven by automation. Kit `knob` (outline) and
  `textField`.
- **Compact pills** EQ, COMP and AUX, with a mini meter on COMP. Kit+
  `modulePill`.
- **Pan:** C, L42, R42; touch flags; a display driven by automation. Kit `knob`.
- **Fader:** -100 to +12 dB, mid-skew at -12, double-click to 0; group drag;
  touch flags; a display driven by automation; the gutter scale with infinity;
  the readout's click-to-type with -INF. Kit `fader` plus kit+ value entry.
- **Input meter:** input or output source (`TrackMeterSource.h`); stereo L/R
  split, zones at +-5 dB, glow, segments, peak tick, a 1 s clip bar; the peak
  readout. Kit `meter` plus app drawing.
- **Bus assigns 1 to 4** in the bus colours, recoloured live, placed between
  0 dB and off.
- **M, S and phase**, and their automation display.
- **Automation mode label** OFF, READ, WRITE, TOUCH with fills, and its menu.
  READ locks the controls.
- **MIDI LED.**
- **Strip-body right-click menu:** colour presets, Rename, Replace/Remove/
  Re-enable insert, the "Clone to track" submenu, the "Fader group" submenu.
- **Any click focuses the strip.**

### 4.3 Bus and master

Bus:

- Name and the colour menu.
- Tone EQ: LF, mid, HF, HPF with OFF. The bus EQ panel becomes native.
- Comp: the Bus face, ratio, attack, release, makeup, threshold handle, gain
  reduction; the editor is `CompEditorHost`.
- Pan, fader with readout, M, S, automation mode, the rich cream VU (compact and
  full), output peak.
- Compact variants, section menus, learn.

Master:

- Tube EQ in two rows, including the mid section: LF boost, attenuation and
  stepped frequency; HF boost, attenuation and both stepped frequencies. Its
  editor is Multi-Q 2 Tube.
- Comp: the Bus face, titled "Master compressor threshold".
- TAPE module: pill for enable and editor; "+" expand; input, output and bias
  knobs; speed dropdown; SWISS/AMERICAN; AUTO BIAS; gain link; record VUs L and
  R; Tape Machine 2 parameters bound by host index; the Tape Machine 2 editor.
- Fader, automation mode, M, mono/STEREO, the rich VU, output meters and peak,
  compact variants, menus, learn.

### 4.4 Console-wide behaviours and kit work

Behaviours that stay: show-all, pages, 8-up density and auto-compact; timeline
compact mode with the EQ preview; the Recording/Mixing top block; the focus ring
and Left/Right; following the MCU bank; the display driven by automation, MIDI
and MCU; fader groups, following a track move, session replace.

DuskWidgets additions, one DAF PR (K1), then `DAF_REV`:

1. `Range` gains a custom law (the `EqKnobTravel` anchors) and interval
   snapping, for the stepped Pultec and comp knobs.
2. `knob` and `fader` gain Alt-click reset with a "returned to default" flag, a
   right-click result, Ctrl/Cmd as a fine-drag alias (Shift already divides by
   4), and a `valueEntry` widget: a click-to-type readout built on `textField`.
3. `modulePill` gains right-click, an unframed style and a slot for a mini meter.
4. `needleMeter` gains a second needle (L black, R oxblood), a PEAK LED and
   chrome hub, rich-cream and tape-machine presets, and label suppression by
   width. The VU look is settled: nothing removed from it comes back.
5. A raised or latched toggle plate.

DAF window API, a separate PR (K2): embedded stacking order (section 3.3).

App-side `DuskPanelWindow` extensions (H1): `frameFloor()`, `setShown()` through
`setEmbeddedVisible`, keep-at-bottom, a semantics and rectangle hook for
scenarios, and capture of a rectangle of the next frame.

### 4.5 Strip sections (V1)

`console/ChannelStripView` draws what every channel strip carries: the body,
the name and group chip, I/O, IN, ARM, PRINT, the insert slot and its LED, M,
S, phase, the bus assigns, the automation label, pan, the fader and its
readout, the meter and the peak readout, and the strip-body menu. It leaves
three slots, which V2 to V4 fill with a `StripSection`:

| Slot | Chunk | The section owns these `ChannelLayout` rectangles |
|---|---|---|
| `StripSlot::eq` | V2 | `eqArea` or `eqCompactPill`, and every `eq*`, `hpf*` and `lpf*` rectangle |
| `StripSlot::comp` | V3 | `compArea` or `compCompactPill`, `compMeter` and `grColumn` |
| `StripSlot::sends` | V4 | `auxRow` or `auxCompactPill`, `auxIndex`, `auxKnob` and `auxValue` |

An empty slot draws a labelled placeholder in its section's colours and takes
no input. A chunk installs its section in the `ConsoleSurface` constructor
through `strip(track).setSection(slot, ...)`.

The contract a section keeps:

- **Layout.** The strip calls `layoutChannel` once a frame. A section with view
  state that changes the layout (the EQ's graph and expanded flags, the compact
  band) writes it in `layoutInput`; the strip fills the rest from the session
  and the model.
- **Drawing.** `draw(StripContext&)` draws only inside the section's own
  rectangles. Layout rectangles are strip-local design pixels;
  `strip.topLeft()` and `strip.bottomRight()` turn them into window pixels and
  `strip.ctx().s()` scales a size. ImGui ids are already under the track's
  `PushID`, so they need to be unique only within the strip.
- **Registry.** Every control drawn is recorded with `strip.note(control, r)`,
  where `control` is the `ConsoleSemantics` id without its `track.N.` prefix.
  Scenarios and accessibility find controls there and nowhere else.
- **Accessibility bounds.** The registry is also where assistive technology
  learns where a control is. `ConsoleSurface` hands each frame's registry to
  `ConsoleAccessibility`, which adds the strip, bus and master frames
  (`track.N`, `bus.N`, `master`) and passes them to
  `ConsoleSemantics::setFrameBounds`. A node is Showing exactly when the last
  frame noted it with a non-empty rectangle, so a section owes nothing beyond
  its `note` calls: it notes every control it draws, under the id
  `ConsoleSemantics` gives it, and the group rectangle of a module it draws
  (`eq`, `comp`, `aux`) as well. A control a section does not draw, a section
  not built yet, and every strip off the page stay in the tree with empty
  bounds, which reads as offscreen. The bus and master views (V5, V6) write
  their controls into the same registry, `frame.bounds["bus.N.<control>"]`
  and `frame.bounds["master.<control>"]`, in console design pixels.
- **Input.** Writes go through `strip.frame.controller.submit`: automated
  controls (the aux sends) as `Command::setControlOf` bracketed by
  `Gesture::begin` and `Gesture::end`, so Touch, `faderTouched` and group
  anchors behave as for the JUCE strip; everything else as
  `Command::setParameterOf`. A section takes no input while
  `strip.frame.interactive` is false, and an automated control takes none while
  `strip.readLocked` is set. Nothing in a section writes a session atomic
  directly.
- **Menus.** A section builds a `dusk::MenuModel` whose items carry their
  actions and hands it to `strip.showMenu()`, which opens it through P1's
  native context menu at the pointer and keeps the strip-body menu from also
  opening. Learn entries come from `menus::learnMenu`. No section draws a popup
  of its own.
- **Editors.** A section opens its module's editor with
  `strip.frame.services.toggleEditor({ EditorKind::channelEq, strip.track })`
  (`channelComp` for COMP), as a click on the module's label does, and reads
  whether it is up from `services.editorOpen` with the same `EditorRef`. The
  call is posted, so it runs after the frame. The bus and master views (V5, V6)
  make the same two calls with `busComp`, `busEq`, `masterEq`, `masterComp` and
  `masterTape`, index the bus or 0. Behind them `console/ConsoleEditors.h`, which
  is JUCE-free, keeps one editor up at a time, closes the top one on Escape,
  closes them all before a modal or a new session, and closes those over the
  strips a track move takes to another slot; a page flip leaves an editor up.
  While a native editor is up the console stays shown, draws itself at that
  editor's dim (never under 0.82) and takes no input, and a press on it closes
  the editor. The bus EQ is the console's own panel (`imgui/BusEqView`), which
  `ConsoleView` hosts as it does the AUX sends panel, so Escape, a modal and a
  new session close it like the other native editors. Since R1 the other
  editors open from `console/ModuleEditors`, which `ConsoleView` owns, behind
  the same calls.
- **Borrowed features.** A section that needs something still on the JUCE
  strip (an editor, a picker, a value text from the engine) adds a field to
  `StripServices`, which the host fills; the view never calls into JUCE.
- **Stamp.** `stamp()` folds in everything the section shows that the strip's
  own stamp does not. It runs between frames, so it reads the session and the
  model only.
- **Keyboard and session.** A section with a text field returns true from
  `capturesKeyboard()` while it is being typed into, so the console forwards no
  shortcuts. `sessionReplaced()` drops any value being typed and any held drag.
  A knob readout typed into through `dw::valueEntry` uses the console's one
  `EntryState`, which `ConsoleSurface` counts as holding the keyboard and drops
  itself.

`tests/imgui_console_strip.cpp` draws one strip headlessly and checks the
registry, the controller writes, READ, the covered state, the menus and a
filled slot; a section's own test follows it.

`console/EqSection` (V2) fills the eq slot. It draws the legends, the graph
and the shelf/bell switches as text and vectors at the window's scale, so they
stay sharp at any UI scale where the JUCE strip stretched fixed-size rasters.
The header's label toggles the channel EQ editor through
`StripServices::toggleEditor`, and the menu's Open editor... opens it when it is
not up; `StripServices::eqRate` gives the graph the rate the strip EQs run at.
Reset EQ is `Parameter::Kind::eqReset`.
The LF and HF SHELF/BELL switches are the `eq.lf.shape` and `eq.hf.shape`
toggle nodes, so the keyboard and screen readers reach them through
`ConsoleSemantics`. On a narrow strip a label too wide for its switch is
narrowed, as far as 70 per cent, before it is set smaller, as JUCE's fitted
text is, so SHELF stands as tall as BELL. `tests/imgui_console_eq.cpp` is its
test, and `gui.native_console_eq` drives it in the app.

`console/CompSection` (V3) fills the comp slot of every channel strip, and
`BusCompSection` and `MasterCompSection` in the same files fill the bus's and the
master's. They draw the Opto, FET, VCA and Bus faces from `CompFacePalette.h`,
the colours and geometry the JUCE faces use, with the needle meter, the VCA's
BELOW and ABOVE jewels, the compact pill's readout and the gain reduction column
beside the fader, whose handle sets the threshold. Writes go through
`Parameter::Kind::compParam` and its bus and master kinds, so each control engages
the compressor as the JUCE strip does; a reset that must leave the status light as
it is uses `compReset`, `busCompReset` or `masterCompReset`, and the channel's
mode is `compMode`. The value under a knob is the plug-in's own text through
`StripServices::compText`, and typed text goes back through the plug-in's reading.
`compKey` in each layout keeps the end of the face's footer for K3's key-source
indicator, which nothing draws yet. `tests/imgui_console_comp.cpp` is its test, and
`gui.native_console_comp`, `gui.native_console_bus_comp` and
`gui.native_console_master_comp` drive it in the app; with
`DUSKSTUDIO_SCENARIO_CAPTURE_DIR` set the first keeps every face, in and out, full
and compact, at three scales, and does the same on the JUCE console without the
flag. DAF's console fonts have one weight, so the face's captions draw regular
where JUCE's are bold.

The native console lays its frames out as the JUCE console does at every width
where a page's channel strips keep their full face (`kFullFaceChannelWidth`,
the width below which the JUCE console turns compact). A narrower view, which
a large UI scale on a small window gives, lays them out at the narrowest width
that keeps that face (`consoleContentWidth`) and scrolls across it: a bar
along the bottom inset, a sideways wheel, Shift and the wheel, or the wheel
anywhere no control takes it, and the focused strip is scrolled into view. The
JUCE console squeezed its strips to a few pixels there. Menus open where the
pointer is, less the scroll. `tests/console_strip_layout.cpp` holds the frames
at 1x, 1.5x and 2x over several window widths, and
`gui.native_console_scroll_real_input` drags the bar and turns the wheel with
the compositor's own pointer.

The channel and bus faders print DAF's scale, and a short fader leaves off the
labels it has no room for: 0 dB first, then the two ends, then the rest from
mid travel outwards, each only where its text clears the ones already placed
(`faderScaleLabels`). `tests/console_strip_layout.cpp` checks that no two
labels it keeps overlap on any fader the layouts give, at 1x, 1.5x and 2x.

## 5. Session names and colours (D6)

The native views read the session without JUCE, so names and colours leave JUCE
types now rather than in G6.

- Track, bus, aux lane and master names are `std::string`, UTF-8.
- Colours are a plain 32-bit ARGB integer (`0xAARRGGBB`).
- The saved session JSON does not change: the same keys, the same text, the same
  colour encoding. A session saved before the change loads unchanged, and one
  saved after it loads in an older build.
- Files that stay JUCE until the console port deletes them convert at the use
  site without raising their JUCE count. Where a JUCE string function was called
  on a name, the `dusk::text` helpers replace it.
- Catch2 covers names and colours through save and load, non-ASCII names (CJK
  and right-to-left text), and undo of rename and recolour.

## 6. Accessibility

### 6.1 Where things stand

- The Linux JUCE fork has no native accessibility, so Linux gains AT-SPI only
  through the bridge.
- macOS and Windows expose today's titles through JUCE's NSAccessibility and UI
  Automation handlers. Those go with the JUCE components.
- The bridge is built (A1, A2) and the native console publishes through it
  (A3): `console/ConsoleAccessibility` turns `ConsoleSemantics` into the
  bridge's nodes, rebuilt from the session and the model at most ten times a
  second and only while assistive technology reads the window, and runs every
  request through `ConsoleSemantics::perform`. Status and limits are in
  [accessibility-plan.md](accessibility-plan.md).
- D1: AccessKit on all three platforms, linked statically, with Rust on the
  macOS and Windows build hosts and in CI.

### 6.2 `ConsoleSemantics`

A JUCE-free producer in `src/ui/console/`.

- **Model-driven:** all 24 strips, not only the drawn page.
  `gui.accessible_controls` checks every track on every page.
- **Per node:** a stable id (`track.3.fader`) and a window generation; role,
  title and help (the tooltip); value text, number, range and step; enabled and
  checked states; bounds from the last frame (empty means not Showing); actions
  press, toggle, setValue and setValueText, increment and decrement, showMenu
  (the right-click menu, so MIDI learn is reachable), and focus.
- **One command path** for pointer, scenario and accessibility input:
  - setValue is bracketed by begin and end, so `faderTouched`, Touch automation
    and group anchors behave as they do for a drag;
  - stale generations, disabled controls and controls behind a modal are
    rejected;
  - accessibility callbacks queue onto the message thread.

### 6.3 Strings to keep exactly

Titles:

- Containers: "Track N", "Aux N".
- Track controls, "Track N" followed by the control: fader, pan, mute, solo,
  record arm, input monitor; the print title, which changes between "Print
  effects on record", "Freeze track" and "Unfreeze track" and gains the track
  prefix in G3; high-pass and low-pass frequency and enable; Digital, E-Type and
  G-Type EQ; HF, HM, LM and LF gain, frequency and Q; EQ enable and type, with
  the two children "<label> enabled" and "Open <label> editor"; the graph and
  expand toggles; the insert slot; aux K send.
- Bus: "Bus N EQ low shelf gain" and the other band and HPF titles.
- Tape: the master's tape controls.
- Aux: "Aux N return fader", "Aux N mute", "Aux N plugin slot M".

Values:

- "-4.2 dB", and "-INF dB" at -90 or below, with "-INF" accepted on input.
- Pan "C", "L42", "R42".
- Filters "OFF" and "8k".
- Sends "OFF" and "-12.0 dB", with "+3 dB" accepted on input.
- FET ratio "4:1".
- The compressor plug-in's own value text.

### 6.4 Fixes owed in G3

- Qualify the compressor titles ("Track N FET ratio", "Bus N compressor
  threshold"), with the matching one-line edit to `gui.accessible_controls`.
- Give the shelf/bell cells a role.
- Add the pan L/R and FET "4:1" parsers.
- Give phase, bus assigns, automation mode, name and I/O explicit titles.
- Correct MainComponent's stale "16-channel" description; the session has 24
  tracks.

### 6.5 Behaviour and tests

- Meters are read-only and raise no change events.
- Native modals mark the console hidden or inert and take focus.
- Arrow keys adjust a control only while accessibility focus is inside the
  console; otherwise Left/Right stay the strip-focus shortcut.
- Tests: Catch2 on the producer (ids, titles, values, parse round trips,
  rejection); `gui.accessible_controls` unchanged except the compressor titles; a
  private AT-SPI probe leg on Linux; Orca, VoiceOver and Narrator passes on
  Marc's bench before the flip.

## 7. Scenario harness migration

### 7.1 What depends on JUCE lookup

- `GuiHost` (`src/ui/GuiHost.h`) declares 363 methods, `StripHandle` 27 and
  `AuxLaneHandle` 11.
- In `GuiScenarios.cpp`, 73 `GuiHost` overrides reach console or aux JUCE
  components or the title walk (`findTitledControl`), plus all of
  `ScenarioStripHandle` and `ScenarioAuxLaneHandle`: about 111 methods.
- 67 of the 362 GUI cases call them: gui_mixer 16 of 28, midi_learn_plugins 10
  of 13, plugin_editors 9 of 21, comp_editors 7 of 7, tracks 7 of 7, comp_faces
  2 of 2, keyboard_transport 3 of 28, mastering_bounce 2 of 22, piano_roll 2 of
  31, and one each in audio_editor_keys, import_browser, meters, panel_frames,
  piano_roll_audition, regions_markers, session_file, sfz_live and
  sfz_repository. Shared helpers may add a few.
- Title lookups: 59 in gui_mixer; the 4 in keyboard_transport are transport
  titles and stay JUCE.

### 7.2 How the methods move

The `GuiHost` signatures and every case name stay: `tests/manual_coverage.tsv`
cites the cases as evidence.

- **Semantic methods** (`accessibleControl`, `setAccessibleValue`,
  `valueBoxText`, `knobTravelPosition`, `turnKnobTo`) look up `ConsoleSemantics`
  by title first, then fall back to the JUCE walk for the transport and other
  JUCE controls.
- **Pointer methods** (`clickTitledControl`, `pressTitledControl`, `clickFader`,
  `clickStripModule`, `clickStripControl`, `clickInsert`, the strip comp drag and
  click, `clickMidiSelector`): peer injection never reaches a native child, so
  they use the console window's `pointerControlForScenario`,
  `clickControlForScenario` and `doubleClickControlForScenario` at the node's
  drawn rectangle, then wait for `panelInputSeen()`.
- **State readers** (automation view, compact, stage and mode controls, GR
  shown, send, filter and comp labels, group chip, focus, bank, page, input text,
  meter clip) read the model and the registry.
- **Menus** (`contextMenuItems`, `clickContextMenuItem` and the enabled query)
  check the console's open in-window menu first, then `DuskContextMenu`.
- **Meters:** `meterRepaintRequests`, `meterTimersRunning` and
  `stripMeterTimerRunning` map to console frame counts and controller state;
  `meterRestPixels` keeps the X11 window readback, which includes child windows,
  with rectangles from the registry.
- **Editors** (`compEditor*`, `stripEqEditor*`, `masterTape*`, `builtin*`,
  `sfz*`) route through `ConsoleEditors`; little changes.
- **Handles:** `StripHandle` and `AuxLaneHandle` get JUCE-free implementations
  over the model and the residue's `InsertHosting`.
- **Screenshots:** `ScreenshotCapture.cpp` crops a frame readback to registry
  rectangles for the console figures (np-03 to np-07, cs-01 to cs-03, mm-01).

### 7.3 Two paths until cutover

Until C1, `DUSKSTUDIO_NATIVE_CONSOLE=1` selected the native console and the
harness dispatched on it. Since C1 there is one path: the harness drives the
native console only, and the GUI suite runs through
`scripts/regress.sh --gui-scenarios`, on a private Xvfb only, never on a live
desktop session.

### 7.4 Real pointer input

Injected scenario input does not validate a native surface: the mastering page
shipped four defects in one day that only real pointer input found. A new case,
`gui.console_real_input`:

- extends the `[real-input]` protocol of `gui_mastering_guards.cpp` with press,
  move, release, wheel, key and type;
- is driven through Mutter's RemoteDesktop in a private headless GNOME, by
  generalising `scripts/regress/native_mastering_lists.py` (the `Desktop` class
  in `gnome_file_drop.py` already has click, drag, key and tap);
- runs once on native Wayland (`DUSKSTUDIO_NATIVE_WAYLAND=1`), once on Xwayland,
  and once on Xvfb with XTest and no `WAYLAND_DISPLAY`, the X11-only machine;
- is wired as leg `native-console-input` in `scripts/regress/linux.sh`, with a
  row in the maintainer guide.

The leg covers: knob drag, Shift fine drag, double-click and Alt reset, wheel;
fader drag; readout click, type and Enter, and -INF; M, S, IN, ARM, PRINT, EQ
type, HP/LP, shelf/bell, bus assigns; pill LED against pill label; right-click,
then a learn pick and a colour, clone and group submenu pick; double-click rename
and typing; threshold handle drag; digits and Left/Right after a press on the
console, which proves focus hand-back; I/O panel list picks; a JUCE alert over
the console (step-aside); a native editor over it (dim and outside-press
dismissal).

Reports state which checks used injected input and which used real input.

## 8. Chunks

Each chunk touches at most 5 primary files, plus CMake lines, the allowlist and
docs. Everything stayed behind `DUSKSTUDIO_NATIVE_CONSOLE` until cutover (C1),
which removed the flag.

### 8.1 Wave 0, serial

| Chunk | Scope |
|---|---|
| G3-00 | This spec; the G3 status in [gui-plan.md](gui-plan.md); JUCE baseline captures of every console variant on a private Xvfb, kept for side-by-side review |
| G3-01 | Delete the unused `SectionPillButton.h`; extract `src/ui/console/CompFacePalette.h` from `SplitModuleButton.h` |
| G3-02 | D6: session names and colours off JUCE types (section 5) |

### 8.2 Wave 1, parallel lanes

| Chunk | Scope |
|---|---|
| K1 (DAF) | Kit additions (section 4.4) in DAF's `widgets/dusk/DuskWidgets.{hpp,cpp}` and its gallery test, then `DAF_REV` and `tests/imgui_widget_kit.cpp` |
| K2 (DAF) | Embedded stacking API (X11, Wayland, Win32, macOS) in DAF's `dgl/Window.{hpp,cpp}` and the pugl backends; keep-at-bottom in the app's `DuskImGuiHost.{h,cpp}` |
| M1 | `console/ConsoleModel.{h,cpp}`, `console/ConsoleController.{h,cpp}`, `tests/console_model.cpp`; the JUCE strips call the controller for automation capture |
| M2 | `console/StripLayout.{h,cpp}` reproducing the strip's `resized`, `layoutEqModeButtons`, the face cells and the bus and master layouts; `tests/console_strip_layout.cpp` with golden rectangles dumped once from the JUCE build |
| S1a | `console/ConsoleSemantics.{h,cpp}` and `console/ValueText.{h,cpp}` (codecs ported from the strip's filter, pan and fader text and `AuxSendText.h`), with tests |
| S1b | `console/MenuModel.h`; `buildLearnMenu` in `MidiBindings.{h,cpp}` with the JUCE adapter kept; a test |
| H1 | `DuskPanelWindow.{h,cpp}` extensions (section 4.4) |
| H2a/b | `ConsoleView.{h,cpp}` host and `ShellServices`; `console/ConsoleSurface.{h,cpp}` skeleton (frames from `StripLayout`, focus ring); the mini timeline's key and tooltip bridges factored inside `MiniTimelineStrip.{h,cpp}` |
| P1 | Native `DuskContextMenu` presentation: `DuskContextMenu.{h,cpp}`, `imgui/ContextMenuView.{h,cpp}`; scenario hooks kept. Shared with #1052 |
| P2 | Native alerts: `DuskAlerts.{h,cpp}`, `imgui/AlertView.{h,cpp}`; a JUCE-free `alerts::show`. Shared with #1052 |
| A1 to A3 | AccessKit (D1): `cmake/DuskAccessKit.cmake`, the patch and LICENSES, then the adapter over `ConsoleSemantics`; about 13 files over three PRs |
| F | #1061 engine work, outside G3: the `MultiCompStage` key feed, the donor entry point, scheduler order, the session field, serializer and tests |

### 8.3 Wave 2, parallel after K1, M1, M2, S1 and H2; V1 first

| Chunk | Scope |
|---|---|
| V1 | `console/ChannelStripView.{h,cpp}`; `console/ConsoleMenus.{h,cpp}` (strip, colour, clone, group, insert, automation and learn menus as `dusk::MenuModel`, shown through P1's native context menu); the section slots of 4.5; `tests/imgui_console_strip.cpp` (headless draw list plus registry, as `imgui_mastering_views.cpp` does) |
| V2 | `console/EqSection.{h,cpp}` with a test, replacing the legend rasters |
| V3 | `console/CompSection.{h,cpp}` with a test; the Opto, FET, VCA and Bus faces (#1060); the mockup capture set |
| V4 | `console/SendsSection.{h,cpp}`, `imgui/AuxSendsView.{h,cpp}` |
| V5 | `console/BusStripView.{h,cpp}`, `imgui/BusEqView.{h,cpp}` |
| V6 | `console/MasterStripView.{h,cpp}`, `console/TapeModule.{h,cpp}` |
| D1 | `imgui/IoConfigView.{h,cpp}` |
| D2 | `imgui/HardwareInsertView.{h,cpp}`, as the channel modal and inline in the aux lane |
| D3 | `imgui/FreezeView.{h,cpp}` |
| D4 | `imgui/PluginPickerView.{h,cpp}` and a picker model split from `PluginPickerHelpers` |
| E1 | `console/ConsoleEditors.{h,cpp}`: channel EQ, COMP, built-in and SFZ; bus COMP and EQ; master Tube, COMP and TAPE; covers; Escape; closing on track move, session replace and a modal shown |
| R1 | `ChannelStripComponent.{h,cpp}` reduced to the invisible residue (section 9.2); a JUCE-free `console/InsertHosting.h` |
| X0 | `console/AuxReturnView.{h,cpp}`, `console/AuxSourcesView.{h,cpp}`; `AuxLaneComponent` reduced to the editor well (D5) |

V1 lands first because it defines the section slots. The rest of wave 2 runs in
parallel, each chunk in its own files.

### 8.4 Wave 3, serial integration

| Chunk | Scope |
|---|---|
| I1 | Assembly in `ConsoleSurface`; wiring in `ConsoleView` and `MainComponent.cpp` (key handling, Escape loop, shutdown, session load, stage switch, track move) |
| T1, T2, T3 | `GuiScenarios.cpp`, in order: semantics and state readers; then pointer, menus, editors and handles; then `ScreenshotCapture.cpp` |
| T4 | The real-input case, its drivers (RemoteDesktop and XTest), `linux.sh`, the maintainer guide |
| T5 | Console bench mode, CPU and idle wake-up measurement, the budget row, a console idle case in `gui_panel_frames` |
| K3 | #1061 UI, after V3 and F: COMP menu "Key source" (None, Track N; loops refused), the face indicator, SC Listen, semantics, a scenario |

### 8.5 Wave 4, serial cutover

| Chunk | Scope |
|---|---|
| C1 | Flip the default; full GUI suite and the real-input legs; prepush on all three platforms; Marc's manual pass |
| C2 | Delete the JUCE console and its allowlist entries (section 9); docs |

### 8.6 Order and ownership

- Start together: K1, K2, M1, M2, S1a, S1b, H1, P1, P2, A1, F, once wave 0 has
  landed.
- H2 follows M1's skeleton and H1.
- Wave 2 follows K1, M2, S1 and H2.
- Single-writer files, one agent at a time: `MainComponent.cpp` (H2, I1, C2),
  `GuiScenarios.cpp` (T1 to T3), `ConsoleView.*`.
- CMake: H2 creates one `DUSK_CONSOLE_SOURCES` block, and later chunks append to
  it.

## 9. Gate rules

### 9.1 For every chunk

- New files are JUCE-free. They may include `Session.h`, as the native views
  already do, and use its standard-typed accessors.
- No new JUCE, including in files that already use it, and including changes
  that would pass the gate through aliases, `decltype`, `void*` or by removing
  other occurrences (CLAUDE.md). `tools/juce-gate.sh --update` only records
  falls.
- JUCE that must survive stays in the file it is in now. Moving it to another
  file raises that file's count, which counts as new JUCE.
- Host-boundary glue lives only in `ConsoleView`, `MainComponent` and the mini
  timeline's existing bridges. It reuses the existing interop (`embedscale`,
  `NativePanelProxy`, `PluginEditorHider`, `DimOverlay`,
  `dispatchShellShortcut`), and no file's count rises.

### 9.2 Residue

`ChannelStripComponent` is an invisible JUCE child per track that keeps only
the insert loaders, third-party and JUCE plug-in editor hosting, and the
multisample editor. `AuxLaneComponent` keeps the editor well. Both leave the
allowlist at H6/G5, not in G3.

R1 first landed with option B, which left the input settings, hardware insert
and freeze dialogs in the residue's `EmbeddedModal` stand-ins. Option A then
moved them into the console (A1 to A3): `console/IoPanel`,
`console/HardwareInsertDialog` and `console/FreezePanel`, each over
`console/PanelDialog`. The console reaches the residue only through
`console/InsertHosting.h`.

### 9.3 What leaves the allowlist

Leaving in G3, each included only by console files (HardwareInsertEditor is also
referenced by the aux lane, `ScreenshotCapture` and one GUI case, all of which
move with D2):

| File | Uses (.cpp + .h) |
|---|---|
| `AnalogVuMeter` | 111 + 7 |
| `CompMeterStrip` | 53 + 14 |
| `SplitModuleButton.h` | 41 |
| `CompBypassLed.h` | 10 |
| `SectionPillButton.h` | 7 |
| `BusComponent` | 234 + 45 |
| `MasterStripComponent` | 265 + 55 |
| `HardwareInsertEditor` | 86 + 23 |
| `FreezeDialog` | 36 + 9 |
| `PluginPickerPanel` (D4) | 70 + 13 |

Falling but staying listed:

| File | From | To (estimate) | Leaves at |
|---|---|---|---|
| `ChannelStripComponent` | 667 | about 250 | H6/G5 |
| `AuxLaneComponent` | 174 | about 100 | H6/G5 |
| `MidiBindings.cpp` | 44 | about 25 | not set |
| `DuskContextMenu`, `DuskAlerts` | 51 + 8, 96 + 19 | lower | G4/G5 |
| `MainComponent` | 403 + 54 | slightly lower | G5 |

D6 lowers the session and engine counts as well. Net movement is about 6,460 to
4,800 uses and 150 to 133 files. About 12,000 lines of new production code and
5,000 of tests and tools arrive, and about 14,000 lines leave.

### 9.4 Issues #1060 and #1061

- **#1060** lands in V3. The native faces start from the a1a432ce palette. The
  issue's own gate, mockups approved first, is met with native captures of three
  modes, engaged and bypassed, full and compact, plus the Bus face, before C2
  (D7).
- **#1061**: the engine part runs as lane F, outside G3. The COMP key-source
  chooser and indicator land in K3, after V3 and F. V3 reserves the indicator
  slot in the face footer.

## 10. Verification bar

For every chunk:

- `cmake --build build -j6` with no new warnings; the test build and ctest pass;
  `tools/juce-gate.sh` and `tools/msvc-hazards.py` pass.
- Once H2 has landed, the GUI scenarios on a private Xvfb in both console modes.
- The native legs in headless Mutter, and the real-input leg for every chunk
  that changes interaction.
- MANUAL.md, `tests/manual_coverage.tsv` and the README test counts updated in
  the same change.
- `scripts/regress.sh prepush` on the three hosts before any push, and a push
  only with Marc's authorisation.
- Agents never launch the app binary on a live desktop session.

Before the flip (C1), on top of that: the budgets of D9 measured with T5; UI
scale and display scale from section 3.6; the accessibility checks of section
6.5 on all three platforms; the real-input leg on native Wayland, Xwayland and
X11; captures of every variant reviewed side by side with the G3-00 JUCE
baseline. Golden frames are per machine, so that review replaces pixel diffs
against JUCE.

## 11. Risks

- **Scope.** A whole tower in 0.18: about 17,000 new lines and about 111 harness
  methods. `GuiScenarios.cpp` and `MainComponent.cpp` serialise the integration.
- **Step-aside.** Any JUCE modal that remains blanks the console behind the dim.
  The 0.82 dim floor decides how visible that is.
- **Focus and stacking.** Focus under Mutter and Xwayland, X11 recreation on a
  scale change, and `HWND_TOP` on Windows.
- **Rendering cost.** Idle wake-ups on llvmpipe, Windows software GL (Mesa), and
  continuous drawing under scenario runs may exceed the budgets.
- **Partial gaps.** IME on Wayland is partial ([gui-plan.md](gui-plan.md)
  section 3, row 1).
- **Donor pin.** G3 must not depend on donor code that `DONOR_REV` does not pin.
- **Rust toolchain.** D1 adds Rust to the macOS and Windows build hosts, CI and
  packaging, and the probe's glibc 2.34 floor would become the Linux packages'
  floor.
