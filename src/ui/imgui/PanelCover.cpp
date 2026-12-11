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
    std::function<float()> dim;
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

float dimOf (const Entry& entry)
{
    return entry.dim ? std::clamp (entry.dim(), 0.0f, 1.0f) : 0.0f;
}
} // namespace

PanelCover::PanelCover (std::function<float()> dim, std::function<void()> dismissed)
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

float PanelCover::darkestOver (std::uint64_t opened)
{
    float dim = 0.0f;
    for (const auto& entry : covers())
        if (opened < entry.id)
            dim = std::max (dim, dimOf (entry));
    return dim;
}

void PanelCover::dismissOver (std::uint64_t opened)
{
    std::vector<std::uint64_t> up;
    for (const auto& entry : covers())
        if (opened < entry.id && dimOf (entry) > 0.0f)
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
