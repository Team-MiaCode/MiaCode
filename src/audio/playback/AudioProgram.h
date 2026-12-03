#pragma once

#include "audio/AudioSettings.h"
#include "core/scene/PreviewSfxTimeline.h"

#include <array>

namespace miacode::audio {

enum class SoundKind {
    Answer,
    Tap,
    BreakTap,
    Slide,
    Break,
    BreakSlideStart,
    BreakSlideFinish,
    BreakSlideTailBreak,
    BreakSlideJudge,
    Ex,
    Touch,
    Touchhold,
    Firework,
    Clock,
    Intro,
    Count,
};

inline constexpr std::size_t kSoundCount = static_cast<std::size_t>(SoundKind::Count);

QString soundKindName(SoundKind kind);
SoundKind soundKindFromName(const QString& name);

struct SoundEvent {
    enum class Action {
        Pause,
        Trigger,
    };

    double chartSeconds = 0.0;
    SoundKind sound = SoundKind::Answer;
    Action action = Action::Trigger;
    double gain = 1.0;
    double sourceSeconds = 0.0;
};

// Compiled, immutable sound schedule resolved from chart notes, timing, and mix settings.
struct AudioProgram {
    QVector<SoundEvent> events;
    QVector<preview_sfx_timeline::TouchholdOwnershipSegment> touchholdSegments;

    static AudioProgram compile(const QVector<TimelineNoteMarker>& notes, double playbackRate,
                                const PreviewTimingSettings& timing, const AudioSettings& mix);
};

} // namespace miacode::audio
