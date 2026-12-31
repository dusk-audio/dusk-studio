#pragma once

#include "GuiScenarioSupport.h"
#include "../../foundation/Fs.h"
#include "../../foundation/Json.h"
#include "../../session/SessionSerializer.h"

#include <filesystem>
#include <memory>
#include <optional>

namespace duskstudio::scenario::gui
{
// Reopening the snapshot resolves relative media paths against the scratch
// directory. Use that same directory when deciding which paths to make relative.
inline bool saveMasteringRestore (Session& session, const std::filesystem::path& restore)
{
    if (! restore.has_parent_path()) return false;
    const auto original = currentSessionDirectory (session);
    applySessionDirectory (session, restore.parent_path());
    const bool saved = SessionSerializer::save (session, restore);
    applySessionDirectory (session, original);
    return saved;
}

// Hand the mix to the session reader, then save the fixture through the same
// writer as a real session, including its handling of session-local media.
inline bool saveMasteringFixture (const std::filesystem::path& folder, const std::filesystem::path& mix,
                                  const std::optional<AudioRegion>& region = {})
{
    auto session = std::make_unique<Session>();
    applySessionDirectory (*session, folder);
    const auto file = folder / "session.json";
    if (! mix.empty())
    {
        auto seed = dusk::json::Json::parse (SessionSerializer::serializeUtf8 (*session), nullptr, false);
        if (! seed.is_object()) return false;
        seed["mastering"]["source_file"] = mix.u8string();
        if (! dusk::fs::writeStringToFile (file, seed.dump()) || ! SessionSerializer::load (*session, file)
            || session->masteringSourceMissingAfterLoad)
            return false;
    }
    session->uiStage.store ((int) AudioEngine::Stage::Mastering);
    if (region) session->track (0).regions = { *region };
    return SessionSerializer::save (*session, file);
}

// The player can be empty while the session still names a missing mix.
inline std::filesystem::path savedMasteringSource (const Session& session)
{
    const auto root = dusk::json::Json::parse (SessionSerializer::serializeUtf8 (session), nullptr, false);
    const auto name = dusk::json::getString (dusk::json::child (root, "mastering"), "source_file");
    if (name.empty()) return {};
    return currentSessionDirectory (session) / std::filesystem::u8path (name);
}
} // namespace duskstudio::scenario::gui
