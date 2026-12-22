#pragma once

#include <scintillaquick/scintillaquick_item.h>
#include <QHash>
#include <QVector>
#include <optional>

namespace miacode::ui {

// Scintilla owns document storage and undo. This adapter retains one document
// reference and viewport per difficulty, and projects UTF-16 service offsets.
class ScintillaDocumentAdapter
{
public:
    explicit ScintillaDocumentAdapter(ScintillaQuick_item& editor);
    ~ScintillaDocumentAdapter();
    void activate(const QString& scope, const QString& text);
    void clear();
    void drop(const QString& scope);
    void refresh();
    void undo();
    void redo();
    void rememberRedoSelection(int anchor, int caret);
    void applyChange(int positionUtf16, int removedUtf16, const QString& inserted);
    int lineCount() const { return editor_.send(SCI_GETLINECOUNT); }
    int lineStart(int line) const { return editor_.send(SCI_INDEXPOSITIONFROMLINE, line, SC_LINECHARACTERINDEX_UTF16); }
    int lineAt(int position) const;
    void captureViewport();
    bool restoreViewport();
    int bytePosition(int utf16) const;
    int utf16Position(int byte) const;
    const QString& text() const { return text_; }
    const QString& scope() const { return scope_; }

private:
    struct Selection {
        int anchor;
        int caret;
    };
    struct HistorySelection {
        Selection selection;
        bool forRedo;
    };
    struct Document {
        sptr_t pointer = 0;
        int anchor = 0;
        int caret = 0;
        int topPosition = 0;
        int xOffset = 0;
        QHash<int, HistorySelection> historySelections;
    };
    void saveViewport();
    void restoreHistorySelection();
    void preparePositionIndex() const;
    struct PositionCheckpoint {
        int utf16 = 0;
        int byte = 0;
    };
    mutable QVector<PositionCheckpoint> positionIndex_;
    mutable bool positionIndexValid_ = false;
    ScintillaQuick_item& editor_;
    QHash<QString, Document> documents_;
    QString scope_;
    QString text_;
    bool viewportPending_ = false;
    QMetaObject::Connection undoSelectionConnection_;
    std::optional<Selection> selectionToRestore_;
    // Positive container tokens belong to touch-authoring preview anchors.
    int nextSelectionToken_ = -1;
};
}
