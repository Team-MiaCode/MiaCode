#include "common/ThreadScheduling.h"
#include "common/DebugLog.h"

#ifdef Q_OS_MACOS
#include <pthread.h>
#include <pthread/qos.h>
#endif

namespace miacode {

InteractiveThreadSchedulingScope::InteractiveThreadSchedulingScope(const char* role)
{
#ifdef Q_OS_MACOS
    qos_class_t previousClass = QOS_CLASS_UNSPECIFIED;
    const int queryResult = pthread_get_qos_class_np(
        pthread_self(), &previousClass, &previousRelativePriority_);
    previousClass_ = static_cast<unsigned int>(
        previousClass == QOS_CLASS_UNSPECIFIED ? QOS_CLASS_DEFAULT : previousClass);
    const int result = queryResult == 0
        ? pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0)
        : queryResult;
    changed_ = result == 0;
    qos_class_t effectiveClass = QOS_CLASS_UNSPECIFIED;
    pthread_get_qos_class_np(pthread_self(), &effectiveClass, nullptr);
    miacode::debug_log::appendLine(miacode::debug_log::Channel::Runtime,
        QStringLiteral("scheduling/qos"),
        QStringLiteral("role=%1 requested=user_interactive result=%2 previous_class=%3 effective_class=%4")
            .arg(QString::fromLatin1(role)).arg(result).arg(static_cast<unsigned int>(previousClass))
            .arg(static_cast<unsigned int>(effectiveClass)));
#else
    Q_UNUSED(role);
#endif
}

InteractiveThreadSchedulingScope::~InteractiveThreadSchedulingScope()
{
#ifdef Q_OS_MACOS
    if (changed_) {
        pthread_set_qos_class_self_np(
            static_cast<qos_class_t>(previousClass_), previousRelativePriority_);
    }
#endif
}

void ensureInteractiveRenderThreadScheduling()
{
#ifdef Q_OS_MACOS
    thread_local InteractiveThreadSchedulingScope scheduling("render");
#endif
}

} // namespace miacode
