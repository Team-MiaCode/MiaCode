#pragma once

#include "core/chart/model/ChartEditMap.h"
#include "core/chart/model/TimelineData.h"

namespace miacode::simai {

// Receives source boundaries from the parser before marker sorting or slide-head expansion.
class ChartEditMapBuilder {
public:
    ChartEditMapBuilder(ChartEditMap& map, const QString& source, double firstSeconds);
    void beginToken(int start, int length);
    void notePart(int offsetInToken, int length, const TimelineNoteMarker* marker);
    void finishToken(const TimelineNoteMarker* marker);
    void separator(int position, int length);
    void protectSlot() { valid_ = false; }
    void timingDirective() { if (map_.notes.size() > firstNote_) protectSlot(); }
    void endLine();
    void section(double second, double bpm, int numerator, int denominator, int firstMeasure);
    void tempo(int start, int end, double second, double bpm);
    void subdivision(int start, int end, int value);
    void terminal(int offset) { map_.appendOffset = qMin(map_.appendOffset, offset); }
    void finishSlot(int comma, double chartSecond, int errors, int division);
    void finishBody(int errors);

private:
    ChartEditMap& map_;
    double firstSeconds_;
    ChartSourceRange divisionRange_;
    ChartSourceRange token_;
    ChartSourceRange pendingSeparator_;
    int firstNote_ = 0;
    int tokenFirstNote_ = 0;
    int slotStart_ = 0;
    int previousErrors_ = 0;
    bool recordedPart_ = false;
    bool lineHasOperand_ = false;
    bool valid_ = true;
};

} // namespace miacode::simai
