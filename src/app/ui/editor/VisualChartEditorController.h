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
    Q_PROPERTY(int slotCount READ slotCount NOTIFY mapChanged)
    Q_PROPERTY(double playheadSecond READ playheadSecond NOTIFY playheadChanged)
    Q_PROPERTY(double slotSecond READ slotSecond NOTIFY slotChanged)
    Q_PROPERTY(bool defaultBreak READ defaultBreak NOTIFY defaultsChanged)
    Q_PROPERTY(bool defaultEx READ defaultEx NOTIFY defaultsChanged)
    Q_PROPERTY(int selectedNote READ selectedNote NOTIFY selectionChanged)
    Q_PROPERTY(int dragKey READ dragKey NOTIFY selectionChanged)
public:
    VisualChartEditorController(ChartWorkspace& workspace, AnalysisService& analysis, QObject* parent = nullptr);
    bool enabled() const { return enabled_; }
    void setEnabled(bool value);
    void setPlayhead(double second);
    double playheadSecond() const { return playhead_; }
    int slotId() const { return slot_; }
    QVariantList notes() const;
    int slotCount() const { return map_.beatSlots.size(); }
    double slotSecond() const { return slot_ < 0 ? 0 : map_.beatSlots.at(slot_).second; }
    bool defaultBreak() const { return defaultBreak_; }
    bool defaultEx() const { return defaultEx_; }
    Q_INVOKABLE QVariantList rows(int first, int count) const;
    Q_INVOKABLE QPoint rowRange(double start, double end) const;
    Q_INVOKABLE void seekGrid(double second);
    Q_INVOKABLE void seekSlot(int slot);
    Q_INVOKABLE void pressSlot(int slot, int noteId, int key);
    Q_INVOKABLE void releaseDelete();
    Q_INVOKABLE void transformSlot(const QString& action);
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
    void defaultsChanged();
    void seekRequested(double second);
    void slotChanged();
    void mapChanged();
    void playheadChanged();
    void selectionChanged();
    void transactionRequested(const miacode::simai::ChartEditVersion& version,
                              const miacode::editor::SimaiTextEditTransaction& transaction);
    void historyRequested(bool redo);
private:
    QVariantList notesForSlot(int slot) const;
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
    bool gridParked_ = false;
    bool defaultBreak_ = false;
    bool defaultEx_ = false;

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
