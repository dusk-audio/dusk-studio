# Building Dusk Studio on Linux

Dusk Studio targets Linux as its primary platform. It talks to the audio hardware through two backends of its own: a native PipeWire backend, preferred by default, and a native ALSA backend behind it. JUCE 8 / C++17, no exotic toolchains.

This document is aimed at a developer with a Linux machine who has been handed the source tree and wants to compile and run it. Patreon supporters who just want a precompiled binary should grab one from the Patreon post instead.

## Prerequisites (one-time install)

Verified on Ubuntu 22.04 LTS and Fedora 39. Other distros work with equivalent package names.

### Ubuntu / Debian

```bash
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential cmake ninja-build pkg-config git \
  libasound2-dev libpipewire-0.3-dev \
  libsndfile1-dev libsodium-dev libmp3lame-dev \
  liblilv-dev libsuil-dev lv2-dev \
  ladspa-sdk \
  libcurl4-openssl-dev libarchive-dev \
  libfreetype-dev libfontconfig1-dev \
  libx11-dev libxcomposite-dev libxcursor-dev libxext-dev \
  libxinerama-dev libxrandr-dev libxrender-dev libxss-dev \
  libwebkit2gtk-4.0-dev libgl1-mesa-dev libglu1-mesa-dev \
  libwayland-dev libxkbcommon-dev libdecor-0-dev
```

### Fedora

```bash
sudo dnf install -y \
  gcc-c++ cmake ninja-build pkgconf-pkg-config git \
  alsa-lib-devel pipewire-devel \
  libsndfile-devel libsodium-devel lame-devel \
  lilv-devel suil-devel lv2-devel \
  ladspa-devel \
  libcurl-devel libarchive-devel utf8proc-devel \
  freetype-devel fontconfig-devel \
  libX11-devel libXcomposite-devel libXcursor-devel libXext-devel \
  libXinerama-devel libXrandr-devel libXrender-devel libXScrnSaver-devel \
  webkit2gtk4.0-devel mesa-libGL-devel mesa-libGLU-devel \
  wayland-devel libxkbcommon-devel libdecor-devel
```

libsndfile and libsodium are not optional: all audio file I/O goes through
libsndfile, and SFZ catalog verification and archive receipts use libsodium.
SFZ repositories also require libcurl >= 7.62.0 and libarchive >= 3.4.0.
Configure fails if these development libraries are missing. utf8proc >= 2.11.3
is used for portable archive paths when installed; otherwise configure fetches
pinned utf8proc 2.11.3 and builds it statically, which needs network access.
The minimum keeps archive collision keys on current Unicode tables.
The PipeWire, LV2-host and MP3-bounce packages are probed at configure time and quietly drop their feature
when absent; each miss costs you one easy-to-miss line in the configure log, so
read it, or pass `-DDUSKSTUDIO_REQUIRE_PIPEWIRE=ON`,
`-DDUSKSTUDIO_REQUIRE_NATIVE_LV2=ON` and `-DDUSKSTUDIO_REQUIRE_LAME=ON`, as CI
and the release builds do, to make each miss a configure error.

### Rust (AccessKit)

AccessKit, the bridge that exposes the console to screen readers over AT-SPI,
is written in Rust. Configure downloads its pinned source and the crates its
`Cargo.lock` names into the build tree, and the build compiles it with cargo
into a static library linked into the app. It needs the Rust release named in
`RUST_TOOLCHAIN`; distribution packages are usually older, so install it with
rustup, as your user:

```bash
curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs \
  | sh -s -- -y --profile minimal --default-toolchain none
~/.cargo/bin/rustup toolchain install "$(cat RUST_TOOLCHAIN)" --profile minimal
```

Configure looks in `~/.cargo/bin` before `PATH` and selects that release
through rustup; a cargo and rustc of that release or newer without rustup also
do. Cargo runs with its own `CARGO_HOME` inside the build tree and never
touches `~/.cargo`. Without a usable toolchain AccessKit drops out with one
configure line; pass `-DDUSKSTUDIO_WITH_ACCESSKIT=ON`, as CI and the release
builds do, to make that a configure error.

## Repository layout

Dusk Studio expects two sibling repositories alongside its own checkout:

```
~/projects/
├── dusk-studio/       (this repo)
├── JUCE-wayland/      (plugdata-team fork, branch: wayland-juce8)
└── DAF/               (DAF framework, DGL, and in-tree widgets/ kit)
```

CMake auto-discovers these. Override with `-DJUCE_PATH=...` or `-DDAF_PATH=...` if you keep them elsewhere.

The Dusk Audio plugins repo (donor DSP) is not a sibling: configure fetches it into `build/_deps/dusk-plugins` at the commit named in [DONOR_REV](../DONOR_REV), the same commit CI and every release build. That needs git and network access on the first configure. To build against your own plugins checkout instead, pass `-DDUSK_PLUGINS_PATH=/path/to/plugins`.

### Why the JUCE-wayland fork (Linux-only)

Stock JUCE on Linux uses X11 for top-level windows, which under GNOME / Wayland sessions runs through XWayland. Closing certain plugin editors (Diva, AM_VST3 family) crashes mutter via the `meta_window_unmanage` assertion, taking the whole desktop session down. The [plugdata-team/JUCE wayland-juce8](https://github.com/plugdata-team/JUCE) fork uses libwayland-client + libdecor for top-level windows directly, bypassing XWayland for the main surface.

Cross-platform Dusk Studio source compiles against either upstream JUCE or the fork; the wayland fork is required at runtime on Linux desktops. Mac dev uses upstream JUCE.

`wayland-juce8` is a third-party branch head that moves under you, so the clone below is a dev convenience, not a reproducible input. CI and every release build the Dusk-owned mirror at an immutable tag instead - `dusk-audio/JUCE-wayland`, tag `dusk-wayland-v14`, rev `9812d10cd5f41b1a44ec69d643cb4ebac86b01f5` ([release.yml](../.github/workflows/release.yml)). Match a release exactly by cloning that tag rather than the branch.

### Clone everything

```bash
cd ~/projects
git clone --recurse-submodules https://github.com/dusk-audio/dusk-studio.git
git clone --branch wayland-juce8 https://github.com/plugdata-team/JUCE.git JUCE-wayland
```

`--recurse-submodules` is required, not tidiness. Dusk Studio carries three: `external/clap`, `external/dusk-fizz`, and `external/vst3sdk`. A clone without them fails configure outright on the CLAP headers (the native CLAP host defaults ON here, [CMakeLists.txt:27-33](../CMakeLists.txt#L27-L33), and [CMakeLists.txt:1076-1081](../CMakeLists.txt#L1076-L1081) stops the build), and a missing `external/dusk-fizz` costs you the SF2 / multisample instrument with no diagnostic at all ([CMakeLists.txt:1163](../CMakeLists.txt#L1163) simply gates on the header being there). Already cloned without them:

```bash
git submodule update --init --recursive
```

If you also keep an upstream `JUCE/` sibling for cross-OS dev, CMake prefers `JUCE-wayland/` on Linux and falls back to `JUCE/` only if the fork isn't there.

### The native notepad (DAF + Dear ImGui)

The session notepad is Dusk Studio's first native UI window: DAF/DGL for the OpenGL surface and DAF's in-tree `widgets/` kit for the Dear ImGui layer.

```bash
cd ~/projects
git clone https://github.com/dusk-audio/DAF.git
git -C DAF checkout --detach "$(tr -d '[:space:]' < dusk-studio/DAF_REV)"
```

Build against the DAF commit named in [DAF_REV](../DAF_REV), the one CI and release builds use; the checkout above assumes Dusk Studio is cloned as `dusk-studio/` next to it. When `DAF_REV` moves, check the new commit out the same way (`git -C DAF fetch` first). Configure warns, naming both commits, when the DAF checkout is at a different commit, and builds anyway. Pugl and the widget kit are vendored in the DAF checkout.

Without DAF and its in-tree widgets, `DUSKSTUDIO_ENABLE_NATIVE_UI` defaults to **OFF** and configure says so once, quietly:

```text
-- Native UI: DAF / DAF widgets not found - disabled
```

The rest of the app builds and runs normally, but every native view is gone: opening the notepad reports *"Notepad unavailable: built without the native notepad UI"*, the compressor editor, the virtual keyboard and the audio settings panel say the same of themselves, and the startup dialog does not appear. Passing `-DDUSKSTUDIO_ENABLE_NATIVE_UI=ON` with a checkout missing turns that into a configure error instead of a silent downgrade.

That OFF is sticky, because `DUSKSTUDIO_ENABLE_NATIVE_UI` is a **cached** CMake option — the one dependency here that a later reconfigure won't pick up on its own. Configure `build-linux/` before cloning DAF and cloning it afterwards changes nothing on the next configure, and the "not found" line stops printing too, so nothing hints that the notepad is still off. Either configure into a fresh build directory or force the cache, keeping the rest of the flags from [Configure + build](#configure--build) below:

```bash
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DDUSKSTUDIO_ENABLE_NATIVE_UI=ON
```

#### Windowing backend

DGL picks its windowing backends at configure time, and `-DDGL_BACKEND=` decides which: `auto` (the default), `x11`, `wayland` or `both`. Dusk Studio's configure turns `auto` into `both` when the JUCE fork and the DAF checkout pass the shared Wayland connection probe ([cmake/NativeWaylandCapabilities.cmake](../cmake/NativeWaylandCapabilities.cmake)), and prints `Native Wayland embedding: shared host connection supported` when it does. A `both` build carries X11 and Wayland in one binary and loads the Wayland libraries only when the Wayland path is first tried, so the native views run on X11 by default and on Wayland under `DUSKSTUDIO_NATIVE_WAYLAND=1`. When the probe fails, `auto` keeps DAF's own rule: X11 whenever the X11 development files are installed, Wayland only when they are absent. `x11`, `wayland` and `both` ask for those backends explicitly and fail the configure if their development files are missing. One `dgl-opengl3` target serves every consumer in the tree, so the choice holds for the whole build directory.

Leave it at `auto` for the app. The notepad is a native child window placed inside the JUCE main window, which is an X11 window unless you opt in to native Wayland. A `-DDGL_BACKEND=wayland` build has no X11 path to embed with, so in the default mode it refuses to open the notepad, reporting *Unable to embed session notepad with the current display backend*. The flag is there for the GUI tower's own build directories, which run standalone framework windows on a real Wayland session:

```bash
cmake -S . -B build-spike -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DDUSKSTUDIO_BUILD_GUI_SPIKE=ON -DDGL_BACKEND=wayland
```

## Configure + build

From the Dusk Studio directory:

```bash
cd ~/projects/dusk-studio
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux -j6
```

First configure pulls in JUCE's CMake helpers and may take a minute. Subsequent configures are fast.

Six jobs is a conservative default for a 16 GB-class machine. Large C++
translation units can use roughly 500 MB each, so scale the number to free
memory rather than core count: drop to `-j2` on a 4 GB Raspberry Pi, or raise
it on a 32 GB-class machine. The developer and screenshot helpers accept an
explicit override, for example `DUSK_JOBS=12 scripts/dev.sh`.

The built binary lands at:

```
build-linux/DuskStudio_artefacts/Release/DuskStudio
```

Run it from the terminal:

```bash
./build-linux/DuskStudio_artefacts/Release/DuskStudio
```

### Building Debug instead

```bash
cmake -S . -B build-linux-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-linux-debug -j6
```

### Overriding paths (if not using the sibling layout)

```bash
cmake -S . -B build-linux \
  -DJUCE_PATH=/some/other/JUCE \
  -DDUSK_PLUGINS_PATH=/some/other/plugins \
  -DDAF_PATH=/some/other/DAF
```

## Tests

```bash
cmake -S . -B build-tests -DCMAKE_BUILD_TYPE=Release -DDUSKSTUDIO_BUILD_TESTS=ON
cmake --build build-tests --target dusk-studio-tests -j6
ctest --test-dir build-tests --output-on-failure
```

Use a separate `build-tests/` directory so the two configurations don't fight over CMake cache state.

### Under AddressSanitizer + UBSan

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DDUSKSTUDIO_BUILD_TESTS=ON -DDUSKSTUDIO_ENABLE_ASAN=ON
cmake --build build-asan --target dusk-studio-tests -j6
ASAN_OPTIONS="halt_on_error=1:abort_on_error=1:detect_leaks=0" \
  ctest --test-dir build-asan --output-on-failure
```

CI runs this nightly via [.github/workflows/linux-sanitizer.yml](../.github/workflows/linux-sanitizer.yml).

### Under RealtimeSanitizer

Clang 20 or later with its RTSan runtime checks the audio callback and the
Multicore DSP lanes for allocations, locks and blocking calls as the app runs.
Only the app enters the callback, so it runs the app, not the test binary:

```bash
CC=clang CXX=clang++ cmake -S . -B build-rtsan -DCMAKE_BUILD_TYPE=Release \
  -DDUSKSTUDIO_BUILD_TESTS=ON -DDUSKSTUDIO_ENABLE_RTSAN=ON
bash scripts/regress/rtsan.sh
```

The script builds the app and the fixture plug-ins in `build-rtsan/`, then runs
the self-test and the headless scenario suite on it, and fails on any report
outside `tools/rtsan-suppressions.txt`. Each line there names the issue that
removes it, and goes when that issue is fixed. The suppressions match
symbolized stacks, so `llvm-symbolizer` (or addr2line) has to be on `PATH`.

## Headless self-test

Drives the synthetic DSP pipeline without opening the GUI:

```bash
scripts/run-selftest-xvfb.sh \
  ./build-linux/DuskStudio_artefacts/Release/DuskStudio
```

Useful for confirming the audio engine wires up correctly without needing to drive the UI.

## Audio backend selection

Dusk Studio ships two backends of its own, both speaking to the system directly rather than through JUCE. Pick from the **Audio Device** panel inside Dusk Studio, where they appear as **PipeWire** and **ALSA**.

- **PipeWire** ([src/engine/pipewire/](../src/engine/pipewire/)) — a single `pw_filter` node on the graph; every Sink / Source node is listed as its own device. Correct graph latency and a client that shows up as "Dusk Studio" instead of a generic JACK name. Registered first ([src/engine/device/DeviceManager.cpp:298-312](../src/engine/device/DeviceManager.cpp#L298-L312)), so it wins the first-run pick.
- **ALSA** ([src/engine/alsa/](../src/engine/alsa/)) — direct hardware access, no graph hops. What you get when PipeWire isn't running, and what to pick when you want the interface to yourself.

On a machine with no saved settings the first backend that enumerates any device is selected ([DeviceManager.cpp:321-330](../src/engine/device/DeviceManager.cpp#L321-L330)), which is PipeWire when it's built in and the graph is up. After that your saved choice wins: the stored device blob names its backend and that lookup runs first ([DeviceManager.cpp:517-521](../src/engine/device/DeviceManager.cpp#L517-L521)).

There is no JACK backend to pick: no JACK device type is registered, so nothing JACK-shaped appears in the panel. The native backend talks to PipeWire directly, not through the pipewire-jack shim, and JUCE's device module is not compiled into the Linux app, so the build needs no JACK development headers. To feed other applications while the PipeWire backend is active, patch Dusk Studio inside the graph with qpwgraph or Helvum; on the ALSA backend there is no graph to patch.

The Dusk Studio-native ALSA backend handles USB hot-unplug by surfacing the device error to the engine, which finalises any in-flight take. Details in [MANUAL.md](../MANUAL.md#audio-device-disconnected-mid-session).

## Out-of-process plugin host (opt-in, all platforms)

```bash
DUSKSTUDIO_USE_OOP_PLUGINS=1 ./build-linux/DuskStudio_artefacts/Release/DuskStudio
```

Routes new plugin loads through the `dusk-studio-plugin-host` child process so a misbehaving plugin can't take down the host. Implemented on all three OSes (Linux via `memfd_create` + `futex`, macOS via Mach ports, Windows via named pipes). In-process is the default for the lowest editor latency; set `DUSKSTUDIO_USE_OOP_PLUGINS=1` to opt into the crash-isolating sandbox. Plugin **scanning** is always sandboxed regardless of this flag.

## Packaging the Linux tarball

See [packaging/README.md](../packaging/README.md). Run `scripts/package-tarball.sh` after a Release build in `build-linux/`; it emits `dusk-studio-<version>-Linux-<arch>.tar.xz` (a portable program dir + `install.sh`).

## Known caveats on Linux

- **JUCE-wayland fork is required at runtime.** The fork has five local commits (XEmbed mapping, X11-on-Wayland fix, peer-creation latch, XEmbed bg fix) on top of plugdata-team's `wayland-juce8` branch. Vanilla upstream JUCE will compile (the `addDefaultFormats` shim in [src/engine/JuceCompat.h](../src/engine/JuceCompat.h) abstracts the API split) but will hit the mutter crash on plugin-editor close under GNOME/Wayland. See [CLAUDE.md](../CLAUDE.md) for context.
- **Plugin destructors are intentionally leaked at shutdown.** [src/DuskStudioApp.cpp](../src/DuskStudioApp.cpp) `leakAllPluginInstancesForShutdown` is a Linux-only workaround for Diva's `__cxa_pure_virtual` abort in `~AM_VST3_ViewInterface`. The OS reclaims memory on process exit.
- **No PipeWire backend without its dev package.** The backend compiles only when pkg-config finds `libpipewire-0.3` 0.3.48 or newer at configure time ([CMakeLists.txt:783-789](../CMakeLists.txt#L783-L789)). The configure log says which way it went — `Native PipeWire backend: libpipewire-0.3 <version> found - enabled`, or `... not found - disabled, ALSA only` — and the symptom of a miss is an ALSA-only **Audio Device** panel. Install `libpipewire-0.3-dev` and configure again; the probe re-runs every time, so the same build directory is fine. Pass `-DDUSKSTUDIO_REQUIRE_PIPEWIRE=ON` (what CI and the release build use) to turn the miss into a configure error instead.
- **Compiler warnings.** The vendored Dusk DSP `.cpp` files compiled into Dusk Studio emit shadow/sign-conversion warnings. `DUSKSTUDIO_STRICT_WARNINGS=ON` (`-Werror`) is opt-in but not yet enabled in CI until those are cleaned upstream or wrapped with per-source overrides.

## Reporting build issues

If the build fails, capture:

1. Full CMake configure output (`cmake -S . -B build-linux ...`)
2. Full build output (`cmake --build build-linux -j6 ...`)
3. `cmake --version`, `gcc --version` or `clang --version`, distro + kernel (`uname -a`, `cat /etc/os-release`)
4. Output of `./build-linux/DuskStudio_artefacts/Release/DuskStudio --version` if you got that far

Open an issue on GitHub or paste into the Patreon support thread.
