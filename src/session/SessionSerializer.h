#pragma once

#include <juce_core/juce_core.h>
#include "Session.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace duskstudio
{
enum class SessionLoadFailure
{
    None, FileUnavailable, InvalidJson, NewerVersion, MigrationFailed
};

struct SessionLoadError
{
    SessionLoadFailure failure = SessionLoadFailure::None;
    int fileVersion = 0;
    int supportedVersion = 0;
};

// Serialise / restore a Session to/from JSON on disk. Save uses an atomic
// write pattern (write to .tmp, move into place) so a crash mid-save never
// produces a partial session.json. Load is best-effort - missing fields fall
// back to the Session's defaults so older session files still open.
class SessionSerializer
{
public:
    enum class Vst3LoadPolicy { Preserve, MigrateLegacy };

    static bool save (const Session& session, const juce::File& target);
    static bool load (Session& session,       const juce::File& source, SessionLoadError* error = nullptr,
                      Vst3LoadPolicy vst3 = Vst3LoadPolicy::Preserve);
    static bool save (const Session& session, const std::filesystem::path& target);
    static bool load (Session& session,       const std::filesystem::path& source, SessionLoadError* error = nullptr,
                      Vst3LoadPolicy vst3 = Vst3LoadPolicy::Preserve);

    // Whether load() would refuse the file as one a newer Dusk Studio saved.
    static bool isFromNewerVersion (const std::filesystem::path& source);

    // Build the JSON snapshot without writing it. Lets the autosave path
    // hash the serialised state to skip redundant writes when nothing has
    // changed since the last manual save / autosave tick.
    static juce::String serialize (const Session& session);
    static std::string serializeUtf8 (const Session& session);

    // A new folder's write keeps its work private until publication.
    class SaveAsOutput
    {
        friend class SessionSerializer;
        std::filesystem::path path, writerDirectory, stage;
        std::optional<std::array<std::uint64_t, 3>> identity, stageIdentity;
        bool prepareStage (std::string& suffix);
        bool ownsStage() const;
        void clearStage() const;
        bool ownsPath() const;
        bool publish();
    };

    // Atomic write helper: tmp file + fsync + rename. Reused by save() and
    // the autosave path. Returns true on success.
    static bool writeAtomic (const juce::File& target, const juce::String& json,
                             SaveAsOutput* output = nullptr);

    // Notepad sidecar: <sessionDir>/notepad.md, written atomically like
    // session.json. Empty text with no existing file is a no-op so untouched
    // sessions never grow an empty sidecar; load returns "" when absent.
    static bool saveNotepad (const juce::File& sessionDir, const juce::String& text,
                             SaveAsOutput* output = nullptr);
    static juce::String loadNotepad (const juce::File& sessionDir);

    // Save As support: copy every session-owned audio file (regions, take
    // history, freeze WAVs, a session-local mastering source) into
    // newSessionDir and repoint the in-memory model, so the subsequent
    // serialize emits paths relative to the new directory. Without this a
    // Save As writes absolute paths into the old folder - deleting it loses
    // all audio. External mastering sources stay absolute (leave-external-
    // media); already-external region/take files are pulled in, which also
    // heals sessions whose refs point into another session's folder.
    //
    // Copies happen before any model mutation: on failure the model is
    // untouched, already-copied files are removed and ok=false. Missing
    // source files are skipped (ref kept as-is) and reported.
    enum class PluginStatePublication { Immediate, Deferred };

    struct ConsolidationResult
    {
        bool ok = true;
        std::string errorMessage;
        int filesCopied = 0;
        std::vector<juce::String> missingSources;

        std::vector<std::filesystem::path> pathsBefore;
        std::map<std::filesystem::path, std::array<std::uint64_t, 3>> copiedFiles;
        std::vector<std::filesystem::path> newDirectories;
        SaveAsOutput notepadFile, sessionFile;
        // The old folder's MIDI recovery files that were copied, each where it
        // was in the old folder and where its copy is. Its backups are not
        // among them.
        struct CopiedFile
        {
            std::filesystem::path source, copy;
        };
        std::vector<CopiedFile> copiedMidiFiles;

        const std::filesystem::path& pluginStateStagingRoot() const noexcept;

    private:
        std::filesystem::path destination;
        const std::filesystem::path& publicationRoot() const noexcept;
        struct PluginStateStage
        {
            struct PublishedPath
            {
                std::filesystem::path relative;
                std::array<std::uint64_t, 3> identity;
            };

            std::filesystem::path root;
            std::filesystem::path destination;
            std::filesystem::path ownedSourceState;
            std::vector<PublishedPath> publishedLeaves;
            std::vector<PublishedPath> createdDirectories;
            std::vector<std::array<std::string, 3>> lv2ModelBefore;
            bool reuseDirectories = false;

            ~PluginStateStage();
            void clear();
        };
        std::unique_ptr<PluginStateStage> pluginStateStage;
        friend class SessionSerializer;
    };
    // ownsOldFolder says the session is the old folder's own. Only then do the
    // old folder's state/, midi/ and backups/ trees go along: each file of
    // midi/ and backups/ is copied to the same place under the new folder
    // unless a file is already there, which is skipped. A session that never
    // owned that folder leaves all three behind. An explicit midiSourceFolder
    // carries only that owned sidecar's midi/ tree. journalSourceFolder carries
    // a separately owned live-journal tree, including on a first save in place.
    // Source trees are read before copying, since the destination can be in them.
    // Deferred leaves carried state in a private working folder on Save As.
    static ConsolidationResult consolidateInto (Session& session,
                                                const juce::File& newSessionDir,
                                                bool ownsOldFolder = true,
                                                const std::filesystem::path& midiSourceFolder = {},
                                                const std::filesystem::path& journalSourceFolder = {},
                                                PluginStatePublication statePublication = PluginStatePublication::Immediate);

    // Publish carried and newly captured state from the working folder. On
    // failure, revertConsolidation removes any files already published.
    static bool publishPluginState (ConsolidationResult& done);

    // For a Save As that fails after a successful consolidateInto: every
    // repointed path goes back to its old value, and the copies and save
    // outputs are removed along with any new directories they leave empty.
    static void revertConsolidation (Session& session, const ConsolidationResult& done);

    // For the first save of a session never saved or opened, once it has
    // succeeded, so its MIDI recovery files move with it rather than stay
    // behind: removes the source of each of copiedMidiFiles once its copy,
    // and each folder between the copy and the new session folder, has
    // reached the disk, keeping any source whose copy could not be synced;
    // then removes empty midi/takes, midi/tracks, midi/recording and midi/ folders, each
    // only when that leaves it an empty folder. Nothing else in the old folder
    // is touched.
    static void removeCopiedMidiSources (const ConsolidationResult& done,
                                         const std::filesystem::path& oldSessionDir);

private:
    static bool publishStateTree (ConsolidationResult& done);
    static void discardConsolidatedFiles (const ConsolidationResult& done);
};
} // namespace duskstudio
