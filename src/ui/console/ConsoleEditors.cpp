#include "ConsoleEditors.h"

#include "../../session/SessionLayout.h"

#include <algorithm>
#include <utility>

namespace duskstudio::console
{
namespace
{
// The order Escape takes them in when more than one is up, which only an editor
// opened past the service can arrange: the master's, the buses', then each strip's.
const std::vector<EditorRef>& everyEditor()
{
    static const std::vector<EditorRef> editors = []
    {
        std::vector<EditorRef> all { { EditorKind::masterEq, 0 }, { EditorKind::masterTape, 0 },
                                     { EditorKind::masterComp, 0 } };
        for (int b = 0; b < SessionLayout::kNumBuses; ++b)
            all.push_back ({ EditorKind::busComp, b });
        for (int t = 0; t < SessionLayout::kNumTracks; ++t)
            for (const auto kind : { EditorKind::channelEq, EditorKind::channelUnit, EditorKind::channelComp,
                                     EditorKind::channelGate, EditorKind::channelSends, EditorKind::soundfont, EditorKind::channelInput,
                                     EditorKind::channelHardwareInsert, EditorKind::channelFreeze })
                all.push_back ({ kind, t });
        for (int t = 0; t < SessionLayout::kNumTracks; ++t)
            all.push_back ({ EditorKind::sfzLibrary, t });
        for (int b = 0; b < SessionLayout::kNumBuses; ++b)
            all.push_back ({ EditorKind::busEq, b });
        return all;
    }();
    return editors;
}
} // namespace

bool isChannelEditor (EditorKind kind) noexcept
{
    return kind == EditorKind::channelEq || kind == EditorKind::channelComp || kind == EditorKind::channelUnit
        || kind == EditorKind::soundfont || kind == EditorKind::sfzLibrary || kind == EditorKind::channelGate || kind == EditorKind::channelSends
        || isDialog (kind);
}

bool isDialog (EditorKind kind) noexcept
{
    return kind == EditorKind::channelInput || kind == EditorKind::channelHardwareInsert
        || kind == EditorKind::channelFreeze;
}

ConsoleEditors::ConsoleEditors (EditorBackend b) : backend (std::move (b)) {}

bool ConsoleEditors::modalOwns (EditorKind kind) const
{
    return kind == EditorKind::busEq && ! (backend.busEqNative && backend.busEqNative());
}

bool ConsoleEditors::escapeCloses (EditorKind kind) const
{
    return kind != EditorKind::sfzLibrary && kind != EditorKind::channelFreeze && ! modalOwns (kind);
}

bool ConsoleEditors::shown (EditorRef editor) const
{
    return backend.isOpen && backend.isOpen (editor);
}

void ConsoleEditors::forget (EditorRef editor)
{
    opened.erase (std::remove (opened.begin(), opened.end(), editor), opened.end());
}

bool ConsoleEditors::isOpen (EditorRef editor) const
{
    return shown (editor);
}

// The backend's open can run the shell's modal hook, which comes back into
// closeAll, so nothing here holds a position in `opened` across a backend call.
bool ConsoleEditors::open (EditorRef editor)
{
    if (! shown (editor))
    {
        for (const auto& other : everyEditor())
            if (other != editor && shown (other))
                close (other);
        if (! backend.open || ! backend.open (editor) || ! shown (editor))
            return false;
    }
    forget (editor);
    opened.push_back (editor);
    return true;
}

void ConsoleEditors::close (EditorRef editor)
{
    forget (editor);
    if (shown (editor) && backend.close)
        backend.close (editor);
}

bool ConsoleEditors::toggle (EditorRef editor)
{
    if (shown (editor))
    {
        close (editor);
        return false;
    }
    return open (editor);
}

std::optional<EditorRef> ConsoleEditors::top() const
{
    for (auto it = opened.rbegin(); it != opened.rend(); ++it)
        if (shown (*it)) return *it;
    for (const auto& editor : everyEditor())
        if (shown (editor)) return editor;
    return std::nullopt;
}

bool ConsoleEditors::closeTopEditor()
{
    std::optional<EditorRef> target;
    for (auto it = opened.rbegin(); it != opened.rend() && ! target; ++it)
        if (escapeCloses (it->kind) && shown (*it)) target = *it;
    for (auto it = everyEditor().begin(); it != everyEditor().end() && ! target; ++it)
        if (escapeCloses (it->kind) && shown (*it)) target = *it;
    if (! target) return false;
    forget (*target);
    if (backend.cancel) backend.cancel (*target);
    else if (backend.close) backend.close (*target);
    return true;
}

void ConsoleEditors::pressOutside (EditorRef editor)
{
    if (editor.kind != EditorKind::channelFreeze)
        close (editor);
}

void ConsoleEditors::closeAll()
{
    closeEvery (false);
}

void ConsoleEditors::closeForModal()
{
    closeEvery (true);
}

void ConsoleEditors::keepUnderList (std::optional<EditorRef> editor)
{
    listOwner = editor;
}

void ConsoleEditors::closeEvery (bool keepDialogs)
{
    const auto keeps = [this, keepDialogs] (EditorRef editor)
    { return keepDialogs && (isDialog (editor.kind) || editor == listOwner); };
    std::vector<EditorRef> kept;
    for (const auto& editor : opened)
        if (keeps (editor)) kept.push_back (editor);
    opened = std::move (kept);
    for (const auto& editor : everyEditor())
        if (! modalOwns (editor.kind) && ! keeps (editor) && shown (editor))
            close (editor);
}

void ConsoleEditors::closeForTrackMove (const TrackMovePlan& plan)
{
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        if (plan.oldToNew[(size_t) t] != t)
            closeTrack (t);
}

void ConsoleEditors::closeTrack (int track)
{
    for (const auto& editor : everyEditor())
        if (isChannelEditor (editor.kind) && editor.index == track)
            close (editor);
}
} // namespace duskstudio::console
