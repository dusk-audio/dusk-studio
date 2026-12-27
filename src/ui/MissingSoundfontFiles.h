#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace duskstudio
{
class AudioEngine;
class Session;

// A note whose soundfont file could not be loaded stops the render that plays it, and
// some soundfonts never came with every file they name. One that is offline as a whole
// stops nothing and leaves its track silent. Asks about the MIDI tracks a render would
// play, or the one a freeze would and those keying its compressor, and returns true;
// false when there is nothing to ask. When the user goes on without them, `again` gets
// the tracks that may render without their whole soundfont, for the caller to pass as
// `agreed` and look again: what a render plays can change while a question is up. For
// missing files the answer holds until the soundfont is loaded again. Message thread;
// does nothing more once `alive` is gone.
bool askAboutMissingSoundfontFiles (AudioEngine& engine, const Session& session, std::optional<int> track,
                                    std::weak_ptr<char> alive, const std::vector<int>& agreed,
                                    std::function<void (std::vector<int> agreed)> again);
} // namespace duskstudio
