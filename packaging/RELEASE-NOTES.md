<!-- summary-start -->
Dusk Studio 0.18.0 puts Multi-Comp 2 on every compressor, lets an idle mixer rest and draws the MASTERING page in Dusk Studio's own UI framework. The channel strips run Multi-Comp 2's Opto, FET, VCA and Digital modes, the buses and the master its Bus mode, and the mastering stage its Multiband mode. Each COMP button on a strip, a bus or the master opens the plug-in's own editor, and the mastering page shows every multiband control in a panel of its own. A compressor that is engaged costs more CPU than the one it replaces, about three times as much at 48 kHz, because it always runs at the plug-in's own 2x oversampling. One that is out costs nothing. A channel or bus compressor can be keyed from another track. The channel EQ's frequency and Q knobs read and sound as they do on 4K EQ 2, the channel strips offer Multi-Q 2's Clean EQ (CLEAN), and the master program EQ runs Multi-Q 2's Tube core. VST3 plug-ins run in Dusk Studio's own VST3 host, and an older session moves its VST3 plug-ins onto it with their saved state.

The channel EQ puts the filters above four colour-coded band rows. In Settings, choose Light and adjust the background colour of the console, transport bar and Settings together.

A track recorded with PRINT on keeps the settings it was recorded through apart from the ones it is mixed with, so its gate, EQ and compressor are never applied twice: the take plays as it was printed, the mix settings start out clean, and arming the track for a retake or a punch-in brings the recording settings back.

An idle mixer lets the CPU rest: Multicore DSP wakes only the threads a block needs, meters repaint only when what they show changes, native panels and the editors of the built-in plug-ins draw only when something changes, and a track with no plug-in on it that is muted or has no input costs the audio thread about a twentieth of what it did. On Linux the audio thread is now tested for locks and allocations with every change, and the PipeWire and ALSA audio threads no longer take a lock around each block.

MIDI controllers can switch banks: a binding can follow a bank select, listen to one MIDI input and adjust its response curve, and the TASCAM DP-24 preset maps fader and pan for 24 tracks and the stereo master fader.

MIDI is safer. Each recorded MIDI pass is written to the session folder as a Standard MIDI File, a pass in progress is saved as you play, at most once a second, and every save keeps a backup of the session. A session that cannot be opened offers its autosave and backups instead of failing. Clicking a key on the piano roll keyboard plays it.

SFZ and SF2 instruments that stayed silent after loading in 0.16.0 play again. A take recorded with PRINT on lands where a dry take of the same input does, where it used to land late by the channel's delay. LV2 plug-ins a Linux distribution installs in its lib64 folder appear in the plug-in picker, and the Linux download now needs the liblilv-0-0 and libserd-0-0 packages. A PipeWire graph that moves to a longer block no longer silences playback, a change of its rate is followed instead of going unnoticed, VST3 synths stop their notes at Stop, and sandboxed plug-ins run at audio priority where the system allows it. The built-in reverb, tape echo, tape machine and Sunset are their plug-ins' newest versions: DuskVerb 2 1.1.0, Tape Echo 2 1.1.0, Sunset Circuits 1.1.0, and Tape Machine 2 1.0.14. Tape Machine 2 reports the delay it has on every signal path, Thru included, so a track that runs it stays in step with the rest of the mix. DuskVerb 2 brings nine new engines and 21 more factory programs. Tape Echo 2 is refit to measurements of the original unit, so a session that uses it opens with the same settings and sounds different. Native panels show Greek, Cyrillic, Chinese, Japanese and Korean names, and Hebrew and Arabic names read right to left.

Sessions and autosaves use format 18, which Dusk Studio 0.16 and earlier cannot open. Keep a copy before saving if you need to use an older version. An older session opens with its compressor settings converted to Multi-Comp 2's controls, so an older mix can sound different, and with each channel EQ band on the knob marking that plays where it played.
<!-- summary-end -->

### Known limitations

At very small audio buffers, other busy programs can make occasional blocks run late. If you hear clicks, raise the audio buffer size.

### Downloads

- **Linux** (`.tar.xz`, x86_64 and aarch64): unsigned. Extract, then run
  `./DuskStudio/DuskStudio`, or `./install.sh` for a menu entry, dock/taskbar
  icon, PATH launcher and session-file association. On Wayland the dock icon
  only appears after `install.sh`. The aarch64 build targets 64-bit Raspberry Pi
  OS (Pi 3/4/5). The binary needs `libpipewire-0.3-0` (linked in even to run
  the ALSA backend), `libsuil-0-0`, `liblilv-0-0`, `libserd-0-0`, `libmp3lame0`,
  `libsndfile1`, `libcurl4` and `libarchive13` present on the system; the first
  five are not on a stock desktop install. `README-linux.txt`
  in the tarball lists every linked library with its Debian/Ubuntu package name
  and an `apt install` line. libsodium is compiled in and needs nothing.
  System utf8proc builds also need `libutf8proc3`; the pinned static fallback
  does not. The tarball relies on the distro packages for libcurl and
  libarchive and their shared-library dependencies.
- **macOS** (`.dmg`, Apple Silicon / arm64 only): ad-hoc signed, not
  notarized. The first launch is blocked: click Done, then System Settings ->
  Privacy & Security -> Open Anyway, Open Anyway again, and approve with Touch
  ID or your password. Allow microphone access when asked.
- **Windows** (`.msi`, x64): unsigned. SmartScreen may warn - choose More info
  -> Run anyway. Statically linked, no vc_redist needed. The installer includes
  a pinned Mesa llvmpipe renderer, so the notepad works in virtual machines,
  Remote Desktop sessions and systems whose basic display adapter provides only
  OpenGL 1.1. OpenGL surfaces in Dusk Studio and its plugin-host children use
  CPU rendering; the audio engine is unaffected. A first-frame driver failure
  remains guarded so it cannot cost the same session twice. The installer
  sets Dusk Studio up for every account on the PC. If 0.13 or earlier is
  installed, uninstall
  dusk-studio from Settings -> Apps first (Windows cannot upgrade it in place);
  sessions and settings are kept.
- **Manual** (`MANUAL.pdf`): the Dusk Studio user manual for this release.

Check a download against the `SHA256SUMS` asset before installing. It covers
every payload, so verify with `shasum -a 256 --ignore-missing -c SHA256SUMS`
to check the ones you actually downloaded; without `--ignore-missing` the
files you skipped are reported as failures.

`SHA256SUMS.asc` is a detached OpenPGP signature over `SHA256SUMS`. The public
key is `packaging/release-signing.pub` in the source repository; download it
from this release's tag, compare its fingerprint with the one on the project
site, import it, then check the signature before the hashes:

    VERSION=0.18.0   # this release
    curl -fsSLO "https://raw.githubusercontent.com/dusk-audio/dusk-studio/v$VERSION/packaging/release-signing.pub"
    gpg --show-keys --with-fingerprint release-signing.pub
    gpg --import release-signing.pub
    gpg --verify SHA256SUMS.asc SHA256SUMS
