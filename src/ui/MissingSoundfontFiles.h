#pragma once

#include <functional>
#include <memory>
#include <optional>

namespace duskstudio
{
class AudioEngine;
class Session;

// A note whose soundfont file could not be loaded stops the render that plays it, and
// some soundfonts never came with every file they name. One that is offline as a whole
// stops nothing and leaves its track silent. Asks about the MIDI tracks a render would
// play, or the one a freeze would and those keying its compressor, and calls render at
// once when nothing is missing, or when the user goes on without it. For missing files
// that answer holds until the soundfont is loaded again. Message thread; does nothing
// more once `alive` is gone.
void askAboutMissingSoundfontFiles (AudioEngine& engine, const Session& session, std::optional<int> track,
                                    std::weak_ptr<char> alive, std::function<void()> render);
} // namespace duskstudio
