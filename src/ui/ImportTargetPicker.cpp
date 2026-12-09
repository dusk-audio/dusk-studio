#include "ImportTargetPicker.h"
#include "DuskAlerts.h"
#include "../foundation/Text.h"

#include <algorithm>
#include <cmath>

namespace duskstudio
{
namespace
{
constexpr int kRowH        = 36;
constexpr int kRowGap      = 2;
constexpr int kListPad     = 8;
constexpr int kFooterH     = 44;
constexpr int kHeaderH     = 76;
constexpr int kPanelW      = 640;
constexpr int kPanelH      = 560;

enum class Bucket : int { MatchEmpty = 0, MatchOccupied = 1, SwitchEmpty = 2, SwitchOccupied = 3 };

struct SortRecord
{
    int    trackIndex;
    Bucket bucket;
};

Bucket bucketFor (const Track::Mode trackMode, int numRegions, const Track::Mode wanted)
{
    if (trackMode == wanted)
        return numRegions == 0 ? Bucket::MatchEmpty : Bucket::MatchOccupied;
    return numRegions == 0 ? Bucket::SwitchEmpty : Bucket::SwitchOccupied;
}

bool switchesMode (Bucket b) { return b == Bucket::SwitchEmpty || b == Bucket::SwitchOccupied; }

// Switching a track that already holds regions changes what that track is, so
// that choice is left to the user.
bool recommendable (Bucket b) { return b != Bucket::SwitchOccupied; }

// Every region the track holds, whatever the file is: a switched track keeps
// both kinds.
int regionsOn (const Track& t)
{
    return (int) t.regions.size() + (int) t.midiRegions.current().size();
}

std::string trackDisplayName (const Track& t, int idx)
{
    const auto raw = dusk::text::trim (t.name);
    const auto number = std::to_string (idx + 1);
    if (raw.empty() || raw == number)
        return "Trk " + number;
    return raw;
}

juce::String modeBadgeText (Track::Mode m)
{
    switch (m)
    {
        case Track::Mode::Mono:   return juce::String ("[Mono]");
        case Track::Mode::Stereo: return juce::String ("[Stereo]");
        case Track::Mode::Midi:   return juce::String ("[MIDI]");
    }
    return juce::String ("[?]");
}

juce::String summaryLine (const ImportTargetPicker::FileSummary& s)
{
    // Middle dots are UTF-8 multibyte - they must go through CharPointer_UTF8.
    // juce::String (const char*) reads bytes as single characters, so a plain
    // literal renders the classic mojibake ("Â·", GH issue #27).
    if (s.isMidi)
    {
        return juce::String (juce::CharPointer_UTF8 ("MIDI \xc2\xb7 "))
             + juce::String (s.numMidiNotes)
             + juce::String (juce::CharPointer_UTF8 (" notes \xc2\xb7 "))
             + juce::String ((int) std::llround ((double) s.lengthTicks
                                                  / (double) kMidiTicksPerQuarter))
             + juce::String (" beats");
    }
    const double seconds = (s.sampleRate > 0.0)
                              ? (double) s.lengthSamples / s.sampleRate
                              : 0.0;
    const auto khz = juce::String ((int) std::llround (s.sampleRate / 1000.0));
    const auto chs = s.numChannels == 2 ? juce::String ("stereo") : juce::String ("mono");
    return khz + juce::String (juce::CharPointer_UTF8 (" kHz \xc2\xb7 ")) + chs
         + juce::String (juce::CharPointer_UTF8 (" \xc2\xb7 "))
         + juce::String (seconds, 1) + juce::String (" s");
}
} // namespace

struct ImportTargetPicker::Row final : public juce::Component
{
    Row (ImportTargetPicker& ownerRef, int indexInList)
        : owner (ownerRef), listIndex (indexInList)
    {
        setInterceptsMouseClicks (true, false);
    }

    void paint (juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().toFloat();
        const bool selected   = (owner.selectedRowIdx == listIndex);
        const bool muted      = switchesMode (bucket);

        // Selection background.
        if (selected)
        {
            g.setColour (juce::Colour (0xff35404a));
            g.fillRoundedRectangle (bounds, 3.0f);
        }

        // Colour swatch on the left.
        auto swatch = bounds.removeFromLeft (5.0f).reduced (0.5f, 5.0f);
        g.setColour (juce::Colour (colour).withAlpha (muted ? 0.5f : 1.0f));
        g.fillRoundedRectangle (swatch, 1.5f);

        auto body = bounds.reduced (8.0f, 4.0f);

        const auto fg     = muted ? juce::Colour (0xff707078) : juce::Colour (0xffe0e0e4);
        const auto fgDim  = muted ? juce::Colour (0xff505058) : juce::Colour (0xffa0a0a8);

        g.setFont (juce::Font (juce::FontOptions (13.0f, juce::Font::bold)));
        g.setColour (fg);
        const auto nameArea = body.removeFromLeft (160.0f);
        g.drawText (displayName, nameArea, juce::Justification::centredLeft, true);

        g.setFont (juce::Font (juce::FontOptions (11.0f)));
        g.setColour (fgDim);
        const auto badgeArea = body.removeFromLeft (70.0f);
        g.drawText (badgeText, badgeArea, juce::Justification::centredLeft, false);

        const auto occArea = body.removeFromLeft (90.0f);
        g.drawText (occupancy, occArea, juce::Justification::centredLeft, false);

        if (recommended)
        {
            const auto pill = body.removeFromLeft (104.0f).reduced (2.0f, 6.0f);
            g.setColour (juce::Colour (0xff2a5a3a));
            g.fillRoundedRectangle (pill, 3.0f);
            g.setColour (juce::Colours::white);
            g.setFont (juce::Font (juce::FontOptions (10.5f, juce::Font::bold)));
            g.drawText ("RECOMMENDED", pill, juce::Justification::centred, false);
            body.removeFromLeft (6.0f);
        }
        if (showsHint())
        {
            g.setColour (juce::Colour (0xffd0a060));
            g.setFont (juce::Font (juce::FontOptions (11.0f)));
            g.drawText (mismatchHint, body, juce::Justification::centredLeft, true);
        }
    }

    bool showsHint() const { return mismatchHint.isNotEmpty(); }

    void mouseDown (const juce::MouseEvent&) override
    {
        owner.selectRow (listIndex);
    }

    void mouseDoubleClick (const juce::MouseEvent&) override
    {
        owner.selectRow (listIndex);
        owner.commitSelection();
    }

    ImportTargetPicker& owner;
    int listIndex = -1;
    int trackIndex = 0;
    Bucket bucket = Bucket::SwitchOccupied;
    bool recommended = false;
    std::uint32_t colour = 0;
    juce::String displayName;
    juce::String badgeText;
    juce::String occupancy;
    juce::String mismatchHint;
};

ImportTargetPicker::ImportTargetPicker (Session& s,
                                            FileSummary fileSummary,
                                            std::int64_t timelineStartSamples,
                                            double      sampleRate,
                                            float       bpm,
                                            int         bpb,
                                            int         displayMode,
                                            int         preferredTrackIndex,
                                            std::function<void (int, std::optional<Track::Mode>)> commit,
                                            std::function<void()> cancel)
    : session (s),
      summary (std::move (fileSummary)),
      timelineStart (timelineStartSamples),
      sessionSampleRate (sampleRate),
      sessionBpm (bpm),
      beatsPerBar (bpb),
      timeDisplayMode (displayMode),
      preferredTrack (preferredTrackIndex),
      onCommit (std::move (commit)),
      onCancel (std::move (cancel))
{
    headerTitle.setText (summary.file.getFileName(), juce::dontSendNotification);
    headerTitle.setColour (juce::Label::textColourId, juce::Colours::white);
    headerTitle.setFont (juce::Font (juce::FontOptions (15.0f, juce::Font::bold)));
    addAndMakeVisible (headerTitle);

    headerSubtitle.setText (summaryLine (summary), juce::dontSendNotification);
    headerSubtitle.setColour (juce::Label::textColourId, juce::Colour (0xffb0b0b8));
    headerSubtitle.setFont (juce::Font (juce::FontOptions (12.0f)));
    addAndMakeVisible (headerSubtitle);

    const auto placeAtText = juce::String ("Place at ")
                              + duskstudio::formatSamplePosition (
                                  timelineStart, sessionSampleRate, sessionBpm,
                                  beatsPerBar,
                                  (TimeDisplayMode) timeDisplayMode);
    headerPlaceAt.setText (placeAtText, juce::dontSendNotification);
    headerPlaceAt.setColour (juce::Label::textColourId, juce::Colour (0xff909094));
    headerPlaceAt.setFont (juce::Font (juce::FontOptions (11.0f)));
    addAndMakeVisible (headerPlaceAt);

    buildRows (preferredTrack);

    listViewport.setViewedComponent (&listContainer, false);
    listViewport.setScrollBarsShown (true, false);
    addAndMakeVisible (listViewport);

    cancelButton.onClick = [this] { if (onCancel) onCancel(); };
    importButton.onClick = [this] { commitSelection(); };
    importButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff2a5a3a));
    importButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    addAndMakeVisible (cancelButton);
    addAndMakeVisible (importButton);

    // setSize last - all children + listContainer rows are now created
    // and addAndMakeVisible'd, so the resized() that setSize fires lays
    // everything out. EmbeddedModal::show resizes the panel only on a host
    // too small for it, and setBounds with no size change doesn't trigger
    // resized() - meaning rows would never be positioned if setSize ran at
    // the top of the ctor.
    setSize (kPanelW, kPanelH);
}

ImportTargetPicker::~ImportTargetPicker() = default;

void ImportTargetPicker::buildRows (int trackToSelect)
{
    rows.clear();
    selectedRowIdx = -1;

    std::vector<SortRecord> records;
    records.reserve (Session::kNumTracks);
    for (int i = 0; i < Session::kNumTracks; ++i)
    {
        const auto& t = session.track (i);
        const auto mode = (Track::Mode) t.mode.load (std::memory_order_relaxed);
        records.push_back ({ i, bucketFor (mode, regionsOn (t), summary.trackMode()) });
    }
    std::stable_sort (records.begin(), records.end(),
        [] (const SortRecord& a, const SortRecord& b)
        {
            if (a.bucket != b.bucket) return (int) a.bucket < (int) b.bucket;
            return a.trackIndex < b.trackIndex;
        });

    rows.reserve (records.size());
    for (size_t r = 0; r < records.size(); ++r)
    {
        const auto rec = records[r];
        const auto& t = session.track (rec.trackIndex);
        const auto mode = (Track::Mode) t.mode.load (std::memory_order_relaxed);
        const int regionCount = regionsOn (t);

        auto row = std::make_unique<Row> (*this, (int) r);
        row->trackIndex  = rec.trackIndex;
        row->bucket      = rec.bucket;
        row->colour      = t.colour;
        row->displayName = trackDisplayName (t, rec.trackIndex);
        row->badgeText   = modeBadgeText (mode);
        row->occupancy   = regionCount == 0
                              ? juce::String ("empty")
                              : juce::String (regionCount)
                                  + (regionCount == 1 ? juce::String (" region")
                                                       : juce::String (" regions"));
        if (switchesMode (rec.bucket))
        {
            const auto target = summary.isMidi
                                  ? juce::String ("MIDI")
                                  : (summary.numChannels == 2
                                          ? juce::String ("Stereo")
                                          : juce::String ("Mono"));
            row->mismatchHint = juce::String (juce::CharPointer_UTF8 ("\xe2\x86\x90 will switch to "))
                              + target;
        }
        listContainer.addAndMakeVisible (row.get());
        rows.push_back (std::move (row));
    }

    if (rows.empty())
        return;

    // The track the file was dropped on stays selected so Import goes where the
    // user aimed, but it takes the recommendation only when the picker would
    // recommend such a track at all.
    int preferredRowIdx = -1;
    for (size_t i = 0; i < rows.size(); ++i)
    {
        if (rows[i]->trackIndex == preferredTrack)
            preferredRowIdx = (int) i;
        if (rows[i]->trackIndex == trackToSelect)
            selectedRowIdx = (int) i;
    }

    int recommendedRowIdx = -1;
    if (preferredRowIdx >= 0 && recommendable (rows[(size_t) preferredRowIdx]->bucket))
        recommendedRowIdx = preferredRowIdx;
    else if (recommendable (rows.front()->bucket))
        recommendedRowIdx = 0;
    if (recommendedRowIdx >= 0)
        rows[(size_t) recommendedRowIdx]->recommended = true;

    if (selectedRowIdx < 0)
        selectedRowIdx = std::max (recommendedRowIdx, 0);
}

void ImportTargetPicker::refresh()
{
    const bool anySelected = selectedRowIdx >= 0 && selectedRowIdx < (int) rows.size();
    buildRows (anySelected ? rows[(size_t) selectedRowIdx]->trackIndex : preferredTrack);
    resized();
    repaint();
}

// A dropped-on track the picker does not recommend sorts near the bottom, and
// a host too short for the whole panel shrinks the list, yet Import goes to
// the selected row wherever it is.
void ImportTargetPicker::keepSelectedRowInView()
{
    if (selectedRowIdx < 0 || selectedRowIdx >= (int) rows.size()) return;
    const auto row = rows[(size_t) selectedRowIdx]->getBounds();
    const auto view = listViewport.getViewArea();
    if (row.getY() < view.getY())
        listViewport.setViewPosition (0, std::max (0, row.getY() - kListPad));
    else if (row.getBottom() > view.getBottom())
        listViewport.setViewPosition (0, row.getBottom() + kListPad - view.getHeight());
}

void ImportTargetPicker::selectRow (int index)
{
    if (index < 0 || index >= (int) rows.size()) return;
    selectedRowIdx = index;
    for (auto& r : rows) r->repaint();
}

void ImportTargetPicker::commitSelection()
{
    if (selectedRowIdx < 0 || selectedRowIdx >= (int) rows.size()) return;
    const int trackIndex = rows[(size_t) selectedRowIdx]->trackIndex;

    // The track's mode as it is now, not as its row was drawn: an undo may
    // have changed it since.
    const auto currentMode = (Track::Mode) session.track (trackIndex).mode.load (std::memory_order_relaxed);
    const Track::Mode newMode = summary.trackMode();
    if (currentMode == newMode)
    {
        if (onCommit) onCommit (trackIndex, std::nullopt);
        return;
    }

    // Mode-flip needed (e.g. dropping a MIDI file on an audio track,
    // or vice versa). Explicit confirm so the user doesn't silently
    // discover their track changed mode after the fact.
    auto modeName = [] (Track::Mode m) -> juce::String
    {
        switch (m)
        {
            case Track::Mode::Midi:   return "MIDI";
            case Track::Mode::Stereo: return "Stereo";
            case Track::Mode::Mono:   default: return "Mono";
        }
    };

    auto* host = getTopLevelComponent();
    if (host == nullptr) host = this;

    const auto title   = juce::String ("Switch track to ") + modeName (newMode) + "?";
    const auto message = juce::String ("Track ") + juce::String (trackIndex + 1)
                       + " is currently in " + modeName (currentMode)
                       + " mode. Importing this " + (summary.isMidi ? "MIDI" : "audio")
                       + " file will switch the track to "
                       + modeName (newMode) + " mode. Proceed?";

    juce::Component::SafePointer<juce::Component> safeHost (host);
    auto commitCb = onCommit;
    showDuskConfirm (*host, title, message,
                       /*primary*/   "Switch",
                       /*onPrimary*/ [safeHost, trackIndex, commitCb, newMode]
                       {
                           if (safeHost.getComponent() == nullptr) return;
                           if (commitCb) commitCb (trackIndex, newMode);
                       },
                       /*secondary*/   "Cancel",
                       /*onSecondary*/ {});
}

std::vector<std::string> ImportTargetPicker::rowsForScenario() const
{
    std::vector<std::string> result;
    for (const auto& row : rows)
        result.push_back (std::to_string (row->trackIndex + 1) + "\t" + row->occupancy.toStdString()
                          + "\t" + (row->recommended ? "RECOMMENDED" : "-")
                          + "\t" + (row->showsHint() ? row->mismatchHint.toStdString() : std::string ("-"))
                          + "\t" + (row->listIndex == selectedRowIdx ? "selected" : "-")
                          + "\t" + (listViewport.getViewArea().contains (row->getBounds()) ? "in view" : "-"));
    return result;
}

void ImportTargetPicker::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xff1a1a20));
}

void ImportTargetPicker::resized()
{
    auto bounds = getLocalBounds().reduced (12, 10);

    // Header.
    {
        auto header = bounds.removeFromTop (kHeaderH);
        headerTitle.setBounds    (header.removeFromTop (22));
        headerSubtitle.setBounds (header.removeFromTop (18));
        headerPlaceAt.setBounds  (header.removeFromTop (16));
    }
    bounds.removeFromTop (6);

    // Footer.
    auto footer = bounds.removeFromBottom (kFooterH);
    {
        auto row = footer.reduced (0, 8);
        importButton.setBounds (row.removeFromRight (110).reduced (2));
        row.removeFromRight (8);
        cancelButton.setBounds (row.removeFromRight (90).reduced (2));
    }
    bounds.removeFromBottom (4);

    listViewport.setBounds (bounds);
    int y = kListPad;
    const int rowW = bounds.getWidth() - 18;   // leave room for scrollbar
    for (auto& rPtr : rows)
    {
        rPtr->setBounds (0, y, rowW, kRowH);
        y += kRowH + kRowGap;
    }
    listContainer.setSize (rowW, std::max (y + kListPad, bounds.getHeight()));
    keepSelectedRowInView();
}
} // namespace duskstudio
