#pragma once

#include <QObject>
#include <QStringList>
#include <QUrl>

#include <functional>

#include "app/services/DocumentBridge.h"

namespace miacode { class UiRequestService; }

namespace miacode::ui {
class DocumentModel;

class CommandService final : public QObject
{
    Q_OBJECT
public:
    CommandService(DocumentModel& document,
                      miacode::DocumentBridge*& bridgeSlot,
                      miacode::UiRequestService& uiRequests,
                      QObject* parent = nullptr);

    // Everything that would discard the open document goes through one guard,
    // and the guard lives here rather than in each caller: an entry point that
    // forgets to ask is how work gets lost, and there is no way to forget if
    // asking is what opening *is*.
    //
    // These do not return a verdict — the answer arrives from a dialog, so
    // there is none to return yet. The action happens later, or not at all.
    Q_INVOKABLE void openDocument(const QUrl& fileUrl);
    Q_INVOKABLE void openLibraryChart(const QUrl& fileUrl, int preferredDifficultyId);
    Q_INVOKABLE QString libraryChartNameError(const QUrl& directory, const QString& name) const;
    Q_INVOKABLE void createLibraryChart(const QUrl& directory, const QString& name);
    Q_INVOKABLE void openRecentDocument(const QString& path);
    Q_INVOKABLE void closeDocument();
    // 新建: guarded like every other way of leaving the open document, then a
    // folder pick and an empty maidata.txt inside it.
    Q_INVOKABLE void newDocument();
    // 恢复备份: restoring replaces the document, so it is guarded too.
    Q_INVOKABLE void restoreBackupDocument(const QString& path);
    Q_INVOKABLE bool saveDocument();
    Q_INVOKABLE bool saveWholeDocument();
    Q_INVOKABLE bool openCurrentFolder();
    Q_INVOKABLE bool openChartFolder(const QUrl& fileUrl);
    Q_INVOKABLE bool saveDocumentAs(const QUrl& fileUrl);
    Q_INVOKABLE void discardDocumentChanges();
    Q_INVOKABLE void selectDifficulty(int id);
    Q_INVOKABLE bool addDifficulty(int id);
    Q_INVOKABLE bool removeDifficulty(int id);
    // 谱师名义管理 dialog result: per-slot names, the shared-name checkbox, and
    // the name it settled on, applied as one transaction.
    Q_INVOKABLE bool applyDesignerSlots(const QVariantList& slotValues, bool unified,
                                        const QString& canonicalName);
    // The registry ids v2 binds as window shortcuts, in one place so QML does
    // not carry a second copy of the command table. The shell binds them to the
    // editor, not back to the backend — see DocumentModel::transformChartSelection.
    Q_INVOKABLE QStringList shortcutCommandIds() const;

signals:
    void libraryChartOpened(int difficultyId);

private:
    bool isCurrentChart(const QUrl& fileUrl) const;
    void whenDocumentMayBeLeft(std::function<void()> proceed);

    miacode::DocumentBridge** bridgeSlot_ = nullptr;
    miacode::DocumentBridge* bridge() const
    {
        return bridgeSlot_ != nullptr ? *bridgeSlot_ : nullptr;
    }
    DocumentModel* document_ = nullptr;
    miacode::UiRequestService& uiRequests_;
};
} // namespace miacode::ui
