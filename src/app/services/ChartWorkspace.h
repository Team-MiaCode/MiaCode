#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QVector>
#include <optional>

#include "core/chart/document/SimaiDocument.h"
#include "core/chart/parser/SimaiParser.h"

namespace miacode {
enum class ChartDocumentOrigin { Local, NetPreview };

enum class ChartWorkspaceIssueSeverity {
    Error,
    Warning,
};

struct ChartWorkspaceIssue {
    int line = 1;
    int column = 1;
    int endColumn = 1;
    ChartWorkspaceIssueSeverity severity = ChartWorkspaceIssueSeverity::Error;
    QString message;
    QString code;
};

struct ChartWorkspacePreflightResult {
    SimaiDocument candidate;
    QVector<ChartWorkspaceIssue> issues;
    bool accepted = false;
};

struct ChartWorkspaceState {
    QString filePath;
    int activeDifficultyId = 0;
    quint64 revision = 0;
    bool dirty = false;
    bool hasDocument = false;
    // 正文与保存点不同的难度。
    QVector<int> dirtyDifficultyIds;
    // 打开一份工程或关闭当前工程时递增。同一工程内的保存、改路径、换难度保持不变。
    quint64 documentOpenGeneration = 0;
    ChartDocumentOrigin origin = ChartDocumentOrigin::Local;
    // A pending restore still needs a decision (dirty), even after undo to disk.
    // Only actual text differences warrant a crash-recovery snapshot.
    bool sourceDirty = false;
};

struct ChartWorkspaceSnapshot : ChartWorkspaceState {
    QString sourceText;
};

struct ChartWorkspaceResult {
    bool accepted = false;
    quint64 revision = 0;
    QVector<ChartWorkspaceIssue> issues;
};

enum class ChartWorkspaceDocumentField {
    Title,
    Artist,
    First,
    Designer,
    VideoPath,
};

enum class ChartWorkspaceDifficultyField {
    Level,
    Designer,
};

// The sole document owner for the staged Qt Quick application layer.  It is
// deliberately Qt Widgets-free: consumers read snapshots and submit one
// transaction at a time, never retain a writable document copy.
class ChartWorkspace final : public QObject
{
    Q_OBJECT

public:
    explicit ChartWorkspace(QObject* parent = nullptr);
    static constexpr int MetadataSection = -1;

    static ChartWorkspacePreflightResult preflightSource(
        const QString& source, SimaiValidationLocale locale);

    // Opening establishes a new complete-document save point from the maidata
    // field parse. Chart-syntax diagnostics are recorded, not used as a gate:
    // empty inote slots and invalid tokens are the validation panel's job, as
    // in v1 loadDocument. Full-source editing is deliberately separate so it
    // can never reset dirty state.
    ChartWorkspaceResult openSource(
        const QString& source, const QString& filePath = QString(),
        int preferredDifficultyId = 0, ChartDocumentOrigin origin = ChartDocumentOrigin::Local);
    bool isNetPreview() const { return origin_ == ChartDocumentOrigin::NetPreview; }
    ChartWorkspaceResult replaceSource(const QString& source);
    // Publish the restored draft and its disk baseline in a single revision.
    ChartWorkspaceResult restoreBackup(const SimaiDocument& backup, const SimaiDocument& disk,
                                       const QByteArray& diskBytes);
    bool restorePending() const { return restore_.has_value(); }
    bool hasRestoreSource() const { return restoreSourceBytes_.has_value(); }
    bool restoreSourceUnchanged(const QByteArray& bytes) const;
    ChartWorkspaceResult replaceActiveDifficultyChart(const QString& chartText);
    bool updateDocumentField(ChartWorkspaceDocumentField field, const QString& value);
    ChartWorkspaceResult replaceExtraFields(const QString& value);
    // Metadata-form replacement: parse unmanaged fields and carry the dedicated
    // clock_count value in the same workspace transaction.
    ChartWorkspaceResult replaceExtraFields(
        const QString& value, const QString& clockCount);
    bool updateDifficultyField(
        int difficultyId, ChartWorkspaceDifficultyField field, const QString& value);
    bool selectDifficulty(int difficultyId);
    bool addDifficulty(int difficultyId);
    bool removeDifficulty(int difficultyId);
    bool unifyDesigners(const QString& canonicalName);
    bool setDesignerForSlot(int difficultyId, const QString& name);
    // "All difficulties share one designer" is a session mode, never a
    // document field. It is turned on by an explicit user action and dies with
    // the document (openSource / closeDocument reset it). While it is on every
    // designer write is kept identical — the top &des, a difficulty's &des_N,
    // a chart-less slot, and a freshly added difficulty alike — so no call
    // site can forget to broadcast, which is how the names diverged in v1.
    // Loading a document never turns it on by itself: the per-project
    // preference is read by the application layer, which trusts it only when
    // the opened document already satisfies it.
    bool setUnifiedDesignerEnabled(bool enabled);
    bool unifiedDesignerEnabled() const { return unifiedDesignerEnabled_; }
    bool upsertExtraField(const QString& key, const QString& value);
    bool replaceDifficultyChart(int difficultyId, const QString& chartText);
    bool markSaved(const QString& filePath = QString());
    // What a save of one section should put on disk: the last save point with
    // that one difficulty's chart brought up to date, and nothing else. Saving
    // is per section because a tab is what a person works in — leaving the
    // other difficulties at their on-disk text is the difference between
    // "save what I am doing" and "save everything I have open".
    //
    // 0 表示全文档；MetadataSection 表示全局字段、等级、谱师与难度删除；正数表示难度正文。
    QString textForSectionSave(int difficultyId) const;
    SimaiDocument documentForSectionSave(int difficultyId) const;
    // Advance the save point for that section only. Callers write
    // textForSectionSave() first; this records that it landed.
    bool markSectionSaved(int difficultyId, const QString& filePath = QString());
    // Record the exact document written by the file service, including relocated media.
    bool markSectionSaved(const SimaiDocument& savedDocument, const QString& filePath,
                          const QString& currentVideoPath);
    // 关闭文档: no document at all, rather than an empty one. A chart with no
    // difficulties is still a chart; this is the state before any chart.
    ChartWorkspaceResult closeDocument();
    // 将对应难度的正文恢复至保存点。保存点中缺少该难度时移除该难度。
    ChartWorkspaceResult revertDifficultyChart(int difficultyId);
    bool metadataDirty() const;
    bool rebindSavePoint(const QString& savedSourceText);

    // Reading revision / dirty state on each keystroke must not serialize every difficulty.
    ChartWorkspaceState state() const;
    ChartWorkspaceSnapshot snapshot() const;
    const QString& savedSourceText() const { return savedSourceText_; }
    const SimaiDocument& document() const;

signals:
    // Every accepted state transaction emits exactly once with its resulting
    // monotonic identity. Consumers use that identity to reject stale work.
    void changed(quint64 revision);

private:
    ChartWorkspaceResult reject(const QVector<ChartWorkspaceIssue>& issues = {}) const;
    ChartWorkspaceResult commit();
    ChartWorkspaceResult acceptWithoutChange() const;
    void refreshSourceAndDirty();
    void changeChart(SimaiDifficultyData& difficulty, const QString& chartText);
    const QString& serializedSource() const;

    SimaiDocument document_;
    QVector<int> computeDirtyDifficultyIds() const;
    QVector<int> dirtyDifficultyIds_;

    mutable QString sourceText_;
    qsizetype sourceLength_ = 0;
    bool onlyChartsChanged_ = true;
    QString savedSourceText_;
    // The save point as a document, not just as text, so a per-difficulty
    // comparison is a field lookup rather than a re-parse.
    SimaiDocument savedDocument_;
    struct RestoreState {
        SimaiDocument previousDocument;
        int previousDifficulty;
        bool previousUnifiedDesigner;
    };
    std::optional<RestoreState> restore_;
    // Discarding the restored version brings the old draft back. That draft
    // still needs the same disk check until a save or a fresh open succeeds.
    std::optional<QByteArray> restoreSourceBytes_;
    QString filePath_;
    int activeDifficultyId_ = 0;
    quint64 revision_ = 0;
    bool hasDocument_ = false;
    bool dirty_ = false;
    bool unifiedDesignerEnabled_ = false;
    quint64 documentOpenGeneration_ = 0;
    ChartDocumentOrigin origin_ = ChartDocumentOrigin::Local;
};

}  // namespace miacode
