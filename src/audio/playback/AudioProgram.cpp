#include "audio/playback/AudioProgram.h"

#include <algorithm>

namespace miacode::audio {
namespace {
const std::array<const char*, kSoundCount> kSoundNames{"answer", "judge", "judge_break", "slide", "break",
    "break_slide_start", "break_slide_finish", "break_slide_tail_break", "judge_break_slide", "ex", "touch",
    "touchhold", "firework", "clock", "track_start"};
}

QString soundKindName(SoundKind kind)
{
    const auto index = static_cast<std::size_t>(kind);
    return index < kSoundNames.size() ? QString::fromLatin1(kSoundNames[index]) : QString();
}

SoundKind soundKindFromName(const QString& name)
{
    const QString normalizedName = previewSfxNormalizedKind(name);
    if (normalizedName == QLatin1String("break_touch")) {
        return SoundKind::BreakTap;
    }
    if (normalizedName == QLatin1String("break_slide")) {
        return SoundKind::BreakSlideStart;
    }
    for (std::size_t index = 0; index < kSoundNames.size(); ++index) {
        if (normalizedName == QLatin1String(kSoundNames[index])) {
            return static_cast<SoundKind>(index);
        }
    }
    return SoundKind::Count;
}

AudioProgram AudioProgram::compile(const QVector<TimelineNoteMarker>& noteMarkers, double playbackRate,
    const PreviewTimingSettings& timingSettings, const AudioSettings& audioSettings)
{
    AudioProgram program;
    QVector<preview_sfx_timeline::Event> timelineEvents;
    QVector<preview_sfx_timeline::TouchholdSpan> touchholdSpans;
    preview_sfx_timeline::buildTimeline(noteMarkers, playbackRate, timingSettings, &timelineEvents,
        &touchholdSpans, audioSettings.mineSfxEnabled);
    const auto scheduledSounds =
        preview_sfx_timeline::buildScheduledPlaybacks(timelineEvents, audioSettings.breakSlideTailCheerMuted);
    program.events.reserve(scheduledSounds.size() + touchholdSpans.size() * 2);
    for (const auto& event : scheduledSounds) {
        const SoundKind kind = soundKindFromName(event.kind);
        if (kind != SoundKind::Count) {
            program.events.push_back({event.second, kind, SoundEvent::Action::Trigger, event.gain, 0.0});
        }
    }
    program.touchholdSegments = preview_sfx_timeline::buildTouchholdOwnershipSegments(touchholdSpans);
    for (const auto& segment : program.touchholdSegments) {
        program.events.push_back({segment.startSecond, SoundKind::Touchhold, SoundEvent::Action::Trigger, 1.0,
            segment.sourceOffsetSecond});
        program.events.push_back(
            {segment.endSecond, SoundKind::Touchhold, SoundEvent::Action::Pause, 1.0, 0.0});
    }
    std::stable_sort(
        program.events.begin(), program.events.end(), [](const SoundEvent& left, const SoundEvent& right) {
            if (left.chartSeconds != right.chartSeconds) {
                return left.chartSeconds < right.chartSeconds;
            }
            return left.action < right.action;
        });
    return program;
}

} // namespace miacode::audio
