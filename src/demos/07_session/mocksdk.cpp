#include "sdkadapter.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QThread>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

namespace sessiondemo {
namespace {

SdkReply success(SdkHandle handle = 0) {
    SdkReply reply;
    reply.ok = true;
    reply.handle = handle;
    return reply;
}

SdkReply failure(const QString &message, bool retryable = false) {
    SdkReply reply;
    reply.error = message;
    reply.retryable = retryable;
    return reply;
}

SdkReply jsonReply(const QJsonObject &object) {
    SdkReply reply = success();
    reply.json = QJsonDocument(object).toJson(QJsonDocument::Compact);
    return reply;
}

QString subscriptionName(SubscriptionKind kind) {
    switch (kind) {
    case SubscriptionKind::ServerStatus: return QStringLiteral("server");
    case SubscriptionKind::DeviceSceneStatus: return QStringLiteral("state");
    case SubscriptionKind::ConfigurationChanges: return QStringLiteral("configuration");
    }
    return QStringLiteral("unknown");
}

quintptr callingThread() {
    return reinterpret_cast<quintptr>(QThread::currentThreadId());
}

// The application only uses this object on its owner thread. The independently
// simulated server and callback threads share the explicitly protected data below.
class MockSdk final : public ISessionSdk {
public:
    MockSdk(SessionOptions options, std::shared_ptr<SdkAudit> audit)
        : options_(options), audit_(audit ? std::move(audit) : std::make_shared<SdkAudit>()),
          ownerThread_(callingThread()) {}

    ~MockSdk() override {
        const bool wrongThread = callingThread() != ownerThread_;
        const bool leaked = server_ != 0 || !devices_.isEmpty() || !subscriptions_.empty();
        if (wrongThread || leaked) {
            audit_->update([&](SdkAuditSnapshot &data) {
                if (wrongThread) ++data.wrongThreadCalls;
                data.calls.append(leaked ? QStringLiteral("destroyWithLiveResources")
                                         : QStringLiteral("destroyOnWrongThread"));
                data.callerThreads.append(callingThread());
            });
        }
        // Defense against a broken caller: never allow a callback thread to outlive
        // this adapter. Do not erase the live-resource audit, which exposes omitted
        // explicit logout/unsubscribe rather than making a failed cleanup look good.
        for (auto &entry : subscriptions_) stopAndJoin(*entry.second);
    }

    SdkReply loginServer() override {
        Operation operation(*this, QStringLiteral("loginServer"));
        if (!operation.correctThread()) return wrongThread();
        if (options_.requestDelayMs > options_.timeoutMs) {
            sleep(options_.timeoutMs);
            return failure(QStringLiteral("服务器登录超时（未创建登录句柄）"), true);
        }
        delay();
        if (server_) return failure(QStringLiteral("服务器已登录"));
        server_ = nextHandle_++;
        audit_->update([](SdkAuditSnapshot &data) { ++data.activeServers; });
        return success(server_);
    }

    SdkReply subscribe(SdkHandle server, SubscriptionKind kind, SdkCallback callback) override {
        Operation operation(*this, QStringLiteral("subscribe:") + subscriptionName(kind));
        if (!operation.correctThread()) return wrongThread();
        delay();
        if (!isServer(server)) return failure(QStringLiteral("无效的服务器句柄"));
        if (!callback) return failure(QStringLiteral("订阅回调不能为空"));
        if (subscriptionName(kind) == QStringLiteral("unknown"))
            return failure(QStringLiteral("无效的订阅类型"));
        for (const auto &entry : subscriptions_)
            if (entry.second->kind == kind) return failure(QStringLiteral("该类型已经订阅"));

        const SdkHandle handle = nextHandle_++;
        auto subscription = std::make_unique<Subscription>();
        subscription->kind = kind;
        subscription->callback = std::move(callback);
        Subscription *raw = subscription.get();
        subscriptions_.emplace(handle, std::move(subscription));
        audit_->update([](SdkAuditSnapshot &data) { ++data.activeSubscriptions; });

        // Real SDKs may invoke the supplied callback before returning its handle.
        if (options_.synchronousSubscribeCallback) deliver(*raw);
        raw->thread = std::thread([this, raw] {
            std::unique_lock<std::mutex> lock(raw->mutex);
            while (!raw->stop) {
                if (raw->wake.wait_for(lock, std::chrono::milliseconds(options_.callbackIntervalMs),
                                      [raw] { return raw->stop; })) break;
                lock.unlock();
                for (int i = 0; i < options_.callbackBurst; ++i) {
                    {
                        std::lock_guard<std::mutex> stopLock(raw->mutex);
                        if (raw->stop) break;
                    }
                    deliver(*raw);
                }
                lock.lock();
            }
        });
        return success(handle);
    }

    SdkReply loginDevice(SdkHandle server, const QString &deviceId) override {
        Operation operation(*this, QStringLiteral("loginDevice:") + deviceId);
        if (!operation.correctThread()) return wrongThread();
        if (options_.requestDelayMs > options_.timeoutMs) {
            sleep(options_.timeoutMs);
            return failure(QStringLiteral("子设备登录超时（未创建登录句柄）"), true);
        }
        delay();
        if (!isServer(server)) return failure(QStringLiteral("无效的服务器句柄"));
        if (!validDevice(deviceId)) return failure(QStringLiteral("子设备不存在"));
        if (devices_.values().contains(deviceId)) return failure(QStringLiteral("子设备已登录"));
        const SdkHandle handle = nextHandle_++;
        devices_.insert(handle, deviceId);
        audit_->update([](SdkAuditSnapshot &data) { ++data.activeDevices; });
        return success(handle);
    }

    SdkReply query(SdkHandle handle, const QByteArray &request) override {
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(request, &parseError);
        const auto object = document.object();
        const QString op = object.value(QStringLiteral("op")).toString();
        Operation operation(*this, QStringLiteral("query:") + op);
        if (!operation.correctThread()) return wrongThread();
        if (parseError.error != QJsonParseError::NoError || !document.isObject())
            return failure(QStringLiteral("请求不是有效的 JSON 对象"));

        if (options_.requestDelayMs > options_.timeoutMs) {
            sleep(options_.timeoutMs);
            return failure(QStringLiteral("透传请求超时"), true);
        }
        if (options_.fault == Fault::QueryTimeoutOnce && !queryTimeoutInjected_) {
            queryTimeoutInjected_ = true;
            sleep(options_.timeoutMs);
            return failure(QStringLiteral("模拟首次透传请求超时"), true);
        }
        delay();

        if (op == QStringLiteral("devices")) {
            if (!isServer(handle)) return failure(QStringLiteral("设备列表查询需要服务器句柄"));
            int offset = 0, limit = 0;
            if (!pageParameters(object, offset, limit)) return failure(QStringLiteral("无效的分页参数"));
            QJsonArray items;
            const int end = static_cast<int>(std::min<qint64>(options_.deviceCount, qint64(offset) + limit));
            for (int index = offset; index < end; ++index) {
                items.append(QJsonObject{{QStringLiteral("id"), deviceName(index)},
                                         {QStringLiteral("name"), QStringLiteral("设备%1").arg(index + 1)}});
            }
            return pageReply(items, end < options_.deviceCount ? end : -1, options_.deviceCount);
        }

        const QString deviceId = object.value(QStringLiteral("deviceId")).toString();
        if (!devices_.contains(handle) || devices_.value(handle) != deviceId)
            return failure(QStringLiteral("查询需要对应子设备的登录句柄"));
        if (op == QStringLiteral("scenes")) {
            int offset = 0, limit = 0;
            if (!pageParameters(object, offset, limit)) return failure(QStringLiteral("无效的分页参数"));
            QJsonArray items;
            QJsonArray types;
            for (int type = 0; type < options_.configTypes; ++type) types.append(typeName(type));
            const int deviceIndex = deviceId.mid(1).toInt() - 1;
            const int end = static_cast<int>(std::min<qint64>(options_.scenesPerDevice, qint64(offset) + limit));
            for (int index = offset; index < end; ++index) {
                const QString id = sceneName(deviceIndex, index);
                items.append(QJsonObject{{QStringLiteral("id"), id},
                                         {QStringLiteral("name"), QStringLiteral("场景%1").arg(id.mid(1))},
                                         {QStringLiteral("configTypes"), types}});
            }
            return pageReply(items, end < options_.scenesPerDevice ? end : -1, options_.scenesPerDevice);
        }
        if (op == QStringLiteral("configuration")) {
            const QString sceneId = object.value(QStringLiteral("sceneId")).toString();
            const QString type = object.value(QStringLiteral("type")).toString();
            if (!validScene(deviceId, sceneId) || !validType(type))
                return failure(QStringLiteral("配置所属场景或配置类型不存在"));
            const QString key = configKey(deviceId, sceneId, type);
            ++configurationQueries_;
            if (options_.fault == Fault::ConfigurationFailure &&
                configurationQueries_ == options_.failConfigOrdinal) failedConfiguration_ = key;
            if (!failedConfiguration_.isEmpty() && failedConfiguration_ == key)
                return failure(QStringLiteral("模拟必需配置查询失败：%1").arg(key));
            std::lock_guard<std::mutex> lock(serverMutex_);
            return jsonReply(QJsonObject{{QStringLiteral("ok"), true},
                                         {QStringLiteral("record"), configuration(deviceId, sceneId, type, false)}});
        }
        return failure(QStringLiteral("未知的透传操作：%1").arg(op));
    }

    SdkReply logoutDevice(SdkHandle device) override {
        if (callingThread() != ownerThread_) {
            Operation operation(*this, QStringLiteral("logoutDevice:wrongThread"));
            return wrongThread();
        }
        Operation operation(*this, QStringLiteral("logoutDevice:") + devices_.value(device));
        if (!operation.correctThread()) return wrongThread();
        delay();
        if (!devices_.contains(device)) return failure(QStringLiteral("无效的子设备句柄"));
        devices_.remove(device);
        audit_->update([](SdkAuditSnapshot &data) { --data.activeDevices; });
        return success();
    }

    SdkReply unsubscribe(SdkHandle subscription) override {
        if (callingThread() != ownerThread_) {
            Operation operation(*this, QStringLiteral("unsubscribe:wrongThread"));
            return wrongThread();
        }
        const auto entry = subscriptions_.find(subscription);
        const QString name = entry == subscriptions_.end() ? QStringLiteral("unknown")
                                                           : subscriptionName(entry->second->kind);
        Operation operation(*this, QStringLiteral("unsubscribe:") + name);
        if (!operation.correctThread()) return wrongThread();
        delay();
        if (entry == subscriptions_.end()) return failure(QStringLiteral("无效的订阅句柄"));
        if (options_.fault == Fault::UnsubscribeOnce && !unsubscribeFailureInjected_) {
            unsubscribeFailureInjected_ = true;
            return failure(QStringLiteral("模拟退订失败；句柄及回调仍然有效，请重试清理"), true);
        }
        stopAndJoin(*entry->second);
        subscriptions_.erase(entry);
        audit_->update([](SdkAuditSnapshot &data) { --data.activeSubscriptions; });
        return success();
    }

    SdkReply logoutServer(SdkHandle server) override {
        Operation operation(*this, QStringLiteral("logoutServer"));
        if (!operation.correctThread()) return wrongThread();
        delay();
        if (!isServer(server)) return failure(QStringLiteral("无效的服务器句柄"));
        if (!devices_.isEmpty() || !subscriptions_.empty())
            return failure(QStringLiteral("必须先登出子设备并退订全部回调"));
        server_ = 0;
        audit_->update([](SdkAuditSnapshot &data) { --data.activeServers; });
        return success();
    }

private:
    struct Subscription {
        SubscriptionKind kind = SubscriptionKind::ServerStatus;
        SdkCallback callback;
        std::mutex mutex;
        std::condition_variable wake;
        bool stop = false;
        std::thread thread;
        quint64 cursor = 0;
    };

    class Operation {
    public:
        Operation(MockSdk &sdk, QString name) : sdk_(sdk), correct_(callingThread() == sdk.ownerThread_) {
            sdk_.audit_->update([&](SdkAuditSnapshot &data) {
                data.activeOperation = name;
                data.calls.append(name);
                data.callerThreads.append(callingThread());
                if (!correct_) ++data.wrongThreadCalls;
            });
        }
        ~Operation() {
            sdk_.audit_->update([](SdkAuditSnapshot &data) { data.activeOperation.clear(); });
        }
        bool correctThread() const { return correct_; }
    private:
        MockSdk &sdk_;
        bool correct_;
    };

    static SdkReply wrongThread() { return failure(QStringLiteral("SDK 必须在创建它的线程中调用")); }
    static void sleep(int milliseconds) {
        if (milliseconds > 0) std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
    }
    void delay() const { sleep(options_.requestDelayMs); }
    bool isServer(SdkHandle handle) const { return handle != 0 && handle == server_; }
    static QString deviceName(int index) { return QStringLiteral("D%1").arg(index + 1); }
    QString sceneName(int deviceIndex, int index) const {
        return QStringLiteral("S%1").arg(deviceIndex * options_.scenesPerDevice + index + 1);
    }
    static QString typeName(int index) { return QStringLiteral("type%1").arg(index + 1); }
    bool validDevice(const QString &deviceId) const {
        bool ok = false;
        const int number = deviceId.mid(1).toInt(&ok);
        return ok && number >= 1 && number <= options_.deviceCount && deviceName(number - 1) == deviceId;
    }
    bool validScene(const QString &deviceId, const QString &sceneId) const {
        if (!validDevice(deviceId)) return false;
        bool ok = false;
        const int number = sceneId.mid(1).toInt(&ok);
        const int first = (deviceId.mid(1).toInt() - 1) * options_.scenesPerDevice + 1;
        return ok && number >= first && number < first + options_.scenesPerDevice &&
               sceneId == QStringLiteral("S%1").arg(number);
    }
    bool validType(const QString &type) const {
        bool ok = false;
        const int number = type.mid(4).toInt(&ok);
        return ok && number >= 1 && number <= options_.configTypes && typeName(number - 1) == type;
    }
    static bool pageParameters(const QJsonObject &object, int &offset, int &limit) {
        const auto offsetValue = object.value(QStringLiteral("offset"));
        const auto limitValue = object.value(QStringLiteral("limit"));
        offset = offsetValue.toInt(-1);
        limit = limitValue.toInt(-1);
        return offsetValue.isDouble() && limitValue.isDouble() && offset >= 0 && limit > 0 &&
               offsetValue.toDouble() == offset && limitValue.toDouble() == limit;
    }
    static SdkReply pageReply(const QJsonArray &items, int nextOffset, int total) {
        return jsonReply(QJsonObject{{QStringLiteral("ok"), true},
                                     {QStringLiteral("items"), items},
                                     {QStringLiteral("nextOffset"), nextOffset},
                                     {QStringLiteral("total"), total}});
    }
    static QString configKey(const QString &deviceId, const QString &sceneId, const QString &type) {
        return deviceId + '/' + sceneId + '/' + type;
    }

    // Caller holds serverMutex_. Queries read the exact revision maintained by
    // callback generation, so replaying early subscription messages cannot roll a
    // newly loaded configuration back to an older state.
    QJsonObject configuration(const QString &deviceId, const QString &sceneId,
                              const QString &type, bool change) {
        const QString key = configKey(deviceId, sceneId, type);
        quint64 &revision = configRevisions_[key];
        if (revision == 0) revision = 1;
        if (change) ++revision;
        return QJsonObject{{QStringLiteral("deviceId"), deviceId},
                           {QStringLiteral("sceneId"), sceneId},
                           {QStringLiteral("type"), type},
                           {QStringLiteral("revision"), static_cast<double>(revision)},
                           {QStringLiteral("value"), QStringLiteral("%1 的值（版本 %2）").arg(key).arg(revision)}};
    }

    QByteArray callbackMessage(Subscription &subscription) {
        std::lock_guard<std::mutex> lock(serverMutex_);
        QJsonObject message;
        const quint64 cursor = subscription.cursor++;
        switch (subscription.kind) {
        case SubscriptionKind::ServerStatus:
            message = QJsonObject{{QStringLiteral("kind"), QStringLiteral("server")},
                                  {QStringLiteral("online"), true},
                                  {QStringLiteral("revision"), static_cast<double>(++serverRevision_)}};
            break;
        case SubscriptionKind::DeviceSceneStatus: {
            if (options_.deviceCount == 0) return {};
            // Cover each device itself, followed by each associated scene. This
            // also emits useful device states when a device currently has no scenes.
            const int statesPerDevice = options_.scenesPerDevice + 1;
            const int deviceIndex = static_cast<int>((cursor / statesPerDevice) % options_.deviceCount);
            const int stateIndex = static_cast<int>(cursor % statesPerDevice);
            const QString deviceId = deviceName(deviceIndex);
            const QString sceneId = stateIndex == 0 ? QString() : sceneName(deviceIndex, stateIndex - 1);
            const QString key = deviceId + '/' + sceneId;
            const quint64 revision = ++stateRevisions_[key];
            message = QJsonObject{{QStringLiteral("kind"), QStringLiteral("state")},
                                  {QStringLiteral("deviceId"), deviceId},
                                  {QStringLiteral("online"), revision % 7 != 0},
                                  {QStringLiteral("revision"), static_cast<double>(revision)}};
            if (!sceneId.isEmpty()) message.insert(QStringLiteral("sceneId"), sceneId);
            break;
        }
        case SubscriptionKind::ConfigurationChanges: {
            if (options_.deviceCount == 0 || options_.scenesPerDevice == 0 || options_.configTypes == 0)
                return {};
            const int typeIndex = static_cast<int>(cursor % options_.configTypes);
            const int sceneIndex = static_cast<int>((cursor / options_.configTypes) % options_.scenesPerDevice);
            const int deviceIndex = static_cast<int>((cursor / options_.configTypes / options_.scenesPerDevice)
                                                      % options_.deviceCount);
            message = QJsonObject{{QStringLiteral("kind"), QStringLiteral("configuration")},
                                  {QStringLiteral("record"), configuration(deviceName(deviceIndex),
                                      sceneName(deviceIndex, sceneIndex), typeName(typeIndex), true)}};
            break;
        }
        }
        return QJsonDocument(message).toJson(QJsonDocument::Compact);
    }

    void deliver(Subscription &subscription) {
        const QByteArray message = callbackMessage(subscription);
        if (message.isEmpty()) return;
        audit_->update([](SdkAuditSnapshot &data) { ++data.callbacks; ++data.callbacksInFlight; });
        // The buffer is owned by the SDK and expires as soon as this callback
        // returns. The receiver must copy it before crossing a thread boundary.
        // No SDK/server lock is held while application callback code runs.
        try {
            subscription.callback(message.constData(), message.size());
        } catch (...) {
            // Exceptions must never escape a foreign SDK callback boundary.
            audit_->update([](SdkAuditSnapshot &data) { data.calls.append(QStringLiteral("callbackException")); });
        }
        audit_->update([](SdkAuditSnapshot &data) { --data.callbacksInFlight; });
    }

    static void stopAndJoin(Subscription &subscription) {
        {
            std::lock_guard<std::mutex> lock(subscription.mutex);
            subscription.stop = true;
        }
        subscription.wake.notify_all();
        if (subscription.thread.joinable()) subscription.thread.join();
    }

    const SessionOptions options_;
    const std::shared_ptr<SdkAudit> audit_;
    const quintptr ownerThread_;
    SdkHandle nextHandle_ = 1;
    SdkHandle server_ = 0;
    QHash<SdkHandle, QString> devices_;
    std::map<SdkHandle, std::unique_ptr<Subscription>> subscriptions_;
    bool queryTimeoutInjected_ = false;
    bool unsubscribeFailureInjected_ = false;
    int configurationQueries_ = 0;
    QString failedConfiguration_;
    std::mutex serverMutex_;
    quint64 serverRevision_ = 0;
    QHash<QString, quint64> stateRevisions_;
    QHash<QString, quint64> configRevisions_;
};

} // namespace

std::unique_ptr<ISessionSdk> makeMockSdk(const SessionOptions &options,
                                       const std::shared_ptr<SdkAudit> &audit) {
    return std::make_unique<MockSdk>(options, audit);
}

} // namespace sessiondemo
