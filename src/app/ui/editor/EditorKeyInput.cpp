#include "app/ui/editor/ScintillaEditorBridge.h"


#include <QKeyEvent>

namespace miacode::ui {
using miacode::editor::normalizeSimaiInput;
namespace {

unsigned int navigationCommand(const QKeyEvent* event)
{
#ifndef Q_OS_MACOS
    Q_UNUSED(event);
    return 0;
#else
    // Qt supplies native macOS bindings; Scintilla supplies movement.
    static const struct { QKeySequence::StandardKey key; unsigned int command; } bindings[] = {
        {QKeySequence::MoveToNextChar, SCI_CHARRIGHT},
        {QKeySequence::MoveToPreviousChar, SCI_CHARLEFT},
        {QKeySequence::MoveToNextWord, SCI_WORDRIGHT},
        {QKeySequence::MoveToPreviousWord, SCI_WORDLEFT},
        {QKeySequence::MoveToNextLine, SCI_LINEDOWN},
        {QKeySequence::MoveToPreviousLine, SCI_LINEUP},
        {QKeySequence::MoveToNextPage, SCI_PAGEDOWN},
        {QKeySequence::MoveToPreviousPage, SCI_PAGEUP},
        {QKeySequence::MoveToStartOfLine, SCI_HOME},
        {QKeySequence::MoveToEndOfLine, SCI_LINEEND},
        {QKeySequence::MoveToStartOfBlock, SCI_PARAUP},
        {QKeySequence::MoveToEndOfBlock, SCI_PARADOWN},
        {QKeySequence::MoveToStartOfDocument, SCI_DOCUMENTSTART},
        {QKeySequence::MoveToEndOfDocument, SCI_DOCUMENTEND},
        {QKeySequence::SelectNextChar, SCI_CHARRIGHTEXTEND},
        {QKeySequence::SelectPreviousChar, SCI_CHARLEFTEXTEND},
        {QKeySequence::SelectNextWord, SCI_WORDRIGHTEXTEND},
        {QKeySequence::SelectPreviousWord, SCI_WORDLEFTEXTEND},
        {QKeySequence::SelectNextLine, SCI_LINEDOWNEXTEND},
        {QKeySequence::SelectPreviousLine, SCI_LINEUPEXTEND},
        {QKeySequence::SelectNextPage, SCI_PAGEDOWNEXTEND},
        {QKeySequence::SelectPreviousPage, SCI_PAGEUPEXTEND},
        {QKeySequence::SelectStartOfLine, SCI_HOMEEXTEND},
        {QKeySequence::SelectEndOfLine, SCI_LINEENDEXTEND},
        {QKeySequence::SelectStartOfBlock, SCI_PARAUPEXTEND},
        {QKeySequence::SelectEndOfBlock, SCI_PARADOWNEXTEND},
        {QKeySequence::SelectStartOfDocument, SCI_DOCUMENTSTARTEXTEND},
        {QKeySequence::SelectEndOfDocument, SCI_DOCUMENTENDEXTEND},
    };
    for (const auto& binding : bindings) {
        if (event->matches(binding.key)) return binding.command;
    }
    return 0;
#endif
}

} // namespace

void ScintillaEditorBridge::keyPressEvent(QKeyEvent* event)
{
    if (event->matches(QKeySequence::Find)) { emit findRequested(); event->accept(); return; }
    if (event->matches(QKeySequence::Undo)) { undo(); event->accept(); return; }
    if (event->matches(QKeySequence::Redo)) { redo(); event->accept(); return; }
    if (event->matches(QKeySequence::Cut)) { cut(); event->accept(); return; }
    if (event->matches(QKeySequence::Copy)) { copy(); event->accept(); return; }
    if (event->matches(QKeySequence::Paste)) { paste(); event->accept(); return; }
    if (event->matches(QKeySequence::SelectAll)) { selectAll(); event->accept(); return; }
    // ScintillaQuick's built-in search panel belongs to the host search UI.
    if ((event->key() == Qt::Key_F || event->key() == Qt::Key_H)
        && event->modifiers().testFlag(Qt::ControlModifier)
        && !event->modifiers().testFlag(Qt::AltModifier)) {
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Menu || (event->key() == Qt::Key_F10 && event->modifiers() == Qt::ShiftModifier)) {
        updatePolish();
        const auto rect = cursorRectangle();
        emit contextMenuRequested(rect.x(), rect.bottom());
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_PageUp || event->key() == Qt::Key_PageDown) beginUserInteraction();
    if (controller_) {
        const QString input = event->text();
        // Only DSL pairing, completion and half-width conversion intercept
        // typing. Scintilla executes ordinary editing and clipboard commands.
        const bool smartGlyph = controller_->autoCompletionEnabled() &&
            (QStringLiteral("(){}[]h").contains(input) && input.size() == 1);
        const bool convert = controller_->halfWidthInputEnabled() && normalizeSimaiInput(input) != input;
        const bool completionKey = controller_->completionActive() &&
            (event->key() == Qt::Key_Up || event->key() == Qt::Key_Down || event->key() == Qt::Key_Escape
             || event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Tab);
        if (completionKey || smartGlyph || convert || event->key() == Qt::Key_Backspace) {
            const auto tx = controller_->processKey(document_.text(), document_.utf16Position(send(SCI_GETANCHOR)), cursorPosition(), input, event->key(), int(event->modifiers()));
            if (applyEditorTransaction(tx) || tx.suppressFallbackInsert) { event->accept(); return; }
        }
    }
    if (const auto command = navigationCommand(event)) {
        beginUserInteraction();
        send(command);
        refreshSelection(true);
        event->accept();
        return;
    }
    unsigned int deleteSelection = 0;
    if (event->matches(QKeySequence::DeleteStartOfWord)) deleteSelection = SCI_WORDLEFTEXTEND;
    else if (event->matches(QKeySequence::DeleteEndOfWord)) deleteSelection = SCI_WORDRIGHTEXTEND;
    else if (event->matches(QKeySequence::DeleteEndOfLine)) deleteSelection = SCI_LINEENDEXTEND;
#ifdef Q_OS_MACOS
    else if (event->modifiers() == Qt::ControlModifier && event->key() == Qt::Key_Backspace)
        deleteSelection = SCI_HOMEEXTEND;
    else if (event->modifiers() == Qt::ControlModifier && event->key() == Qt::Key_Delete)
        deleteSelection = SCI_LINEENDEXTEND;
#endif
    if (deleteSelection != 0) {
        if (!send(SCI_GETREADONLY)) {
            beginUserInteraction();
            if (send(SCI_GETSELECTIONEMPTY)) send(deleteSelection);
            // CLEAR is normalized through the document edit handler.
            if (!send(SCI_GETSELECTIONEMPTY)) send(SCI_CLEAR);
            refreshSelection(true);
        }
        event->accept();
        return;
    }
    ScintillaQuick_item::keyPressEvent(event);
    refreshSelection(true);
}

} // namespace miacode::ui
