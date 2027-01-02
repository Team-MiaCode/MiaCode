#include "app/services/ChartWorkspace.h"

#include "core/chart/document/SimaiTimingMetadata.h"

#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>

#include <utility>

namespace miacode {
namespace {

struct SourceFieldSpan {
    int valueLine = 1;
    int valueColumn = 1;
};

struct EffectiveSourceSpans {
    QHash<int, SourceFieldSpan> inote;
    QHash<int, SourceFieldSpan> level;

    SourceFieldSpan forDifficulty(int difficultyId) const
    {
        return inote.contains(difficultyId)
            ? inote.value(difficultyId) : level.value(difficultyId);
    }
};

EffectiveSourceSpans effectiveSourceSpans(const QString& source)
{
    EffectiveSourceSpans spans;
    const QRegularExpression header(QStringLiteral(R"((?m)^[^\S\r\n]*&(inote|lv)_(\d+)=)"));
    QRegularExpressionMatchIterator fields = header.globalMatch(source);
    while (fields.hasNext()) {
        const QRegularExpressionMatch match = fields.next();
        bool idOk = false;
        const int id = match.captured(2).toInt(&idOk);
        if (!idOk) continue;
        const int valueStart = match.capturedEnd(0);
        const int line = source.left(valueStart).count(QLatin1Char('\n')) + 1;
        const int lastNewline = source.lastIndexOf(QLatin1Char('\n'), valueStart - 1);
        const SourceFieldSpan span{line, valueStart - lastNewline};
        if (match.captured(1) == QLatin1String("inote")) {
            spans.inote.insert(id, span);
        } else {
            spans.level.insert(id, span);
        }
    }
    return spans;
}

// Same fallback order as MainWindow::activateInitialField: last-opened if it
// still exists, otherwise Master → Re:Master → Expert → Utage → Advanced →
// Basic → Easy. Empty or invalid inote slots are still difficulties; picking
// the smallest id would land the editor on a blank Basic in a Master chart.
int resolveOpenDifficultyId(const SimaiDocument& document, int requested)
{
    if (document.difficulty(requested) != nullptr) {
        return requested;
    }
    const QVector<int> ids = document.difficultyIds();
    if (ids.isEmpty()) {
        return 0;
    }
    static const int kPreferredOrder[] = {5, 6, 4, 7, 3, 2, 1};
    for (int id : kPreferredOrder) {
        if (ids.contains(id)) {
            return id;
        }
    }
    return ids.constFirst();
}

}  // namespace

ChartWorkspace::ChartWorkspace(QObject* parent)
    : QObject(parent)
{
}

ChartWorkspacePreflightResult ChartWorkspace::preflightSource(
    const QString& source, SimaiValidationLocale locale)
{
    ChartWorkspacePreflightResult result;
    result.candidate = SimaiDocument::fromText(source);
    const miacode::simai::SimaiTimingMetadata timing =
        miacode::simai::buildTimingMetadata(result.candidate);
    const EffectiveSourceSpans spans = effectiveSourceSpans(source);

    result.accepted = true;
    for (const int difficultyId : result.candidate.difficultyIds()) {
        const SimaiDifficultyData* difficulty = result.candidate.difficulty(difficultyId);
        if (difficulty == nullptr) continue;
        const SimaiValidationReport report = SimaiParser::buildValidationReport(
            difficulty->chart, locale, timing);
        const SourceFieldSpan span = spans.forDifficulty(difficultyId);
        for (const SimaiValidationIssue& issue : report.issues) {
            const int line = span.valueLine + issue.line - 1;
            const int column = issue.line == 1 ? span.valueColumn + issue.col - 1 : issue.col;
            const int endColumn = issue.line == 1
                ? span.valueColumn + issue.endCol - 1 : issue.endCol;
            result.issues.append({line, column, endColumn,
                issue.severity == SimaiValidationSeverity::Warning
                    ? ChartWorkspaceIssueSeverity::Warning : ChartWorkspaceIssueSeverity::Error,
                issue.displayMessage});
        }
        result.accepted = result.accepted && report.errorCount == 0;
    }
    return result;
}

ChartWorkspaceResult ChartWorkspace::openSource(
    const QString& source, const QString& filePath, int preferredDifficultyId, ChartDocumentOrigin origin)
{
    const ChartWorkspacePreflightResult preflight =
        preflightSource(source, SimaiValidationLocale::English);
    // Maidata field parse is the open gate. Chart-body diagnostics (empty
    // inote, unmatched brackets, unknown tokens) stay on the result for the
    // validation panel; they must not refuse the file. v1 loadDocument uses
    // SimaiDocument::fromText the same way.
    document_ = preflight.candidate;
    const int requestedDifficulty = preferredDifficultyId > 0
        ? preferredDifficultyId : activeDifficultyId_;
    activeDifficultyId_ = resolveOpenDifficultyId(document_, requestedDifficulty);
    filePath_ = filePath;
    origin_ = origin;
    restore_.reset();
    restoreSourceBytes_.reset();
    hasDocument_ = true;
    ++documentOpenGeneration_;
    // A new document arrives with the mode off. Whether the project's stored
    // preference may turn it back on is the application layer's decision, and
    // it is made without writing a single byte into the document.
    unifiedDesignerEnabled_ = false;
    sourceText_ = document_.toText();
    sourceLength_ = sourceText_.size();
    onlyChartsChanged_ = true;
    savedSourceText_ = sourceText_;
    savedDocument_ = document_;
    dirty_ = false;
    ChartWorkspaceResult result = commit();
    result.issues = preflight.issues;
    return result;
}

ChartWorkspaceResult ChartWorkspace::replaceSource(const QString& source)
{
    if (!hasDocument_) return reject();
    const ChartWorkspacePreflightResult preflight =
        preflightSource(source, SimaiValidationLocale::English);
    if (!preflight.accepted) return reject(preflight.issues);

    const QString canonicalSource = preflight.candidate.toText();
    if (canonicalSource == serializedSource()) return acceptWithoutChange();

    const int previousDifficulty = activeDifficultyId_;
    document_ = preflight.candidate;
    activeDifficultyId_ = document_.difficulty(previousDifficulty) != nullptr
        ? previousDifficulty : resolveOpenDifficultyId(document_, 0);
    refreshSourceAndDirty();
    return commit();
}

ChartWorkspaceResult ChartWorkspace::restoreBackup(
    const SimaiDocument& backup, const SimaiDocument& disk, const QByteArray& diskBytes)
{
    if (!hasDocument_ || isNetPreview()) return reject();
    // Keep the original editing session when the user tries several backups.
    // Each intermediate draft also has its own history entry.
    if (!restore_) {
        restore_.emplace(RestoreState{document_, activeDifficultyId_, unifiedDesignerEnabled_});
    }
    if (!restoreSourceBytes_) {
        restoreSourceBytes_ = diskBytes;
        savedDocument_ = disk;
        savedSourceText_ = disk.toText();
    }
    document_ = backup;
    activeDifficultyId_ = resolveOpenDifficultyId(document_, activeDifficultyId_);
    if (!document_.isUnifiedDesignerTriviallySafe()) unifiedDesignerEnabled_ = false;
    refreshSourceAndDirty();
    return commit();
}

bool ChartWorkspace::restoreSourceUnchanged(const QByteArray& bytes) const
{
    return !restoreSourceBytes_ || *restoreSourceBytes_ == bytes;
}

ChartWorkspaceResult ChartWorkspace::replaceActiveDifficultyChart(const QString& chartText)
{
    if (!hasDocument_) return reject();
    SimaiDifficultyData* difficulty = document_.difficulty(activeDifficultyId_);
    if (difficulty == nullptr) return reject();
    if (difficulty->chart == chartText) return acceptWithoutChange();

    // A visible source editor must be able to publish incomplete tokens while
    // the user is typing. Strict validation belongs to the complete-source
    // replacement transaction above, not this incremental text transaction.
    changeChart(*difficulty, chartText);
    return commit();
}

bool ChartWorkspace::updateDocumentField(
    ChartWorkspaceDocumentField field, const QString& value)
{
    if (!hasDocument_) return false;
    if (field == ChartWorkspaceDocumentField::Designer && unifiedDesignerEnabled_) {
        return unifyDesigners(value);
    }
    bool changed = false;
    switch (field) {
    case ChartWorkspaceDocumentField::Title:
        changed = document_.title != value;
        document_.title = value;
        break;
    case ChartWorkspaceDocumentField::Artist:
        changed = document_.artist != value;
        document_.artist = value;
        break;
    case ChartWorkspaceDocumentField::First:
        changed = document_.first != value;
        document_.first = value;
        break;
    case ChartWorkspaceDocumentField::Designer:
        changed = document_.designer != value;
        document_.designer = value;
        break;
    case ChartWorkspaceDocumentField::VideoPath:
        changed = document_.videoPath != value;
        document_.videoPath = value;
        break;
    }
    if (!changed) return false;
    refreshSourceAndDirty();
    commit();
    return true;
}

ChartWorkspaceResult ChartWorkspace::replaceExtraFields(const QString& value)
{
    return replaceExtraFields(value, QString());
}

ChartWorkspaceResult ChartWorkspace::replaceExtraFields(
    const QString& value, const QString& clockCount)
{
    if (!hasDocument_) return reject();

    const QVector<SimaiPropertyIssue> propertyIssues =
        SimaiDocument::invalidPropertyLineNumbers(value);
    if (!propertyIssues.isEmpty()) {
        QVector<ChartWorkspaceIssue> issues;
        issues.reserve(propertyIssues.size());
        for (const SimaiPropertyIssue& issue : propertyIssues) {
            issues.append({issue.line, issue.column, issue.endColumn,
                ChartWorkspaceIssueSeverity::Error,
                qtTrId("metadata.extra_field_format"),
                issue.code});
        }
        return reject(issues);
    }

    QVector<SimaiRawField> fields = SimaiDocument::parseUnmanagedFields(value, true);
    if (!clockCount.isNull()) {
        fields.append({QStringLiteral("clock_count"), clockCount});
    }
    SimaiDocument::ensureDefaultClockCount(&fields);
    if (fields == document_.extraFields) return acceptWithoutChange();
    document_.extraFields = std::move(fields);
    refreshSourceAndDirty();
    return commit();
}

bool ChartWorkspace::updateDifficultyField(
    int difficultyId, ChartWorkspaceDifficultyField field, const QString& value)
{
    if (!hasDocument_) return false;
    SimaiDifficultyData* difficulty = document_.difficulty(difficultyId);
    if (difficulty == nullptr) return false;
    if (field == ChartWorkspaceDifficultyField::Designer && unifiedDesignerEnabled_) {
        return unifyDesigners(value);
    }
    switch (field) {
    case ChartWorkspaceDifficultyField::Level:
        if (difficulty->level == value) return false;
        difficulty->level = value;
        break;
    case ChartWorkspaceDifficultyField::Designer:
        if (difficulty->designer == value) return false;
        difficulty->designer = value;
        break;
    }
    refreshSourceAndDirty();
    commit();
    return true;
}

bool ChartWorkspace::selectDifficulty(int difficultyId)
{
    if (!hasDocument_ || activeDifficultyId_ == difficultyId
        || document_.difficulty(difficultyId) == nullptr) {
        return false;
    }
    activeDifficultyId_ = difficultyId;
    commit();
    return true;
}

bool ChartWorkspace::addDifficulty(int difficultyId)
{
    if (!hasDocument_ || !SimaiDocument::isDifficultyId(difficultyId)
        || document_.difficulty(difficultyId) != nullptr) {
        return false;
    }
    SimaiDifficultyData& created = document_.ensureDifficulty(difficultyId);
    // Under the unified mode a new difficulty joins the shared name at birth.
    // The broadcast only fires on an edit, so without this seed the difficulty
    // would sit blank until the next designer edit — the v1 gap this replaces.
    if (unifiedDesignerEnabled_) created.designer = document_.designer;
    activeDifficultyId_ = difficultyId;
    refreshSourceAndDirty();
    commit();
    return true;
}

bool ChartWorkspace::removeDifficulty(int difficultyId)
{
    if (!hasDocument_ || document_.difficulty(difficultyId) == nullptr) return false;
    document_.removeDifficulty(difficultyId);
    if (activeDifficultyId_ == difficultyId) {
        activeDifficultyId_ = resolveOpenDifficultyId(document_, 0);
    }
    refreshSourceAndDirty();
    commit();
    return true;
}

bool ChartWorkspace::unifyDesigners(const QString& canonicalName)
{
    if (!hasDocument_) return false;
    bool changed = document_.designer != canonicalName;
    document_.designer = canonicalName;
    const QVector<QPair<int, QString>> designerSlots = document_.perDifficultyDesigners();
    for (const QPair<int, QString>& slot : designerSlots) {
        if (slot.second == canonicalName) continue;
        document_.setDesignerForSlot(slot.first, canonicalName);
        changed = true;
    }
    if (!changed) return false;
    refreshSourceAndDirty();
    commit();
    return true;
}

bool ChartWorkspace::setUnifiedDesignerEnabled(bool enabled)
{
    if (unifiedDesignerEnabled_ == enabled) return false;
    unifiedDesignerEnabled_ = enabled;
    // Mode only: no document field moves here, so dirty state must not move
    // either. The commit exists so the shell can repaint the checkbox.
    commit();
    return true;
}

bool ChartWorkspace::setDesignerForSlot(int difficultyId, const QString& name)
{
    if (!hasDocument_ || !SimaiDocument::isDifficultyId(difficultyId)) return false;
    if (unifiedDesignerEnabled_) return unifyDesigners(name);
    if (document_.designerForSlot(difficultyId) == name) return false;
    document_.setDesignerForSlot(difficultyId, name);
    refreshSourceAndDirty();
    commit();
    return true;
}

bool ChartWorkspace::upsertExtraField(const QString& key, const QString& value)
{
    if (!hasDocument_ || key.trimmed().isEmpty()) return false;
    QVector<SimaiRawField> fields = document_.extraFields;
    bool found = false;
    for (SimaiRawField& field : fields) {
        if (field.key.compare(key, Qt::CaseInsensitive) != 0) continue;
        if (field.value == value) return false;
        field.value = value;
        found = true;
        break;
    }
    if (!found) {
        fields.append({key, value});
    }
    SimaiDocument::ensureDefaultClockCount(&fields);
    if (fields == document_.extraFields) return false;
    document_.extraFields = std::move(fields);
    refreshSourceAndDirty();
    commit();
    return true;
}

bool ChartWorkspace::replaceDifficultyChart(int difficultyId, const QString& chartText)
{
    if (!hasDocument_) return false;
    SimaiDifficultyData* difficulty = document_.difficulty(difficultyId);
    if (difficulty == nullptr) return false;
    if (difficulty->chart == chartText) return false;
    changeChart(*difficulty, chartText);
    commit();
    return true;
}

bool ChartWorkspace::markSaved(const QString& filePath)
{
    if (!hasDocument_) return false;
    const QString nextFilePath = filePath.isEmpty() ? filePath_ : filePath;
    if (!dirty_ && !restorePending() && filePath_ == nextFilePath) return false;
    restore_.reset();
    restoreSourceBytes_.reset();
    savedSourceText_ = serializedSource();
    onlyChartsChanged_ = true;
    savedDocument_ = document_;
    dirty_ = false;
    if (filePath_ != nextFilePath) origin_ = ChartDocumentOrigin::Local;
    filePath_ = nextFilePath;
    commit();
    return true;
}

ChartWorkspaceResult ChartWorkspace::closeDocument()
{
    if (!hasDocument_) return acceptWithoutChange();
    restore_.reset();
    restoreSourceBytes_.reset();
    document_ = SimaiDocument();
    savedDocument_ = SimaiDocument();
    sourceText_.clear();
    sourceLength_ = 0;
    onlyChartsChanged_ = true;
    savedSourceText_.clear();
    filePath_.clear();
    origin_ = ChartDocumentOrigin::Local;
    activeDifficultyId_ = 0;
    hasDocument_ = false;
    dirty_ = false;
    unifiedDesignerEnabled_ = false;
    ++documentOpenGeneration_;
    return commit();
}

ChartWorkspaceResult ChartWorkspace::revertDifficultyChart(int difficultyId)
{
    if (!hasDocument_) return reject();
    if (difficultyId <= 0) {
        if (restore_) {
            document_ = restore_->previousDocument;
            activeDifficultyId_ = restore_->previousDifficulty;
            unifiedDesignerEnabled_ = restore_->previousUnifiedDesigner;
            restore_.reset();
            refreshSourceAndDirty();
            return commit();
        }
        if (!dirty_) return acceptWithoutChange();
        document_ = savedDocument_;
        activeDifficultyId_ = resolveOpenDifficultyId(document_, activeDifficultyId_);
        refreshSourceAndDirty();
        return commit();
    }
    SimaiDifficultyData* difficulty = document_.difficulty(difficultyId);
    const SimaiDifficultyData* saved = savedDocument_.difficulty(difficultyId);
    if (difficulty == nullptr) return reject();

    if (saved == nullptr) {
        // The current difficulty was added after the save point. Restore a
        // possible chart-less designer slot from that save point before
        // removing the materialized difficulty, otherwise discard would
        // silently lose a standalone &des_N record.
        document_.removeDifficulty(difficultyId);
        document_.setDesignerForSlot(
            difficultyId, savedDocument_.designerForSlot(difficultyId));
        activeDifficultyId_ = resolveOpenDifficultyId(document_, activeDifficultyId_);
    } else if (difficulty->chart == saved->chart) {
        return acceptWithoutChange();
    } else {
        difficulty->chart = saved->chart;
    }
    refreshSourceAndDirty();
    return commit();
}

bool ChartWorkspace::rebindSavePoint(const QString& savedSourceText)
{
    if (!hasDocument_ || restore_) return false;
    savedSourceText_ = savedSourceText;
    savedDocument_ = SimaiDocument::fromText(savedSourceText);
    // A recovery save point may contain noncanonical whitespace or field order.
    onlyChartsChanged_ = false;
    dirty_ = serializedSource() != savedSourceText_;
    commit();
    return true;
}

QVector<int> ChartWorkspace::computeDirtyDifficultyIds() const
{
    QVector<int> ids;
    if (!hasDocument_) return ids;
    for (const int id : document_.difficultyIds()) {
        const SimaiDifficultyData* current = document_.difficulty(id);
        const SimaiDifficultyData* saved = savedDocument_.difficulty(id);
        if (current == nullptr) continue;
        if (saved == nullptr || saved->chart != current->chart) {
            ids.append(id);
        }
    }
    return ids;
}

QString ChartWorkspace::textForSectionSave(int difficultyId) const
{
    if (!hasDocument_) return QString();
    return documentForSectionSave(difficultyId).toText();
}

SimaiDocument ChartWorkspace::documentForSectionSave(int difficultyId) const
{
    if (difficultyId == 0) return document_;
    SimaiDocument merged = savedDocument_;
    if (difficultyId == MetadataSection) {
        merged.title = document_.title;
        merged.artist = document_.artist;
        merged.first = document_.first;
        merged.designer = document_.designer;
        merged.videoPath = document_.videoPath;
        merged.extraFields = document_.extraFields;
        for (int id = 1; id <= 7; ++id) {
            const auto* current = document_.difficulty(id);
            const auto* saved = savedDocument_.difficulty(id);
            // Which difficulties exist is structure, like their levels and designers:
            // a deletion has no tab of its own left to be saved from.
            if (current == nullptr && saved != nullptr)
                merged.removeDifficulty(id);
            else if (current != nullptr && (saved != nullptr || !current->level.isEmpty()))
                merged.ensureDifficulty(id).level = current->level;
            merged.setDesignerForSlot(id, document_.designerForSlot(id));
        }
        return merged;
    }
    const SimaiDifficultyData* current = document_.difficulty(difficultyId);
    if (current == nullptr) return merged;
    // ensureDifficulty, not difficulty(): a difficulty created since the save
    // point has nothing on disk yet, and saving it must add it rather than
    // silently drop the work.
    merged.ensureDifficulty(difficultyId) = *current;
    const auto* saved = savedDocument_.difficulty(difficultyId);
    merged.difficulty(difficultyId)->level = saved != nullptr ? saved->level : QString();
    merged.difficulty(difficultyId)->designer = savedDocument_.designerForSlot(difficultyId);
    return merged;
}

bool ChartWorkspace::markSectionSaved(int difficultyId, const QString& filePath)
{
    if (restore_ && difficultyId != 0) return false;
    if (!hasDocument_ || (difficultyId != 0 && difficultyId != MetadataSection
        && document_.difficulty(difficultyId) == nullptr)) return false;
    return markSectionSaved(documentForSectionSave(difficultyId), filePath, document_.videoPath);
}

bool ChartWorkspace::markSectionSaved(const SimaiDocument& savedDocument, const QString& filePath,
                                     const QString& currentVideoPath)
{
    if (!hasDocument_) return false;
    const QString nextFilePath = filePath.isEmpty() ? filePath_ : filePath;
    const QString savedText = savedDocument.toText();
    restore_.reset();
    restoreSourceBytes_.reset();
    savedDocument_ = savedDocument;
    if (document_.videoPath != currentVideoPath) {
        document_.videoPath = currentVideoPath;
    }
    savedSourceText_ = savedText;
    if (filePath_ != nextFilePath) origin_ = ChartDocumentOrigin::Local;
    filePath_ = nextFilePath;
    refreshSourceAndDirty();
    commit();
    return true;
}

bool ChartWorkspace::metadataDirty() const
{
    if (!hasDocument_) return false;
    if (document_.title != savedDocument_.title || document_.artist != savedDocument_.artist
        || document_.first != savedDocument_.first || document_.designer != savedDocument_.designer
        || document_.videoPath != savedDocument_.videoPath || document_.extraFields != savedDocument_.extraFields)
        return true;
    for (int id = 1; id <= 7; ++id) {
        const auto* current = document_.difficulty(id);
        const auto* saved = savedDocument_.difficulty(id);
        if (current == nullptr && saved != nullptr)
            return true;
        if (current != nullptr && current->level != (saved != nullptr ? saved->level : QString()))
            return true;
        if (document_.designerForSlot(id) != savedDocument_.designerForSlot(id)) return true;
    }
    return false;
}

ChartWorkspaceState ChartWorkspace::state() const
{
    return {filePath_, activeDifficultyId_, revision_, dirty_ || restorePending(), hasDocument_,
            dirtyDifficultyIds_, documentOpenGeneration_, origin_, dirty_};
}

ChartWorkspaceSnapshot ChartWorkspace::snapshot() const
{
    return {state(), serializedSource()};
}

const SimaiDocument& ChartWorkspace::document() const
{
    return document_;
}

ChartWorkspaceResult ChartWorkspace::reject(const QVector<ChartWorkspaceIssue>& issues) const
{
    return {false, revision_, issues};
}

ChartWorkspaceResult ChartWorkspace::commit()
{
    // All snapshot readers of a revision share one comparison against the save point.
    dirtyDifficultyIds_ = computeDirtyDifficultyIds();
    if (hasDocument_ && sourceText_.isNull()) {
        if (sourceLength_ != savedSourceText_.size()) {
            dirty_ = true;
        } else if (onlyChartsChanged_ && dirtyDifficultyIds_.size() <= 1) {
            // With one changed body and identical surrounding fields, equality is exact.
            dirty_ = !dirtyDifficultyIds_.isEmpty();
        } else {
            // Equal-length edits across fields and noncanonical recovery save points.
            dirty_ = serializedSource() != savedSourceText_;
        }
    }
    ++revision_;
    emit changed(revision_);
    return {true, revision_, {}};
}

ChartWorkspaceResult ChartWorkspace::acceptWithoutChange() const
{
    return {true, revision_, {}};
}

void ChartWorkspace::refreshSourceAndDirty()
{
    sourceText_ = document_.toText();
    sourceLength_ = sourceText_.size();
    dirty_ = sourceText_ != savedSourceText_;
    onlyChartsChanged_ = !dirty_ && computeDirtyDifficultyIds().isEmpty();
}

const QString& ChartWorkspace::serializedSource() const
{
    if (hasDocument_ && sourceText_.isNull()) sourceText_ = document_.toText();
    return sourceText_;
}

void ChartWorkspace::changeChart(SimaiDifficultyData& difficulty, const QString& chartText)
{
    // toText() emits each chart verbatim, including unfinished input and line breaks.
    sourceLength_ += chartText.size() - difficulty.chart.size();
    difficulty.chart = chartText;
    sourceText_.clear();
}

}  // namespace miacode
