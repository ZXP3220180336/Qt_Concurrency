#pragma once

#include "sessiontypes.h"
#include <QByteArray>
#include <QList>
#include <QMutex>
#include <QQueue>
#include <functional>

namespace sessiondemo {

// SDK callback -> bounded inbox -> one queued wake. Never accesses session/GUI objects.
class CallbackBridge {
public:
    static constexpr int Capacity = 128;
    static constexpr qsizetype MaximumBytes = 1024 * 1024;
    static constexpr qsizetype MaximumMessageBytes = 64 * 1024;
    struct Batch {
        QList<QByteArray> messages;
        bool overflowed = false;
        bool lostStatus = false; // No status-query endpoint exists in this demo protocol.
    };
    struct Statistics { quint64 received = 0; quint64 dropped = 0; int pending = 0; qsizetype bytes = 0; };

    explicit CallbackBridge(std::function<void()> wake);
    void submit(const char *data, qsizetype size, SubscriptionKind kind = SubscriptionKind::ServerStatus);
    Batch take(int maximum = 32);
    void close();
    Statistics statistics() const;
private:
    std::function<void()> wake_;
    mutable QMutex mutex_;
    struct Message { QByteArray data; SubscriptionKind kind; };
    QQueue<Message> messages_;
    qsizetype bytes_ = 0;
    quint64 received_ = 0;
    quint64 dropped_ = 0;
    bool accepting_ = true;
    bool wakeQueued_ = false;
    bool overflowed_ = false;
    bool lostStatus_ = false;
};
} // namespace sessiondemo
