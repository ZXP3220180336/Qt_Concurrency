#pragma once

#include "sessiontypes.h"
#include <QMutex>
#include <QMutexLocker>
#include <QStringList>
#include <QVector>
#include <functional>
#include <memory>

namespace sessiondemo {

using SdkHandle = quint64;
using SdkCallback = std::function<void(const char *, qsizetype)>;

struct SdkReply {
    bool ok = false;
    bool retryable = false;
    QString error;
    SdkHandle handle = 0;
    QByteArray json;
};

struct SdkAuditSnapshot {
    int activeServers = 0;
    int activeDevices = 0;
    int activeSubscriptions = 0;
    int callbacks = 0;
    int callbacksInFlight = 0;
    int wrongThreadCalls = 0;
    QString activeOperation;
    QStringList calls;
    QVector<quintptr> callerThreads;
};

// Thread-safe test/teaching diagnostics, not a source of business decisions.
class SdkAudit {
public:
    SdkAuditSnapshot snapshot() const {
        QMutexLocker lock(&mutex_);
        return data_;
    }
    void update(const std::function<void(SdkAuditSnapshot &)> &fn) {
        QMutexLocker lock(&mutex_);
        fn(data_);
    }
private:
    mutable QMutex mutex_;
    SdkAuditSnapshot data_;
};
using AuditPtr = std::shared_ptr<SdkAudit>;

// Every method, including construction/destruction, is called on the same Worker thread.
// A callback may run on any SDK thread, including synchronously inside subscribe().
// Successful unsubscribe MUST quiesce all callbacks for that handle before returning.
// Failed unsubscribe retains ownership and may continue callbacks.
class ISessionSdk {
public:
    virtual ~ISessionSdk() = default;
    virtual SdkReply loginServer() = 0;
    virtual SdkReply subscribe(SdkHandle server, SubscriptionKind kind, SdkCallback callback) = 0;
    virtual SdkReply loginDevice(SdkHandle server, const QString &deviceId) = 0;
    virtual SdkReply query(SdkHandle handle, const QByteArray &request) = 0;
    virtual SdkReply logoutDevice(SdkHandle device) = 0;
    virtual SdkReply unsubscribe(SdkHandle subscription) = 0;
    virtual SdkReply logoutServer(SdkHandle server) = 0;
};

using SdkFactory = std::function<std::unique_ptr<ISessionSdk>(
    const SessionOptions &, const std::shared_ptr<SdkAudit> &)>;

std::unique_ptr<ISessionSdk> makeMockSdk(const SessionOptions &options,
                                       const std::shared_ptr<SdkAudit> &audit);

} // namespace sessiondemo

Q_DECLARE_METATYPE(sessiondemo::AuditPtr)
