#include "app/ui/editor/ScintillaDocumentAdapter.h"

#include <algorithm>

namespace miacode::ui {
ScintillaDocumentAdapter::ScintillaDocumentAdapter(ScintillaQuick_item& editor) : editor_(editor)
{
    editor_.send(SCI_ALLOCATELINECHARACTERINDEX, SC_LINECHARACTERINDEX_UTF16);
    refresh();
    undoSelectionConnection_ = QObject::connect(
        &editor_, &ScintillaQuick_item::notificationReceived, &editor_,
        [this](const ScintillaQuick_notification& notification) {
            if (notification.code != Scintilla::Notification::Modified) return;
            auto document = documents_.find(scope_);
            if (document == documents_.end()) return;
            const int flags = int(notification.modificationType);
            if ((flags & SC_MOD_CONTAINER) && (flags & (SC_PERFORMED_UNDO | SC_PERFORMED_REDO))) {
                const auto entry = document->historySelections.constFind(notification.token);
                if (entry != document->historySelections.cend() && entry->forRedo == bool(flags & SC_PERFORMED_REDO))
                    selectionToRestore_ = entry->selection;
            }
            if (!(flags & SC_MOD_BEFOREDELETE) || (flags & (SC_PERFORMED_UNDO | SC_PERFORMED_REDO))
                || !editor_.send(SCI_GETUNDOCOLLECTION)) return;
            const Selection selection{int(editor_.send(SCI_GETANCHOR)), int(editor_.send(SCI_GETCURRENTPOS))};
            if (selection.anchor == selection.caret) return;
            const int token = nextSelectionToken_--;
            document->historySelections.insert(token, {selection, false});
            // Join the native edit group before it collapses the selection.
            editor_.send(SCI_ADDUNDOACTION, token, 0);
        });
}
ScintillaDocumentAdapter::~ScintillaDocumentAdapter()
{
    QObject::disconnect(undoSelectionConnection_);
    for (const auto& document : std::as_const(documents_))
        editor_.send(SCI_RELEASEDOCUMENT, 0, document.pointer);
}

void ScintillaDocumentAdapter::saveViewport()
{
    auto it = documents_.find(scope_);
    if (it == documents_.end()) return;
    it->anchor = editor_.send(SCI_GETANCHOR);
    it->caret = editor_.send(SCI_GETCURRENTPOS);
    it->xOffset = editor_.send(SCI_GETXOFFSET);
}

void ScintillaDocumentAdapter::captureViewport()
{
    auto it = documents_.find(scope_);
    if (it == documents_.end()) return;
    int x = editor_.send(SCI_GETMARGINLEFT);
    for (int margin = 0; margin < editor_.send(SCI_GETMARGINS); ++margin)
        x += editor_.send(SCI_GETMARGINWIDTHN, margin);
    it->topPosition = editor_.send(SCI_POSITIONFROMPOINT, x, 0);
    saveViewport();
}

bool ScintillaDocumentAdapter::restoreViewport()
{
    if (!viewportPending_) return false;
    viewportPending_ = false;
    const auto& document = documents_[scope_];
    const int position = qBound(0, document.topPosition, int(editor_.send(SCI_GETLENGTH)));
    editor_.send(SCI_ENSUREVISIBLE, editor_.send(SCI_LINEFROMPOSITION, position));
    const int row = editor_.send(SCI_GETFIRSTVISIBLELINE)
        + editor_.send(SCI_POINTYFROMPOSITION, 0, position) / editor_.send(SCI_TEXTHEIGHT, 0);
    editor_.scrollVertical(row);
    editor_.send(SCI_SETXOFFSET, document.xOffset);
    return true;
}

void ScintillaDocumentAdapter::activate(const QString& scope, const QString& text)
{
    if (scope_ != scope || !documents_.contains(scope)) {
        saveViewport();
        if (!documents_.contains(scope)) {
            Document document;
            document.pointer = editor_.send(SCI_CREATEDOCUMENT, 0, SC_DOCUMENTOPTION_DEFAULT);
            documents_.insert(scope, document);
        }
        scope_ = scope;
        const auto& document = documents_[scope];
        editor_.send(SCI_SETDOCPOINTER, 0, document.pointer);
        editor_.send(SCI_SETCODEPAGE, SC_CP_UTF8);
        // Match the workspace's LF text for both Return and native paste.
        editor_.send(SCI_SETEOLMODE, SC_EOL_LF);
        if (!(editor_.send(SCI_GETLINECHARACTERINDEX) & SC_LINECHARACTERINDEX_UTF16))
            editor_.send(SCI_ALLOCATELINECHARACTERINDEX, SC_LINECHARACTERINDEX_UTF16);
        refresh();
        if (text_ != text) {
            editor_.sends(SCI_SETTEXT, 0, text.toUtf8().constData());
            editor_.send(SCI_EMPTYUNDOBUFFER);
            documents_[scope_].historySelections.clear();
        }
        const int length = editor_.send(SCI_GETLENGTH);
        editor_.send(SCI_SETSELECTION, qBound(0, document.caret, length), qBound(0, document.anchor, length));
        viewportPending_ = true;
    } else if (text_ != text) {
        saveViewport();
        // Record the changed span so native undo/redo reveal the edit, not the end of the chart.
        const QByteArray before = text_.toUtf8();
        const QByteArray after = text.toUtf8();
        const auto splitsCharacter = [](const QByteArray& bytes, qsizetype position) {
            return position > 0 && position < bytes.size()
                && ((static_cast<unsigned char>(bytes.at(position)) & 0xc0) == 0x80
                    || (bytes.at(position - 1) == '\r' && bytes.at(position) == '\n'));
        };
        qsizetype start = std::mismatch(before.cbegin(), before.cend(), after.cbegin(), after.cend()).first
            - before.cbegin();
        while (splitsCharacter(before, start) || splitsCharacter(after, start)) --start;
        qsizetype beforeEnd = before.size();
        qsizetype afterEnd = after.size();
        while (beforeEnd > start && afterEnd > start && before.at(beforeEnd - 1) == after.at(afterEnd - 1)) {
            --beforeEnd;
            --afterEnd;
        }
        while (splitsCharacter(before, beforeEnd) || splitsCharacter(after, afterEnd)) {
            ++beforeEnd;
            ++afterEnd;
        }
        editor_.send(SCI_BEGINUNDOACTION);
        editor_.send(SCI_SETTARGETSTART, start);
        editor_.send(SCI_SETTARGETEND, beforeEnd);
        editor_.sends(SCI_REPLACETARGET, afterEnd - start, after.constData() + start);
        editor_.send(SCI_ENDUNDOACTION);
        viewportPending_ = true;
    }
}

void ScintillaDocumentAdapter::drop(const QString& scope)
{
    auto it = documents_.find(scope);
    if (it == documents_.end()) return;
    editor_.send(SCI_RELEASEDOCUMENT, 0, it->pointer);
    documents_.erase(it);
    if (scope_ == scope) {
        editor_.send(SCI_SETDOCPOINTER, 0, 0);
        editor_.send(SCI_SETCODEPAGE, SC_CP_UTF8);
        editor_.send(SCI_ALLOCATELINECHARACTERINDEX, SC_LINECHARACTERINDEX_UTF16);
        text_.clear();
        positionIndexValid_ = false;
        scope_.clear();
        viewportPending_ = false;
    }
}

void ScintillaDocumentAdapter::clear()
{
    editor_.send(SCI_SETDOCPOINTER, 0, 0);
    editor_.send(SCI_SETCODEPAGE, SC_CP_UTF8);
    editor_.send(SCI_ALLOCATELINECHARACTERINDEX, SC_LINECHARACTERINDEX_UTF16);
    text_.clear();
    positionIndexValid_ = false;
    for (const auto& document : std::as_const(documents_))
        editor_.send(SCI_RELEASEDOCUMENT, 0, document.pointer);
    documents_.clear();
    scope_.clear();
    viewportPending_ = false;
}

void ScintillaDocumentAdapter::refresh()
{
    const int length = editor_.send(SCI_GETLENGTH);
    QByteArray buffer(length + 1, Qt::Uninitialized);
    editor_.send(SCI_GETTEXT, buffer.size(), reinterpret_cast<sptr_t>(buffer.data()));
    text_ = QString::fromUtf8(buffer.constData(), length);
    positionIndexValid_ = false;
}
void ScintillaDocumentAdapter::undo()
{
    selectionToRestore_.reset();
    editor_.send(SCI_UNDO);
    restoreHistorySelection();
}

void ScintillaDocumentAdapter::redo()
{
    selectionToRestore_.reset();
    editor_.send(SCI_REDO);
    restoreHistorySelection();
}

void ScintillaDocumentAdapter::rememberRedoSelection(int anchor, int caret)
{
    auto document = documents_.find(scope_);
    if (document == documents_.end() || !editor_.send(SCI_GETUNDOCOLLECTION)) return;
    const int token = nextSelectionToken_--;
    document->historySelections.insert(token, {{bytePosition(anchor), bytePosition(caret)}, true});
    editor_.send(SCI_ADDUNDOACTION, token, 0);
}

void ScintillaDocumentAdapter::restoreHistorySelection()
{
    if (selectionToRestore_) {
        editor_.send(SCI_SETSELECTION, selectionToRestore_->caret, selectionToRestore_->anchor);
        editor_.send(SCI_SCROLLCARET);
        selectionToRestore_.reset();
    }
}
int ScintillaDocumentAdapter::lineAt(int position) const
{
    return editor_.send(SCI_LINEFROMINDEXPOSITION, position, SC_LINECHARACTERINDEX_UTF16);
}
void ScintillaDocumentAdapter::applyChange(int position, int removedUtf16, const QByteArray& inserted)
{
    text_.replace(utf16Position(position), removedUtf16, QString::fromUtf8(inserted));
    positionIndexValid_ = false;
}

void ScintillaDocumentAdapter::preparePositionIndex() const
{
    if (positionIndexValid_) return;
    constexpr int stride = 256;
    positionIndex_.clear();
    positionIndex_.reserve(text_.size() / stride + 2);
    positionIndex_.append({0, 0});
    int utf16 = 0;
    int byte = 0;
    while (utf16 < text_.size()) {
        const QChar character = text_.at(utf16);
        if (character.isHighSurrogate() && utf16 + 1 < text_.size() && text_.at(utf16 + 1).isLowSurrogate()) {
            utf16 += 2;
            byte += 4;
        } else {
            ++utf16;
            byte += character.unicode() < 0x80 ? 1 : character.unicode() < 0x800 ? 2 : 3;
        }
        if (utf16 - positionIndex_.constLast().utf16 >= stride) positionIndex_.append({utf16, byte});
    }
    positionIndexValid_ = true;
}

int ScintillaDocumentAdapter::bytePosition(int utf16) const
{
    utf16 = qBound(0, utf16, int(text_.size()));
    preparePositionIndex();
    const auto checkpoint = std::prev(std::upper_bound(positionIndex_.cbegin(), positionIndex_.cend(), utf16,
        [](int position, const PositionCheckpoint& entry) { return position < entry.utf16; }));
    // Scintilla resolves the bounded tail, retaining its UTF-16 boundary rules.
    return editor_.send(SCI_POSITIONRELATIVECODEUNITS, checkpoint->byte, utf16 - checkpoint->utf16);
}
int ScintillaDocumentAdapter::utf16Position(int byte) const
{
    byte = qBound(0, byte, int(editor_.send(SCI_GETLENGTH)));
    preparePositionIndex();
    const auto checkpoint = std::prev(std::upper_bound(positionIndex_.cbegin(), positionIndex_.cend(), byte,
        [](int position, const PositionCheckpoint& entry) { return position < entry.byte; }));
    return checkpoint->utf16 + editor_.send(SCI_COUNTCODEUNITS, checkpoint->byte, byte);
}
}
