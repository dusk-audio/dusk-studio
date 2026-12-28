# Dusk Studio 1.0 release plan

The re-platforming campaign onto DAF is not parked until after 1.0.
[Decision 0002](decisions/0002-native-wayland-and-daf.md) resumed it on
2026-10-28. [campaign.md](dejuce/campaign.md) sets its goal, all JUCE removed
by 1.0, and holds the tower order. Work that replaces JUCE with Dusk-owned code
is welcome now, most of all where it moves native Wayland forward. The
definition of done below covers what a user can do with the app and builds
that install without a fight.

This file is the plan of record for the 1.0 milestone. It carries the
definition of done, the original issue triage, the ordered work plan, the
release checklist, and the out-of-scope list.

## Definition of done

Each line below is a check somebody can run and get a yes or a no.

### Functional

- Every issue labelled `1.0-blocker` is closed.
- Every issue labelled `1.0` is closed or explicitly deferred with a reason
  recorded on the issue.
- The demo path runs clean on a packaged build on Linux, macOS and Windows:
  launch, pick a device, create a session from a template, arm a track, set a
  level, record, play back, overdub a second track, bounce the master.
- A fresh install with no third-party plugins installed can insert a reverb, a
  delay, a colour unit and an instrument from a built-in category.
- The session notepad edits lyrics and chords, transposes, and saves to
  `notepad.md` in the session folder.
- A local SFZ and SF2 instrument browser lists what is on disk and loads from
  it, with no network access at any point.
- SFZ Manager browses community SFZ repositories and installs versioned
  packs with portable session references; session loading stays offline.
- Quitting through any route (window close, application quit, SIGTERM, logout)
  runs the same staged shutdown and offers the unsaved-changes prompt.

### Quality

- The full Catch2 suite passes on Linux GCC, Linux TSan, Linux ASan and UBSan,
  Linux arm64, macOS arm64 clang, and Windows MSVC x64.
- All six of those jobs, plus the De-JUCE ratchet, are required checks on
  `main`.
- `tools/juce-gate.sh` passes. Counts may fall. They may not rise.
- `scripts/run-selftest-xvfb.sh` passes on a private display, and CI runs the
  headless self-test on the Linux and arm64 build jobs and in the Linux
  and macOS release jobs; the macOS check on the build Mac runs it too. The Windows jobs do not run it. The Windows leg of
  the regression runner runs it against an installed package
  (`phase1-selftest`), with the IPC self-test beside it (`ipc-selftest`).
- The post-download smoke test passes against the published artifact on each
  of the three platforms.

### Packaging

- The macOS DMG is ad-hoc signed and the documented first-open steps get it
  running on a clean Mac. The Windows MSI is unsigned and the documented
  SmartScreen steps get it running. Neither platform gets a paid certificate
  before the software earns one (#529 and #530, closed as not planned); the
  release workflow signs and notarizes the moment the secrets exist.
- `SHA256SUMS` is published with a detached signature, and the verify command
  is documented.
- All three packages contain the documented package-contents list, verified
  in CI.
- `scripts/verify-release-assets.sh` exits 0 against the published release.

### Docs

- A one-page quickstart exists, is reachable from the app, and ships in every
  package.
- MANUAL.md describes every user-visible change since 0.14.0.
- CHANGELOG.md has a dated `## [1.0.0]` section.
- `scripts/release-metadata-check.sh` passes for the tag.

## Triage

This table records the original 1.0 planning decisions; it is not a live list of
open issues. GitHub milestones are authoritative. The open
[0.18 milestone](https://github.com/dusk-audio/dusk-studio/milestone/12) tracks
the release blockers and final validation that must finish before its tag.
0.17 was never tagged; its work ships in 0.18.
A row numbered `-` was triaged from an issue that no longer exists on GitHub;
the decision it records stands. The framework-removal rows were bucketed
post-1.0 under decision 0001; decision 0002 has since resumed that work.

| # | Title | Bucket | Reason |
|---|---|---|---|
| - | New Feature: Downloadable SFZ | superseded | Replaced by #804's repository browser and downloads in 0.16. |
| 75 | New Feature: Built In Plugins | 1.0 | Agreed 1.0 scope. A fresh install must have a reverb, delay, colour and instrument. Scoped in a comment on the issue. |
| - | Playlist comping (Option B) | done | Shipped in 0.15 as take folders: every recording pass is kept whole as a take on its track, and the comp is built in the audio editor's take lanes. |
| - | SFZ library: cancellable download and hardened ZIP install | superseded | Implemented under #804 in 0.16, including libcurl and libarchive. |
| - | SFZ library: portable session locator and asynchronous loading | superseded | Implemented under #804 in 0.16. |
| - | SFZ library: embedded catalog UI and audited launch packs | superseded | #804 implements browsing external SFZ repositories in 0.16; no signed catalog or instrument packs are bundled. |
| - | Allow builds without signed SFZ catalog support | post-1.0 | Build-option convenience. Does not change what a shipped release does. |
| - | Consolidate and pin the reusable DSP/UI source of truth | post-1.0 | Framework-removal campaign. |
| - | [H2] Replace the mastering multiband processor | post-1.0 | Framework-removal campaign. |
| 296 | [H1d] Replace TapePanel with the TapeMachine 2 DAF UI | 0.14 | The master tape and the built-in tape unit run the Tape Machine 2 plug-in with its own editor; TapePanel is deleted. |
| - | [H6] Delete plug-in hosting and unlink the audio-processors module | post-1.0 | Framework-removal campaign. |
| - | [Devices/macOS] Replace the CoreAudio and CoreMIDI backends | post-1.0 | Framework-removal campaign. |
| - | [Devices/Windows] Replace the WASAPI/ASIO and MIDI backends | post-1.0 | Framework-removal campaign. |
| - | [Engine] Remove remaining audio-basics and DSP primitives | post-1.0 | Framework-removal campaign. |
| - | [DAF fork] Complete the pugl platform contract | post-1.0 | Framework-removal campaign, and touches an out-of-bounds repo. |
| - | [App shell] Replace the application, window and message-thread classes | post-1.0 | Framework-removal campaign. |
| - | [GUI foundation] Dusk ImGui theme, widgets, layout, menus, modals | post-1.0 | Framework-removal campaign. |
| - | [Accessibility] Replace accessibility, keyboard nav and IME behaviour | post-1.0 | Framework-removal campaign. Screen-reader support must survive the port. |
| - | [Waveforms] Replace AudioThumbnail and unlink two modules | post-1.0 | Framework-removal campaign. |
| - | [GUI] Port console, mixer, aux, master strip and DSP editor views | post-1.0 | Framework-removal campaign. |
| - | [GUI] Port tape, region, transport and timeline views | post-1.0 | Framework-removal campaign. |
| - | [GUI] Port piano roll, virtual keyboard, bindings, controller views | post-1.0 | Framework-removal campaign. |
| - | [GUI] Port mastering, multisample, picker and native editor views | post-1.0 | Framework-removal campaign. |
| - | [GUI] Port startup, settings, dialogs, file, import and support flows | post-1.0 | Framework-removal campaign. |
| - | [Model] Remove framework types from session, serialization, undo | post-1.0 | Framework-removal campaign. |
| - | [Platform] Replace remaining core utilities and application services | post-1.0 | Framework-removal campaign. |
| - | [Final gate] Remove the framework from CMake, CI, packaging, tests, docs | post-1.0 | Framework-removal campaign. |
| - | Run the macOS checks on the build Mac | done | `scripts/regress.sh mac --report` runs them there and sends GitHub the required check. No self-hosted runner, because the repository is public. The disk image is still built on a GitHub machine. |
| 340 | Change Tape Machine to use the Tape Machine 2 plugin | 1.0 | The built-in colour insert (#75) runs this core, and the master bus cannot run a different one from the same donor path. Landed with a tone regression pinning the new voicing. |
| 341 | Change EQ DSP to 4K-EQ-2 DSP | done | The channel EQ runs the 4K EQ 2 core. Landed with a tone regression pinning the new voicing. The bus EQ has since moved to its own Tone EQ (#705). |
| - | Change compressors to use Multi-Comp-2 DSP | deferred (1.1) | Moved to 1.1 on 2026-09-15: the Multi-Comp 2 core is not finished in the plugins repo, so 1.0 ships the current compressor core. |
| 442 | ASan+UBSan and Raspberry Pi jobs are not required checks | done | Both are required checks on `main` now, the Pi build included. |
| 500 | CloneTrackAction native-insert clone and undo has no coverage | 1.0 | A shipped clone and undo path with no automated test. |
| - | Inline non-modal editor status in the aux slot area | post-1.0 | The unprompted modal was already removed by #459; the remaining alerts are click-initiated. What is left is additive inline status, absorbed by the aux GUI port. |
| 503 | Small residues from the milestone-6 audits | 1.0 | Four small correctness defects in shipped single-instance and hosting code. |
| 504 | Windows IPC self-test harnesses resolve the child without .exe and hang | done | Fixed by #570. Not a CI gate. See the verdict below. |
| 507 | SIGTERM bypasses the staged shutdown | 1.0-blocker | Logout or a supervisor stop skips the unsaved-changes prompt and leaves plugin children to the reaper. |
| 508 | Sandboxed slot loaded at runtime loses its child within 200 ms | 1.0-blocker | A shipped sandboxing feature drops the plugin on a real path. |
| 529 | Sign and notarize the macOS DMG | closed (not planned) | Workflow signing and notarization gates exist, but Developer ID credentials are not configured. |
| 530 | Sign the Windows MSI and its executables | closed (not planned) | Workflow Authenticode path exists; no certificate until the software earns one. |
| 531 | Publish a signed SHA256SUMS | done | Implemented and closed: signed checksums and verification. |
| 532 | Post-download smoke test for published artifacts | done | Implemented and closed: smoke-test scripts exercise downloaded artifacts. |
| 533 | Quickstart page linked from the app and every package | done | Implemented and closed: quickstart, app link and package copies. |
| 534 | Define the 1.0 package contents and verify all three packagers | done | Implemented and closed: shared contents contract and verification for all three packagers. |
| 535 | Local instrument browser for soundfonts on disk | done | Local browsing shipped in 0.14; #804 adds repository browsing alongside it in 0.16. |
| 536 | Walk the demo path on packaged builds and file what it snags on | 1.0 | Individual demo-path bugs have been fixed one at a time. Nobody has walked the whole path on a shipped build. |
| 605 | Self-test coverage across CI platforms | 1.0 | macOS CI and the Linux and macOS release jobs now run it; Windows CI does not, and the regression runner's Windows leg covers it (see the checklist). |
| 804 | SFZ library: online catalog, downloads and portable locators | done | Shipped in 0.16: four external SFZ sources, staged installation, portable references and asynchronous loading. |
| 606 | Built-in suite placeholder in package contract | 1.0 | The contract listed plugin files the in-binary suite never produces. |
| 607 | Signing wording in release docs | 1.0 | README, QUICKSTART and MANUAL described all builds as unsigned after the workflow gained signing. |
| 608 | Release-plan status drift | 1.0 | This document listed #531 to #534 as open after they shipped. |

Nothing was bucketed `wontfix`.

### On #504

Not a blocker. `windows-tests.yml` builds the app and the Catch2 binary and
runs the suite through `ctest`, with explicit greps that require the four
`ipc-stub` regressions and the eight `FileImporter` regressions to be present
in the inventory. `DUSKSTUDIO_RUN_IPC_SELFTEST` and `DUSKSTUDIO_IPC_HOST_TEST`
are app-level environment-gated paths in `src/DuskStudioApp.cpp`. No workflow
or test target sets them, so the Windows release gate is unaffected by the
hang. The regression runner does: `scripts/regress/linux.sh` sets both, and
its Windows leg sets `DUSKSTUDIO_RUN_IPC_SELFTEST` against an installed
package.

It was fixed for 1.0 by #570, which resolves the child under its real `.exe`
name. No CI job runs the harness on Windows; the regression runner's Windows
leg does (see Quality above).

## Work plan

PR-sized units, in order. Estimates are hours of focused work, not elapsed
time. The two columns of subsystems are disjoint within each stage, so two
people can take one item each without colliding.

### Stage 1 - Blockers

| Item | Issue | Est | Touches |
|---|---|---|---|
| SIGTERM routes through the staged shutdown | 507 | 4-6 | `src/DuskStudioApp.cpp`, `src/ui/MainComponent.cpp`, `src/foundation/MessageThread.h` |
| Runtime-enabled sandboxed slot keeps its child | 508 | 8-16 | `src/engine/PluginSlot.cpp`, `src/engine/ipc/`, `src/engine/ipc/PluginHostMain.cpp` |

508 is the uncertain one. The reproduction is known and the suspect exit path
is named in the issue, but the cause is not established. Treat the upper
estimate as the real one.

### Stage 2 - Demo path

| Item | Issue | Est | Touches |
|---|---|---|---|
| Walk the path on packaged builds, file the snags | 536 | 6-8 | No code. Produces the follow-up list. |
| Follow-up fixes from that walk | from 536 | unknown | Sized once 536 is done |

536 gates the size of stage 2. Do it early even though it produces no code, so
the follow-ups are known before the schedule is committed.

### Stage 3 - Scope

| Item | Issue | Est | Touches |
|---|---|---|---|
| Built-in plugin suite: slot type, picker category, serialization | 75 | 16-24 | `src/engine/PluginSlot.*`, `src/ui/PluginPickerModel.*`, `src/ui/imgui/PluginPickerView.*`, `src/session/` |
| Built-in plugin suite: the units and their editors | 75 | 16-24 | `src/dsp/`, `src/ui/`, donor cores |
| Local SFZ and SF2 browser; repository library | 535, 804 | complete | `src/ui/multisample/`, `src/engine/sfz/`, `src/session/` |
| CloneTrackAction coverage | 500 | 3-4 | `tests/`, self-test leg |
| Milestone-6 audit residues | 503 | 4-6 | `src/util/SingleInstance.cpp`, `src/engine/PluginSlot.cpp`, `src/ui/ChannelStripComponent.cpp` |
| Windows self-test harness child resolution | 504 | 2-3 | `src/DuskStudioApp.cpp`, `src/engine/PluginManager.h` |
| Channel EQ on the 4K EQ 2 core | 341 | 4-6 | donor shared DSP, `src/dsp/ChannelStrip.*`, `tests/` |

The two 75 items are sequential. The rest of stage 3 is independent of both.

### Stage 4 - Packaging and release

| Item | Issue | Est | Touches |
|---|---|---|---|
| Required checks on the main ruleset (done; closed) | 442 | - | Repository settings only |
| macOS Developer ID signing and notarization (closed as not planned; credentials absent) | 529 | - | `.github/workflows/release.yml`, repository secrets |
| Windows Authenticode signing (closed as not planned; credentials absent) | 530 | - | `.github/workflows/release.yml`, repository secrets |
| Signed SHA256SUMS (done; closed) | 531 | - | `.github/workflows/release.yml`, `scripts/verify-release-assets.sh` |
| Package contents list and CI check (done; closed) | 534 | - | `scripts/package-*.sh`, `CMakeLists.txt`, workflows |
| Quickstart page and in-app link (done; closed) | 533 | - | Docs, `src/ui/` help and startup surface, packaging |
| Post-download smoke test (done; closed) | 532 | - | `scripts/release-smoke-test.sh`, PowerShell sibling |

The signing workflow is implemented, but no certificates are configured and
none are planned before the software earns them (#529 and #530 closed as not
planned). A `v*` tag ships the ad-hoc macOS DMG and the unsigned Windows MSI;
only the `SHA256SUMS` signature (a GPG key, no cost) is required to publish.

Total, excluding the unknown follow-ups from 536 and the upper tail on 508:
roughly 110 to 160 hours.

## Release checklist

### Build matrix

| Platform | Workflow | Job |
|---|---|---|
| Linux x86_64 | `linux-build.yml` | Build + tests (GCC Release, Ubuntu 22.04, amd64) |
| Linux arm64 | `raspberry-pi-build.yml` | Build + tests (GCC Release, Ubuntu 22.04, arm64) |
| Linux TSan | `linux-sanitizer.yml` | Catch2 tests (TSan, Ubuntu 22.04) |
| Linux ASan + UBSan | `linux-sanitizer.yml` | Catch2 tests (ASan + UBSan, Ubuntu 26.04) |
| macOS arm64 | none: `scripts/regress.sh mac --report` | Build + tests (clang Release, macOS arm64) |
| Windows x64 | `windows-tests.yml` | Catch2 tests (MSVC x64 Release, Windows) |
| Coupling gate | `linux-build.yml` | De-JUCE ratchet |

All seven are required checks on `main` (#442). The Raspberry Pi build stays
required: running on a Pi is a goal, not a courtesy port.

### The test gate

The release criterion is not a single test count. The number of registered
cases is platform-dependent by design: some test sources compile only on
Windows or macOS, and `release-mechanics-contract` is a shell test added only on
Unix. The gate is two checks. `ctest` exits 0 on every platform in the matrix
above, with no test skipped that is not environment-gated, and the `ctest -N`
inventory on each platform carries every case that platform is expected to
register, so a test source dropped from `tests/CMakeLists.txt` fails the gate
instead of passing with a smaller suite.

How it runs in CI:

- `linux-build.yml` configures with `-DDUSKSTUDIO_BUILD_TESTS=ON`, builds
  `dusk-studio-tests`, and runs `ctest`. Beside that it runs the self-tests, the
  headless scenarios, the window suite in parts and the desktop legs.
- `linux-sanitizer.yml` runs the same suite twice, once under TSan and once
  under ASan and UBSan, split over two and three machines.
- `raspberry-pi-build.yml` runs it on `ubuntu-22.04-arm`.
- `scripts/regress.sh mac --report` runs it, the self-tests, the headless scenarios
  and the window suite on the build Mac, and sends the result as a commit status.
- `windows-tests.yml` runs the same on `windows-2022`. Before `ctest` it greps
  the `ctest -N` inventory for four named `ipc-stub` cases and eight named
  `FileImporter` cases, so a build that silently drops those Windows
  regressions fails rather than passing with fewer tests.

Discovery is automatic. `catch_discover_tests` registers each case of
`dusk-studio-tests` in eight tag-filtered passes. The passes for cases that
skip on a host without the fixture they need (`[alsa]`, `[host-limits]`, the
SFZ disk-full tags, `[sfz-filesystem-fixture]` and `[permission-fixture]`) add
`--allow-running-no-tests`, so an all-skipped run scores as a pass. `[ipc]` and
`[sfz-shutdown]` cases run serially, and one general pass takes everything
else. On Linux the separate `dusk-alsa-output-tests` binary gets a pass of its
own. Adding a `TEST_CASE` and listing its `.cpp` in `tests/CMakeLists.txt`,
with every `src/` source it calls that the target does not compile yet, is
the whole wiring step.

The release jobs in `release.yml` build and run the suite again on each
platform before packaging. No artifact is produced from a red suite.

### Signing and notarization

The macOS and Windows rows describe what the workflow does once the
credentials exist; 1.0 ships without them. The Linux row is required.

| OS | Artifact | Requirement | Credentials |
|---|---|---|---|
| macOS | `.app` inside the DMG, and the DMG | Developer ID Application signature, hardened runtime, secure timestamp, notarized and stapled | Developer ID Application certificate as base64 `.p12` plus password, Apple Team ID, and an App Store Connect API key (issuer ID, key ID, `.p8`) or an Apple ID with an app-specific password |
| Windows | `DuskStudio.exe`, `dusk-studio-plugin-host.exe`, and the MSI | Authenticode signature with an RFC 3161 timestamp | Code-signing certificate. Since June 2023 both OV and EV are issued on hardware tokens or through a cloud service, so this is Azure Trusted Signing, a cloud HSM through a CSP, or a self-hosted runner with the token attached |
| Linux | `SHA256SUMS` | Detached signature, public key published, verify command documented | Release signing private key and its passphrase |

Every credential is a repository secret. Only the Linux row fails closed: a
`v*` tag without `RELEASE_SIGNING_KEY` and its passphrase fails the release job
and publishes nothing. Missing macOS or Windows signing secrets emit a notice,
and the tag ships the ad-hoc signed DMG and the unsigned MSI (#620).

### Package contents

#533 and #534 are implemented and closed: the quickstart and app link ship,
and CI verifies the shared package-contents contract. Every package contains:
the app, `dusk-studio-plugin-host`, the built-in plugin suite compiled into the
binary, the quickstart, `LICENSE` and `LICENSES.txt`, plus
platform integration files where the platform has them. Project templates are
in the app through `src/session/SessionTemplates.h` and ship as code, not as
files. CI asserts the list per packager.

No third-party plugin is bundled in any package. That invariant comes from the
licence position in LICENSES.txt and does not change for 1.0.

### Tag procedure

Follow MAINTAINER-GUIDE Part 10 exactly. In short:

1. Finish the changelog section, then run `scripts/bump-version.sh` with the
   version and an explicit reviewed release-notes summary, including any
   session-format warning.
2. Date the heading, run `scripts/release-metadata-check.sh`, run the Patreon
   freshness check from the primary checkout.
3. Rebuild app and tests, run the full suite, the coupling gate, and the
   headless self-test under Xvfb. Never launch a release binary on the live
   session.
4. Commit the metadata, record `RELEASE_COMMIT`.
5. Land that commit on `origin/main` and prove containment.
6. Tag that exact commit and push only the tag.

**Pushing any `v*` tag starts `release.yml`.** Preflight rejects a tag that is
not `v$(cat VERSION)` and proves the private-repo token can write before any
build starts. Linux, macOS, Windows and manual jobs then run in parallel, and
one publisher assembles the assets, creates `SHA256SUMS`, and writes the
release to the private repository `dusk-audio/dusk-studio-releases`. There is
no dry run. Do not push a `v*` tag to test anything.

### Acceptance after the tag

- `scripts/verify-release-assets.sh v1.0.0` exits 0.
- The published release carries the six existing assets plus the signature
  asset from #531 (implemented and closed).
- The smoke test from #532 (implemented and closed) passes against each
  downloaded artifact.
- macOS: the documented first-open steps launch the app on a clean Mac (with
  Developer ID credentials, `spctl --assess` reports `source=Notarized
  Developer ID` and `stapler validate` exits 0 instead).
- Windows: the documented SmartScreen steps install and launch it (with a
  certificate, `signtool verify /pa /v` exits 0 for the MSI and both
  executables instead).
- Linux: the detached signature verifies against the published public key.

Do not announce until all of the above pass. A green workflow is not a
release.

## Out of scope for 1.0

- Compressors on the Multi-Comp 2 core. The core is not finished in the
  plugins repo, so 1.0 ships the current compressor core and the swap moves
  to 1.1. The other donor-core moves are in 1.0: #340 because the built-in
  colour insert needs the Tape Machine 2 core and the master bus cannot run a
  different core from the same donor path, and #341 so the EQ ships its V2
  tone rather than one voicing replaced in the first point release. Both
  landed with a tone regression pinning the new voicing.
- Reworking DAF for its own sake. It is the one framework repository, with
  pugl and the widget kit in-tree, and the native notepad UI and the built-in
  unit editors are built on it. A change to it lands through a DAF pull
  request when Dusk Studio needs it; under decision 0002 that includes the
  native Wayland work, such as the runtime backend choice and file drop
  targets.
- MIDI take folders and Flatten. Both were dropped; audio comping
  shipped in 0.15 as take folders.
- Any feature not named in the definition of done above. New feature requests
  arriving during the 1.0 push get `post-1.0` on sight.
