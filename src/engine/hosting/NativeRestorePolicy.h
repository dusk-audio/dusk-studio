#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace duskstudio::hosting
{
struct NativeRestoreFailure
{
    std::string format;
    std::string pluginName;
    std::string reason;
    int slotIndex = -1;
    // The plug-in runs with its saved settings; reason says what it lacks.
    bool loaded = false;
};

// What has become of an insert that a render plays through: it stopped playing, or it
// was started again for the render and did not find files it had before.
enum class InsertLoss { none, stopped, files };

enum class NativeEditorFormat
{
    Clap,
    Lv2,
    Vst3,
    AudioUnit,
};

struct NativeEditorAttachFailure
{
    std::string logLine;
    std::string title;
    std::string message;
};

inline std::string_view nativeEditorFormatName (NativeEditorFormat format) noexcept
{
    switch (format)
    {
        case NativeEditorFormat::Clap:      return "CLAP";
        case NativeEditorFormat::Lv2:       return "LV2";
        case NativeEditorFormat::Vst3:      return "VST3";
        case NativeEditorFormat::AudioUnit: return "Audio Unit";
    }
    return "native plug-in";
}

inline NativeEditorAttachFailure describeNativeEditorAttachFailure (
    NativeEditorFormat format,
    std::string_view pluginName,
    std::string_view error)
{
    const std::string formatName (nativeEditorFormatName (format));
    const std::string name = pluginName.empty() ? "Unknown plug-in"
                                                 : std::string (pluginName);
    const std::string reason = error.empty() ? "The plug-in did not report a reason."
                                              : std::string (error);
    return {
        "[Dusk Studio/native editor] " + name + " [" + formatName + "]: " + reason,
        "Couldn't open " + formatName + " editor",
        name + " [" + formatName + "]:\n" + reason,
    };
}

// One decision point for every native format: a failed attach is both logged
// for diagnostics and surfaced to the user. Callers provide the presentation
// callbacks so this policy remains JUCE-free and directly testable.
template <typename LogFn, typename AlertFn>
bool enforceNativeEditorAttachPolicy (bool attached,
                                      NativeEditorFormat format,
                                      std::string_view pluginName,
                                      std::string_view error,
                                      LogFn&& log,
                                      AlertFn&& alert)
{
    if (attached)
        return true;

    const auto failure = describeNativeEditorAttachFailure (
        format, pluginName, error);
    std::forward<LogFn> (log) (failure.logLine);
    std::forward<AlertFn> (alert) (failure.title, failure.message);
    return false;
}

inline std::string nativePluginName (const std::string& path,
                                     const std::string& pluginId = {})
{
    try
    {
        const auto name = std::filesystem::u8path (path).stem().u8string();
        if (! name.empty()) return name;
    }
    catch (const std::filesystem::filesystem_error&)
    {
    }
    if (! pluginId.empty()) return pluginId;
    return path;
}

// A native plug-in that rejected its saved state must not remain live while
// the save path deliberately preserves (rather than refreshes) that state.
// Keeping the policy here makes the prepared and deferred restore paths use
// the same decision and gives every host format the same offline behaviour.
template <typename UnloadFn>
std::string enforceRestorePolicy (bool loadSucceeded,
                                  bool stateWasSupplied,
                                  bool stateWasAccepted,
                                  std::string_view loadError,
                                  std::size_t stateBytes,
                                  UnloadFn&& unload)
{
    if (loadSucceeded && (! stateWasSupplied || stateWasAccepted))
        return {};

    std::forward<UnloadFn> (unload)();

    if (! loadSucceeded)
    {
        std::string reason = "plug-in load failed";
        if (! loadError.empty())
        {
            reason += ": ";
            reason.append (loadError.data(), loadError.size());
        }
        reason += "; slot left offline";
        return reason;
    }

    std::string reason = "saved state was rejected (" + std::to_string (stateBytes)
                       + " bytes)";
    if (! loadError.empty())
    {
        reason += ": ";
        reason.append (loadError.data(), loadError.size());
    }
    reason += "; slot left offline to preserve the saved state";
    return reason;
}

// The reason for a plug-in that runs without files its saved state uses. Empty
// when it has them all. A sample set can be hundreds of files, so only the
// first few are named.
inline std::string missingFilesReason (const std::vector<std::string>& files)
{
    static constexpr std::size_t kNamed = 4;
    std::string reason;
    for (std::size_t i = 0; i < files.size() && i < kNamed; ++i)
        reason += (i == 0 ? "" : ", ") + files[i];
    if (files.size() > kNamed)
        reason += " and " + std::to_string (files.size() - kNamed) + " more";
    return reason.empty() ? reason : reason + " not found";
}

// The missing files of a plug-in that has read its files again, without those it was
// missing before.
inline std::vector<std::string> newlyMissing (std::vector<std::string> missing, const std::vector<std::string>& before)
{
    missing.erase (std::remove_if (missing.begin(), missing.end(), [&before] (const std::string& file)
                   { return std::find (before.begin(), before.end(), file) != before.end(); }), missing.end());
    return missing;
}

// A reactivation failure is different from a failed session restore: an editor
// may still own native GUI handles into the existing instance. Silence it, but
// retain its identity until the UI can tear the editor down safely. A later
// successful reactivation can bring the same instance back online (notably
// after an offline bounce returns to the device sample rate).
template <typename QuarantineFn>
std::string enforceReactivationPolicy (bool succeeded,
                                       std::string_view error,
                                       QuarantineFn&& quarantine)
{
    if (succeeded)
        return {};

    std::forward<QuarantineFn> (quarantine)();
    std::string reason = "plug-in reactivation failed";
    if (! error.empty())
    {
        reason += ": ";
        reason.append (error.data(), error.size());
    }
    reason += "; slot left offline and instance retained for safe editor teardown";
    return reason;
}

// LV2 must re-instantiate at a new sample rate. A failure can therefore mean
// either that the replacement is alive but its carried state was rejected, or
// that there is no plug-in instance left at all. Only the first case is safe to
// retain for an attached editor; the second must invalidate the slot.
template <typename QuarantineFn, typename UnloadFn>
std::string enforceReactivationPolicy (bool succeeded,
                                       std::string_view error,
                                       bool hasLiveInstance,
                                       QuarantineFn&& quarantine,
                                       UnloadFn&& unload)
{
    if (succeeded)
        return {};

    if (hasLiveInstance)
        std::forward<QuarantineFn> (quarantine)();
    else
        std::forward<UnloadFn> (unload)();

    std::string reason = "plug-in reactivation failed";
    if (! error.empty())
    {
        reason += ": ";
        reason.append (error.data(), error.size());
    }
    reason += hasLiveInstance
        ? "; slot left offline and instance retained for safe editor teardown"
        : "; plug-in instance was lost and the slot was unloaded";
    return reason;
}
} // namespace duskstudio::hosting
