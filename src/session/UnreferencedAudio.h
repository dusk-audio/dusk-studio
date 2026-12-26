#pragma once

#include <cstdint>
#include <filesystem>
#include <set>
#include <vector>

namespace duskstudio
{
class Session;
struct AudioRegion;

// What Clean out would delete: the .wav files sitting in the session's audio
// directory, and the freeze renders in its freeze folder, that nothing points
// at, including through a filesystem alias. That is no region, take, freeze
// render, loaded mastering source or held region of the session as it stands,
// and nothing in its saved session.json, its autosave or its backups. Other
// subdirectories are left alone.
struct UnreferencedAudio
{
    std::vector<std::filesystem::path> files;
    std::int64_t totalBytes = 0;
    // Files the session has let go of that a saved copy of it still plays.
    int savedCopiesFiles = 0;
    std::int64_t savedCopiesBytes = 0;
    // The directory could not be read (permissions, a broken mount). An empty
    // list then means "could not tell", not "nothing to clean", and the files
    // listed are only what was reached before the walk stopped.
    bool scanFailed = false;
    // A file the session uses could not be looked up, so any candidate might be
    // an alias of it; nothing is listed.
    bool referenceUnreadable = false;
    // The session.json, autosave, backup or backups folder that could not be
    // read, so there is no telling what it plays; nothing is listed.
    std::filesystem::path unreadableSavedCopy;
    // The audio directory or its freeze folder, when it is a link to another
    // folder. Other sessions may use what is there, so nothing is listed.
    std::filesystem::path linkedFolder;
};

// heldRegion is a region kept off the timeline, such as the region clipboard's.
UnreferencedAudio findUnreferencedAudio (const Session& session,
                                         const AudioRegion* heldRegion = nullptr);

// The audio files the session's tracks need: those of every region, take and
// freeze render, and what a reversed region was made from.
std::set<std::filesystem::path> trackAudioFiles (const Session& session);
} // namespace duskstudio
