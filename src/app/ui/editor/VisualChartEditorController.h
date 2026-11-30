#pragma once

#include "editor/VisualChartEdit.h"

#include <QObject>
#include <QRectF>
#include <QVariantList>
#include <optional>

namespace miacode { class AnalysisService; class ChartWorkspace; }

namespace miacode::ui {

class VisualChartEditorController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(int slotId READ slotId NOTIFY slotChanged)
    Q_PROPERTY(QVariantList notes READ notes NOTIFY slotChanged)
    Q_PROPERTY(int selectedNote READ selectedNote NOTIFY selectionChanged)
    Q_PROPERTY(int dragKey READ dragKey NOTIFY selectionChanged)
public:
    VisualChartEditorController(ChartWorkspace& workspace, AnalysisService& analysis, QObject* parent = nullptr);
    bool enabled() const { return enabled_; }
    void setEnabled(bool value);
    void setPlayhead(double second);
    int slotId() const { return slot_; }
    QVariantList notes() const;
    int selectedNote() const { return selected_; }
    int dragKey() const { return dragKey_; }
    Q_INVOKABLE void press(int noteId, int key);
    Q_INVOKABLE void move(int key);
    Q_INVOKABLE void release(int key);
    Q_INVOKABLE void cancelGesture();
    Q_INVOKABLE void removeSelected();
    Q_INVOKABLE void toggleModifier(const QString& modifier);
    Q_INVOKABLE void requestHistory(bool redo);

    Q_INVOKABLE QRectF playfield(QSizeF size, double scale) const;
    Q_INVOKABLE QPointF targetCenter(QRectF field, int key, const QString& touchPad) const;
    Q_INVOKABLE int ringKey(QRectF field, QPointF point) const;

signals:
    void enabledChanged();
    void slotChanged();
    void selectionChanged();
    void transactionRequested(const miacode::simai::ChartEditVersion& version,
                              const miacode::editor::SimaiTextEditTransaction& transaction);
    void historyRequested(bool redo);
private:
    void refreshSnapshot();
    void followPlayhead();
    int nearestSlot() const;
    simai::ChartEditVersion liveVersion() const;
    bool inSlot(int id) const;
    void submit(const editor::SimaiTextEditTransaction& transaction, int nextSelection);

    ChartWorkspace& workspace_;
    AnalysisService& analysis_;
    simai::ChartEditMap map_;
    double playhead_ = 0;
    int slot_ = -1;
    int selected_ = -1;
    int dragKey_ = 0;
    bool enabled_ = false;

    struct Press {
        simai::ChartEditVersion version;
        int slot;
        int note;
        int key;
    };
    std::optional<Press> press_;
    struct Selection {
        simai::ChartEditVersion version;
        int slot;
        int note;
    };
    std::optional<Selection> restore_;
};

} // namespace miacode::ui
