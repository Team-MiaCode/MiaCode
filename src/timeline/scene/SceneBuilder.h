#pragma once

#include <QFont>
#include <QHash>
#include <QSize>
#include <QString>

#include <memory>

#include "timeline/scene/Theme.h"
#include "audio/waveform/WaveformCache.h"
#include "timeline/model/Snapshot.h"
#include "timeline/scene/Scene.h"

namespace miacode::timeline {

struct BuildRequest {
    miacode::timeline::model::Snapshot snapshot;
    std::shared_ptr<const miacode::waveform::WaveformData> waveformData;
    QHash<quint64, QVector<MarkerPlacement>> muriMarkersByLocation;
    QHash<quint64, QString> muriMarkerTooltips;
    QSize viewportSize;
    QFont headerLineNumberFont;
    QString skinDirectory;
    // Sub-pixel. Follow-mode playback moves this by ~1-4 logical px per frame, so rounding it
    // to whole pixels quantised the scroll velocity and produced visible judder (see
    // cross-chain-linkage.md §14). Consumers that genuinely need an integer (QScrollBar, the
    // cull-bucket index, the extension payload) round at their own boundary.
    double horizontalScrollValue = 0.0;
    int headerLeftLimit = 0;
    int headerRightLimit = 0;
    int headerMarkerLeftLimit = 0;
    int headerMarkerRightLimit = 0;
    // Extra content on either side of the viewport. The caller tracks page identity
    // separately from data revisions. Zero emits the full chart.
    int horizontalCullPaddingPx = 0;
    double zoomScale = 0.5;
    double contentScale = 1.0;
    bool fitViewportHeight = false;
    double waveformBrightness = kTimelineWaveformBrightnessDefault;
    double measureLineBrightness = kTimelineMeasureLineBrightnessDefault;
    double playbackEntrySeconds = 0.0;
    double playheadSeconds = 0.0;
    double cursorSeconds = 0.0;
    double playheadUpperLimitSeconds = -1.0;
    bool showSlideTracks = true;
    bool playheadIndicatorSuppressed = false;
    bool dragActive = false;
    quint64 appearanceRevision = 0;
    quint64 layoutRevision = 0;
    quint64 gridRevision = 0;
    quint64 waveformRevision = 0;
    quint64 headerRevision = 0;
    quint64 notesRevision = 0;
    quint64 overlayRevision = 0;
    quint64 overlayDynamicRevision = 0;
};

class SceneBuilder
{
public:
    static int minimumViewportHeight();
    static Layout layoutMetrics(const BuildRequest& request);
    static int maxHorizontalScrollValue(const Layout& metrics);
    static int secondToSceneX(const Layout& metrics, double second);
    // Un-rounded counterpart of secondToSceneX. Scroll targets must use this: rounding the
    // target is what quantises follow-playback motion.
    static qreal secondToSceneXExact(const Layout& metrics, double second);
    static Scene build(const BuildRequest& request);
    static int secondToSceneX(const Scene& state, double second);
    static qreal secondToSceneXExact(const Scene& state, double second);
    static double sceneXToSecond(const Scene& state, qreal x);
};

}  // namespace miacode::timeline
