#include "audio/playback/AudioProgram.h"

#include <algorithm>

namespace miacode::audio {
namespace {
const std::array<const char*, kSoundCount> kNames{"answer", "judge", "judge_break", "slide", "break",
    "break_slide_start", "break_slide_finish", "break_slide_tail_break", "judge_break_slide", "ex", "touch",
    "touchhold", "firework", "clock", "track_start"};
}

QString soundName(SoundKind kind)
{
    const auto index = static_cast<std::size_t>(kind);
    return index < kNames.size() ? QString::fromLatin1(kNames[index]) : QString();
}

SoundKind soundKind(const QString& name)
{
    const QString normalized = previewSfxNormalizedKind(name);
    if (normalized == QLatin1String("break_touch")) {
        return SoundKind::BreakTap;
    }
    if (normalized == QLatin1String("break_slide")) {
        return SoundKind::BreakSlideStart;
    }
    for (std::size_t index = 0; index < kNames.size(); ++index) {
        if (normalized == QLatin1String(kNames[index])) {
            return static_cast<SoundKind>(index);
        }
    }
    return SoundKind::Count;
}

AudioProgram AudioProgram::compile(const QVector<TimelineNoteMarker>& notes, double playbackRate,
    const PreviewTimingSettings& timing, const AudioSettings& mix)
{
    AudioProgram program;
    QVector<preview_sfx_timeline::Event> events;
    QVector<preview_sfx_timeline::TouchholdSpan> spans;
    preview_sfx_timeline::buildTimeline(notes, playbackRate, timing, &events, &spans, mix.mineSfxEnabled);
    const auto scheduled =
        preview_sfx_timeline::buildScheduledPlaybacks(events, mix.breakSlideTailCheerMuted);
    program.events.reserve(scheduled.size() + spans.size() * 2);
    for (const auto& event : scheduled) {
        const SoundKind kind = soundKind(event.kind);
        if (kind != SoundKind::Count) {
            program.events.push_back({event.second, kind, SoundEvent::Action::Trigger, event.gain, 0.0});
        }
    }
    program.touchholdSegments = preview_sfx_timeline::buildTouchholdOwnershipSegments(spans);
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
