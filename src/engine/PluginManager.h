#pragma once

#include "JuceCompat.h"
#include "PluginDescriptor.h"

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio
{
// Owns the private JUCE format manager and legacy plugin list. Public metadata
// views use PluginDescriptor; JUCE conversion is confined to this host boundary.
class PluginManager
{
public:
    PluginManager();
    ~PluginManager();

    int getPluginCount() const noexcept { return knownPluginList.getNumTypes(); }

    void setOopEnabled (bool enable) noexcept { oopEnabled = enable; }
    bool isOopEnabled() const noexcept       { return oopEnabled; }

    // Whether a PluginSlot may host VST3, in process or in its sandbox child.
    // Not where the native VST3 host is built: JUCE's VST3 host locks and
    // allocates on the audio thread every block. The tests and scenarios that
    // drive the standard host and the sandbox through VST3 fixtures turn it on
    // for themselves; nothing else does.
    void allowStandardHostVst3ForTests (bool allow) noexcept { standardHostVst3Allowed = allow; }
    bool standardHostRunsVst3() const noexcept
    {
       #if DUSKSTUDIO_HAS_NATIVE_VST3
        return standardHostVst3Allowed;
       #else
        return true;
       #endif
    }

    int getLastScanSandboxSkips() const noexcept
    { return lastScanSandboxSkips.load (std::memory_order_relaxed); }

    // Plugins quarantined by an earlier scan (a crash, a hang, or a payload the
    // child couldn't produce). Every later scan skips them outright, so without
    // this count a machine that quarantined its library just reports "0 added".
    int getQuarantinedCount() const
    { return knownPluginList.getBlacklistedFiles().size(); }

    juce::String getHostExecutablePath() const;

    // The mode the sandbox child is launched in. Only harnesses ever move it,
    // and only so they can drive the real child in one of its stub modes.
    std::string getHostModeArg() const
    {
        if (! hostModeArgOverride.empty()) return hostModeArgOverride;
        return "--ipc-host";
    }

    // The child is resolved beside the running executable, which is the app in
    // production and the Catch2 binary under ctest - where no child sits, so the
    // sandboxed load path is unreachable without this. Both strings are empty in
    // production, leaving the resolution above untouched.
    void setHostExecutableOverride (std::string path, std::string modeArg)
    {
        hostExecutableOverride = std::move (path);
        hostModeArgOverride    = std::move (modeArg);
    }

    std::vector<PluginDescriptor> getInstrumentDescriptions() const;
    std::vector<PluginDescriptor> getEffectDescriptions() const;

    std::vector<PluginDescriptor> getClapEffectDescriptions() const;
    std::vector<PluginDescriptor> getClapInstrumentDescriptions() const;
    void scanClapPlugins (const std::atomic<bool>* abort = nullptr);

    std::vector<PluginDescriptor> getLv2EffectDescriptions() const;
    std::vector<PluginDescriptor> getLv2InstrumentDescriptions() const;
    void scanLv2Plugins (const std::atomic<bool>* abort = nullptr);

    std::vector<PluginDescriptor> getVst3NativeEffectDescriptions() const;
    std::vector<PluginDescriptor> getVst3NativeInstrumentDescriptions() const;
    void scanVst3NativePlugins (const std::atomic<bool>* abort = nullptr);

    std::vector<PluginDescriptor> getAuEffectDescriptions() const;
    std::vector<PluginDescriptor> getAuInstrumentDescriptions() const;
    void scanAuPlugins (const std::atomic<bool>* abort = nullptr);

    std::unique_ptr<juce::AudioPluginInstance>
    createPluginInstance (const juce::File& pluginFile,
                          double sampleRate, int blockSize,
                          juce::String& errorMessage);

    std::unique_ptr<juce::AudioPluginInstance>
    createPluginInstance (const PluginDescriptor& descriptor,
                          double sampleRate, int blockSize,
                          juce::String& errorMessage);

    void createPluginInstanceAsync (
        const PluginDescriptor& descriptor, double sampleRate, int blockSize,
        std::function<void (std::unique_ptr<juce::AudioPluginInstance>, juce::String)> callback);

    // Conversion helpers used by PluginSlot at the private legacy-host edge.
    PluginDescriptor descriptorForInstance (juce::AudioPluginInstance&) const;
    bool descriptorFromLegacyXml (const juce::String&, PluginDescriptor&) const;
    juce::String descriptorToLegacyXml (const PluginDescriptor&) const;

   #if defined(DUSKSTUDIO_TESTS)
    static PluginDescriptor descriptorFromJuceForTest (
        const juce::PluginDescription&);
    static juce::PluginDescription descriptorToJuceForTest (
        const PluginDescriptor&);
    static std::vector<PluginDescriptor> importLegacyNativeCacheForTest (
        const juce::String& xml,
        const std::function<bool (const juce::File&)>& locationExists);
    static bool loadNativeCacheSourcesForTest (
        const std::optional<std::string>& jsonSource,
        const std::optional<juce::String>& legacyXmlSource,
        const std::function<bool (const juce::File&)>& locationExists,
        std::vector<PluginDescriptor>& into);
    void saveCacheForTest() const { saveCache(); }
   #endif

    juce::File getCacheFile() const;
    juce::File getDeadMansPedalFile() const;

    int scanInstalledPlugins();
    int scanInstalledPlugins (std::function<bool (float, const juce::String&)> onProgress,
                              const std::atomic<bool>* abort = nullptr);

private:
    juce_compat::FormatManager formatManager;
    juce::KnownPluginList knownPluginList;

    mutable juce::CriticalSection nativeDescriptionsLock;
    std::vector<PluginDescriptor> clapDescriptions;
    std::vector<PluginDescriptor> lv2Descriptions;
    std::vector<PluginDescriptor> vst3NativeDescriptions;
    std::vector<PluginDescriptor> auDescriptions;
    bool oopEnabled { false };
    bool standardHostVst3Allowed { false };
    std::atomic<int> lastScanSandboxSkips { 0 };

    std::string hostExecutableOverride;
    std::string hostModeArgOverride;

    std::vector<PluginDescriptor> filterByInstrumentFlag (
        const std::vector<PluginDescriptor>& source, bool wantInstrument) const;

    void loadCache();
    void saveCache() const;
    std::filesystem::path customLv2BundleList() const;

    juce::File nativeCacheFile (const char* fileName) const;
#if DUSKSTUDIO_HAS_NATIVE_CLAP || DUSKSTUDIO_HAS_NATIVE_VST3
    // What one sandboxed native-bundle scan settled.
    enum class NativeScanOutcome
    {
        Handled,     // the child settled it; do NOT re-run the bundle in-process
        NoSandbox,   // no usable child was started; the caller falls back in-process
        Cancelled    // user stopped the scan; abandon the phase without caching it
    };

    NativeScanOutcome scanNativeBundleSandboxed (const char* format, const juce::File& bundle,
                                                 std::vector<PluginDescriptor>& into,
                                                 const std::atomic<bool>* abort) const;
#endif
    void loadNativeCache (std::vector<PluginDescriptor>& into,
                          const char* jsonFileName, const char* legacyXmlFileName,
                          bool bundleIsDirectory);
    void loadAuCache();
    void saveNativeCache (const std::vector<PluginDescriptor>& from,
                          const char* jsonFileName) const;
};

// File name of the out-of-process host child. Windows needs the suffix, and
// the IPC harnesses in DuskStudioApp resolve the child through here so they
// cannot drift from the name the loader launches.
inline const char* pluginHostExecutableName() noexcept
{
   #if JUCE_WINDOWS
    return "dusk-studio-plugin-host.exe";
   #else
    return "dusk-studio-plugin-host";
   #endif
}

inline juce::String PluginManager::getHostExecutablePath() const
{
   #if DUSKSTUDIO_HAS_OOP_PLUGINS
    if (! hostExecutableOverride.empty()) return hostExecutableOverride;
    auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
    return exe.getParentDirectory().getChildFile (pluginHostExecutableName()).getFullPathName();
   #else
    return {};
   #endif
}
} // namespace duskstudio
