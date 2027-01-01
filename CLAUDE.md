# Dusk Studio — instructions for coding agents

Codex reads this file through the `AGENTS.md` symlink. Edit this file when updating project instructions.

Dusk Studio is a portastudio-style DAW for Linux, C++17. It is being actively de-JUCE'd (see **De-JUCE — no new JUCE** below; read it before writing any new code). The authoritative spec is [DuskStudio.md](docs/DuskStudio.md). Read it before changing anything non-trivial.

## Architecture cheat-sheet

- **Audio backend**: native `dusk` PipeWire backend ([src/engine/pipewire/](src/engine/pipewire/)), primary; native ALSA fallback. (The old JUCE-JACK shim is deleted — don't reintroduce a JUCE audio-device path.)
- **DSP**: extracted from the user's existing Dusk Audio plugins at `/home/marc/projects/plugins/`. The framework-free shared DSP headers live in the donor's `plugins/shared-daf/dsp/` (`FourKEQDSP.hpp`, `DuskOversampler.hpp`, `DuskFilters.hpp`), next to per-plugin `core/` directories such as `plugins/multi-comp/core/` and `plugins/multi-q/core/`, so both Dusk Studio and the Dusk plugins are single-source-of-truth consumers. Configure fetches the plugins repo at the commit in [DONOR_REV](DONOR_REV) into `build/_deps/dusk-plugins`; `-DDUSK_PLUGINS_PATH=../plugins` builds against your plugins checkout instead, so header edits there reach the next Dusk Studio build.
- **JUCE**: 8.x, resolved via `-DJUCE_PATH` or sibling `../JUCE` (same scheme as the Dusk plugins repo); on Linux the sibling `../JUCE-wayland` fork comes first (see Cross-OS dev below).
- **Native plugin hosts**: CLAP (`src/engine/clap/`; Linux, macOS, Windows), LV2 (`src/engine/lv2/`, lilv/suil via pkg-config; Linux, macOS), VST3 (`src/engine/vst3/`, Steinberg SDK hosting subset via the `external/vst3sdk` submodule — Dusk-owned mirror `dusk-audio/vst3sdk`, tag `dusk-vst3sdk-v1`, GPL-3.0 arm; Linux, macOS, Windows) and Audio Unit (`src/engine/au/`; macOS). All implement `src/engine/hosting/INativeInstance`; compile gates `DUSKSTUDIO_HAS_NATIVE_{CLAP,LV2,VST3,AU}` with `#else` stubs so a platform or a build without one still builds. GPL invariant: never bundle any third-party plugin in a distribution (see LICENSES.txt).
- **Topology**: 24 channel strips (phase invert → insert → noise gate → HPF → 4-band EQ → LPF → compressor (Multi-Comp 2: Opto/FET/VCA) → pan → fader; mute/solo/IN gate the accumulation and the master / bus 1-4 / aux-send branching happens at the strip output, not inline) → 4 buses (tone EQ + highpass + Multi-Comp 2 Bus comp + pan + fader) and 4 aux return lanes (one plugin slot + return level) → master (Pultec EQ + Multi-Comp 2 Bus comp + tape sat + fader); the mastering chain's multiband is Multi-Comp 2 too. Three banks of 8 select which 8 strips the control surface drives at a time; the full 24 are visible on screen.

## De-JUCE — no new JUCE (READ FIRST)

Dusk Studio is being re-platformed to remove **all** JUCE by 1.0, incrementally, tower by tower (campaign map + tower order in [docs/dejuce/campaign.md](docs/dejuce/campaign.md); live state in the [de-JUCE roadmap memory](../../.claude/projects/-home-marc-projects-DuskStudio/memory/project_dejuce_roadmap.md)). The existing JUCE code is the migration surface. **Do not add new JUCE code, including in files that already use JUCE.** Use DAF for new UI and framework-free seams for new engine, session and DSP code.

**The gate.** [tools/juce-gate.sh](tools/juce-gate.sh) (CI, via `linux-build.yml`) is a ratchet over `src/`, enforcing three one-way rules against `tools/juce-allowlist.txt` (`path<TAB>count`, one line per coupled file):
- A *clean* file that gains `juce::`/`<juce_` and isn't listed **fails the build**.
- A listed file that carries **more** occurrences than its recorded count **fails the build**. Most feature work lands in already-coupled files (AudioEngine, Session, `src/ui/*`), which is where new JUCE actually accumulates — the count is what stops it. Use the seam instead.
- A listed file that is now JUCE-free must be deleted from the list. Files leave and never rejoin.

`tools/juce-gate.sh --update` re-records the list after migration work. It refuses to add a path or raise a count. The allowlist must hold exactly one `path<TAB>count` record per file, with decimal counts and no leading zeros.

**Hiding JUCE is not removing it.** The token count is a backstop. A passing gate does not prove that a change adds no JUCE. A JUCE type or call written under another spelling is still JUCE, and a count that drops because of it is a false report. In `src/`, `tools/` and `packaging/`, never:
- alias a JUCE type, namespace or function (`using X = juce::Y`, `typedef`, `namespace j = juce`, `using namespace juce`), or spell one through a macro or token paste;
- let `decltype`, `auto` or a template parameter stand in for a JUCE type so that it never has to be written;
- pass a JUCE object around as `void*`, `std::any` or another type-erased handle;
- move JUCE code into a file the gate does not scan, or into another already-coupled file, to keep a count down;
- offset new JUCE by deleting occurrences elsewhere.

The aliases already in the tree are migration surface to delete, not a pattern to copy. Write "replaced", "removed" or "de-JUCE'd" in a commit message, summary, PR or allowlist update only when the JUCE types and calls are gone from that code path. Check the diff for the JUCE class names (`Graphics`, `Component`, `Font`, `Colour`, `String`, `File` and the rest), not only for the namespace token. Run `--update` only after such a removal. If a task cannot be done without adding JUCE, because the surface it changes is still a JUCE component with no DAF counterpart, stop and ask Marc before writing it. Every report on a change to a JUCE-coupled file names the JUCE types and calls the change adds, keeps or removes.

Two things the gate still can't catch — you must:
- **Never write the literal `juce::` token in a comment** — the gate greps text, so `// mirrors juce::Foo` trips it. Write "JUCE's Foo" by name instead.
- The gate scans `src/` only. `tests/` may reference JUCE (the A/B-vs-JUCE parity tests need it); `tools/` and `packaging/` should not gain it.

**Prefer the `src/foundation/` (and sibling) seams for new code:**

| Instead of | Use | Header |
|---|---|---|
| `juce::String`, text ops | `dusk::text` | [Text.h](src/foundation/Text.h) |
| `juce::File`, paths | `dusk::fs` | [Fs.h](src/foundation/Fs.h) |
| `juce::var` / JSON | `dusk::json` (nlohmann) | [Json.h](src/foundation/Json.h) |
| `juce::jmax/jmin/jlimit` | `std::max`/`std::min`/`std::clamp` | — |
| `juce::SmoothedValue` | `dusk::audio::SmoothedValue` | [SmoothedValue.h](src/foundation/SmoothedValue.h) |
| `juce::Decibels` | `dusk::audio` decibel helpers | [Decibels.h](src/foundation/Decibels.h) |
| `juce::ScopedNoDenormals` | `dusk::audio::ScopedNoDenormals` | [ScopedNoDenormals.h](src/foundation/ScopedNoDenormals.h) |
| `juce::dsp::Oversampling` | `dusk::audio::StereoOversampler` | [StereoOversampler.h](src/foundation/StereoOversampler.h) |
| `juce::dsp::DelayLine` | `dusk::audio::IntDelayLine` | [IntDelayLine.h](src/foundation/IntDelayLine.h) |
| `juce::dsp::IIR::Filter` | `duskaudio::Biquad` (donor DuskFilters) | donor shared DSP directory, auto-discovered by the `FourKEQDSP.hpp` + `DuskOversampler.hpp` API markers |
| `juce::MidiBuffer` / `MidiMessage` | `dusk::MidiBuffer` | [MidiBuffer.h](src/foundation/MidiBuffer.h) |
| `juce::MidiInput` / `MidiOutput` / `MidiMessageCollector` | `duskstudio::midi` seam + native backend | [src/engine/midi/](src/engine/midi/) (`JuceMidiBackend.cpp` is the mac/win fallback and the ONLY place these are still allowed) |
| `juce::Timer`, `MessageManager::callAsync` | `dusk::Timer`, `dusk::callAsync` | [MessageThread.h](src/foundation/MessageThread.h) |
| `juce::WaitableEvent` | `dusk::AutoResetEvent` | [AutoResetEvent.h](src/foundation/AutoResetEvent.h) |
| `juce::AudioPlayHead::PositionInfo` | `dusk::TransportPosition` | [TransportPosition.h](src/foundation/TransportPosition.h) |
| `juce::UndoManager` / `UndoableAction` | `dusk::UndoManager` / `dusk::UndoableAction` | [UndoManager.h](src/foundation/UndoManager.h) |
| `juce::AudioFormatReader/Writer` | libsndfile wrappers | [src/engine/audiofile/](src/engine/audiofile/) |
| `juce::AudioIODevice(Type)`, `AudioDeviceManager`, `BigInteger` masks | `dusk::audio` device interfaces | [src/engine/device/](src/engine/device/) (on Linux the native PipeWire and ALSA backends are done and `juce_audio_devices` is no longer linked into the app; macOS and Windows still go through `DeviceManagerJuce.cpp`) |
| `juce::AbstractFifo` | `dusk::SpscIndexFifo` | [SpscIndexFifo.h](src/foundation/SpscIndexFifo.h) |
| `juce::FloatVectorOperations` | `dusk::audio` vector helpers (`findSignedMinMax`, `vecAdd`, ...) | [VectorOps.h](src/foundation/VectorOps.h) |

**UI framework.** Build new controls, dialogs, and drawing with Dusk Audio Framework (DAF), including DuskWidgets and the native panel hosting in [src/ui/imgui/](src/ui/imgui/). Follow the [DAF GUI migration plan](docs/dejuce/gui-plan.md). Reuse existing shell interoperability at the host boundary while removing JUCE UI.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j6
./build/DuskStudio_artefacts/Release/DuskStudio
```

**On the Linux dev box, use `-j6`, never bare `-j`.** Translation units
in this project peak at 350–500 MB in `cc1plus`. An unbounded Unix Makefiles
build launched about 35 concurrent compilers during the 2026-08-14 freeze and
collapsed the machine's page cache. `scripts/dev.sh` and the screenshot helper
accept `DUSK_JOBS=N` when a host can safely run more workers. Keep repository
examples and automation explicitly bounded; do not replace the limit with bare
`-j` or a host-wide CPU count. Current CI caps are six for Linux/Ninja, five
for macOS/Ninja, three for the disabled macOS/Xcode jobs and the libsodium
autotools build, and four for Windows/MSBuild.

JUCE is auto-discovered from a sibling directory; pass `-DJUCE_PATH=...` to override. The donor plugins repo is fetched at configure time (see Cross-OS dev below).

### Cross-OS dev (macOS authoring, Linux testing)

Same build directory names on both OSes: `build/` (app) and `build-tests/` (Catch2 tests), so commands and scripts are identical on either host. Each host owns its own trees: a CMake cache records host paths and the compiler, so a tree configured on one OS is not reusable on the other. If a checkout moves between hosts (shared or synced filesystem), delete `build/` and `build-tests/` and reconfigure on the new host.

| OS    | App build | Tests build      | JUCE source                              | Plugins source                    |
|-------|-----------|------------------|------------------------------------------|-----------------------------------|
| macOS | `build/`  | `build-tests/`   | `../JUCE` (upstream)                     | fetched at `DONOR_REV`            |
| Linux | `build/`  | `build-tests/`   | `../JUCE-wayland` (`dusk-audio/JUCE-wayland`) | fetched at `DONOR_REV`       |

CMake auto-detects:
- **JUCE** — on Linux it prefers `../JUCE-wayland` if present, falls back to `../JUCE`. The wayland fork is Dusk's mirror `dusk-audio/JUCE-wayland`, built on plugdata-team's `wayland-juce8` branch, and every Linux CI and release workflow clones it at an immutable tag (`dusk-wayland-v14` today). Each of those workflows under `.github/workflows/` pins its own `JUCE_TAG` / `JUCE_REV` pair and LICENSES.txt records it, so a bump changes all of them together; `release-mechanics-contract` fails when they disagree. It carries local commits Dusk Studio depends on (XEmbed mapping, X11-on-Wayland fix, peer-creation latch, see [memory](../../.claude/projects/-home-marc-projects-DuskStudio/memory/linux_juce_wayland_pin.md)) and a divergent `addDefaultFormatsToManager` free function.
- **Plugins** — configure fetches the donor at the commit in the `DONOR_REV` file into `build/_deps/dusk-plugins`, the same commit every build and release workflow clones through `.github/actions/clone-donor`. Nothing to check out by hand, and no donor worktrees. `DONOR_REV` names the donor's `dusk-studio-pin` branch: donor `main` at its newest release tag, plus the commits that let a host embed Multi-Comp 2 and its editor (donor PR #382) until a release tag carries them. Everything Dusk Studio compiles from the donor - Multi-Comp 2, Tape Machine 2, 4K EQ 2, Tape Echo 2, DuskVerb 2, Sunset, multi-q - is that donor code. `scripts/check-pins.sh` says whether both pins hold what has been released; on Linux and macOS, configure and every build of the app or the tests run it and warn (CI does not), and the release workflow refuses a pin that is behind. To move a pin, follow "Moving the donor and DAF pins" in [docs/MAINTAINER-GUIDE.md](docs/MAINTAINER-GUIDE.md) Part 5. `-DDUSK_PLUGINS_PATH=../plugins` builds against your plugins checkout instead; a build dir configured with an old `-DDUSK_PLUGINS_PATH` keeps it cached until you reconfigure with `-UDUSK_PLUGINS_PATH`.
- **DAF** - `-DDAF_PATH` wins, then `../DAF`, then `external/DAF`. CI and release builds clone DAF at the commit in the `DAF_REV` file through `.github/actions/clone-daf-stack`; keep `../DAF` at that commit (configure warns, naming both commits, when it is elsewhere). To move DAF, change `DAF_REV` to the head of DAF `main` in a reviewed commit.

The upstream-vs-fork `addDefaultFormats` API split is hidden behind [src/engine/JuceCompat.h](src/engine/JuceCompat.h) — call `duskstudio::juce_compat::addDefaultFormats(fm)` and the `#if defined(__linux__)` lives in one place. Don't sprinkle new platform `#ifdef`s into call sites.

## Phase plan

Phases 1a → 5 of [DuskStudio.md](docs/DuskStudio.md) have all shipped, so there is no phase to work toward: the live mixer, multitrack recording with atomic JSON save/load and autosave, send-bus plugin hosting, take folders (every recording pass kept whole as a take on its track, loop passes included) with comping in the audio editor's take lanes, markers, console automation (Write / Read / Touch) with breakpoint editing, punch and loop, and MTC + MIDI Clock sync are working features. Check the feature table in [README.md](README.md) and the relevant chapter of [MANUAL.md](MANUAL.md) before assuming something is unbuilt.

0.16 has shipped, and 0.17 was never tagged; its work ships in 0.18. Current focus is milestone 0.18 (GitHub milestone #12), whose description is "A JUCE-free MASTERING stage, and the defects 0.17 left open. Gate: every issue on this milestone." The automated real-time-safety and CPU checks built for 0.17 (#1013, #1014) still apply: the `rtsan-app` CI job and `scripts/regress.sh linux --rtsan` run the app under RealtimeSanitizer, failing on any report outside `tools/rtsan-suppressions.txt`, `--perf` holds the engine perf rows to `tools/perf-ratchet.tsv`, and the `bb-idle-wakeups` leg holds idle wake-ups to `tools/idle-wakeup-budget.tsv`. Other de-JUCE work lands on its own PRs and never holds the tag. Close the open issues, then bump and tag. The tag is gated on the maintainer's own manual pass on Linux, macOS and Windows - never tag or run a release flow on your own initiative.

## Audio thread rules (MANDATORY)

The audio thread (`AudioEngine::audioDeviceIOCallback` and any `process*` it calls) is **real-time**. Violating these rules causes glitches, clicks, dropouts, or crashes:

> **De-JUCE:** the `juce::` names in this section describe *current* code. For new code use the seams from the De-JUCE section above — `dusk::audio::ScopedNoDenormals`, `dusk::text` (not `juce::String`), `dusk::Timer`, `dusk::SpscIndexFifo` (which replaced `juce::AbstractFifo` everywhere in `src/`).

- **NEVER allocate memory** — no `new`, `make_unique`, `push_back`, `resize`, `std::string`, or `juce::String`. Pre-size all buffers in `prepare`/`audioDeviceAboutToStart`.
- **NEVER lock a mutex** — cross-thread state is `std::atomic<T>` or `dusk::SpscIndexFifo` ([SpscIndexFifo.h](src/foundation/SpscIndexFifo.h)). For rare swap-load patterns (see PluginSlot), use a lock-free atomic instance pointer; the audio thread reads via `acquire`, the message thread mutates via `release` and only releases the old object after the swap completes.
- **NEVER do I/O** — no file reads, no logging, no `DBG()`, no network. Disk I/O for recording goes through `dusk::audio::ThreadedFileWriter` drained by a `dusk::audio::WriterDrainPool` thread ([src/engine/audiofile/](src/engine/audiofile/)); the audio thread only `push()`es to a queue.
- **NEVER call message-thread APIs** — no `sendChangeMessage()`, no `Component` methods, no `MessageManager`. Cross-thread signalling for UI metering uses `std::atomic<float>` polled by a `dusk::Timer`.
- **Use `dusk::audio::ScopedNoDenormals`** at the top of any audio-callback function that runs DSP — prevents CPU spikes from subnormal floats. (`juce::ScopedNoDenormals` is gone from `src/`; new code never adds it back.)
- **Cache atomic pointers in `prepare`/`bind`**, never on the audio thread. For a donor plug-in driven from session values, see `MultiCompStage` ([src/dsp/MultiCompStage.cpp](src/dsp/MultiCompStage.cpp)) and `MasterTape`: each resolves the plug-in's parameter indices from their symbols once, off the audio thread, and `pushParameters` sends the changed session values at the top of each block.
- **Memory ordering**: metering atomics use `std::memory_order_relaxed`; state flags that gate audio reads (e.g. plugin instance pointer, RT counters in Session) use `release` on the writer side and `acquire` on the audio-thread reader.
- **Check `numSamples == 0`** — early return, a device backend can send an empty block during transitions.
- **Check `mixL.size() < numSamples`** — host-driven oversized blocks are real (see the existing guard in the callback). Either bail with cleared output, or chunk the work.
- **Smoothers don't tick during skipped passes** — when an aux/track is silent and we skip its DSP, smoothers stay frozen and pick up correctly when audio resumes. Don't "advance" smoothers manually. The one deliberate exception is a channel strip that is muted, gated out or has no input: `ChannelStrip::parkGainSmoothers` ramps its fader, bus and send gains to zero in one step per block, so the strip fades back in when it mixes again. A strip that rested in the mix has nothing to fade: `updateGainTargets` starts the next sound at its settings.

## DSP lifecycle

Dusk Studio's DSP classes (`ChannelStrip`, `BusStrip`, `AuxLaneStrip`, `MasterBus`, `MasteringChain`, `PluginSlot`) follow a consistent shape:

> **De-JUCE:** new DSP uses `dusk::audio::SmoothedValue`, `dusk::audio::StereoOversampler` / `IntDelayLine`, and `duskaudio::Biquad` — not `juce::SmoothedValue` / `juce::dsp::*`. Prefer raw `float*`/`float**` buffers over `juce::AudioBuffer` at new boundaries.

- **`prepare(sampleRate, blockSize, ...)`** — cache `sampleRate`, `.prepare(...)` every DSP member (no `juce::dsp::*` members remain in `src/`), `.reset(sampleRate, rampSeconds)` every `SmoothedValue`, size every per-block scratch buffer. Called from `AudioEngine::prepareForSelfTest` (and indirectly from `audioDeviceAboutToStart`). May be called multiple times — must be idempotent.
- **`bind(params)`** — stash a reference to the matching `ChannelStripParams` / `BusParams` / `AuxLaneParams` / `MasterBusParams` so the audio thread can read live values via the cached atom addresses. Called once at `AudioEngine` construction.
- **`processInPlace(L, R, numSamples)`** or **`processAndAccumulate(...)`** — the audio-thread entry point. Updates smoother targets at the top, runs DSP, updates `mutable` meter atomics at the bottom.
- **Latency** — set via `setLatencySamples()` in `prepareToPlay` for plugins; clear to 0 when bypassed, restore on un-bypass. Dusk Studio's hosted plugin slots inherit latency from the loaded instance.
- **Smoothing** — smooth every control that changes: `.reset()` in `prepare`, `.setTargetValue()` from the param-update step at the top of each block, `.getNextValue()` per sample inside the DSP loop. New DSP uses `dusk::audio::SmoothedValue`; `juce::SmoothedValue` is gone from `src/`.
- **Buffer processing** — raw pointer loops (`getWritePointer`) for sample-level DSP; wrap as `juce::AudioBuffer<float>` over existing storage (NOT a copy) when handing off to a JUCE processor, as `PluginSlot` does for a hosted `juce::AudioPluginInstance`.

## Parameter conventions

Every audio parameter lives in the session, and every path to the DSP follows the same "resolve-once, read-lock-free-on-the-audio-thread" rule:

> **De-JUCE:** session `std::atomic<T>` is JUCE-free, and no APVTS-backed processor is left in `src/`; don't add one.

1. **Session-level atomics** — `ChannelStripParams::faderDb`, `BusParams::eqLfGainDb`, etc. are plain `std::atomic<T>` members of structs in [src/session/Session.h](src/session/Session.h). The UI mutates via `.store(v, std::memory_order_relaxed)` on `onValueChange`; the audio thread reads via `.load(std::memory_order_relaxed)`. New audio params go here.
2. **Donor plug-ins and cores driven from the session** — the compressors run Multi-Comp 2 ([src/dsp/MultiCompStage.h](src/dsp/MultiCompStage.h)) and the master tape runs Tape Machine 2 ([src/dsp/MasterTape.h](src/dsp/MasterTape.h)), Dusk's own DAF plug-ins run in process. Their parameters are session atomics too (`CompParams` holds Multi-Comp 2's in the plug-in's host domain under its own symbols, `TapeParams` the tape's); the stage resolves each plug-in parameter index once, and `pushParameters` on the audio thread sends only the values that changed, at the top of each block. The strip and master EQs use framework-free donor cores with atomic setters (`duskaudio::FourKEQDSP` on the strips, `MultiQTube` on the master).

Never look a parameter up by name on the audio thread. New vendored DSP takes the donor's framework-free core and pushes the session atomics into its setters at the top of each block, as `ChannelStrip::updateEqParameters()` does in [src/dsp/ChannelStrip.cpp](src/dsp/ChannelStrip.cpp); a whole donor plug-in follows `MultiCompStage` and `MasterTape`.

For metering, use `mutable std::atomic<float>` with `relaxed` ordering on the params struct so DSP code holding a `const Params*` can still update meters.

## Async resource loading

For plugin instances, audio file readers, or any heavy resource — never block the audio thread or `prepareToPlay` on construction:

- **Plugin slots** — see [src/engine/PluginSlot.cpp](src/engine/PluginSlot.cpp). Message-thread `loadFromDescriptorAsync` constructs the new plugin off-thread (`loadFromFile` / `loadFromDescriptor` are the synchronous forms), primes it via `prepareToPlay`, then atomically swaps `currentInstance` (a `std::atomic<juce::AudioPluginInstance*>`). The audio thread reads via `.load(acquire)`. The previous instance is released AFTER the swap completes — its destructor isn't RT-safe.
- **Recording** — `RecordManager` owns one `dusk::audio::ThreadedFileWriter` per active track ([src/engine/audiofile/ThreadedFileWriter.h](src/engine/audiofile/ThreadedFileWriter.h)). The audio thread only calls `writer->push()` (lock-free push into the writer's ring); one `dusk::audio::WriterDrainPool` disk thread drains every track's writer.
- **Autosave / session save** — message thread only. Atomic temp-file + rename in `SessionSerializer::save` so a crash mid-save never produces a half-written `session.json`.

## Common DSP patterns

> **De-JUCE:** filters → `duskaudio::Biquad`; oversampling → `dusk::audio::StereoOversampler`; smoothing → `dusk::audio::SmoothedValue`; metering timer → `dusk::Timer`; vector ops → `dusk::audio` helpers in [VectorOps.h](src/foundation/VectorOps.h) (`juce::FloatVectorOperations` is gone from `src/`), or plain loops / `std::` for new SIMD-friendly work.

- **Oversampling** — All oversampling (donor plugins and otherwise) is controlled globally by the **Effect Oversampling** dropdown in the Audio Device settings panel. Individual DSP units must NOT enable internal oversampling on their own; the engine drives the chosen factor through to every processor that supports it. Don't call `setInternalOversamplingEnabled` (or equivalent) at the DSP-class level — wire new processors to read the engine-wide setting instead. **Five deliberate exceptions**. Every compressor, on the strips, buses, master and in the mastering chain, is Multi-Comp 2 at the plug-in's own 2×: that is the setting its parity with the plug-in was established at, and `MultiCompStage` never writes the plug-in's Oversampling parameter. The master Tube EQ ([MasterBus](src/dsp/MasterBus.h), Multi-Q 2's Tube core) runs its modelled networks at 88.2 kHz or more whatever Effect Oversampling is set to: 2x at 44.1 and 48 kHz, so its 1x and 2x are one rate there, and 4x below 40 kHz. Its 69-sample delay at 44.1 and 48 kHz is reported to delay compensation on both the engaged and the bypassed path. The other three are in the mastering chain: the [BrickwallLimiter](src/dsp/BrickwallLimiter.h) owns a fixed 4× oversampler. True-peak limiting is impossible without it, and the limiter is the terminal output stage (no donor saturation downstream to double-oversample), so it stays independent of the global setting. [MasteringDigitalEq](src/dsp/MasteringDigitalEq.h) runs its biquads at a fixed 4× of the base rate so its curves do not cramp near Nyquist. The [LoudnessMeter](src/dsp/LoudnessMeter.cpp) true-peak detector measures at a fixed 4×, as ITU-R BS.1770 Annex 2 defines true peak; it is a meter and changes no audio.
- **Filters** — `duskaudio::Biquad` and the vendored EQ cores: `duskaudio::FourKEQDSP` on the strips, `duskaudio::MultiQTube` on the master, with Dusk Studio's own `BusToneEq` on the buses and `MasteringDigitalEq` (fixed 4×) in the mastering chain. Always `.prepare(...)` in `prepare`. **No EQ cramping ever** — IIR filters near Nyquist need oversampling; pre-warping alone is insufficient. The vendored EQs handle this.
- **Metering** — `std::atomic<float>` with `relaxed`, written from the audio thread, polled by the UI at 30 Hz via `dusk::Timer` (no meter polls through a JUCE timer any more). SIMD-friendly peak detection via `dusk::audio::findSignedMinMax` ([VectorOps.h](src/foundation/VectorOps.h)).
- **Smoothing** — a 20 ms ramp is the default for any continuous control (faders, pans, gains), via `dusk::audio::SmoothedValue`. Bus toggles smooth 0..1 over 20 ms to avoid clicks on assign/unassign. `juce::SmoothedValue` is gone from `src/`.
- **Saturation / tubes / transformers** — use the `AnalogEmulation` library at `../plugins/plugins/shared/AnalogEmulation/`. Don't roll your own.
- **Lock-free skip optimisation** — see the bus pass in [src/engine/AudioEngine.cpp](src/engine/AudioEngine.cpp). Cheap `findSignedMinMax` peak check before the expensive EQ+comp pass; skips when the bus is silent. Smoothers freeze across the skip and resume cleanly. The aux return lanes skip differently: a lane with a plug-in loaded sleeps only after its wet output has stayed silent for a hold time, so a reverb or delay tail is never cut, and a hardware-insert lane never skips.

## Testing

Dusk Studio has Catch2 v3 unit tests in [tests/](tests/), gated behind `-DDUSKSTUDIO_BUILD_TESTS=ON` so the default app build is unaffected. The convention is **narrow-link tests**: each test binary compiles only the `src/...` translation units it actually exercises, plus the JUCE modules those need. No GUI, no Dusk DSP, no full `Dusk Studio` target. This keeps the test build fast and isolates failures to the unit under test.

### Build + run

```bash
cmake -S . -B build-tests -DCMAKE_BUILD_TYPE=Release -DDUSKSTUDIO_BUILD_TESTS=ON
cmake --build build-tests --target dusk-studio-tests -j6
ctest --test-dir build-tests --output-on-failure
```

Use `build-tests/` (separate from `build/`) so the two configurations don't fight over CMake cache state.

### When to add a test

- **Any non-trivial DSP change** — new processor, algorithm tweak, or a bug fix where the failure can be expressed as an audio-buffer assertion (silence-in/silence-out, peak ≤ ceiling, gain at unity, latency report matches actual delay, etc.).
- **Any pure logic change** in `src/session/`, `src/engine/`, or `src/dsp/` that doesn't require a live audio device or Dusk DSP — region edit math, marker math, parameter range conversions, smoother behaviour.
- **Regression tests for fixed bugs** — write the failing test first, then the fix.

Don't write Catch2 tests for: UI components, code that requires a real audio device, or anything that would need to spin up the full `AudioEngine` + Dusk DSP chain. Those are integration scope and belong in the in-app scenario suites. UI behaviour goes in a GUI scenario (`src/ui/scenario/cases/`, driven through the window-side harness in [src/ui/GuiScenarios.cpp](src/ui/GuiScenarios.cpp)); engine integration goes in a headless scenario (`src/engine/scenario/cases/`); each case is a file-static `ScenarioRegistrar` listed in the root `CMakeLists.txt`, and the end-to-end audio self-test is still `DUSKSTUDIO_RUN_SELFTEST=1`. `scripts/regress.sh` runs them (`--scenarios-only`, `--gui-scenarios`); to run named cases, start the app on a private display with `DUSKSTUDIO_RUN_SCENARIOS=<name>,tag:<area>` (or `gui:<names>` for window cases) and `DUSKSTUDIO_FIXTURE_DIR` set, as in "Scenario legs" in [docs/MAINTAINER-GUIDE.md](docs/MAINTAINER-GUIDE.md) Part 9b.

### How to add a test

1. Drop a new `tests/<unit>_<aspect>.cpp` following the [tests/smoke_brickwall_limiter.cpp](tests/smoke_brickwall_limiter.cpp) pattern (`#include <catch2/...>`, `TEST_CASE(...)`, `REQUIRE(...)` / `REQUIRE_THAT(..., WithinAbs(...))`).
2. In [tests/CMakeLists.txt](tests/CMakeLists.txt), add the new `.cpp` AND every additional `src/...` source file it pulls in (header-only deps don't need listing). Keep the source list minimal — only what's transitively reachable from the test.
3. If the unit needs a JUCE module not yet linked (e.g. `juce_dsp` for an oversampler test), add it to `target_link_libraries(dusk-studio-tests PRIVATE ...)`.
4. Build + run the commands above. `catch_discover_tests` registers each `TEST_CASE` with ctest automatically — no manual wiring per test.

### Test style

- **Float comparisons go through `WithinAbs` / `WithinRel`**, never `==`. Pick a tolerance that reflects the math (1e-6 for arithmetic, 1e-4 for accumulated DSP, larger for filters near Nyquist).
- **Drive DSP through several blocks before measuring** when the unit has lookahead, smoothing, or filter state. Measuring the first block gives misleading results because envelopes / smoothers / delay lines haven't reached steady state.
- **One concept per `TEST_CASE`.** Use `SECTION` for variations on the same setup, separate `TEST_CASE`s for unrelated scenarios.
- **No sleeps, no threads, no real audio device.** Tests run in milliseconds and on every build.
- **Tests run as parallel processes** (`ctest --parallel` in CI). Every test process needs its own temp directory (UUID or random suffix), and any shared parent it creates must tolerate losing the race: `juce::File::createDirectory` returns EEXIST to the loser and leaves the child uncreated, so create the parent separately and ignore that result, or retry once and check `isDirectory()`. Tests that start the plug-in host or depend on timing carry the `[ipc]` tag, which runs them serially.

### Forced verification (extends rule 4 in Agent directives)

For DSP / engine / session changes, "task complete" now requires the test build + ctest pass in addition to the main build:

```bash
cmake --build build-tests --target dusk-studio-tests -j6 && ctest --test-dir build-tests --output-on-failure
```

If a change touches a unit that has tests, those tests must pass. If it touches a unit that *doesn't* have tests but easily could, add at least one.

### Before a push

Run `scripts/regress.sh prepush` on the Linux dev box: it checks the new lines for MSVC hazards and runs the tests the changes touch. Push on its OK. GitHub does the rest on Linux and Windows: it compiles and runs the unit tests, the headless scenarios, the window suite in parts and the Linux desktop legs. Do not repeat any of that here, and never build from source in the Windows VM to check a push. Batch fixes into one push, because every push restarts the GitHub runs.

The macOS check runs on the M3 Air, not on GitHub, whose Macs were often taken for hours. After a push, run `scripts/regress.sh mac --report`: it does everything on the Air that GitHub does elsewhere and sends the result as the check a merge needs. It takes about 35 minutes and needs the Air's desktop. After a squash merge, run it again on `main`: the files are the same, so it only sends the result. Never add a macOS runner to a check workflow, and never a self-hosted runner for pull requests. `release.yml` is the only workflow that uses a GitHub Mac, for the disk image.

Before a tag, `scripts/regress.sh release` requires green checks on GitHub for HEAD, the macOS one included, then runs what only the machines here can do: `hands-on mac` and `hands-on windows` (real mouse and keyboard) and `hands-on linux` (speed checks and the cases that need the ALSA sequencer or realtime priority). The Windows VM runs on another computer, `nomad`, so its legs and the Linux legs can run at the same time; only the `hands-on` runs go one after another. With a VM on the workstation (`DUSK_REGRESS_LIBVIRT_URI=qemu:///system`) it is one system at a time: the Linux legs refuse to start while the VM compiles or runs a test, and an idle VM may stay on. Each system's tests have to stay at 10 minutes or less, on GitHub and here. When one goes over, split it or move it; do not shorten the waits a case needs or drop the case. The Air's window suite is over that limit, at about 25 minutes: its cases need the one keyboard, so it runs one app at a time.

A case that GitHub's machines or the Air cannot run needs a row in [tools/gui-case-skips.tsv](tools/gui-case-skips.tsv) with the reason the app prints; without it the required check fails. A case that skips on Windows because it has no LV2 host or PipeWire needs none. Use `TMPDIR="$HOME/dusk-scratch/tmp"` for every run: `/var/tmp` fills up, and `/tmp` is a 4 GB tmpfs. A fresh checkout needs its submodules and both `build/` and `build-tests/` configured first.

A run removes what it writes on the Air and in the guest when it ends, pass or fail, and names at the end what stays on purpose. The Air keeps its warm build trees. `scripts/regress.sh clean all` removes the folders and branches the runner left on either host that carry its marker or name, and leaves alone, naming each, anything still in use, a branch a worktree has checked out, unmarked folders, the installed package and the account's temp files. Details are in [docs/MAINTAINER-GUIDE.md](docs/MAINTAINER-GUIDE.md) part 9b.

For macOS GUI validation, Marc authorizes automatically selecting **Allow** for Dusk Studio's microphone and removable-volume requests. Start `scripts/regress/mac/allow-prompts.js` alongside the owned validation app, bound to its PID file and exact executable path; keep its action log with the run. This approval persists across rebuilds and future testing. Other applications and permission types require separate authorization.

### The two contracts around the suite

Both fail the build, and both are easy to forget because neither is about the code you changed.

**README counts.** Adding, removing or renaming a `TEST_CASE`, `TEST_CASE_METHOD` or `SCENARIO` changes two lines in [README.md](README.md): "The C++ suite declares N Catch2 test cases across M test source files." and the `tests/` line in the source tree. Recount with:

```bash
git grep -hE '^[[:space:]]*(TEST_CASE|TEST_CASE_METHOD|SCENARIO)[[:space:]]*\(' -- 'tests/*.cpp' | wc -l
git grep -lE '^[[:space:]]*(TEST_CASE|TEST_CASE_METHOD|SCENARIO)[[:space:]]*\(' -- 'tests/*.cpp' | wc -l
```

Then `ctest --test-dir build-tests -R release-mechanics-contract` must pass.

**MANUAL coverage map.** [tests/manual_coverage.tsv](tests/manual_coverage.tsv) holds one row per behaviour MANUAL.md documents: `section`, `behaviour`, `status` (`auto` | `partial` | `manual` | `gap` | `n/a`), `evidence` (`;`-separated `test:` / `scenario:` / `bb:` / `ctest:` / `script:` tokens), `note`. Two ceiling lines near the top record the gap and partial counts, and `tests/manual_coverage.py` (ctest case `manual-coverage-contract`) fails when the rows and the ceilings disagree. **Covering a behaviour means lowering a ceiling in the same commit**; a new gap means raising one by hand, where review sees it. Verify with `python3 tests/manual_coverage.py .`.

When the manual and the code disagree, decide which one is wrong and fix that one in the same change. MANUAL.md quotes UI strings verbatim, so changing an alert means changing the quoted line with it.

## Reviewing changes

Use the following checks when the diff touches these areas. Validate findings against the implementation and relevant tests, and identify any platform or path you could not verify.

- **De-JUCE, on every diff.** Look for JUCE added under another spelling, as listed in "Hiding JUCE is not removing it": aliases, typedefs, using-directives, `decltype` or `auto` standing in for a JUCE type, JUCE objects passed as `void*`, and code moved where the gate does not scan. Check that every lowered allowlist count matches JUCE types and calls that were deleted, and that a commit message or summary claiming JUCE was replaced matches the code.
- **Native editors.** Follow the source selection in `CMakeLists.txt` for each affected format. An unconditional header method needs a definition on every supported platform, including the Windows CLAP and VST3 implementations. Carry native handles as `std::uintptr_t`. Check embedding and resizing at non-unit zoom in both directions: X11 takes physical pixels, Cocoa takes logical points, and the superview's `isFlipped` determines its coordinate origin. Keep X11 geometry diagnostics Linux-gated.
- **Plug-in loading and teardown.** On macOS, resolve bundle executable URLs against their base, check the conversion result, and release the URL on every path. When a foreign editor is deliberately kept alive on close, trace the callbacks and controller pointers it can still reach before releasing their owners. For hosting switches, trace which loader consumes the setting. For example, `DUSKSTUDIO_USE_OOP_PLUGINS` is read at startup and applies to the standard host path. Native format rows run in-process.
- **Feature gates.** Check that uses, declarations, definitions and build sources are present under the same conditions. For an optional format, derive the default from dependency availability and preserve the configure error when the user explicitly requests a missing dependency.
- **Session restore.** Loading mutates the live session. Follow `slotWithDefaults` for missing or partial mixer slots. Test a new persisted field by setting a non-default live value, then loading an older file that omits it and checking the model default. Check that numeric input is finite before narrowing or clamping it to the control's range. See [session restore tests](tests/session_missing_sections.cpp).
- **Deferred engine callbacks.** For work posted to the message thread that captures `this`, use the existing lifetime latch for that callback path. Capture the latch by value, check it before accessing the engine, and invalidate it at the start of teardown. See `deviceCallbacksAlive` in [AudioEngine.cpp](src/engine/AudioEngine.cpp).
- **Test determinism.** Use [TestTempDirectory.h](tests/TestTempDirectory.h) to claim a directory atomically across parallel test processes. For tests of sample content, call `setSynchronousReadersForTest(true)` before `preparePlayback()` to remove background prefetch timing from the assertion. For tests of loop-head caching, exercise the range filled by `PlaybackEngine::primeLoopCache`. For scanner tests, handle trailing path separators explicitly and assert the diagnostic that identifies the failure.
- **Documentation.** For changes under `src/ui`, `src/session`, `src/dsp` or `src/engine`, compare the affected behaviour with the relevant chapter of [MANUAL.md](MANUAL.md). Update it in the same change when controls, shortcuts, parameter ranges, units, defaults, format or platform support, or user-visible session behaviour changes. When completing a documented project phase, update its status and any handoff that still describes it as upcoming.

## Code style

- **C++17.** No `concepts`, no `std::format`, no `std::ranges` outside of trivially-replaceable uses.
- **MSVC hazards.** Never name anything `near`, `far`, `small` or `interface`: `<windows.h>` defines them away as macros. Make a function-local constant `static constexpr`: MSVC rejects a lambda without a capture default that reads a plain local `constexpr` (C3493), which GCC and Clang accept. `tools/msvc-hazards.py` checks the lines a branch adds, and `scripts/regress.sh prepush` runs it first.
- **Naming** — `camelCase` methods/locals/members, `PascalCase` classes/structs, `kPascalCase` constants, `SCREAMING_SNAKE` only for macros.
- **Headers** — `#pragma once`. Include order: JUCE → project-local (`../session/Session.h`, etc.) → STL.
- **Comments** — default to none. Only write a comment when the *why* is non-obvious: a hidden invariant, a workaround for a specific bug, behaviour that would surprise a reader. Don't restate what the code does. Don't reference task numbers, PR descriptions, or the conversation that produced the change.
- **No backwards-compat shims** — when something's gone, delete it. Don't leave `// removed`, don't keep dead `_var` parameters, don't rename variables to suppress unused warnings (compile flag handles those properly).
- **No abstractions on spec** — three similar lines is better than a premature class. Add the abstraction the third time you'd actually use it, not the first.
- **DSP separates from UI** — `src/dsp/`, `src/engine/`, and `src/session/` never include `src/ui/`. The other direction is fine. New cross-cutting helpers go in `src/ui/` if UI-only (see [src/ui/PluginPickerHelpers.h](src/ui/PluginPickerHelpers.h)) or in `src/engine/` if shared.

## Git

- Never add an agent attribution trailer of any kind to a commit or PR body - no `Co-Authored-By`, no "Generated with", no tool name, whichever agent you are. Commits are authored by the user only.
- Commits should be small and reviewable. Phase boundaries are natural commit boundaries.
- Before committing, review the staged diff in the active worktree (`git diff HEAD` for `git commit -a`). Before a push, inspect the outgoing commits. For a new branch or PR, review the full diff from the merge base with the target branch. Remove stray debug code, unused includes and edit narration. Use plain ASCII punctuation in added source comments and strings where typography is incidental. Preserve meaningful mathematical notation.
- Push only with Marc's authorization, on a feature branch, and open a pull request. All changes to the default branch go through a PR, including release metadata.
- For an explicitly authorized release, follow [Part 10 of the maintainer guide](docs/MAINTAINER-GUIDE.md#part-10---release). Tag the verified merged commit after Marc's manual pass on all three platforms. Published tags are immutable. Before announcement, run `scripts/verify-release-assets.sh` against the private release repository, verify the signed checksums against all downloaded payloads, and complete the guide's packaged-artifact acceptance checks.

## Agent directives — mechanical overrides

Operating within a constrained context window. Adhere to these regardless of any default behaviour:

### Pre-work
1. **Step 0 — clean before refactoring.** Dead code accelerates context compaction. Before any structural refactor of a file >300 LOC, first remove unused includes, dead functions, commented-out blocks, and debug logging in a separate commit.
2. **Phased execution.** Never attempt large multi-file refactors in a single response. Break work into explicit phases of max 5 files. Verify and pause for explicit approval between phases.

### Code quality
3. **Senior dev override.** Ignore the "simplest approach first / don't refactor beyond the ask" defaults when the architecture is genuinely flawed, state is duplicated, or patterns diverge. Ask: "What would a senior dev reject in code review?" Fix the structural issues, not just the surface symptom. (This is in tension with "no abstractions on spec" — the difference is: existing duplication that's already a problem is fair game; speculative future flexibility is not.)
4. **Forced verification.** Don't claim a task is complete until you have run:
   - `cmake --build build -j6` — must succeed with zero new warnings
   - For audio-path changes: run `scripts/run-selftest-xvfb.sh` if practical, or at minimum confirm the binary launches without immediate crash
   If verification isn't possible in the current environment, say so explicitly. "Builds locally" ≠ "works."

### Context management
5. **Sub-agent strategy.** For research tasks touching >5 independent files, spawn parallel `Explore` agents (each gets its own clean context) rather than serially loading every file into the main context.
6. **Context decay awareness.** After ~10 messages or any focus shift, re-read the files you're about to edit. Don't trust prior memory — auto-compaction may have altered it. The conversation summary is lossy.
7. **File read budget.** `Read` is hard-capped at ~25k tokens (~2000 lines for typical source). For files over that limit (notably [DuskStudio.md](docs/DuskStudio.md), ~30k tokens), read in offset/limit chunks or delegate to an Explore agent. Never assume a single read covered the whole file.
8. **Tool result blindness.** Large tool outputs may be silently truncated. If a `grep` or `find` returns suspiciously few results, re-run with narrower scope and explicitly say in the summary that earlier output may have been truncated.

### Edit safety
9. **Edit integrity.** Re-read the target file before every edit. After editing, the harness confirms success or errors — trust that, but if you're making >3 sequential edits to the same file, re-read once mid-stream to confirm the cumulative state matches your mental model.
10. **No semantic search.** Only `grep` is available — no AST awareness. When renaming a function/type/variable or changing a signature, search separately for:
    - Direct calls and references (`grep -rn 'name\b'`)
    - Type-level references (templates, typedefs, forward declarations)
    - String literals containing the name (look in JSON serialisers, alert text)
    - Header includes and forward declarations
    - The vendored DSP at `../plugins/plugins/` if the symbol is shared
    - `CMakeLists.txt` if files moved
    Don't assume one grep caught everything.
