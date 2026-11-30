#pragma once

#include "core/chart/model/ChartEditMap.h"
#include "editor/SimaiTextEditPolicy.h"
#include "core/chart/transform/ChartBatchTransform.h"

namespace miacode::editor {

// Construct at command delivery with the live workspace identity and text.
// A rejected command returns a transaction with hasEdit == false.
struct VisualChartEdit {
    const simai::ChartEditMap& map;
    const QString& currentText;
    simai::ChartEditVersion currentVersion;

    SimaiTextEditTransaction addTap(int slotId, int key, bool isBreak = false, bool isEx = false) const;
    SimaiTextEditTransaction addGridTap(simai::ChartBeat beat, int division, int key,
                                        bool isBreak = false, bool isEx = false) const;
    SimaiTextEditTransaction setTempo(simai::ChartBeat beat, int division, double bpm) const;
    SimaiTextEditTransaction removeTempo(simai::ChartBeat beat) const;
    SimaiTextEditTransaction transformSlot(int slotId, chart_transform::ChartTransformOp op) const;
    SimaiTextEditTransaction removeTap(int noteId) const;
    SimaiTextEditTransaction moveTapKey(int noteId, int newKey) const;
    SimaiTextEditTransaction toggleTapModifier(int noteId, QChar modifier) const;

private:
    SimaiTextEditTransaction insertMoment(simai::ChartBeat beat, int division, const QString& tap,
                                          const QString& tempo) const;
    bool current() const;
    const simai::ChartEditNote* editableNote(int noteId) const;
};

} // namespace miacode::editor
