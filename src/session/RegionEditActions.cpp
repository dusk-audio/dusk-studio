#include "RegionEditActions.h"
#include "RegionJoin.h"
#include "TakeComp.h"
#include "TrackInsertReferences.h"
#include "ParamEditAction.h"
#include "../engine/AudioEngine.h"
#include "../engine/LegacyStateBase64.h"
#include "../engine/MidiBindingMigration.h"
#include "../engine/PlaybackEngine.h"
#include "../engine/Transport.h"
#include "../engine/builtin/BuiltinRegistry.h"
#include "../engine/hosting/NativeStateIdentity.h"
#include "../engine/audiofile/FileReader.h"
#include "../engine/audiofile/FileWriter.h"
#include "../foundation/Base64.h"
#include "../foundation/Fs.h"
#include "../foundation/PlanarBuffer.h"

#include <algorithm>
#include <array>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <utility>

namespace duskstudio
{
namespace
{
template <typename FileType>
std::filesystem::path audioPath (const FileType& file)
{
    return std::filesystem::u8path (file.getFullPathName().toStdString());
}

// Per thread, so a batch the message thread holds open never holds back an
// action another thread runs.
thread_local int           rebuildBatchDepth = 0;
thread_local bool          rebuildHeldBack   = false;
thread_local TrackSlotMask rebuildTracks {};

// Brings playback up to date after the regions or takes of `tracks` changed,
// heard at once whether stopped or rolling (AudioEngine::refreshPlayback).
// Inside a RegionRebuildBatch the tracks are collected and refreshed once.
void refreshPlayback (AudioEngine& engine, const TrackSlotMask& tracks)
{
    // Counted here, not by the rebuild: a batch, a render or a track being
    // recorded can hold the rebuild back.
    engine.getSession().noteRegionsEdited();
    if (rebuildBatchDepth > 0)
    {
        for (std::size_t t = 0; t < tracks.size(); ++t)
            rebuildTracks[t] = rebuildTracks[t] || tracks[t];
        rebuildHeldBack = true;
        return;
    }
    engine.refreshPlayback (tracks);
}

void refreshPlayback (AudioEngine& engine, int trackIdx)
{
    TrackSlotMask tracks {};
    if (trackIdx >= 0 && trackIdx < Session::kNumTracks)
        tracks[(std::size_t) trackIdx] = true;
    refreshPlayback (engine, tracks);
}

bool indexValid (Session& s, int trackIdx, int regionIdx)
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    auto& regs = s.track (trackIdx).regions;
    return regionIdx >= 0 && regionIdx < (int) regs.size();
}

// Frozen tracks are edit-locked: their audio/MIDI is baked into a rendered WAV,
// so any region edit would silently desync it. Region actions bail here (the
// gesture reverts, model unchanged) - unfreeze to edit.
bool frozenLocked (Session& s, int trackIdx)
{
    return trackIdx >= 0 && trackIdx < Session::kNumTracks
        && s.track (trackIdx).frozen.load (std::memory_order_relaxed);
}

// Left set, an audition of a take an undo removed would come back with the take
// on redo and play in place of the track's regions without being asked for.
void endAuditionOfMissingTake (Session& s)
{
    const auto& audition = s.takeAudition;
    if (audition.trackIdx >= 0 && audition.trackIdx < Session::kNumTracks
        && findTake (s.track (audition.trackIdx), audition.takeId) == nullptr)
        s.takeAudition = {};
}

bool holdsTake (const std::vector<AudioTake>& takes, TakeId id)
{
    return std::any_of (takes.begin(), takes.end(), [id] (const AudioTake& t) { return t.id == id; });
}

// Carries the change from `from` to `to` over onto `takes` and leaves alone any
// take neither list holds: a recording stopped with no undo step (a stage switch,
// a lost device) adds its take outside the history, and restoring a whole list
// would drop it and leave its file to Clean Out. A take coming back goes after
// the take it followed in `to`.
void applyTakeChange (std::vector<AudioTake>& takes, const std::vector<AudioTake>& from,
                      const std::vector<AudioTake>& to)
{
    takes.erase (std::remove_if (takes.begin(), takes.end(), [&from, &to] (const AudioTake& t)
                 {
                     return holdsTake (from, t.id) && ! holdsTake (to, t.id);
                 }),
                 takes.end());
    for (std::size_t i = 0; i < to.size(); ++i)
    {
        if (holdsTake (from, to[i].id) || holdsTake (takes, to[i].id)) continue;
        auto at = takes.begin();
        for (auto j = i; j-- > 0;)
        {
            const auto id = to[j].id;
            const auto previous = std::find_if (takes.begin(), takes.end(),
                                                [id] (const AudioTake& t) { return t.id == id; });
            if (previous != takes.end())
            {
                at = previous + 1;
                break;
            }
        }
        takes.insert (at, to[i]);
    }
}

// Join helpers. The selection is timeline-sorted (lead = earliest start), so
// the lead is not necessarily the lowest numeric index, and every erase below
// it shifts it down one slot. The bounds check is separate so the slow path
// can validate BEFORE rendering its WAV - failing afterwards would orphan it.
bool joinSelectionInBounds (const std::vector<AudioRegion>& regs,
                            const std::vector<int>& sortedDesc)
{
    return ! sortedDesc.empty()
        && sortedDesc.front() < (int) regs.size()
        && sortedDesc.back() >= 0;
}

// Erases every selected region except the lead and returns the lead's
// post-erase slot; -1 (with regs untouched) when the selection is invalid.
int eraseJoinedAndGetMergedSlot (std::vector<AudioRegion>& regs,
                                 const std::vector<int>& indices,
                                 const std::vector<int>& sortedDesc)
{
    if (indices.empty() || ! joinSelectionInBounds (regs, sortedDesc))
        return -1;
    const int leadIdx = indices.front();
    int mergedIdx = leadIdx;
    for (int idx : sortedDesc)
        if (idx != leadIdx)
        {
            regs.erase (regs.begin() + idx);
            if (idx < leadIdx)
                --mergedIdx;
        }
    return mergedIdx;
}
} // namespace

// RegionRebuildBatch

RegionRebuildBatch::RegionRebuildBatch (AudioEngine& e) noexcept
    : engine (e)
{
    ++rebuildBatchDepth;
}

RegionRebuildBatch::~RegionRebuildBatch()
{
    if (--rebuildBatchDepth > 0 || ! std::exchange (rebuildHeldBack, false)) return;
    refreshPlayback (engine, std::exchange (rebuildTracks, TrackSlotMask {}));
}

bool undoTransaction (AudioEngine& engine)
{
    engine.serviceMidiRecording();
    if (trackMoveUndoRefusal (engine, false).kind != TrackMoveRefusal::Kind::None) return false;
    const RegionRebuildBatch batch (engine);
    return engine.getUndoManager().undo();
}

bool redoTransaction (AudioEngine& engine)
{
    if (trackMoveUndoRefusal (engine, true).kind != TrackMoveRefusal::Kind::None) return false;
    const RegionRebuildBatch batch (engine);
    return engine.getUndoManager().redo();
}

// Track moves

namespace
{
bool anyPassOpen (const Track& track)
{
    for (const auto& lane : track.automationLanes)
        if (lane.passOpen.load (std::memory_order_acquire))
            return true;
    return false;
}

// The move a commit put on an engine's undo stack. The commit clears the
// history first, so an engine has at most one, and the entry lives exactly as
// long as the action holding it.
struct LiveTrackMove
{
    TrackMovePlan plan;
    const dusk::UndoableAction* action = nullptr;
    // By slot before the move: the inputs it pinned, which follow again on undo.
    TrackSlotMask pinnedInputs {};
    bool moved = false;
};

std::map<const AudioEngine*, std::weak_ptr<LiveTrackMove>>& liveTrackMoves()
{
    static std::map<const AudioEngine*, std::weak_ptr<LiveTrackMove>> moves;
    return moves;
}
} // namespace

TrackMoveRefusal trackMoveRefusalFor (const Session& session, AudioEngine& engine,
                                      const TrackMovePlan& plan)
{
    for (int from = 0; from < Session::kNumTracks; ++from)
        if (plan.oldToNew[(size_t) from] != from
            && session.track (from).frozen.load (std::memory_order_relaxed))
            return { TrackMoveRefusal::Kind::Frozen, from };
    if (! engine.canMoveTracks())
        return { TrackMoveRefusal::Kind::Playing, -1 };
    for (int from = 0; from < Session::kNumTracks; ++from)
        if (plan.oldToNew[(size_t) from] != from && anyPassOpen (session.track (from)))
            return { TrackMoveRefusal::Kind::Playing, -1 };
    for (int from = 0; from < Session::kNumTracks; ++from)
    {
        const int to = plan.oldToNew[(size_t) from];
        if (to != from && (engine.getStrip (from).getPluginSlot().isAsyncLoadPending()
                           || trackMoveNeedsBindingMigration (engine, from, from, to)))
            return { TrackMoveRefusal::Kind::Loading, -1 };
    }
    return {};
}

std::string trackMoveRefusalMessage (const TrackMoveRefusal& refusal, TrackMoveStep step)
{
    const char* retry = step == TrackMoveStep::Undo ? "undo the move again"
                      : step == TrackMoveStep::Redo ? "redo the move again"
                                                    : "move the tracks again";
    switch (refusal.kind)
    {
        case TrackMoveRefusal::Kind::Playing:
            return std::string ("Stop playback, then ") + retry + ".";
        case TrackMoveRefusal::Kind::Frozen:
            return "Unfreeze track " + std::to_string (refusal.frozenTrack + 1) + ", then " + retry
                 + ". A frozen track can't be moved or shifted.";
        case TrackMoveRefusal::Kind::Loading:
            return std::string ("Wait for the plug-in to finish loading, then ") + retry + ".";
        case TrackMoveRefusal::Kind::None:
            break;
    }
    return {};
}

bool commitTrackMove (AudioEngine& engine, const TrackMovePlan& requested)
{
    auto& session = engine.getSession();
    const auto plan = trackMoveFromNewToOld (requested.newToOld);
    if (! plan || plan->isIdentity()
        || trackMoveRefusalFor (session, engine, *plan).kind != TrackMoveRefusal::Kind::None)
        return false;

    auto live = std::make_shared<LiveTrackMove>();
    live->plan = *plan;
    for (int from = 0; from < Session::kNumTracks; ++from)
        live->pinnedInputs[(size_t) from] = plan->oldToNew[(size_t) from] != from
            && session.track (from).inputSource.load (std::memory_order_relaxed) == kInputFollowsTrack;

    // live->moved says which way round the tracks are, so a perform or undo the
    // engine refuses leaves it as it was instead of running the other half twice.
    auto& um = engine.getUndoManager();
    um.clearUndoHistory();
    um.beginNewTransaction (kMoveTracksTransaction);
    auto* action = new ParamEditAction (
        [&engine, live]
        {
            if (! live->moved) live->moved = engine.moveTracks (live->plan);
        },
        [&engine, live]
        {
            if (live->moved && engine.moveTracks (invertTrackMove (live->plan), live->pinnedInputs))
                live->moved = false;
        });
    live->action = action;
    um.perform (action);
    um.beginNewTransaction();
    if (! live->moved)
    {
        um.clearUndoHistory();
        return false;
    }

    auto& moves = liveTrackMoves();
    for (auto it = moves.begin(); it != moves.end();)
        it = it->second.expired() ? moves.erase (it) : std::next (it);
    moves[&engine] = live;
    return true;
}

TrackMoveRefusal trackMoveUndoRefusal (AudioEngine& engine, bool redo)
{
    const auto actions = engine.getUndoManager().actionsForReplay (redo);
    if (actions.empty()) return {};
    const auto& moves = liveTrackMoves();
    const auto it = moves.find (&engine);
    const auto live = it != moves.end() ? it->second.lock() : nullptr;
    if (live == nullptr || std::find (actions.begin(), actions.end(), live->action) == actions.end())
        return {};
    return trackMoveRefusalFor (engine.getSession(), engine,
                                redo ? live->plan : invertTrackMove (live->plan));
}

struct TransactionPreflight
{
    static bool allows (AudioEngine& engine, Session& session, const dusk::UndoableAction& action, bool redo,
                         const std::array<int, Session::kNumTracks>& slots)
    {
        const auto unlocked = [&session, &slots] (int track)
        {
            return track >= 0 && track < Session::kNumTracks
                && ! frozenLocked (session, slots[(std::size_t) track]);
        };
        if (const auto* edit = dynamic_cast<const RegionEditAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const SplitRegionAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const PasteRegionAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const CreateMidiRegionAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const MidiRegionEditAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const DeleteRegionAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const PromoteTakeRangeAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const DeleteTakeAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const RenameTakeAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const JoinRegionsAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const ReverseRegionAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const MarkPrintedAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const DeleteMidiRegionAction*> (&action)) return unlocked (edit->trackIdx);
        if (const auto* edit = dynamic_cast<const CloneTrackAction*> (&action))
            return ! engine.getTransport().isRecording()
                && unlocked (edit->dstIdx) && (! redo || unlocked (edit->srcIdx))
                && ! engine.getStrip (slots[(std::size_t) edit->dstIdx]).getPluginSlot().isAsyncLoadPending()
                && edit->keepFilesForReplay (redo, slots[(std::size_t) edit->dstIdx]);
        if (const auto* edit = dynamic_cast<const MidiMergePassAction*> (&action))
            return std::all_of (edit->diffs.begin(), edit->diffs.end(),
                                [&unlocked] (const auto& diff) { return unlocked (diff.trackIndex); });
        if (const auto* edit = dynamic_cast<const RecordCommitAction*> (&action))
            return std::all_of (edit->diffs.begin(), edit->diffs.end(),
                                [&unlocked] (const auto& diff) { return unlocked (diff.trackIndex); });
        return true;
    }
};

bool canReplayTransaction (AudioEngine& engine, const dusk::UndoableAction* const* actions,
                            std::size_t count, bool redo)
{
    auto& session = engine.getSession();
    std::array<int, Session::kNumTracks> slots {};
    for (int track = 0; track < Session::kNumTracks; ++track)
        slots[(std::size_t) track] = track;
    const auto& moves = liveTrackMoves();
    const auto found = moves.find (&engine);
    const auto move = found != moves.end() ? found->second.lock() : nullptr;
    for (std::size_t step = 0; step < count; ++step)
    {
        const auto* action = actions[redo ? step : count - 1 - step];
        if (action == nullptr) return false;
        if (move != nullptr && action == move->action)
        {
            const auto plan = redo ? move->plan : invertTrackMove (move->plan);
            if (! engine.canMoveTracks()) return false;
            for (int from = 0; from < Session::kNumTracks; ++from)
            {
                const int to = plan.oldToNew[(std::size_t) from];
                if (to == from) continue;
                const auto original = slots[(std::size_t) from];
                if (frozenLocked (session, original) || anyPassOpen (session.track (original))
                    || engine.getStrip (original).getPluginSlot().isAsyncLoadPending()
                    || trackMoveNeedsBindingMigration (engine, original, from, to))
                    return false;
            }
            const auto beforeMove = slots;
            for (int to = 0; to < Session::kNumTracks; ++to)
                slots[(std::size_t) to] = beforeMove[(std::size_t) plan.newToOld[(std::size_t) to]];
        }
        else if (! TransactionPreflight::allows (engine, session, *action, redo, slots))
            return false;
    }
    return true;
}

// RegionEditAction

RegionEditAction::RegionEditAction (Session& s, AudioEngine& e,
                                      int t, int idx,
                                      const AudioRegion& b, const AudioRegion& a)
    : session (s), engine (e), trackIdx (t), regionIdx (idx),
      beforeState (b), afterState (a)
{}

bool RegionEditAction::perform()
{
    if (! indexValid (session, trackIdx, regionIdx)) return false;
    if (frozenLocked (session, trackIdx)) return false;
    session.track (trackIdx).regions[(size_t) regionIdx] = afterState;
    refreshPlayback (engine, trackIdx);
    return true;
}

bool RegionEditAction::undo()
{
    if (! indexValid (session, trackIdx, regionIdx)) return false;
    if (frozenLocked (session, trackIdx)) return false;
    session.track (trackIdx).regions[(size_t) regionIdx] = beforeState;
    refreshPlayback (engine, trackIdx);
    return true;
}

// MidiRegionEditAction

MidiRegionEditAction::MidiRegionEditAction (Session& s, AudioEngine& e,
                                                int t, int idx,
                                                const MidiRegion& b, const MidiRegion& a)
    : MidiRegionEditAction (s, e, t, std::vector<Change> { { idx, b, a } })
{}

MidiRegionEditAction::MidiRegionEditAction (Session& s, AudioEngine& e,
                                                int t, std::vector<Change> c)
    : session (s), engine (e), trackIdx (t), changes (std::move (c))
{}

bool MidiRegionEditAction::perform() { return apply (true); }
bool MidiRegionEditAction::undo()    { return apply (false); }

// A region's notes and controllers reach the audio thread only through a
// publish, so this swap-publishes like Create/RecordCommit.
bool MidiRegionEditAction::apply (bool forward)
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks || changes.empty()) return false;
    if (frozenLocked (session, trackIdx)) return false;
    // Bail before mutate(): an invalid index must not publish an identical
    // timeline.
    const int count = (int) session.track (trackIdx).midiRegions.current().size();
    for (const auto& c : changes)
        if (c.regionIdx < 0 || c.regionIdx >= count) return false;
    session.track (trackIdx).midiRegions.mutate (
        [this, forward] (std::vector<MidiRegion>& mregs)
        {
            if (forward)
                for (const auto& c : changes) mregs[(size_t) c.regionIdx] = c.after;
            else
                for (auto c = changes.rbegin(); c != changes.rend(); ++c) mregs[(size_t) c->regionIdx] = c->before;
        });
    refreshPlayback (engine, trackIdx);
    return true;
}

// SplitRegionAction

SplitRegionAction::SplitRegionAction (Session& s, AudioEngine& e,
                                        int t, int idx, std::int64_t atSample)
    : session (s), engine (e), trackIdx (t), regionIdx (idx), splitAt (atSample)
{}

bool SplitRegionAction::perform()
{
    if (! indexValid (session, trackIdx, regionIdx)) return false;
    if (frozenLocked (session, trackIdx)) return false;
    auto& regs = session.track (trackIdx).regions;
    auto& orig = regs[(size_t) regionIdx];

    if (splitAt <= orig.timelineStart
        || splitAt >= orig.timelineStart + orig.lengthInSamples)
        return false;

    originalState = orig;

    AudioRegion right = orig;
    const auto leftLen = splitAt - orig.timelineStart;
    right.timelineStart   = splitAt;
    right.sourceOffset    = orig.sourceOffset + leftLen;
    right.lengthInSamples = orig.lengthInSamples - leftLen;

    orig.lengthInSamples  = leftLen;

    // Clamp fades against the new half-lengths so the original's existing
    // fadeIn / fadeOut don't exceed their half's length. Split itself does
    // NOT introduce auto-fades - the boundary is a hard cut by default.
    // Crossfades only happen when regions are dragged to actually overlap;
    // PlaybackEngine's implicit-overlap detection handles that case.
    orig.fadeInSamples   = std::clamp<std::int64_t> (orig.fadeInSamples, 0, orig.lengthInSamples);
    orig.fadeOutSamples  = std::clamp<std::int64_t> (orig.fadeOutSamples, 0, orig.lengthInSamples - orig.fadeInSamples);
    right.fadeInSamples  = std::clamp<std::int64_t> (right.fadeInSamples, 0, right.lengthInSamples);
    right.fadeOutSamples = std::clamp<std::int64_t> (right.fadeOutSamples, 0, right.lengthInSamples - right.fadeInSamples);

    regs.insert (regs.begin() + regionIdx + 1, right);

    refreshPlayback (engine, trackIdx);
    return true;
}

bool SplitRegionAction::undo()
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    auto& regs = session.track (trackIdx).regions;

    // Remove the right half (idx+1) and restore the left to its full extent.
    // Guard both ends: a negative regionIdx would erase/index out of range,
    // and the upper bound ensures the right half exists. After this,
    // regionIdx is in [0, size-2], so the post-erase access stays in range.
    if (regionIdx < 0 || regionIdx + 1 >= (int) regs.size()) return false;
    regs.erase (regs.begin() + regionIdx + 1);
    regs[(size_t) regionIdx] = originalState;

    refreshPlayback (engine, trackIdx);
    return true;
}

// PasteRegionAction

PasteRegionAction::PasteRegionAction (Session& s, AudioEngine& e,
                                        int t, const AudioRegion& r)
    : session (s), engine (e), trackIdx (t), regionToInsert (r)
{}

bool PasteRegionAction::perform()
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    auto& track = session.track (trackIdx);
    auto& regs = track.regions;
    insertedAt = (int) regs.size();
    regs.push_back (regionToInsert);
    regs.back().timelineStart = std::max<std::int64_t> (0, regs.back().timelineStart);
    if (const auto* take = findTake (track, regionToInsert.takeId);
        take == nullptr || take->file != regionToInsert.file)
        regs.back().takeId = 0;
    refreshPlayback (engine, trackIdx);
    return true;
}

bool PasteRegionAction::undo()
{
    if (insertedAt < 0) return false;
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    auto& regs = session.track (trackIdx).regions;
    if (insertedAt >= (int) regs.size()) return false;
    regs.erase (regs.begin() + insertedAt);
    refreshPlayback (engine, trackIdx);
    return true;
}

// CreateMidiRegionAction

CreateMidiRegionAction::CreateMidiRegionAction (Session& s,
                                                  int t,
                                                  std::int64_t startSamples,
                                                  std::int64_t lenSamples,
                                                  std::int64_t lenTicks)
    : session (s), trackIdx (t)
{
    region.timelineStart   = startSamples;
    region.lengthInSamples = lenSamples;
    region.lengthInTicks   = lenTicks;
    region.recordedAtBPM   = (double) session.tempoBpm.load (std::memory_order_relaxed);
}

CreateMidiRegionAction::CreateMidiRegionAction (Session& s, int t, MidiRegion r)
    : session (s), trackIdx (t), region (std::move (r))
{}

bool CreateMidiRegionAction::perform()
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;

    int idx = -1;
    session.track (trackIdx).midiRegions.mutate (
        [this, &idx] (std::vector<MidiRegion>& mregs)
        {
            mregs.push_back (region);
            idx = (int) mregs.size() - 1;
        });
    insertedAt = idx;
    return idx >= 0;
}

bool CreateMidiRegionAction::undo()
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    if (insertedAt < 0) return false;

    bool removed = false;
    const int target = insertedAt;
    session.track (trackIdx).midiRegions.mutate (
        [target, &removed] (std::vector<MidiRegion>& mregs)
        {
            if (target >= 0 && target < (int) mregs.size())
            {
                mregs.erase (mregs.begin() + target);
                removed = true;
            }
        });
    return removed;
}

// DeleteRegionAction

DeleteRegionAction::DeleteRegionAction (Session& s, AudioEngine& e,
                                          int t, int idx)
    : session (s), engine (e), trackIdx (t), regionIdx (idx)
{}

bool DeleteRegionAction::perform()
{
    if (! indexValid (session, trackIdx, regionIdx)) return false;
    if (frozenLocked (session, trackIdx)) return false;
    auto& regs = session.track (trackIdx).regions;
    removed = regs[(size_t) regionIdx];
    haveRemoved = true;
    regs.erase (regs.begin() + regionIdx);
    refreshPlayback (engine, trackIdx);
    return true;
}

bool DeleteRegionAction::undo()
{
    if (! haveRemoved) return false;
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    auto& regs = session.track (trackIdx).regions;

    const int insertAt = std::min (regionIdx, (int) regs.size());
    regs.insert (regs.begin() + insertAt, removed);
    refreshPlayback (engine, trackIdx);
    return true;
}

// PromoteTakeRangeAction

PromoteTakeRangeAction::PromoteTakeRangeAction (Session& s, AudioEngine& e, int t,
                                                TakeId id, std::int64_t from, std::int64_t to)
    : session (s), engine (e), trackIdx (t), takeId (id), start (from), end (to)
{}

bool PromoteTakeRangeAction::perform()
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    auto& track = session.track (trackIdx);
    if (! firstPerformDone)
    {
        const auto* take = findTake (track, takeId);
        const auto placed = take != nullptr ? regionFromTake (*take, start, end) : std::nullopt;
        if (! placed) return false;
        const std::int64_t from = placed->timelineStart;
        const std::int64_t to   = from + placed->lengthInSamples;
        if (std::any_of (track.regions.begin(), track.regions.end(),
                         [from, to] (const AudioRegion& r)
                         {
                             return r.locked && r.timelineStart < to
                                 && r.timelineStart + r.lengthInSamples > from;
                         }))
            return false;
        beforeRegions = track.regions;
        beforeTakes = track.takes;
        promoteTakeRange (session, track, *take, start, end);
        afterRegions = track.regions;
        afterTakes = track.takes;
        firstPerformDone = true;
    }
    else
    {
        track.regions = afterRegions;
        applyTakeChange (track.takes, beforeTakes, afterTakes);
    }
    refreshPlayback (engine, trackIdx);
    return true;
}

bool PromoteTakeRangeAction::undo()
{
    if (! firstPerformDone) return false;
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    session.track (trackIdx).regions = beforeRegions;
    applyTakeChange (session.track (trackIdx).takes, afterTakes, beforeTakes);
    endAuditionOfMissingTake (session);
    refreshPlayback (engine, trackIdx);
    return true;
}

// DeleteTakeAction

DeleteTakeAction::DeleteTakeAction (Session& s, AudioEngine& e, int t, TakeId id)
    : session (s), engine (e), trackIdx (t), takeId (id)
{}

bool DeleteTakeAction::perform()
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    auto& track = session.track (trackIdx);
    auto& takes = track.takes;
    const auto it = std::find_if (takes.begin(), takes.end(),
                                  [this] (const AudioTake& take) { return take.id == takeId; });
    if (takeId == 0 || it == takes.end()) return false;

    if (! firstPerformDone)
    {
        const auto cutFromIt = [this] (const AudioRegion& r) { return r.takeId == takeId; };
        if (std::any_of (track.regions.begin(), track.regions.end(),
                         [&cutFromIt] (const AudioRegion& r) { return r.locked && cutFromIt (r); }))
            return false;
        beforeTakes = takes;
        beforeRegions = track.regions;
        afterRegions = beforeRegions;
        afterRegions.erase (std::remove_if (afterRegions.begin(), afterRegions.end(), cutFromIt),
                            afterRegions.end());
        firstPerformDone = true;
    }
    takes.erase (it);
    track.regions = afterRegions;
    // Left set, the audition would come back with the take on undo and play
    // in place of the track's regions without being asked for again.
    if (session.takeAudition.trackIdx == trackIdx && session.takeAudition.takeId == takeId)
        session.takeAudition = {};
    refreshPlayback (engine, trackIdx);
    return true;
}

bool DeleteTakeAction::undo()
{
    if (! firstPerformDone) return false;
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    auto& track = session.track (trackIdx);
    if (findTake (track, takeId) != nullptr) return false;
    auto afterTakes = beforeTakes;
    afterTakes.erase (std::remove_if (afterTakes.begin(), afterTakes.end(),
                                      [this] (const AudioTake& take) { return take.id == takeId; }),
                      afterTakes.end());
    applyTakeChange (track.takes, afterTakes, beforeTakes);
    track.regions = beforeRegions;
    refreshPlayback (engine, trackIdx);
    return true;
}

// RenameTakeAction

RenameTakeAction::RenameTakeAction (Session& s, int t, TakeId id, std::string name)
    : session (s), trackIdx (t), takeId (id), newName (std::move (name))
{}

// A name plays no part in playback, so neither direction rebuilds readers.
bool RenameTakeAction::apply (const std::string& name)
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    auto& takes = session.track (trackIdx).takes;
    const auto it = std::find_if (takes.begin(), takes.end(),
                                  [this] (const AudioTake& take) { return take.id == takeId; });
    if (takeId == 0 || it == takes.end()) return false;
    if (! firstPerformDone)
    {
        oldName = it->name;
        firstPerformDone = true;
    }
    it->name = name;
    return true;
}

bool RenameTakeAction::perform() { return apply (newName); }

bool RenameTakeAction::undo()
{
    return firstPerformDone && apply (oldName);
}

// DeleteMidiRegionAction

DeleteMidiRegionAction::DeleteMidiRegionAction (Session& s, AudioEngine& e,
                                                    int t, int idx)
    : DeleteMidiRegionAction (s, e, t, std::vector<int> { idx })
{}

DeleteMidiRegionAction::DeleteMidiRegionAction (Session& s, AudioEngine& e,
                                                    int t, std::vector<int> idx)
    : session (s), engine (e), trackIdx (t), indices (std::move (idx))
{
    std::sort (indices.begin(), indices.end(), std::greater<int>());
    indices.erase (std::unique (indices.begin(), indices.end()), indices.end());
}

bool DeleteMidiRegionAction::perform()
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks || indices.empty()) return false;
    if (frozenLocked (session, trackIdx)) return false;
    const auto& mregsNow = session.track (trackIdx).midiRegions.current();
    if (indices.back() < 0 || indices.front() >= (int) mregsNow.size()) return false;
    removed.clear();
    for (const int idx : indices)
        removed.push_back (mregsNow[(size_t) idx]);
    haveRemoved = true;
    // Highest index first, so each erase leaves the ones still to come in place.
    session.track (trackIdx).midiRegions.mutate (
        [this] (std::vector<MidiRegion>& mregs)
        {
            for (const int idx : indices)
                mregs.erase (mregs.begin() + idx);
        });
    refreshPlayback (engine, trackIdx);
    return true;
}

bool DeleteMidiRegionAction::undo()
{
    if (! haveRemoved) return false;
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    // Lowest index first, so each region goes back to the slot it came from.
    session.track (trackIdx).midiRegions.mutate (
        [this] (std::vector<MidiRegion>& mregs)
        {
            for (size_t i = indices.size(); i-- > 0;)
            {
                const int insertAt = std::min (indices[i], (int) mregs.size());
                mregs.insert (mregs.begin() + insertAt, removed[i]);
            }
        });
    refreshPlayback (engine, trackIdx);
    return true;
}

// CloneTrackAction

namespace
{
// A plug-in's state, and the text the session is to hold for it. One the session
// carries for a plug-in that is offline keeps its text as it is, and when that does
// not decode the plug-in stays offline: at its defaults, the next save would write
// those over the only copy.
struct CloneState
{
    std::vector<uint8_t> bytes;
    std::string text;
    bool unreadable = false;

    static CloneState live (std::vector<uint8_t> state)
    {
        CloneState s;
        s.text = state.empty() ? std::string() : dusk::base64::encode (state.data(), state.size());
        s.bytes = std::move (state);
        return s;
    }

    static CloneState carried (std::string saved)
    {
        CloneState s;
        auto decoded = decodeStoredStateBase64 (saved);
        s.bytes = std::move (decoded.bytes);
        s.unreadable = decoded.unreadable;
        s.text = std::move (saved);
        return s;
    }
};

// What to copy from a loaded plug-in that gave no state: the one the session
// carries, when that is this plug-in's.
CloneState carriedForLive (const hosting::NativeStateIdentity& saved, const hosting::NativeStateIdentity& loaded,
                           const std::string& text)
{
    auto bytes = decodeStoredStateBase64 (text).bytes;
    hosting::retainStateForLiveIdentity (saved, loaded, bytes);
    return CloneState::live (std::move (bytes));
}

// A bundle-path native insert (CLAP / LV2 / VST3): identity plus the opaque
// state blob. Empty path means "no plugin on this rung". Like the Audio Unit
// pair below, the persisted reference is kept when the plugin is offline so
// clone/undo doesn't discard something a later launch can reconnect.
struct CloneNativeSnapshot
{
    std::string path;
    std::string pluginId;
    CloneState state;
};

enum class CloneNativeKind { None, Clap, Lv2, Vst3 };
} // namespace

// POD snapshot of every per-track field the clone should duplicate.
// Atomics are loaded into plain values; vectors are copied by value.
// Plugin state is captured as one descriptor/legacy-fallback/state unit.
struct CloneTrackAction::Impl
{
    std::string name;
    std::uint32_t colour = 0;
    int mode = 0;

    // ChannelStripParams.
    float faderDb = 0.0f, pan = 0.0f;
    bool  mute = false, solo = false;
    int   faderGroupId = 0;
    std::array<bool, ChannelStripParams::kNumBuses> busAssign {};
    bool auxSendsBypassed = false;
    std::array<float, ChannelStripParams::kNumAuxSends> auxSendDb {};
    std::array<bool,  ChannelStripParams::kNumAuxSends> auxSendPreFader {};

    StripSettings settings;
    std::optional<StripSettings> settingsAside;
    bool recordingSettingsOnStrip = false;
    bool takesAroundStrip = false;

    // Recording surface.
    bool  recordArmed = false;
    bool  inputMonitor = false;
    bool  printEffects = false;
    int   inputSource = -2, inputSourceR = -2;
    int   midiInputIndex = -1, midiChannel = 0;
    std::string midiInputIdentifier;
    int   midiOutputIndex = -1;
    std::string midiOutputIdentifier;

    // Held on the engine's strip, not the Track: a track can carry a plugin
    // and a hardware insert's settings at once, and the mode picks which runs.
    int   insertMode = ChannelStrip::kInsertPlugin;
    HardwareInsertParams::Selection selection = HardwareInsertParams::Selection::Automatic;
    bool  hardwareInsertEnabled = false;
    HardwareInsertRouting hardwareInsertRouting;
    float hardwareInsertOutputGainDb = 0.0f;
    float hardwareInsertInputGainDb = 0.0f;
    float hardwareInsertDryWet = 1.0f;

    int automationMode = 0;
    std::array<std::vector<AutomationPoint>, kNumAutomationParams> automationLanes;

    // Plugin slot - descriptor, raw legacy fallback, and state captured live.
    ClonePluginSnapshot plugin;

    // A session can carry an offline soundfont even on a build without the sampler.
    std::string          multisamplePath;
    CloneState           multisampleState;
    std::optional<sfz::ManagedSfzLocator> multisampleLocator;

    CloneNativeSnapshot clap;
#if DUSKSTUDIO_HAS_NATIVE_LV2
    CloneNativeSnapshot lv2;
    std::filesystem::path lv2Files;   // the state's own copy of the files it names
#endif
    CloneNativeSnapshot vst3;
    CloneNativeKind nativeKind = CloneNativeKind::None;

    // Native Audio Unit identity and property-list state. Keep the persisted
    // pair when the component is offline so clone/undo does not discard a
    // missing unit that can be restored on a later machine.
    std::string          auIdentifier;
    CloneState           auState;

    // Built-in unit id and parameter state. Same offline-preserving contract as
    // the Audio Unit pair above.
    std::string          builtinUnitId;
    CloneState           builtinState;

    // Region / MIDI region content.
    std::vector<AudioRegion> regions;
    std::vector<MidiRegion>  midiRegions;
    std::vector<AudioTake>   takes;

    // Even a plug-in still running on the source may no longer be installed.
    // Keep its files in the session for a save while it is offline.
    bool keepFiles (AudioEngine& engine, int destination) const
    {
#if DUSKSTUDIO_HAS_NATIVE_LV2
        return nativeKind != CloneNativeKind::Lv2
            || duskstudio::lv2::Lv2Instance::keepStateFiles (lv2Files, engine.lv2TrackStateDirectory (destination));
#else
        (void) engine;
        (void) destination;
        return true;
#endif
    }
};

namespace
{
// A plug-in that stays offline leaves nothing else playing in its place.
void unloadInserts (ChannelStrip& strip)
{
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    strip.unloadNativeClap();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    strip.unloadNativeLv2();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    strip.unloadNativeVst3();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    strip.unloadNativeAu();
#endif
    strip.unloadBuiltin();
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP || DUSKSTUDIO_HAS_NATIVE_LV2 \
    || DUSKSTUDIO_HAS_NATIVE_VST3 || DUSKSTUDIO_HAS_NATIVE_AU
// As a save does it: a change still queued for the plug-in goes in first, with
// the audio thread held off.
template <typename Slot>
bool captureLiveState (AudioEngine& engine, Slot& slot, std::vector<uint8_t>& state)
{
    engine.suspendProcessing();
    const bool captured = slot.flushPendingWrites() && slot.saveState (state);
    engine.resumeProcessing();
    return captured;
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_CLAP || DUSKSTUDIO_HAS_NATIVE_LV2 \
    || DUSKSTUDIO_HAS_NATIVE_VST3
template <typename Slot>
bool captureNativeSlot (AudioEngine& engine, const char* format, Slot& slot,
                        const std::string& carriedPath, const std::string& carriedPluginId,
                        const std::string& carriedState, CloneNativeSnapshot& out)
{
    out.path = slot.getPath();
    out.pluginId = slot.getPluginId();
    std::vector<uint8_t> state;
    if (! captureLiveState (engine, slot, state)) return false;
    out.state = ! state.empty() ? CloneState::live (std::move (state))
        : carriedForLive ({ format, carriedPath, carriedPluginId }, { format, out.path, out.pluginId }, carriedState);
    return true;
}

// Replay the single native rung selected by the source snapshot. The caller
// enforces the session-restore precedence before entering here.
template <typename QueueFn, typename LoadFn, typename RestoreStateFn, typename UnloadFn, typename MarkFailedFn>
void applyNativeSlot (AudioEngine& engine, const CloneNativeSnapshot& saved,
                      const char* label, int idx, QueueFn&& queue, LoadFn&& load,
                      RestoreStateFn&& restoreState, UnloadFn&& unload, MarkFailedFn&& markFailed)
{
    if (saved.path.empty()) return;

    engine.suspendProcessing();
    auto& strip = engine.getStrip (idx);
    unloadInserts (strip);
    if (! strip.isPrepared() && ! saved.state.unreadable)
    {
        queue (dusk::fs::resolveSessionPluginPath (saved.path));
        engine.resumeProcessing();
        return;
    }
    std::string err = "its saved state cannot be read";
    bool loaded = ! saved.state.unreadable && load (err);
    if (loaded && ! saved.state.bytes.empty() && ! restoreState())
    {
        // Loaded, it would play at its defaults, and the next save would store them
        // over the state it refused.
        unload();
        loaded = false;
        err = "state restore failed";
    }
    engine.resumeProcessing();

    if (! loaded)
    {
        // Keep the reference so a save right after the clone still round-trips
        // it and the load can be retried - same as a failed session restore.
        markFailed();
        (void) label;
        (void) idx;
        DBG ("CloneTrackAction: " << label << " restore failed on strip " << idx << ": " << err.c_str());
    }
}
#endif

bool captureTrack (Track& t, AudioEngine& engine, int idx, CloneTrackAction::Impl& s)
{
    s.name        = t.name;
    s.colour      = t.colour;
    s.mode        = t.mode.load (std::memory_order_relaxed);

    s.faderDb     = t.strip.faderDb.load (std::memory_order_relaxed);
    s.pan         = t.strip.pan.load     (std::memory_order_relaxed);
    s.mute        = t.strip.mute.load    (std::memory_order_relaxed);
    s.solo        = t.strip.solo.load    (std::memory_order_relaxed);
    s.faderGroupId = t.strip.faderGroupId.load (std::memory_order_relaxed);
    for (int i = 0; i < ChannelStripParams::kNumBuses; ++i)
        s.busAssign[(size_t) i] = t.strip.busAssign[(size_t) i].load (std::memory_order_relaxed);
    s.auxSendsBypassed = t.strip.auxSendsBypassed.load (std::memory_order_relaxed);
    for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
    {
        s.auxSendDb      [(size_t) i] = t.strip.auxSendDb[(size_t) i].load (std::memory_order_relaxed);
        s.auxSendPreFader[(size_t) i] = t.strip.auxSendPreFader[(size_t) i].load (std::memory_order_relaxed);
    }

    s.settings    = StripSettings (t.strip);
    s.settings.id = t.stripSettingsId;
    s.settingsAside = t.settingsAside;
    s.recordingSettingsOnStrip = t.recordingSettingsOnStrip;
    s.takesAroundStrip = t.takesAroundStrip;

    s.recordArmed    = t.recordArmed.load    (std::memory_order_relaxed);
    s.inputMonitor   = t.inputMonitor.load   (std::memory_order_relaxed);
    s.printEffects   = t.printEffects.load   (std::memory_order_relaxed);
    s.inputSource    = t.inputSource.load    (std::memory_order_relaxed);
    s.inputSourceR   = t.inputSourceR.load   (std::memory_order_relaxed);
    s.midiInputIndex = t.midiInputIndex.load (std::memory_order_relaxed);
    s.midiChannel    = t.midiChannel.load    (std::memory_order_relaxed);
    s.midiInputIdentifier  = t.midiInputIdentifier;
    s.midiOutputIndex      = t.midiOutputIndex.load (std::memory_order_relaxed);
    s.midiOutputIdentifier = t.midiOutputIdentifier;

    s.insertMode = engine.getStrip (idx).insertMode.load (std::memory_order_acquire);
    s.selection = t.hardwareInsert.savedSelection;
    s.hardwareInsertEnabled      = t.hardwareInsert.enabled.load      (std::memory_order_relaxed);
    s.hardwareInsertRouting      = t.hardwareInsert.routing.current();
    s.hardwareInsertOutputGainDb = t.hardwareInsert.outputGainDb.load (std::memory_order_relaxed);
    s.hardwareInsertInputGainDb  = t.hardwareInsert.inputGainDb.load  (std::memory_order_relaxed);
    s.hardwareInsertDryWet       = t.hardwareInsert.dryWet.load       (std::memory_order_relaxed);

    s.automationMode = t.automationMode.load (std::memory_order_relaxed);
    for (size_t p = 0; p < s.automationLanes.size(); ++p)
        s.automationLanes[p] = t.automationLanes[p].pointsConst();

    // Plugin: pull from the live slot, not the (potentially stale)
    // session.json fields. Those are only kept fresh during save.
    auto& slot = engine.getStrip (idx).getPluginSlot();
    s.plugin.descriptor = slot.getDescriptorForSave();
    s.plugin.legacyDescriptionXml = slot.getLegacyDescriptionXmlForSave();
    std::string captureError;
    std::uint64_t capturedRevision = 0;
    s.plugin.stateBase64 = slot.getStateBase64ForSave (25, &captureError, &capturedRevision);
    // A crashed sandbox child hands back the state last read from it, as at a save.
    if (! captureError.empty()
        || (! slot.isLoaded() && slot.holdsPlugin() && capturedRevision != slot.stateRevision()))
        return false;

    auto& strip = engine.getStrip (idx);
    bool liveNativeCaptured = false;
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (strip.isNativeClapLoaded())
    {
        if (! captureNativeSlot (engine, "CLAP", strip.getNativeClapSlot(), t.nativeClapPath,
                                 t.nativeClapPluginId, t.nativeClapStateBase64, s.clap))
            return false;
        s.nativeKind = CloneNativeKind::Clap;
        liveNativeCaptured = true;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (! liveNativeCaptured && strip.isNativeLv2Loaded())
    {
        // Leave the slot's own folder as its last save left it.
        auto& lv2Slot = strip.getNativeLv2Slot();
        s.lv2Files = lv2::Lv2Instance::makeStateCopyFolder();
        if (s.lv2Files.empty()) return false;
        lv2Slot.setStateDirectory (s.lv2Files);
        const bool captured = captureNativeSlot (engine, "LV2", lv2Slot, t.nativeLv2Path, t.nativeLv2PluginId,
                                                 t.nativeLv2StateBase64, s.lv2);
        lv2Slot.setStateDirectory (engine.lv2TrackStateDirectory (idx));
        if (! captured) return false;
        s.nativeKind = CloneNativeKind::Lv2;
        liveNativeCaptured = true;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (! liveNativeCaptured && strip.isNativeVst3Loaded())
    {
        if (! captureNativeSlot (engine, "VST3", strip.getNativeVst3Slot(), t.nativeVst3Path,
                                 t.nativeVst3PluginId, t.nativeVst3StateBase64, s.vst3))
            return false;
        s.nativeKind = CloneNativeKind::Vst3;
        liveNativeCaptured = true;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    auto& auSlot = strip.getNativeAuSlot();
    if (! liveNativeCaptured && auSlot.isLoaded())
    {
        s.auIdentifier = auSlot.getPluginId();
        std::vector<uint8_t> state;
        if (! captureLiveState (engine, auSlot, state)) return false;
        s.auState = ! state.empty() ? CloneState::live (std::move (state))
            : carriedForLive ({ "AU", trackAudioUnitId (t), {} }, { "AU", s.auIdentifier, {} },
                              t.nativeAuStateBase64);
        liveNativeCaptured = true;
    }
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (strip.isNativeMultisampleLoaded())
        liveNativeCaptured = true;
#endif
    if (strip.isBuiltinLoaded())
        liveNativeCaptured = true;

    // A build without a host always carries its saved reference. With the
    // host available, an empty slot after a new pick can still have the old
    // model fields until the next save. Keep only pending or failed restores.
    if (! liveNativeCaptured && ! slot.holdsPlugin())
    {
        const bool unprepared = ! strip.isPrepared();
        bool keepClap = true, keepVst3 = true, keepAu = true;
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        keepClap = unprepared || strip.hasPendingNativeClapRestore() || strip.nativeClapReloadFailed();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        keepVst3 = unprepared || strip.hasPendingNativeVst3Restore() || strip.nativeVst3ReloadFailed();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        keepAu = unprepared || strip.hasPendingNativeAuRestore() || strip.nativeAuReloadFailed();
#endif
        if (keepClap && ! t.nativeClapPath.empty())
        {
            s.clap = { t.nativeClapPath, t.nativeClapPluginId, CloneState::carried (t.nativeClapStateBase64) };
            s.nativeKind = CloneNativeKind::Clap;
        }
#if DUSKSTUDIO_HAS_NATIVE_LV2
        else if (! t.nativeLv2Path.empty()
                 && (unprepared || strip.hasPendingNativeLv2Restore() || strip.nativeLv2ReloadFailed()))
        {
            s.lv2 = { t.nativeLv2Path, t.nativeLv2PluginId, CloneState::carried (t.nativeLv2StateBase64) };
            s.lv2Files = lv2::Lv2Instance::makeStateCopyFolder();
            if (s.lv2Files.empty()) return false;
            if (! lv2::Lv2Instance::copyStateFiles (engine.lv2TrackStateDirectory (idx), s.lv2.state.bytes, s.lv2Files))
                return false;
            if (! s.lv2.state.bytes.empty())
                s.lv2.state.text = dusk::base64::encode (s.lv2.state.bytes.data(), s.lv2.state.bytes.size());
            s.nativeKind = CloneNativeKind::Lv2;
        }
#endif
        else if (keepVst3 && ! t.nativeVst3Path.empty())
        {
            s.vst3 = { t.nativeVst3Path, t.nativeVst3PluginId, CloneState::carried (t.nativeVst3StateBase64) };
            s.nativeKind = CloneNativeKind::Vst3;
        }
        else if (const auto identifier = trackAudioUnitId (t); keepAu && ! identifier.empty())
        {
            s.auIdentifier = identifier;
            s.auState = CloneState::carried (t.nativeAuStateBase64);
        }
        else if (! t.builtinUnitId.empty() && (unprepared || strip.builtinReloadFailed()))
        {
            s.builtinUnitId = t.builtinUnitId;
            s.builtinState = CloneState::carried (t.builtinStateBase64);
        }
    }

    auto& builtinSlot = strip.getBuiltinSlot();
    if (builtinSlot.isLoaded())
    {
        s.builtinUnitId = builtinSlot.getPluginId();
        std::vector<uint8_t> state;
        s.builtinState = builtinSlot.saveState (state) && ! state.empty() ? CloneState::live (std::move (state))
            : carriedForLive ({ "builtin", t.builtinUnitId, {} }, { "builtin", builtinSlot.getPluginId(), {} },
                              t.builtinStateBase64);
    }

#if DUSKSTUDIO_HAS_MULTISAMPLE
    auto& msSlot = strip.getNativeMultisampleSlot();
    const std::string liveSoundfont = msSlot.isLoaded() ? msSlot.getLoadedSoundfontPath() : std::string();
    // The old path can outlast the instrument until the next save. A pending
    // or failed session restore still owns its path and managed locator.
    const bool keepSoundfont = ! liveSoundfont.empty() || ! strip.isPrepared() || strip.nativeMultisampleReloadFailed();
#else
    const bool keepSoundfont = ! liveNativeCaptured && ! slot.holdsPlugin();
#endif
    if (keepSoundfont)
    {
        s.multisampleLocator = t.nativeMultisampleLocator;
        s.multisamplePath = trackSoundfontPath (t);
        s.multisampleState = CloneState::carried (t.nativeMultisampleStateBase64);
    }
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (! liveSoundfont.empty())
    {
        s.multisamplePath = liveSoundfont;
        std::vector<uint8_t> state;
        if (msSlot.saveState (state)) s.multisampleState = CloneState::live (std::move (state));
    }
#endif

    s.regions     = t.regions;
    s.midiRegions = t.midiRegions.current();   // snapshot of the live vector
    s.takes       = t.takes;
    return true;
}

// Only the takes `replacedTakes` holds give way to the snapshot's; see applyTakeChange.
void applyTrack (Track& t, AudioEngine& engine, int idx,
                  const CloneTrackAction::Impl& s, const std::vector<AudioTake>& replacedTakes)
{
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (engine.hasPendingMultisampleLoad (idx))
        engine.cancelNativeMultisampleLoad (idx);
#endif
    t.name   = s.name;
    t.colour = s.colour;
    t.mode.store (s.mode, std::memory_order_relaxed);

    t.strip.faderDb.store     (s.faderDb,     std::memory_order_relaxed);
    t.strip.pan.store         (s.pan,         std::memory_order_relaxed);
    t.strip.mute.store        (s.mute,        std::memory_order_relaxed);
    t.strip.solo.store        (s.solo,        std::memory_order_relaxed);
    t.strip.faderGroupId.store (s.faderGroupId, std::memory_order_relaxed);
    for (int i = 0; i < ChannelStripParams::kNumBuses; ++i)
        t.strip.busAssign[(size_t) i].store (s.busAssign[(size_t) i], std::memory_order_relaxed);
    t.strip.auxSendsBypassed.store (s.auxSendsBypassed, std::memory_order_relaxed);
    for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
    {
        t.strip.auxSendDb      [(size_t) i].store (s.auxSendDb[(size_t) i],      std::memory_order_relaxed);
        t.strip.auxSendPreFader[(size_t) i].store (s.auxSendPreFader[(size_t) i], std::memory_order_relaxed);
    }

    // The key sources go in through the session, which refuses a loop: a strip
    // whose source is refused keys from its own input.
    auto& session = engine.getSession();
    t.settingsAside.reset();
    auto settings = s.settings;
    const int keySource = std::exchange (settings.compKeySource, ChannelStripParams::kNoKeySource);
    settings.putOn (t.strip);
    session.setTrackKeySource (idx, keySource);
    t.stripSettingsId = settings.id;
    if (auto aside = s.settingsAside)
    {
        if (! session.canKeyTrackFrom (idx, aside->compKeySource))
            aside->compKeySource = ChannelStripParams::kNoKeySource;
        t.settingsAside = aside;
    }
    t.recordingSettingsOnStrip = s.recordingSettingsOnStrip;
    t.takesAroundStrip = s.takesAroundStrip;

    t.recordArmed.store    (s.recordArmed,    std::memory_order_relaxed);
    t.inputMonitor.store   (s.inputMonitor,   std::memory_order_relaxed);
    t.printEffects.store   (s.printEffects,   std::memory_order_relaxed);
    t.inputSource.store    (s.inputSource,    std::memory_order_relaxed);
    t.inputSourceR.store   (s.inputSourceR,   std::memory_order_relaxed);
    t.midiInputIndex.store (s.midiInputIndex, std::memory_order_relaxed);
    t.midiChannel.store    (s.midiChannel,    std::memory_order_relaxed);
    t.midiInputIdentifier  = s.midiInputIdentifier;
    t.midiOutputIdentifier = s.midiOutputIdentifier;
    t.midiOutputIndex.store (s.midiOutputIndex, std::memory_order_relaxed);
    if (s.midiOutputIndex >= 0)
        engine.ensureMidiOutputOpen (s.midiOutputIndex);

    t.hardwareInsert.savedSelection = s.selection;
    t.hardwareInsert.enabled.store      (s.hardwareInsertEnabled,      std::memory_order_relaxed);
    t.hardwareInsert.routing.publish (std::make_unique<HardwareInsertRouting> (s.hardwareInsertRouting));
    t.hardwareInsert.outputGainDb.store (s.hardwareInsertOutputGainDb, std::memory_order_relaxed);
    t.hardwareInsert.inputGainDb.store  (s.hardwareInsertInputGainDb,  std::memory_order_relaxed);
    t.hardwareInsert.dryWet.store       (s.hardwareInsertDryWet,       std::memory_order_relaxed);

    // Lanes before the mode, as in session restore: a Read or Touch mode seen
    // first would play the lanes this clone is about to replace.
    for (size_t p = 0; p < s.automationLanes.size(); ++p)
        t.automationLanes[p].publishPoints (s.automationLanes[p]);
    t.automationMode.store (s.automationMode, std::memory_order_release);

    // recordArmed was written directly above (bypassing setTrackArmed),
    // which means the armedTrackCount counter Session uses for the
    // anyTrackArmed() fast-path is out of sync. Resync now so a
    // subsequent engine.record() doesn't see a stale "no tracks armed"
    // and silently bail.
    session.recomputeRtCounters();

    // Plugin: replay through the live slot.
    juce::String err;
    if (! engine.getStrip (idx).getPluginSlot().restoreFromSavedState (
            s.plugin.descriptor, s.plugin.legacyDescriptionXml,
            s.plugin.stateBase64, err))
    {
        DBG ("CloneTrackAction: plugin restore failed on strip " << idx
              << ": " << err);
    }

    t.regions = s.regions;
    t.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (s.midiRegions));
    applyTakeChange (t.takes, replacedTakes, s.takes);

    // Persist the post-restore plugin state on Session so a save right
    // after a clone (with no manual edits in between) round-trips
    // correctly. publishPluginStateForSave does this for ALL slots; for
    // a single track we mirror by hand.
    s.plugin.publishTo (t);

    // Replay exactly one native owner after the standard slot, matching session
    // restore precedence so clone/undo can safely cross an existing native
    // destination on every platform.
    {
        auto& strip = engine.getStrip (idx);
        bool nativeSelected = false;

        t.nativeClapPath = s.clap.path;
        t.nativeClapPluginId = s.clap.pluginId;
        t.nativeClapStateBase64 = s.clap.state.text;
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        if (s.nativeKind == CloneNativeKind::Clap)
        {
            applyNativeSlot (engine, s.clap, "CLAP", idx,
                [&] (const std::filesystem::path& path)
                { strip.setPendingNativeClap (path, s.clap.state.bytes, s.clap.pluginId); },
                [&] (std::string& loadErr)
                { return strip.loadNativeClap (
                    dusk::fs::resolveSessionPluginPath (s.clap.path), loadErr, s.clap.pluginId); },
                [&] { return strip.getNativeClapSlot().loadState (s.clap.state.bytes); },
                [&] { strip.unloadNativeClap(); },
                [&] { strip.markNativeClapRestoreFailed(); });
            nativeSelected = true;
        }
#endif

#if DUSKSTUDIO_HAS_NATIVE_LV2
        t.nativeLv2Path.clear();
        t.nativeLv2PluginId.clear();
        t.nativeLv2StateBase64.clear();
        if (! nativeSelected && s.nativeKind == CloneNativeKind::Lv2)
        {
            applyNativeSlot (engine, s.lv2, "LV2", idx,
                [&] (const std::filesystem::path& path)
                { strip.setPendingNativeLv2 (path, s.lv2.state.bytes, s.lv2.pluginId, engine.lv2TrackStateDirectory (idx)); },
                [&] (std::string& loadErr)
                { return strip.loadNativeLv2 (
                    dusk::fs::resolveSessionPluginPath (s.lv2.path), loadErr, s.lv2.pluginId); },
                [&]
                {
                    // It runs from the snapshot's files until it is saved in the
                    // slot's own folder.
                    auto& lv2Slot = strip.getNativeLv2Slot();
                    lv2Slot.setStateDirectory (s.lv2Files);
                    const bool restored = lv2Slot.loadState (s.lv2.state.bytes);
                    lv2Slot.setStateDirectory (engine.lv2TrackStateDirectory (idx));
                    return restored;
                },
                [&] { strip.unloadNativeLv2(); },
                [&] { strip.markNativeLv2RestoreFailed(); });
            t.nativeLv2Path = s.lv2.path;
            t.nativeLv2PluginId = s.lv2.pluginId;
            t.nativeLv2StateBase64 = s.lv2.state.text;
            nativeSelected = true;
        }
#endif

        t.nativeVst3Path = s.vst3.path;
        t.nativeVst3PluginId = s.vst3.pluginId;
        t.nativeVst3StateBase64 = s.vst3.state.text;
#if DUSKSTUDIO_HAS_NATIVE_VST3
        if (! nativeSelected && s.nativeKind == CloneNativeKind::Vst3)
        {
            applyNativeSlot (engine, s.vst3, "VST3", idx,
                [&] (const std::filesystem::path& path)
                { strip.setPendingNativeVst3 (path, s.vst3.state.bytes, s.vst3.pluginId); },
                [&] (std::string& loadErr)
                { return strip.loadNativeVst3 (
                    dusk::fs::resolveSessionPluginPath (s.vst3.path), loadErr, s.vst3.pluginId); },
                [&] { return strip.getNativeVst3Slot().loadState (s.vst3.state.bytes); },
                [&] { strip.unloadNativeVst3(); },
                [&] { strip.markNativeVst3RestoreFailed(); });
            nativeSelected = true;
        }
#endif

        setTrackAudioUnitId (t, s.auIdentifier);
        t.nativeAuStateBase64 = s.auState.text;
#if DUSKSTUDIO_HAS_NATIVE_AU
        if (! nativeSelected && ! s.auIdentifier.empty())
        {
            engine.suspendProcessing();
            const bool pending = ! strip.isPrepared() && ! s.auState.unreadable;
            if (pending)
            {
                strip.unloadNativeAu();
                engine.deferTrackAudioUnit (idx, s.auState.bytes);
            }
            else
                unloadInserts (strip);
            std::string auErr = "its saved state cannot be read";
            bool loaded = ! pending && ! s.auState.unreadable && strip.loadNativeAu (t.nativeAuIdentifier, auErr);
            if (loaded && ! s.auState.bytes.empty() && ! strip.getNativeAuSlot().loadState (s.auState.bytes))
            {
                strip.unloadNativeAu();
                loaded = false;
            }
            engine.resumeProcessing();

            if (! loaded && ! pending)
            {
                strip.markNativeAuRestoreFailed();
                DBG ("CloneTrackAction: Audio Unit restore failed on strip " << idx
                      << " (" << s.auIdentifier.c_str() << "): " << auErr.c_str());
            }
            nativeSelected = true;
        }
#endif

        if (nativeSelected)
        {
            // The native load evicted the standard slot; keep the Session model
            // one-host as well so an immediate save/redo cannot resurrect it.
            t.pluginDescriptor.reset();
            t.pluginLegacyDescriptionXml.clear();
            t.pluginStateBase64.clear();
        }
        else
        {
            const bool anyLoaded = strip.isNativeClapLoaded() || strip.isNativeLv2Loaded()
                                || strip.isNativeVst3Loaded() || strip.isNativeAuLoaded();
            if (anyLoaded) engine.suspendProcessing();
            strip.unloadNativeClap();
            strip.unloadNativeLv2();
            strip.unloadNativeVst3();
            strip.unloadNativeAu();
            if (anyLoaded) engine.resumeProcessing();
        }
    }

    // Same "after the JUCE replay" rule as the multisample block below: a
    // built-in load evicts every other host on the insert.
    {
        auto& strip = engine.getStrip (idx);
        if (! s.builtinUnitId.empty())
        {
            engine.suspendProcessing();
            unloadInserts (strip);
            std::string builtinErr = "its saved state cannot be read";
            const bool pending = ! strip.isPrepared() && ! s.builtinState.unreadable;
            if (pending) strip.setPendingBuiltin (s.builtinUnitId, s.builtinState.bytes);
            bool loaded = ! pending && ! s.builtinState.unreadable && strip.loadBuiltin (s.builtinUnitId, builtinErr);
            if (loaded && ! s.builtinState.bytes.empty() && ! strip.getBuiltinSlot().loadState (s.builtinState.bytes))
            {
                strip.unloadBuiltin();
                loaded = false;
            }
            engine.resumeProcessing();
            if (! loaded && ! pending)
            {
                strip.markBuiltinRestoreFailed();
                DBG ("CloneTrackAction: built-in restore failed on strip " << idx
                      << " (" << s.builtinUnitId.c_str() << "): " << builtinErr.c_str());
            }
            t.builtinUnitId = s.builtinUnitId;
            t.builtinStateBase64 = s.builtinState.text;
            t.pluginDescriptor.reset();
            t.pluginLegacyDescriptionXml.clear();
            t.pluginStateBase64.clear();
        }
        else
        {
            const bool wasLoaded = strip.isBuiltinLoaded();
            if (wasLoaded) engine.suspendProcessing();
            strip.unloadBuiltin();
            if (wasLoaded) engine.resumeProcessing();
            t.builtinUnitId.clear();
            t.builtinStateBase64.clear();
        }
    }

    setTrackSoundfontPath (t, s.multisamplePath);
    t.nativeMultisampleLocator = s.multisampleLocator;
    t.nativeMultisampleStateBase64 = s.multisampleState.text;
#if DUSKSTUDIO_HAS_MULTISAMPLE
    {
        auto& strip = engine.getStrip (idx);
        strip.getNativeMultisampleSlot().prepareReplacement();
        engine.suspendProcessing();
        auto outgoing = strip.getNativeMultisampleSlot().detach();
        // Detach defers destruction until audio resumes. The pending restore
        // and offline warning belong to the strip, outside the slot.
        strip.unloadNativeMultisample();
        engine.resumeProcessing();
        if (! s.multisamplePath.empty() || s.multisampleLocator)
        {
            strip.markNativeMultisampleRestoreFailed();
            if (! s.multisampleState.unreadable)
                engine.requestNativeMultisampleLoad (idx,
                    std::filesystem::u8path (s.multisamplePath),
                    s.multisampleLocator, {}, -1, true, s.multisampleState.bytes);
        }
    }
#endif

    // Last: the replays above load and unload without touching the mode.
    engine.getStrip (idx).insertMode.store (s.insertMode, std::memory_order_release);
}

// Bindings belong to the destination, outside the clone and its Undo snapshot.
// First prepare needs the original preset to interpret old parameter numbers.
bool needsBindingMigration (const Session& session, AudioEngine& engine, int src, int dst,
                            const CloneTrackAction::Impl& before, const CloneTrackAction::Impl& after)
{
    bool bound = false;
    for (const auto& binding : session.midiBindings.current())
    {
        const bool direct = binding.target == MidiBindingTarget::TrackPluginParam && binding.targetIndex == dst;
        const bool banked = binding.target == MidiBindingTarget::TrackPluginParamBank
                         && binding.targetIndex == dst % Session::kBankSize;
        bound = bound || direct || banked;
#if DUSKSTUDIO_HAS_NATIVE_VST3
        if (! engine.getStrip (dst).hasPendingNativeVst3Restore()) continue;
        if (direct && binding.vst3Parameter && ! binding.vst3Parameter->id) return true;
        if (banked)
        {
            const auto& parameter = binding.vst3BankParameters[(size_t) (dst / Session::kBankSize)];
            if (parameter && ! parameter->id) return true;
        }
#endif
    }
    if (! bound) return false;
    const auto pending = [&engine] (int index, const CloneTrackAction::Impl& state)
    {
        return engine.getStrip (index).hasPendingBuiltinRestore()
            && ! builtin::knobUnitParamIndices (state.builtinUnitId, state.builtinState.bytes).empty();
    };
    return pending (dst, before) || pending (src, after);
}
} // namespace

CloneTrackAction::CloneTrackAction (Session& s, AudioEngine& e,
                                      int srcTrack, int dstTrack)
    : session (s), engine (e), srcIdx (srcTrack), dstIdx (dstTrack)
{}

CloneTrackAction::~CloneTrackAction() = default;

bool CloneTrackAction::keepFilesForReplay (bool redo, int track) const
{
    const auto& state = redo ? afterState : beforeState;
    return state == nullptr || state->keepFiles (engine, track);
}

CloneTrackAction::Refusal CloneTrackAction::refusalFor (const Session& session, AudioEngine& engine,
                                                        int src, int dst)
{
    // The clone snapshot doesn't carry the frozen flag / frozenRegion, so
    // cloning to or from a frozen track would desync.
    if (session.track (src).frozen.load (std::memory_order_relaxed)
        || session.track (dst).frozen.load (std::memory_order_relaxed))
        return Refusal::Frozen;
    if (! engine.getTransport().isStopped())
        return Refusal::Playing;
    for (const int t : { src, dst })
        for (const auto& lane : session.track (t).automationLanes)
            if (lane.passOpen.load (std::memory_order_acquire))
                return Refusal::Playing;
    return Refusal::None;
}

bool CloneTrackAction::perform()
{
    if (srcIdx < 0 || srcIdx >= Session::kNumTracks) return false;
    if (dstIdx < 0 || dstIdx >= Session::kNumTracks) return false;
    if (srcIdx == dstIdx) return false;
    if (engine.getTransport().isRecording()) return false;
    if (session.track (srcIdx).frozen.load (std::memory_order_relaxed)
        || session.track (dstIdx).frozen.load (std::memory_order_relaxed)) return false;
    if (beforeState == nullptr && refusalFor (session, engine, srcIdx, dstIdx) != Refusal::None)
        return false;

    // First perform: capture both before-state of the destination
    // (for undo) and after-state from the source (for redo). Subsequent
    // perform()s (i.e. redo) just re-apply the captured after-state.
    if (beforeState == nullptr)
    {
        // An asynchronous pick parks the old instance until the new one is ready.
        if (engine.getStrip (srcIdx).getPluginSlot().isAsyncLoadPending()
            || engine.getStrip (dstIdx).getPluginSlot().isAsyncLoadPending())
            return false;
#if ! DUSKSTUDIO_HAS_NATIVE_LV2
        // Only the LV2 host can give the clone and Undo their own copies of
        // the files named by a saved state.
        if (! session.track (srcIdx).nativeLv2Path.empty() || ! session.track (dstIdx).nativeLv2Path.empty())
            return false;
#endif
        auto before = std::make_unique<Impl>();
        auto after = std::make_unique<Impl>();
        if (! captureTrack (session.track (dstIdx), engine, dstIdx, *before)
            || ! captureTrack (session.track (srcIdx), engine, srcIdx, *after))
            return false;
        if (needsBindingMigration (session, engine, srcIdx, dstIdx, *before, *after))
            return false;
        // Refuse before changing the session if Undo would have nowhere
        // to put the destination's files, even when the source has none.
        if (! before->keepFiles (engine, dstIdx) || ! after->keepFiles (engine, dstIdx)) return false;
        beforeState = std::move (before);
        afterState = std::move (after);
        // Tag the cloned name so the user can tell duplicates apart.
        afterState->name = afterState->name + " (copy)";
        // Take ids are unique across the session, so the copies get their own.
        std::map<TakeId, TakeId> copyOf;
        for (auto& take : afterState->takes)
        {
            const auto fresh = session.allocateTakeId();
            copyOf.emplace (take.id, fresh);
            take.id = fresh;
        }
        const auto copied = [&copyOf] (TakeId id)
        {
            const auto it = copyOf.find (id);
            return id != 0 && it != copyOf.end() ? it->second : TakeId { 0 };
        };
        for (auto& region : afterState->regions)
        {
            if (region.takeId != 0 && copyOf.count (region.takeId) != 0)
                region.takeId = copied (region.takeId);
            if (region.reversedFrom)
                region.reversedFrom->takeId = copied (region.reversedFrom->takeId);
        }
    }
    else if (! afterState->keepFiles (engine, dstIdx)) return false;

    applyTrack (session.track (dstIdx), engine, dstIdx, *afterState, beforeState->takes);
    // The destination's own takes are gone; see DeleteTakeAction.
    if (session.takeAudition.trackIdx == dstIdx)
        session.takeAudition = {};
    refreshPlayback (engine, dstIdx);
    return true;
}

bool CloneTrackAction::undo()
{
    if (beforeState == nullptr) return false;
    if (dstIdx < 0 || dstIdx >= Session::kNumTracks) return false;
    if (engine.getTransport().isRecording()) return false;
    // The Impl snapshot doesn't carry frozen state, so restoring beforeState onto a
    // now-frozen destination would desync its baked WAV. Refuse - mirrors perform()'s
    // frozen guard. Unfreeze first to undo.
    if (session.track (dstIdx).frozen.load (std::memory_order_relaxed)) return false;
    if (! beforeState->keepFiles (engine, dstIdx)) return false;
    applyTrack (session.track (dstIdx), engine, dstIdx, *beforeState, afterState->takes);
    endAuditionOfMissingTake (session);
    refreshPlayback (engine, dstIdx);
    return true;
}

// MarkPrintedAction

MarkPrintedAction::MarkPrintedAction (Session& s, AudioEngine& e, int t,
                                      const std::vector<int>& regionIndices, bool printed)
    : session (s), engine (e), trackIdx (t)
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return;
    auto& track = session.track (trackIdx);
    const auto& regions = track.regions;
    const auto holds = [] (const auto& list, auto value)
    {
        return std::find (list.begin(), list.end(), value) != list.end();
    };
    std::vector<TakeId> cutFrom;
    for (const int index : regionIndices)
        if (indexValid (session, trackIdx, index) && regions[(std::size_t) index].takeId != 0)
            cutFrom.push_back (regions[(std::size_t) index].takeId);

    // A track goes back to one set of strip settings when it holds a dry take
    // made with them, so undo leaves such takes behind on a track that has one.
    const bool oneSet = ! track.settingsAside;
    const auto settings = track.recordingSettingsId();
    const auto mark = [&] (int regionIdx, TakeId takeId, const TakeProvenance& now)
    {
        if (now.printed == printed) return;
        Mark m { regionIdx, takeId, now, now };
        m.after.printed = printed;
        if (printed) m.after.stripSettings = settings;
        if (printed && oneSet) m.before.stripSettings = settings;
        marks.push_back (m);
    };
    for (int i = 0; i < (int) regions.size(); ++i)
        if (holds (regionIndices, i) || holds (cutFrom, regions[(std::size_t) i].takeId))
            mark (i, 0, regions[(std::size_t) i].provenance);
    for (const auto& take : track.takes)
        if (holds (cutFrom, take.id))
            mark (-1, take.id, take.provenance);
}

bool MarkPrintedAction::apply (bool forward)
{
    if (marks.empty() || frozenLocked (session, trackIdx)) return false;
    if (std::any_of (marks.begin(), marks.end(), [this] (const Mark& m)
        { return m.regionIdx >= 0 && ! indexValid (session, trackIdx, m.regionIdx); }))
        return false;
    auto& track = session.track (trackIdx);
    for (const auto& m : marks)
    {
        const auto& provenance = forward ? m.after : m.before;
        if (m.regionIdx >= 0)
            track.regions[(std::size_t) m.regionIdx].provenance = provenance;
        else
            for (auto& take : track.takes)
                if (take.id == m.takeId) take.provenance = provenance;
    }
    refreshPlayback (engine, trackIdx);
    return true;
}

// JoinRegionsAction

JoinRegionsAction::JoinRegionsAction (Session& s, AudioEngine& e,
                                       int t, const std::vector<int>& idxs)
    : session (s), engine (e), trackIdx (t), indices (idxs)
{
    // Deduplicate + sort by timelineStart so the action records a stable
    // order independent of the user's click sequence. Equal starts keep track
    // order, the order playback sums them in.
    std::sort (indices.begin(), indices.end());
    indices.erase (std::unique (indices.begin(), indices.end()), indices.end());
    if (trackIdx >= 0 && trackIdx < Session::kNumTracks)
    {
        auto& regs = session.track (trackIdx).regions;
        std::stable_sort (indices.begin(), indices.end(),
                    [&] (int a, int b)
                    {
                        if (a < 0 || a >= (int) regs.size()) return false;
                        if (b < 0 || b >= (int) regs.size()) return true;
                        return regs[(size_t) a].timelineStart
                             < regs[(size_t) b].timelineStart;
                    });
    }
}

bool JoinRegionsAction::perform()
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    auto& regs = session.track (trackIdx).regions;
    if (indices.size() < 2 || ! regionsRecordedAlike (regs, indices)) return false;

    if (! firstPerformDone)
    {
        beforeRegions.clear();
        beforeRegions.reserve (indices.size());
        for (int idx : indices)
        {
            if (idx < 0 || idx >= (int) regs.size()) return false;
            beforeRegions.push_back (regs[(size_t) idx]);
        }
        firstPerformDone = true;
    }
    else if (beforeRegions.size() != indices.size())
    {
        return false;   // shouldn't happen, defensive
    }

    const auto firstStart = beforeRegions.front().timelineStart;
    const auto firstSrcOffset = beforeRegions.front().sourceOffset;
    // Latest end over ALL regions, not back()'s end: regions are sorted by
    // start, and an earlier-starting region can outlast the last-starting
    // one (overlap/containment). back()'s end would undersize the slow
    // path's mix buffer and the merged length. The latest-ending region is
    // also the one whose audio closes the merged result, so its fade-out is
    // the one both paths carry over.
    std::int64_t lastEnd = firstStart;
    const AudioRegion* latestEnding = &beforeRegions.front();
    for (const auto& r : beforeRegions)
    {
        const auto end = r.timelineStart + r.lengthInSamples;
        if (end > lastEnd) { lastEnd = end; latestEnding = &r; }
    }
    const auto totalLen = lastEnd - firstStart;

    // Sort descending so the larger indices erase first and the smaller
    // index that holds the merged region stays valid.
    std::vector<int> sortedDesc = indices;
    std::sort (sortedDesc.begin(), sortedDesc.end(), std::greater<int>());

    // The cheap merge keeps the lead region's gainDb / muted for the whole
    // result, which is only right when every joined region carries the same
    // values - a muted or re-gained later region must go through the render
    // path, which bakes those per region. Exact float compare is fine: equal
    // means untouched-default or the same drag, anything else renders.
    bool uniformGainMute = true;
    for (std::size_t i = 1; i < beforeRegions.size(); ++i)
        if (beforeRegions[i].muted != beforeRegions.front().muted
            || beforeRegions[i].gainDb != beforeRegions.front().gainDb)
        {
            uniformGainMute = false;
            break;
        }

    if (uniformGainMute && regionsPlayOneFileStretch (beforeRegions))
    {
        const auto sharedTake = beforeRegions.front().takeId;
        const bool oneTake = std::all_of (beforeRegions.begin(), beforeRegions.end(),
                                          [sharedTake] (const AudioRegion& r) { return r.takeId == sharedTake; });

        // Cheap merge: keep the leading region, extend its length, drop
        // the rest. Outer fadeIn from the first and fadeOut from the
        // latest-ending region are preserved; inner fades vanish along
        // with the joints.
        AudioRegion merged = beforeRegions.front();
        merged.timelineStart   = firstStart;
        merged.sourceOffset    = firstSrcOffset;
        merged.lengthInSamples = totalLen;
        merged.fadeOutSamples  = latestEnding->fadeOutSamples;
        merged.fadeOutShape    = latestEnding->fadeOutShape;
        merged.fadeOutAuto     = latestEnding->fadeOutAuto;
        merged.takeId          = oneTake ? sharedTake : 0;

        const int mergedIdx = eraseJoinedAndGetMergedSlot (regs, indices, sortedDesc);
        if (mergedIdx < 0)
            return false;
        resultInsertedAt = mergedIdx;
        regs[(size_t) resultInsertedAt] = merged;
        refreshPlayback (engine, trackIdx);
        return true;
    }

    // Slow path: render to a new WAV in <session>/takes/, every selected
    // region at its timeline offset, faded and crossfaded as it played (gaps
    // become silence). Uses the leading region's sample rate and bit depth.
    if (! joinSelectionInBounds (regs, sortedDesc))
        return false;
    auto firstReader = dusk::audio::FileReader::open (
        audioPath (beforeRegions.front().file));
    if (firstReader == nullptr) return false;
    const double sr   = firstReader->info().sampleRate;
    const int    bits = std::max (16, firstReader->info().bitsPerSample);
    const int    chs  = channelsAsPlayed (beforeRegions);

    const auto totalSamples = (int) std::clamp<std::int64_t> (
        totalLen, 1, std::numeric_limits<int>::max());
    dusk::audio::PlanarBuffer mixBuf;
    if (! mixBuf.setSize (chs, totalSamples))
        return false;   // join spans more audio than one buffer can hold

    // A region that cannot be read aborts the join with the regions unchanged;
    // no output file exists yet, so there is nothing to clean up.
    JoinedFades outerFades;
    if (! mixRegionsAsPlayed (beforeRegions, mixBuf, outerFades))
        return false;

    auto takesDir = session.getSessionDirectory().getChildFile ("takes");
    if (! takesDir.exists())
    {
        const auto res = takesDir.createDirectory();
        if (res.failed()) return false;
    }
    auto outFile = takesDir.getNonexistentChildFile (
        beforeRegions.front().file.getFileNameWithoutExtension() + "-joined",
        ".wav", false);
    dusk::audio::WriteSpec writeSpec;
    writeSpec.sampleRate    = sr;
    writeSpec.numChannels   = chs;
    writeSpec.bitsPerSample = bits;
    writeSpec.format        = dusk::audio::WriteSpec::Format::Wav;
    auto writer = dusk::audio::FileWriter::create (audioPath (outFile), writeSpec);
    if (writer == nullptr) { outFile.deleteFile(); return false; }
    if (! writer->write (mixBuf.data(), chs, totalSamples) || ! writer->flush())
    {
        writer.reset();
        outFile.deleteFile();
        return false;
    }
    writer.reset();

    AudioRegion merged = beforeRegions.front();
    merged.file            = outFile;
    merged.timelineStart   = firstStart;
    merged.sourceOffset    = 0;
    merged.lengthInSamples = totalLen;
    merged.numChannels     = chs;
    merged.fadeInSamples   = outerFades.fadeInSamples;
    merged.fadeInShape     = outerFades.fadeInShape;
    merged.fadeInAuto      = outerFades.fadeInAuto;
    merged.fadeOutSamples  = outerFades.fadeOutSamples;
    merged.fadeOutShape    = outerFades.fadeOutShape;
    merged.fadeOutAuto     = outerFades.fadeOutAuto;
    merged.takeId          = 0;
    merged.reversedFrom.reset();
    // Gain, mute and every fade but the two above are baked into the
    // rendered file.
    merged.gainDb          = 0.0f;
    merged.muted           = false;

    const int mergedIdx = eraseJoinedAndGetMergedSlot (regs, indices, sortedDesc);
    if (mergedIdx < 0)
    {
        outFile.deleteFile();
        return false;
    }
    resultInsertedAt = mergedIdx;
    regs[(size_t) resultInsertedAt] = merged;
    refreshPlayback (engine, trackIdx);
    return true;
}

bool JoinRegionsAction::undo()
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks) return false;
    if (frozenLocked (session, trackIdx)) return false;
    if (resultInsertedAt < 0) return false;
    auto& regs = session.track (trackIdx).regions;
    if (resultInsertedAt >= (int) regs.size()) return false;

    // Pair every original index with its captured region snapshot, sort by
    // ASCENDING numeric index, and re-insert in that order. `indices` is
    // sorted by timelineStart (set in the ctor); using timeline order here
    // would shift later inserts off-by-N every time an earlier insert
    // landed past a low-numbered slot.
    std::vector<std::pair<int, AudioRegion>> pairs;
    pairs.reserve (indices.size());
    for (size_t i = 0; i < indices.size() && i < beforeRegions.size(); ++i)
        pairs.emplace_back (indices[i], beforeRegions[i]);
    std::sort (pairs.begin(), pairs.end(),
                [] (const auto& a, const auto& b) { return a.first < b.first; });

    regs.erase (regs.begin() + resultInsertedAt);
    for (const auto& [idx, reg] : pairs)
    {
        if (idx < 0 || idx > (int) regs.size()) return false;
        regs.insert (regs.begin() + idx, reg);
    }
    refreshPlayback (engine, trackIdx);
    return true;
}

bool MidiMergePassAction::apply (bool forward)
{
    TrackSlotMask tracks {};
    for (const auto& diff : diffs)
    {
        if (diff.trackIndex < 0 || diff.trackIndex >= Session::kNumTracks
            || frozenLocked (session, diff.trackIndex)) return false;
    }
    for (const auto& diff : diffs)
    {
        session.track (diff.trackIndex).midiRegions.mutate (
            [&diff, forward] (std::vector<MidiRegion>& regions)
            { regions = forward ? diff.after : diff.before; }, diff.capture);
        tracks[(std::size_t) diff.trackIndex] = true;
    }
    refreshPlayback (engine, tracks);
    return ! diffs.empty();
}

RecordCommitAction::RecordCommitAction (Session& s, AudioEngine& e,
                                          std::vector<TrackDiff> d)
    : session (s), engine (e), diffs (std::move (d)) {}

bool RecordCommitAction::perform()
{
    // The first perform() is the UndoManager's bookkeeping replay of
    // the commit RecordManager already applied to session state - no
    // need to write the after-state again. Subsequent calls (redo
    // after an undo) actually mutate state.
    if (! firstPerformDone)
    {
        firstPerformDone = true;
        return true;
    }
    for (const auto& d : diffs)
        if (d.trackIndex < 0 || d.trackIndex >= Session::kNumTracks
            || frozenLocked (session, d.trackIndex)) return false;
    for (const auto& d : diffs)
    {
        session.track (d.trackIndex).regions = d.audioAfter;
        applyTakeChange (session.track (d.trackIndex).takes, d.takesBefore, d.takesAfter);
        session.track (d.trackIndex).midiRegions.mutate (
            [&d] (std::vector<MidiRegion>& mregs) { mregs = d.midiAfter; });
    }
    TrackSlotMask tracks {};
    for (const auto& d : diffs)
        if (d.trackIndex >= 0 && d.trackIndex < Session::kNumTracks)
            tracks[(std::size_t) d.trackIndex] = true;
    refreshPlayback (engine, tracks);
    return true;
}

bool RecordCommitAction::undo()
{
    for (const auto& d : diffs)
        if (d.trackIndex < 0 || d.trackIndex >= Session::kNumTracks
            || frozenLocked (session, d.trackIndex)) return false;
    for (const auto& d : diffs)
    {
        session.track (d.trackIndex).regions = d.audioBefore;
        applyTakeChange (session.track (d.trackIndex).takes, d.takesAfter, d.takesBefore);
        session.track (d.trackIndex).midiRegions.mutate (
            [&d] (std::vector<MidiRegion>& mregs) { mregs = d.midiBefore; });
    }
    endAuditionOfMissingTake (session);
    TrackSlotMask tracks {};
    for (const auto& d : diffs)
        if (d.trackIndex >= 0 && d.trackIndex < Session::kNumTracks)
            tracks[(std::size_t) d.trackIndex] = true;
    refreshPlayback (engine, tracks);
    return true;
}

// ReverseRegionAction

ReverseRegionAction::ReverseRegionAction (Session& s, AudioEngine& e,
                                            int t, int idx)
    : session (s), engine (e), trackIdx (t), regionIdx (idx)
{}

bool ReverseRegionAction::perform()
{
    if (! indexValid (session, trackIdx, regionIdx)) return false;
    if (frozenLocked (session, trackIdx)) return false;
    if (session.track (trackIdx).regions[(size_t) regionIdx].locked) return false;   // locked region

    // First perform renders the reversed WAV + captures before/after; redo just
    // re-applies the captured after-state. A region already playing a reversed
    // render goes back to the audio it reversed, with nothing rendered.
    if (! firstPerformDone)
    {
        beforeState = session.track (trackIdx).regions[(size_t) regionIdx];
        if (auto forward = forwardOfReversed (beforeState);
            forward && std::filesystem::exists (audioPath (forward->file)))
        {
            if (findTake (session.track (trackIdx), forward->takeId) == nullptr)
                forward->takeId = 0;
            afterState = std::move (*forward);
            firstPerformDone = true;
        }
    }
    if (! firstPerformDone)
    {
        auto rdr = dusk::audio::FileReader::open (audioPath (beforeState.file));
        if (rdr == nullptr) return false;

        // Bound the channel count: corrupt session data could carry a wild
        // numChannels and blow up the buffer allocation. Cap to 1-2 (the app is
        // stereo-max) and to what the reader actually has.
        const int readerChannels = rdr->info().numChannels;
        const int chs = std::clamp ((int) beforeState.numChannels,
                                     1, std::max (1, std::min (2, readerChannels)));
        const std::int64_t len = std::clamp<std::int64_t> (
            beforeState.lengthInSamples, 1, std::numeric_limits<int>::max());
        const double sr   = rdr->info().sampleRate;
        const int    bits = std::max (16, rdr->info().bitsPerSample);

        auto takesDir = session.getSessionDirectory().getChildFile ("takes");
        if (! takesDir.exists() && takesDir.createDirectory().failed()) return false;
        auto outFile = takesDir.getNonexistentChildFile (
            beforeState.file.getFileNameWithoutExtension() + "-reversed", ".wav", false);
        dusk::audio::WriteSpec writeSpec;
        writeSpec.sampleRate    = sr;
        writeSpec.numChannels   = chs;
        writeSpec.bitsPerSample = bits;
        writeSpec.format        = dusk::audio::WriteSpec::Format::Wav;
        auto writer = dusk::audio::FileWriter::create (audioPath (outFile), writeSpec);
        if (writer == nullptr) { outFile.deleteFile(); return false; }

        // Stream the source tail-first in bounded chunks: read the chunk ending
        // at `remaining`, reverse each channel, append it. This reverses the
        // whole region without ever holding it all in RAM, and a failed read or
        // write aborts + discards the partial file instead of committing garbage.
        constexpr int kChunk = 1 << 16;   // 64k frames per chunk
        dusk::audio::PlanarBuffer chunk;
        if (! chunk.setSize (chs, kChunk))
        {
            writer.reset();
            outFile.deleteFile();
            return false;
        }
        std::int64_t remaining = len;
        bool ioOk = true;
        while (remaining > 0)
        {
            const int n = (int) std::min ((std::int64_t) kChunk, remaining);
            chunk.clear();
            if (rdr->read (chunk.data(), chs,
                           beforeState.sourceOffset + (remaining - n), n) != n)
            { ioOk = false; break; }
            for (int c = 0; c < chs; ++c)
                std::reverse (chunk.channel (c), chunk.channel (c) + n);
            if (! writer->write (chunk.data(), chs, n))
            { ioOk = false; break; }
            remaining -= n;
        }
        if (ioOk && ! writer->flush()) ioOk = false;
        writer.reset();   // close the file before any delete
        if (! ioOk) { outFile.deleteFile(); return false; }

        afterState = beforeState;
        afterState.file            = outFile;
        afterState.sourceOffset    = 0;
        afterState.lengthInSamples = len;
        afterState.numChannels     = chs;
        swapFadeEnds (afterState);
        afterState.takeId = 0;
        afterState.reversedFrom = AudioRegion::ReverseSource { outFile, beforeState.file, beforeState.sourceOffset,
                                                               len, beforeState.takeId };
        firstPerformDone = true;
    }

    if (! indexValid (session, trackIdx, regionIdx)) return false;
    session.track (trackIdx).regions[(size_t) regionIdx] = afterState;
    refreshPlayback (engine, trackIdx);
    return true;
}

bool ReverseRegionAction::undo()
{
    if (! indexValid (session, trackIdx, regionIdx)) return false;
    if (frozenLocked (session, trackIdx)) return false;
    session.track (trackIdx).regions[(size_t) regionIdx] = beforeState;
    refreshPlayback (engine, trackIdx);
    return true;
}

SetTempoMapAction::SetTempoMapAction (AudioEngine& e,
                                        std::vector<TempoPoint> b,
                                        std::vector<TempoPoint> a)
    : engine (e), before (std::move (b)), after (std::move (a)) {}

bool SetTempoMapAction::perform() { engine.setTempoPoints (after);  return true; }
bool SetTempoMapAction::undo()    { engine.setTempoPoints (before); return true; }

AutomationLaneEditAction::AutomationLaneEditAction (Session& s, int t, int p,
                                                      std::vector<AutomationPoint> b,
                                                      std::vector<AutomationPoint> a)
    : session (s), trackIdx (t), paramIdx (p),
      before (std::move (b)), after (std::move (a)) {}

bool AutomationLaneEditAction::apply (const std::vector<AutomationPoint>& pts)
{
    if (trackIdx < 0 || trackIdx >= Session::kNumTracks
        || paramIdx < 0 || paramIdx >= kNumAutomationParams)
        return false;
    auto& trk = session.track (trackIdx);
    // Atomic publish: the audio thread reads this lane lock-free in Read/Touch
    // mode, so undo/redo (which can fire mid-playback) must swap the whole
    // vector, not mutate it in place. The publish IS the release the audio
    // thread's acquire-load pairs with; no separate mode re-store needed.
    trk.automationLanes[(size_t) paramIdx].publishPoints (pts);
    return true;
}

bool AutomationLaneEditAction::perform() { return apply (after); }
bool AutomationLaneEditAction::undo()    { return apply (before); }
} // namespace duskstudio
