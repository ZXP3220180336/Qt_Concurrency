#include "sessionworker.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QThread>
#include <algorithm>
#include <cmath>

namespace sessiondemo {
namespace {
constexpr int MaximumRecords = 40000;
constexpr int MaximumStates = 12000;
constexpr int BatchSize = 32;
constexpr int ClearBatchSize = 128;
constexpr qsizetype MaximumResponseBytes = 4 * 1024 * 1024;

bool validId(const QJsonValue &value)
{
    const auto id = value.toString();
    return value.isString() && !id.isEmpty() && id.size() <= 128 && !id.contains('/');
}
bool validRevision(const QJsonValue &value)
{
    const double number = value.toDouble(-1);
    return value.isDouble() && number >= 1 && number <= 9007199254740991.0
        && std::floor(number) == number;
}
}

SessionWorker::SessionWorker(SdkFactory factory) : factory_(std::move(factory)) {}

void SessionWorker::begin(quint64 id, SessionOptions options,
                          std::shared_ptr<LoadControl> control, std::shared_ptr<SdkAudit> audit)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (phase_ != Phase::Idle || shutdownRequested_)
        return;
    id_ = id;
    options_ = options;
    control_ = std::move(control);
    audit_ = std::move(audit);
    advanceQueued_ = retryWaiting_ = needsResync_ = resyncing_ = hadReady_ = false;
    ++retryTicket_;
    queryRetries_ = deviceIndex_ = deviceOffset_ = sceneOffset_ = configIndex_ = 0;
    resyncRounds_ = published_ = cleanupStage_ = cleanupDone_ = cleanupTotal_ = 0;
    outstandingBatch_ = nextBatchId_ = 0;
    summary_ = {};
    summary_.sessionId = id_;
    elapsed_.start();
    if (!tick_) {
        tick_ = new QTimer(this);
        tick_->setInterval(100);
        connect(tick_, &QTimer::timeout, this, [this] {
            reportProgress();
            flushStates();
        });
    }
    tick_->start();
    bridge_ = std::make_shared<CallbackBridge>([this, id] {
        // Worker outlives the SDK unsubscribe barrier; lambda data carries no SDK pointers.
        QMetaObject::invokeMethod(this, [this, id] { drainCallbacks(id); }, Qt::QueuedConnection);
    });
    sdk_ = factory_(options_, audit_); // Construct SDK state on its execution thread.
    setPhase(Phase::ServerLogin, QStringLiteral("准备登录服务器"));
    if (!sdk_) {
        beginStopping(EndReason::Failed, QStringLiteral("SDK 适配器创建失败"));
        return;
    }
    scheduleAdvance();
}

void SessionWorker::setPhase(Phase phase, const QString &detail)
{
    phase_ = phase;
    if (!detail.isEmpty())
        detail_ = detail;
    emit phaseChanged(id_, phase_);
    reportProgress();
}

bool SessionWorker::stopping() const
{
    return phase_ == Phase::Stopping || phase_ == Phase::CleanupPending
        || phase_ == Phase::Idle || phase_ == Phase::Closed;
}
bool SessionWorker::checkStop()
{
    if (control_ && control_->stopRequested.load()) {
        beginStopping(shutdownRequested_ ? EndReason::Shutdown : control_->reason.load());
        return true;
    }
    return false;
}

void SessionWorker::scheduleAdvance()
{
    if (advanceQueued_ || retryWaiting_ || phase_ == Phase::CleanupPending
        || phase_ == Phase::Idle || phase_ == Phase::Closed)
        return;
    advanceQueued_ = true;
    const auto id = id_;
    QMetaObject::invokeMethod(this, [this, id] {
        if (id != id_)
            return; // Never clear a new session's scheduling flag from an old event.
        advanceQueued_ = false;
        advance();
    }, Qt::QueuedConnection);
}

bool SessionWorker::handleReply(const SdkReply &reply)
{
    // Callers must first adopt any handle returned by the SDK, including on cancellation.
    if (checkStop())
        return false;
    if (!reply.ok) {
        beginStopping(EndReason::Failed, detail_ + QStringLiteral("：") + reply.error);
        return false;
    }
    return true;
}

void SessionWorker::advance()
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (phase_ == Phase::Stopping) {
        cleanupOneStep();
        return;
    }
    if (stopping() || retryWaiting_ || checkStop())
        return;
    if (!response_.isEmpty()) {
        consumeResponse(); // Parsing is a separate, size-limited, cancelable boundary.
        return;
    }
    switch (phase_) {
    case Phase::ServerLogin: {
        const auto reply = sdk_->loginServer();
        if (reply.handle)
            server_ = reply.handle;
        if (!handleReply(reply)) return;
        if (!server_) {
            beginStopping(EndReason::Failed, QStringLiteral("服务器登录成功但句柄无效"));
            return;
        }
        setPhase(Phase::Subscribing, QStringLiteral("注册服务器、设备场景、配置变更订阅"));
        break;
    }
    case Phase::Subscribing: {
        if (subscriptions_.size() == 3) {
            setPhase(Phase::DeviceList, QStringLiteral("获取子设备列表"));
            break;
        }
        const auto kind = static_cast<SubscriptionKind>(subscriptions_.size());
        const auto bridge = bridge_; // Exists BEFORE subscribe can invoke a synchronous callback.
        const auto reply = sdk_->subscribe(server_, kind, [bridge, kind](const char *data, qsizetype size) {
            bridge->submit(data, size, kind);
        });
        if (reply.handle)
            subscriptions_.append(reply.handle);
        if (!handleReply(reply)) return;
        if (!reply.handle) {
            beginStopping(EndReason::Failed, QStringLiteral("订阅成功但句柄无效"));
            return;
        }
        break;
    }
    case Phase::DeviceList:
        query(server_, {{"op", "devices"}, {"offset", deviceOffset_}, {"limit", options_.pageSize}});
        return;
    case Phase::DeviceLogin: {
        if (deviceIndex_ >= devices_.size()) {
            beginConfigurationLoad();
            return;
        }
        const auto &device = devices_[deviceIndex_];
        detail_ = QStringLiteral("登录设备 %1 / %2：%3")
                      .arg(deviceIndex_ + 1).arg(devices_.size()).arg(device.id);
        const auto reply = sdk_->loginDevice(server_, device.id);
        if (reply.handle) {
            deviceHandles_.insert(device.id, reply.handle);
            loggedDevices_.append(device.id);
        }
        if (!handleReply(reply)) return;
        if (!reply.handle) {
            beginStopping(EndReason::Failed, QStringLiteral("设备登录成功但句柄无效"));
            return;
        }
        sceneOffset_ = 0;
        setPhase(Phase::SceneList, QStringLiteral("加载 %1 的场景").arg(device.id));
        break;
    }
    case Phase::SceneList: {
        const auto device = devices_[deviceIndex_].id;
        query(deviceHandles_.value(device), {{"op", "scenes"}, {"deviceId", device},
                                            {"offset", sceneOffset_}, {"limit", options_.pageSize}});
        return;
    }
    case Phase::ConfigurationLoad:
    case Phase::Reconciling: {
        if (phase_ == Phase::Reconciling && !resyncing_) {
            reconcile();
            return;
        }
        if (configIndex_ >= plans_.size()) {
            resyncing_ = false;
            setPhase(Phase::Reconciling, QStringLiteral("合并已加载基线与带版本的订阅更新"));
            break;
        }
        const auto &plan = plans_[configIndex_];
        detail_ = QStringLiteral("%1 / %2 / %3；配置查询 %4 / %5")
                      .arg(plan.deviceId, plan.sceneId, plan.type).arg(configIndex_).arg(plans_.size());
        query(deviceHandles_.value(plan.deviceId), {{"op", "configuration"},
            {"deviceId", plan.deviceId}, {"sceneId", plan.sceneId}, {"type", plan.type}});
        return;
    }
    case Phase::Publishing:
        publishOneBatch();
        return;
    case Phase::Ready:
        if (needsResync_) {
            setPhase(Phase::Reconciling, QStringLiteral("回调缓存溢出，重新查询配置基线"));
            scheduleAdvance();
        } else {
            publishOneBatch();
        }
        return;
    default:
        return;
    }
    scheduleAdvance();
}

void SessionWorker::query(SdkHandle handle, const QJsonObject &request)
{
    lastRequest_ = request;
    const auto reply = sdk_->query(handle, QJsonDocument(request).toJson(QJsonDocument::Compact));
    if (checkStop())
        return;
    if (!reply.ok) {
        if (reply.retryable && queryRetries_ < options_.maxQueryRetries) {
            const int delay = 25 * (1 << queryRetries_++);
            retryWaiting_ = true;
            const auto ticket = ++retryTicket_;
            const auto id = id_;
            emit notice(id_, QStringLiteral("查询暂时失败，%1 ms 后第 %2 次重试：%3")
                                    .arg(delay).arg(queryRetries_).arg(reply.error));
            QTimer::singleShot(delay, this, [this, id, ticket] {
                if (id != id_ || ticket != retryTicket_ || stopping()) return;
                retryWaiting_ = false;
                scheduleAdvance();
            });
        } else {
            beginStopping(EndReason::Failed, detail_ + QStringLiteral("：") + reply.error);
        }
        return;
    }
    queryRetries_ = 0;
    if (reply.json.isEmpty() || reply.json.size() > MaximumResponseBytes) {
        beginStopping(EndReason::Failed, QStringLiteral("响应为空或超过 4 MiB 上限，请使用分页"));
        return;
    }
    response_ = reply.json;
    scheduleAdvance();
}

void SessionWorker::consumeResponse()
{
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(response_, &error);
    response_.clear();
    if (checkStop()) return;
    if (error.error != QJsonParseError::NoError || !doc.isObject()
        || !doc.object().value("ok").isBool() || !doc.object().value("ok").toBool()) {
        beginStopping(EndReason::Failed, QStringLiteral("JSON 格式或响应业务状态无效"));
        return;
    }
    const auto object = doc.object();
    const auto operation = lastRequest_.value("op").toString();
    if (operation == "configuration") {
        ConfigRecord record;
        if (!parseRecord(object.value("record").toObject(), record)
            || configIndex_ >= plans_.size() || record.key() != plans_[configIndex_].key()) {
            beginStopping(EndReason::Failed, QStringLiteral("配置 JSON 字段、版本或关联标识无效"));
            return;
        }
        if (!configurations_.contains(record.key()))
            configurations_.insert(record.key(), record);
        else
            acceptRecord(record);
        if (earlyConfigurations_.contains(record.key()))
            acceptRecord(earlyConfigurations_.take(record.key()));
        ++configIndex_;
    } else {
        if (!object.value("items").isArray() || !object.value("nextOffset").isDouble()
            || !object.value("total").isDouble()) {
            beginStopping(EndReason::Failed, QStringLiteral("分页响应字段无效"));
            return;
        }
        const auto items = object.value("items").toArray();
        const int offset = operation == "devices" ? deviceOffset_ : sceneOffset_;
        const double nextValue = object.value("nextOffset").toDouble();
        const int next = object.value("nextOffset").toInt(-2);
        const double totalValue = object.value("total").toDouble();
        const int total = object.value("total").toInt(-1);
        if (items.size() > options_.pageSize || nextValue != next || totalValue != total
            || total < 0 || total > 10000 || (next != -1 && next != offset + items.size())
            || (next != -1 && (items.isEmpty() || next >= total))
            || (next == -1 && offset + items.size() != total)) {
            beginStopping(EndReason::Failed, QStringLiteral("分页游标/数量无效，拒绝重复或无限分页"));
            return;
        }
        for (const auto &value : items) {
            if (checkStop()) return;
            const auto item = value.toObject();
            if (!validId(item.value("id"))) {
                beginStopping(EndReason::Failed, QStringLiteral("设备/场景标识无效"));
                return;
            }
            const auto itemId = item.value("id").toString();
            if (operation == "devices") {
                if (deviceIds_.contains(itemId) || devices_.size() >= 64) {
                    beginStopping(EndReason::Failed, QStringLiteral("设备重复或超过演示的 64 台上限"));
                    return;
                }
                deviceIds_.insert(itemId);
                devices_.append({itemId, item.value("name").toString()});
            } else if (operation == "scenes") {
                const auto device = devices_[deviceIndex_].id;
                const auto key = device + '/' + itemId;
                if (scenes_.contains(key) || scenes_.size() >= 10000 || !item.value("configTypes").isArray()) {
                    beginStopping(EndReason::Failed, QStringLiteral("场景重复、超限或缺少配置类型"));
                    return;
                }
                QStringList types;
                const auto typeValues = item.value("configTypes").toArray();
                if (typeValues.size() > 16) {
                    beginStopping(EndReason::Failed, QStringLiteral("配置类型数量超过演示上限"));
                    return;
                }
                for (const auto &type : typeValues) {
                    if (!validId(type) || types.contains(type.toString()) || plans_.size() >= MaximumRecords) {
                        beginStopping(EndReason::Failed, QStringLiteral("配置类型无效、重复或计划超过 40000 条"));
                        return;
                    }
                    types.append(type.toString());
                    ConfigRecord plan{device, itemId, type.toString(), 0, {}};
                    planKeys_.insert(plan.key());
                    plans_.append(std::move(plan));
                }
                scenes_.insert(key, {device, itemId, types});
            } else {
                beginStopping(EndReason::Failed, QStringLiteral("不支持的查询类型"));
                return;
            }
        }
        if (operation == "devices") {
            if (next == -1)
                setPhase(Phase::DeviceLogin, QStringLiteral("设备发现完成，开始逐台登录"));
            else
                deviceOffset_ = next;
        } else {
            if (next == -1)
                finishDeviceScenes();
            else
                sceneOffset_ = next;
        }
    }
    scheduleAdvance();
}

void SessionWorker::finishDeviceScenes()
{
    ++deviceIndex_;
    setPhase(Phase::DeviceLogin, QStringLiteral("已完成 %1 / %2 台设备及其场景")
                                   .arg(deviceIndex_).arg(devices_.size()));
}
void SessionWorker::beginConfigurationLoad()
{
    configIndex_ = 0;
    setPhase(Phase::ConfigurationLoad, QStringLiteral("配置查询计划已确定：%1 项").arg(plans_.size()));
    scheduleAdvance();
}

void SessionWorker::reconcile()
{
    if (needsResync_) {
        if (++resyncRounds_ > 2) {
            beginStopping(EndReason::Failed, QStringLiteral("回调持续过载，两轮重新同步仍有缺口；请降低负载"));
            return;
        }
        needsResync_ = false;
        resyncing_ = true;
        configIndex_ = 0;
        emit notice(id_, QStringLiteral("回调丢失已显式检测：重新查询全部配置，第 %1 轮").arg(resyncRounds_));
        scheduleAdvance();
        return;
    }
    // Full snapshots carry server revisions. Unknown keys cannot contaminate the known baseline.
    earlyConfigurations_.clear();
    if (hadReady_) {
        resyncRounds_ = 0;
        setPhase(Phase::Ready, QStringLiteral("配置基线核对完成，持续接收订阅"));
    } else {
        published_ = 0;
        setPhase(Phase::Publishing, QStringLiteral("分批安装界面数据，每批至多 32 项"));
    }
    scheduleAdvance();
}

bool SessionWorker::parseRecord(const QJsonObject &object, ConfigRecord &record) const
{
    if (!validId(object.value("deviceId")) || !validId(object.value("sceneId"))
        || !validId(object.value("type")) || !validRevision(object.value("revision"))
        || !object.value("value").isString() || object.value("value").toString().size() > 16384)
        return false;
    record = {object.value("deviceId").toString(), object.value("sceneId").toString(),
              object.value("type").toString(), quint64(object.value("revision").toDouble()),
              object.value("value").toString()};
    return true;
}

void SessionWorker::acceptRecord(const ConfigRecord &record)
{
    const auto key = record.key();
    auto it = configurations_.find(key);
    if (it == configurations_.end()) {
        if (hadReady_ || phase_ == Phase::Publishing)
            return; // This protocol demo does not invent structural changes from unknown callbacks.
        if (earlyConfigurations_.size() >= MaximumRecords && !earlyConfigurations_.contains(key)) {
            beginStopping(EndReason::Failed, QStringLiteral("初始化回调对象超过容量限制"));
            return;
        }
        if (earlyConfigurations_.value(key).revision < record.revision)
            earlyConfigurations_.insert(key, record);
    } else if (it->revision < record.revision) {
        *it = record;
        if (hadReady_ || phase_ == Phase::Publishing)
            dirtyConfigurations_.insert(key);
    }
}

void SessionWorker::drainCallbacks(quint64 id)
{
    if (id != id_ || stopping() || !bridge_)
        return;
    if (checkStop()) return;
    const auto batch = bridge_->take();
    if (batch.lostStatus) {
        beginStopping(EndReason::Failed, QStringLiteral("回调过载导致服务器/设备状态缺失；无状态补查接口，停止会话"));
        return;
    }
    if (batch.overflowed)
        needsResync_ = true; // Never silently treat a lossy inbox as a complete configuration stream.
    for (const auto &bytes : batch.messages) {
        QJsonParseError error;
        const auto doc = QJsonDocument::fromJson(bytes, &error);
        if (error.error != QJsonParseError::NoError || !doc.isObject()) {
            beginStopping(EndReason::Failed, QStringLiteral("SDK 回调 JSON 无效"));
            return;
        }
        const auto object = doc.object();
        const auto kind = object.value("kind").toString();
        if (kind == "configuration") {
            ConfigRecord record;
            if (!parseRecord(object.value("record").toObject(), record)) {
                beginStopping(EndReason::Failed, QStringLiteral("SDK 配置回调字段无效"));
                return;
            }
            acceptRecord(record);
            if (stopping()) return;
        } else if (kind == "server" || kind == "state") {
            if (!object.value("online").isBool() || !validRevision(object.value("revision"))) {
                beginStopping(EndReason::Failed, QStringLiteral("SDK 状态回调字段无效"));
                return;
            }
            QString key = QStringLiteral("server");
            if (kind == "state") {
                if (!validId(object.value("deviceId"))) {
                    beginStopping(EndReason::Failed, QStringLiteral("状态回调缺少设备标识"));
                    return;
                }
                key = "device/" + object.value("deviceId").toString();
                if (object.contains("sceneId")) {
                    if (!validId(object.value("sceneId"))) {
                        beginStopping(EndReason::Failed, QStringLiteral("状态回调场景标识无效"));
                        return;
                    }
                    key = "scene/" + object.value("deviceId").toString() + '/' + object.value("sceneId").toString();
                }
            }
            const auto revision = quint64(object.value("revision").toDouble());
            if (states_.size() >= MaximumStates && !states_.contains(key)) {
                beginStopping(EndReason::Failed, QStringLiteral("状态对象超过容量限制"));
                return;
            }
            if (states_.value(key).revision < revision) {
                states_.insert(key, {key, revision, object.value("online").toBool()});
                dirtyStates_.insert(key);
                if (kind == "server" && !object.value("online").toBool()) {
                    beginStopping(EndReason::Failed, QStringLiteral("服务器已离线"));
                    return;
                }
            }
        } else {
            beginStopping(EndReason::Failed, QStringLiteral("不支持的回调类型"));
            return;
        }
    }
    if (phase_ == Phase::Ready)
        scheduleAdvance();
}

void SessionWorker::publishOneBatch()
{
    if (outstandingBatch_)
        return; // No blocking wait: acknowledgement is another queued command.
    const bool initial = phase_ == Phase::Publishing;
    ConfigRecords records;
    if (initial) {
        while (published_ < plans_.size() && records.size() < BatchSize) {
            const auto key = plans_[published_++].key();
            records.append(configurations_.value(key));
            dirtyConfigurations_.remove(key);
        }
        if (records.isEmpty()) {
            if (needsResync_) {
                setPhase(Phase::Reconciling);
                scheduleAdvance();
                return;
            }
            if (checkStop()) return;
            hadReady_ = true;
            resyncRounds_ = 0;
            setPhase(Phase::Ready, QStringLiteral("初始数据已安装，订阅持续运行"));
            flushStates();
            emit ready(id_);
            scheduleAdvance();
            return;
        }
    } else {
        while (!dirtyConfigurations_.isEmpty() && records.size() < BatchSize) {
            auto it = dirtyConfigurations_.begin();
            const auto key = *it;
            dirtyConfigurations_.erase(it);
            records.append(configurations_.value(key));
        }
        if (records.isEmpty()) return;
    }
    outstandingBatch_ = ++nextBatchId_;
    emit recordsBatch(id_, outstandingBatch_, records, initial);
}

void SessionWorker::acknowledgeBatch(quint64 id, quint64 batchId)
{
    if (id != id_ || stopping() || !outstandingBatch_ || outstandingBatch_ != batchId)
        return;
    outstandingBatch_ = 0;
    scheduleAdvance();
}

void SessionWorker::flushStates()
{
    if (stopping() || dirtyStates_.isEmpty()) return;
    StateUpdates updates;
    while (!dirtyStates_.isEmpty() && updates.size() < BatchSize) {
        auto it = dirtyStates_.begin();
        updates.append(states_.value(*it));
        dirtyStates_.erase(it);
    }
    emit statesChanged(id_, updates);
}

void SessionWorker::reportProgress()
{
    if (phase_ == Phase::Idle || phase_ == Phase::Closed) return;
    SessionProgress progress;
    progress.sessionId = id_;
    progress.phase = phase_;
    progress.devices = int(devices_.size());
    progress.scenes = int(scenes_.size());
    progress.configurations = int(configurations_.size());
    progress.elapsedMs = elapsed_.isValid() ? elapsed_.elapsed() : 0;
    progress.detail = detail_;
    int base = 0;
    int weight = 0;
    switch (phase_) {
    case Phase::ServerLogin: progress.total = 1; weight = 5; break;
    case Phase::Subscribing: base = 5; weight = 5; progress.done = int(subscriptions_.size()); progress.total = 3; break;
    case Phase::DeviceList: base = 10; progress.done = int(devices_.size()); break;
    case Phase::DeviceLogin:
    case Phase::SceneList: base = 15; weight = 35; progress.done = deviceIndex_; progress.total = int(devices_.size()); break;
    case Phase::ConfigurationLoad: base = 50; weight = 45; progress.done = configIndex_; progress.total = int(plans_.size()); break;
    case Phase::Reconciling: base = 95; progress.done = resyncing_ ? configIndex_ : 0; progress.total = resyncing_ ? int(plans_.size()) : 0; break;
    case Phase::Publishing: base = 95; weight = 4; progress.done = published_; progress.total = int(plans_.size()); break;
    case Phase::Ready: base = 100; break;
    case Phase::Stopping:
    case Phase::CleanupPending: weight = 100; progress.done = cleanupDone_; progress.total = cleanupTotal_; break;
    default: break;
    }
    progress.percent = base + (progress.total ? weight * progress.done / progress.total : 0);
    emit progressChanged(progress);
}

void SessionWorker::requestStop(quint64 id, EndReason reason)
{
    if (id == id_ && phase_ != Phase::Idle && phase_ != Phase::Closed)
        beginStopping(reason);
}

void SessionWorker::beginStopping(EndReason reason, const QString &error)
{
    if (phase_ == Phase::Stopping || phase_ == Phase::CleanupPending || phase_ == Phase::Idle)
        return;
    summary_.reason = reason;
    summary_.error = error;
    summary_.devicesLoaded = int(devices_.size());
    summary_.scenesLoaded = int(scenes_.size());
    summary_.configurationsLoaded = int(configurations_.size());
    bridge_->close(); // Local gate first; context remains alive through all unsubscribe barriers.
    const auto stats = bridge_->statistics();
    summary_.callbackMessages = stats.received;
    summary_.callbackOverflows = stats.dropped;
    retryWaiting_ = false;
    ++retryTicket_;
    response_.clear();
    outstandingBatch_ = 0;
    cleanupStage_ = cleanupDone_ = 0;
    cleanupTotal_ = 2 + int(loggedDevices_.size()) + int(subscriptions_.size()) + (server_ ? 1 : 0);
    setPhase(Phase::Stopping, error.isEmpty() ? QStringLiteral("停止加载，关闭回调入口并回收资源") : error);
    scheduleAdvance();
}

void SessionWorker::cleanupFailed(const QString &error)
{
    setPhase(Phase::CleanupPending, error + QStringLiteral("；资源及回调上下文仍保留，请重试清理"));
    emit notice(id_, detail_);
}
void SessionWorker::retryCleanup(quint64 id)
{
    if (id != id_ || phase_ != Phase::CleanupPending) return;
    setPhase(Phase::Stopping, QStringLiteral("重试未完成的清理步骤"));
    scheduleAdvance();
}

void SessionWorker::cleanupOneStep()
{
    // Cleanup intentionally ignores the login cancellation token.
    switch (cleanupStage_) {
    case 0:
        detail_ = QStringLiteral("清理客户端配置缓存");
        for (int i = 0; i < ClearBatchSize && !configurations_.isEmpty(); ++i)
            configurations_.erase(configurations_.begin());
        for (int i = 0; i < ClearBatchSize && !earlyConfigurations_.isEmpty(); ++i)
            earlyConfigurations_.erase(earlyConfigurations_.begin());
        for (int i = 0; i < ClearBatchSize && !plans_.isEmpty(); ++i) {
            planKeys_.remove(plans_.last().key());
            plans_.removeLast();
        }
        if (configurations_.isEmpty() && earlyConfigurations_.isEmpty() && plans_.isEmpty()) {
            dirtyConfigurations_.clear();
            ++cleanupStage_;
            ++cleanupDone_;
        }
        break;
    case 1:
        detail_ = QStringLiteral("清理客户端场景及状态缓存");
        for (int i = 0; i < ClearBatchSize && !scenes_.isEmpty(); ++i)
            scenes_.erase(scenes_.begin());
        for (int i = 0; i < ClearBatchSize && !states_.isEmpty(); ++i)
            states_.erase(states_.begin());
        if (scenes_.isEmpty() && states_.isEmpty()) {
            dirtyStates_.clear();
            ++cleanupStage_;
            ++cleanupDone_;
        }
        break;
    case 2:
        if (!loggedDevices_.isEmpty()) {
            const auto device = loggedDevices_.last();
            detail_ = QStringLiteral("登出子设备 %1（剩余 %2 台）").arg(device).arg(loggedDevices_.size());
            const auto reply = sdk_->logoutDevice(deviceHandles_.value(device));
            if (!reply.ok) { cleanupFailed(reply.error); return; }
            deviceHandles_.remove(device);
            loggedDevices_.removeLast();
            ++cleanupDone_;
        } else {
            devices_.clear();
            deviceIds_.clear();
            ++cleanupStage_;
        }
        break;
    case 3:
        if (!subscriptions_.isEmpty()) {
            detail_ = QStringLiteral("退订回调（剩余 %1 项）").arg(subscriptions_.size());
            // No bridge mutex is held. The SDK may wait for an in-flight callback to return.
            const auto reply = sdk_->unsubscribe(subscriptions_.last());
            if (!reply.ok) { cleanupFailed(reply.error); return; }
            subscriptions_.removeLast();
            ++cleanupDone_;
        } else {
            ++cleanupStage_;
        }
        break;
    case 4:
        if (server_) {
            detail_ = QStringLiteral("登出服务器");
            const auto reply = sdk_->logoutServer(server_);
            if (!reply.ok) { cleanupFailed(reply.error); return; }
            server_ = 0;
            ++cleanupDone_;
        }
        ++cleanupStage_;
        break;
    default:
        finish();
        return;
    }
    scheduleAdvance();
}

void SessionWorker::finish()
{
    Q_ASSERT(!server_ && subscriptions_.isEmpty() && deviceHandles_.isEmpty());
    sdk_.reset(); // Destruction, like construction and all SDK calls, belongs to this thread.
    bridge_.reset();
    if (tick_) tick_->stop();
    phase_ = Phase::Idle;
    detail_.clear();
    lastRequest_ = {};
    control_.reset();
    emit ended(summary_);
    if (shutdownRequested_)
        QThread::currentThread()->quit(); // Does not depend on GUI processing an acknowledgement.
}

void SessionWorker::shutdown()
{
    shutdownRequested_ = true;
    if (phase_ == Phase::Idle) {
        QThread::currentThread()->quit();
    } else if (phase_ == Phase::CleanupPending) {
        retryCleanup(id_);
    } else {
        beginStopping(EndReason::Shutdown);
    }
}
} // namespace sessiondemo
