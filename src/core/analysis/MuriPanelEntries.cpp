#include "core/analysis/MuriPanelEntries.h"

#include <QHash>
#include <QSet>
#include <QtMath>

#include "core/chart/parser/SimaiParser.h"
#include "common/TaskCancellation.h"

namespace {

using miacode::muri::MuriPanelEntry;

bool keepDenseOverlapPanelIssue(MuriKind kind, double second, QHash<qint64, int>* keptOverlapCountBySecond)
{
    if (kind != MuriKind::Overlap || keptOverlapCountBySecond == nullptr) {
        return true;
    }

    const qint64 secondKey = qRound64(second * 1000000.0);
    const int keptCount = keptOverlapCountBySecond->value(secondKey, 0);
    if (keptCount >= 1) {
        return false;
    }
    keptOverlapCountBySecond->insert(secondKey, keptCount + 1);
    return true;
}

struct MuriPanelAnchor {
    bool valid = false;
    double second = 0.0;
    int line = 1;
    int col = 1;
};

bool muriPanelAnchorComesBefore(const MuriPanelAnchor& left, const MuriPanelAnchor& right)
{
    if (!left.valid) {
        return false;
    }
    if (!right.valid) {
        return true;
    }
    if (left.second + 1e-6 < right.second) {
        return true;
    }
    if (right.second + 1e-6 < left.second) {
        return false;
    }
    if (left.line != right.line) {
        return left.line < right.line;
    }
    return left.col < right.col;
}

MuriPanelAnchor earlierMuriPanelAnchor(const MuriPanelAnchor& first, const MuriPanelAnchor& second)
{
    return muriPanelAnchorComesBefore(second, first) ? second : first;
}

MuriPanelAnchor muriPanelAnchorFromReferenceNote(const MuriStaticReferenceNote& note)
{
    MuriPanelAnchor anchor;
    anchor.valid = true;
    anchor.second = note.second;
    anchor.line = note.line;
    anchor.col = note.col;
    return anchor;
}

QString simpleNoteConfigToken(int lane, bool hasProtection, bool isHold)
{
    QString token;
    if (lane >= 1 && lane <= 8) {
        token = QString::number(lane);
    }
    if (token.isEmpty()) {
        return token;
    }
    if (hasProtection) {
        token += QLatin1Char('x');
    }
    if (isHold) {
        token += QLatin1Char('h');
    }
    return token;
}

QString muriStaticReferenceConfigText(const MuriStaticReferenceNote& note)
{
    if (note.headStarTapLike) {
        // Preserve the star-facing label even when the helper now behaves like
        // an ordinary tap during Muri analysis.
        const QString token = simpleNoteConfigToken(note.lane, note.hasProtection, false);
        const QString base = token.isEmpty()
            ? QStringLiteral("star")
            : QStringLiteral("star %1").arg(token);
        return note.hasProtection ? QStringLiteral("protected %1").arg(base) : base;
    }

    const QString markerType = note.markerType.trimmed().toLower();
    const QString pad = note.pad.trimmed().toUpper();
    if (markerType == QLatin1String("tap")) {
        const QString token = simpleNoteConfigToken(note.lane, note.hasProtection, false);
        const QString base = token.isEmpty()
            ? QStringLiteral("tap")
            : QStringLiteral("tap %1").arg(token);
        return note.hasProtection ? QStringLiteral("protected %1").arg(base) : base;
    }
    if (markerType == QLatin1String("hold")) {
        const QString token = simpleNoteConfigToken(note.lane, note.hasProtection, true);
        const QString base = token.isEmpty()
            ? QStringLiteral("hold")
            : QStringLiteral("hold %1").arg(token);
        return note.hasProtection ? QStringLiteral("protected %1").arg(base) : base;
    }
    if (markerType == QLatin1String("touch")) {
        return pad.isEmpty() ? QStringLiteral("touch") : QStringLiteral("touch %1").arg(pad);
    }
    if (markerType == QLatin1String("touch_hold")) {
        return pad.isEmpty() ? QStringLiteral("touch-hold") : QStringLiteral("touch-hold %1").arg(pad);
    }
    if (markerType == QLatin1String("slide")) {
        const QString trackKey = !note.slideDisplayKey.trimmed().isEmpty()
            ? note.slideDisplayKey.trimmed()
            : (note.slideTrackKey.trimmed().isEmpty()
                  ? QStringLiteral("%1->%2").arg(note.lane).arg(note.endLane)
                  : note.slideTrackKey.trimmed());
        return QStringLiteral("slide %1").arg(trackKey);
    }
    if (markerType == QLatin1String("wifi")) {
        const QString trackKey = !note.slideDisplayKey.trimmed().isEmpty()
            ? note.slideDisplayKey.trimmed()
            : (note.slideTrackKey.trimmed().isEmpty()
                  ? QStringLiteral("%1w%2").arg(note.lane).arg(note.endLane)
                  : note.slideTrackKey.trimmed());
        return QStringLiteral("wifi %1").arg(trackKey);
    }
    return markerType;
}

MuriDetailArgs buildMuriStaticReferenceDetailArgs(
    const MuriStaticReference& reference,
    MuriDetailKind* detailKind)
{
    const QString affectedText = muriStaticReferenceConfigText(*reference.affected);
    const QString causeText = muriStaticReferenceConfigText(*reference.cause);
    const double gapMs = qAbs(reference.deltaSecond) * 1000.0;
    MuriDetailArgs args;
    args.left = causeText;
    args.right = affectedText;
    args.gapText = QStringLiteral("%1 ms").arg(QString::number(gapMs, 'f', 1));
    args.alert = reference.alertLevel;
    if (reference.kind == MuriKind::SlideHeadTap) {
        if (detailKind != nullptr) {
            *detailKind = reference.slideHeadHasTapOnSlide
                ? MuriDetailKind::SlideHeadStartEarlyJudge
                : MuriDetailKind::SlideHeadJumpStartEarlyJudge;
        }
        return args;
    }
    if (reference.kind == MuriKind::TapOnSlide) {
        if (detailKind != nullptr) {
            *detailKind = MuriDetailKind::TapOnSlideCollide;
        }
        return args;
    }
    if (reference.kind == MuriKind::Overlap) {
        args.left = affectedText;
        args.right = causeText;
        if (detailKind != nullptr) {
            *detailKind = MuriDetailKind::FormedOverlapSamePosition;
        }
        return args;
    }

    args.left = causeText;
    args.right.clear();
    args.gapText.clear();
    args.deltaText = reference.hasDelta
        ? QStringLiteral("%1 ms").arg(QString::number(reference.deltaSecond * 1000.0, 'f', 1))
        : QString();
    if (detailKind != nullptr) {
        *detailKind = MuriDetailKind::StaticReference;
    }
    return args;
}

MuriPanelEntry makeMuriPanelEntry(const MuriDiagnostic& diagnostic)
{
    MuriPanelEntry entry;
    entry.kind = diagnostic.kind;
    entry.alertLevel = diagnostic.alertLevel;
    entry.second = diagnostic.anchorSecond;
    entry.occurrenceSecond = diagnostic.second;
    entry.line = diagnostic.line;
    entry.col = diagnostic.col;
    entry.detailKind = diagnostic.detailKind;
    entry.detailArgs = diagnostic.detailArgs;
    entry.rawDetail = diagnostic.detail.isEmpty()
        ? renderMuriDetail(entry.detailKind, entry.detailArgs, SimaiValidationLocale::English)
        : diagnostic.detail;
    return entry;
}

MuriPanelEntry makeMuriPanelEntry(const MuriStaticReference& reference)
{
    MuriPanelEntry entry;
    entry.isStatic = true;
    entry.kind = reference.kind;
    entry.alertLevel = reference.alertLevel;
    const MuriPanelAnchor affectedAnchor = muriPanelAnchorFromReferenceNote(*reference.affected);
    const MuriPanelAnchor anchor = affectedAnchor;
    entry.second = anchor.valid ? anchor.second : reference.affected->second;
    entry.occurrenceSecond = reference.affected->second;
    entry.line = anchor.valid ? anchor.line : reference.affected->line;
    entry.col = anchor.valid ? anchor.col : reference.affected->col;
    entry.detailArgs = buildMuriStaticReferenceDetailArgs(reference, &entry.detailKind);
    entry.rawDetail = renderMuriDetail(
        entry.detailKind,
        entry.detailArgs,
        SimaiValidationLocale::English);
    return entry;
}

}  // namespace

namespace miacode::muri {

QVector<MuriPanelEntrySource> selectVisibleMuriPanelEntries(
    const MuriAnalysisReport& analysisReport,
    const QVector<MuriStaticReference>& staticReferences)
{
    QVector<MuriPanelEntrySource> sources;
    sources.reserve(analysisReport.diagnostics.size());
    QHash<qint64, int> keptOverlapCountBySecond;
    QSet<QPair<double, int>> keptWifiStarts;
    QSet<QPair<int, QPair<int, int>>> keptIssueKeys;
    const auto append = [&](MuriPanelEntrySource source) {
        if (!keepDenseOverlapPanelIssue(source.kind, source.second, &keptOverlapCountBySecond)) return;
        const auto key = qMakePair(static_cast<int>(source.kind),
                                  qMakePair(qMax(1, source.line), qMax(1, source.col)));
        if (keptIssueKeys.contains(key)) return;
        keptIssueKeys.insert(key);
        sources.append(source);
    };
    for (int index = 0; index < staticReferences.size(); ++index) {
        miacode::task::CancellationScope::checkpoint();
        const auto& reference = staticReferences.at(index);
        append({true, index, reference.kind, reference.alertLevel,
                reference.affected->second, reference.affected->line, reference.affected->col});
    }
    for (int index = 0; index < analysisReport.diagnostics.size(); ++index) {
        miacode::task::CancellationScope::checkpoint();
        const auto& diagnostic = analysisReport.diagnostics.at(index);
        const MuriPanelEntrySource source{false, index, diagnostic.kind, diagnostic.alertLevel,
                                          diagnostic.anchorSecond, diagnostic.line, diagnostic.col};
        // As shorter Wifi tracks finish, the earliest participating column can
        // change. Keep the first contact for navigation, independent of spelling.
        if (diagnostic.kind == MuriKind::MultiTouch && diagnostic.sharedWifiLane != 0) {
            const auto start = qMakePair(diagnostic.anchorSecond, diagnostic.sharedWifiLane);
            if (keptWifiStarts.contains(start)) continue;
            keptWifiStarts.insert(start);
            sources.append(source);
        } else {
            append(source);
        }
    }
    return sources;
}

MuriPanelEntry resolveMuriPanelEntry(
    const MuriPanelEntrySource& source,
    const MuriAnalysisReport& analysisReport,
    const QVector<MuriStaticReference>& staticReferences)
{
    return source.isStatic ? makeMuriPanelEntry(staticReferences.at(source.index))
                           : makeMuriPanelEntry(analysisReport.diagnostics.at(source.index));
}

QVector<MuriPanelEntry> buildVisibleMuriPanelEntries(
    const MuriAnalysisReport& analysisReport,
    const QVector<MuriStaticReference>& staticReferences)
{
    const auto sources = selectVisibleMuriPanelEntries(analysisReport, staticReferences);
    QVector<MuriPanelEntry> entries;
    entries.reserve(sources.size());
    for (const auto& source : sources) {
        miacode::task::CancellationScope::checkpoint();
        entries.append(resolveMuriPanelEntry(source, analysisReport, staticReferences));
    }
    return entries;
}

}  // namespace miacode::muri
