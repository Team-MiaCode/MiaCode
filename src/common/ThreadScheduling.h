#pragma once

#include <QtGlobal>

namespace miacode {

// Own on the thread whose scheduling policy is being changed.
class InteractiveThreadSchedulingScope final
{
public:
    explicit InteractiveThreadSchedulingScope(const char* role);
    ~InteractiveThreadSchedulingScope();
    InteractiveThreadSchedulingScope(const InteractiveThreadSchedulingScope&) = delete;
    InteractiveThreadSchedulingScope& operator=(const InteractiveThreadSchedulingScope&) = delete;

private:
    unsigned int previousClass_ = 0;
    int previousRelativePriority_ = 0;
    bool changed_ = false;
};

// QSG threads belong to the presentation path for their entire lifetime.
void ensureInteractiveRenderThreadScheduling();

} // namespace miacode
