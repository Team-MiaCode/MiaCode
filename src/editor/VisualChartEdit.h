#pragma once

#include "core/chart/model/ChartEditMap.h"
#include "editor/SimaiTextEditPolicy.h"
#include "core/chart/transform/ChartBatchTransform.h"

namespace miacode::editor {

struct ChartClipMoment {
    simai::ChartBeat beat; // Relative to the first selected beat slot.
    QString notes;
    bool operator==(const ChartClipMoment&) const = default;
};
using ChartClip = QVector<ChartClipMoment>;
enum class PasteError { None, TooLarge };

// Construct at command delivery with the live workspace identity and text.
// A rejected command returns a transaction with hasEdit == false.
struct VisualChartEdit {
    const simai::ChartEditMap& map;
    const QString& currentText;
    simai::ChartEditVersion currentVersion;

    SimaiTextEditTransaction addTap(int slotId, int key, bool isBreak = false, bool isEx = false) const;
    SimaiTextEditTransaction addGridTap(simai::ChartBeat beat, int division, int key,
                                        bool isBreak = false, bool isEx = false) const;
    SimaiTextEditTransaction addSlide(simai::ChartBeat beat, int division, int start, const QString& shape,
        int end, int den, int num, bool headBreak = false, bool headEx = false,
        bool noStar = false, bool slideBreak = false) const;
    SimaiTextEditTransaction updateSlideShape(int id, const QString& shape, int segment = 0) const;
    SimaiTextEditTransaction appendSlideBranch(int id, const QString& shape, int end, int den, int num) const;
    SimaiTextEditTransaction appendSlideSegment(int id, const QString& shape, int end) const;
    SimaiTextEditTransaction removeLastSegment(int id) const;
    SimaiTextEditTransaction updateSlideEndpoints(int id, int start, int end) const;
    SimaiTextEditTransaction updateSegmentEndpoints(int id, int segment, int start, int end) const;
    SimaiTextEditTransaction resizeSlideDuration(int id, int den, int num) const;
    SimaiTextEditTransaction toggleSlideModifiers(int id, const QString& modifier) const;
    SimaiTextEditTransaction removeSlide(int id) const;
    SimaiTextEditTransaction addHold(simai::ChartBeat beat, int division, int key, const QString& duration,
                                     bool isBreak = false, bool isEx = false) const;
    SimaiTextEditTransaction resizeHold(int id, const QString& duration) const;
    SimaiTextEditTransaction moveHoldKey(int id, int key) const;
    SimaiTextEditTransaction toggleHoldModifier(int id, QChar modifier) const;
    SimaiTextEditTransaction removeHold(int id) const;
    SimaiTextEditTransaction addTouch(simai::ChartBeat beat, int division, const QString& sensor, bool firework = false) const;
    SimaiTextEditTransaction addTouchHold(simai::ChartBeat beat, int division, const QString& sensor,
                                          const QString& duration, bool firework = false) const;
    SimaiTextEditTransaction moveTouchSensor(int id, const QString& sensor) const;
    SimaiTextEditTransaction resizeTouchHold(int id, const QString& duration) const;
    SimaiTextEditTransaction toggleTouchFireworks(int id) const;
    SimaiTextEditTransaction removeTouch(int id) const;
    SimaiTextEditTransaction setTempo(simai::ChartBeat beat, int division, double bpm) const;
    SimaiTextEditTransaction removeTempo(simai::ChartBeat beat) const;
    ChartClip copySelection(QVector<int> ids) const;
    SimaiTextEditTransaction removeSelection(QVector<int> ids) const;
    SimaiTextEditTransaction transformSelection(QVector<int> ids, chart_transform::ChartTransformOp op) const;
    SimaiTextEditTransaction pasteSelection(simai::ChartBeat beat, int division, const ChartClip& clip,
                                            PasteError* error = nullptr) const;
    SimaiTextEditTransaction transformSlot(int slotId, chart_transform::ChartTransformOp op) const;
    SimaiTextEditTransaction removeTap(int noteId) const;
    SimaiTextEditTransaction moveTapKey(int noteId, int newKey) const;
    SimaiTextEditTransaction toggleTapModifier(int noteId, QChar modifier) const;

private:
    // Bound generated UTF-16 text and the intervening source copied into one undo action.
    static constexpr qsizetype maxPasteCharacters = 65536;
    static SimaiTextEditTransaction replace(int start, int end, const QString& text);
    SimaiTextEditTransaction joinChanges(QVector<SimaiTextEditTransaction> changes) const;
    QVector<int> selectedOperands(QVector<int> ids) const;
    SimaiTextEditTransaction insertInterval(const simai::BeatSlot* slot, int division,
                                           const ChartClip& moments, bool tempo,
                                           qsizetype budget = maxPasteCharacters, PasteError* error = nullptr) const;
    SimaiTextEditTransaction insertMoment(simai::ChartBeat beat, int division, const QString& tap,
                                          const QString& tempo) const;
    SimaiTextEditTransaction resizeDuration(int id, QStringView kind, const QString& duration) const;
    SimaiTextEditTransaction removeNote(int id) const;
    bool current() const;
    const simai::ChartEditNote* editableNote(int noteId) const;
};

} // namespace miacode::editor
