#include "app/ui/editor/ScintillaEditorBridge.h"
#include "app/ui/editor/EditorContextMenu.h"
#include "editor/SimaiCompletionCatalog.h"
#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include <QClipboard>
#include <QGuiApplication>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QQuickWindow>
#include <QScopedValueRollback>
#include <QStyleHints>
#include <algorithm>
#include <cmath>
#include <utility>

namespace miacode::ui {
using miacode::editor::normalizeSimaiInput;
ScintillaEditorBridge::ScintillaEditorBridge(QQuickItem* parent)
    : ScintillaQuick_item(parent), document_(*this), styler_(*this, document_)
{
    send(SCI_SETCODEPAGE, SC_CP_UTF8);
    send(SCI_USEPOPUP, SC_POPUP_NEVER);
    // Overwrite mode is owned by the configurable command and persisted settings.
    send(SCI_CLEARCMDKEY, SCK_INSERT);
    send(SCI_SETHSCROLLBAR, false);
    send(SCI_SETCARETSTYLE, CARETSTYLE_INVISIBLE);
    for (int key : {SCK_ADD, SCK_SUBTRACT, SCK_DIVIDE})
        send(SCI_CLEARCMDKEY, key | (SCMOD_CTRL << 16));
    connect(this, &ScintillaQuick_item::textChanged, this, &ScintillaEditorBridge::textMutated);
    connect(this, &ScintillaQuick_item::cursorPositionChanged, this, [this] {
        refreshSelection(!programmatic_);
    });
    connect(this, &ScintillaQuick_item::updateUi, this, [this](Scintilla::Update update) {
        refreshSelection(!programmatic_);
        emit availabilityChanged();
        const int flags = int(update);
        // 选区使用选择高亮；插入光标所在行使用当前行背景。
        const bool showLine = send(SCI_GETSELECTIONEMPTY);
        if (bool(send(SCI_GETCARETLINEVISIBLE)) != showLine) {
            if (showLine) {
                const QColor fill = palette_.value(QStringLiteral("currentLine")).value<QColor>();
                send(SCI_SETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK,
                     quint32(scintillaquick::rgb_from_color(fill)) | (quint32(fill.alpha()) << 24));
            } else send(SCI_RESETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK);
        }
        // Playback indicators also emit CONTENT. Text edits, diagnostics and
        // display-layout changes own the overview marker projection.
        if (flags & SC_UPDATE_CONTENT)
            scheduleOverviewProjectionRefresh(OverviewCurrentLineDirty);
        else if (flags & SC_UPDATE_V_SCROLL)
            scheduleOverviewProjectionRefresh(OverviewCurrentLineDirty);
    });
    connect(this, &ScintillaQuick_item::displayLayoutChanged, this, [this] {
        // Wrapping can shift markers even when the total display-row count stays equal.
        scheduleOverviewProjectionRefresh(OverviewAllDirty);
    });
    connect(this, &QQuickItem::activeFocusChanged, this, [this] {
        publishContext(false);
        emit followVisualChanged();
        scheduleOverviewProjectionRefresh(OverviewCurrentLineDirty);
    });
    connect(this, &ScintillaQuick_item::fontChanged, this, [this] {
        preserveViewport();
        styler_.setAppearance(property("font").value<QFont>(), palette_);
        scheduleOverviewProjectionRefresh(OverviewAllDirty);
    });
    connect(this, &ScintillaQuick_item::notificationReceived, this, [this](const ScintillaQuick_notification& notification) {
        const int flags = int(notification.modificationType);
        if (notification.code == Scintilla::Notification::Modified && (flags & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) {
            const int position = document_.utf16Position(notification.position);
            const int line = document_.lineAt(position);
            const int removed = flags & SC_MOD_DELETETEXT
                ? QString::fromUtf8(notification.text).size() : 0;
            const int added = flags & SC_MOD_INSERTTEXT ? QString::fromUtf8(notification.text).size() : 0;
            if (styler_.following() && followCaretPosition_ >= position)
                followCaretPosition_ = qMax(position, followCaretPosition_ - removed) + added;
            document_.applyChange(notification.position, removed,
                                  flags & SC_MOD_INSERTTEXT ? notification.text : QByteArray{});
            styler_.invalidate(line, notification.linesAdded);
        }
        if (flags & SC_MOD_CONTAINER) {
            const auto touch = touchUndoAnchors_.constFind(notification.token);
            if (touch != touchUndoAnchors_.cend()) pendingTouchAnchor_ = touch->position;
            // The adapter uses negative tokens for selections. The only other
            // positive tokens are standalone offset actions, with no text edits.
            else if (notification.token > 0) pendingOffsetToken_ = notification.token;
        }
        if (!offsetRedo_.isEmpty() && (flags & SC_PERFORMED_USER)
            && (flags & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) {
            trimOffsetHistory(document_.scope(), false);
        }
    });
    connect(this, &ScintillaQuick_item::styleNeeded, this, [this](Scintilla::Position) { if (ready_) styler_.style(); });
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, &ScintillaEditorBridge::availabilityChanged);
    connect(this, &ScintillaQuick_item::marginClicked, this, [this](Scintilla::Position position, Scintilla::KeyMod, int margin) {
        if (margin != 1) return;
        beginUserInteraction();
        const int line = send(SCI_LINEFROMPOSITION, position) + 1;
        const QRectF rect = positionToRectangle(document_.utf16Position(position));
        emit bookmarkMenuRequested(line, 16, rect.y());
    });
    trackScenePosition();
}
ScintillaEditorBridge::~ScintillaEditorBridge()
{
    if (syncController_) syncController_->setEditorReadiness(-1, 0, false);
}
void ScintillaEditorBridge::componentComplete()
{
    ScintillaQuick_item::componentComplete();
    ready_ = true;
    refreshSettings();
    synchronizeDocument();
    scheduleOverviewProjectionRefresh(OverviewAllDirty);
}
void ScintillaEditorBridge::updatePolish()
{
    overviewRefreshPending_ = true;
    prepareLayout();
    if (document_.restoreViewport()) {
        viewportToRestore_.reset();
    } else if (viewportToRestore_) {
        const auto anchor = *viewportToRestore_;
        viewportToRestore_.reset();
        const int position = qBound(0, anchor.position, int(send(SCI_GETLENGTH)));
        send(SCI_ENSUREVISIBLE, send(SCI_LINEFROMPOSITION, position));
        const int lineHeight = send(SCI_TEXTHEIGHT, 0);
        const qreal targetY = qBound(qreal(0), anchor.y, qMax(qreal(0), height() - lineHeight));
        const qreal positionY = send(SCI_POINTYFROMPOSITION, 0, position);
        scrollVertical(int(send(SCI_GETFIRSTVISIBLELINE)) + qRound((positionY - targetY) / lineHeight));
    }

    const auto navigation = pendingNavigation_;
    pendingNavigation_.reset();
    bool applied = false;
    if (navigation) {
        const auto& request = *navigation;
        applied = navigationVisible_ && documentSession_ && !imeComposing_
            && request.difficulty == documentSession_->currentDifficultyId()
            && request.revision == documentSession_->documentRevision()
            && request.generation == documentSession_->documentOpenGeneration()
            && request.start >= 0 && request.end >= request.start && request.end <= document_.text().size();
        if (applied) {
            QScopedValueRollback guard(programmatic_, true);
            select(request.start, request.end);
            if (request.focus) forceActiveFocus();
            if (request.reveal) revealPosition(request.end, true);
            publishContext(false);
        }
    }
    captureFrame();
    publishLayout();
    if (cursorRectangle_.top() >= 0 && cursorRectangle_.bottom() <= height()) {
        viewportAnchor_ = {int(send(SCI_GETCURRENTPOS)), cursorRectangle_.y()};
    } else {
        int textLeft = send(SCI_GETMARGINLEFT);
        for (int margin = 0; margin < send(SCI_GETMARGINS); ++margin)
            textLeft += send(SCI_GETMARGINWIDTHN, margin);
        const int position = send(SCI_POSITIONFROMPOINT, textLeft, 0);
        viewportAnchor_ = {position, qreal(send(SCI_POINTYFROMPOSITION, 0, position))};
    }
    document_.captureViewport();
    if (navigation && syncController_)
        syncController_->acknowledgeNavigation(navigation->sequence, applied);
    overviewRefreshPending_ = false;
    refreshOverviewProjection();
}

void ScintillaEditorBridge::preserveViewport()
{
    if (ready_ && !viewportToRestore_) viewportToRestore_ = viewportAnchor_;
}

void ScintillaEditorBridge::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry)
{
    if (newGeometry.size() != oldGeometry.size()) {
        preserveViewport();
        scheduleOverviewProjectionRefresh(OverviewAllDirty);
    }
    ScintillaQuick_item::geometryChange(newGeometry, oldGeometry);
}

void ScintillaEditorBridge::trackScenePosition()
{
    for (const auto& connection : sceneConnections_) disconnect(connection);
    sceneConnections_.clear();
    for (QQuickItem* item = this; item; item = item->parentItem()) {
        sceneConnections_.append(connect(item, &QQuickItem::xChanged, this, &ScintillaEditorBridge::scenePositionChanged));
        sceneConnections_.append(connect(item, &QQuickItem::yChanged, this, &ScintillaEditorBridge::scenePositionChanged));
        sceneConnections_.append(connect(item, &QQuickItem::rotationChanged, this, &ScintillaEditorBridge::scenePositionChanged));
        sceneConnections_.append(connect(item, &QQuickItem::scaleChanged, this, &ScintillaEditorBridge::scenePositionChanged));
        sceneConnections_.append(connect(item, &QQuickItem::transformOriginChanged, this, &ScintillaEditorBridge::scenePositionChanged));
        sceneConnections_.append(connect(item, &QQuickItem::parentChanged, this, &ScintillaEditorBridge::trackScenePosition));
    }
    emit scenePositionChanged();
}
void ScintillaEditorBridge::publishLayout()
{
    const QFont font = property("font").value<QFont>();
    const int height = send(SCI_TEXTHEIGHT, 0);
    const QSizeF size(width(), this->height());
    qreal gutterWidth = 0;
    for (int margin = 0; margin < send(SCI_GETMARGINS); ++margin)
        gutterWidth += send(SCI_GETMARGINWIDTHN, margin);
    const qreal charWidth = qMax<qreal>(2.0, send(SCI_TEXTWIDTH, STYLE_DEFAULT, reinterpret_cast<sptr_t>("0")));
    const bool metricsChanged = effectiveFont_ != font || lineHeight_ != height
        || layoutSize_ != size || textAreaLeft_ != gutterWidth || overwriteCaretWidth_ != charWidth;
    effectiveFont_ = font;
    lineHeight_ = height;
    layoutSize_ = size;
    textAreaLeft_ = gutterWidth;
    overwriteCaretWidth_ = charWidth;
    if (metricsChanged && miacode::debug_options::runtimeDebugOutputEnabled()) {
        const auto* rail = parentItem() ? parentItem()->findChild<QQuickItem*>(QStringLiteral("sourceVerticalScrollBar")) : nullptr;
        miacode::debug_log::appendLine(miacode::debug_log::Channel::Runtime,
            QStringLiteral("editor/layout"),
            QStringLiteral("scope=%1 width=%2 height=%3 line_height=%4 native_bytes=%5 visible=%6 enabled=%7 font=%8 point_size=%9 parent_width=%10 parent_height=%11 rail_x=%12 rail_width=%13 rail_parent_width=%14 graphics_api=%15")
                .arg(document_.scope()).arg(width()).arg(this->height()).arg(height)
                .arg(send(SCI_GETLENGTH)).arg(isVisible()).arg(isEnabled())
                .arg(font.family()).arg(font.pointSizeF())
                .arg(parentItem() ? parentItem()->width() : 0).arg(parentItem() ? parentItem()->height() : 0)
                .arg(rail ? rail->x() : -1).arg(rail ? rail->width() : -1)
                .arg(rail && rail->parentItem() ? rail->parentItem()->width() : -1)
                .arg(window() ? int(window()->rendererInterface()->graphicsApi()) : -1));
    }

    const QRectF cursor = positionToRectangle(cursorPosition());
    const int currentLine = send(SCI_LINEFROMPOSITION, send(SCI_GETCURRENTPOS));
    QRectF currentLineRect = positionToRectangle(
        document_.utf16Position(send(SCI_POSITIONFROMLINE, currentLine)));
    currentLineRect.setHeight(qMax(1, int(send(SCI_WRAPCOUNT, currentLine))) * height);
    const QRectF anchor = positionToRectangle(document_.utf16Position(send(SCI_GETANCHOR)));
    const QRectF follow = styler_.following() ? positionToRectangle(followCaretPosition_) : QRectF{};
    const bool cursorChanged = cursorRectangle_ != cursor;
    const bool currentLineChanged = currentLineRectangle_ != currentLineRect;
    const bool anchorChanged = anchorRectangle_ != anchor;
    const bool followChanged = followCursorRectangle_ != follow;
    const int firstVisibleLine = int(send(SCI_GETFIRSTVISIBLELINE));
    const int xOffset = int(send(SCI_GETXOFFSET));
    const int currentPos = int(send(SCI_GETCURRENTPOS));
    const int followPos = styler_.following() ? followCaretPosition_ : -1;
    const bool scrollChanged = (lastFirstVisibleLine_ >= 0 && firstVisibleLine != lastFirstVisibleLine_)
        || (lastXOffset_ >= 0 && xOffset != lastXOffset_);
    const qreal scrollDeltaX = lastXOffset_ >= 0 ? qreal(xOffset - lastXOffset_) : 0.0;
    const qreal scrollDeltaY = lastFirstVisibleLine_ >= 0
        ? qreal(firstVisibleLine - lastFirstVisibleLine_) * height
        : 0.0;
    const bool posChanged = (lastCaretBytePos_ >= 0 && currentPos != lastCaretBytePos_);
    const bool followPosChanged = (lastFollowCaretPos_ >= 0 && followPos >= 0 && followPos != lastFollowCaretPos_);
    const bool animateCaret = !snapCaretPending_ && !metricsChanged && !mouseDragging_
        && !imeComposing_ && !(scrollChanged && !posChanged);
    // Playback follows the sampled audio position; interpolation belongs to manual moves.
    const bool playbackFollow = syncController_ != nullptr && syncController_->followPlaybackActive();
    const bool animateFollow = !playbackFollow && !snapCaretPending_ && !metricsChanged
        && !(scrollChanged && !followPosChanged);
    snapCaretPending_ = false;
    lastFirstVisibleLine_ = firstVisibleLine;
    lastXOffset_ = xOffset;
    lastCaretBytePos_ = currentPos;
    lastFollowCaretPos_ = followPos;

    cursorRectangle_ = cursor;
    currentLineRectangle_ = currentLineRect;
    anchorRectangle_ = anchor;
    followCursorRectangle_ = follow;
    if (metricsChanged) emit layoutChanged();
    if (metricsChanged) scheduleOverviewProjectionRefresh(OverviewAllDirty);
    if (cursorChanged) emit cursorRectangleChanged();
    if (cursorChanged || posChanged) emit caretMoved(scrollDeltaX, scrollDeltaY, animateCaret);
    if (currentLineChanged) emit currentLineRectangleChanged();
    if (followChanged) emit followVisualChanged();
    if (followChanged || followPosChanged) emit followCaretMoved(scrollDeltaX, scrollDeltaY, animateFollow);
    if (hasActiveFocus() && (metricsChanged || cursorChanged || anchorChanged))
        QGuiApplication::inputMethod()->update(Qt::ImCursorRectangle | Qt::ImAnchorRectangle);
}
void ScintillaEditorBridge::setDocumentSession(DocumentModel* value)
{
    if (documentSession_ == value) return;
    if (documentSession_) disconnect(documentSession_, nullptr, this, nullptr);
    documentSession_ = value;
    if (value) {
        connect(value, &DocumentModel::playbackReadOnlyChanged, this, &ScintillaEditorBridge::syncPlaybackReadOnly);
        connect(value, &DocumentModel::chartTextChanged, this, &ScintillaEditorBridge::synchronizeDocument);
        connect(value, &DocumentModel::metadataChanged, this, [this] {
            // Invalidate even if a later external edit happens to restore the same value.
            if (offsetUndo_.isEmpty() && offsetRedo_.isEmpty()) return;
            const QString& expected = offsetUndo_.isEmpty() ? offsetRedo_.constLast().before
                                                            : offsetUndo_.constLast().after;
            if (documentSession_->metadataFirst() != expected) {
                offsetUndo_.clear();
                offsetRedo_.clear();
            }
        });
        connect(value, &DocumentModel::documentStateChanged, this, &ScintillaEditorBridge::synchronizeDocument);
        connect(value, &DocumentModel::documentReplaced, this, &ScintillaEditorBridge::synchronizeDocument);
        connect(value, &DocumentModel::syntaxIssuesChanged, this, &ScintillaEditorBridge::refreshDiagnostics);
    }
    synchronizeDocument();
    if (ready_) {
        syncPlaybackReadOnly();
        refreshDiagnostics();
    }
    scheduleOverviewProjectionRefresh(OverviewAllDirty);
    emit bindingsChanged();
}
void ScintillaEditorBridge::setController(EditorController* value)
{
    if (controller_ == value) return;
    if (controller_) disconnect(controller_, nullptr, this, nullptr);
    controller_ = value;
    if (value) connect(value, &EditorController::settingsChanged, this, &ScintillaEditorBridge::refreshSettings);
    refreshSettings();
    emit bindingsChanged();
}
void ScintillaEditorBridge::setSyncController(miacode::EditorSyncController* value)
{
    if (syncController_ == value) return;
    if (syncController_) {
        syncController_->setEditorReadiness(-1, 0, false);
        disconnect(syncController_, nullptr, this, nullptr);
    }
    syncController_ = value;
    if (value) {
        connect(value, &miacode::EditorSyncController::navigationRequested, this, &ScintillaEditorBridge::navigate);
        connect(value, &miacode::EditorSyncController::followChanged, this, [this] { applyFollow(true); });
        connect(value, &miacode::EditorSyncController::touchPadAuthoringRequested, this, &ScintillaEditorBridge::touchAuthoring);
    }
    publishContext(false);
    emit bindingsChanged();
}
void ScintillaEditorBridge::setAnalysisSession(AnalysisModel* value)
{
    if (analysisSession_ == value) return;
    if (analysisSession_) disconnect(analysisSession_, nullptr, this, nullptr);
    analysisSession_ = value;
    if (value) connect(value, &AnalysisModel::changed, this, &ScintillaEditorBridge::refreshDiagnostics);
    refreshDiagnostics();
    emit bindingsChanged();
}
void ScintillaEditorBridge::resetCaretTracking()
{
    snapCaretPending_ = true;
    lastFirstVisibleLine_ = -1;
    lastXOffset_ = -1;
    lastCaretBytePos_ = -1;
    lastFollowCaretPos_ = -1;
    ++caretResetRevision_;
    emit caretResetRevisionChanged();
}
void ScintillaEditorBridge::setNavigationVisible(bool value)
{
    if (navigationVisible_ == value) return;
    preserveViewport();
    navigationVisible_ = value;
    if (value) {
        synchronizeDocument();
    } else {
        resetCaretTracking();
        pendingNavigation_.reset();
        if (controller_) controller_->closeCompletion();
    }
    publishContext(false);
    applyFollow();
    request_scene_graph_update(true, true, false);
    emit bindingsChanged();
}
void ScintillaEditorBridge::setEditorColors(const QVariantMap& value)
{
    if (palette_ == value) return;
    palette_ = value;
    styler_.setAppearance(property("font").value<QFont>(), value);
    emit editorColorsChanged();
}
void ScintillaEditorBridge::setBlockSpacing(int value)
{
    const int spacing = qMax(0, value);
    if (blockSpacing_ == spacing) return;
    preserveViewport();
    blockSpacing_ = spacing;
    send(SCI_SETEXTRAASCENT, blockSpacing_ / 2);
    send(SCI_SETEXTRADESCENT, blockSpacing_ - blockSpacing_ / 2);
    emit appearanceChanged();
    scheduleOverviewProjectionRefresh(OverviewAllDirty);
}
void ScintillaEditorBridge::setAutoWrap(bool value)
{
    if (autoWrap_ == value) return;
    preserveViewport();
    autoWrap_ = value;
    send(SCI_SETWRAPMODE, value ? SC_WRAP_WORD : SC_WRAP_NONE);
    send(SCI_SETHSCROLLBAR, !value);
    send(SCI_SETSCROLLWIDTHTRACKING, !value);
    if (value) send(SCI_SETXOFFSET, 0);
    emit appearanceChanged();
    scheduleOverviewProjectionRefresh(OverviewAllDirty);
}
void ScintillaEditorBridge::setScrollPastEnd(bool value)
{
    preserveViewport();
    scrollPastEnd_ = value;
    send(SCI_SETENDATLASTLINE, !value);
    emit appearanceChanged();
    scheduleOverviewProjectionRefresh(OverviewCurrentLineDirty);
}
int ScintillaEditorBridge::cursorPosition() const { return document_.utf16Position(send(SCI_GETCURRENTPOS)); }
void ScintillaEditorBridge::setCursorPosition(int value) { select(value, value); }
int ScintillaEditorBridge::selectionStart() const { return document_.utf16Position(send(SCI_GETSELECTIONSTART)); }
int ScintillaEditorBridge::selectionEnd() const { return document_.utf16Position(send(SCI_GETSELECTIONEND)); }
QString ScintillaEditorBridge::selectedText() const { return document_.text().mid(selectionStart(), selectionEnd() - selectionStart()); }
QRectF ScintillaEditorBridge::positionToRectangle(int position) const
{
    const int byte = document_.bytePosition(position);
    return QRectF(send(SCI_POINTXFROMPOSITION, 0, byte), send(SCI_POINTYFROMPOSITION, 0, byte), 2,
                  send(SCI_TEXTHEIGHT, send(SCI_LINEFROMPOSITION, byte)));
}
QRectF ScintillaEditorBridge::cursorRectangle() const { return cursorRectangle_; }
int ScintillaEditorBridge::positionAt(qreal x, qreal y) const
{
    return document_.utf16Position(send(SCI_POSITIONFROMPOINT, qRound(x), qRound(y)));
}
QRectF ScintillaEditorBridge::textPositionRectangle(int position) const
{
    return positionToRectangle(position);
}
QRectF ScintillaEditorBridge::lineRectangle(int line) const
{
    return positionToRectangle(document_.lineStart(qBound(0, line - 1, document_.lineCount() - 1)));
}
int ScintillaEditorBridge::lineAtPosition(int position) const
{
    return document_.lineAt(qBound(0, position, int(document_.text().size()))) + 1;
}
QRectF ScintillaEditorBridge::followCursorRectangle() const
{
    return followCursorRectangle_;
}
bool ScintillaEditorBridge::followCaretVisible() const
{
    return documentSession_ && syncController_ && syncController_->followActive()
        && syncController_->followDifficultyId() == documentSession_->currentDifficultyId()
        && styler_.following()
        && (syncController_->followPlaybackActive() || !hasActiveFocus());
}
int ScintillaEditorBridge::cursorLine() const { return send(SCI_LINEFROMPOSITION, send(SCI_GETCURRENTPOS)) + 1; }
int ScintillaEditorBridge::cursorColumn() const
{
    return cursorPosition() - document_.utf16Position(send(SCI_POSITIONFROMLINE, cursorLine() - 1)) + 1;
}
void ScintillaEditorBridge::syncPlaybackReadOnly()
{
    if (!ready_) return;
    const bool locked = documentSession_ && documentSession_->playbackReadOnly();
    if (locked) {
        if (controller_) controller_->closeCompletion();
        if (imeComposing_) {
            QScopedValueRollback guard(handlingIme_, true);
            QInputMethodEvent cancel;
            ScintillaQuick_item::inputMethodEvent(&cancel);
            // Tentative undo may omit the removed bytes from its notification.
            document_.refresh();
            QGuiApplication::inputMethod()->reset();
            imeComposing_ = false;
            emit imeComposingChanged();
            publishContext(false);
        }
    }
    send(SCI_SETREADONLY, locked);
}

void ScintillaEditorBridge::synchronizeDocument()
{
    if (!ready_ || !documentSession_ || synchronizing_ || handlingIme_) return;
    QScopedValueRollback guard(synchronizing_, true);
    const auto generation = documentSession_->documentOpenGeneration();
    const QString scope = QStringLiteral("difficulty:%1").arg(documentSession_->currentDifficultyId());
    const bool identityChanged = generation_ != generation || scope != document_.scope();
    if (!identityChanged && synchronizedRevision_ == documentSession_->documentRevision()) return;
    if (controller_ && (identityChanged || document_.text() != documentSession_->chartText()))
        controller_->closeCompletion();
    if (imeComposing_ && !identityChanged) { refreshDiagnostics(); return; }
    if (identityChanged && imeComposing_) {
        QScopedValueRollback imeGuard(handlingIme_, true);
        QGuiApplication::inputMethod()->reset();
        imeComposing_ = false;
        emit imeComposingChanged();
    }
    if (generation_ != generation) {
        QGuiApplication::inputMethod()->reset();
        imeComposing_ = false;
        emit imeComposingChanged();
        document_.clear();
        touchUndoAnchors_.clear();
        offsetUndo_.clear();
        offsetRedo_.clear();
        generation_ = generation;
    }
    if (identityChanged) {
        resetCaretTracking();
        reportedAnchor_ = reportedCaret_ = -1;
        wheelRemainder_ = 0;
    }
    // SCI_SETREADONLY belongs to the native document. Release the departing
    // buffer before switching so cached difficulty tabs can be refreshed.
    if (send(SCI_GETREADONLY) && (identityChanged || document_.text() != documentSession_->chartText()))
        send(SCI_SETREADONLY, 0);
    document_.activate(scope, documentSession_->chartText());
    if (identityChanged && !canUndo() && !canRedo()) trimOffsetHistory(scope, true);
    if (bool(send(SCI_GETREADONLY)) != documentSession_->playbackReadOnly())
        send(SCI_SETREADONLY, documentSession_->playbackReadOnly());
    if (identityChanged && miacode::debug_options::runtimeDebugOutputEnabled()) {
        miacode::debug_log::appendLine(miacode::debug_log::Channel::Runtime,
            QStringLiteral("editor/document_bound"),
            QStringLiteral("scope=%1 model_chars=%2 adapter_chars=%3 native_bytes=%4 readonly=%5 width=%6 height=%7")
                .arg(scope).arg(documentSession_->chartText().size()).arg(document_.text().size())
                .arg(send(SCI_GETLENGTH)).arg(send(SCI_GETREADONLY)).arg(width()).arg(height()));
    }
    synchronizedRevision_ = documentSession_->documentRevision();
    if (identityChanged) styler_.reset();
    if (controller_) controller_->setDifficulty(documentSession_->currentDifficultyId());
    refreshDecorations();
    publishContext(false);
    emit selectionChanged();
    emit availabilityChanged();
    scheduleOverviewProjectionRefresh(OverviewAllDirty);
}
void ScintillaEditorBridge::textMutated()
{
    if (!ready_ || synchronizing_ || handlingIme_ || imeComposing_
        || (documentSession_ && documentSession_->playbackReadOnly())) return;
    if (documentSession_) {
        QScopedValueRollback guard(synchronizing_, true);
        documentSession_->setChartText(document_.text());
        synchronizedRevision_ = documentSession_->documentRevision();
        if (controller_) controller_->setDifficulty(documentSession_->currentDifficultyId());
    }
    refreshDecorations();
    publishContext(!programmatic_);
    if (controller_) {
        controller_->updateCompletion(document_.text(), cursorPosition());
    }
    emit selectionChanged();
    emit availabilityChanged();
    scheduleOverviewProjectionRefresh(OverviewAllDirty);
}
void ScintillaEditorBridge::refreshDecorations()
{
    styler_.style();
    const auto bookmarks = styler_.bookmarks();
    if (documentSession_) documentSession_->setEditorBookmarks(documentSession_->currentDifficultyId(), bookmarks);
    if (bookmarks_ != bookmarks) {
        bookmarks_ = bookmarks;
        emit bookmarksChanged();
    }
    refreshDiagnostics();
    applyFollow();
    scheduleOverviewProjectionRefresh(OverviewMarkersDirty);
}
void ScintillaEditorBridge::refreshDiagnostics()
{
    const qulonglong generation = documentSession_
        ? documentSession_->documentOpenGeneration() : ~qulonglong(0);
    const int difficulty = documentSession_ ? documentSession_->currentDifficultyId() : -1;
    if (overviewDiagnosticGeneration_ != generation || overviewDiagnosticDifficulty_ != difficulty) {
        overviewDiagnosticGeneration_ = generation;
        overviewDiagnosticDifficulty_ = difficulty;
        overviewSyntaxRows_.clear();
        overviewMuriRows_.clear();
        scheduleOverviewProjectionRefresh(OverviewMarkersDirty);
    }

    bool overviewRowsChanged = false;
    if (documentSession_ && !documentSession_->validationPending()
        && documentSession_->validationRevision() == documentSession_->documentRevision()) {
        QVector<AnalysisDecoration> rows;
        const auto issues = documentSession_->syntaxIssues();
        rows.reserve(issues.size());
        for (const auto& value : issues) {
            const auto row = value.toMap();
            rows.append({row.value(QStringLiteral("line")).toInt(),
                         row.value(QStringLiteral("column")).toInt(),
                         row.value(QStringLiteral("endColumn")).toInt(),
                         row.value(QStringLiteral("severity")) == QStringLiteral("warning")});
        }
        if (overviewSyntaxRows_ != rows) {
            overviewSyntaxRows_ = rows;
            overviewRowsChanged = true;
        }
        styler_.diagnostics(rows, false);
    }
    if (!analysisSession_) {
        styler_.diagnostics({}, true);
        if (!overviewMuriRows_.isEmpty()) {
            overviewMuriRows_.clear();
            overviewRowsChanged = true;
        }
    } else if (!analysisSession_->pending()) {
        if (documentSession_ && analysisSession_->available()
            && analysisSession_->difficultyId() == documentSession_->currentDifficultyId()
            && analysisSession_->revision() == documentSession_->documentRevision()) {
            const auto rows = analysisSession_->muriDecorationRows();
            if (overviewMuriRows_ != rows) {
                overviewMuriRows_ = rows;
                overviewRowsChanged = true;
            }
            styler_.diagnostics(rows, true);
        } else if (!analysisSession_->available()) {
            styler_.diagnostics({}, true);
            if (!overviewMuriRows_.isEmpty()) {
                overviewMuriRows_.clear();
                overviewRowsChanged = true;
            }
        }
    }
    if (overviewRowsChanged)
        scheduleOverviewProjectionRefresh(OverviewMarkersDirty);
}

int ScintillaEditorBridge::overviewDisplayLineCount() const
{
    return overviewDisplayLineCount_;
}

int ScintillaEditorBridge::overviewDisplayLineForPosition(int utf16Position) const
{
    if (!ready_ || !documentSession_ || documentSession_->currentDifficultyId() <= 0 || utf16Position < 0
        || utf16Position > document_.text().size()) return -1;
    const int bytePosition = document_.bytePosition(utf16Position);
    const int documentLine = send(SCI_LINEFROMPOSITION, bytePosition);
    const int documentLineCount = send(SCI_GETLINECOUNT);
    if (documentLine < 0 || documentLine >= documentLineCount
        || !send(SCI_GETLINEVISIBLE, documentLine)) return -1;

    const int firstDisplayLine = send(SCI_VISIBLEFROMDOCLINE, documentLine);
    const int wrappedLineCount = qMax(1, int(send(SCI_WRAPCOUNT, documentLine)));
    const int lineHeight = send(SCI_TEXTHEIGHT, 0);
    if (firstDisplayLine < 0 || lineHeight <= 0) return -1;

    // Scintilla returns a viewport-relative y coordinate; topLine restores the absolute display row.
    const int y = send(SCI_POINTYFROMPOSITION, 0, bytePosition);
    const int displayLine = int(send(SCI_GETFIRSTVISIBLELINE))
        + int(std::floor(qreal(y) / lineHeight));
    if (displayLine < firstDisplayLine || displayLine >= firstDisplayLine + wrappedLineCount
        || send(SCI_DOCLINEFROMVISIBLE, displayLine) != documentLine) return -1;
    return displayLine;
}

void ScintillaEditorBridge::scheduleOverviewProjectionRefresh(int parts)
{
    if (!parts) return;
    overviewDirtyParts_ |= parts;
    if (overviewRefreshPending_) return;
    overviewRefreshPending_ = true;
    polish();
}

void ScintillaEditorBridge::refreshOverviewProjection()
{
    if (!ready_ || !overviewDirtyParts_) return;
    const int dirtyParts = overviewDirtyParts_;
    overviewDirtyParts_ = 0;
    bool changed = false;

    if (dirtyParts & OverviewDisplayLineCountDirty) {
        int displayLineCount = 0;
        if (documentSession_ && documentSession_->currentDifficultyId() > 0) {
            const int documentLineCount = send(SCI_GETLINECOUNT);
            // ContractionState keeps the total display-row count at the document's end boundary.
            displayLineCount = send(SCI_VISIBLEFROMDOCLINE, documentLineCount);
        }
        if (overviewDisplayLineCount_ != displayLineCount) {
            overviewDisplayLineCount_ = displayLineCount;
            changed = true;
        }
    }

    if (dirtyParts & OverviewMarkersDirty) {
        struct MarkerInterval {
            int lane;
            int startDisplayLine;
            int endDisplayLine;
        };
        QVector<MarkerInterval> intervals;
        const int documentLineCount = documentSession_ && documentSession_->currentDifficultyId() > 0
            ? int(send(SCI_GETLINECOUNT)) : 0;
        const auto appendDiagnosticRows = [this, &intervals, documentLineCount](const QVector<AnalysisDecoration>& rows) {
            for (const auto& row : rows) {
                const int line = row.line;
                if (line <= 0 || line > documentLineCount) continue;
                const int logicalLine = line - 1;
                const int start = document_.lineStart(logicalLine);
                const int end = document_.utf16Position(send(SCI_GETLINEENDPOSITION, logicalLine));
                const int column = qMax(1, row.column);
                const int position = start + qMin(column - 1, qMax(0, end - start));
                const int displayLine = overviewDisplayLineForPosition(position);
                if (displayLine < 0 || displayLine >= overviewDisplayLineCount_) continue;
                const int lane = row.warning ? 0 : 2;
                intervals.append({lane, displayLine, displayLine});
            }
        };
        if (overviewDisplayLineCount_ > 0) {
            appendDiagnosticRows(overviewSyntaxRows_);
            appendDiagnosticRows(overviewMuriRows_);
            for (const QVariant& value : bookmarks_) {
                const int line = value.toMap().value(QStringLiteral("line")).toInt();
                if (line <= 0 || line > documentLineCount) continue;
                const int displayLine = overviewDisplayLineForPosition(document_.lineStart(line - 1));
                if (displayLine >= 0 && displayLine < overviewDisplayLineCount_)
                    intervals.append({1, displayLine, displayLine});
            }
        }

        std::sort(intervals.begin(), intervals.end(), [](const MarkerInterval& left, const MarkerInterval& right) {
            if (left.lane != right.lane) return left.lane < right.lane;
            if (left.startDisplayLine != right.startDisplayLine)
                return left.startDisplayLine < right.startDisplayLine;
            return left.endDisplayLine < right.endDisplayLine;
        });
        QVariantList markers;
        for (const MarkerInterval& interval : intervals) {
            if (!markers.isEmpty()) {
                QVariantMap previous = markers.last().toMap();
                if (previous.value(QStringLiteral("lane")).toInt() == interval.lane
                    && interval.startDisplayLine <= previous.value(QStringLiteral("endDisplayLine")).toInt() + 1) {
                    previous.insert(QStringLiteral("endDisplayLine"),
                        qMax(previous.value(QStringLiteral("endDisplayLine")).toInt(), interval.endDisplayLine));
                    markers.last() = previous;
                    continue;
                }
            }
            markers.append(QVariantMap{
                {QStringLiteral("lane"), interval.lane},
                {QStringLiteral("startDisplayLine"), interval.startDisplayLine},
                {QStringLiteral("endDisplayLine"), interval.endDisplayLine},
            });
        }
        if (overviewMarkers_ != markers) {
            overviewMarkers_ = std::move(markers);
            changed = true;
        }
    }

    if (dirtyParts & OverviewCurrentLineDirty) {
        int currentDisplayLine = -1;
        bool useFollowPosition = false;
        if (ready_ && documentSession_ && documentSession_->currentDifficultyId() > 0) {
            useFollowPosition = !hasActiveFocus() && styler_.following();
            const int position = useFollowPosition ? followCaretPosition_ : cursorPosition();
            currentDisplayLine = overviewDisplayLineForPosition(position);
        }
        if (overviewCurrentDisplayLine_ != currentDisplayLine
            || overviewFollowing_ != useFollowPosition) {
            overviewCurrentDisplayLine_ = currentDisplayLine;
            overviewFollowing_ = useFollowPosition;
            changed = true;
        }
    }
    if (changed) emit overviewChanged();
}
void ScintillaEditorBridge::refreshSettings()
{
    if (!controller_) return;
    const bool overwrite = controller_->overwriteMode();
    const bool overwriteChanged = overwriteMode_ != overwrite;
    overwriteMode_ = overwrite;
    send(SCI_SETOVERTYPE, overwrite);
    setFlag(ItemAcceptsInputMethod, !controller_->imeInputDisabled());
    if (overwriteChanged) emit appearanceChanged();
}
void ScintillaEditorBridge::publishContext(bool userCaret)
{
    if (!ready_ || !documentSession_ || !syncController_) return;
    const int difficulty = documentSession_->currentDifficultyId();
    const auto revision = documentSession_->documentRevision();
    syncController_->setEditorReadiness(difficulty, revision, navigationVisible_);
    syncController_->setEditorContext(difficulty, revision, document_.utf16Position(send(SCI_GETANCHOR)), cursorPosition(),
                                      hasActiveFocus(), imeComposing_, cursorLine(), cursorColumn(),
                                      userCaret && !imeComposing_ && !programmatic_ && !synchronizing_);
}
void ScintillaEditorBridge::refreshSelection(bool userCaret)
{
    const int anchor = send(SCI_GETANCHOR);
    const int caret = send(SCI_GETCURRENTPOS);
    if (anchor == reportedAnchor_ && caret == reportedCaret_) return;
    reportedAnchor_ = anchor;
    reportedCaret_ = caret;
    scheduleOverviewProjectionRefresh(OverviewCurrentLineDirty);
    emit selectionChanged();
    if (!synchronizing_ && !handlingIme_) {
        publishContext(userCaret);
        if (controller_ && userCaret)
            controller_->updateCompletion(document_.text(), cursorPosition());
    }
}
void ScintillaEditorBridge::revealPosition(int utf16, bool center)
{
    send(SCI_ENSUREVISIBLE, send(SCI_LINEFROMPOSITION, document_.bytePosition(utf16)));
    // Scintilla 的文本坐标包含换行后的子行，用该坐标定位目标显示行。
    const QRectF rect = positionToRectangle(utf16);
    if (!center && rect.top() >= 0 && rect.bottom() <= height()) return;
    const int first = send(SCI_GETFIRSTVISIBLELINE);
    const qreal displacement = rect.center().y() - height() / 2;
    const int target = qBound(0, first + qRound(displacement / qMax(1.0, rect.height())), vertical_scroll_max());
    // ScintillaQuick rebuilds its render snapshot for an explicit scroll request.
    if (target != first) scrollVertical(target);
}
void ScintillaEditorBridge::applyFollow(bool reveal)
{
    if (styler_.following() && documentSession_ && syncController_ && syncController_->followActive()
        && syncController_->followDifficultyId() == documentSession_->currentDifficultyId()
        && syncController_->followRevision() < documentSession_->documentRevision()) return;
    const bool active = documentSession_ && syncController_ && syncController_->followActive()
        && syncController_->followDifficultyId() == documentSession_->currentDifficultyId()
        && syncController_->followRevision() == documentSession_->documentRevision();
    if (active) followCaretPosition_ = syncController_->followCaret();
    styler_.follow(active, active ? syncController_->followStart() : 0,
                  active ? syncController_->followEnd() : 0);
    if (send(SCI_GETCARETSTYLE) != CARETSTYLE_INVISIBLE) send(SCI_SETCARETSTYLE, CARETSTYLE_INVISIBLE);
    emit followVisualChanged();
    if (reveal && active && navigationVisible_ && syncController_->followReveal())
        revealPosition(syncController_->followCaret(), syncController_->followPlaybackActive());
    scheduleOverviewProjectionRefresh(OverviewCurrentLineDirty);
}
void ScintillaEditorBridge::navigate(qulonglong sequence, int difficulty, qulonglong revision, int start, int end, bool focus, bool reveal)
{
    pendingNavigation_ = NavigationRequest{sequence, difficulty, revision,
        documentSession_->documentOpenGeneration(), start, end, focus, reveal};
    request_scene_graph_update(true, true, false);
}
void ScintillaEditorBridge::touchAuthoring(const QString& pad, QChar separator, int difficulty, qulonglong revision, int anchor, int position)
{
    if (!documentSession_ || !controller_ || imeComposing_ || difficulty != documentSession_->currentDifficultyId()
        || revision != documentSession_->documentRevision()) return;
    QScopedValueRollback guard(programmatic_, true);
    const auto tx = controller_->touchPadAuthoring(document_.text(), anchor, position, pad, separator);
    if (applyEditorTransaction(tx)) {
        forceActiveFocus();
        publishTouchAnchor(tx.transaction.touchTokenStart);
    }
}
void ScintillaEditorBridge::setVisualChartController(VisualChartEditorController* value)
{
    if (visualChartController_ == value) return;
    if (visualChartController_) disconnect(visualChartController_, nullptr, this, nullptr);
    visualChartController_ = value;
    if (value) {
        connect(value, &VisualChartEditorController::transactionRequested, this,
            [this](const simai::ChartEditVersion& version, const editor::SimaiTextEditTransaction& transaction) {
                if (!ready_ || !visualChartController_->enabled() || !documentSession_ || synchronizing_ || imeComposing_
                    || send(SCI_GETREADONLY) || version.documentOpenGeneration != generation_
                    || generation_ != documentSession_->documentOpenGeneration()
                    || version.difficultyId != documentSession_->currentDifficultyId()
                    || version.revision != synchronizedRevision_ || version.revision != documentSession_->documentRevision()
                    || document_.text() != documentSession_->chartText()) return;
                QScopedValueRollback guard(programmatic_, true);
                editor::SimaiTextEditResult result;
                result.consumed = true;
                result.transaction = transaction;
                applyEditorTransaction(result);
            });
        connect(value, &VisualChartEditorController::historyRequested, this, [this](bool forward) {
            if (!ready_ || !visualChartController_->enabled() || !documentSession_ || imeComposing_ || send(SCI_GETREADONLY)
                || generation_ != documentSession_->documentOpenGeneration()
                || synchronizedRevision_ != documentSession_->documentRevision()) return;
            if (forward) redo(); else undo();
        });
    }
    emit bindingsChanged();
}

void ScintillaEditorBridge::undo() { stepHistory(false); }
void ScintillaEditorBridge::redo() { stepHistory(true); }

void ScintillaEditorBridge::trimOffsetHistory(const QString& scope, bool resetUndo)
{
    // Losing a native marker also makes steps beyond it unreachable.
    const auto trim = [difficulty = scope.section(':', 1).toInt()](QList<OffsetStep>& stack) {
        for (auto i = stack.size(); i > 0; --i) {
            if (stack.at(i - 1).difficulty != difficulty) continue;
            stack.remove(0, i);
            break;
        }
    };
    if (resetUndo) trim(offsetUndo_);
    trim(offsetRedo_);
}

void ScintillaEditorBridge::stepHistory(bool redo)
{
    if (send(SCI_GETREADONLY)) return;
    QGuiApplication::inputMethod()->commit();
    if (controller_) controller_->closeCompletion();
    auto& from = redo ? offsetRedo_ : offsetUndo_;
    auto& to = redo ? offsetUndo_ : offsetRedo_;
    while (redo ? canRedo() : canUndo()) {
        pendingOffsetToken_ = 0;
        if (redo) send(SCI_REDO);
        else document_.undo();
        const int token = std::exchange(pendingOffsetToken_, 0);
        if (!token || !documentSession_) break;
        if (from.isEmpty() || from.constLast().token != token) {
            // Skip retired markers after an external edit or a new redo branch.
            if (std::ranges::find(from, token, &OffsetStep::token) == from.end()) continue;
            // Scintilla exposes the token only during the step. Put this isolated
            // marker back before publishing any change to the document or UI.
            send(redo ? SCI_UNDO : SCI_REDO);
            pendingOffsetToken_ = 0;
            documentSession_->notifyOffsetHistoryOrder(from.constLast().difficulty, redo);
            break;
        }
        const auto step = from.takeLast();
        if (documentSession_->metadataFirst() != (redo ? step.before : step.after)) {
            offsetUndo_.clear();
            offsetRedo_.clear();
            break;
        }
        to.append(step);
        documentSession_->setMetadataFirst(redo ? step.after : step.before);
        break;
    }
    if (!redo) refreshSelection(true);
    publishTouchUndoAnchor();
    emit availabilityChanged();
}
void ScintillaEditorBridge::publishTouchAnchor(int position)
{
    const int bounded = qBound(0, position, int(document_.text().size()));
    const int line = document_.lineAt(bounded);
    syncController_->setTouchPadPreviewAnchor(documentSession_->currentDifficultyId(),
        documentSession_->documentRevision(), line + 1, bounded - document_.lineStart(line) + 1);
}
void ScintillaEditorBridge::publishTouchUndoAnchor()
{
    if (pendingTouchAnchor_ >= 0 && documentSession_ && syncController_)
        publishTouchAnchor(pendingTouchAnchor_);
    pendingTouchAnchor_ = -1;
}
void ScintillaEditorBridge::cut() { send(SCI_CUT); }
void ScintillaEditorBridge::copy() { send(SCI_COPY); }
void ScintillaEditorBridge::paste() { send(SCI_PASTE); }
void ScintillaEditorBridge::selectAll() { send(SCI_SELECTALL); refreshSelection(true); }
void ScintillaEditorBridge::select(int anchor, int position)
{
    send(SCI_SETSELECTION, document_.bytePosition(position), document_.bytePosition(anchor));
    refreshSelection(!programmatic_);
}
void ScintillaEditorBridge::continueAtFollowCaret()
{
    if (!followCaretVisible()) return;
    // The preview already sits at the follow position; do not publish it back as a seek.
    QScopedValueRollback guard(programmatic_, true);
    setCursorPosition(qBound(0, followCaretPosition_, int(document_.text().size())));
}
void ScintillaEditorBridge::selectCurrentLine()
{
    const int line = cursorLine() - 1;
    select(document_.utf16Position(send(SCI_POSITIONFROMLINE, line)), document_.utf16Position(send(SCI_GETLINEENDPOSITION, line)));
}
void ScintillaEditorBridge::jumpToLine(int line)
{
    const int position = document_.utf16Position(send(SCI_POSITIONFROMLINE, qBound(0, line - 1, int(send(SCI_GETLINECOUNT)) - 1)));
    setCursorPosition(position);
    centerCursorInView();
    forceActiveFocus();
}
void ScintillaEditorBridge::centerCursorInView() { revealPosition(cursorPosition(), true); }
bool ScintillaEditorBridge::applyEditorTransaction(const miacode::editor::SimaiTextEditResult& result)
{
    if (!result.error.isEmpty() && documentSession_) {
        qWarning().noquote() << "MiaCode editor:" << result.error;
    }
    if (!result.consumed || send(SCI_GETREADONLY)) return false;
    const auto& tx = result.transaction;
    if (!tx.firstMetadata.isNull() && documentSession_) {
        const int token = nextContainerToken_++;
        offsetRedo_.clear();
        offsetUndo_.append({token, documentSession_->currentDifficultyId(),
                            documentSession_->metadataFirst(), tx.firstMetadata});
        send(SCI_BEGINUNDOACTION);
        send(SCI_ADDUNDOACTION, token, 0);
        send(SCI_ENDUNDOACTION);
        documentSession_->setMetadataFirst(tx.firstMetadata);
        synchronizeDocument();
        emit availabilityChanged();
        return true;
    }
    const bool caretChanged = tx.anchor != document_.utf16Position(send(SCI_GETANCHOR))
        || tx.position != cursorPosition();
    if (tx.hasEdit || caretChanged) {
        QScopedValueRollback guard(synchronizing_, true);
        if (tx.hasEdit) {
            send(SCI_BEGINUNDOACTION);
            send(SCI_SETTARGETSTART, document_.bytePosition(tx.replacementStart));
            send(SCI_SETTARGETEND, document_.bytePosition(tx.replacementEnd));
            const QByteArray replacement = tx.replacementText.toUtf8();
            sends(SCI_REPLACETARGET, replacement.size(), replacement.constData());
            if (tx.touchTokenStart >= 0) {
                const int token = nextContainerToken_++;
                touchUndoAnchors_.insert(token, {document_.scope(), tx.touchTokenStart});
                send(SCI_ADDUNDOACTION, token, 0);
            }
            send(SCI_ENDUNDOACTION);
        }
        select(tx.anchor, tx.position);
        send(SCI_SCROLLCARET);
    }
    if (tx.hasEdit) textMutated();
    else if (caretChanged) {
        publishContext(!programmatic_);
        if (controller_ && !programmatic_)
            controller_->updateCompletion(document_.text(), cursorPosition());
    }
    return true;
}
void ScintillaEditorBridge::acceptCompletionFromPopup()
{
    if (!controller_) return;
    applyEditorTransaction(controller_->acceptCompletion(document_.text(), document_.utf16Position(send(SCI_GETANCHOR)), cursorPosition()));
    forceActiveFocus();
}
void ScintillaEditorBridge::dropDocument(const QString& key)
{
    QScopedValueRollback guard(synchronizing_, true);
    const bool current = document_.scope() == key;
    document_.drop(key);
    trimOffsetHistory(key, true);
    touchUndoAnchors_.removeIf([&key](auto it) { return it.value().scope == key; });
    if (current) {
        resetCaretTracking();
        styler_.reset();
        bookmarks_.clear();
        overviewSyntaxRows_.clear();
        overviewMuriRows_.clear();
        emit bookmarksChanged();
        emit selectionChanged();
        emit availabilityChanged();
        scheduleOverviewProjectionRefresh(OverviewAllDirty);
    }
}
void ScintillaEditorBridge::configureSearch(const QString& query, const QString& replacement, bool matchCase, bool wholeWord)
{
    setFindText(query); setReplacementText(replacement);
    setFindOptions((matchCase ? SCFIND_MATCHCASE : 0) | (wholeWord ? SCFIND_WHOLEWORD : 0));
}
void ScintillaEditorBridge::seekPreviewToCaret()
{
    if (syncController_ && documentSession_ && selectionStart() == selectionEnd())
        syncController_->seekPreviewToEditorLocation(documentSession_->currentDifficultyId(), documentSession_->documentRevision(), cursorLine(), cursorColumn());
}
void ScintillaEditorBridge::exportSelectionRange()
{
    if (syncController_ && documentSession_ && selectionStart() != selectionEnd())
        syncController_->requestSelectionRangeExport(documentSession_->currentDifficultyId(), documentSession_->documentRevision(), selectionStart(), selectionEnd());
}
void ScintillaEditorBridge::exportSelectionGif()
{
    if (syncController_ && documentSession_ && selectionStart() != selectionEnd())
        syncController_->requestSelectionRangeExport(documentSession_->currentDifficultyId(), documentSession_->documentRevision(), selectionStart(), selectionEnd(), true);
}
bool ScintillaEditorBridge::applyNormalization(const QVariantMap& options)
{
    return documentSession_ && applyEditorTransaction(documentSession_->normalizeChartSelection(document_.text(), selectionStart(), selectionEnd(), options));
}
bool ScintillaEditorBridge::applyChartTransform(const QString& operation)
{
    return documentSession_ && applyEditorTransaction(documentSession_->transformChartSelection(document_.text(), selectionStart(), selectionEnd(), operation));
}
bool ScintillaEditorBridge::createBookmarkAtLine(int line, const QString& title)
{
    if (!controller_ || line < 1 || line > document_.lineCount()) return false;
    const int start = document_.lineStart(line - 1);
    const int end = document_.utf16Position(send(SCI_GETLINEENDPOSITION, line - 1));
    return applyEditorTransaction(controller_->createBookmark(document_.text().mid(start, end - start), start, title));
}
bool ScintillaEditorBridge::renameBookmarkAtLine(int line, const QString& title)
{
    if (!controller_ || line < 1 || line > document_.lineCount()) return false;
    const int start = document_.lineStart(line - 1);
    const int end = document_.utf16Position(send(SCI_GETLINEENDPOSITION, line - 1));
    return applyEditorTransaction(controller_->renameBookmark(document_.text().mid(start, end - start), start, title));
}
bool ScintillaEditorBridge::deleteBookmarkAtLine(int line)
{
    if (!controller_ || line < 1 || line > document_.lineCount()) return false;
    const int start = document_.lineStart(line - 1);
    const int end = document_.utf16Position(send(SCI_GETLINEENDPOSITION, line - 1));
    return applyEditorTransaction(controller_->deleteBookmark(document_.text().mid(start, end - start), start));
}
void ScintillaEditorBridge::beginUserInteraction()
{
    viewportToRestore_.reset();
    if (pendingNavigation_) {
        const auto sequence = pendingNavigation_->sequence;
        pendingNavigation_.reset();
        syncController_->acknowledgeNavigation(sequence, false);
    }
    if (syncController_ && documentSession_)
        syncController_->beginPointerInteraction(documentSession_->currentDifficultyId(), documentSession_->documentRevision());
}
void ScintillaEditorBridge::mousePressEvent(QMouseEvent* event)
{
    mouseDragging_ = false;
    beginUserInteraction();
    if (event->button() == Qt::RightButton) {
        int gutterWidth = 0;
        for (int margin = 0; margin < send(SCI_GETMARGINS); ++margin)
            gutterWidth += send(SCI_GETMARGINWIDTHN, margin);
        if (event->position().x() >= 0 && event->position().x() < gutterWidth) {
            const int position = send(SCI_POSITIONFROMPOINT, gutterWidth + send(SCI_GETMARGINLEFT), qRound(event->position().y()));
            const int line = send(SCI_LINEFROMPOSITION, position) + 1;
            forceActiveFocus();
            emit bookmarkMenuRequested(line, event->position().x(), event->position().y());
            event->accept();
            return;
        }
        prepareEditorContextMenu(*this, event->position());
        emit selectionChanged();
        updatePolish();
        emit contextMenuRequested(event->position().x(), event->position().y());
        refreshSelection(!programmatic_);
        event->accept();
        return;
    }
    ScintillaQuick_item::mousePressEvent(event);
    refreshSelection(!programmatic_);
}
void ScintillaEditorBridge::mouseMoveEvent(QMouseEvent* event)
{
    if (event->buttons().testFlag(Qt::LeftButton))
        mouseDragging_ = true;
    ScintillaQuick_item::mouseMoveEvent(event);
}
void ScintillaEditorBridge::mouseReleaseEvent(QMouseEvent* event)
{
    mouseDragging_ = false;
    ScintillaQuick_item::mouseReleaseEvent(event);
    refreshSelection(!programmatic_);
    if (event->button() == Qt::LeftButton && (event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier))) seekPreviewToCaret();
}
void ScintillaEditorBridge::wheelEvent(QWheelEvent* event)
{
    beginUserInteraction();
    const bool shift = event->modifiers().testFlag(Qt::ShiftModifier);
    if (!autoWrap_ && (shift || std::abs(event->pixelDelta().x()) > std::abs(event->pixelDelta().y())
        || std::abs(event->angleDelta().x()) > std::abs(event->angleDelta().y()))) {
        const int pixels = shift ? event->pixelDelta().y() : event->pixelDelta().x();
        const int angle = shift ? event->angleDelta().y() : event->angleDelta().x();
        const qreal delta = pixels ? pixels : qreal(angle) / 120
            * send(SCI_TEXTWIDTH, STYLE_DEFAULT, reinterpret_cast<sptr_t>("M"))
            * QGuiApplication::styleHints()->wheelScrollLines();
        scrollHorizontal(int(send(SCI_GETXOFFSET)) - qRound(delta));
        event->accept();
        return;
    }
    if (event->phase() == Qt::ScrollBegin) wheelRemainder_ = 0;
    if (!event->pixelDelta().isNull()
        && (event->phase() != Qt::NoScrollPhase || event->angleDelta().isNull())) {
        wheelRemainder_ -= qreal(event->pixelDelta().y()) / qMax(1, int(send(SCI_TEXTHEIGHT, 0)));
    } else {
        wheelRemainder_ -= qreal(event->angleDelta().y()) / 120 * QGuiApplication::styleHints()->wheelScrollLines();
    }
    const int rows = int(std::trunc(wheelRemainder_));
    wheelRemainder_ -= rows;
    if (rows != 0) scrollVertical(int(send(SCI_GETFIRSTVISIBLELINE)) + rows);
    if (event->phase() == Qt::ScrollEnd) wheelRemainder_ = 0;
    event->accept();
}
void ScintillaEditorBridge::inputMethodEvent(QInputMethodEvent* event)
{
    if ((documentSession_ && documentSession_->playbackReadOnly()) || (controller_ && controller_->imeInputDisabled())) { event->accept(); return; }
    {
        QScopedValueRollback guard(handlingIme_, true);
        imeComposing_ = !event->preeditString().isEmpty() && event->commitString().isEmpty();
        QInputMethodEvent normalized(event->preeditString(), event->attributes());
        const QString commit = controller_ && controller_->halfWidthInputEnabled() ? normalizeSimaiInput(event->commitString()) : event->commitString();
        normalized.setCommitString(commit, event->replacementStart(), event->replacementLength());
        const bool committed = !commit.isEmpty();
        if (committed) send(SCI_BEGINUNDOACTION);
        ScintillaQuick_item::inputMethodEvent(&normalized);
        if (controller_ && committed && commit.size() == 1 && controller_->autoCompletionEnabled()
            && !controller_->overwriteMode() && !controller_->completionActive()) {
            const QChar glyph = commit.front();
            const QChar closing = miacode::editor::closingBracketFor(glyph);
            bool closingPresent = false;
            if (!closing.isNull()) {
                const int caret = cursorPosition();
                if (caret >= document_.text().size() || document_.text().at(caret) != closing) {
                    const QByteArray closingText = QString(closing).toUtf8();
                    sends(SCI_INSERTTEXT, send(SCI_GETCURRENTPOS), closingText.constData());
                }
                closingPresent = true;
            }
            controller_->triggerCompletion(glyph, document_.text(), cursorPosition(), closingPresent);
        }
        if (committed) send(SCI_ENDUNDOACTION);
        event->setAccepted(normalized.isAccepted());
    }
    emit imeComposingChanged();
    if (imeComposing_) {
        if (syncController_) syncController_->setTouchPadControlHold(false);
        publishContext(false);
    } else textMutated();
}
}
