#pragma once

#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QObject>

#include <memory>
#include <utility>

namespace miacode::preview {

// The decoder posts from its own thread. Only this queue owns undelivered
// frames; queued GUI calls must not keep a retired video's file handle open.
template<class Frame>
class PreviewVideoFrameQueue : public std::enable_shared_from_this<PreviewVideoFrameQueue<Frame>>
{
public:
    void seal()
    {
        QMutexLocker lock(&mutex_);
        coalesce_ = false;
        pending_ = 0;
    }

    void setCoalescing(bool enabled)
    {
        QMutexLocker lock(&mutex_);
        coalesce_ = enabled;
    }

    // Run on the receiver thread before releasing the player or receiver.
    void retire()
    {
        QHash<quint64, std::shared_ptr<Frame>> retired;
        QMutexLocker lock(&mutex_);
        active_ = false;
        pending_ = 0;
        retired.swap(frames_);
    }

    template<class Consumer>
    void post(QObject* receiver, const Frame& frame, Consumer consume)
    {
        QMutexLocker lock(&mutex_);
        if (!active_) return;
        if (coalesce_ && pending_ != 0) {
            const auto pending = frames_.value(pending_);
            if (pending && frame.pts() >= pending->pts()) {
                *pending = frame;
                return;
            }
        }

        const quint64 ticket = ++serial_;
        frames_.insert(ticket, std::make_shared<Frame>(frame));
        if (coalesce_) pending_ = ticket;
        // Post under the same lock as seal() so a seek can never coalesce
        // two frames on opposite sides of its notification.
        const bool queued = QMetaObject::invokeMethod(receiver,
            [weak = this->weak_from_this(), ticket, consume = std::move(consume)] {
                if (const auto queue = weak.lock()) {
                    if (const auto ready = queue->take(ticket)) consume(*ready);
                }
            }, Qt::QueuedConnection);
        if (!queued) {
            frames_.remove(ticket);
            if (pending_ == ticket) pending_ = 0;
        }
    }

private:
    std::shared_ptr<Frame> take(quint64 ticket)
    {
        QMutexLocker lock(&mutex_);
        if (pending_ == ticket) pending_ = 0;
        return frames_.take(ticket);
    }

    QMutex mutex_;
    QHash<quint64, std::shared_ptr<Frame>> frames_;
    quint64 serial_ = 0;
    quint64 pending_ = 0;
    bool coalesce_ = false;
    bool active_ = true;
};

} // namespace miacode::preview
