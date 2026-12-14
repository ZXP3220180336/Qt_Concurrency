#include "callbackbridge.h"
#include <QMutexLocker>

namespace sessiondemo {
CallbackBridge::CallbackBridge(std::function<void()> wake) : wake_(std::move(wake)) {}

void CallbackBridge::submit(const char *data, qsizetype size, SubscriptionKind kind)
{
    bool notify = false;
    {
        QMutexLocker lock(&mutex_);
        if (!accepting_)
            return;
        ++received_;
        if (!data || size <= 0 || size > MaximumMessageBytes) {
            ++dropped_;
            overflowed_ = true;
            lostStatus_ |= kind != SubscriptionKind::ConfigurationChanges;
        } else {
            while (!messages_.isEmpty()
                   && (messages_.size() >= Capacity || bytes_ + size > MaximumBytes)) {
                const auto discarded = messages_.dequeue();
                bytes_ -= discarded.data.size();
                lostStatus_ |= discarded.kind != SubscriptionKind::ConfigurationChanges;
                ++dropped_;
                overflowed_ = true;
            }
            messages_.enqueue({QByteArray(data, size), kind}); // SDK buffer expires on return.
            bytes_ += size;
        }
        if (!wakeQueued_) {
            wakeQueued_ = true;
            notify = true;
        }
    }
    if (notify)
        wake_(); // Never invoke application code while holding the inbox mutex.
}

CallbackBridge::Batch CallbackBridge::take(int maximum)
{
    Batch result;
    bool notify = false;
    {
        QMutexLocker lock(&mutex_);
        result.overflowed = overflowed_;
        result.lostStatus = lostStatus_;
        overflowed_ = false;
        lostStatus_ = false;
        while (maximum-- > 0 && !messages_.isEmpty()) {
            auto data = messages_.dequeue().data;
            bytes_ -= data.size();
            result.messages.append(std::move(data));
        }
        // Producer enqueue and the final empty check share this lock: no lost wakeup.
        wakeQueued_ = !messages_.isEmpty();
        notify = wakeQueued_;
    }
    if (notify)
        wake_();
    return result;
}

void CallbackBridge::close()
{
    QMutexLocker lock(&mutex_);
    accepting_ = false;
    messages_.clear();
    bytes_ = 0;
    wakeQueued_ = false;
    overflowed_ = false;
    lostStatus_ = false;
}
CallbackBridge::Statistics CallbackBridge::statistics() const
{
    QMutexLocker lock(&mutex_);
    return {received_, dropped_, int(messages_.size()), bytes_};
}
} // namespace sessiondemo
