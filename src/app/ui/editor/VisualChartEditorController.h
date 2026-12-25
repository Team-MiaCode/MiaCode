#pragma once

#include "editor/VisualChartEdit.h"

#include <QHash>
#include <QObject>
#include <QRectF>
#include <QVariantList>
#include <optional>
#include <utility>

namespace miacode { class AnalysisService; class ChartWorkspace; }

namespace miacode::ui {

struct VisualSlideAppearance {
    QStringList segmentKeys;
    bool headEach = false;
    bool doubleStar = false;
    bool trackEach = false;
};

class VisualChartEditorController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool playbackReadOnly READ playbackReadOnly NOTIFY playbackReadOnlyChanged)
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(bool mapReady READ mapReady NOTIFY mapChanged)
    Q_PROPERTY(bool emptyChart READ emptyChart NOTIFY mapChanged)
    Q_PROPERTY(bool playheadBlocked READ playheadBlocked NOTIFY placementAvailabilityChanged)
    Q_PROPERTY(int mapEpoch READ mapEpoch NOTIFY mapChanged)
    Q_PROPERTY(double initialBpm READ initialBpm NOTIFY mapChanged)
    Q_PROPERTY(double firstSeconds READ firstSeconds NOTIFY mapChanged)
    Q_PROPERTY(double contentEndSecond READ contentEndSecond NOTIFY mapChanged)
    Q_PROPERTY(QVariantList tempos READ tempos NOTIFY mapChanged)
    Q_PROPERTY(int division READ division WRITE setDivision NOTIFY divisionChanged)
    Q_PROPERTY(int slotId READ slotId NOTIFY slotChanged)
    Q_PROPERTY(QVariantList notes READ notes NOTIFY slotChanged)
    Q_PROPERTY(int slotCount READ slotCount NOTIFY mapChanged)
    Q_PROPERTY(double playheadSecond READ playheadSecond NOTIFY playheadChanged)
    Q_PROPERTY(double slotSecond READ slotSecond NOTIFY slotChanged)
    Q_PROPERTY(QString tool READ tool WRITE setTool NOTIFY toolChanged)
    Q_PROPERTY(QString durationPreset READ durationPreset WRITE setDurationPreset NOTIFY defaultsChanged)
    Q_PROPERTY(bool defaultFirework READ defaultFirework NOTIFY defaultsChanged)
    Q_PROPERTY(bool defaultBreak READ defaultBreak NOTIFY defaultsChanged)
    Q_PROPERTY(bool defaultEx READ defaultEx NOTIFY defaultsChanged)
    Q_PROPERTY(int selectedNote READ selectedNote NOTIFY selectionChanged)
    Q_PROPERTY(QList<int> boxNotes READ boxNotes NOTIFY selectionChanged)
    Q_PROPERTY(bool canPaste READ canPaste NOTIFY clipboardChanged)
    Q_PROPERTY(bool boxSelectionMode READ boxSelectionMode WRITE setBoxSelectionMode NOTIFY boxSelectionModeChanged)
    Q_PROPERTY(bool pastePending READ pastePending NOTIFY pastePreviewChanged)
    Q_PROPERTY(QVariantMap pasteInfo READ pasteInfo NOTIFY pastePreviewChanged)
    Q_PROPERTY(QVariantList pasteRows READ pasteRows NOTIFY pastePreviewChanged)
    Q_PROPERTY(int segmentIndex READ segmentIndex NOTIFY selectionChanged)
    Q_PROPERTY(bool timelineSlidePending READ timelineSlidePending NOTIFY placementChanged)
    Q_PROPERTY(int placementStartKey READ placementStartKey NOTIFY placementChanged)
    Q_PROPERTY(double placementStartSecond READ placementStartSecond NOTIFY placementChanged)
    Q_PROPERTY(int slideStrokeStart READ slideStrokeStart NOTIFY selectionChanged)
    Q_PROPERTY(bool defaultSlideBreak READ defaultSlideBreak NOTIFY defaultsChanged)
    Q_PROPERTY(QString slidePreset READ slidePreset NOTIFY defaultsChanged)
    Q_PROPERTY(int dragKey READ dragKey NOTIFY selectionChanged)
public:
    bool playbackReadOnly() const;
    VisualChartEditorController(ChartWorkspace& workspace, AnalysisService& analysis, QObject* parent = nullptr);
    bool enabled() const { return enabled_; }
    void setEnabled(bool value);
    void setPlayhead(double second);
    double playheadSecond() const { return playhead_; }
    bool mapReady() const { return !map_.sections.isEmpty(); }
    bool emptyChart() const { return mapReady() && map_.notes.isEmpty(); }
    bool playheadBlocked() const { return mapReady() && readOnlyInterval(currentBeat()).has_value(); }
    int mapEpoch() const { return mapEpoch_; }
    int division() const { return division_; }
    void setDivision(int value);
    double initialBpm() const { return mapReady() ? map_.sections.first().bpm : 120; }
    double firstSeconds() const { return mapReady() ? map_.sections.first().second : 0; }
    double contentEndSecond() const { return latestEndSeconds_.isEmpty() ? firstSeconds() : latestEndSeconds_.last(); }
    QVariantList tempos() const;
    Q_INVOKABLE QVariantMap guideAt(double second, int division) const;
    Q_INVOKABLE QVariantMap positionAt(double second) const;
    Q_INVOKABLE QVariantList gridLines(double start, double end, int division, double minSpacing = 0.0) const;
    Q_INVOKABLE double stepSecond(double second, int division, int steps) const;
    Q_INVOKABLE void pressGuide(const QVariantMap& guide, int key);
    Q_INVOKABLE void setStartBpm(double value);
    Q_INVOKABLE void setOffset(double value);
    Q_INVOKABLE void setPointBpm(double value);
    Q_INVOKABLE void removePointBpm();
    Q_INVOKABLE void setBadgeBpm(int index, int epoch, double bpm);
    Q_INVOKABLE void activateTempo(int index, int epoch, bool remove);
    int slotId() const { return slot_; }
    QVariantList notes() const;
    int slotCount() const { return map_.beatSlots.size(); }
    double slotSecond() const { return slot_ < 0 ? 0 : map_.beatSlots.at(slot_).second; }
    QString tool() const { return tool_; }
    void setTool(const QString& tool);
    QString durationPreset() const { return durationPreset_; }
    void setDurationPreset(const QString& duration);
    bool defaultFirework() const { return defaultFirework_; }
    Q_INVOKABLE QVariantList visibleRows(double start, double end) const;
    Q_INVOKABLE void releaseTail(double targetSecond);
    Q_INVOKABLE QString sensorAt(QRectF field, QPointF point) const;
    Q_INVOKABLE double sensorRadius(QRectF field, const QString& pad) const;
    bool defaultBreak() const { return defaultBreak_; }
    bool defaultEx() const { return defaultEx_; }
    Q_INVOKABLE QVariantList rows(int first, int count) const;
    Q_INVOKABLE QPoint rowRange(double start, double end) const;
    Q_INVOKABLE void seekGrid(double second);
    Q_INVOKABLE void seekSlot(int slot);
    Q_INVOKABLE void pressSlot(int slot, int noteId, int key);
    Q_INVOKABLE void releaseDelete();
    Q_INVOKABLE bool transformSelected(const QString& action);
    const QList<int>& boxNotes() const { return boxNotes_; }
    bool canPaste() const;
    bool boxSelectionMode() const { return boxSelectionMode_; }
    void setBoxSelectionMode(bool boxSelect);
    bool pastePending() const { return paste_.has_value(); }
    QVariantMap pasteInfo() const;
    QVariantList pasteRows() const;
    Q_INVOKABLE QVariantList visiblePasteRows(double start, double end) const;
    int segmentIndex() const { return segment_; }
    Q_INVOKABLE QVariantMap selectedSource() const;
    Q_INVOKABLE QVariantMap noteSource(int epoch, int noteId) const;
    Q_INVOKABLE void selectBox(int epoch, const QList<int>& ids);
    Q_INVOKABLE QList<int> noteHeadsBetween(double first, double last, const QList<int>& lanes,
                                           bool leftTouch, bool rightTouch) const;
    Q_INVOKABLE void selectAllNotes();
    Q_INVOKABLE void copyBox(bool cut);
    Q_INVOKABLE void pasteBox();
    Q_INVOKABLE void updatePastePreview(const QVariantMap& guide);
    Q_INVOKABLE void alignPasteToPlayhead();
    Q_INVOKABLE void confirmPaste();
    Q_INVOKABLE void selectBranch(int id);
    Q_INVOKABLE void selectSegment(int index);
    Q_INVOKABLE void addBranch();
    Q_INVOKABLE void extendChain();
    Q_INVOKABLE void shortenChain();
    int selectedNote() const { return selected_; }
    bool timelineSlidePending() const { return pending_ && tool_ == "slide" && !pending_->slideStroke; }
    Q_INVOKABLE void beginTimelineSlide(const QVariantMap& target, int key);
    Q_INVOKABLE void finishTimelineSlide(const QVariantMap& target, int key);
    Q_INVOKABLE QVariantMap timelineSlidePreview(const QVariantMap& target, int key) const;
    int placementStartKey() const { return pending_ ? pending_->key : 0; }
    double placementStartSecond() const;
    Q_INVOKABLE void cancelPlacement();
    Q_INVOKABLE void parkHoldStart();
    Q_INVOKABLE void finishHoldPlacement(const QVariantMap& target);
    int slideStrokeStart() const { return press_ && press_->slideStroke ? press_->key : 0; }
    bool defaultSlideBreak() const { return defaultSlideBreak_; }
    QString slidePreset() const { return QString("%1:%2").arg(slideDen_).arg(slideNum_); }
    Q_INVOKABLE void beginSlideStroke(int key, int hitNote);
    Q_INVOKABLE void beginSlideAnchor(bool tail);
    Q_INVOKABLE void removeSelectedSlideGroup();
    Q_INVOKABLE void finishSlideStroke(int end, bool dragged);
    Q_INVOKABLE bool slideShapeAllowed(int start, const QString& shape, int end) const;
    Q_INVOKABLE QString inferredSlideShape(int start, int end) const;
    Q_INVOKABLE QVariantList slidePaths(QRectF field, int start, const QString& shape, int end) const;
    Q_INVOKABLE QVariantMap slideArtwork(QRectF field, int start, const QString& shape, int end) const;
    Q_INVOKABLE void setSlideShape(const QString& shape);
    Q_INVOKABLE bool slideEndpointsAllowed(int start, int end, int segment = -1) const;
    Q_INVOKABLE void setSlideEndpoints(int start, int end);
    Q_INVOKABLE void setSustainDuration(int den, int num);
    Q_INVOKABLE void setSlideDuration(int den, int num);
    int dragKey() const { return dragKey_; }
    Q_INVOKABLE void press(int noteId, int key, const QString& sensor = QStringLiteral("C"));
    Q_INVOKABLE void move(int key);
    Q_INVOKABLE void release(int key, const QString& sensor = {});
    Q_INVOKABLE void cancelGesture();
    Q_INVOKABLE void removeSelected();
    Q_INVOKABLE void toggleModifier(const QString& modifier);
    Q_INVOKABLE void requestHistory(bool redo);

    Q_INVOKABLE QRectF playfield(QSizeF size, double scale) const;
    Q_INVOKABLE QPointF targetCenter(QRectF field, int key, const QString& touchPad) const;
    Q_INVOKABLE int ringKey(QRectF field, QPointF point) const;

signals:
    void placementChanged();
    void clipboardChanged();
    void pasteTooLarge();
    void boxSelectionModeChanged();
    void pastePreviewChanged();
    void playbackReadOnlyChanged();
    void enabledChanged();
    void defaultsChanged();
    void toolChanged();
    void seekRequested(double second);
    void slotChanged();
    void mapChanged();
    void divisionChanged();
    void playheadChanged();
    void selectionChanged();
    void transactionRequested(const miacode::simai::ChartEditVersion& version,
                              const miacode::editor::SimaiTextEditTransaction& transaction);
    void historyRequested(bool redo);
    void placementBlocked(int start, int end);
    void placementAvailabilityChanged();
private:
    struct GridIndex { int section = -1; qint64 tick = 0; };
    GridIndex adjacent(double second, int div, bool forward) const;
    GridIndex nearestGrid(double second, int div) const;
    QVariantMap guideData(GridIndex index, int div) const;
    double timeOf(GridIndex index, int div) const;
    simai::ChartBeat beatOf(GridIndex index, int div) const;
    simai::ChartBeat currentBeat() const;
    simai::ChartBeat placementBeat(const QVariantMap& target) const;
    std::optional<simai::ChartSourceRange> readOnlyInterval(simai::ChartBeat beat) const;
    bool reportBlockedPlacement(simai::ChartBeat beat);
    std::pair<int, int> timelineSlideDuration(simai::ChartBeat end) const;
    void rebuildPastePreview(simai::ChartBeat beat);
    void cancelPaste();
    void beginGridPress(simai::ChartBeat beat, double second, int key, const QString& sensor = QStringLiteral("C"));
    bool placementKey(int key) const;
    QVector<double> rowEndSeconds_;
    QVector<double> latestEndSeconds_;
    QString tool_ = QStringLiteral("tap");
    QString durationPreset_;
    bool defaultFirework_ = false;
    bool defaultSlideBreak_ = false;
    int slideDen_ = 4;
    int slideNum_ = 1;
    int division_ = 4;
    int mapEpoch_ = 0;
    QVariantList notesForSlot(int slot) const;
    void refreshSnapshot();
    void followPlayhead();
    int nearestSlot() const;
    simai::ChartEditVersion liveVersion() const;
    bool inSlot(int id) const;
    void startSlidePress(int key, int noteId, int extensionNote);
    bool submit(const editor::SimaiTextEditTransaction& transaction, int nextSelection,
                std::optional<simai::ChartBeat> appendedBeat = {}, int nextSegment = -1, bool restoreBox = false);

    ChartWorkspace& workspace_;
    AnalysisService& analysis_;
    simai::ChartEditMap map_;
    QHash<int, VisualSlideAppearance> playbackSlides_;
    double playhead_ = 0;
    int slot_ = -1;
    int selected_ = -1;
    int segment_ = 0;
    QList<int> boxNotes_;
    int dragKey_ = 0;
    bool enabled_ = false;
    bool selectionPinned_ = false;
    bool gridParked_ = false;
    bool defaultBreak_ = false;
    bool defaultEx_ = false;
    bool boxSelectionMode_ = false;

    struct PendingPaste {
        simai::ChartEditVersion version;
        editor::ChartClip clip;
        simai::ChartBeat beat{0, 0};
        bool checkReadOnly = false;
        std::optional<double> blockedSecond;
        int overlapCount = 0;
        int firstOverlapKey = 0;
        QString firstOverlapPad;
        bool tempoSensitive = true;
        QVector<QPair<int, double>> tempoChanges;
        simai::ChartEditMap previewMap;
        QHash<int, VisualSlideAppearance> previewSlides;
        struct Row {
            double second;
            double endSecond;
            double latestEnd;
            quint64 overlapHeads;
        };
        QVector<Row> rows;
    };
    std::optional<PendingPaste> paste_;

    struct Press {
        simai::ChartEditVersion version;
        int slot;
        int note;
        int key;
        simai::ChartBeat beat;
        int division = 4;
        QString sensor;
        bool slideStroke = false;
        int extensionNote = -1;
    };
    QString durationAt(const Press& gesture, std::optional<double> tail) const;
    void finishPress(int key, const QString& sensor, std::optional<double> tail);
    std::optional<Press> press_;
    std::optional<Press> pending_; // Between clicks, independent of transport navigation.

    struct Selection {
        simai::ChartEditVersion version;
        int slot;
        int note;
        std::optional<simai::ChartBeat> appendedBeat;
        int segment;
        QList<int> box;
        bool pinned;
    };
    std::optional<Selection> restore_;
};

} // namespace miacode::ui
