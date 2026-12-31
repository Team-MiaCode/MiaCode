#include "app/runtime/playback/PlaybackCoordinator.h"
#include "app/runtime/Session.h"

#include "app/services/ApplicationServices.h"
#include "app/services/EditorSyncController.h"
#include "core/video/PreviewInteractionConfig.h"

#include <QtCore>

double miacode::runtime::PlaybackCoordinator::touchPadAuthoringAnchoredSecond(double previewSecond) const
{
    if (state_.touchPadAuthoringAnchorSeekSecond_ < 0.0) {
        return previewSecond;
    }
    return qAbs(previewSecond - state_.touchPadAuthoringAnchorSeekSecond_)
            <= miacode::preview_interaction::kTouchPadAuthoringAnchorToleranceSeconds
        ? state_.touchPadAuthoringAnchorTokenSecond_
        : previewSecond;
}

void miacode::runtime::PlaybackCoordinator::setTouchPadAuthoringAnchor(double seekSecond, double tokenSecond)
{
    state_.touchPadAuthoringAnchorSeekSecond_ = seekSecond;
    state_.touchPadAuthoringAnchorTokenSecond_ = tokenSecond;
}

// Moved in verbatim from Session::clearPreviewFollowDecoration
// (validation/ValidationFlow.cpp) — the body only ever touched the editor-sync
// controller, which the coordinator reaches directly via services_.editorSync().
void miacode::runtime::PlaybackCoordinator::clearPreviewFollowDecoration()
{
    miacode::EditorFollowState follow;
    follow.playbackActive = state_.playing_;
    services_.editorSync().publishFollow(follow);
}

void miacode::runtime::PlaybackCoordinator::updatePreviewFollowDecorationForTimelineBlueLine(
    double second,
    bool ensureVisible,
    qint64* resolveElapsedNs,
    qint64* followOverlayElapsedNs,
    miacode::timeline::model::Model::FollowSpan* spanOut)
{
    if (resolveElapsedNs != nullptr) {
        *resolveElapsedNs = 0;
    }
    if (followOverlayElapsedNs != nullptr) {
        *followOverlayElapsedNs = 0;
    }
    if (spanOut != nullptr) {
        *spanOut = miacode::timeline::model::Model::FollowSpan();
    }
    if (!state_.previewFollowEnabled_ || !hasActiveDifficulty()) {
        clearPreviewFollowDecoration();
        invalidatePreviewFollowBindingCache();
        return;
    }

    const double anchoredSecond = touchPadAuthoringAnchoredSecond(second);
    miacode::timeline::model::Model::FollowBinding binding;
    bool resolved = cachedPreviewFollowBindingContainsSecond(anchoredSecond);
    if (resolved) {
        binding = state_.previewFollowBindingCache_;
    } else {
        QElapsedTimer timer;
        timer.start();
        resolved = state_.timeline_.model_.resolvePreviewFollowBinding(
            qMax(0.0, anchoredSecond), &binding);
        if (resolveElapsedNs != nullptr) {
            *resolveElapsedNs = timer.nsecsElapsed();
        }
        if (resolved) {
            cachePreviewFollowBinding(binding);
        } else {
            invalidatePreviewFollowBindingCache();
        }
    }
    if (!resolved || !binding.resolved) {
        clearPreviewFollowDecoration();
        return;
    }
    if (spanOut != nullptr) {
        *spanOut = binding.span;
    }

    QElapsedTimer timer;
    timer.start();
    miacode::EditorFollowState follow;
    follow.difficultyId = activeDifficultyId();
    // The workspace revision QML last committed — the same identity
    // requestEditorNavigation publishes, and the one the editor compares
    // against. This used to carry the validation snapshot's revision instead,
    // which is state_.timeline_.timelineRevision_: a different counter that only advances on
    // some of the commits the workspace counts, so a single difficulty switch
    // was enough to put the two permanently out of step and silently kill
    // 代码跟随 for the rest of the session.
    follow.revision = documents_.appliedWorkspaceRevision();
    follow.start = binding.span.startPosition;
    follow.end = binding.span.endPositionExclusive;
    follow.caret = binding.span.cursorPosition;
    follow.active = true;
    follow.reveal = ensureVisible;
    follow.playbackActive = state_.playing_;
    services_.editorSync().publishFollow(follow);
    if (followOverlayElapsedNs != nullptr) {
        *followOverlayElapsedNs = timer.nsecsElapsed();
    }
}

void miacode::runtime::PlaybackCoordinator::syncEditorCursorToPreviewSecond(
    double second,
    bool centerView,
    bool ensureVisibleWhenPaused)
{
    if (state_.suppressTimelineCursorSync_ || !hasActiveDifficulty()) {
        clearPreviewFollowDecoration();
        if (!hasActiveDifficulty()) {
            invalidatePreviewFollowBindingCache();
        }
        return;
    }

    const bool reveal = state_.previewFollowEnabled_
        && (state_.playing_ ? centerView : ensureVisibleWhenPaused);
    updatePreviewFollowDecorationForTimelineBlueLine(second, reveal);
}
