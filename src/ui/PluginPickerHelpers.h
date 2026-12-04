#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include <string>

namespace duskstudio
{
class PluginManager;
class PluginSlot;
struct PluginDescriptor;

// Shared plugin-picker UX used by per-channel insert slots and per-aux send-FX
// slots. The picker, scan, and file-chooser flows are identical between the
// two surfaces; the only differences are which PluginSlot they target and
// what to refresh on success. Keeping the implementation here avoids two
// slowly-diverging copies of the same menu-building / descriptor-load
// code.
namespace pluginpicker
{
// Filter applied to the installed-plugin list before the picker is
// shown. Effect slots (channel strip in Mono/Stereo mode, aux send-FX
// slots) want Effects only - instrument plugins need MIDI input to
// produce sound and render as no-op or unstable when loaded as audio
// inserts. Instrument slots (channel strip in MIDI mode) want
// Instruments only.
enum class PluginKind { Effects, Instruments };

// Open a popup menu of installed plugins anchored on `target`. On selection:
//   - 1..N -> resolves to cached descriptors and loads the selected plugin.
//   - "Scan plugins" -> runs the synchronous scan + reopens the picker.
//   - "Browse for file..." -> opens the in-window DuskFileBrowser.
// `onChange` runs on every successful change to the slot.
//
// `kind` filters the visible list: Effects hides instruments,
// Instruments hides effects. The Browse-for-file path is unfiltered -
// if the user explicitly browses to a file we trust their choice.
//
// `screenPosition` overrides the menu anchor. Pass the cursor's screen
// position when `target` is a large click-target (full-slot placeholder)
// so the menu appears at the click rather than at the component's
// top-left. Default {-1,-1} means "use target component bounds".
// `onPickHardwareInsert`, when set, adds a top-of-menu "External
// Hardware Insert..." item. Selection invokes the callback - the caller
// is expected to flip the strip's insertMode to Hardware and open the
// HardwareInsertEditor modal. Empty/null callback hides the menu entry
// (preserves the existing menu shape for surfaces that don't support
// hardware inserts).
// `onPickNativeClap`, when set, MERGES native-CLAP plugins (PluginManager's CLAP
// scan) into the list tagged "(CLAP)" and routes a CLAP selection here (the .clap
// bundle path) instead of the JUCE loader. Used by every surface with a native CLAP
// host - aux lanes AND channel-strip effect slots - which expose CLAP rows alongside
// their JUCE-hosted VST3/LV2/AU. Unset -> no CLAP rows (surfaces without a native host).
// `onPickNativeLv2` is the LV2 twin: merges native LV2 rows (bundle-directory
// paths) and routes their selection here. When set, JUCE-format "LV2" effect rows
// are hidden so each plugin appears once, hosted natively; unset -> JUCE LV2 rows
// stay as the fallback host.
// `onPickNativeVst3` is the VST3 twin: merges native VST3 rows (.vst3 bundle
// paths), hides the JUCE-format "VST3" effect rows, and routes selection here.
// `onPickNativeAu` is the macOS AU twin: merges registry rows, hides JUCE AU
// duplicates, and routes the stable component identifier here.
// `onPickSoundfont`, when set, adds the "Soundfont" button to an instrument
// picker and hands the chosen .sfz / .sf2 to the caller's multisample rung.
// `onPickBuiltin` routes the built-in suite. Its rows come from the compiled-in
// registry rather than a scan and always appear (there is nothing to install),
// so a surface that can host them must always pass this.
void openPickerMenu (PluginSlot& slot,
                      juce::Component& target,
                      std::function<void()> onChange,
                      PluginKind kind,
                      juce::Point<int> screenPosition = { -1, -1 },
                      std::function<void()> onPickHardwareInsert = {},
                      bool suppressSecondaryButtons = false,
                      std::function<void (const juce::File&, const juce::String&)> onPickNativeClap = {},
                      std::function<void (const juce::File&, const juce::String&)> onPickNativeLv2 = {},
                      std::function<void (const juce::File&, const juce::String&)> onPickNativeVst3 = {},
                      std::function<void (const juce::File&)> onPickSoundfont = {},
                      std::function<void (const juce::String&)> onPickNativeAu = {},
                      std::function<void (const std::string&)> onPickBuiltin = {});

// Two-step insert flow. Step 1 shows a small modal with three big
// buttons - Hardware Insert / SFZ Manager / Plugin - letting the user
// pick WHAT kind of insert they want before the (potentially long)
// plugin list appears. Step 2 routes to the existing helper:
//   - Hardware Insert -> onPickHardwareInsert() (no-op if unset)
//   - SFZ Manager     -> onPickSfzLibrary()
//   - Soundfont       -> direct local-file fallback when no manager is available
//   - Plugin          -> openPickerMenu (existing plugin list flow)
// Same lifetime / callback contract as openPickerMenu - onChange runs
// on every successful slot change. Buttons whose callback is unset are
// hidden (HW insert on a MIDI/instrument slot, Soundfont on a surface
// with no multisample rung).
void openInsertChooser (PluginSlot& slot,
                         juce::Component& target,
                         std::function<void()> onChange,
                         PluginKind kind,
                         std::function<void()> onPickHardwareInsert = {},
                         std::function<void (const juce::File&, const juce::String&)> onPickNativeClap = {},
                         std::function<void (const juce::File&, const juce::String&)> onPickNativeLv2 = {},
                         std::function<void (const juce::File&, const juce::String&)> onPickNativeVst3 = {},
                         std::function<void (const juce::File&)> onPickSoundfont = {},
                         std::function<void (const juce::String&)> onPickNativeAu = {},
                         std::function<void (const std::string&)> onPickBuiltin = {},
                         std::function<void()> onPickSfzLibrary = {});

// Background scan with an in-window progress modal and completion alert.
// Without a parent or active window, scanning runs synchronously.
// `onAlertDismiss` fires after the user dismisses the completion alert;
// use it to chain subsequent UI work (e.g. reopening the picker) so the
// follow-up doesn't stack on top of the alert and hide it.
void runScanModal (PluginManager& manager, juce::Component* parent = nullptr,
                    std::function<void()> onAlertDismiss = {});

// Message-thread shutdown only: cancel and join before destroying the manager.
void closeForShutdown();

// Open the in-window DuskFileBrowser to pick a plugin file (.vst3 / .so /
// .lv2), loading on selection. `onChange` runs on successful load. `expectedKind`
// gates the load: if the picked plugin's effect/instrument flag doesn't
// match (e.g. user browses to a synth on an audio track expecting an
// effect), the slot is unloaded and an alert is shown.
//
// `parentForLifetime` is a SafePointer to the UI component hosting the
// browser. The async callback captures it and bails if the parent is
// destroyed while the dialog is still open (user switches stages, quits).
//
// `onPickNativeVst3Row`, when set, takes a picked .vst3 instead of `slot`: the
// file's class of the expected kind goes to it as a native picker row would.
void openFileChooser (PluginSlot& slot,
                       std::function<void()> onChange,
                       juce::Component::SafePointer<juce::Component> parentForLifetime,
                       PluginKind expectedKind = PluginKind::Effects,
                       std::function<void (const PluginDescriptor&)> onPickNativeVst3Row = {});
}
} // namespace duskstudio
