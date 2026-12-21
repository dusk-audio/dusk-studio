#pragma once

#include "NotepadDocument.h"
#include "NotepadEditorCore.h"
#include "NotepadTheme.h"

#include <DearImGui.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio
{
// The notepad's editor: wrapping, caret, selection, input and painting over the
// document projection. Every text mutation goes through that projection, so the
// Markdown source stays authoritative.
class NotepadEditor final
{
public:
    struct Fonts
    {
        ImFont* body = nullptr;
        ImFont* bold = nullptr;
        ImFont* italic = nullptr;
        ImFont* boldItalic = nullptr;
        ImFont* mono = nullptr;
    };

    NotepadEditor (NotepadDocument& documentToEdit, notepad::UndoStack& undoHistory);
    NotepadEditor (const NotepadEditor&) = delete;
    NotepadEditor& operator= (const NotepadEditor&) = delete;

    std::function<void()> onDocumentChanged;
    std::function<void (const std::string&)> onLinkActivated;
    std::function<void()> onUndoRequested;
    std::function<void()> onRedoRequested;

    void setFonts (const Fonts& value);

    // Adopts the document as it stands now - used on open and history restore,
    // and whenever an edit was refused by the model. Any open chord slot is
    // discarded: its anchor belongs to the projection being replaced.
    void reset (NotepadDocument::Selection value);
    void setSelection (NotepadDocument::Selection value);
    NotepadDocument::Selection selection() const noexcept;
    void requestFocus() noexcept { focusRequested = true; }

    void draw (float bodySize, const notepad::Palette& theme);

    void applyInlineStyle (NotepadDocument::InlineStyle style);
    void applyBlockStyle (NotepadDocument::BlockStyle style);

    // Opens the chord slot, seeded with the chord already anchored there.
    // Without an anchor the slot lands on the word at the caret, so a chord
    // sits over the first letter of the syllable it names. Enter commits, Esc
    // cancels, an empty name removes the chord.
    void beginChordEntry (std::optional<std::size_t> anchor = {});
    // Settles an open slot the way Enter would, discarding a draft that
    // resolves to no chord. Every entry point that mutates the document calls
    // this first: chordAnchor points into the projection the slot was opened
    // against, and an edit under it would land the chord somewhere else.
    void closeChordEntry();
    void insertSectionMarker (const std::string& label);
    void removeSectionMarker();
    bool chordEntryActive() const noexcept { return chordEditing; }
    bool cycleChordCandidate (int direction);
    bool acceptChordCandidate();
    // Keeps the document's accidental preference stable across a round trip.
    void transposeChords (int semitones);
    bool inlineStyleActive (NotepadDocument::InlineStyle style) const;
    NotepadDocument::BlockStyle blockStyle() const;

private:
    struct StickyStyle
    {
        bool active = false;
        bool bold = false;
        bool italic = false;
        bool code = false;
    };

    ImFont* fontForStyle (NotepadDocument::TextStyle style,
                          NotepadDocument::BlockStyle block) const noexcept;
    float measureRange (std::size_t begin, std::size_t end, float fontSize,
                        NotepadDocument::BlockStyle block) const;

    void ensureLayout (float width, float bodySize);
    // Closes a mutation: exactly one call per edit, after every model operation
    // that edit performs.
    void documentMutated();
    notepad::Snapshot snapshot() const;

    void moveCaret (std::size_t offset, bool extend, bool preferRowEnd = false);
    void moveVertical (int direction, bool extend, float bodySize);
    void movePage (int direction, bool extend, float viewportHeight, float bodySize);
    void selectAll();
    void keepCaretVisible (float viewportHeight, float bodySize);

    // Applies the edit and records it; the caller owns the closing
    // documentMutated() so post-edit model work joins the same notification.
    bool replaceRange (std::size_t start, std::size_t end, const std::string& insert,
                       notepad::EditKind kind);
    void insertText (const std::string& value);
    void insertNewline();
    void deleteBackward (bool wholeWord);
    void deleteForward (bool wholeWord);
    void toggleTaskLine (std::size_t lineStart);
    void toggleSticky (NotepadDocument::InlineStyle style);
    void applyStickyStyles (NotepadDocument::Selection inserted);
    bool& stickyValue (NotepadDocument::InlineStyle style) noexcept;

    void handleMouse (ImVec2 frameMin, ImVec2 frameMax, bool hovered, float bodySize);
    void handleKeyboard (float viewportHeight, float bodySize);
    // Consumes input while the chord slot is open. Returns false once it has
    // closed, so the same frame's remaining keys reach the text editor.
    bool handleChordEntry();
    void commitChordEntry();
    void clearChordSlot();
    void repeatPreviousChord();
    std::size_t chordAnchorAtCaret() const;
    void refreshChordCandidates();
    std::vector<const std::string*> matchingChordCandidates() const;
    const std::string* selectedChordCandidate() const;
    notepad::LabelWidthFn chordLabelWidth (float chordSize) const;
    void render (ImVec2 frameMin, ImVec2 frameMax, float bodySize, bool active, const notepad::Palette& theme) const;

    std::size_t hitTest (ImVec2 position, ImVec2 frameMin, float bodySize) const;
    void resetBlink();

    NotepadDocument& document;
    notepad::UndoStack& history;
    notepad::MeasureFn measure;
    notepad::Layout layout;
    Fonts fonts;
    StickyStyle sticky;

    std::size_t caret = 0;
    std::size_t anchor = 0;
    std::size_t chordAnchor = 0;
    std::string chordDraft;
    std::vector<std::string> chordCandidates;
    std::size_t chordCandidateIndex = 0;
    bool chordSuggestionAccepted = false;
    bool chordEditing = false;
    float desiredX = -1.0f;
    float scrollY = 0.0f;
    float layoutWidth = -1.0f;
    float layoutBodySize = -1.0f;
    double blinkStart = 0.0;
    bool layoutDirty = true;
    bool caretAtRowEnd = false;
    bool scrollToCaret = false;
    bool focusRequested = false;
    bool keepFocus = false;
    bool draggingSelection = false;
    bool draggingScrollbar = false;
};
} // namespace duskstudio
