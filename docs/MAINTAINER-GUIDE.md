# Dusk Studio — Maintainer's Guide

A guide to understanding, building, debugging, and extending Dusk Studio. It assumes you can read C++ but does **not** assume you know JUCE, real-time audio, or this codebase. Work through Part 1 once, then keep Parts 2–6 open as reference.

> Companion docs:
> - [DuskStudio.md](DuskStudio.md) — the product spec (the *why* and the *what*). ~1000 lines.
> - [MANUAL.md](../MANUAL.md) — the end-user manual (what each control does).
> - [README.md](../README.md), [BUILDING-LINUX.md](BUILDING-LINUX.md), [BUILDING-WINDOWS.md](BUILDING-WINDOWS.md) — build entry points.

---

## Part 0 — What you are actually maintaining

Dusk Studio is a **deliberately constrained, portastudio-style DAW** for Linux/macOS/Windows, written in **JUCE 8 / C++17**. It is one native desktop application — no server, no web component, no database. State lives in RAM (the `Session` object) and is serialized to a single `session.json` file plus a folder of WAV takes.

It is ~**155,000 lines** of C++ across `src/`, plus a large `CMakeLists.txt` (~2,000 lines) and over 200 Catch2 test files. The DSP (EQ, compressors, tape) is **not** written here — it is shared header code pulled in from a sibling repo of Dusk Audio plugins.

The single most important mental model: **there are several threads, and the rules about what each may do are absolute.** Most bugs that look mysterious are thread-rule violations. Internalize Part 3 before you touch the audio path.

### The portastudio sensibility (the product's spine)

Dusk Studio is deliberately constrained. These aren't arbitrary limits to be "improved" away — they're the product:

- **24 channels.** Three banks of 8, mirroring a control surface.
- **Fixed signal chain.** HPF → EQ → comp → sends → pan → fader, in that order, on every strip. No reordering, no per-channel plugin chains beyond the insert slots.
- **Regions, not waveforms.** Move/split/trim/fade/delete — no sample-level destructive editing.
- **Minimal preferences.** The settings surface is the audio device panel plus a handful of adjacent config (MIDI bindings, sync). Resist adding options — pick a good default instead.

The touchstone is hardware like the Tascam DP-24: "would this exist on a standalone hardware recorder?" is the right instinct when judging a feature request, even though it's a sensibility rather than a law. Many "missing feature" requests are intentional omissions — check [DuskStudio.md](DuskStudio.md) before assuming something was forgotten.

---

## Part 1 — The learning path (do this in order)

Here is the realistic ramp from zero to maintaining this codebase. Budget a few weeks of evenings. Each step has a concrete "you can do this now" checkpoint.

### Step 1 — Get it building and running (½ day)

Before reading any code, build it. You cannot learn a codebase you can't compile.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j6
./build/DuskStudio_artefacts/Release/DuskStudio
```

JUCE and the DAF stack behind the native notepad are auto-discovered from sibling directories (`../JUCE` / `../JUCE-wayland`, `../DAF`, kept at the commit in `DAF_REV`); configure fetches the Dusk plugins repo itself at the commit in `DONOR_REV`. See Part 5 for what happens when discovery fails. It will, eventually, and the error messages are not always obvious.

**Checkpoint:** the app launches, you can create a track, arm it, and play a click.

### Step 2 — Run the tests and the self-test (½ day)

```bash
cmake -S . -B build-tests -DCMAKE_BUILD_TYPE=Release -DDUSKSTUDIO_BUILD_TESTS=ON
cmake --build build-tests --target dusk-studio-tests -j6
ctest --test-dir build-tests --output-on-failure
```

And the integration self-test, isolated from the live Wayland session on a
private Xvfb display:

```bash
scripts/run-selftest-xvfb.sh
```

Read three small test files end to end — they are the cheapest way to see how a subsystem is *meant* to be called: [tests/session_round_trip.cpp](../tests/session_round_trip.cpp), [tests/transport_state_machine.cpp](../tests/transport_state_machine.cpp), [tests/smoke_brickwall_limiter.cpp](../tests/smoke_brickwall_limiter.cpp).

**Checkpoint:** all tests green; you understand the "narrow-link test" idea (each test compiles only the few `src/` files it exercises — see [tests/CMakeLists.txt](../tests/CMakeLists.txt)).

### Step 3 — Learn enough JUCE (1–2 weeks, in parallel with the rest)

You do not need all of JUCE. You need these pieces, in roughly this order:

| JUCE concept | Why it matters here | Where to see it in this repo |
|---|---|---|
| `Component`, `paint()`, `resized()` | Every JUCE UI widget is a `Component`. Layout is manual in `resized()`. The console is not one: it is a native DAF view (Part 2). | [src/ui/TransportBar.cpp](../src/ui/TransportBar.cpp) |
| `Timer` / `timerCallback()` | UI polls the engine ~30 Hz for meters; nothing pushes. New code uses `dusk::Timer`, which has the same shape. | `TransportBar::timerCallback()`, `console::ConsoleController::tick()` |
| `Slider`, `Button`, `Label`, `ComboBox` + `onValueChange` / `onClick` lambdas | How the remaining JUCE controls send values to the engine. | button wiring in [src/ui/AuxLaneComponent.cpp](../src/ui/AuxLaneComponent.cpp) and [src/ui/TransportBar.cpp](../src/ui/TransportBar.cpp) |
| `LookAndFeel` | All custom drawing (faders, knobs, VU) routes through here. | [src/ui/DuskStudioLookAndFeel.h](../src/ui/DuskStudioLookAndFeel.h) |
| `AudioDeviceManager` + `AudioIODeviceCallback` | The audio entry point. | [src/engine/AudioEngine.cpp](../src/engine/AudioEngine.cpp) |
| `AudioBuffer<float>`, `dsp::ProcessSpec`, `dsp::IIR`, `dsp::Oversampling` | The DSP vocabulary. | [src/dsp/](../src/dsp/) |
| `AudioPluginFormatManager`, `AudioPluginInstance` | Hosting VST3/LV2/AU. | [src/engine/PluginManager.cpp](../src/engine/PluginManager.cpp), [src/engine/PluginSlot.cpp](../src/engine/PluginSlot.cpp) |
| `var` / `JSON` | Session save/load. | [src/session/SessionSerializer.cpp](../src/session/SessionSerializer.cpp) |

Resources: the official JUCE tutorials (audio + GUI tracks), the JUCE class reference, and "The Audio Programmer" YouTube channel for the DSP modules. Build one toy JUCE app (a sine generator with a gain slider) so the `Component`/audio-callback split clicks before you stare at this codebase's 3000-line files.

**Checkpoint:** you can explain, without looking, why `paint()` must never read a file and why the audio callback must never call `new`.

### Step 4 — Learn enough real-time audio (read once, then it's reflex)

This is the part that has no shortcut. The audio thread is a hard-real-time deadline: it must fill the output buffer before the soundcard needs it (a few milliseconds), every time, forever. Miss once → an audible click ("xrun"). Every thread rule in this guide exists because of this. The short version:

On the audio thread you may **not**: allocate (`new`, `push_back`, `resize`, `std::string`, `juce::String`), lock a mutex, do file/network/log I/O, or call any UI/message-thread API. You communicate with other threads only through `std::atomic<T>` and lock-free FIFOs.

Read Part 3's thread table until you can recite it. Then read the actual callback (`AudioEngine::audioDeviceIOCallback`, Part 3) and notice it obeys every rule.

### Step 5 — Trace one signal end-to-end (the keystone exercise)

When you can do this from memory, you can maintain the app. Trace a fader move:

1. User drags the channel fader → the native console's `ChannelStripView` sends the control to `console::ConsoleController` (message thread) → `track.strip.faderDb.store(db, relaxed)` writes an atomic in the `Session`.
2. Next audio block: `AudioEngine::audioDeviceIOCallback` runs (audio thread). For that track it calls `ChannelStrip::processAndAccumulate(...)`.
3. `ChannelStrip` reads `faderDb` (lock-free), feeds a `SmoothedValue` (so the change ramps over ~20 ms, no click), applies gain, accumulates into the master mix buffer.
4. The master mix is copied to the device output; the strip writes a peak value into a meter atom.
5. `console::ConsoleController::tick` (message thread, 30 Hz) samples the meter atom into `ConsoleModel`, and the console draws the meter on its next frame.

That round-trip — **UI writes atom → audio reads atom → audio writes meter atom → UI reads meter atom** — is the entire nervous system of the app. Every feature is a variation on it.

**Checkpoint:** you can point to the exact line in each of the five steps.

---

## Part 2 — Architecture map

### The four layers (and the dependency rule)

```
  src/ui/        ── Components, LookAndFeel, modals, editors      (knows about everything below)
  src/engine/    ── AudioEngine, transport, recording, playback,  (knows session + dsp)
                    plugin hosting/IPC, MIDI sync, control surfaces
  src/dsp/       ── ChannelStrip, BusStrip, MasterBus, limiters    (knows session params only)
  src/session/   ── Session data model + JSON serialize + edits    (knows nothing above it)
```

**Hard rule (enforced by code review):** `dsp/`, `engine/`, and `session/` never `#include` anything from `ui/`. The dependency arrow points one way: UI → engine → dsp → session. Break this and you'll create circular includes and untestable code.

### Where things live (the file map that matters)

| You want to change… | Start here |
|---|---|
| The audio signal flow / mixing order | [src/engine/AudioEngine.cpp](../src/engine/AudioEngine.cpp) — the callback |
| A channel strip's DSP (EQ/comp/fader/sends) | [src/dsp/ChannelStrip.cpp](../src/dsp/ChannelStrip.cpp) |
| A bus or master DSP | [src/dsp/BusStrip.cpp](../src/dsp/BusStrip.cpp), [src/dsp/MasterBus.cpp](../src/dsp/MasterBus.cpp) |
| The mastering chain (EQ/comp/limiter/LUFS) | [src/dsp/MasteringChain.cpp](../src/dsp/MasteringChain.cpp), [src/dsp/BrickwallLimiter.cpp](../src/dsp/BrickwallLimiter.cpp) |
| Mastering phase analysis and live Mono | [src/dsp/PhaseAnalysisFeed.h](../src/dsp/PhaseAnalysisFeed.h), [src/dsp/PhaseAnalyzer.cpp](../src/dsp/PhaseAnalyzer.cpp), [src/ui/MasteringView.cpp](../src/ui/MasteringView.cpp), [src/ui/imgui/MasteringPhaseView.cpp](../src/ui/imgui/MasteringPhaseView.cpp) |
| What gets saved/loaded | [src/session/Session.h](../src/session/Session.h) (the data) + [src/session/SessionSerializer.cpp](../src/session/SessionSerializer.cpp) (the JSON) |
| A mixer strip's look or controls | [src/ui/console/](../src/ui/console/): `ChannelStripView`, `BusStripView`, `MasterStripView` and their sections, laid out by `StripLayout` |
| A channel's insert slot or plug-in editor hosting | [src/ui/ChannelStripComponent.cpp](../src/ui/ChannelStripComponent.cpp), an invisible JUCE residue the console reaches through [src/ui/console/InsertHosting.h](../src/ui/console/InsertHosting.h) |
| A channel's input settings, hardware insert panel or freeze panel | [src/ui/console/IoPanel.cpp](../src/ui/console/IoPanel.cpp), [src/ui/console/HardwareInsertDialog.cpp](../src/ui/console/HardwareInsertDialog.cpp), [src/ui/console/FreezePanel.cpp](../src/ui/console/FreezePanel.cpp), each hosted by [src/ui/console/PanelDialog.cpp](../src/ui/console/PanelDialog.cpp) |
| The overall window layout / view switching | [src/ui/MainComponent.cpp](../src/ui/MainComponent.cpp) |
| The arrangement / timeline / regions | [src/ui/TapeStrip.cpp](../src/ui/TapeStrip.cpp) |
| The MIDI piano-roll editor | [src/ui/imgui/PianoRollView.cpp](../src/ui/imgui/PianoRollView.cpp) (native view) + [src/ui/PianoRollEdit.cpp](../src/ui/PianoRollEdit.cpp) (edit logic) |
| The audio region editor (fades/trim/take lanes) | [src/ui/imgui/AudioEditorView.cpp](../src/ui/imgui/AudioEditorView.cpp) |
| Transport buttons / clock / tempo | [src/ui/TransportBar.cpp](../src/ui/TransportBar.cpp), [src/engine/Transport.h](../src/engine/Transport.h) |
| Recording to disk | [src/engine/RecordManager.cpp](../src/engine/RecordManager.cpp) |
| Playing regions back | [src/engine/PlaybackEngine.cpp](../src/engine/PlaybackEngine.cpp) |
| Plugin loading / scanning / crash isolation | [src/engine/PluginManager.cpp](../src/engine/PluginManager.cpp), [src/engine/PluginSlot.cpp](../src/engine/PluginSlot.cpp), [src/engine/ipc/](../src/engine/ipc/) |
| MCU / Mackie control surface | [src/engine/McuController.cpp](../src/engine/McuController.cpp), [src/engine/McuReceiver.cpp](../src/engine/McuReceiver.cpp) |
| MIDI clock / MTC sync | [src/engine/Midi*Emitter.cpp / Midi*Receiver.cpp](../src/engine/) |
| Custom fader/knob/VU drawing | The console's own: [src/ui/console/VuNeedle.h](../src/ui/console/VuNeedle.h), [src/ui/console/CompFacePalette.h](../src/ui/console/CompFacePalette.h) and DAF's DuskWidgets. The remaining JUCE views: [src/ui/DuskStudioLookAndFeel.h](../src/ui/DuskStudioLookAndFeel.h) |
| In-window modal dialogs | [src/ui/EmbeddedModal.h](../src/ui/EmbeddedModal.h) |
| App startup / lifecycle | [src/Main.cpp](../src/Main.cpp), [src/DuskStudioApp.cpp](../src/DuskStudioApp.cpp) |
| Build / dependency discovery | [CMakeLists.txt](../CMakeLists.txt) |

### Object ownership (who creates whom)

```
DuskStudioApp (JUCE app)              src/DuskStudioApp.cpp
  └── MainWindow
        └── MainComponent             src/ui/MainComponent.cpp
              ├── Session   session   ← the data model (plain object, owns all state)
              ├── AudioEngine engine{session}  ← takes a reference to the session
              ├── ConsoleView         → native DAF console (ConsoleSurface), ModuleEditors, StripActions,
              │                         IoPanel, HardwareInsertDialog, FreezePanel,
              │                         24× hidden ChannelStripComponent (insert residue, via InsertHosting)
              ├── AuxView             → 4× AuxLaneComponent
              ├── MasteringView
              ├── TransportBar
              ├── TapeStrip
              └── (modals: PianoRoll, AudioEditorView, AudioSettings, plugin editors)
```

`MainComponent` owns both the `Session` and the `AudioEngine`, and hands references to both down to the view tree. The `AudioEngine` constructor **binds** each DSP strip to its matching parameter struct in the `Session` (see Part 3). Nothing is copied — the DSP holds references to the session's atomics and reads them live.

---

## Part 3 — The audio engine (the heart)

### The one function to understand: the audio callback

`AudioEngine::audioDeviceIOCallback()` in [src/engine/AudioEngine.cpp](../src/engine/AudioEngine.cpp) is ~1000 lines and **runs on the audio thread, once per buffer (every few ms)**. Everything in Part 4 about DSP is in service of this function. Its order is the signal flow:

1. **Bail on empty / oversized blocks** — `numSamples == 0` early-returns; oversized host blocks are guarded. (JACK/PipeWire really do send these during transitions.)
2. **Drain MIDI inputs** — lock-free pull from each device's `MidiMessageCollector`.
3. **MIDI sync in/out** — chase incoming MIDI Clock/MTC if slaving; emit clock/MTC if mastering.
4. **MIDI controller bindings** — route learned CC/notes to fader/pan/mute/solo/plugin atoms.
5. **Automation routing** — per track, evaluate the automation lane at the playhead and publish `live*` atoms (the strip reads these, not the raw param, when in Read/Touch).
6. **Mastering-stage shortcut** — if the user is in the Mastering view, read the bounced stereo file through `MasteringChain`, then apply the live-only Mono fold and output it. The chain copies post-limiter stereo into the preallocated `PhaseAnalysisFeed`; FFT analysis runs in the view's 30 Hz message-thread timer. Offline exports skip the live feed and Mono fold. Playback interval, control revision, reader-gap and gated-callback metadata prevent discontinuous windows from being joined. The whole live mixer below is skipped.
7. **Clear mix/bus/aux buffers** (SIMD).
8. **Per-track loop (×24):** resolve input (playback file via `PlaybackEngine`, live device input, or silence) → `ChannelStrip::processAndAccumulate(...)` which runs HPF→EQ→comp→pan/fader→sends and **accumulates** into the master mix and any assigned bus/aux buffers. Records the input to disk if armed.
9. **Bus loop (×4):** `BusStrip::processInPlace` (EQ+comp), accumulate into master. Skipped if the bus is silent (cheap peak check first).
10. **Aux loop (×4):** `AuxLaneStrip` runs its one plugin, accumulates wet into master.
11. **Master:** `MasterBus::processInPlace` (tape sat → Pultec EQ → bus comp → fader → meter).
12. **Metronome** mixed in post-master.
13. **Recording write** — armed tracks push their input block to the threaded WAV writer (respecting punch/count-in).
14. **Output** — copy final stereo mix to device channels; measure callback time, flag xruns.

> If you change the order of operations here, you change the sound. Two rules in practice: bus/aux accumulate *after* the tracks that feed them, and the master runs *last*.

### How the engine binds to the session

In the `AudioEngine` constructor, each strip is bound to its parameter struct once:

```cpp
strips[i].bind(session.track(i).strip);     // ChannelStrip ← ChannelStripParams
busStrips[i].bind(session.bus(i).strip);    // BusStrip     ← BusParams
auxLaneStrips[i].bind(session.auxLane(i).params);
master.bind(session.master());
```

After binding, the audio thread reads parameters straight from the session's atomics with no further setup. The UI writes those atomics. There is no callback registration, no observer list — the strips are passive readers.

### The threads (memorize this table)

| Thread | Runs | May do | Must NOT do |
|---|---|---|---|
| **Audio** | the callback + all DSP | read/write `atomic`, lock-free FIFO push/pop, math | allocate, lock, I/O, log, touch UI |
| **Message (UI)** | all `Component` code, timers, file dialogs, save/load | everything normal | block on the audio thread |
| **MIDI input** | JUCE's handler → `MidiMessageCollector` | lock-free enqueue | heavy work |
| **Playback prefetch** | `ReaderFillPool` workers in `PlaybackEngine` | read WAVs ahead of the playhead | — |
| **Record disk** | `DuskRecDrain`, the `WriterDrainPool` in `RecordManager` | drain each take's write ring to disk, every 2 ms while a take is registered; with none it sleeps until one is | — |
| **MIDI out pump** | `DuskMidiOut`, the pump in `MidiOutputBank` | drain the MIDI-out queue into the backend's send, which can block, so it cannot run on the audio thread; every 1 ms while an output is open, and with none it sleeps until one opens | — |
| **LV2 worker** | `DuskLv2Worker`, one per loaded LV2 plug-in with a worker interface (`Lv2Worker`) | run the plug-in's `work()` for each request it queued and hand the replies to the next block; with nothing queued it sleeps until a request is, woken through `dusk::RtWakeEvent`, which the audio thread may signal | — |

Cross-thread state is *always* `std::atomic` or a lock-free FIFO. Metering atomics use `memory_order_relaxed`. Flags that gate audio reads of newly-published data (automation mode, swapped plugin pointer) use `release` on the writer and `acquire` on the audio reader. This is the single subtlest thing in the codebase — when in doubt, find an existing pattern (PluginSlot's swap, RecordManager's in-flight counter) and copy its ordering exactly.

### Transport & playhead

[src/engine/Transport.h](../src/engine/Transport.h) is a thin bag of atomics: `state` (Stopped/Playing/Recording), `playheadSamples`, loop in/out, punch in/out. The callback advances the playhead each block and handles loop wrap. The UI reads it via a 30 Hz timer to move the playhead line and update the clock.

### Recording & playback (lock-free disk I/O)

- **Recording:** `RecordManager` owns one `dusk::audio::ThreadedFileWriter` per armed track. The audio thread only calls `push()` (lock-free push to the writer's ring); the one `WriterDrainPool` disk thread drains every ring to its WAV. On stop, the new WAV becomes an `AudioRegion` on the track.
- **Playback:** `PlaybackEngine` opens readers for every region ahead of time; the audio thread asks `readForTrack()` to sum all active regions at the playhead. A prefetch miss yields silence — it never blocks.

---

## Part 4 — The DSP layer

### The lifecycle every DSP class follows

`ChannelStrip`, `BusStrip`, `AuxLaneStrip`, `MasterBus`, `MasteringChain`, `PluginSlot` all share this shape:

- **`prepare(sampleRate, blockSize, ...)`** — cache the sample rate, prepare every filter, oversampler and vendored core it owns, `.reset()` every `SmoothedValue`, size every scratch buffer. Must be idempotent (it gets called again on device change).
- **`bind(params)`** — stash a reference to the matching session param struct.
- **`processInPlace(L, R, n)`** or **`processAndAccumulate(...)`** — the audio-thread entry: update smoother targets at the top, run DSP, write meter atoms at the bottom.

### The fixed channel chain

Per channel: **HPF → 4-band EQ → compressor (Multi-Comp 2: Opto/FET/VCA) → sends → pan → bus assign → fader → mute/solo.** This order is fixed by product constraint #2 — it is not configurable, and that is the point.

### Where the actual EQ/comp/tape code lives (vendored DSP)

This is a gotcha that will confuse you the first time: **the EQ, compressor, and tape DSP are not in this repo.** They are "cores" shared with the Dusk Audio plugins, pulled in from the plugins repo at configure time (`-DDUSK_PLUGINS_PATH`, else fetched at the commit in `DONOR_REV`). The channel EQ `duskaudio::FourKEQDSP`, the master tube EQ `duskaudio::MultiQTube`, the Multi-Comp 2 plug-in behind every compressor (channel, bus, master and the mastering multiband) and the Tape Machine 2 plug-in come from there.

If the plugins repo can't be fetched, configure stops with an error. There is no build without it: the mastering EQ, loudness meter and oversampler include donor headers too. Reconfigure with network access, or point `-DDUSK_PLUGINS_PATH` at a plugins checkout.

### Feeding parameters to vendored DSP (the one pattern to copy)

Vendored cores take their parameters through plain setters. At the top of each block the strip reads the session atomics and calls those setters: `ChannelStrip::updateEqParameters()` in [src/dsp/ChannelStrip.cpp](../src/dsp/ChannelStrip.cpp) drives `duskaudio::FourKEQDSP` when the EQ settings have changed. Copy that shape for any new vendored processor: no string lookup, no allocation, no host notification.

A whole donor plug-in built in as one of Dusk's DAF plug-ins follows the same rule through its stage class: `MultiCompStage` ([src/dsp/MultiCompStage.cpp](../src/dsp/MultiCompStage.cpp)) for Multi-Comp 2 and `MasterTape` ([src/dsp/MasterTape.cpp](../src/dsp/MasterTape.cpp)) for Tape Machine 2. The session holds the plug-in's parameters (`CompParams` in Multi-Comp 2's host domain, under its own symbols), the stage resolves each parameter index from its symbol once when it is built, and `pushParameters` on the audio thread sends only the values that changed at the top of each block. No processor in `src/` exposes a JUCE `AudioProcessorValueTreeState`; do not add one.

### Parameters: the two sources

1. **Session atomics** — plain `std::atomic<T>` members of the param structs in [src/session/Session.h](../src/session/Session.h) (`faderDb`, `eqLfGainDb`, …). UI stores, audio loads, both `relaxed`. **New audio params go here.**
2. **Donor plug-in parameters** — `CompParams` and `TapeParams`, session atomics too, pushed into the plug-in by its stage as above.

Metering uses `mutable std::atomic<float>` on the param struct so DSP holding a `const Params*` can still update meters.

### Oversampling — read this before touching any DSP

There is **one** oversampling control: the **Effect Oversampling** dropdown in Audio Device settings. The engine drives the chosen factor (1×/2×/4×) through every processor. Individual DSP units **must not** enable their own internal oversampling — doing so double-oversamples and wastes CPU. When you add a processor, wire it to read the engine-wide setting; never call its `setInternalOversamplingEnabled`.

Every compressor runs at a fixed 2× of its own on purpose: each is Multi-Comp 2 at the plug-in's own Oversampling setting, where its parity with the plug-in was established, and `MultiCompStage` never writes that parameter. Three units in the mastering chain run a fixed 4× of their own on purpose. None of these are violations to fix. [BrickwallLimiter](../src/dsp/BrickwallLimiter.h) cannot limit true peak without it, and as the terminal stage it has nothing downstream to double-oversample. [MasteringDigitalEq](../src/dsp/MasteringDigitalEq.h) runs its biquads at 4× so its curves do not cramp near Nyquist. The [LoudnessMeter](../src/dsp/LoudnessMeter.cpp) true-peak detector measures at 4×, as ITU-R BS.1770 Annex 2 defines true peak; it is a meter and changes no audio.

---

## Part 5 — Building, testing, and the cross-OS setup

### The two build directories

- `build/` — the application.
- `build-tests/` — the Catch2 tests (configured with `-DDUSKSTUDIO_BUILD_TESTS=ON`). Keep it separate so the two CMake configs don't fight.

```bash
# app
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j6

# tests
cmake -S . -B build-tests -DCMAKE_BUILD_TYPE=Release -DDUSKSTUDIO_BUILD_TESTS=ON
cmake --build build-tests --target dusk-studio-tests -j6
ctest --test-dir build-tests --output-on-failure
```

### Dependency discovery (the thing most likely to bite you)

CMake auto-detects three external repos at configure time, on top of four git submodules. **Read the configure output**: it prints which paths it picked.

- **Submodules** (`external/clap`, `external/dusk-fizz`, `external/sheenbidi`, `external/vst3sdk`): clone with `--recurse-submodules`, or run `git submodule update --init --recursive`. They fail in different ways, which is worth knowing before you debug the wrong one. Missing `external/sheenbidi` is fatal whenever the native UI or the tests are built: configure stops with "SheenBidi is missing at external/sheenbidi". Missing `external/clap` is fatal: the native CLAP host defaults ON on Linux, macOS, and Windows, and the configure stops with a "CLAP headers missing" error. Missing `external/vst3sdk` is loud but survivable: a STATUS line, native VST3 disabled, unless you explicitly asked for `-DDUSKSTUDIO_NATIVE_VST3=ON`, which turns it fatal. Missing `external/dusk-fizz` says **nothing at all**: the block is wrapped in a bare `EXISTS` test, so SF2 / multisample support simply isn't in the binary.

- **JUCE:** `-DJUCE_PATH=…` wins; else on Linux it prefers `../JUCE-wayland` (Dusk's mirror `dusk-audio/JUCE-wayland`, built on plugdata-team's `wayland-juce8` branch and cloned by CI at the tag set as `JUCE_TAG` in the Linux workflows; it carries local commits Dusk Studio depends on: XEmbed, X11-on-Wayland fix, peer-creation latch), falling back to `../JUCE`; on macOS it uses `../JUCE` (upstream). The upstream-vs-fork API difference (`addDefaultFormatsToManager`) is hidden behind [src/engine/JuceCompat.h](../src/engine/JuceCompat.h) — call `duskstudio::juce_compat::addDefaultFormats(fm)` and never sprinkle `#ifdef __linux__` at call sites.
- **Dusk plugins:** `-DDUSK_PLUGINS_PATH=…` wins; otherwise configure fetches the commit named in the `DONOR_REV` file into `build/_deps/dusk-plugins`, the same commit every CI and release workflow clones. Point `-DDUSK_PLUGINS_PATH` at your `../plugins` checkout only to try donor edits against Dusk Studio. If the fetch fails (no network, no git), configure stops with an error; reconfigure with network access or pass `-DDUSK_PLUGINS_PATH`. To move the donor, follow "Moving the donor and DAF pins" below.
- **SFZ repository libraries:** [cmake/SfzDependencies.cmake](../cmake/SfzDependencies.cmake)
  links libcurl >= 7.62.0 for HTTPS and libarchive >= 3.4.0 for ZIP extraction.
  Linux uses pkg-config for libcurl and libarchive. Install `libarchive-dev`
  alongside the curl development package on Debian/Ubuntu and Raspberry Pi OS.
  A missing system utf8proc >= 2.11.3 package triggers a static source fallback
  pinned to 2.11.3, commit `e5e799221b45bbb90f5fdc5c69b6b8dfbf017e78`.
  macOS uses SDK libcurl, zlib and iconv, static libarchive, and always builds
  the pinned static utf8proc source. Both macOS workflows build libarchive
  3.8.7 for the macOS 11 deployment target and pass its installation prefix
  through `CMAKE_PREFIX_PATH`.
  Windows uses the existing static vcpkg manifest: curl 8.21.0 with
  Schannel/SSPI TLS, libarchive 3.8.7 with zlib 1.3.2 and optional features
  disabled, and utf8proc 2.11.3. No OpenSSL is added by that manifest.
  SHA-256 download verification and installation receipts use the existing
  libsodium target. Keep the package notices in LICENSES.txt synchronized;
  DEB/RPM runtime requirements come from ELF dependency discovery, while the
  portable Linux tarball needs its linked system libraries on the host.
- **AccessKit and Rust** (the screen-reader bridge):
  [cmake/DuskAccessKit.cmake](../cmake/DuskAccessKit.cmake) downloads the
  accesskit-c archive it pins by version, commit and SHA-256 into
  `<build>/_deps/accesskit-c`, fetches the crates its `Cargo.lock` names with
  `cargo fetch --locked`, and builds one static library with
  `cargo rustc --locked --offline --release --crate-type staticlib`, which
  links into the app on all three platforms as the `dusk_accesskit` target
  (`DUSKSTUDIO_HAS_ACCESSKIT=1`). Cargo's `CARGO_HOME` and target folder are in
  that folder, so it neither reads nor changes `~/.cargo`. The toolchain is the
  Rust release in `RUST_TOOLCHAIN`, the one file CI reads too: configure finds
  cargo and rustc in `$CARGO_HOME/bin`, `~/.cargo/bin` or `PATH`, selects that
  release through rustup (`RUSTUP_TOOLCHAIN`, with auto-install off), and
  accepts a plain cargo and rustc of that release or newer when rustup is not
  there. Cargo runs with `RUSTC` set to the rustc it probed, so a different
  rustc on `PATH` never builds the library. On Windows the library is built with `+crt-static` to match the app's
  `/MT`; on macOS cargo gets `MACOSX_DEPLOYMENT_TARGET` from
  `CMAKE_OSX_DEPLOYMENT_TARGET`. `DUSKSTUDIO_WITH_ACCESSKIT` defaults to whether
  that toolchain was found; CI, the release and the regression runner pass
  `ON`, which makes a missing toolchain a configure error naming the rustup
  commands. Upstream's prebuilt Linux library needs GLIBC 2.39, newer than the
  Ubuntu 22.04 floor, which is why it is built from source.
  `DUSKSTUDIO_ACCESSKIT_DIR` moves that folder; CI points a job's app and test
  trees at one, so the library is compiled once per job.
- **DAF and its in-tree widgets** (the native UI): `-DDAF_PATH=…` wins, then
  `../DAF`, then `external/DAF`. The console is a native view, so an app tree
  needs DAF and `widgets/imgui/DearImGui.hpp`, and `DUSKSTUDIO_ENABLE_NATIVE_UI`
  is ON. Without them configure stops and says which is missing and how to
  supply it ("Dusk Studio's console needs DAF, and no DAF checkout was found:
  ..."), and an app tree with the option OFF stops as well. Only a tree that
  builds just the tests (`-DDUSKSTUDIO_BUILD_TESTS=ON`) may turn it OFF; there it
  defaults to whether DAF is found, and the `DuskStudio` target leaves the
  default build. DGL, pugl and the widget kit move together as one checkout,
  pinned by the `DAF_REV` file.

```bash
cd /path/to/dusk-studio

git clone https://github.com/dusk-audio/DAF.git ../DAF
git -C ../DAF checkout --detach "$(tr -d '[:space:]' < DAF_REV)"

```

Every CI and release workflow checks DAF out at the commit in `DAF_REV`
through [.github/actions/clone-daf-stack/action.yml](../.github/actions/clone-daf-stack/action.yml),
which fails when the checkout does not match and writes that commit into the
shipped LICENSES.txt in place of `@DAF_REV@`. Configure warns, naming both
commits, when `../DAF` (or `-DDAF_PATH`) is a git checkout at another commit;
the build still goes ahead, so a DAF change can be tried locally first.

To move DAF, merge the change in DAF first, then put the new DAF commit in
`DAF_REV` in a reviewed Dusk Studio commit. When DAF changes a vendored
third-party component, update that component's LICENSES.txt entry in the same
commit. Pugl and the widget kit are vendored inside DAF; no extra checkout is
needed.

#### Moving the donor and DAF pins

Dusk Studio builds the plug-in and framework code the two pins name, so a fix
released in either repository reaches the app only when its pin moves.
[`scripts/check-pins.sh`](../scripts/check-pins.sh) says whether they are
current: the newest release tag of every plug-in built in (`4k-eq-2`,
`duskverb-2`, `tapemachine-2`, `tape-echo-2`, `sunset-circuits`, `multi-q`,
`multi-comp-2` once it has one) must
be an ancestor of `DONOR_REV`, and `DAF_REV` must be on DAF's default branch,
which must hold nothing newer outside its tests, examples, CI and documents.
A git checkout runs it when it configures and on every build, from a cache it
refreshes twice a day, and prints a CMake warning naming each tag the pin lacks
(`-DDUSKSTUDIO_PIN_CHECK=OFF` silences it). CI and a Windows host do not ask,
and a build of some other target does not either. The release workflow runs it
as a gate, on a dry run too, and stops when a pin is behind or cannot be
checked. For the donor, ancestry is all it proves: it does not compare the
pin's tree with the tag's.

To move them:

1. DAF: write the newest commit on its default branch into `DAF_REV`, then
   fetch and check that commit out in the DAF checkout CMake uses (`../DAF`,
   or `DAF_PATH`), so configure stops warning that the two differ.
2. Donor: `DONOR_REV` names a commit on the donor's `dusk-studio-pin` branch:
   a merge of that branch and the donor commit to pin, carrying that commit's
   tree, so the branch moves forward without a force and every release tag
   pinned before stays an ancestor. The commit to pin is the one the newest
   release tag names. While no release tag holds the accessors Dusk Studio
   embeds Multi-Comp 2 through (`plugins/multi-comp/daf-plugin/MultiCompAccess.hpp`,
   donor PR #382), pin that tag's commit with the PR's commits on top instead.
   Make the merge with
   `git commit-tree <commit>^{tree} -p <dusk-studio-pin head> -p <commit>`,
   push it, then write its hash into `DONOR_REV` and into the two donor
   revisions in LICENSES.txt.
   A fix that has to reach Dusk Studio before its plug-in's next release tag
   can instead be cherry-picked onto `dusk-studio-pin`, as Tape Machine 2's
   latency fixes were before its 1.0.14 tag. A cherry-pick has a new hash, so once that
   plug-in's next tag lands on donor `main`, `scripts/check-pins.sh` reports
   the pin behind it and the release workflow stops until the pin moves to
   the tag by the merge above.
3. Reconfigure both build trees, build, and run the suite. A donor that added
   a source file to a plug-in fails at link time until the file joins that
   plug-in's list in the root `CMakeLists.txt`; one that added a parameter
   fails the test that pins the plug-in's parameter table.
4. `scripts/check-pins.sh` must end with both pins current.

#### Moving the AccessKit and Rust pins

AccessKit moves when a newer accesskit-c release is wanted, and Rust moves when
that release raises its `rust-version` (1.87 for 0.23.2); `RUST_TOOLCHAIN` is
kept at that minimum, the release accesskit-c's own CI tests its lock file
with. To move either:

1. In [cmake/DuskAccessKit.cmake](../cmake/DuskAccessKit.cmake), set
   `DUSKSTUDIO_ACCESSKIT_VERSION`, `DUSKSTUDIO_ACCESSKIT_COMMIT` (the release
   commit) and `DUSKSTUDIO_ACCESSKIT_SHA256` (of
   `https://github.com/AccessKit/accesskit-c/archive/<commit>.tar.gz`); put a
   new Rust release in `RUST_TOOLCHAIN`.
2. Install that Rust with its `rust-src` component on this box, and on the Mac
   node and the `win11` guest with `rustup toolchain install <release>
   --profile minimal` (see Part 9b).
3. Reconfigure, build, and run the suite; the `accesskit_link.cpp` cases check
   the C API and that the platform adapter links.
4. Regenerate the notices: run
   `tools/accesskit-notices.py --source build-tests/_deps/accesskit-c/src
   --toolchain "$(rustup run <release> rustc --print sysroot)"
   --cargo-home <scratch folder>` and put its output in place of the block
   between the AccessKit header and "End of the AccessKit notices." in
   LICENSES.txt, then update the version, commit, hash and Rust release in
   the AccessKit entry. `release-mechanics-contract` fails while LICENSES.txt
   names other pins. The script needs network access, reads the standard
   library's workspace with `RUSTC_BOOTSTRAP=1` because its manifest uses
   unstable cargo features, and fetches the license files of crates published
   without them from the commit their `.cargo_vcs_info.json` names (set
   `GITHUB_TOKEN` if the GitHub API rate limit bites).

In a tests-only tree, `DUSKSTUDIO_ENABLE_NATIVE_UI` is a cached `option()`, so its OFF sticks: configure the tree before DAF exists, clone DAF later, and re-running CMake in that tree leaves the native views out. Configure prints `Native UI: off` each time, so the state is visible. Use a fresh tree after cloning, or pass `-DDUSKSTUDIO_ENABLE_NATIVE_UI=ON` to overwrite the cache entry. An app tree cannot carry that OFF: configure stops with an error.

The cross-OS layout (development happens on macOS, Linux testing on a separate machine — both use the same build-dir names so switching machines never needs a reconfigure):

| OS | App | Tests | JUCE | Plugins |
|---|---|---|---|---|
| macOS | `build/` | `build-tests/` | `../JUCE` (upstream) | fetched at `DONOR_REV` |
| Linux | `build/` | `build-tests/` | `../JUCE-wayland` (fork) | fetched at `DONOR_REV` |

### When to add a test

- Any non-trivial DSP change (express it as a buffer assertion: silence-in/silence-out, peak ≤ ceiling, unity gain, latency matches report).
- Any pure-logic change in `session/`, `engine/`, `dsp/` that doesn't need a live device or the Dusk DSP (region math, marker math, range conversions, smoother behavior).
- Every fixed bug: write the failing test first, then fix.

Don't cover UI behaviour with a Catch2 test: it goes in a GUI scenario under [src/ui/scenario/cases/](../src/ui/scenario/cases/) (see [Writing a scenario](#writing-a-scenario)). Anything needing a real audio device or the full DSP chain belongs in `DUSKSTUDIO_RUN_SELFTEST=1` or the in-app scenario suite.

To add one: drop `tests/<unit>_<aspect>.cpp` following [tests/smoke_brickwall_limiter.cpp](../tests/smoke_brickwall_limiter.cpp), then add the `.cpp` **and every `src/…` it pulls in** to [tests/CMakeLists.txt](../tests/CMakeLists.txt) (narrow link — list only what's transitively reachable). `catch_discover_tests` registers each `TEST_CASE` with ctest automatically.

### Sanitizers (your best debugging friends for this kind of code)

```bash
cmake -S . -B build-asan -DDUSKSTUDIO_ENABLE_ASAN=ON -DDUSKSTUDIO_BUILD_TESTS=ON   # use-after-free, overflow
cmake -S . -B build-tsan -DDUSKSTUDIO_ENABLE_TSAN=ON -DDUSKSTUDIO_BUILD_TESTS=ON   # data races (mutually exclusive with ASan)
CC=clang CXX=clang++ cmake -S . -B build-rtsan -DCMAKE_BUILD_TYPE=Release \
    -DDUSKSTUDIO_ENABLE_RTSAN=ON -DDUSKSTUDIO_BUILD_TESTS=ON                     # real-time violations (Clang 20+ only)
```

TSan is the one that catches "I forgot this cross-thread field should be atomic" — the most common real bug class here.

RTSan (Clang's RealtimeSanitizer) checks the audio thread rules at run time. A function declared `DUSK_RT_NONBLOCKING` ([src/foundation/RtAttributes.h](../src/foundation/RtAttributes.h)) puts its thread in a real-time context for the length of the call; today that is `AudioEngine::audioDeviceIOCallback` and `AudioEngine::processStripLane`, the job each Multicore DSP lane runs. Any allocation, lock, blocking syscall or file I/O under them is reported with its stack. Only the app enters the callback, so RTSan runs the app (the self-test and the headless scenarios, see Part 9b), not the Catch2 binary. A wait the engine makes on purpose carries a `dusk::rt::ScopedBlockingAllowed` with a one-line reason, and nothing else is exempt: the pool's join, the out-of-process plug-in's futex wake and reply wait, an offline render's waits for an LV2 worker's replies and for the soundfont engine's samples, and the device-loss path (`audioDeviceStopped`, `audioDeviceError`), which a backend calls on its device thread. Reports from code Dusk Studio does not own yet are hidden only through `tools/rtsan-suppressions.txt`, one line per issue (Part 9b). GCC and MSVC builds see none of it.

### CI

`.github/workflows/` builds Release on Linux (amd64 + arm64) and Windows, and runs the Catch2 suite via ctest. macOS is checked on the build Mac instead, with `scripts/regress.sh mac --report` (Part 9b). On Linux amd64 and Windows GitHub also runs the self-tests, the headless scenarios and the window suite in parts, and on Linux the desktop legs (Part 9b, "What GitHub runs"). It runs ASan/TSan variants on Linux, and an RTSan build of the app through the self-test and the headless scenarios. If CI is red and local is green, it's almost always a dependency-discovery flag difference (`DUSKSTUDIO_SKIP_FORK_CHECK`, explicit `JUCE_PATH`/`DUSK_PLUGINS_PATH`).

---

## Part 6 — Plugin hosting (the most complex subsystem)

You can support the whole app without ever touching this — but when a user says "loading X crashes Dusk Studio," this is where you go.

### In-process by default, out-of-process on request

VST3/LV2/AU plugins run **in-process by default**. Out-of-process hosting (a separate `dusk-studio-plugin-host` child per plugin) was tried as the default and rolled back: the cross-process editor path added UI latency, and on Linux/XWayland cross-process XEmbed is structurally unreliable (the compositor fights X11 reparenting). In-process gives instant, correct plugin editors at the lowest CPU cost; the trade-off is crash isolation — a misbehaving plugin can take the app down. Set `DUSKSTUDIO_USE_OOP_PLUGINS=1` to opt back into the sandbox (read once at startup; see `MainComponent`'s constructor).

**Plugin scanning is out-of-process regardless of that flag** (whenever the host binary is present): the child runs the scan, so a plugin that crashes or hangs while being probed gets a timeout and a blacklist entry, never a dead DAW. This is why the `src/engine/ipc/` directory exists and is fully maintained even though the in-process path is the runtime default.

### How parent and child talk

- **Audio hot path:** a shared-memory region (memfd on Linux, `shm_open` on macOS, `CreateFileMapping` on Windows) holds the audio buffers; the parent and child hand off via a cross-process futex / non-blocking pipe / kernel-event round-trip — no allocations, RT-safe. See [src/engine/ipc/platform/IpcShm*](../src/engine/ipc/platform/) and `IpcSync*`.
- **Control plane:** load/prepare/setState/release commands go over a socketpair (blocking is fine, it's the message thread). See `RemotePluginConnection` and `IpcChannel*`.
- **Scanning:** the child runs `--scan <format> <file>`, prints the plugin description wrapped in sentinels (`==DUSK_SCAN_BEGIN==`…`==DUSK_SCAN_END==`), the parent parses it. A crash/timeout blacklists the file. See [src/engine/ipc/PluginScanProtocol.h](../src/engine/ipc/PluginScanProtocol.h) and `OutOfProcessPluginScanner` in [src/engine/PluginManager.cpp](../src/engine/PluginManager.cpp).

### Loading a plugin into a channel (lock-free swap)

[src/engine/PluginSlot.cpp](../src/engine/PluginSlot.cpp): the message thread builds and prepares the new plugin off-thread, then atomically swaps a `std::atomic<AudioPluginInstance*>` (or the remote-connection equivalent). The audio thread reads it with `acquire`. The old instance is destroyed **only after** the swap (its destructor isn't RT-safe). Same pattern, audio side reads, message side mutates — see Part 3's memory-ordering note.

Each platform primitive has three implementations (`*_Linux.cpp`, `*_Mac.cpp`, `*_Windows.cpp`) behind a shared header. The round-trip is exercised without a real plugin by [tests/ipc_stub_round_trip.cpp](../tests/ipc_stub_round_trip.cpp) (spawns the child in `--ipc-stub` mode).

---

## Part 7 — The session data model & persistence

### Session.h is the source of truth

[src/session/Session.h](../src/session/Session.h) (~1900 lines) defines all state: 24 `Track`s (each with `ChannelStripParams`, regions, routing), 4 `BusParams`, 4 `AuxLaneParams`, `MasterBusParams`, `MasteringParams`, plus global tempo/time-sig/oversampling and solo/arm counters. Audio params are `std::atomic`. Key region structs: `AudioRegion` (WAV-on-disk: `timelineStart`, `lengthInSamples`, `sourceOffset`, fades, `takeId`) and `MidiRegion` (notes + tagged channel controls, `previousTakes`). An audio track's takes are `Track::takes`.

### Saving is crash-safe

[src/session/SessionSerializer.cpp](../src/session/SessionSerializer.cpp) writes JSON to a temp file, fsyncs, then atomically renames over `session.json`, so a crash mid-save never leaves a half-written session. The loader uses `kFormatVersion` (currently 19) and a `migrateSession()` path that walks an older file forward one version at a time; unknown keys are ignored, and a file newer than `kFormatVersion` is refused outright before anything is written into the live session. Bump the version whenever an older build could accept a newer file and then discard state it has no model for on the next save - v7 exists because v6 builds (up to the released v0.13.2) would have erased built-in insert identities and patches that way. MIDI devices are saved by stable string identifier (not index) so a USB replug still resolves. Autosave and all save/load happen on the message thread only.

Format 11 protects tagged MIDI channel controls and managed SFZ identities from
older builds that would lose or misinterpret them. It retains source, pack,
release, actual archive digest, instrument and relative SFZ entrypoint. Resolve
that identity against installed pack receipts before applying processor state;
an old absolute path inside the processor state cannot override the resolved
path. Missing packs remain offline with their identity intact. Restoring a
session never initiates a repository request or download. The saved MIDI Merge
flag defaults off when an older transport block omits it.

### Edits are undoable actions

Region and marker edits are `dusk::UndoableAction` subclasses ([src/session/RegionEditActions.cpp](../src/session/RegionEditActions.cpp), [MarkerEditActions.cpp](../src/session/MarkerEditActions.cpp)): each captures before/after state so `undo()` restores exactly. Split/paste/trim/move/marker ops all go through `AudioEngine::getUndoManager()`, a `SessionUndoManager` ([src/engine/AudioEngine.h](../src/engine/AudioEngine.h)) built on `dusk::UndoManager` ([src/foundation/UndoManager.h](../src/foundation/UndoManager.h)), which keeps the parts of JUCE's undo behaviour the app relies on.

---

## Part 8 — A debugging playbook

| Symptom | First suspects |
|---|---|
| Audible clicks / dropouts ("xruns") | Something allocating/locking/logging on the audio thread; a `SmoothedValue` not reset in `prepare`; buffer-size mismatch. Run TSan. Re-read the thread rules in Part 3. |
| Intermittent wrong value / flicker | A cross-thread field that should be `atomic` isn't, or wrong memory order. TSan. |
| Configure stops with "Could not fetch Dusk plugins" | No git or network on the first configure. Reconfigure with network access, or pass `-DDUSK_PLUGINS_PATH=/path/to/plugins`. |
| Build fails finding JUCE | Wrong sibling dir / fork vs upstream. Pass `-DJUCE_PATH=…` explicitly; check JuceCompat.h API split. |
| Loading one plugin crashes the app | Expected risk of the in-process default — try the same plugin with `DUSKSTUDIO_USE_OOP_PLUGINS=1` to confirm it's the plugin, then blacklist or sandbox it. If it crashes only in OOP mode, suspect the IPC swap / child lifecycle in `PluginSlot`/`ipc/`; reproduce with the stub test. |
| Plugin scan hangs / a plugin never appears | Scanner timeout/blacklist in `PluginManager.cpp`; check the sentinel parsing in `PluginScanProtocol`. |
| Session won't load / loses data | `SessionSerializer` migration path; a field added to `Session.h` but not (de)serialized. Add a round-trip test. |
| Meter frozen but audio plays | UI timer not running, or reading the wrong meter atom. |
| Crash on quit only | Plugin/IPC teardown order; note the Linux plugin-leak-on-shutdown is intentional — see `PluginSlot::leakInstanceForShutdown()` and its comments. |
| Wayland/X11 window weirdness on Linux | The JUCE-wayland fork commits; `PlatformWindowing_Linux.cpp`. |

General approach: reproduce in a test if at all possible (the suite runs in milliseconds), reach for ASan/TSan early, and when touching the audio path, re-read the thread rules *before* writing the fix, not after.

---

## Part 9 — Conventions you must follow (so future-you can read it)

- **C++17 only.** No `concepts`, `std::format`, or gratuitous `std::ranges`.
- **Naming:** `camelCase` methods/locals/members, `PascalCase` types, `kPascalCase` constants, `SCREAMING_SNAKE` macros only.
- **Headers:** `#pragma once`; include order JUCE → project-local → STL.
- **Comments:** default to none. Comment only a non-obvious *why* (a hidden invariant, a bug workaround). Don't narrate what the code does or reference tasks/PRs.
- **No backward-compat shims / dead code.** When something's gone, delete it.
- **No premature abstraction.** Three similar lines beat a speculative class. (But existing duplication that's already a problem *is* fair game to fix.)
- **Layer rule again:** `dsp/`/`engine/`/`session/` never include `ui/`.
- **Git:** small, reviewable commits at natural feature boundaries; no co-author trailers; never push without intending to; never force-push `main`.
- **Keep the manual in sync:** any user-visible change to `src/{ui,session,dsp,engine}` should be reflected in [MANUAL.md](../MANUAL.md).

---

## Part 9b - Regression run across platforms

GitHub tests Linux and Windows. Every push to a pull request is compiled on both,
and each system's unit tests and window suite run there, split over machines that
work side by side, as do the self-tests, the headless scenarios and the desktop legs
of Linux. The M3 Air does all of that for macOS, when `scripts/regress.sh mac --report`
is started here. What is left for the computers here besides is what GitHub's machines
cannot do: the speed checks,
which need this box's processor, the cases that need the ALSA sequencer or
realtime priority, and those that need a real mouse and keyboard on macOS and
Windows. `scripts/regress.sh` runs them, and can still run a whole platform by
hand. Each platform runs a list of *legs*; every leg prints
one `PASS` / `FAIL` / `WARN` / `SKIP` line, the run ends with a summary table,
and the script exits non-zero if any leg failed. Re-running is safe: no leg
prompts, and each one either recreates its inputs or checks them.

| When | Command | What runs |
|---|---|---|
| before a push | `scripts/regress.sh prepush` | the MSVC hazard check and the tests the changes touch, on this box |
| after a push | `scripts/regress.sh mac --report` | the macOS check on the Air, about 35 minutes; GitHub does everything in "What GitHub runs" below by itself |
| before a tag | `scripts/regress.sh release` | GitHub's checks of HEAD have to be green; then the hands-on runs on the Mac, in the Windows guest and on this box, one after another |

```bash
scripts/regress.sh prepush               # before a push
scripts/regress.sh mac --report          # after a push: the macOS check
scripts/regress.sh hands-on mac          # what GitHub cannot do, one system at a time
scripts/regress.sh hands-on windows
scripts/regress.sh hands-on linux
scripts/regress.sh release               # GitHub green, then the three hands-on runs

scripts/regress.sh                       # linux (the default target)
scripts/regress.sh quick
scripts/regress.sh quick --ctest 'BrickwallLimiter' --gui gui.aux_sources
scripts/regress.sh standard
scripts/regress.sh standard --engine tag:midi --gui gui.split_module_buttons
scripts/regress.sh linux --perf          # plus the engine perf suite and its ratchet
scripts/regress.sh linux --vst3 ~/.vst3/Multi-Q.vst3
scripts/regress.sh linux --scenarios-only
scripts/regress.sh linux --tarball /path/to/dusk-studio-X.Y.Z-Linux-x86_64.tar.xz
scripts/regress.sh linux --release-run 1234567890
scripts/regress.sh mac
scripts/regress.sh mac --gui-scenarios   # the run of --report, without telling GitHub
scripts/regress.sh mac --dmg /path/to/dusk-studio-X.Y.Z-macOS-arm64.dmg
scripts/regress.sh mac --release-run 1234567890
scripts/regress.sh mac --window-activation-only
scripts/regress.sh windows --msi /path/to/dusk-studio-X.Y.Z-Windows-x64.msi
scripts/regress.sh windows --release-run 1234567890
scripts/regress.sh windows --release-run 1234567890 --fixtures-run 2345678901
scripts/regress.sh windows --installed X.Y.Z
scripts/regress.sh all --perf --msi /path/to/installer.msi
scripts/regress.sh all --release-run 1234567890 --fixtures-run 2345678901
scripts/regress.sh windows-source        # build + ctest HEAD in the win11 guest
scripts/regress.sh clean all             # remove what runs left on the Air and in the guest
```

The `win11` guest runs on `nomad`, another computer on the network, so a Windows
leg and a Linux leg can run at the same time. Only the `hands-on` runs still go one
after another. See [Where the guest runs](#where-the-guest-runs) for its setup.

For a guest on this box, set `DUSK_REGRESS_LIBVIRT_URI=qemu:///system`. The two
then never run together: a Linux target stops at once while the guest compiles or
runs a test, and the `release` run waits for that to end before its Linux part. An
idle guest may stay on. The runner asks it over ssh, so one that is on but does not
answer stops a Linux target too.

`quick` and `standard` incrementally build both Linux trees.
With no arguments, `quick` matches changed filenames since the merge base with
`origin/main` (or local edits against HEAD if unavailable), including untracked
files, to Catch2 sources and CTest titles. It adds smoke checks and relevant
runner or release contracts. This is a heuristic. Use explicit selectors to
run just the named checks, especially for UI work and indirect dependencies.
`--ctest` takes a regular expression. `--engine` and `--gui` each take
comma-separated scenario names or tags and run on private displays.
`standard` runs all CTest cases and all headless scenarios by default.
`--engine` narrows that scenario list and `--gui` adds window cases.
`prepush` is `tools/msvc-hazards.py` and then `quick`, and takes the same
selectors.

### What GitHub runs

`linux-build.yml` and `windows-tests.yml` have the same shape.
One job builds the app and another builds and runs the Catch2 suite, side by side.
On Linux the app goes to the jobs after it through the Actions cache and is
deleted from there when the run has passed; it is never offered as a download, because
that build is not free. A failed run keeps it, so that **Re-run failed jobs** finds
it, until GitHub drops it. On Windows it is the artifact `duskstudio-windows-x64`, kept
for three days, which is where `hands-on windows` gets it.

| Job | What it proves |
|---|---|
| Window suite, part *n* of *m* | an even share of the `gui` cases, dealt by the times in `tools/gui-case-times.tsv`. A case that fails, or skips for a reason that is not on the list, runs once more alone; if it passes then, the summary lists it as unsteady, and if not, the check fails. An app that closes badly after its last case fails the part, whatever the second try says. |
| Self-test + scenarios | the audio and the sandbox self-test and every headless scenario. |
| Desktop legs (Linux only) | the native-\* legs, `a11y-probe`, the black-box and file-drop legs and `capture-screenshots` of the table under "Linux" below, each in its private session on Ubuntu 26.04. `scripts/regress/native-legs.sh` runs them there, and a leg that would skip fails. |
| the last job | the name the branch rules ask for. It fails unless every job before it succeeded and `scripts/regress/gui_parts.py check` finds that each case the app lists ran exactly once, and that the skipped ones are those in `tools/gui-case-skips.tsv`, with the reasons given there. |

A case these machines or the Air cannot run is a row in `tools/gui-case-skips.tsv`: the
system, the case and the reason the app prints. A new skip fails the check until
it has its row, and so does a row whose case ran. When the parts drift apart, take
new times from a run's results with `python3 scripts/regress/gui_parts.py times`.
Windows has no LV2 host and no PipeWire, so a case that skips there for want of one
needs no row; `Get-RegressWindowsAbsentReason` in `scripts/regress/windows/lib.ps1`
holds the reasons this covers.
The headless scenarios go through the same script (`--suite engine`) and the same
table, as the systems `linux-engine`, `mac-engine` and `windows-engine`.
`hands-on linux` runs what the two Linux lists skip for the ALSA sequencer or for
realtime priority, and fails when one of those skips here too.

An unsteady case leaves the check green. Two cases that disturb each other look
the same, because the second try runs without the first case, so look into one
that comes back. `scripts/regress.sh release` repeats the unsteady cases of HEAD
as a `WARN`.

### The macOS check

GitHub's own Macs run no checks. In December 2026 it often had none free: a job that
no machine picks up within 15 minutes is cancelled, and so a pull request could wait
for hours without a result. Only `release.yml` still takes one, for the disk image.

```bash
TMPDIR="$HOME/dusk-scratch/tmp" scripts/regress.sh mac --report
```

runs the source leg under "macOS" below with everything in it, and sends the result to
GitHub as a commit status named `Build + tests (clang Release, macOS arm64)`, which is
the check the branch rules ask for. The status goes yellow when the run starts, red when
a leg fails or is skipped, or when the run is stopped, and green when every leg passed. A
case may only skip for the reason `tools/gui-case-skips.tsv` lists for the Mac.

- The commit must be on GitHub and the working tree clean. The runner reads the
  dependency pins from that commit and sends the same commit to the Air.
- A successful run saves its commit, run ID, retry counts and full warnings under
  `${XDG_CACHE_HOME:-~/.cache}/dusk-regress/mac-passed.d/<tree>`. GitHub shows
  the counts for both suites combined. Run the release check on that workstation.
  It checks the run ID and counts against this record for the exact tree and
  prints any warnings. If the record is missing, run `--report` again.
- Run `--report` again on `main` after a squash merge. The runner reuses a pass
  only for identical files and checks the current Mac status of both commits
  first. Even a resend needs the Air free for preflight. It takes no desktop
  time. A newer failure requires another run. If GitHub failed to accept the
  result, repeat `--report` on the tested commit to resend it.
- The run needs the Air's desktop for about 25 minutes, so nobody can use the Air
  meanwhile. Its own screen shows how far it is.
- It runs whatever code the commit has, on a machine of the maintainer's. Read a pull
  request from anybody else before you start it.
- There is no self-hosted runner on the Air, and none may be added for pull requests: the
  repository is public, and anybody could then run code there.

### Hands-on runs

| Run | What it proves |
|---|---|
| `hands-on linux` | `perf-suite`, `console-budget` and `bb-idle-wakeups` (see "Linux" below), and the cases that need the ALSA sequencer or realtime priority, which GitHub's machines do not have. `--release-checks` adds the pre-tag legs. |
| `hands-on mac` | HEAD's app built on the Air, then every real-input case there, with the pointer and keyboard Screen Sharing gives. |
| `hands-on windows` | the same cases in the `win11` guest, with the mouse and keyboard QEMU gives it, on the app GitHub built from HEAD. The guest compiles nothing. `--run <id>` names another `windows-tests.yml` run. |

A real-input case waits for a press, a wheel turn or a key from outside the app
and checks what it did; the app prints `[real-input]` lines saying what it wants and
`scripts/regress/real_input_host.py` answers them. The cases run eight to an app
start. One that fails runs once more in an app of its own, and is reported as
unsteady when it then passes. Both runs need the system logged in to its desktop,
and nobody using it meanwhile. The Mac run unlocks the screen if needed.
The permission helper described below handles Dusk Studio's microphone and
removable-volume requests. The runner prints the local path to its action log.

While a `mac` or `hands-on mac` run is going, the Air's own screen shows it: the
step, how far it is, what failed and whether the Mac is free to use. The board
(`scripts/regress/mac/status-board.js`) lies on the desktop behind every window
and takes no mouse or keyboard input, so watch it on the Air or through Screen
Sharing without clicking. It keeps the result up for an hour.

The board calls the Mac free once no run holds a checkout there and no disk image
test is going, which is a few seconds after the result. **Lost contact** means that it
no longer hears from the run, which may still be going. Only `hands-on mac`, `--report` and
`--gui-scenarios` unlock the screen and keep it on. A plain `mac` run leaves a locked
screen locked and says that the board is hidden. After a change to the board, run
`node tests/mac_status_board.js` (the runner's contract test runs it too where `node`
is installed) and look at the board on the Air.

The Mac source leg can use a dedicated validation tree in place of the node's
`src/dusk-studio` and `src/DAF`: a checkout marked with
`git config dusk.validationWorktree true`, a clean DAF checkout at `DAF_REV`
and a configure helper of its own. The names below are examples; the node
keeps no such tree between releases.

```bash
mkdir -p "$HOME/dusk-scratch/tmp"
DUSK_REGRESS_MAC_REPO=dusk-validation \
DUSK_REGRESS_MAC_DAF=dusk-validation-deps/DAF \
DUSK_REGRESS_MAC_CONFIGURE=dusk-validation-configure.sh \
DUSK_REGRESS_MAC_BUILD_DIR=build-validation \
DUSK_REGRESS_MAC_TEST_BUILD_DIR=build-validation-tests \
TMPDIR="$HOME/dusk-scratch/tmp" scripts/regress.sh mac
```

On the Linux dev box, every regress run uses the one folder
`TMPDIR="$HOME/dusk-scratch/tmp"`: nothing new
goes in `/var/tmp`, which fills up, and `/tmp` is a 4 GB tmpfs. Each run makes
its own folders inside it. A desktop or capture leg that fails keeps its folder,
and `hands-on linux` removes those once they are over a week old, looking in
`$TMPDIR` alone; a fresh `TMPDIR` per run would leave them there for good. The length of `TMPDIR` does not
matter: the runtime dirs the legs hand the app, the only paths a socket limit
applies to, are made apart from it (see "Scenario legs" below). It has to be a
real path, though: with a symlink anywhere in it the SFZ scenarios refuse their
ownership directory, and `bb-gnome-file-drop`, `bb-x11-drop-input` and the GNOME
`window-activation` cases fail.

Source, DAF and helper paths are absolute or relative to the remote home;
build paths are absolute or relative to the selected source. Explicit source
selection requires `git config dusk.validationWorktree true`, clean source and
DAF trees, the DAF checkout at this checkout's `DAF_REV`, and an explicit
configure helper. These checks run before transferring HEAD. The dedicated DAF
checkout is verified without moving it. The helper receives the absolute build directory as its
first argument, followed by CMake options including the selected DAF path and
removal of `DUSK_PLUGINS_PATH`. It must configure the selected source with the
node's toolchain flags; the runner also exports its absolute path as
`REGRESS_SOURCE`. Donor checks still require the fetched `DONOR_REV` checkout.

For foreground source validation on macOS, run
`scripts/regress/mac/allow-prompts.js` through `/usr/bin/osascript -l JavaScript`
in the logged-in user's SSH session. Start it alongside the app, passing the
validation runner's PID file, the absolute path to its
`DuskStudio.app/Contents/MacOS/DuskStudio` binary, and a lifetime in seconds
(default 600, maximum 3600). The helper verifies the PID, executable and bundle
identity before selecting **Allow** in Dusk Studio microphone or removable-volume
dialogs. Each action is logged as JSON, and the helper exits when that app exits.
Use this only with the maintainer's permission to grant those requests.
`--check-access` checks the required Accessibility and System Events access
without clicking. Run `node tests/mac_permission_prompts.js` when changing its
dialog matching or process ownership checks.

`all` routes each option to the platform that owns it, so one command line can
carry Linux, macOS and Windows options at once. An option no platform claims is
a usage error rather than a silently ignored word. `--release-run` goes to all
three: `all --release-run <id>` tests the Linux tarball, the macOS disk image
and the Windows MSI of the same `release.yml` run, which is the release
gate. A platform given a local package on the same line (`--tarball`, `--dmg`,
`--msi`) tests that one, and the release run goes to the others.
`--no-scenarios` goes to Linux and Windows; `--fixtures-run` to Windows.
`all` runs the Windows package leg, never the source one.
`DUSK_REGRESS_DRY_RUN=1` prints what each platform would get and stops.

Every `--release-run <id>` first asks GitHub for that run's status and
conclusion and stops, before anything is downloaded, unless the run has
completed with `success`: a run still going, failed or cancelled can hold a
partial or stale artifact. Every runner exports `GH_PAGER=cat`
(`scripts/regress/common.sh`), so no `gh` call can open a pager and stall a run.

Each platform prints its own table as it finishes, and `all` ends with one
table of every platform's legs, named `<platform>/<leg>`. A platform whose
runner exits non-zero without a failed leg (a usage error, a missing tool) gets
a `<platform>/runner` row, so it cannot drop out of the table unseen.

### What a run leaves on the hosts

Everything a run writes on the Air or in the guest lands in a folder that run
owns, and the run removes it when it ends, pass or fail, once the logs and crash
reports it holds are on this box; on a failure the copy here is the evidence.
What stays on purpose is named in each platform's last rows: the warm trees, with
their size and the host's free space, in `footprint`, and on Windows anything
else under `left in the guest:` in the trailer. Trees stay warm through a wave of
runs and are cleaned at its end (below).

| Host | What a run writes | Removed by | What stays |
|---|---|---|---|
| Air, source leg | `~/.cache/dusk-regress/regress-<8 hex>-<pid>/`: a pid file while a leg runs, and `t/`, the `TMPDIR` of every leg; the checkout's claim, `~/.cache/dusk-regress/source-claim-<checksum>`; the `regress-<sha>` branch it pushes | the run's `footprint` leg, or its exit, Ctrl-C included once the cancel is acknowledged; the branch when the node goes back to its previous branch | the node's own `build/` and `build-tests/`, DAF moved to `DAF_REV`, and the status board's folder `~/.cache/dusk-regress/board/` |
| Air, package leg | `~/dusk-regress-pkg/<timestamp>/` (marker `.dusk-regress-run`), each launch's `TMPDIR` inside it; a `regress-pkg-<sha>` branch for a moment | the `footprint` leg, and the run's exit, Ctrl-C included | `/Applications/DuskStudio.app` and the fixture worktree `~/src/dusk-studio-regress` with its `build-tests/` |
| Guest, source leg | `<tree>\regress\` with `head.bundle`, and `<tree>\tmp\`, the `TEMP` and `TMP` of every step | the `footprint` leg removes the bundle and `tmp`; after Ctrl-C the next preflight does | the tree, `C:\Users\marc\dusk-audit-win` (marker `.dusk-regress-tree`), with the commit it last built in `stamps\built-commit` |
| Guest, package leg | `%LOCALAPPDATA%\dusk-regress-<timestamp>\` (marker `.dusk-regress-run`), each launch's `TEMP` and the app's log and crash reports inside it | `run-cleanup`, which first sends the folder's logs, phase 4's logs and every launch's app log and `crash-*.txt` here (`posts/guest-*`); a folder whose evidence it could not read or send (a refused read, a failed post, or more than 64 MB) is kept, named under `left in the guest:`, and fails the leg. A folder that still holds Notepad's saved session, which phase 4 did not put back, is kept the same way. A later run names an earlier run's folder under `left in the guest:` and leaves it; a clean removes it only after any saved Notepad session has been restored and its backup removed | the installed package (uninstalling needs a UAC prompt), and the `temp_*` and `dusk-*` entries that appeared in the account's `TEMP` while phase 4 ran |

Phase 4 starts the app from Explorer, and Explorer hands it the account's own
`TEMP`, so whatever temp folders the app leaves land there: a launch that is
killed leaves JUCE's LV2 `temp_<hex>` folder and its `temp_<hex>.dusk-owner`
record until the next launch removes both (#1023). The
account is shared with other work, which makes JUCE's `temp_<hex>` names too, so
nothing there is removed: phase 4 counts what appeared while it ran, its row is a
`WARN` saying so, and the trailer lists the count. Lending `TEMP` through
`HKCU\Environment` the way phase 4 lends the config folder is not done either:
every process started in that window, not only the app, would write into the run
folder.

A run on the Air keeps `TMPDIR` in its own folder only while that path is 62
characters or shorter: the single-instance tests bind a socket 41 characters
below it, and macOS takes 103. A longer one (an unusual `HOME`) leaves the node's
own `TMPDIR` in place, and the preflight says which one the tests write to.

The last run of a wave ends with `scripts/regress.sh clean all`, or is run with
`--clean` (on `all`, `mac`, `windows` and `windows-source`), which
runs the same clean for every host the run used once it has ended, pass or fail.
Ctrl-C or a TERM stops the run without a clean; `all` does not go on to the platforms after the one it
stopped in. The next Windows source run recreates the tree and reuses matching
compiler outputs from the 2 GB sccache under `%LOCALAPPDATA%\DuskStudio\regress`.
The Air keeps its build trees. A clean removes what the runner owns and nothing else, and never signals a
process:

- On the Air, the run folders under `~/.cache/dusk-regress/regress-*` whose
  process group is gone, the source claims (`source-claim-*`) whose run folder
  is gone and whose reporting window has ended, the claim lock when no run
  holds it, the `regress-<sha>` and
  `regress-pkg-<sha>` branches no
  worktree has checked out, and the package run folders under
  `~/dusk-regress-pkg` (a `.dusk-regress-run` marker or a `<date>-<time>` name).
  A pid in those folders may be weeks old and someone else's process by now, so
  a slot whose process group is alive (its leader still running that run, or
  gone while what it started runs on), and a package folder whose `caffeinate`
  or a pid it listed is alive or whose disk image is still mounted, is left
  alone and named. A branch some worktree still has checked out is a `WARN`
  naming the worktree: check out the branch you want there and clean again. The
  node's build trees, the fixture worktree, other files in `~/.cache/dusk-regress`
  and every other branch stay.
- In the guest, the source tree, only with its `.dusk-regress-tree` marker and
  only when no process has it on its command line, and the package run folders,
  only with their `.dusk-regress-run` marker, only while no Dusk Studio runs,
  and not one that still holds Notepad's saved session, which phase 4 drops
  only once it has put it back. It clears the
  `DUSKSTUDIO_*` variables a dead phase 4 left in the user environment. A folder
  is emptied entry by entry with `rd`, which removes a junction rather than what
  it points at, and its marker goes last (and is put back if the emptied folder
  itself will not go, as when a process has it as its current directory), so a
  removal that stops part way leaves a folder the next clean takes again; a root that is itself a link is refused.
  Unmarked `dusk-regress-*` folders are a `WARN`; the account's `TEMP` entries
  and the installed package are listed and left alone; vcpkg, JUCE and the SDKs
  outside the tree are never touched.

A tree an older runner made has no marker. The first `windows-source` run that
finds one adopts it, writing the marker, when it holds `stamps\` and
`regress\env.cmd`, which only the runner makes; a non-empty folder without them
fails the preflight instead of being built in. `clean` itself never adopts, so
it refuses an unmarked tree. The preflight also marks the tree root
not-content-indexed, to keep Windows Search out of it.

Each clean takes its host's lock exclusively, one host at a time, and every run
that uses the host holds the same lock shared until it exits: a clean refuses a
host a run on this box is using, and a run started during a clean waits for it.
The lock lives in `/run/user/<uid>/dusk-regress/` (in `/tmp/dusk-regress-<uid>/`
on a box without it) whatever the calling shell's environment, so a clean from
cron or `env -i` finds the same lock as the run; only `DUSK_REGRESS_LOCK_DIR`
moves it. A run from a checkout that predates the lock does not take it, so do
not clean while one is going.

Every leg checks the free space on its host against a floor before it builds,
and stops with how much is free and how much it wants: in `vm-preflight` and
`mac-preflight` for the source legs, in `mac-preflight` for the Air's package
leg, and in `console-probe` for the guest's package leg. The guest's source
preflight first removes `tmp\` and the last run's bundle, then measures.

| Run | Floor | Override |
|---|---|---|
| Guest source, cold (no `src\build-tests\CMakeCache.txt`) | 11 GB | `DUSK_REGRESS_WIN_FREE_COLD_GB` |
| Guest source, warm | 6 GB | `DUSK_REGRESS_WIN_FREE_WARM_GB` |
| Guest package | 6 GB | `DUSK_REGRESS_WIN_FREE_PACKAGE_GB` |
| Air source, cold (either build tree without a cache) | 11 GB | `DUSK_REGRESS_MAC_FREE_COLD_GB` |
| Air source, warm | 7 GB | `DUSK_REGRESS_MAC_FREE_WARM_GB` |
| Air package | 7 GB | `DUSK_REGRESS_MAC_FREE_PACKAGE_GB` |

The floors come from one table in `scripts/regress/common.sh`. A cold floor is
twice a freshly built tree, so the build's intermediate files and the tests'
output fit beside it, plus 5 GB the operating system keeps for itself; a warm
floor is what one warm run adds to its tree, plus the same 5 GB. The guest's
numbers come from a source tree built cold on 2026-11-16: 2.85 GB in all
(`src` 2.2 GB, of it `build-tests` 1.9 GB; `v` 0.4 GB; `deps` 0.2 GB), with 6 MB
in `tmp\` after a full ctest, rounded up to 3 GB and 1 GB. The Air's build trees
measured 2.2 GB together. To re-derive them, read the tree's size off the
`footprint` row of the first run after a clean, and a warm run's addition off the
sizes the `footprint` leg reports removing (the bundle and `tmp\` in the guest,
the run folder on the Air), then change the numbers in that table.

Layout: `scripts/regress.sh` only dispatches and routes options. The work is in
`scripts/regress/{linux,mac,windows,windows-source,windows-hands-on}.sh` (and `mac-package.sh`,
which `mac.sh` hands a package run to, with the window-activation cases in
`mac-window-activation.sh`) over the shared leg bookkeeping in
`scripts/regress/common.sh`, the private-display plumbing in
`scripts/regress/xvfb.sh`, the scenario legs in
`scripts/regress/scenarios.sh`, the legs with a desktop session of their own in
`scripts/regress/native-legs.sh`, the window suite's parts in
`scripts/regress/gui_parts.py`, the real mouse and keyboard on macOS and Windows
in `scripts/regress/real_input_host.py`, the check of GitHub's results in
`scripts/regress/github-checks.sh`, the idle wake-up leg in
`scripts/regress/idle-wakeups.sh`, the perf leg in
`scripts/regress/perf-ratchet.sh` and the RTSan legs in
`scripts/regress/rtsan.sh`, plus the guest-side helpers in
`scripts/regress/windows/` (the source leg's in `scripts/regress/windows/source/`)
and the Screen Sharing helper in `scripts/regress/mac/`.

### Linux

Prerequisites: `build/` and `build-tests/` already configured, `Xvfb`, GNU
`timeout` and `flock`. `capture-screenshots` also needs ImageMagick and
PipeWire.

| Leg | What it proves |
|---|---|
| `configure-check` | both build dirs build the donor from `DONOR_REV`: no `DUSK_PLUGINS_PATH` override, and `_deps/dusk-plugins` checked out at that commit. Any other donor changes the DSP under test, and the failure then reads as a Dusk Studio regression. Both also build AccessKit (`DUSKSTUDIO_WITH_ACCESSKIT=ON` in the cache), as every CI tree does. A mismatch aborts the run before anything is built. |
| `build-app` / `build-tests` | both targets compile at `-j6`. |
| `ctest` | the Catch2 suite in `build-tests/`, `--parallel` at the build's job count; the `[ipc]` and `[alsa]` cases still run one at a time. |
| `ctest-runner-limits` | the same suite again with `ulimit -r 0` and `ulimit -l 64`, the hosted Ubuntu runners' realtime-priority and memlock limits. A test that needs either and does not skip cleanly without it (an all-skipped Catch2 run exits 4 unless its tag is discovered with `--allow-running-no-tests`) fails here instead of in CI. |
| `juce-gate` | `tools/juce-gate.sh`: no file gained JUCE and no listed file gained occurrences. |
| `selftest-xvfb` | `scripts/run-selftest-xvfb.sh` - the headless audio self-test on a private X display, with `DUSKSTUDIO_CLAP_STATE_FIXTURE` pointing at the multi-bus CLAP fixture when `build-tests/` has it, so the clone-track leg runs instead of skipping. |
| `ipc-selftest` | `DUSKSTUDIO_RUN_IPC_SELFTEST=1`: the shm + futex round-trip against the `dusk-studio-plugin-host` stub. |
| `ipc-host-test` | `DUSKSTUDIO_IPC_HOST_TEST=<plugin>`: a real plugin loaded out-of-process, 1000 stereo blocks, signal asserted modified. Uses `--vst3`, else the first `~/.vst3/*.vst3`; `SKIP` when there is none. |
| `perf-suite` | `DUSKSTUDIO_RUN_PERF_TEST=1` across the (rate, buffer, load) matrix, three runs, each row's lowest median held to `tools/perf-ratchet.tsv`. Fails on a row more than 10% and more than 5 us over its recorded value that stays there through up to two more runs, or on one the ratchet does not list. On a host other than the one the ratchet names, the suite runs once and the leg is `SKIP`. Off unless `--perf`; not in CI. See "The perf ratchet" below. |
| `console-budget` | `scripts/regress/console-budget.sh`: `gui.native_console_bench` on a 5200 x 1400 private Xvfb and the private null PipeWire graph, two launches, every track playing a tone whose level keeps moving. Each state, the full console at 5120 x 1200, one bank of eight at 1920 x 1200 and the full console with a fader dragged, is held to `tools/console-budget.tsv`, its lowest figure over the runs. Fails on a state over its ceiling, one the budget does not list, or one a run left out. Off unless `--perf`; not in CI. See "The console budget" below. |
| `rtsan-build`, `rtsan-selftest`, `rtsan-scenarios` | the app built with Clang's RealtimeSanitizer in `build-rtsan/`, then the self-test and `DUSKSTUDIO_RUN_SCENARIOS=all` on it, on the private null PipeWire graph when it starts. Each run leg passes as its plain twin does and adds a failing `rtsan-selftest:reports` or `rtsan-scenarios:reports` row, with the reports printed, when RTSan reported anything `tools/rtsan-suppressions.txt` does not hide. Off unless `--rtsan`; source mode only. See "The RTSan legs" below. |
| `scenario-fixtures` | every logical fixture the scenarios name resolves under `DUSKSTUDIO_FIXTURE_DIR`; `SKIP` naming the ones that do not. |
| `scenarios-headless` | `DUSKSTUDIO_RUN_SCENARIOS=all`: the in-app scenario suite. Passes only on exit 0, no `[FAIL]` line, and the terminal `=== scenarios: ` summary - a crash after the last case must not pass on a lucky exit code. Skipped cases go into the leg's note. |
| `bb-handoff`, `bb-crash-relaunch`, `bb-no-runtime-dir`, `bb-damaged-recent`, `bb-clean-quit`, `bb-window-close`, `bb-quit-twice`, `bb-quit-during-mixdown`, `bb-quit-save-rate`, `bb-oop-child-kill`, `bb-oop-quit-during-load` | the black-box legs: real app processes spawned, killed and read back through their stderr. See "Scenario legs" below. |
| `bb-pipewire-clock` | the `pipewire-clock` scenarios against the private null graph, forcing its clock through `pw-metadata`: `device.pipewire_longer_cycle_keeps_playing` forces a quantum four times the opened block under a playing tone and passes when the engine keeps rendering and sounding, then takes the new quantum once the transport stops; `device.pipewire_longer_cycle_keeps_recording` records a 440 Hz tone from a separate capture source on the graph through the same change and passes when the take read back has continuous phase and the engine keeps its block size until Stop; `device.pipewire_rate_change_follows` forces another rate mid-play and passes when the engine follows it at once with the transport stopped and the alert raised, then renders at it; `device.pipewire_open_adopts_graph_rate` opens on a graph already forced to 44.1 kHz and passes when the device and the engine run at it. `device.pipewire_longer_cycle_keeps_mastering` holds mastering playback through a quantum change and adopts it after Stop; `device.pipewire_deferred_rate_change_follows` verifies that a rate change deferred during suspended processing is retried when processing resumes. `device.pipewire_restart_reports_adopted_rate` changes the rate during a quantum restart and checks the alert against the adopted rate. The leg reaps its app before putting the graph's clock back. The cases refuse any graph without the `owned-null-graph` marker `null_audio_start` writes, so they never touch the machine's own graph. `SKIP` without the private graph or `pw-metadata`. |
| `bb-pipewire-loss` | `device.pipewire_server_loss_commits` against a private null graph of its own: when the case has a take running and says so through a file, the leg stops the server. Passes when the engine closes the device, stops once and keeps the take with every captured block. `SKIP` without the private graph. |
| `bb-file-sync-faults` | a library preloaded into the app (`scripts/regress/file_sync_fault.c`, built with gcc) lets `fsync` fail for the files a case names. `region.renders_refuse_a_file_that_fails_to_sync` passes when Join and Reverse refuse such a render, and `gui.dp_stereo_finalization_failure` when the DP-24/32 import reports the pair it could not combine and imports the rest. Linux only; `SKIP` without gcc. |
| `bb-gnome-file-drop` | real file drags from a GTK app onto the tape strip in a private headless GNOME session, through Mutter's XWayland relay as on a GNOME desktop: a WAV, a MIDI file and three WAVs at once, each imported through its picker and read back from the autosave. Linux only; `SKIP` without Mutter, XWayland, `dbus-run-session`, xdotool, ImageMagick's `import`, `fusermount3`, or python3 with GTK 4, NumPy and Pillow. See "Scenario legs" below. |
| `window-activation:launch`, `:covered`, `:minimized`, `:handoff` | the Linux cases of [tests/window_activation_smoke_test.md](../tests/window_activation_smoke_test.md), in a private headless GNOME session as `bb-gnome-file-drop` runs: the app started, then three second launches handing it a session, with a GTK window maximized in front of it, with its window minimized, and over an unsaved edit, where the save prompt must hold the session back until Don't Save. Each passes when Mutter's active window and the X input focus are the app's one window, shown, and the GTK window lost the keyboard and no longer gets the pointer at the app window's centre. Linux only; `SKIP` without Mutter, XWayland, `dbus-run-session`, xdotool, xprop, ImageMagick's `import`, `fusermount3`, or python3 with GTK 4, NumPy and Pillow. A case with no result line fails with the reason the run gave, and a run whose cases all pass but whose session does not end cleanly adds a failed `window-activation:session` row. See "Scenario legs" below. |
| `bb-x11-drop-input` | XDND drags and a late pointer device against the app on a private bare Xvfb: a drop whose source sends XdndLeave before it answers for the data, a source that never answers, a uri-list holding a comment, a web link and two local WAVs, a link-only drag, and a click from a pointer added after launch, judged from the autosave. Linux only; `SKIP` without Xvfb, xdotool, ImageMagick's `import`, gcc with the libX11, libXi and libXtst headers, or python3 with NumPy and Pillow. See "Scenario legs" below. |
| `bb-idle-wakeups` | how many times a second each thread of an idle app wakes up, against the ceilings in `tools/idle-wakeup-budget.tsv`: the minimal session on a private Xvfb and the private null PipeWire graph, transport stopped, each thread's voluntary context switches read from `/proc` twice, 10 seconds apart. Fails on a thread name the budget does not list or one over its ceiling. Source mode only, after the scenario legs; `SKIP` without the private null graph. See "Scenario legs" below. |
| `scenarios-gui` | `DUSKSTUDIO_RUN_SCENARIOS=gui:<cases>` runs the scenarios that need a window across several app instances, each in its own sandbox on its own Xvfb display (half the cores, at most two). `DUSK_REGRESS_GUI_SHARDS=N` overrides the count and `1` runs everything in one instance. When sharding, cases tagged `renderer-budget` run together after the other app instances exit so software rendering can sustain the frame rate under test. The other cases are dealt longest first by the times from `~/.cache/dusk-regress/gui-case-ms.tsv`. The leg passes only if every instance reaches its summary and every case dealt out reports. Enabled by default for package runs; a source run needs `--gui-scenarios`. |
| `native-mastering-lists` | `scripts/regress/native-mastering-lists.sh`: every MASTERING list picked from with the compositor's own pointer, in a private headless GNOME session driven through Mutter's RemoteDesktop, once with the app on native Wayland and once on X11 through Xwayland. `gui.mastering_real_list_picks` names each click and checks it took: a multiband preset, a limiter Mode, after which Space plays the mix, a Phase display, a loudness Target and an Export master preset, after which the master is written and **Close** pressed in the progress dialog, up over the modules, a panel list closed by a press on the page, by a press on another panel and, under X11, by a GTK window taking the keyboard (the headless Mutter gives that window no keyboard over a native Wayland client), the Target menu closed by a second press on its picker and by a press on a module dimmed under it, and under X11, where a window out of full screen still says where it is, a compact module picked at a spot over a module, before and after the window is widened under the menu. The scenario suite's own clicks go straight into a panel's widget and never meet the window system, which is what this leg is for. Linux source runs with GUI scenarios; `SKIP` without the shared Wayland embedding APIs, Mutter, XWayland, `dbus-run-session`, or python3 with GTK 4; a failed run keeps its `duskstudio-native-mastering-lists.*` folder. |
| `native-context-menu` | `scripts/regress/native-context-menu.sh`: the track name menu opened with the compositor's own right button, its Color submenu opened and picked from, the menu closed with Escape, walked with Up, Return and Down to a second colour, and closed with a press outside it, then Tape Echo 2's editor in the first aux lane at full brightness under the **Settings** menu, the menu closed with a press on the editor that the editor holds back, and a later press that reaches it, after which Space starts the transport, in a private headless GNOME session driven through Mutter's RemoteDesktop, once with the app on native Wayland and once on X11 through Xwayland. `gui.context_menu_real_picks` and `gui.aux_builtin_editor_real_menu_press` name each press and key and check it took. Under X11 the keys reach whichever of the menu and the window behind it holds the keyboard; the scenario suite's own input goes straight into the menu's widget and does not meet that. Linux source runs with GUI scenarios; `SKIP` as for `native-mastering-lists`; a failed run keeps its `duskstudio-native-context-menu.*` folder. |
| `native-alerts` | `scripts/regress/native-alerts.sh`: a confirm answered with a press on **Apply** and another with Escape, a decision that a press beside it and Return leave up and a press on **Save** answers, and a text prompt typed into over its selected text, with Space, then pasted into with Ctrl+V from what `wl-copy` put on the session's clipboard and accepted with Return, and one more cancelled with Escape after a press in its field, then a marker on the timeline renamed in the prompt its right-click menu opens, then the Startup dialog's Down, Up, Return and Escape after a press beside it, on X11 also after another window took the keyboard and gave it back, all with the compositor's own pointer and keyboard, in a private headless GNOME session driven through Mutter's RemoteDesktop, once with the app on native Wayland and once on X11 through Xwayland. `gui.alert_real_picks`, `gui.marker_real_rename` and `gui.startup_real_keys` name each press and key and check it took; `scripts/regress/native_real_input.py` is the driver both this leg and `native-context-menu` use. Linux source runs with GUI scenarios; `SKIP` as for `native-mastering-lists`, and when `wl-copy` is missing; a failed run keeps its `duskstudio-native-alerts.*` folder. |
| `native-console-editors` | `scripts/regress/native-console-editors.sh`: a built-in unit's editor opened by a press on the native console's insert slot, the console staying up and dimmed under it, that editor closed with Escape, the master tape's opened by a press on TAPE, Space starting and stopping the transport under it and Escape closing it, and the unit's editor opened again and closed by a press on the console beside it, then track 1's first AUX send dragged to the top of its travel inside one automation touch and switched pre-fader by a right-click and a pick from its menu, then a strip renamed by a double-click on its name, typing and Return, then bus 2's fader dragged to the top of its travel inside one touch, the bus coloured by a right-click on its name and a pick from the menu, and the bus EQ panel opened from the strip's EQ header, its HF knob dragged up and the panel closed by a press on the console, then track 1's name opened from the strip menu's Rename track... and bus 2's name opened by a screen reader's press, each typed into and cancelled with Escape, then typed into and committed with Return, then the master fader dragged to the top of its travel inside one touch, READ picked from the master's automation menu, and AMERICAN pressed under the TAPE header to pick the American deck, then, in a window too narrow for a page of full-face strips, the console scrolled to its master by a drag on its scroll bar and back by the wheel, then the three `gui.console_real_input_*` cases of the `native-console-input` row, then -12 typed into THRESHOLD of track 1's compressor editor after a double-click on its DIGITAL knob, with Space starting the transport from the editor and stopping it again after a press on the face beside its controls, and starting it once more when Escape has closed the editor, all with the compositor's own pointer and keyboard, in a private headless GNOME session driven through Mutter's RemoteDesktop, once with the app on native Wayland and once on X11 through Xwayland. `gui.native_console_editor_real_input`, `gui.native_console_sends_real_input`, `gui.native_console_rename_real_input`, `gui.native_console_bus_real_input`, `gui.native_console_rename_keys_real_input`, `gui.native_console_master_real_input`, `gui.native_console_scroll_real_input`, `gui.console_real_input_strip`, `gui.console_real_input_record`, `gui.console_real_input_menus` and `gui.comp_editor_keys_real_input` name each input and check it took; `scripts/regress/native_real_input.py` drives it, passing the `NAME=VALUE` arguments before the case into the app's environment. Case names after the binary run just those. Linux source runs with GUI scenarios; `SKIP` as for `native-mastering-lists`; a failed run keeps its `duskstudio-native-console-editors.*` folder. |
| `native-console-input` | `scripts/regress/native-console-input.sh`: the eleven cases of the `native-console-editors` row and `gui.comp_editor_sidechain_real_input` on a private Xvfb with no Wayland compositor and no `WAYLAND_DISPLAY`, from an empty environment with a private HOME, XDG directories and runtime dir and the private null PipeWire graph, the machine that has only X11. Every press, drag, wheel turn and key goes through the X server's XTest extension: `scripts/regress/x11_real_input.c`, built at the start of the run, makes them as `scripts/regress/native_real_input.py xtest` asks. `gui.console_real_input_strip` clicks track 1's G-Type button (the bypassed EQ stays bypassed), its HP switch (the EQ engages and the cutoff stays), its LP switch and its LF shelf/bell switch, drags its HF gain knob up, double-clicks it back to 0, drags it again with Shift held for a finer step, Alt-clicks it back to 0 and turns it with the wheel, drags the fader past the top of its travel, types -6 and then -INF into the fader readout with Return, and clicks M, S and the bus 1 and 3 assigns and bus 1 again; `gui.console_real_input_record`, on RECORDING in a 1280 x 860 window with the timeline shown, clicks IN, ARM and PRINT, opens the I/O button's input settings and closes them with Escape, clicks the compact EQ pill's lamp (the EQ engages, no editor) and its label (the channel EQ opens) and closes the EQ with a press on the console beside it, presses track 1's name and pages the console with 2 and 1 and moves the focus ring with Right and Left, and closes an alert raised over the console, which steps aside under it, with a press on its OK; `gui.console_real_input_menus` picks Cyan, Clone to track... > 2 (undone straight after) and Fader group... > Group 2 from track 1's strip menu and MIDI Learn (this track)... from M's menu. `gui.comp_editor_sidechain_real_input` opens track 1's compressor editor, clicks its SIDECHAIN button, presses it again with the menu open and lets go most of a second later, which closes the menu for good, clicks it once more and picks Track 2 from the menu that opens over the editor, clicks the button again and picks None, and checks that the button's caption and the strip's SC badge follow each pick. The alert is the one input those cases raise themselves. Case names after the binary run just those. Linux source runs with GUI scenarios; `SKIP` without Xvfb, gcc or the libXtst headers, or with no PipeWire socket, and in package mode; a failed run keeps its `duskstudio-native-console-input.*` folder. |
| `native-dialogs` | `scripts/regress/native-dialogs.sh`: a track's input settings opened with a press on its **I/O** button; **Stereo** picked from the **Mode** list and **None** from the **Input R** list with presses; Tab, Return, Down and Return picking **MIDI** from the keyboard, with the activity lamp then shown; a press on the dialog's title closing the open **Channel** list and leaving the dialog up; and Escape closing it; then a strip's hardware insert panel, with its sliders dragged, an output pair and an input picked from their lists, **Mono**, **Ping**, **Done**, **Stereo** and **Cancel** pressed and Escape closing it, and the inline panel in aux lane 1 picking an output pair; then a track's freeze panel, with **Cancel** and **Close** pressed, a press outside leaving it up, Tab and Space pressing **Close** after a freeze, and Tab and Return cancelling one before Escape closes it; then aux lane 1's return strip, with M pressed on and off, five Tabs ringing the return fader and Up raising it, **Read** and **Off** picked from its automation list, the return fader dragged up and double-clicked back to 0 dB, the name double-clicked, typed over and kept with Return, and the **Output** list opened and closed with Escape; then the plug-in picker, a stand-in list scrolled down by three wheel notches and closed with Escape, the picker opened from an empty insert through the insert chooser's **Plugin** button, **Group: Maker** pressed, `utility` typed into the filter, leaving the transport and the loop as they were, and the **Utility** row pressed, which loads the unit with its editor up, and the picker opened again and closed with Escape, then with a press outside it and then with **Close**, all with the compositor's own pointer and keyboard, in a private headless GNOME session driven through Mutter's RemoteDesktop, once with the app on native Wayland and once on X11 through Xwayland. The input settings are then picked from once more on X11 with every panel held to one frame per 150 ms: a press on a panel that also reached the window around it would land there after the list had gone, and close the dialog. `gui.dialog_real_picks`, `gui.hardware_insert_real_picks`, `gui.freeze_real_picks`, `gui.aux_return_real_input` and `gui.plugin_picker_real_picks` name each press, key and wheel turn and check it took; the driver is `scripts/regress/native_real_input.py`. Linux source runs with GUI scenarios; `SKIP` as for `native-mastering-lists`; a failed run keeps its `duskstudio-native-dialogs.*` folder. |
| `a11y-probe` | `scripts/regress/a11y-probe.sh`: the accessibility fixture and the native console read and driven through AT-SPI with Python GObject introspection, as a screen reader reaches the app, in a private headless GNOME session with its own accessibility bus, once with the app on native Wayland and once on X11 through Xwayland. `gui.a11y_fixture` opens a native panel whose tree goes out through AccessKit and holds it open; the driver checks roles, names, help, numeric values and value text, Showing for a control without bounds and for rows scrolled out of a list, and the screen position on X11, then toggles, presses, sets a value and moves the focus through AT-SPI and reads each result back, including the accessible-value event for a change of text alone. The case checks that every request reached the fixture. A second pass per backend runs `gui.a11y_console`: the case pages the console, and the driver finds all 24 tracks, checks Showing on and off the page and the titles and value text of a strip, clicks a mute and sets faders and a pan, one fader on a strip off the page, then moves the focus, then solos bus 2 and clicks its automation mode; the case checks each change in the session and that the click opened the automation menu. A third pass runs `gui.a11y_mastering`. In compact mode the driver checks the page buttons and reads both the selected module and the loudness target, then presses Target. The case verifies that the menu contains every loudness preset. Linux source runs with GUI scenarios; `SKIP` as for `native-mastering-lists`, without Python's AT-SPI bindings or `gdbus`, or when the build has no AccessKit; a failed run keeps its `duskstudio-a11y-probe.*` folder. |
| `windows-gui-catalog` | the GUI scenarios this build lists, helpers left out, against `Get-RegressWindowsGuiCatalogCount` in `scripts/regress/windows/lib.ps1`, the count the Windows runner's GUI phase requires. Fails when they differ, so a change that adds or removes a GUI scenario changes that number with it. Source runs with `--gui-scenarios` only. |
| `capture-screenshots` | `docs/capture-screenshots.sh` against the binary in `build/` (`DUSK_CAPTURE_BIN`), writing into a scratch `dusk-capture.*` folder under `$TMPDIR` (`DUSK_CAPTURE_OUT`), never `docs/images/`. Passes when the script exits 0 after confirming every figure `docs/screenshot-list.md` marks ✅ was written; `FAIL` names the missing figures and keeps the folder, with the script's output in `capture.log`, and a pass removes it. About 60 to 90 seconds. `SKIP` without ImageMagick or PipeWire, or with `DUSK_REGRESS_REAL_AUDIO=1`, since the captures need the private null graph. On by default; `--no-capture` leaves it out. |
| `gui-plugin-picker`, `gui-settings-defaults` | `tests/gui_plugin_picker.sh` and `tests/gui_settings_defaults.sh` against the same binary: the GUI cases that need a seeded config (the picker filter, the native-row pick and the settings defaults), which the suite runs without (the picker cases skip there). Enabled with `--gui-scenarios`; GitHub runs them in its desktop jobs. |
| `release-metadata` | `scripts/release-metadata-check.sh`: `VERSION`, the top changelog heading, the AppStream entry and the release-notes summary agree, in the development or the release-ready state. Off unless `--release-checks`. |
| `github-ruleset` | the `main` ruleset requires the seven CI checks a merge has to pass (De-JUCE ratchet, Linux amd64 and arm64, macOS, Windows, TSan, ASan+UBSan); `WARN` names the missing ones. Needs an authenticated `gh`. Off unless `--release-checks`. |
| `patreon-freshness` | Part 10 step 2: no local name overrides, the supporter header at the donor pin, the Patreon dry run. `FAIL` when Patreon rejects the access token, which `scripts/update-patrons.py --refresh-tokens` fixes for every copy of the pair. Off unless `--release-checks`. |

`--no-scenarios` leaves the scenario legs out of the run entirely.
`capture-screenshots` runs by default, on GitHub too: a change that
stops a figure being written is caught in the pull request, not at the next
figure refresh. `--no-capture` leaves it out; it is `SKIP` with `--scenarios-only` and in
package mode, where the checkout's figure list says nothing about the package.
`--release-checks` adds the three pre-tag legs; they touch the network and, in
the Patreon case, the local token pair, so they are not part of a default run.
`--scenarios-only` runs nothing but them, against whatever binary is already in
`build/`; the compile and self-test legs are reported as `SKIP` so the table
still says what was not run. `build-tests/` has to exist either way: it is half
of `DUSKSTUDIO_FIXTURE_DIR`, which is how the app binary finds the test
fixtures.

Everything from `selftest-xvfb` down runs on a private Xvfb display with
`WAYLAND_DISPLAY` unset - the binary aborts against a live Wayland session, so
no leg may ever launch it on the desktop. `bb-gnome-file-drop` and the
`window-activation:*` cases are the exceptions to Xvfb: they bring their own
private compositor instead.
`bb-x11-drop-input` starts an Xvfb of its own rather than share the run's,
because the pointer it adds would stay on that display for the legs after it.

`DUSK_REGRESS_BUILD_LOCK=/path/to/lockfile` wraps the two compile legs in
`flock` when something else may be building the same tree.

#### The perf ratchet

`perf-suite` runs `scripts/regress/perf-ratchet.sh`. The app runs the suite
`DUSK_PERF_RUNS` times (default 3) on a private Xvfb display and, when it
starts, the private null PipeWire graph; the suite drives the engine's
callback itself, so the device only has to open. Each run writes its rows as
JSON to the file `DUSKSTUDIO_PERF_JSON` names (section, label, rate, block
size, median, p95, p99, max and min in microseconds, overruns and pooled
blocks) beside the text table it prints. A binary from before the JSON, such as
0.16.1, is read from its table instead. A row is named
`<section> | <label>`, whitespace collapsed, and its value is the lowest of its
medians over the runs, because load on the machine only ever adds time.

`tools/perf-ratchet.tsv` holds one `row<TAB>microseconds` record per line and
a `#host` line naming the CPU and thread count it was measured on. Wall times
are not comparable across machines, so on any other host the suite runs once,
to show it completes, and the leg is `SKIP`; with `--save` it runs the full
count there and writes the values first, which is how a ratchet for another
machine starts. CI runners are too noisy for it and never run it. A row fails when it is more than 10% and more than 5 us over
its recorded value, so a short row's jitter and a long row's few per cent both
pass; a row the ratchet does not list fails, and a recorded row the suite no
longer runs is a note. When the only failures are slow rows, the suite runs
again, up to `DUSK_PERF_CONFIRM` more times (default 2), and the rows are
judged over every run so far: one run disturbed by the machine is not a
regression, and a regression stays slow. The rows that spread the most are the
ones the DSP pool runs, which need seven free cores on the eight-thread dev
box, so the leg prints the load average before it starts and before each
extra run; a busy win11 guest on this box can push them past the line. The table
shows each row's recorded and measured value, the change in microseconds and
per cent, the spread between the runs' medians,
and the row furthest over. The first values are 0.16.1's (`07571ad8`) on the
dev box, for the rows 0.16.1 has; the rows it does not have were added from the
release candidate.

`bash scripts/regress/perf-ratchet.sh --update` lowers each value the run beat
and drops the rows the suite no longer has. It never raises a value or adds a
row: that is a hand edit, and the change says why. `--app <binary>` measures
another build, `--runs <n>` sets the run count, `--ratchet <file>` judges
against another file, and `--save <file>` writes this run's values in the
ratchet's format, for comparing two builds or for the hand edit.

#### The console budget

`console-budget` runs `scripts/regress/console-budget.sh`, which launches the
app `DUSK_CONSOLE_BUDGET_RUNS` times (default 2) with
`DUSKSTUDIO_RUN_SCENARIOS=gui:gui.native_console_bench`, in a `sandbox_env` profile on an Xvfb screen of
5200 x 1400 (`XVFB_SCREEN`) and the private null PipeWire graph. The case, a
`helper` that only this leg runs, gives every track a region of a tone whose
level sweeps 30 dB a little more than once a second, routes six tracks to each
bus, and lets the console draw on demand as it does outside a run. It measures
three states for six seconds each after a settle: `full`, every strip, bus and
the master at 5120 x 1200; `bank`, one bank of eight at 1920 x 1200; and
`interact`, the full console with track 1's fader dragged up and down, a move
every 16 ms. For each it prints a `CONSOLE-BENCH` line: the frames a second the
console drew, `frame_ms`, the message thread's CPU time in each frame, the view's
draw and the GL calls that render it, `view_ms`, the draw alone, `frames_cpu`,
that thread's share spent in frames, and every thread's CPU time in percent of
one core read from `/proc/self/task` (`[main]`, `llvmpipe-*`, the DSP pool and
the rest), with `render` the message thread and llvmpipe together. A state that
draws two frames a second or fewer fails the case: its meters or its input did
not move it.

`tools/console-budget.tsv` holds one `state<TAB>ceiling<TAB>rate` record per
line, the ceilings of decision D9 in `docs/dejuce/g3-console.md` in percent of
one core and the rate in frames a second: 8 at 30 for `full`, 5 at 30 for
`bank`, 12 at 60 for `interact`. A state's figure is the message thread's time
outside the console's frames plus `view_ms` at that rate. The renderer is left
out: the budgets are a GPU's, and llvmpipe on Xvfb rasterises a 5120-wide frame
in a few hundred milliseconds of CPU across its threads, so the console draws
there at five or six frames a second; the table shows `frame_ms`, the frame
rate and llvmpipe's share beside the figure. The lowest figure over the runs
counts, since load only adds time. A state over its ceiling fails, as does a
state the budget does not list or one a run left out. The ceilings are the
spec's, so the file changes only with it. The figure on a GPU, the console's
own frames at their real rate, is Marc's bench before the cutover.

A fixture that does not resolve is reported, never passed over.
`scenario-fixtures` reads the logical fixture table from
`src/engine/scenario/ScenarioFixtures.cpp` and checks each name against
`DUSKSTUDIO_FIXTURE_DIR`; any that is missing turns the row into `SKIP` and
names it, because some cases treat a fixture as optional and pass with that
part left out. A case the suite skipped with `missing fixture:` also gets a
`SKIP` row of its own, `scenarios-headless:fixtures` or
`scenarios-gui:fixtures`, under the leg that ran it.

#### The RTSan legs

`--rtsan` runs `scripts/regress/rtsan.sh`, which also runs alone:
`bash scripts/regress/rtsan.sh`, or `--no-build` to run the app already in
`build-rtsan/` (`DUSK_RTSAN_TREE` names another tree). The first run configures
the tree with `CC=clang CXX=clang++`, Release (the option adds `-g`; the
scenarios look for the VST3 fixtures under `VST3/Release/`), the fixture plug-in
targets and `-DDUSKSTUDIO_ENABLE_RTSAN=ON`, which needs Clang 20 or later with
its RTSan runtime; `rtsan-build` is `SKIP` without clang. The build is the
whole app, so allow for a cold build the first time; later runs only rebuild
what changed.

The app runs with `RTSAN_OPTIONS=halt_on_error=false`, so one run prints every
distinct report instead of stopping at the first. A report is a real-time
violation in the callback or a DSP lane: fix it, or, if the wait is deliberate,
exempt that one scope with `dusk::rt::ScopedBlockingAllowed` and a reason, as
Part 5's sanitizer notes describe. The only reports hidden are the call stacks
`tools/rtsan-suppressions.txt` names: one `call-stack-contains:` line per stack,
anchored with `^` to one function's demangled name, under a comment naming the
issue that fixes it. A line goes when its issue is fixed, and a new one needs
an issue of its own. The lines match symbolized stacks, so the legs need
`llvm-symbolizer` on `PATH`, or addr2line, which RTSan then uses
(`allow_addr2line`); with neither they fail. Checking a stack against them
takes time inside the callback, so an RTSan build leaves the plug-in slot's
time-budget watchdog off: it would otherwise bypass a hosted plug-in for time
the sanitizer spent.
`engine.rt_callback_full_load` is the case written for it: the Multicore DSP
pool taking every block while one track records and CLAP, VST3 and LV2 fixture
instruments play region MIDI and live keys on tracks in different lanes.

The CI job `rtsan-app` in `linux-sanitizer.yml` runs the same two on the
ubuntu-26.04 runner, with the same suppressions, and fails on any report
outside them; it stops before the build when `llvm-symbolizer` is missing. One
line stands today: JUCE's VST3 host, the standard `PluginSlot` path, locks on
the audio thread (#1046).

#### Reader pool measurements

`DUSKSTUDIO_PERF_SESSION=/path/to/session` runs a real session through the
full mixer without an audio device. `DUSKSTUDIO_PERF_READER_MODE` selects
`plain`, `locate` or `loop`; reader statistics accompany the DSP table.
Its raw read-miss count is measured before loop-start cache coverage. The
standalone workload below separately checks uncovered misses and source phase.
Use the private-display isolation described above when running the app on Linux.

To measure the full mixer on an audio interface, add
`DUSKSTUDIO_PERF_USE_DEVICE=1`, `DUSKSTUDIO_PERF_DEVICE_BACKEND` and
`DUSKSTUDIO_PERF_DEVICE_NAME`, with private `DUSKSTUDIO_CONFIG_DIR` and
`DUSKSTUDIO_MUSIC_DIR` directories. `DUSKSTUDIO_PERF_DEVICE_RATE`,
`DUSKSTUDIO_PERF_DEVICE_BUFFER` and `DUSKSTUDIO_PERF_DEVICE_DURATION_MS`
default to 48000, 256 and 10000. Use a session and source audio made at the
requested rate. The device must match the requested backend, name, rate and
buffer size. The run uses output channels only and reports engine and backend
XRUN deltas, reader misses and fill errors, callback progress and output peak.
`locate` performs three seeks while device callbacks continue, within the
measured wall-clock interval. Run these measurements with the host idle and
retain unavailable-device or unsupported-rate results. Output peak and reader
misses supplement the standalone source-phase checks; they do not prove that
every output frame is correct.

For an isolated reader comparison, build the standalone workload:

```bash
g++ -std=c++17 -O2 -pthread -Isrc tools/reader-pool-benchmark.cpp \
    src/engine/audiofile/BufferedFileReader.cpp \
    src/engine/audiofile/ReaderFillPool.cpp \
    src/engine/audiofile/FileReader.cpp -lsndfile -o /tmp/dusk-reader-pool-benchmark
/tmp/dusk-reader-pool-benchmark --mode plain --output /tmp/reader-plain.json
/tmp/dusk-reader-pool-benchmark --mode locate --output /tmp/reader-locate.json
/tmp/dusk-reader-pool-benchmark --mode loop --output /tmp/reader-loop.json
```

The workload checks source phase and reports uncovered read misses, callback
timing, sampled memory, thread count and worker wait returns. Run it while the
host is idle. The [0.16 comparison](validation/0.16-reader-pool.json) retains
before/after results, baseline instrumentation and TSan results. Wait returns
include timeouts and notifications; they are not OS scheduler wake-ups. The
[historical live SFZ validation](validation/0.16-sfz-live.json) records its
provider-source hashes and the render binary's commit,
`b4dd29a9fdffc920e50991a1360f517c7750f39e`. It covers five downloaded packs,
verified licenses, archive receipts and native sampler renders from SFZ
Instruments and Musical Artifacts, before the FreePats and Versilian providers
and the current ZIP pathname decoder and compression restrictions.

#### Package mode

`--tarball <path>` or `--release-run <id>` points the Linux legs at a release
tarball instead of `build/`, installed the way a user installs it.
`--release-run` downloads the `release-linux-<arch>` artifact of that
`release.yml` run with `gh run download`; the artifact is kept for one day, so
run the gate the day the candidate is built. Everything is unpacked and
installed under one scratch directory, `duskstudio-regress-package.*` under
`$TMPDIR` (`/tmp` when it is unset), which is removed on exit, Ctrl-C included.

The source legs (`configure-check`, `build-app`, `build-tests`, `ctest`,
`juce-gate`) are reported as `SKIP`: they build and test the checkout, which
says nothing about the package. `--gui-scenarios` is implied. In their place:

| Leg | What it proves |
|---|---|
| `package-fetch` | `--release-run` only: the run's Linux tarball downloaded. Prints the run's workflow, branch, commit, status and conclusion. |
| `package-extract` | the file name is `dusk-studio-X.Y.Z-Linux-<arch>.tar.xz` for this machine's architecture, and it unpacks to both executables and `install.sh`. Notes when the package version differs from the checkout's `VERSION`, since fixtures and black-box expectations come from the checkout. |
| `package-smoke` | `scripts/release-smoke-test.sh linux` checks the tarball in a private `HOME`. It verifies the version and `packaging/contents.txt`, runs the headless self-test and asks the packaged scanner to reject an empty file. |
| `package-libs` | `ldd` on this machine, which did not build the package: every library of both executables resolves, none from the checkout, and neither carries an `RPATH` or `RUNPATH`. |
| `package-install` | the tarball's own `install.sh` into a scratch `HOME` with every XDG directory under it: program directory, `~/.local/bin/DuskStudio` launcher, desktop entry with its `Exec=` rewritten, icon, MIME type and AppStream file, the installed binary identical to the tarball's, and the launcher reporting the package version. |
| `package-fixtures` | the fixture plug-ins the scenarios load. A package ships none, so every `dusk-studio-*-fixture` target in `build-tests/` is built from this checkout at `-j6`; `build-tests/` is configured first when it is not yet. The test binary is not built. |
| `package-uninstall` | `install.sh --uninstall` in the same `HOME` takes every installed path back out. Runs after the scenarios. |

The self-test, IPC and scenario legs then run unchanged against the installed
launcher, `~/.local/bin/DuskStudio` in the scratch `HOME`, as a user starts it
from `PATH`. If the install fails they run the extracted binary instead and say
so, and the run still fails on `package-install`. Each launch keeps its own
private `HOME`, XDG directories, runtime directory, `DUSKSTUDIO_CONFIG_DIR` and
`DUSKSTUDIO_MUSIC_DIR`, as in a source run. Package mode also exports
`DUSKSTUDIO_EXPECT_MP3=1`: every release build carries the MP3 encoder, so
`bounce.mp3_by_format` and `bounce.export_master_mp3_320` fail on a package
without it instead of skipping. The Windows and macOS package legs set it for
every launch too.

#### Scenario legs

The `bb-*` legs run several real app processes at once on one shared Xvfb
display, so each leg gets a throwaway directory and a private environment:

- Private `XDG_RUNTIME_DIR`, mode 0700. `makeSocketPath` in
  [src/util/SingleInstance.cpp](../src/util/SingleInstance.cpp) keys the
  single-instance slot on `$XDG_RUNTIME_DIR/dusk-studio/instance-<hash of
  DISPLAY>.sock`, so a per-leg runtime dir is what stops a leg handing a session
  to - or stealing one from - the copy of Dusk Studio you have open. That path
  has to fit the 108 bytes of a Unix socket address, which leaves the runtime
  dir 64 characters, so it is not made in the leg's scratch folder under
  `$TMPDIR` but by `regress_runtime_dir` (`scripts/regress/common.sh`) as a
  `dusk-rt.*` folder in your own `$XDG_RUNTIME_DIR`, or in `/tmp` when that is
  unset or itself too long. It holds sockets only, the scratch folder links to
  it as `runtime`, and it goes when the scratch folder goes, Ctrl-C included,
  or stays with it under `DUSK_REGRESS_SCENARIO_KEEP=1`. The private GNOME
  sessions and the X11 drop leg make theirs the same way. `bb-handoff`,
  `bb-crash-relaunch` and the window-activation handoffs fail at once, naming
  the app's line, when the first instance starts without the slot.
- Private `HOME` and `XDG_CONFIG_HOME`, mode 0700. `dusk::fs::userConfigDir()`
  resolves `$HOME/.config` and does **not** read `XDG_CONFIG_HOME`, so only a
  private `HOME` keeps Recent Sessions, `app-config.properties` and crash logs
  out of your profile. `DUSKSTUDIO_CONFIG_DIR` names that same
  `$HOME/.config/Dusk Studio` outright, which is how a scenario run inside a
  leg reads what the leg seeded there. It also means the legs start with no
  plugin cache, which is why they start in well under a second.
- A private copy of `scripts/regress/sessions/minimal/session.json` per leg. The
  checked-in file is never loaded in place: an autosave tick would write
  `session.json.autosave` into the working tree.
- One stdout and one stderr file per process, never merged. Marker order is an
  assertion in the quit legs, and interleaving two processes destroys it. Every
  `.err` file is dumped when a leg fails.
- Every wait carries an explicit budget in seconds, and each leg has an overall
  deadline that caps the waits inside it.
- Child processes are found with `pgrep -P <app pid>`. Never a bare `pkill` or
  `pkill -f`: it would take down the maintainer's own session along with the leg.
- `DUSK_REGRESS_SCENARIO_KEEP=1` keeps each leg's directory and runtime dir
  instead of deleting them, and prints both paths.

`bb-crash-relaunch` is the one to watch. The POSIX handoff has no
acknowledgement, so two instances racing for a slot a killed instance left
behind is the leg most likely to flake. It fails with both processes' stderr and
is not retried; re-run it ten times before trusting a change to that path.

`bb-window-close` opens the minimal session through `DUSKSTUDIO_LOAD_SESSION`
and, once its `[Dusk Studio/Load]` line is out, sends two `WM_DELETE_WINDOW`
messages to the window titled Dusk Studio, the message a window manager's close
button sends. The unchanged session has to exit within 30 s with no prompt,
print the shutdown phases in order, and print the re-entry line for the second
close. Xvfb has no window manager, and the app only asks for
`WM_DELETE_WINDOW` when the atom already exists as it starts, so
`scripts/regress/x11_close.py hold` interns the atom and keeps the display
open for the length of the leg: Xvfb forgets every atom when its last client
disconnects.

`bb-damaged-recent` needs the startup picker, and GLX under Xvfb is not
guaranteed on every host (the same caveat that keeps DAF/DGL windows in the
hardware pass). The leg accepts either `picker shown` or `picker unavailable on
this display` - what it will not accept is neither. Set
`DUSK_REGRESS_REQUIRE_PICKER=1` on a host where GLX does work to demand the
first.

`bb-gnome-file-drop` runs `scripts/regress/gnome-file-drop.sh`, which starts,
through `scripts/regress/gnome-session.sh`, a headless Mutter
(`--wayland --headless --virtual-monitor 1920x1080`, XWayland on) under its
own `dbus-run-session`, from `env -i` with a private `HOME`, all
four `XDG_*_HOME`, a 0700 `XDG_RUNTIME_DIR` and `GSETTINGS_BACKEND=memory`. The
app gets both `WAYLAND_DISPLAY` and `DISPLAY`, so it takes the production
XWayland path. `scripts/regress/gnome_file_drop.py` drives the pointer through
`org.gnome.Mutter.RemoteDesktop` on the private bus (never ydotool) and drags
from a GTK 4 window offering a `GdkFileList`, the content GNOME Files offers, so
Mutter relays the same XDND type list: text/plain before text/uri-list. The
fixture tracks paint their label stripes in fixed colours and the picker
buttons are found by colour in a grab of the app window, so a layout change
does not move the targets. The pointer device is created before the app starts,
because builds on a JUCE fork older than `dusk-wayland-v7` list the X input
devices once at startup and ignore clicks from any device added later.
Everything carrying the session's runtime dir is killed at the
end, and FUSE mounts under it are unmounted. The leg needs a PipeWire socket,
the private null graph or the machine's; without one the app would open the
sound card through ALSA, so it skips instead.

The private GNOME sessions of the runner start Mutter with
`MUTTER_DEBUG_DISABLE_ANIMATIONS=1`. Without GNOME Shell, Mutter's default
plugin animates a size change itself, and a second one that starts during the
first one's animation leaves the window frozen: the pointer then finds the
layout from before the change until the session ends. The two activation legs
set `GNOME_ANIMATIONS=1` and keep the animations, because they minimize the
window: with animations off the plugin scales it to nothing and never back, so
the pointer goes through it once it returns. In the native Wayland half
of the real-input legs `native_real_input.py` also sets `WAYLAND_DEBUG=client`,
so `app/wayland/app.err` in a kept folder names the surface each press reached.

The `window-activation:*` rows come from one run of
`scripts/regress/gnome-window-activation.sh`, which starts the same private
session and runs `scripts/regress/gnome_window_activation.py` in it. One app
instance takes the four cases in turn, and every second launch is a
`DuskStudio <session.json>` process in the same session, the route a GNOME
Files double-click takes. The window put in front is a GTK 4 window on Wayland,
maximized, which logs its keyboard focus and every pointer event it gets;
before each handoff the checks must show it in front, so none of them passes
by default. The save prompt is found by its flat panel colour in a grab of the
app window and answered with a click on Don't Save, and the M key's marker is
read back from the autosave before the handoff, so a key the app missed
cannot pass for a missing prompt. The run takes about a minute. A failed run
keeps its scratch directory under `$TMPDIR` and names it in the output: a grab
of the app window for every case, the app's output and the GTK window's event
logs. `bash scripts/regress/gnome-window-activation.sh <DuskStudio binary>`
runs the cases on their own and prints their `PASS` / `FAIL` lines.

`bb-x11-drop-input` runs `scripts/regress/x11-drop-input.sh`, which builds the X
client in `scripts/regress/x11_drop_input.c` with gcc, starts a private bare
Xvfb (`-noreset`, no window manager) and runs `scripts/regress/x11_drop_input.py`
from `env -i` with a private `HOME`, all four `XDG_*_HOME` and a 0700
`XDG_RUNTIME_DIR`. The client is the XDND source: it offers
text/plain;charset=utf-8 then text/uri-list, as GTK does, and can hold every
conversion request until it has sent XdndDrop and then XdndLeave, the order
Mutter's relay can produce, or send the same and never answer, which the app has
to give up on within its three-second deadline and still answer with a refused
XdndFinished. It also adds a master pointer with
`XIChangeHierarchy` once the app is up and clicks the import picker's button
through that pointer's XTEST slave. The picker buttons are found by colour, as
in `bb-gnome-file-drop`, and both pointers are moved off the app window after
every click: a pointer left where the next picker's button opens paints that
button in its hover colour, and the search then lands on another block of the
same green. The imports are renamed by the app, so each fixture WAV
has a length of its own, and the verdict reads the lengths back from the
autosave: the early-leave drop, the two local WAVs from the uri-list and the late
pointer's import each land once, and nothing else does. The link-only drag
passes when the window is unchanged three seconds after the drop, so neither a
picker nor the "Unsupported or unreadable audio file" alert opened. The leg
takes 25 to 45 seconds and needs a PipeWire socket, as `bb-gnome-file-drop` does.

`bb-idle-wakeups` runs `scripts/regress/idle-wakeups.sh`, which opens the
minimal session through `DUSKSTUDIO_LOAD_SESSION` in a `sandbox_env` profile,
on its own Xvfb display and the private null PipeWire graph, and leaves the
transport stopped. It waits for the `[Dusk Studio/PipeWire] opened` line, which
carries the rate and quantum, the `[Dusk Studio/Load]` line and the declined
startup scan, then until the process has started no thread for
`DUSK_IDLE_SETTLE` seconds (default 3), since a thread born inside the window
brings its startup into the count. Then it reads `voluntary_ctxt_switches` for
every thread under
`/proc/<pid>/task` twice, `DUSK_IDLE_WINDOW` seconds apart (default 10). Each
voluntary switch is the thread blocking, and it wakes once for each, so the
difference is its wake-up count. The table has one row per thread name, a
trailing number read as an index (`DuskDSP 3` counts under `DuskDSP *`) and
the message thread shown as `[main]`, apart from the threads that keep the
program's name (JUCE's timer thread, Mesa's helpers), with the thread count
and wake-ups per second, then the total and the CPU time the
process used over the window. After the window the app gets SIGTERM and must
quit through the shutdown phases with status 0. The console shows in the
Recording stage the app opens on, and at rest it draws only its safety frame, every two seconds (`DuskPanelView::frameFloor()`): on Xvfb each
frame wakes every llvmpipe thread, about 23 wake-ups, and a frame a second took
the run past the `llvmpipe-*` ceiling.

`tools/idle-wakeup-budget.tsv` holds one `thread-name<TAB>ceiling` record per
line, the idiom of `tools/juce-allowlist.txt`. A ceiling is wake-ups per second,
or `<n>/block` for a thread the audio clock drives, which is n wake-ups per
audio block at the rate and quantum the device opened with: the PipeWire data
thread and the DSP pool wake every block, and their ceilings follow the
quantum instead of pretending to be zero. A name the budget does not list
fails, as does a name over its ceiling, and that includes a thread that ended
inside the window; a line that does not parse fails the whole check. A name well under its ceiling passes with a `hint:` naming the
lower value. The record `(non-device total)`, a name no thread can have since
Linux thread names stop at 15 characters, caps the sum of every name with a
per-second ceiling, so the whole app apart from the threads the audio clock
drives; the table shows it as the `non-device` row, and `--update` lowers it
like any other ceiling. `bash scripts/regress/idle-wakeups.sh --update` lowers each
ceiling to the run plus headroom and drops names that did not run, and exits
3 without touching the budget when a thread ended inside the window, since
that sample cannot say whether its name still runs. It never raises a ceiling
or adds a name, so that is a hand edit, seen in review like an
allowlist addition. `--app <binary>` measures another build, and `--tsv <file>`
writes the rows for comparing runs. Wake-ups are counts, not times, so a
loaded machine moves them little; the DSP pool's line scales with the core
count (`DUSKSTUDIO_AUDIO_WORKERS` pins it).

Legs whose app-side seam is not in the binary report `SKIP` with the name of
what is missing (`DUSKSTUDIO_QUIT_AFTER_MS`, the `[Dusk Studio/startup]`
markers, the `session.mint_oop_fixture` scenario) rather than passing on an
assertion that never ran.

`bash scripts/regress/scenarios.sh` runs just these legs and prints the same
table; `--app <binary>` points it at a build other than `build/`.

`.github/workflows/linux-build.yml` runs all of this on GitHub: the headless
scenarios under Xvfb in a job of their own, the window suite in parts, and the
`bb-*` legs in its desktop job named `runs`. `bb-idle-wakeups` stays here, because
its ceilings are this box's.

#### Writing a scenario

The in-app suite lives in [src/engine/scenario/](../src/engine/scenario/):
one `cases/<name>.cpp` per scenario, registered with a file-static
`ScenarioRegistrar` and listed in the root `CMakeLists.txt`. Names are
`area.what_it_checks` (`midi.panic_all_paths`, `oop.killed_child_bypasses`,
`gui.clap_no_window_message`); the area is what `tag:` and the runner scripts
group on.

Running it, always on a private display:

```bash
source scripts/regress/common.sh; source scripts/regress/xvfb.sh
export PIPEWIRE_RUNTIME_DIR=$XDG_RUNTIME_DIR
export HOME=$(mktemp -d) XDG_RUNTIME_DIR=$(mktemp -d)
export XDG_CONFIG_HOME=$HOME/.config XDG_DATA_HOME=$HOME/.local/share \
       XDG_CACHE_HOME=$HOME/.cache XDG_STATE_HOME=$HOME/.local/state
FIX="$PWD/build-tests:$PWD/tests/fixtures"
APP=build/DuskStudio_artefacts/Release/DuskStudio
xvfb_run 60  env DUSKSTUDIO_RUN_SCENARIOS=list "$APP"
xvfb_run 600 env DUSKSTUDIO_RUN_SCENARIOS=all DUSKSTUDIO_FIXTURE_DIR="$FIX" "$APP"
xvfb_run 300 env DUSKSTUDIO_RUN_SCENARIOS=midi.panic_all_paths,tag:lv2 DUSKSTUDIO_FIXTURE_DIR="$FIX" "$APP"
xvfb_run 900 env DUSKSTUDIO_RUN_SCENARIOS=gui DUSKSTUDIO_FIXTURE_DIR="$FIX" "$APP"
```

`all` runs every headless scenario except the ones tagged `helper` (set-up
steps for the black-box legs, run by name or `tag:helper`);
`gui` runs the window-driven cases and `gui:<terms>` a subset of them (the
runner enables them for package runs; a Linux source run needs
`--gui-scenarios`). A name
that does not exist exits 2 before anything runs. The report is one line per
scenario, `[PASS] name (ms)` / `[FAIL] name: reason (ms)` / `[SKIP] name:
reason`, with the notes a failing scenario recorded indented underneath, then
`=== scenarios: N pass, M fail, K skip ===`; the exit status is 0 only when
nothing failed, and 3 when nothing passed or failed (every selected scenario
skipped, or the selection matched none), since a run that verified nothing is
not a pass.

`DUSKSTUDIO_SCENARIO_FRAME_MS=<1..1000>` holds every native panel to one
frame per that many milliseconds for the run, which is how a `gui` case that
only fails under a slow software renderer (the Windows VM's llvmpipe) is
reproduced on Linux: `150` is about 6 fps. It is read only when
`DUSKSTUDIO_RUN_SCENARIOS` is set.

A scenario or self-test run never uses your own config directory. Window
state, `app-config.properties`, Recent Sessions, `audio-device.xml`, the
plug-in caches and the log go to `DUSKSTUDIO_CONFIG_DIR` when it is set, and
otherwise to a fresh directory under the temp dir that the app removes at
exit, so every run starts from an empty config: a centred default-size window,
the default audio device, no plug-in cache. A case that needs a seeded config,
such as `gui.plugin_picker_filter_and_load` and its cache, gets it from a
script that writes the files and passes that directory in
`DUSKSTUDIO_CONFIG_DIR` (`tests/gui_plugin_picker.sh`);
`scripts/run-selftest-xvfb.sh` makes a per-run one when the caller has not.
Your Music folder is kept out the same way. The launch session starts under
`DUSKSTUDIO_MUSIC_DIR/Dusk Studio` when that is set, and otherwise under a
fresh temp directory the app removes at exit, so a run's autosaves, takes and
bounces never land among your sessions; the Save As, New Session, bounce and
import browsers start there too. `scripts/run-selftest-xvfb.sh` makes a per-run
one, and the regression legs point it at a `music` directory beside their
private `HOME`, not inside it. `gui.first_launch` fails when the launch session
is inside your own Music folder, and the private `HOME`'s `Music` is exactly
that as far as the app can tell. The private `HOME` still matters for
everything else the app and its libraries write under it. A desktop session
exports the `XDG_*_HOME`
variables as absolute paths into the real home, so they move with it.
`PIPEWIRE_RUNTIME_DIR` keeps the real runtime directory for PipeWire alone:
without it the engine cannot find the PipeWire socket, falls back to ALSA and
opens your sound card directly.

The regression runner's scenario legs keep the sound card out of it. They
start a private PipeWire daemon from `scripts/regress/pipewire-null.conf`
(`scripts/regress/null-audio.sh`): a stereo output that discards what it is
sent and a stereo input that delivers silence, both on the system clock, with
the app pointed at it through `PIPEWIRE_RUNTIME_DIR`. A resync on the card can
then no longer fail a run of audio cases, and the cases that record have an
input to record from. When the daemon does not come up (no `pipewire` binary,
say) the legs say so and play through your own graph as before;
`DUSK_REGRESS_REAL_AUDIO=1` asks for that outright. To do the same by hand,
`source scripts/regress/null-audio.sh`, call `null_audio_start` and export
`PIPEWIRE_RUNTIME_DIR=$NULL_AUDIO_DIR` in place of the line above.

A headless case gets a `ScenarioContext`: `session()` and `engine()` prepared
offline (no device; `pump(n)` drives the audio callback itself and returns the
peak, `pumpWithMidi(input, buffer)` stages events first), `fixture("name")`
resolved through `DUSKSTUDIO_FIXTURE_DIR` against the table in
`ScenarioFixtures.cpp`, `tempDir()` and a scratch session directory already
set, `expect(condition, message)` and `verdict()` for the assertions, `note()`
for breadcrumbs that only print on failure, `cleanup(fn)` for anything that
must be released however the case ends, and `later(ms, fn)` /
`waitUntil(pred, timeoutMs, onReady, message)` for anything asynchronous. A
case that defers returns `std::nullopt` from `run` and finishes through
`ctx.complete()`; the runner's watchdog turns a case that never completes into
a FAIL. Never sleep, never block the loop, never touch `src/ui`. Between
scenarios `ScenarioWorld::reset()` puts the world back: transport, every track
and bus, every native and JUCE insert on strips and aux lanes, insert modes,
MIDI routing, persisted plug-in identities and the session directory. List the
fixtures a case needs in its `Scenario` so it skips with the fixture's name
when the file is absent, and gate on `DUSKSTUDIO_HAS_NATIVE_*` with a skip on
the other side.

A GUI case lives in the file for its feature area under
[src/ui/scenario/cases/](../src/ui/scenario/cases/) (`gui_<area>.cpp`; a new
file goes into the `CMakeLists.txt` source list), fills `runGui` instead of
`run`, and talks to the window only through `scenario::GuiHost`
([src/ui/GuiHost.h](../src/ui/GuiHost.h)): strips, aux lanes, editors and the
modal stack in std types. Helpers that more than one area uses (`Step`,
`runSteps`, `keepStage`, `drainModals` and the like) live in
[src/ui/scenario/GuiScenarioSupport.h](../src/ui/scenario/GuiScenarioSupport.h);
a helper only one file uses stays in that file. After each GUI case the runner
resets the window (modals, editors, transport, stage) and fails a pass that left
it dirty; session state such as regions and loaded plug-ins is not reset, so a
case still cleans that up itself. Every file under
`src/engine/scenario/` and `src/ui/scenario/` is JUCE-free by construction, as
are `src/ui/GuiHost.h` and `src/ui/GuiScenarios.cpp`, and the gate keeps them
that way; the engine members they need that carry framework types are reached
through `auto`.

[docs/scenario-coverage.md](scenario-coverage.md) maps every release
checklist item to the scenario, black-box leg or unit test that covers it, or
says why it stays manual. When a fix lands, land its scenario (or extend one)
and update that table in the same change.

`docs/capture-screenshots.sh` also runs `gui.sfz_repository_workflow` in a
separate isolated app process. Setting `DUSKSTUDIO_SCENARIO_CAPTURE_DIR` exports
its Installed and Online native frames before case cleanup; the script converts
them to the manual's PNGs. Do not combine that scenario with
`DUSKSTUDIO_CAPTURE_DIR`, which starts the general capture harness in the same
process.

### macOS

The M3 Air (`marc@macbook-air.local`) is a headless build node: key auth, no
sudo ever, toolchain in `~/bin` and `~/tools`, and no GNU `timeout` - remote
deadlines are a poll loop over a completion marker.

Prerequisites: an ssh key on the node, a clean `~/src/dusk-studio` working tree
(submodule pointers may drift; tracked files may not), `~/mac-configure.sh`
(takes the build dir as `$1` and passes `-DDAF_PATH`, no donor flag), a
`~/src/DAF` clone of DAF, and rustup in `~/.cargo` and `~/.rustup` with the
Rust release in `RUST_TOOLCHAIN` installed (`rustup toolchain install
<release> --profile minimal`, no sudo); its host target, `aarch64-apple-darwin`,
is the only one the build needs. `mac-preflight` fails without that release,
and both configure legs pass `-DDUSKSTUDIO_WITH_ACCESSKIT=ON`. The libraries the disk
image ships (libsndfile, LAME, lilv, suil and what they need) come from
the recipe in `scripts/build-macos-runtime-deps.sh`. The first configure leg
uses `~/tools/dusk-runtime` if its recipe matches. Otherwise it builds into
`~/tools/dusk-runtime-<recipe hash>` so that other builds can keep using
their libraries. It takes its
build tools from `~/tools/dusk-build-tools/bin`, which needs `pkg-config`, `meson` and a
`python` (one from pkgconf's source, the others from a Python venv with Meson).
Both trees must use Release and enable CLAP, LV2, VST3 and Audio Units.
The runner checks the resolved JUCE directory and the header and static
library versions of libsodium and libarchive against `release.yml`. Both
archives must target macOS 11. Configure fetches `DONOR_REV` into each
build tree's `_deps`. Keep DAF, JUCE and the donor checkouts clean.

The commit under test never goes through GitHub: it is pushed straight over ssh
to `refs/heads/regress-<short sha>` in the node's checkout. The node's previous
branch and submodule commits are recorded at the start and restored after the
last leg, or on exit when the run ends early, including when a leg fails. A submodule only the commit under test has loses its
checkout on the way back, so the next preflight finds a clean tree; its clone
stays in `.git/modules`.

| Leg | What it proves |
|---|---|
| `mac-preflight` | node reachable; tracked checkout and submodule worktrees clean; the Rust release in `RUST_TOOLCHAIN` installed through `~/.cargo/bin/rustup`; previous branch and commits recorded; the free space floor met (see "What a run leaves on the hosts"), the `TMPDIR` the tests get named; and the node's checkout claimed for this run (see "One source run per checkout" below). Refused, before anything is pushed or checked out, while another run holds the checkout's claim, or while a run of an older runner (which writes no claim) has a call in flight on the node. The error names that run's folder. |
| `push-head` / `mac-checkout` | the node builds this exact commit. `WARN` when a submodule cannot be synced to the recorded pin. |
| `daf-revision` | `~/src/DAF` checked out at `DAF_REV`, the commit CI builds against, fetching it from GitHub when the clone lacks it. A clone that cannot reach that commit fails the leg. DAF is left there, not put back. |
| `configure-app` / `configure-tests` | both trees configure through `scripts/regress/mac/configure.sh`, which adds the libraries the disk image ships to what `~/mac-configure.sh` sets. |
| `donor-check` | both trees, or the app's alone in a `hands-on` run, build the donor from `DONOR_REV`: no cached `DUSK_PLUGINS_PATH`, and `_deps/dusk-plugins` at that commit. |
| `build-app` / `build-tests` / `ctest` | the app, its sandbox helper and the Catch2 suite. The app and the helper have to run on macOS 11, and `--version` has to answer. |
| `selftest` | `DUSKSTUDIO_RUN_SELFTEST=1` against the built `.app`, with the multi-bus CLAP fixture from the test build. The run must include a successful Clone Track result and finish before the deadline. |
| `scenarios` | every headless scenario, through `scripts/regress/mac-suite.sh` and two app instances, each in a private profile. The fixtures come from the node's `build-tests` tree and `tests/fixtures`. A case that skips for a reason that is not listed for `mac-engine` fails the leg. |
| `ipc-selftest` | the sandbox self-test. Like the two legs after it, only with `--report` or `--gui-scenarios`; a plain `mac` run skips them. |
| `microphone` | The runner starts the app with `allow-prompts.js` watching its PID and exact executable, and confirms macOS granted microphone access. The SSH session has a 90-second deadline. Failure stops the window suite. |
| `scenarios-gui` | the window suite in the Air's desktop session, one app after another because a case needs the keyboard. The screen is unlocked first and kept on. `scripts/regress/mac/own-app.c` starts the app so that the microphone counts as its own and not as ssh's. |
| `mac-restore` | the node's checkout back on the branch or commit and submodule commits `mac-preflight` recorded, and the scratch branch deleted. Fails when that cannot be confirmed; the run's exit tries again. |
| `footprint` | after `mac-restore`: the sizes of both build trees and the node's free space, and the run's folder under `~/.cache/dusk-regress` removed. Fails when that folder stays. |

**One source run per checkout.** Two source runs in one node checkout move it
under each other, and the first then builds or tests a mix of two commits. So
`mac-preflight` claims the checkout: holding a lock on
`~/.cache/dusk-regress/source-claim.lock` it writes the run's folder name into
`~/.cache/dusk-regress/source-claim-<checksum of the checkout's physical path>`,
so two spellings of one path are one claim. Of two runs started in the same
second, the one that takes the lock second finds the first's claim and is
refused with `another source run holds ...`. A claim's run counts as live while
the pid in its folder names a live process group, whose leader still runs that
run's command or has gone while what it started runs on, or while its folder
was written in the last 600 s, which covers the gap between two calls; the age comes from
`stat`, not from BSD `find -mmin`, which rounds up. A run of an older runner
writes no claim and no `source` file in its folder; it is refused against only
while a call of it is in flight, with `a run of an older runner is live`. Every
later call checks that the claim still names its run, and stops before touching
the checkout when it does not (exit 76); such a run does not put the checkout
back, since another run has it. While `mac-restore` has not put the checkout
back, the run keeps its folder and its claim, so no other run takes the checkout
from under the retry at exit; if that retry fails too, both stay and the run
says so. Otherwise the claim goes at the exit, under the same lock, so a run
that took it over in between keeps it. A reporting run marks its claim before
the footprint check deletes its folder. The claim then lasts through the final
GitHub post, expiring after 600 seconds if the runner crashes. The lock is a `flock` the node's perl
takes on the shell's descriptor (macOS has no `flock(1)`), so it ends with the
process that holds it and a run that dies inside leaves nothing to break; the
holder removes the file as it lets go. `clean mac` removes claims whose run
folder is gone, and a lock file no run holds.

The window legs need a user logged in at the Air's desktop, Screen Sharing on, and the
password and Python of "Package mode" below on this box.

#### Package mode

`--dmg <path>` or `--release-run <id>` tests a release disk image instead of a
source build: installed into `/Applications` the way a user installs it, with
the GUI suite in the logged-in desktop session. `--release-run` downloads the
`release-macos` artifact of that `release.yml` run, and the fixtures are built
from the commit the run built; with `--dmg` they come from this checkout's
`HEAD`.

```bash
scripts/regress.sh mac --host marc@macbook-air.local --release-run 1234567890
scripts/regress.sh mac --host marc@macbook-air.local --dmg /path/to/dusk-studio-X.Y.Z-macOS-arm64.dmg
```

Prerequisites, on top of the source leg's: a user logged in at the Air's
desktop, Screen Sharing on, its password in `~/.config/dusk-mac-vnc/login` on
this box (it is also the login password, which the unlock step types), and a
Python with `vncdotool` at `~/.local/share/dusk-regress/vnc/bin/python`
(`python3 -m venv ~/.local/share/dusk-regress/vnc && ~/.local/share/dusk-regress/vnc/bin/pip install vncdotool`,
or point `DUSK_REGRESS_VNC_PYTHON` at another one). The node's own checkout is
never touched, so it may be dirty or on any branch: the fixtures build in a
worktree of it, `~/src/dusk-studio-regress`, which is kept between runs so the
next build is incremental.

| Leg | What it proves |
|---|---|
| `mac-preflight` | node reachable, no `/Applications/DuskStudio.app` already running, the free space floor met. Starts `caffeinate -d -i -u -s` for the whole leg (bounded to four hours): without it the screen locks after about 20 minutes and the GUI suite stalls. |
| `screen-unlocked` | the desktop session is unlocked, unlocking it over Screen Sharing when it is not. |
| `package-fetch` | `--release-run` only: the run's disk image downloaded, and its head commit taken as the source commit. |
| `dmg-install` | the file name is `dusk-studio-X.Y.Z-macOS-arm64.dmg`, the app inside reports that version, it replaces `/Applications/DuskStudio.app` (quarantine attribute cleared), the installed binary is identical to the image's, and `codesign --verify --deep --strict` passes. The app stays installed afterwards; the next run replaces it. |
| `fixture-source` | the source commit pushed over ssh to a scratch branch in the node's checkout, checked out detached in the worktree with its submodules, and the scratch branch deleted again whether or not the checkout worked. Only the worktree's own registration is taken over when its directory has gone; the checkout's other worktrees are never pruned. |
| `configure-fixtures` / `donor-check` / `build-fixtures` | The worktree uses the same configure script and libraries as the Mac source check. DAF must be clean at `DAF_REV`. The runner checks the donor against `DONOR_REV` and builds the fixture targets at `-j5`, including LV2. |
| `scenario-fixtures` | Every entry in the worktree's fixture table must resolve. Each LV2 bundle must contain the binary named in its manifest. Missing fixtures fail the check and stop the scenario suites. |
| `mic-permission` | The supervised launch of `/Applications/DuskStudio.app` must confirm microphone access within 90 seconds. A failed check stops the scenario and window activation runs. |
| `scenarios-headless` | `DUSKSTUDIO_RUN_SCENARIOS=all` against the installed binary over ssh, in a private `HOME`, XDG directories, `DUSKSTUDIO_CONFIG_DIR` and `DUSKSTUDIO_MUSIC_DIR`, with `DUSKSTUDIO_FIXTURE_DIR` pointed at the worktree and `DUSKSTUDIO_EXPECT_MP3=1`. Judged as on Linux; a `BAILING` teardown line anywhere in the log adds a failed `scenarios-headless:bailing` row. |
| `scenarios-gui` | `DUSKSTUDIO_RUN_SCENARIOS=gui:all` runs through the same launcher as the source check. The private GUI profile starts at 80% UI scale with a 1600 × 1120 window so the console and MASTERING layouts fit. The runner checks the app exit status and permission log, prints `[DIRTY]` lines and fails on `BAILING`. |
| `window-activation:setup` | the app in `/Applications` reports a version and is not running, Calculator is not running, and the window-server probe (`scripts/regress/mac/window-probe.m`) builds on the node with `clang`. |
| `window-activation:launch`, `:session-open`, `:minimized`, `:handoff` | the four cases of [tests/window_activation_smoke_test.md](../tests/window_activation_smoke_test.md), against the installed app in a private `HOME`: each time Dusk Studio is the frontmost application, its one main window is the topmost normal window with its title-bar buttons in colour in a capture, and one process runs. The cases open sessions through Cmd+O and through LaunchServices (`open -a`), with Calculator in front, and check the load alert and the save prompt in captures. Evidence (captures, probe snapshots) in `window-activation/` under the run directory. |
| `privacy-prompts` | A separate watcher reads the macOS privacy log over SSH. It reports any denial, a microphone prompt left unanswered while the app is running, or any unexpected prompt. Even an approved folder request fails this check because the suites should stay inside their private profiles. |
| `crash-reports` | no `DuskStudio*` report in `~/Library/Logs/DiagnosticReports` since the leg started. |
| `footprint` | the run's node folder removed (with the app it started and its `caffeinate`), and the size of the fixture worktree's `build-tests` and the node's free space reported. Fails when the folder stays. |

The permission helper follows the PID and executable of each validation app.
It records its actions in `microphone/prompts.log` and `scenarios-gui.log`.
The privacy watcher only observes requests. Its `prompts.log`, the suite logs
and the window activation captures stay in `$TMPDIR/dusk-regress-mac-<timestamp>/`.
The runner cleans up the temporary profiles and the run folder on the Air
(`~/dusk-regress-pkg/<timestamp>/`) when the run ends, including on Ctrl-C.

You can set `DUSK_REGRESS_MAC_HOST`, `DUSK_REGRESS_MAC_VNC_HOST` (default: the
ssh host), `DUSK_REGRESS_MAC_VNC_LOGIN`, `DUSK_JOBS`,
`DUSK_REGRESS_MAC_TITLE_BAR` (the title-bar height the window-activation cases
centre the in-window panels below, default 28).

#### Window activation only

```bash
mkdir -p "$HOME/dusk-scratch/tmp"
TMPDIR="$HOME/dusk-scratch/tmp" scripts/regress.sh mac --window-activation-only
```

runs only the window-activation cases, against whatever is installed in
`/Applications`, and installs nothing: `mac-preflight`, `screen-unlocked`,
`mic-permission`, `window-activation:setup`, the four cases, `privacy-prompts` and
`crash-reports`. It takes about 4.5 minutes. It needs what package mode needs
for Screen Sharing (the password file and the `vncdotool` Python, whose Pillow
also reads the captures), plus:

- Screen Sharing free: disconnect any other viewer of the Air (Remmina) first.
  The cases type and click through Screen Sharing, and judge the screen from
  captures taken over it.
- Dusk Studio not running on the Air and Calculator not running; the leg
  starts and quits its own of each.
- `clang` on the node, to build the window-server probe.
- The Air's 1920x1080 desktop at 1x, where window-server points are capture
  pixels.

The leg quits the app with Cmd+Q, so it gives up its single-instance socket,
and removes a socket it left only when there was none before it started. The
evidence stays in `$TMPDIR/dusk-wa-mac-<timestamp>/window-activation/`.

### Windows

#### Where the guest runs

The libvirt domain `win11` runs on `nomad`. The runner reaches it two ways:

- **libvirt**, for its keyboard, mouse and screen: `qemu+ssh://nomad/system`, which
  needs an ssh key for `nomad` and an account there in the `libvirt` group.
- **ssh**, for the source leg and the hands-on cases. The guest keeps its address
  `192.168.122.85` on libvirt's network inside `nomad`, so `~/.ssh/config` on this
  box needs the way in:

  ```
  Host 192.168.122.85
      ProxyJump nomad
  ```

`nomad` does not start the guest by itself. Its own clock can be months off after it
was switched on, until it has synced over the network, and Windows takes the time
from it. Check the date, then start the guest:

```bash
ssh nomad date
virsh -c qemu+ssh://nomad/system start win11
virt-manager -c qemu+ssh://nomad/system --show-domain-console win11
```

The guest has all 6 cores and 12 threads of `nomad` and 16 GB of memory. Two
settings matter for its speed, both measured on 2026-12-30:

- Windows' memory integrity is off in the guest. The processor of `nomad` lacks the
  hardware support for it. With it on (and 8 threads) starting a program took 110 ms
  and compiling one file 5.4 s; with it off (and 10 threads) 37 ms and 2.5 s.
  A Windows update can turn it back on: `msinfo32` shows it under
  "Virtualization-based security".
- Its memory is not shared (`memoryBacking` without `memfd`), so that `nomad` can
  back it with huge pages.

Its lock screen, screensaver and sleep are off, so a person has to sign in only
after the guest starts.

To go back to a guest on this box, set `DUSK_REGRESS_LIBVIRT_URI=qemu:///system`
and take the `ProxyJump` out. A guest with 8 GB of memory needs `DUSK_WIN_JOBS=4` in
its environment.

#### Package leg

The package leg drives the guest without a guest agent or
ssh (the source leg below uses ssh). The channel is: `virsh send-key` types
into a guest PowerShell console, an HTTP server on port 8000 of this box serves
the phase scripts and the payload, a
collector on `:9000` receives each phase's POSTed report (and, under
`posts/` in the run directory, the whole output of each scenario run), and
`virsh screenshot` shows what the guest is actually doing. Both servers listen on
the address this box uses towards the guest's host, so the network can reach them
while a run lasts. Both are
stopped on exit with self-excluding `pkill` patterns.

```bash
scripts/regress.sh windows --msi /path/to/dusk-studio-X.Y.Z-Windows-x64.msi
scripts/regress.sh windows --release-run 1234567890
scripts/regress.sh windows --release-run 1234567890 --fixtures-run 2345678901
scripts/regress.sh windows --msi /path/to/installer.msi --extract-only
scripts/regress.sh windows --installed X.Y.Z
```

| Option | Effect |
|---|---|
| `--msi <path>` / `--release-run <id>` | the installer under test: a local file, or the `release-windows` artifact of that `release.yml` run. |
| `--fixtures <dir>` | a directory holding the Windows builds of the test fixture plug-ins, laid out as `build-tests/` lays them out (`dusk-studio-*-fixture.clap` at the top, `VST3/...` below). |
| `--fixtures-run <id>` | the same, from the `duskstudio-windows-fixtures` artifact of that `windows-tests.yml` run. |
| `--reinstall` | uninstall this very package first when it is already installed, and any per-user install of Dusk Studio (0.13 and earlier, and the early 0.14.0 candidates), then install it again: one UAC prompt per uninstall plus one for the install. |
| `--extract-only` | no install and no UAC: `msiexec /a` unpacks the package into the run folder and the legs run that. For development of the runner, never for the gate. |
| `--no-scenarios` | leave out the scenario rows. |
| `--installed X.Y.Z` | install nothing: test the package the guest already has, which must be X.Y.Z. See "Window activation against the installed package" below. Takes no installer, fixtures, `--reinstall` or `--extract-only`. |

Prerequisites: libvirt access to `win11` without sudo (see "Where the guest runs"), the
guest running and unlocked, `7z`, `zip`, `sha256sum`, `python3` (Pillow for
the PNG screenshots), `gh` authenticated for `--release-run` and
`--fixtures-run`. Nothing has to be set up inside the guest: the phases bring
their own session and fixtures. Only `phase4-window-activation` clicks and
types, so nobody may use the guest's desktop while it runs (about 4 minutes).
Notepad already running there keeps that phase from backing up and restoring
Notepad's saved session, which it notes.

**The install and UAC.** The package goes into `C:\Program Files\Dusk Studio`
through `msiexec /i ... /passive`, as a user installs it. That needs
elevation. `win11` is a test machine and nothing else, so the runner accepts
its UAC prompt itself: when the guest sees `consent.exe` come up it posts a
line, and the runner prints

```
UAC prompt up in win11 for the X.Y.Z MSI install
```

with a screenshot, then sends **Alt+Y** through `virsh send-key`, which
reaches the secure desktop as a keyboard does. It changes no policy in the
guest. The guest reports a prompt whenever a `consent.exe` exists while this
run's `msiexec` is waiting; it cannot tell whose prompt that is, so anything
else asking for elevation in that window would be accepted too.
`DUSK_REGRESS_UAC_ACCEPT=0` turns the key off; the runner then waits,
screenshotting every 30 s, for someone to answer at the VM console
(virt-manager), which is also what happens if the key does not land. Never
point the runner at a guest that is used for anything else with accepting
left on. Windows withdraws an unanswered prompt after about
two minutes and `msiexec` reports that as a cancel (1602), the same as No, so a
prompt that stayed up 100 s or more counts as expired and the install is asked
for again, with a new numbered prompt line; one closed sooner was answered.
`DUSK_REGRESS_UAC_WAIT` (seconds, default 1800) bounds the whole wait; when it
runs out the guest withdraws its own `msiexec` and the leg fails. A package whose ProductCode is already installed is reused
without an installer run (the note says so), so re-running the gate on one
candidate costs one prompt, not one per run. The package's major upgrade
replaces any older or same-version build in place; a newer build installed
has to be uninstalled first, which is a prompt of its own. The package stays
installed afterwards: `package-uninstall` is a `SKIP`, because taking it out is
another prompt.

**Per machine.** The package installs for every account (`ALLUSERS=1`), and
the leg proves it: the installed product's `AssignmentType` is 1, its
uninstall entry is under `HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall`,
and the Start menu and desktop shortcuts are in the all-users folders
(`CommonPrograms`, `CommonDesktopDirectory`); a per-user shortcut does not
count. Windows Installer never upgrades a per-user install to a per-machine
one, and the package refuses to install beside one, so a per-user Dusk Studio
in the guest (0.13 and earlier, and the early 0.14.0 candidates) fails the leg
before any prompt, with a note to pass `--reinstall`, which uninstalls it
first. A reused install that turns out to be per user fails the same way: pass
`--reinstall` with a per-machine MSI. A package whose own `ALLUSERS` is not 1
is refused before anything is installed or removed.

**Isolation.** Every launch of the app gets a private profile under the run
folder, `%LOCALAPPDATA%\dusk-regress-<timestamp>\launch\<leg>\`: `USERPROFILE`,
`HOME`, `HOMEDRIVE`/`HOMEPATH`, `APPDATA`, `LOCALAPPDATA`, `TEMP` and `TMP`
point into it, with `Documents`, `Music` and `Desktop` created there, and
`DUSKSTUDIO_CONFIG_DIR` and `DUSKSTUDIO_MUSIC_DIR` name the app's own folders
beside that home. `SHGetKnownFolderPath`, which `dusk::fs` uses on Windows,
expands the AppData, Documents and Music folders from `USERPROFILE` as long as
they exist, so those follow the sandbox. The Profile known folder does not: it
comes from the account and stays the real `C:\Users\<name>` whatever the
environment says. That is why `dusk::fs::userHomeDir()` takes the home from
`USERPROFILE` when it holds an absolute path and falls back to the Profile
folder only when it does not, and why the GUI scenarios' "the browser opened
inside HOME" check reads `USERPROFILE` itself: both follow the private profile.
`isolation-audit` asks a child process with a launch's environment where the
home, the AppData, Documents and Music known folders, the temp folder and the
two named Dusk Studio folders resolve, and fails if any of them lands outside
that launch's folder; it logs the Profile known folder for the record only.
Each run folder carries a
`.dusk-regress-run` marker. `run-cleanup` removes it at the end of the run.
One it kept, for evidence that never reached this box or for Notepad's saved
session, or one a run left that never reached `run-cleanup`, stays: the next
run's install step names it under `left in the guest:`. After saving any needed
evidence, `scripts/regress.sh clean windows` removes it unless it still contains
`activation\notepad-localstate`. Both cleanup commands preserve that backup.
Close Notepad, copy the backup's contents back into the matching Notepad package's
`LocalState` folder under `%LOCALAPPDATA%\Packages`, and verify the restored
session. Only then remove `activation\notepad-localstate` from the run folder
and run `scripts/regress.sh clean windows` again.

**Fixtures.** The scenarios load the test fixture plug-ins through
`DUSKSTUDIO_FIXTURE_DIR`, which the guest points at two roots under the run
folder: `fixtures\build-tests` (from `--fixtures` or `--fixtures-run`) and
`fixtures\tests-fixtures`, the checkout's `tests/fixtures/midi` data. This box
cannot build the plug-ins for Windows and the guest has no checkout, so
without either option every plug-in fixture is unresolved: `scenario-fixtures`
names them and each case that needed one gets its `:fixtures` row. The LV2
ones stay unresolved on Windows in any case, since Windows builds no LV2 host.

| Leg | What it proves |
|---|---|
| `payload` | `--release-run`: the run's workflow, branch, commit and conclusion, and its `release-windows` MSI downloaded. The file name is `dusk-studio-X.Y.Z-Windows-x64.msi`; it unpacks with `7z` to a `bin/DuskStudio.exe`, and every file's SHA-256 goes into the manifest the guest checks against. Notes when the package version differs from the checkout's `VERSION`. |
| `fixtures` | the fixture roots staged and zipped for the guest. |
| `host-servers` | the script and report channels are listening on the address the guest reaches this box at. |
| `guest-wake` | the domain is running and its display is not blanked. Screenshot in the run directory. |
| `console-probe` | a fresh PowerShell console is up and accepting typed input, before any phase is typed into it, and the guest's drive has the free space a package run needs (see "What a run leaves on the hosts"); this is the package leg's free-space check. |
| `msi-install` | the package installs (or is already installed) through `msiexec`: the Windows Installer then lists exactly this ProductCode for the upgrade code, at this version, under `Program Files`, installed per machine with its uninstall entry under HKLM (see Per machine); every file of the package's File table is at the path its Directory table names and matches the manifest byte for byte; nothing else is in the install folder; `dusk-studio-plugin-host.exe` sits beside `DuskStudio.exe`; the all-users Start menu and desktop shortcuts exist and point at the installed executable; its FileVersion and its `--version` (run in a private profile) report the package version. It also snapshots the real user's Documents, Music, Desktop and Dusk Studio config folders and the entries at the top of the real home folder for `isolation-audit`. |
| `phase1-selftest` | headless `DUSKSTUDIO_RUN_SELFTEST=1` with stdout and stderr captured through `ProcessStartInfo` redirection: exit code 0, at least one `[PASS]`, no `[FAIL]`. |
| `phase2-handoff` | the first instance opens the shipped session through `DUSKSTUDIO_LOAD_SESSION` and the phase waits for its `[Dusk Studio/Load] session.json` line, then a second launch carrying `handoff.json` hands over and exits 0 within 30 s while the first instance stays alive, `GetForegroundWindow()` is its window afterwards, and its stderr shows `[Dusk Studio/Load] handoff.json` after the first load - the handoff is supposed to raise the window and load the path, which the exit code alone cannot see. Both launches share one private profile. |
| `phase3-session-close` | the session the payload ships is loaded through `DUSKSTUDIO_LOAD_SESSION` (waited for by its `[Dusk Studio/Load]` line), then two `WM_CLOSE` messages are posted back to back to the process's visible window titled Dusk Studio. Exit 0 within 50 s, at least eight `[Dusk Studio/shutdown] phase` markers, and `re-entry ignored: shutdown already in progress` from the second close landing on the latch. |
| `phase4-window-activation` | the four cases of [tests/window_activation_smoke_test.md](../tests/window_activation_smoke_test.md) against the installed app: an initial launch from Explorer, File > Open from inside, an Explorer handoff into a minimized window and one over an unsaved edit, each with Notepad in front. Each case passes on the foreground or on a taskbar flash (recorded through the shell hook); needs exactly one main window, and for the handoffs one `DuskStudio.exe` and a second process, a child of `explorer.exe`, that exited 0; and checks the load alert and the save prompt through UI Automation. For the Explorer launch, `DUSKSTUDIO_CONFIG_DIR` and `DUSKSTUDIO_MUSIC_DIR` are lent to Explorer through `HKCU\Environment`, with a `DUSKSTUDIO_REGRESS_ENV_OWNER` marker, and cleared after the launch and again in a `finally` block. The note says whether each case got the foreground or a flash; `shot-phase4-<case>.png` and `posts/phase4-window-activation-events.log` are the evidence. Notepad's saved session is backed up and put back when Notepad was not already running; the backup is dropped only once it is back, and a run folder that still holds it is kept. `temp_*` and `dusk-*` entries that appear in the account's `TEMP` meanwhile, which the Explorer launches put there, make the row a `WARN` and are listed in the trailer; they are left in place (see "What a run leaves on the hosts"). |
| `ipc-selftest` | headless `DUSKSTUDIO_RUN_IPC_SELFTEST=1` against the installed app and the `dusk-studio-plugin-host.exe` beside it, output captured the same way: exit code 0, a `PASS` line, no `FAIL` line. The note lists the round-trip count and latencies it reported. |
| `scenario-fixtures` | as on Linux, against the two staged roots. |
| `scenarios-headless` | `DUSKSTUDIO_RUN_SCENARIOS=all` against the installed app, 900 s budget in the guest. The whole output comes back and is judged by the same rules as the Linux leg: exit 0, no `[FAIL]`, the terminal `=== scenarios: ` line; skips in the note, missing fixtures in a `:fixtures` row. A run that hits its budget is announced before it is killed, screenshotted as `<leg>-stall.png`, and reported as `timed out in <case>`, the last case the suite started without finishing. |
| `scenarios-gui` | `DUSKSTUDIO_RUN_SCENARIOS=gui` on the guest desktop, 3600 s budget, judged the same way. `[DIRTY]` lines are listed. The app's GUI inventory must hold exactly `Get-RegressWindowsGuiCatalogCount` ordinary scenarios, the number the Linux `windows-gui-catalog` leg keeps in step with the source. |
| `gui-settings-defaults` | `tests/gui_settings_defaults.sh` for the guest: `gui.settings_defaults` with a seeded `app-config.properties`, both values, three launches each. |
| `gui-plugin-picker` | `SKIP`: its seeded cache names the LV2 fixture, and Windows builds no LV2 host. It runs on Linux. |
| `isolation-audit` | nothing in the real user's Documents, Music, Desktop, `%APPDATA%\Dusk Studio` or `%LOCALAPPDATA%\Dusk Studio`, no entry at the top of the real home folder (by name; the `NTUSER*` hive files are left out), and no `dusk-studio-*` entry in the real temp folder appeared, changed or went away since `msi-install`; the user environment (`HKCU\Environment`) names no `DUSKSTUDIO_*` variable, so a value phase 4 lent Explorer and failed to clear fails the run; and every folder a launch resolves (home, AppData, Documents, Music, temp, config, the Music folder) sits inside its private profile. Either an escape or a folder that does not resolve is a `FAIL`. The Profile known folder is logged, never judged (see Isolation). |
| `package-uninstall` | `SKIP`: the package is left installed. |
| `run-cleanup` | as for `--installed` below, in every mode: nothing running, the user environment clear, the run folder's top-level logs, phase 4's logs under `activation\`, and every launch's app log and `crash-*.txt` sent here (`posts/guest-*`), and the run folder removed, marker last. A folder whose evidence could not be read or sent (a refused read, a failed post, or more than 64 MB) is kept and fails the leg. The note gives the folder's size and the drive's free space. The trailer then lists under `left in the guest:` the installed package and anything a phase reported leaving. |

Every phase opens its own console from the Run dialog (Win+R, `powershell`):
a phase that calls `SetForegroundWindow` steals focus, so the next `send-key`
would land in the wrong window. A Start-menu search is not used, because while
the search index is not ready, as after a reboot, it sends the typed text to a
web search. `scripts/regress/windows/lib.ps1` is served in front of every
phase script and holds what they share: the report POST, the private profile,
the redirected launch with its bounded reads, and the snapshot. Constraints the
guest-side scripts have to respect, all of them things that have already gone
wrong here:

- `$host` and `$HOME` are read-only PowerShell automatic variables; a script
  assigning either dies before its POST.
- `"$name:"` inside a string is read as a drive-qualified variable. Write
  `"${name}:"`.
- `iex` runs in the console's session scope, so variables survive between
  phases. Every script assigns its own before reading them.
- A P/Invoke with a PowerShell scriptblock delegate (`EnumWindows`) throws under
  `iex`. The P/Invoke surface stays limited to direct calls.
- `Process.MainWindowHandle` is not the app's window. It is the first visible
  unowned window .NET enumerates, and the four drop-shadow windows JUCE puts
  around the main window qualify. A `WM_CLOSE` posted to one of them is dropped,
  so phase 3 closed nothing about one launch in four and read it as a quit that
  never started. Find the window by its title and owning process with
  `FindWindowEx` instead.
- PowerShell 5.1 sends a string body as ISO-8859-1 and reads redirected output
  in the OEM code page; the scripts POST UTF-8 bytes and read the app as UTF-8.
- The app writes `\r\n` on Windows; the runner strips the `\r` before judging.
- `WM_CLOSE` on a fresh launch is swallowed while the startup picker is open:
  `requestQuit` returns with a modal up. That is why phase 3 passes the session
  in through `DUSKSTUDIO_LOAD_SESSION`, which skips the picker entirely.
  Phases 1 to 3 depend on no screen coordinate and no synthesized input.
  Phase 4 clicks through `SendInput`, and checks first that the pixel it is
  about to click belongs to the window it means.
- Redirected stderr cannot be read with `ReadToEndAsync` while the app is still
  running: that task only completes when the pipe closes. The phases drain it
  one bounded `ReadLineAsync` at a time, which is how they wait for a marker
  mid run and how a hung app is noticed.
- The single-instance slot is keyed on the Windows user, not on the profile,
  so every phase first stops any running `DuskStudio.exe`: a leftover instance
  would take the next launch's handoff.

Screenshots, the raw report, the suite logs and the served payload all stay in
the run directory printed at the end (`$TMPDIR/dusk-regress-windows-<timestamp>/`).
A phase that runs past its deadline leaves `<leg>-timeout.png`, and long phases
leave a `<leg>-progress.png` every two minutes; read them before re-running:
something else driving the VM has been the cause before.

Overrides: `DUSK_REGRESS_VM`, `DUSK_REGRESS_LIBVIRT_URI` (default
`qemu+ssh://nomad/system`), `DUSK_REGRESS_HOST_IP` (default: looked up),
`DUSK_REGRESS_UAC_WAIT`, `DUSK_REGRESS_UAC_ACCEPT`.

#### Window activation against the installed package

```bash
mkdir -p "$HOME/dusk-scratch/tmp"
TMPDIR="$HOME/dusk-scratch/tmp" scripts/regress.sh windows --installed X.Y.Z
```

runs `phase4-window-activation` and `isolation-audit` against the MSI already
installed in the guest, with no payload, no install and no UAC prompt. It takes
about 4 minutes, and needs the guest and host set up as for package mode
(including the host tools package mode checks for), the guest's desktop left
alone while it runs, and no `DUSKSTUDIO_*` variable in the guest user's
environment. Close Dusk Studio in the guest first: the run stops any instance
it finds and does not start it again. Its legs, after `host-servers`, `guest-wake` and `console-probe`:

| Leg | What it proves |
|---|---|
| `installed-check` | stands in for `msi-install`: exactly one Dusk Studio is installed for all users, at X.Y.Z, under `Program Files`; its `DuskStudio.exe` FileVersion and `--version` report X.Y.Z. Records the executable and the real-profile snapshot for the audit in a run folder of its own. |
| `phase4-window-activation` | as in package mode. |
| `isolation-audit` | as in package mode, against the snapshot `installed-check` took. |
| `run-cleanup` | leaves the guest clean: no `DuskStudio.exe` or plug-in host running, no `DUSKSTUDIO_*` variable in the user environment, the run folder's logs and the app's logs and crash reports sent to this box, and the run folder removed (only with its `.dusk-regress-run` marker, which goes last). It first waits up to 90 s for a phase 4 the host stopped waiting for to finish putting Notepad's saved session back, and leaves the run folder, backup included, when it has not. Variables phase 4 lent and left behind still fail the leg, and are cleared when phase 4's owner marker is with them. |

### Windows source

`scripts/regress.sh windows-source`
builds this checkout's HEAD (detached is fine; uncommitted changes are not
included) in the same `win11` guest over ssh, in a tree configured the way
`windows-tests.yml` configures CI's: Ninja, MSVC x64 Release, the vcpkg
`x64-windows-static` packages, the donor at `DONOR_REV`, DAF at `DAF_REV`,
the pinned Mesa. It takes no options and needs no UAC. It does not install
Dusk Studio, but its update step reinstalls Mesa, Python and the vcpkg
packages when the file that pins them changes, and the first run creates the
guest tree and clones its dependencies.

```bash
scripts/regress.sh windows-source
DUSK_REGRESS_WIN_ROOT='C:\Users\marc\other-tree' scripts/regress.sh windows-source
```

Every run first replaces `<tree>\regress\` in the guest with
`scripts/regress/windows/source/`, so the guest never runs a stale script. The
guest's ssh shell is PowerShell; each remote command is a single PowerShell line
ending in `exit $LASTEXITCODE`, and the scripts that must work before or
without that copy, the preflight, the cancel, the tidy at the end and `clean`,
travel inline as `-EncodedCommand` with `inline-lib.ps1` in front of them.
Closing an ssh session does not end the processes under it,
so a leg that times out, loses its connection or is interrupted (Ctrl-C) sends the cancel, which ends everything whose
command line names the tree, the inline scripts included: those carry the tree
only inside their `-EncodedCommand`, which the cancel and the preflight's busy
check decode. If that cannot be confirmed the leg says so;
check the guest before the next run, since the preflight refuses a busy tree.

| Leg | What it proves |
|---|---|
| `vm-preflight` | the guest answers over ssh, its clock is within 60 s of this box's (see "Guest clock" below), rustup in the account's `.cargo\bin` runs the Rust release in `RUST_TOOLCHAIN`, nothing is already running in the tree, the tree is the runner's (its `.dusk-regress-tree` marker, written when the run creates the tree or adopts one an older runner made), `<tree>\tmp` and the last run's `regress\` (with its bundle) removed, then its drive has the free space floor for a cold or a warm run, and the scripts are copied. A failure ends the run. Build outputs stamped more than 2 s (FAT's write time granularity) after the guest's now remove `src\build-tests` so the run builds from nothing, and so does a folder in or above it that the scan could not list; sources and dependencies stamped in the future are stamped back to now; any of these makes the row a `WARN`. The scan reaches paths past MAX_PATH through the `\\?\` prefix. It runs only in the guest and is checked by hand there on a scratch tree; the contract test holds only the script text to it. |
| `update` | the tree is at HEAD: the merge base with `origin/main` (and any other commit the local ones stand on) fetched from GitHub by hash, the local commits sent as a git bundle, submodules synced, the donor at `DONOR_REV`, DAF at `DAF_REV`. Mesa and Python are reinstalled when `scripts/fetch-windows-software-opengl.ps1` changed, the vcpkg packages when `vcpkg.json` did. |
| `snapshot-check` | CI's "Check regression profile snapshots" step: its script is read from the `windows-tests.yml` at HEAD, copied to `<tree>\regress\snapshot.ps1` and run from there with `-File` (so the cancel and the busy check find it by the tree on its command line), in the guest's checkout under Windows PowerShell, with `$ErrorActionPreference` at `Stop` and the step's exit code, as the step runs, but with `TEMP` and `TMP` in the tree's `tmp\` instead of the shared account's, and `-ExecutionPolicy Bypass` (the guest's is `Restricted`, where CI's runners let a script run). An error comes back as text, not as the CLIXML a redirected error stream would carry. A workflow whose step is gone, is no longer `shell: powershell` or no longer runs `tests\windows_regress_snapshot.ps1` fails the leg rather than checking nothing. |
| `build` | `DuskStudio`, `dusk-studio-tests` and `dusk-windows-software-opengl-probe`, CI's targets, at `-j10` (`DUSK_WIN_JOBS` in `env.cmd`), reconfiguring first when the configure script changed. A failure's note counts the compile and link errors and names the first. A build in which ninja did work records the commit in `stamps\built-commit` in the same remote call. One in which it printed `no work to do` at a commit other than the recorded one goes through `built-check.ps1` in that call: the leg fails, and the legs that would test that build are skipped, when a file that changed between the two is one the build reads by ninja's own record: `build.ninja` for sources and generated inputs, its deps log for headers, in both the absolute form and the form relative to the build folder that MSVC's deps keep. A submodule counts by the files that changed inside it. When ninja re-ran CMake first, the configure inputs on the `RERUN_CMAKE` edge compared correctly and do not count, but every other edge still does; an input-less `phony` edge, which only lets a path go missing, never counts. A change to documents, to CMake inputs alone, or to sources this platform does not compile passes and is recorded. When the old commit or a submodule's commits are not in the guest's clones, or ninja's deps log cannot be read, or nothing is recorded yet, the row is a `WARN` and nothing is recorded, so the doubt stays until a build does work. `built-check.ps1` runs only in the guest; the contract test drives the leg around it through a stand-in, and its own cases are checked by hand on the guest: a docs-only change, a CMake-only change after ninja re-ran CMake, a compiled source change, a header-only change, each against a recorded commit. |
| `mesa` | CI's "Verify packaged Mesa selects llvmpipe" step, and the fixture plug-ins and app files CI's upload steps require. |
| `ctest-inventory` | every test name the `windows-tests.yml` at HEAD requires is in the CTest inventory. The names are read from the workflow, so the two never drift; finding none fails. |
| `ctest` | The full suite uses two workers like CI. Cases marked `RUN_SERIAL` run alone. The note names failed tests. |
| `footprint` | after every run that passed `vm-preflight`, pass or fail: `head.bundle` and `<tree>\tmp` removed, then the tree's size, its largest parts under the table, and the drive's free space. |

**Guest clock.** Before anything else, `vm-preflight` reads the guest's UTC
clock and fails when it is more than 60 s from this box's, with both times and
how far apart they are. The guest's real-time clock keeps the host's local time
(libvirt `clock offset='localtime'`); while the guest's time zone differs from
the host's, Windows reads it as hours off from boot until its first time sync,
then steps back. A tree built before that step has objects stamped later than
any source checked out after it, and ninja builds nothing: on 2026-11-16 a run
passed 2009 tests for a commit that has 2030. Wait for the sync, or set the
guest's time zone to the host's; the runner never changes the guest's settings.
60 s is well past the drift between two time syncs, and the ssh round trip is
measured around the reading rather than counted against it; the fault it is for
is hours.

A failed `update` or `build` turns the legs after it into `SKIP` rows; a failed `snapshot-check` does not stop the build. Timings
on the guest on `nomad`: about 5 minutes for ctest; a build after a DAF move
rebuilds the native UI.

Prerequisites on this box: the key (`~/.ssh/dusk_winvm`), the way to the guest (see
"Where the guest runs") and an `origin/main` ref, whose merge base with HEAD is a
commit GitHub has. In the guest: the tree,
which the first run creates; its tool prerequisites and the per-script table are
in [scripts/regress/windows/source/README.md](../scripts/regress/windows/source/README.md).
Never reboot or destroy the guest for this leg.

Overrides: `DUSK_REGRESS_WIN_HOST` (default `marc@192.168.122.85`),
`DUSK_REGRESS_WIN_KEY`, `DUSK_REGRESS_WIN_ROOT` (default
`C:\Users\marc\dusk-audit-win`; plain names only, since it is spliced into
command lines), `DUSK_REGRESS_WIN_FREE_COLD_GB` and
`DUSK_REGRESS_WIN_FREE_WARM_GB`, and in the guest the `DUSK_WIN_*` tool paths in
`env.cmd`.

### Adding a leg

1. Write the check as a shell function in the platform's script that returns 0
   for pass, non-zero for fail, and prints its own detail.
2. Register it with `regress_leg "<name>" <function>` in leg order, or
   `regress_leg_soft` when a `warn:` line in its output should downgrade it to
   `WARN` instead of failing the run, or `regress_skip "<name>" "<reason>"` when
   the environment cannot run it. A `SKIP` needs a reason that says what to run
   by hand instead.
3. For a Windows leg, add a `.ps1` under `scripts/regress/windows/`, map it to a
   short served name in `install_scripts` (the name is typed one keystroke at a
   time), register it with `guest_leg "<name>" <served name> <deadline>`, and
   end it with the two contract lines the runner waits for, `<name>` being the
   leg's name:

   ```
   REGRESS-PHASE <name> RESULT PASS|FAIL
   REGRESS-PHASE <name> END
   ```

   `lib.ps1` is served in front of it, so its helpers (`Get-RegressExe`,
   `New-RegressSandbox`, `Invoke-RegressApp`, `Invoke-RegressPost`) are there
   to use, and every launch of the app goes through a private profile. The host
   substitutes `@@HOSTIP@@`, `@@ROOT@@`, `@@VERSION@@`, `@@MSI@@`,
   `@@INSTALLMODE@@` and `@@UACWAIT@@` when serving, plus any `NAME=value` pairs
   the `serve_script` line passes, and refuses to serve a script with a
   placeholder left over. `REGRESS-NOTE` and `REGRESS-WARN` lines go into the
   leg's note, the second making it a `WARN`.

   For the Windows source leg, add a `.cmd` under
   `scripts/regress/windows/source/` that calls `env.cmd` first and names the
   tree on the command line of anything long-running (the cancel finds the
   guest processes by it), and register it with `regress_leg` around
   `win_run <deadline> "$(remote_cmd <script>)"`.
4. `bash -n` and `shellcheck` every script you touched. There is no PowerShell
   on this box: parse a changed `.ps1` in the guest with
   `[System.Management.Automation.Language.Parser]::ParseInput` before a full
   run, since a script that does not parse never posts and the leg only fails
   at its deadline.
5. If the leg greps a string out of the app's output, pin that string in
   [tests/stderr_marker_contract.cpp](../tests/stderr_marker_contract.cpp). A
   reworded marker still compiles and still runs; without the contract case the
   leg quietly stops asserting anything and keeps passing.

---

## Part 10 - Release

### Release order

Releases ship from `main`, which is where 0.14.0 and later are tagged.
`release/0.12` and `release/0.13` are historical: they carry the `v0.12.6` and
`v0.13.2` tags and receive no further work.

The order is load-bearing. Replace `X.Y.Z` with the release version throughout.
Set `RELEASE_VERSION=X.Y.Z` in the shell used for the guarded commands.

[`CPACK_PACKAGE_CONTACT`](../CMakeLists.txt) holds the maintainer address and
feeds only DEB/RPM package metadata. Neither format is among the seven assets the
current tag workflows publish, so nothing a tagged release produces uses it.

Before step 1, `scripts/check-pins.sh` must say both pins are current; move
them first if it does not ("Moving the donor and DAF pins" in Part 5). The
release workflow refuses a tag built from a pin that is behind, so run the
script once more right before pushing the tag: if it now reports a pin behind,
move that pin in a new release commit. **Re-run failed jobs** on a tag workflow whose gate passed does
not run the gate again, so a platform job that failed can be retried;
**Re-run all jobs** does.

1. Finish the `## [X.Y.Z] - Unreleased` section in
   [CHANGELOG.md](../CHANGELOG.md), then run
   [`scripts/bump-version.sh`](../scripts/bump-version.sh)
   `"$RELEASE_VERSION" "<one-line notes>"`. The script requires the exact
   unreleased changelog heading, writes `VERSION`, prepends the AppStream
   release entry, and updates the summary in
   [packaging/RELEASE-NOTES.md](../packaging/RELEASE-NOTES.md). It aborts if
   either metadata file or insertion marker is unavailable. Require the diff
   to contain all three expected metadata changes before proceeding.
2. Replace `Unreleased` in that changelog heading with the release date, then
   prove the four metadata files agree on the day you tag:

   ```bash
   scripts/release-metadata-check.sh --date "$(date -u +%F)"
   ```

   It stops on a heading dated any other day, a `VERSION` or AppStream entry
   that disagrees with it, or an empty release-notes summary; the tag workflow
   repeats the check against the tagged commit's own date. Review and verify
   all release metadata.

   A release commit that has already landed and is tagged on a later day
   cannot pass the `--date` form, here or in step 5, and `main` may by then
   head the next version as `Unreleased`. The guard for such a tag is the
   form the tag workflow runs, against the release commit. Set
   `RELEASE_COMMIT` to that landed commit first, as step 4 records it:

   ```bash
   meta="$(mktemp -d)"
   git archive "${RELEASE_COMMIT:?set RELEASE_COMMIT to the landed release commit}" \
     VERSION CHANGELOG.md packaging | tar -x -C "$meta"
   scripts/release-metadata-check.sh --root "$meta" --tag "v$RELEASE_VERSION" \
     --commit-date "$(git log -1 --format=%cs "$RELEASE_COMMIT")"
   rm -rf "$meta"
   ```

   It requires the heading to be dated within a day of that commit. The
   release then carries the heading's date, not the day of the tag.

   Then run the Patreon freshness check from the primary
   checkout, not a `.codex/worktrees/*` issue worktree:

   ```bash
   (
     set -e
     python3 - <<'PY'
   import json
   from pathlib import Path
   config_path = Path.home() / ".config" / "dusk-audio" / "patreon.json"
   overrides = json.loads(config_path.read_text(encoding="utf-8")).get("name_overrides", {})
   if overrides:
       raise SystemExit(
           "STOP: local Patreon name_overrides are not available to release workflows"
       )
   PY
     DONOR_REV=$(tr -d '[:space:]' < DONOR_REV)
     [[ "$DONOR_REV" =~ ^[0-9a-f]{40}$ ]] \
       || { echo "STOP: DONOR_REV does not hold a valid commit" >&2; exit 1; }
     git -C ../plugins cat-file -e "$DONOR_REV^{commit}" 2>/dev/null \
       || git -C ../plugins fetch origin "$DONOR_REV"
     git -C ../plugins show "$DONOR_REV:plugins/shared/PatreonBackers.h"
     env -u DUSK_PLUGINS_PATH scripts/update-patrons.py --dry-run
   )
   ```

   If the script stops because sibling headers are out of sync, reconcile those
   local copies and rerun it; that error is separate from Patreon freshness.
   The block also stops when the local config contains `name_overrides`, because
   the release workflows do not receive those mappings and would inject
   different display names. Clear the mappings only if the unmodified Patreon
   names are intended; otherwise stop and add reviewed workflow propagation.
   The command reads the donor commit from the `DONOR_REV` file, the one every
   build and release workflow clones. Compare the reported `champions`, `patrons`,
   `supporters`, and `hugs` tiers with the
   header printed from that exact revision. The dry run rewrites no header and
   never refreshes tokens: your config and the Actions secrets of
   `dusk-audio/dusk-studio` and `dusk-audio/dusk-audio-plugins` hold the same
   pair, and a refresh in one place can leave the others holding dead tokens.
   If Patreon rejects the access token, run
   `scripts/update-patrons.py --refresh-tokens` from this checkout. It refreshes
   the pair once, saves it in `~/.config/dusk-audio/patreon.json` and writes all
   four `PATREON_*` Actions secrets of both repositories through `gh`. When a
   secret write fails, the new pair is already saved, and `--push-secrets`
   retries the writes. If the live tiers differ from the committed header,
   require all four Patreon Actions secrets: the release workflow's
   `supporters` job fetches the live list once and every platform build
   compiles it. Without those secrets, stop: the workflow warns and ships the
   committed list.
3. Run `scripts/regress.sh prepush` and the JUCE gate. GitHub checks the commit on
   Linux and Windows once it is pushed, and `scripts/regress.sh mac --report` on macOS.

   ```bash
   (
     set -e
     export TMPDIR="$HOME/dusk-scratch/tmp"
     scripts/regress.sh prepush
     bash tools/juce-gate.sh
   )
   ```

   Stop if either fails.
4. Commit the reviewed metadata and verified changelog. Record the exact
   commit with `RELEASE_COMMIT=$(git rev-parse HEAD)`. The guarded checks in
   the next step confirm that commit contains `RELEASE_VERSION`.
5. Land that exact commit on `origin/main` before creating a tag, by direct
   push or PR as repository rules require. Fetch the remote state and require
   the recorded commit to be contained in it:

   ```bash
   (
     set -e
     git fetch origin main
     git merge-base --is-ancestor \
       "${RELEASE_COMMIT:?record RELEASE_COMMIT after committing metadata}" origin/main \
       && echo "landed on origin/main" \
       || { echo "STOP: release commit is not on origin/main" >&2; false; }
     test "$(git show \
       "${RELEASE_COMMIT:?record RELEASE_COMMIT after committing metadata}:VERSION" \
       | tr -d '[:space:]')" = \
       "${RELEASE_VERSION:?set RELEASE_VERSION first}"
     git show \
       "${RELEASE_COMMIT:?record RELEASE_COMMIT after committing metadata}:CHANGELOG.md" \
       | grep -E '^## \[[0-9]+\.[0-9]+\.[0-9]+\] - [0-9]{4}-[0-9]{2}-[0-9]{2}$' \
       | grep -F "## [${RELEASE_VERSION:?set RELEASE_VERSION first}] - "
     meta="$(mktemp -d)"
     trap 'rm -rf "$meta"' EXIT
     git archive \
       "${RELEASE_COMMIT:?record RELEASE_COMMIT after committing metadata}" \
       VERSION CHANGELOG.md packaging | tar -x -C "$meta"
     scripts/release-metadata-check.sh --root "$meta" \
       --tag "v${RELEASE_VERSION:?set RELEASE_VERSION first}" --date "$(date -u +%F)"
   )
   ```

   For a tag on a later day than the release commit, the last command takes
   `--commit-date "$(git log -1 --format=%cs "$RELEASE_COMMIT")"` in place of
   `--date "$(date -u +%F)"`. Do not continue if any guard fails. If the
   landing method rewrote the commit, identify the exact landed commit,
   re-record `RELEASE_COMMIT`, and repeat the metadata and containment checks.

   Then check out `RELEASE_COMMIT`, wait for GitHub's checks of it, run
   `scripts/regress.sh mac --report` (it only sends the result when the pull request's
   last commit had the same files), and run the whole-release pass (the first table of Part 9b), half an hour or less with all
   three systems. It stops at the first thing that fails:

   ```bash
   TMPDIR="$HOME/dusk-scratch/tmp" scripts/regress.sh release
   ```
6. Tag the exact guarded commit and push only that tag:

   ```bash
   git tag -a "v${RELEASE_VERSION:?set RELEASE_VERSION first}" \
     -m "Dusk Studio ${RELEASE_VERSION}" \
     "${RELEASE_COMMIT:?record RELEASE_COMMIT after committing metadata}"
   git push origin "refs/tags/v${RELEASE_VERSION:?set RELEASE_VERSION first}"
   ```

7. A `v*` tag starts [`Dusk Studio release`](../.github/workflows/release.yml).
   Its preflight rejects a tag that does not equal `v$(cat VERSION)` and proves
   the private-repository token can write before any platform build starts.
   Linux, macOS, Windows, and manual jobs then run in parallel. Only after all
   four succeed does one publisher assemble the assets, create `SHA256SUMS`,
   and write to `dusk-audio/dusk-studio-releases`.

Do not announce the release when the workflow merely turns green; complete the
acceptance checks below first.

### Windows code signing

An unsigned MSI raises SmartScreen's "Windows protected your PC" on every
download, and the user has to choose More info and then Run anyway. Most people
do not.

**The certificate.** Since June 2023 both OV and EV code-signing certificates
are issued on hardware tokens or through a cloud signing service; a `.pfx` file
you can hand a hosted runner is no longer something a CA will sell you. That
leaves two practical routes:

- **Azure Trusted Signing**, roughly 10 USD a month, is the CI-friendly one.
  Microsoft holds the key and the runner authenticates to it, so there is no
  token and no secret certificate. This is the recommended route.
- **A hardware token** with an OV or EV certificate, which a hosted runner
  cannot reach. It needs a self-hosted Windows runner with the token attached,
  or signing by hand before upload.

The workflow supports a PFX as well, because an existing certificate, an
internal CA, or a test certificate is still worth being able to use. It is not
the route to plan a release around.

**OV against EV.** EV carries SmartScreen reputation immediately. OV starts
from nothing and accrues reputation as downloads accumulate, so the first users
of a fresh OV certificate may still see the warning. Azure Trusted Signing
behaves like OV in this respect.

Uploading the Azure Trusted Signing secrets, after creating the account,
certificate profile, and an app registration with the Trusted Signing Certificate
Profile Signer role:

```bash
gh secret set AZURE_TENANT_ID --repo dusk-audio/dusk-studio
gh secret set AZURE_CLIENT_ID --repo dusk-audio/dusk-studio
gh secret set AZURE_CLIENT_SECRET --repo dusk-audio/dusk-studio
gh secret set TRUSTED_SIGNING_ENDPOINT --repo dusk-audio/dusk-studio   # https://<region>.codesigning.azure.net
gh secret set TRUSTED_SIGNING_ACCOUNT --repo dusk-audio/dusk-studio
gh secret set TRUSTED_SIGNING_PROFILE --repo dusk-audio/dusk-studio
```

Or, for the PFX route:

```bash
base64 -w0 code-signing.pfx | gh secret set WINDOWS_CERT_PFX_BASE64 --repo dusk-audio/dusk-studio
gh secret set WINDOWS_CERT_PASSWORD --repo dusk-audio/dusk-studio
```

The job takes the PFX route when both of those are set, otherwise Azure when
all six are, and ships the MSI unsigned with a notice when neither set is
complete, on a tag as on a `workflow_dispatch` run.

Both executables are signed before the MSI is built, then the MSI itself:
signing only the installer would leave the binaries it lays down unsigned, and
those are what the user runs. Every signature carries an RFC 3161 timestamp, so
it outlives the certificate. `signtool verify /pa /v` on all three files, plus a
check that each carries a countersignature, is the acceptance step.

### macOS signing and notarization

Gatekeeper blocks an unnotarized DMG until the user approves it in System
Settings, so notarization is the goal once the project pays for the Developer
Program; until then the DMG ships ad-hoc signed with the first-open steps in
`QUICKSTART.md`.

Procuring the credentials, once:

1. **Apple Developer Program membership**, 99 USD a year, for the Dusk Audio
   entity. Notarization is not available without it.
2. **A Developer ID Application certificate.** In Xcode, Settings, Accounts,
   Manage Certificates, then add a Developer ID Application certificate. Export
   it from Keychain Access as a `.p12` with a password. Developer ID
   Application is the right type: Mac App Distribution is for the App Store and
   Gatekeeper will not accept it for a direct download.
3. **An App Store Connect API key** for notarization, from App Store Connect,
   Users and Access, Integrations, keys. Give it the Developer role and
   download the `.p8` once; it cannot be downloaded again. Note the key ID and
   the issuer ID shown beside it.

An API key is used rather than an Apple ID and app-specific password because
the key does not expire when a password changes and carries no second factor.

Uploading the six secrets:

```bash
base64 -i DeveloperID.p12 | gh secret set MACOS_CERT_P12_BASE64 --repo dusk-audio/dusk-studio
gh secret set MACOS_CERT_PASSWORD --repo dusk-audio/dusk-studio
gh secret set MACOS_TEAM_ID --repo dusk-audio/dusk-studio          # the 10-character team ID
gh secret set NOTARY_KEY_ID --repo dusk-audio/dusk-studio          # the API key ID
gh secret set NOTARY_ISSUER_ID --repo dusk-audio/dusk-studio       # the issuer UUID
base64 -i AuthKey_XXXXXXXX.p8 | gh secret set NOTARY_KEY_P8_BASE64 --repo dusk-audio/dusk-studio
```

Keep the `.p12` and the `.p8` somewhere safe offline. The `.p8` in particular
cannot be re-downloaded.

What the macOS job then does on a `v*` tag: imports the certificate into a
keychain of its own and runs `cpack` with the identity in
`DUSKSTUDIO_CODESIGN_IDENTITY`. CPack's install stage runs
`scripts/finalize-macos-bundle.sh`, which signs the bundled dylibs, the plugin
host and then the bundle with that identity, `--options runtime`, a secure
timestamp and, for the plugin host and the bundle, the app's entitlements.
The job then signs the DMG, submits it to the notary service and waits,
staples the ticket, and requires `spctl --assess` to report `accepted` with
`source=Notarized Developer ID` before anything is published. With any secret
missing the variable is empty, the install stage signs ad hoc with the
configured `-`, and the job says so and carries on, on a tag as on a
`workflow_dispatch` run.

The install-stage signature is the one the DMG ships, because installing the
bundle rewrites its load commands and invalidates the build-tree signature. To
sign a local package with your own identity, set the variable for `cpack`:
`DUSKSTUDIO_CODESIGN_IDENTITY="Developer ID Application: <name> (TEAMID)" cpack -G DragNDrop -C Release`
from the build directory. A configure-time
`-DDUSKSTUDIO_CODESIGN_IDENTITY` is the fallback when the variable is unset.
`release-mechanics-contract` runs the finalizer the way the release job's
`cpack` step does, on both routes, and fails if the staged code would carry
any identity other than the imported one.

### Release signing key

`SHA256SUMS` is signed, and the signature ships as a seventh asset. A checksum
published next to the artifact proves a download is intact; the signature is
what a user can check against a key obtained separately.

The key pair is generated once. Do this on a machine you trust, not a runner:

```bash
gpg --batch --quiet --gen-key <<'EOF'
%echo generating the Dusk Studio release signing key
Key-Type: eddsa
Key-Curve: ed25519
Key-Usage: sign
Name-Real: Dusk Audio Release Signing
Name-Email: releases@duskaudio.com
Expire-Date: 0
Passphrase: <a long random passphrase>
%commit
EOF

KEY=$(gpg --batch --with-colons --list-secret-keys releases@duskaudio.com \
        | awk -F: '$1 == "sec" { print $5; exit }')
gpg --armor --export "$KEY" > packaging/release-signing.pub
gpg --armor --export-secret-keys "$KEY" | base64 -w0 > release-secret.b64
```

Commit `packaging/release-signing.pub`, replacing the placeholder text. Until
that file holds a key the workflow signs but warns that it could not verify the
signature against a committed key; once it does, a signature the key cannot
verify fails the release.

Upload the two secrets to the repository, then destroy the exported copy:

```bash
gh secret set RELEASE_SIGNING_KEY --repo dusk-audio/dusk-studio < release-secret.b64
gh secret set RELEASE_SIGNING_KEY_PASSWORD --repo dusk-audio/dusk-studio
shred -u release-secret.b64
```

Keep an offline backup of the secret key. Losing it means a new key, and every
user who pinned the old one has to be told.

A `v*` tag fails before publishing anything when either secret is missing, so a
release cannot go out unsigned. A `workflow_dispatch` run skips signing with a
notice, since it publishes nothing.

To verify a published release by hand:

```bash
gpg --import packaging/release-signing.pub
gpg --verify SHA256SUMS.asc SHA256SUMS
sha256sum --check SHA256SUMS
```

### Smoke-testing a published artifact

The workflow proves the artifact builds. It does not prove it runs anywhere
else. Download each asset and run it through
[`scripts/release-smoke-test.sh`](../scripts/release-smoke-test.sh) (Linux and
macOS) or
[`scripts/release-smoke-test.ps1`](../scripts/release-smoke-test.ps1)
(Windows):

```bash
scripts/release-smoke-test.sh linux dusk-studio-X.Y.Z-Linux-x86_64.tar.xz
scripts/release-smoke-test.sh macos dusk-studio-X.Y.Z-macOS-arm64.dmg
pwsh -NoProfile -File scripts/release-smoke-test.ps1 dusk-studio-X.Y.Z-Windows-x64.msi
```

Each script unpacks or mounts the artifact in a scratch directory, checks
`packaging/contents.txt` and gives `--version` 30 seconds to report the exact
version from the file name. On Linux and macOS the packaged app has 180 seconds
to complete its headless self-test. The packaged plug-in host gets a separate
30 seconds to scan an empty CLAP file and return an empty descriptor list.
This checks the scanner protocol. The scenario suites test actual plug-ins.

Nothing is installed and no system location is touched. On Linux the app is
launched under a private Xvfb display; never run this against a live session.

Windows coverage is narrower: the MSI is extracted rather than installed, since
installing needs elevation, and the `DUSKSTUDIO_RUN_SELFTEST` leg the Unix
script runs is omitted. The Windows leg of the regression runner runs both
self-tests against an installed package: `phase1-selftest` runs
`DUSKSTUDIO_RUN_SELFTEST`, and `ipc-selftest` runs
`DUSKSTUDIO_RUN_IPC_SELFTEST`.

### Package contents

[`packaging/contents.txt`](../packaging/contents.txt) is the contract for what
every package must contain: one `<platform><TAB><path>` record per required
file, relative to that package's own install root. Each of the three packaging
jobs runs
[`scripts/verify-package-contents.sh`](../scripts/verify-package-contents.sh)
against the built artifact before staging it, so a packager that stops shipping
a file fails the release rather than the user's first launch. Windows is matched
by file name rather than path, because an MSI is a database and 7z flattens it
on extraction. Adding a file to one package means adding its record here, and
the `package-contents-checker` ctest case covers the checker itself. Project
templates are deliberately absent: they ship as code in
`src/session/SessionTemplates.h` and reach the user through File -> New, so
there is no file to verify.

### Tag assets and acceptance

A complete `vX.Y.Z` release has exactly these seven assets:

- `dusk-studio-X.Y.Z-Linux-x86_64.tar.xz`
- `dusk-studio-X.Y.Z-Linux-aarch64.tar.xz`
- `dusk-studio-X.Y.Z-macOS-arm64.dmg`
- `dusk-studio-X.Y.Z-Windows-x64.msi`
- `MANUAL.pdf`
- `SHA256SUMS`
- `SHA256SUMS.asc`

The publisher downloads all five payloads into one job and refuses to publish
unless their exact filenames are present. It writes a sorted, lowercase
`SHA256SUMS` with five entries, verifies it locally, signs it into
`SHA256SUMS.asc`, and uploads all seven assets together.

Before announcement, run
[`scripts/verify-release-assets.sh`](../scripts/verify-release-assets.sh)
`vX.Y.Z`. It fails if an expected asset class is missing or duplicated, an
unexpected asset exists, or the release body's summary slot is missing or
empty. It matches every asset name exactly, including the `macOS-arm64` and
`Windows-x64` suffixes, but it reads names only and never opens a payload, so
it cannot prove the architecture of what is inside one. Summary-slot
validation applies to v0.13.0 and later; older release bodies predate the
markers and are expected to fail that check.
Download the assets into a clean directory and perform the
manual checks that the script cannot cover:

- Confirm the populated release summary is correct for this version. The
  verifier rejects an empty slot but cannot judge editorial accuracy.
- Confirm all seven filenames exactly match the list above. Inspect the
  executable inside the DMG and MSI and confirm arm64 and x64 respectively;
  do not infer architecture from the filename. The DMG's top level must hold
  what the `macos` records of `packaging/contents.txt` name and nothing else:
  `DuskStudio.app`, the `Applications` link to `/Applications`, `LICENSE`,
  `LICENSES.txt` and `QUICKSTART.md`. `verify-package-contents.sh` proves
  those are there, not that nothing else is; a `share/` tree of XDG desktop
  files in it is a Linux install rule leaking into the macOS package.
- Run `sha256sum --check SHA256SUMS` against the downloaded payloads and
  require every one of the five to pass. A payload rebuilt after the checksums
  were written passes the name check and fails here, which is the point.
- Open `MANUAL.pdf`; confirm the figures render and the sharp and flat
  accidentals display correctly.
- Extract both Linux tarballs and smoke each binary only on its matching
  architecture, under a private Xvfb display with `WAYLAND_DISPLAY` unset.
  Never let a release binary touch the live Wayland session. DAF/DGL windows
  that require GLX belong in the hardware pass.
- Inspect the tarball, DMG, and MSI payloads. Each must be Dusk-only, with no
  `JUCE-*` paths, and each must contain the complete
  [LICENSES.txt](../LICENSES.txt), not merely a file by that name.
- Run the
  [window-activation smoke test](../tests/window_activation_smoke_test.md)
  against the release: its four cases through
  `scripts/regress.sh mac --window-activation-only` and
  `scripts/regress.sh windows --installed X.Y.Z`, each with
  `TMPDIR="$HOME/dusk-scratch/tmp"` (package mode runs them too), the Linux
  ones in `scripts/regress.sh linux --release-run`,
  and its "What still needs a person" checks by hand.
- In every bundled `LICENSES.txt`, confirm the full-text section is present and
  the JUCE-bundled entries cover HarfBuzz, SheenBidi, libjpeg, libpng, zlib,
  FLAC, and Ogg/Vorbis. If a future SheenBidi source adds a NOTICE file, ship
  that file alongside its license text.

The release is accepted only when the asset/body check, checksum verification,
PDF inspection, private-Xvfb smoke tests, payload inspection, window-activation
smoke tests, and license checks all pass.

---

## Quick reference card

```bash
BUILD APP        cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j6
RUN              ./build/DuskStudio_artefacts/Release/DuskStudio
SELF-TEST        scripts/run-selftest-xvfb.sh
BUILD TESTS      cmake -S . -B build-tests -DDUSKSTUDIO_BUILD_TESTS=ON && cmake --build build-tests --target dusk-studio-tests -j6
RUN TESTS        ctest --test-dir build-tests --output-on-failure
ASAN / TSAN      -DDUSKSTUDIO_ENABLE_ASAN=ON  /  -DDUSKSTUDIO_ENABLE_TSAN=ON
OVERRIDE DEPS    -DJUCE_PATH=…  -DDUSK_PLUGINS_PATH=…

THE HEART        AudioEngine::audioDeviceIOCallback()              src/engine/AudioEngine.cpp
THE DATA         src/session/Session.h
THE PATTERN      ChannelStrip::updateEqParameters()                src/dsp/ChannelStrip.cpp
THE NERVOUS SYS  UI writes atom → audio reads atom → audio writes meter atom → UI timer reads it
THE RULES        Part 3's thread table — no alloc / lock / I/O / UI on the audio thread
```

---

*Maintained by hand. When you change a subsystem, update the relevant part here — this document is only useful if it stays true.*
