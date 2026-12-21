#include "PanelCover.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace duskstudio::imgui
{
namespace
{
struct Entry
{
    std::uint64_t id;
    std::function<std::optional<float>()> dim;
    std::function<void()> dismissed;
};

std::vector<Entry>& covers()
{
    static std::vector<Entry> entries;
    return entries;
}

// Covers and panels count from one sequence, so the order they came up in says
// which lies over which.
std::uint64_t nextStamp = 1;

std::optional<float> dimOf (const Entry& entry)
{
    return entry.dim ? entry.dim() : std::nullopt;
}
} // namespace

PanelCover::PanelCover (std::function<std::optional<float>()> dim, std::function<void()> dismissed)
    : id (nextStamp++)
{
    covers().push_back ({ id, std::move (dim), std::move (dismissed) });
}

PanelCover::~PanelCover()
{
    auto& entries = covers();
    entries.erase (std::remove_if (entries.begin(), entries.end(),
                                   [this] (const Entry& entry) { return entry.id == id; }),
                   entries.end());
}

std::uint64_t PanelCover::stamp()
{
    return nextStamp++;
}

std::optional<float> PanelCover::over (std::uint64_t opened)
{
    std::optional<float> dim;
    for (const auto& entry : covers())
        if (opened < entry.id)
            if (const auto value = dimOf (entry))
                dim = std::max (dim.value_or (0.0f), std::clamp (*value, 0.0f, 1.0f));
    return dim;
}

void PanelCover::dismissOver (std::uint64_t opened)
{
    std::vector<std::uint64_t> up;
    for (const auto& entry : covers())
        if (opened < entry.id && dimOf (entry).has_value())
            up.push_back (entry.id);

    for (const auto coverId : up)
    {
        const auto& entries = covers();
        const auto found = std::find_if (entries.begin(), entries.end(),
                                         [coverId] (const Entry& entry) { return entry.id == coverId; });
        if (found == entries.end() || ! found->dismissed)
            continue;
        // A copy: the answer may take this cover down, and others with it.
        const auto dismissed = found->dismissed;
        dismissed();
    }
}
} // namespace duskstudio::imgui
