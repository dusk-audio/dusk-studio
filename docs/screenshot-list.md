# Dusk Studio — Manual Screenshot List

The 41 unique PNGs referenced by `MANUAL.md` (42 refs, because
`np-09-tape-strip.png` is used twice), plus `np-12-notepad.png`, whose embed is
pulled until it is reshot, and the captured figures `MANUAL.md` does not
reference. Capture target: `docs/images/<name>.png`. Filenames must match the
markers embedded in `MANUAL.md` exactly.

Most of these are produced automatically by the capture harness — run:

```bash
docs/capture-screenshots.sh         # builds (if needed), drives the app, writes docs/images/*.png
```

The harness drives the real app via `DUSKSTUDIO_CAPTURE_DIR` (see
`src/ui/ScreenshotCapture.*`). The **Auto** column marks what it produces. Only
the notepad is manual — it is a native window the harness cannot reach — with
notes below.

The script reads the **Auto** column, so every row is ✅ or ❌. After a run it
names each ✅ figure the run did not write and exits non-zero. Set
`DUSK_CAPTURE_OUT=<dir>` to write the figures somewhere other than
`docs/images/`, and run `docs/capture-screenshots.sh --check <dir>` to check a
folder without capturing. `DUSK_CAPTURE_BIN=<binary>` runs that binary instead
of `build/`'s Release one, and never builds. `scripts/regress.sh linux` and
`prepush` run the script this way into a scratch folder, as the
`capture-screenshots` leg (docs/MAINTAINER-GUIDE.md, Part 9b).

Set `DUSKSTUDIO_NATIVE_CONSOLE=1` to capture the DAF console. Its strip
figures are cropped from the console's rendered frame. Whole-window figures
are read from X11 with the console and song map both visible. In this mode
the private main window is 1960×1176 so it can show all eight armed tracks.

SFZ Manager's Installed and Online figures come from a separate
`gui.sfz_repository_workflow` run with fixture responses and
`DUSKSTUDIO_SCENARIO_CAPTURE_DIR` set. Its native PPM exports survive scenario
cleanup and are converted alongside the other panels. Each app run gets private
HOME, config, music and runtime directories and uses the same private null-audio
graph. The two harnesses never run in the same app process.

Panels ported to the native GUI stack are still automatic, by a different route:
`createComponentSnapshot` cannot reach a framework child, so those panels read
their own steady frame back as a PPM and the script converts it. Their figures
are taken at the end of the run, after the bounce phase, which leaves the input
meter reading. The compressor editor is Multi-Comp 2's own window and is read
back from it once painted, as the tape editor is.
The startup dialog, the virtual keyboard, the audio settings panel and the audio
editor have no meters to settle. The settings figure shows the Audio tab;
the other sections are reached through the tabs along the top.

**Capture conventions (manual shots)**

- Linux: `gnome-screenshot -w` (window) or `import -window <id>` (ImageMagick).
- Window at the documented size when noted; default 1850×1080 (above the
  compact-mode threshold).
- PNG; shrink with `oxipng` / `pngquant` without quality loss.

---

## Quick Guide

| Filename                   | Manual | Auto | What to capture                                                     |
| -------------------------- | ------ | ---- | ------------------------------------------------------------------ |
| `qg-01-startup.png`        | L67    | ✅   | Startup dialog with three fixed demo rows. Native panel: the app reads its own frame back and the script converts it. |
| `qg-02-audio-settings.png` | L75    | ✅   | `Settings → Audio` panel, a real interface selected. Native panel: the app reads its own frame back and the script converts it. |
| `qg-03-arm-track.png`      | L87    | ✅   | RECORDING: ARM on, input selected, IN off, live meter visible.    |
| `qg-04-record-rolling.png` | L95    | ✅   | Mid-record: meters lit, a region drawing into the tape strip.      |
| `qg-05-overdub.png`        | L103   | ✅   | Track 1 has a region; track 2 mid-record.                          |
| `qg-06-mixing-stage.png`   | L119   | ✅   | MIXING stage on strip 1 — send knobs replace the input block.      |
| `qg-07-bounce-dialog.png`  | L129   | ✅   | Bounce **file picker** at the session folder, then progress bar. (No format options — see note.) |

## Names and Functions of Parts (annotated — add callouts after capture)

| Filename                            | Manual | Auto | What to capture                                              |
| ----------------------------------- | ------ | ---- | ----------------------------------------------------------- |
| `np-01-main-window.png`             | L143   | ✅   | Full window, six horizontal bands.                          |
| `np-02-transport-bar.png`           | L156   | ✅   | Transport bar, full width.                                  |
| `np-03-channel-strip-mixing.png`    | L183   | ✅   | One full channel strip, MIXING stage (sends visible).       |
| `np-04-channel-strip-recording.png` | L210   | ✅   | Same strip, RECORDING stage (input block + ARM/IN/PRINT).   |
| `np-05-bus-strip.png`               | L221   | ✅   | One bus strip top-to-bottom.                                |
| `np-06-master-strip.png`            | L236   | ✅   | Master strip top-to-bottom.                                 |
| `np-07-aux-view.png`                | L251   | ✅   | One aux lane shown full-width.                              |
| `np-08-mastering-view.png`          | L265   | ✅   | The whole MASTERING page: buttons, transport and loudness row, waveform and the four modules. |
| `np-09-tape-strip.png`              | L279, L1260 | ✅ | Tape strip with regions, a marker, and a loop bracket. (Reused at both lines.) |
| `np-10-region-editor.png`           | L294   | ✅   | Audio region editor modal. Native panel: the app reads its own frame back and the script converts it. |
| `np-11-piano-roll.png`              | L307   | ✅   | Piano roll modal.                                           |
| `np-12-notepad.png`                 | pulled | ❌   | Notepad chart: title, section markers, chords over syllables. |

## Chapter figures

| Filename                        | Manual | Auto | What to capture                                            |
| ------------------------------- | ------ | ---- | --------------------------------------------------------- |
| `rec-01-arm-multiple.png`       | L1138  | ✅   | Eight tracks armed simultaneously, RECORDING stage.       |
| `ed-04-region-editor-modal.png` | L1413  | ✅   | Region editor modal over a region with fade-in/out. Same frame as `np-10-region-editor.png`. |
| `ed-05-piano-roll-full.png`     | L1508  | ✅   | Piano roll with MIDI notes and the velocity lane.        |
| `ed-06-take-lanes.png`          | L1476  | ✅   | Audio editor with three take lanes under a comp drawn from all three. The harness stages three takes over the same four seconds of the Vox track, comps them (take 1, then take 3, then take 2) and opens the editor on the lanes; the takes exist only for this figure. Native panel, same route as `np-10-region-editor.png`. |
| `fx-01-eq.png`                  | L820   | ✅   | Channel EQ in Multi-Q 2's Brit face with the response graph expanded. |
| `fx-02-comp.png`                | L857   | ✅   | Channel compressor editor in VCA mode. The harness reads back Multi-Comp 2's own editor at its 1120 × 336 design size after it paints. |
| `vkb-01-virtual-keyboard.png`   | L595   | ✅   | Virtual MIDI keyboard. Native panel: the app reads its own frame back and the script converts it. |
| `fx-03-tape.png`                | L976   | ✅   | Master tape editor: Tape Machine 2's own editor, read back from its window once painted, same route as the built-in units' plug-in editors. |
| `mm-01-automation-modes.png`    | L1598  | ✅   | A fader's automation-mode label (READ / WRITE / TOUCH).   |
| `mm-02-mastering-chain.png`     | L1132  | ✅   | The mastering chain alone: the EQ, comp, limiter and Phase panels, cut from the same frames as `np-08-mastering-view.png`. |
| `pl-01-plugin-picker.png`       | L1672  | ✅   | Plugin picker panel populated.                            |
| `bi-01-utility.png`             | L1745  | ✅   | The Utility unit's editor. One figure per built-in unit: the harness loads each onto track 1's insert and shoots it through the panel window the user opens. |
| `bi-02-reverb.png`              | L1770  | ✅   | The DuskVerb 2 unit's editor. Same route as `bi-01-utility.png`. |
| `bi-03-tape-echo.png`           | L1797  | ✅   | The Tape Echo 2 unit's editor. Same route as `bi-01-utility.png`. |
| `bi-04-tape.png`                | L1825  | ✅   | The Tape Machine 2 unit's editor. Same route as `bi-01-utility.png`. |
| `bi-05-sunset.png`              | L1835  | ✅   | The Sunset instrument's editor. Same route as `bi-01-utility.png`. |
| `ms-02-sfz-library.png`         | -      | ✅   | Local SFZ folders listing a fixture tree of soundfonts. |
| `ms-03-sfz-installed.png`       | -      | ✅   | SFZ Manager Installed tab with the fixture pack, programs and protected used version. |
| `ms-04-sfz-online.png`          | -      | ✅   | SFZ Manager Online tab with four fixture repositories and a selected licensed pack. |
| `pl-04-hw-insert.png`           | L1943  | ✅   | Hardware insert panel with I/O pickers and Ping button, drawn by a native child over strip 1 and read back from its frame, as the input settings are. |
| `sync-01-mcu-bindings.png`      | L2060  | ✅   | MIDI Bindings panel populated with a few learned bindings.|
| `bnc-01-bounce-dialog.png`      | L2196  | ✅   | Bounce dialog (file picker + progress). (No format options — see note.) |
| `ts-02-plugin-offline.png`      | L2476  | ✅   | A plugin slot in the `⚠ (offline)` state (the harness stages a synthetic one). |

## No-input notice (captured, not referenced by `MANUAL.md`)

On disk, not referenced: the harness still writes this figure, and no
`MANUAL.md` line embeds it.

| Filename                     | Manual | Auto | What to capture                                             |
| ---------------------------- | ------ | ---- | ---------------------------------------------------------- |
| `rec-02-no-input-notice.png` | -      | ✅   | Transport row as composed: bank buttons, notice row below.  |

## Compact-mode strips (captured, not yet referenced by `MANUAL.md`)

The harness collapses the channel, bus, and master strips into compact mode
(EQ / COMP — plus TAPE / AUX — become split buttons) and snapshots each. Each
split button keeps the two hitboxes of the full headers — the status box toggles
bypass, the label opens the editor, and a right-click anywhere opens the section
menu; these figures document that collapsed presentation.

| Filename                     | Manual | Auto | What to capture                                             |
| ---------------------------- | ------ | ---- | ---------------------------------------------------------- |
| `cs-01-channel-compact.png`  | —      | ✅   | One channel strip in compact mode (EQ / COMP / AUX buttons). |
| `cs-02-bus-compact.png`      | —      | ✅   | One bus strip in compact mode (EQ / COMP split buttons).     |
| `cs-03-master-compact.png`   | —      | ✅   | Master strip in compact mode (EQ / COMP / TAPE split buttons). |

## I/O config popup (captured, not yet referenced by `MANUAL.md`)

The harness renders the track I/O config popup in all three modes. No
`MANUAL.md` reference is wired yet — pick one after visual review.

| Filename                        | Manual | Auto | What to capture                                           |
| ------------------------------- | ------ | ---- | --------------------------------------------------------- |
| `io-01-input-config-mono.png`   | —      | ✅   | Input settings, Mono mode: title + Mode / Input rows.      |
| `io-02-input-config-stereo.png` | —      | ✅   | Input settings, Stereo mode: Input L / Input R rows.      |
| `io-03-input-config-midi.png`   | —      | ✅   | Input settings, MIDI mode: port / channel / out + Activity lamp.|

---

## Manual-only shots (notes)

- **`np-12-notepad.png`**: the notepad is a separate DAF/DGL native window, so
  JUCE's `createComponentSnapshot` cannot capture it — and DGL will not open
  under Xvfb, so this one has to be shot on a live desktop session rather than
  through `capture-screenshots.sh`.

  There is a single view, the chart; the ChordPro source is the session's
  `notepad.md` sidecar and there is no source tab in the window. The quickest
  way to stage the sample is to write it into `<session>/notepad.md` with the
  session closed, reopen the session, then open the notepad from the transport
  bar. Building it in the chart works too — **Section** for the markers,
  **Ctrl+K** for the chords.

  ```markdown
  # Little Angel

  [Verse]
  [Am]Sang this one too [F]fast at the [C]first session,
  [Am]keep the pocket [F]lazy and the [G]last word [C]late.

  [Chorus]
  [F]Little angel, [C]don't come [G]down for me [Am]yet.

  Reference: [rough mix](https://example.com/little-angel-rough)

  Warm the tape echo up before take 1, and double the hook an octave
  **down** on the *second* chorus.
  ```

  Capture with the caret in a lyric line. The shot should show the chord labels
  floating over their syllables, `[Verse]` and `[Chorus]` rendered as section
  labels rather than brackets, the Markdown link left intact beside them, and a
  footer reading two sections, four chords, and the detected key.

## Stale-caption fix log

The bounce dialog **no longer has format options** (v1 renders stereo 24-bit WAV
at the device rate, fixed 5 s tail). The capture for `qg-07` / `bnc-01` is the
**file picker → progress bar**, not a sample-rate / bit-depth picker. (Older
versions of this list said "sample rate 48k, bit depth 24" — that UI does not
exist.)

The checked-in `np-12-notepad.png` still shows the pre-0.13 prototype notepad —
raw Markdown textarea, old toolbar, a Close button — none of which exists any
more. Rather than ship a figure that contradicts the prose beside it, the embed
is pulled from `MANUAL.md` for 0.13: the PNG and this recipe stay put, and the
figure goes back under `## The notepad` as a one-line
`![Session notepad.](docs/images/np-12-notepad.png)` once it is reshot.

---

## Production checklist

- [ ] `docs/capture-screenshots.sh` produces every ✅ row into `docs/images/`.
- [ ] `np-12-notepad.png` captured by hand on a live desktop session.
- [ ] Annotated `np-*` shots have callouts overlaid (number + leader line).
- [ ] PNGs shrunk (`oxipng -o4` or `pngquant`).
- [ ] `MANUAL.pdf` rebuilds clean via `docs/build-pdf.sh` with all images present.
