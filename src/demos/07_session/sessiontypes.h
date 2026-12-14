#pragma once

#include <QByteArray>
#include <QList>
#include <QMetaType>
#include <QString>
#include <atomic>
#include <memory>

namespace sessiondemo {

enum class Phase {
    Idle, ServerLogin, Subscribing, DeviceList, DeviceLogin, SceneList,
    ConfigurationLoad, Reconciling, Publishing, Ready, Stopping, CleanupPending, Closed
};
enum class EndReason { Canceled, Failed, LoggedOut, Shutdown };
enum class Fault { None, QueryTimeoutOnce, ConfigurationFailure, UnsubscribeOnce };
enum class SubscriptionKind { ServerStatus, DeviceSceneStatus, ConfigurationChanges };

struct SessionOptions {
    int deviceCount = 6;
    int scenesPerDevice = 8;
    int configTypes = 3;
    int pageSize = 8;
    int requestDelayMs = 15;
    int timeoutMs = 80;
    int callbackIntervalMs = 50;
    int callbackBurst = 1;
    int maxQueryRetries = 2;
    int failConfigOrdinal = 5;
    bool synchronousSubscribeCallback = true;
    Fault fault = Fault::None;
};
bool validOptions(const SessionOptions &options);
QString phaseName(Phase phase);
QString endReasonName(EndReason reason);

struct LoadControl {
    std::atomic_bool stopRequested{false};
    std::atomic<EndReason> reason{EndReason::Canceled};
};
using ControlPtr = std::shared_ptr<LoadControl>;

struct ConfigRecord {
    QString deviceId;
    QString sceneId;
    QString type;
    quint64 revision = 0;
    QString value;
    QString key() const { return deviceId + '/' + sceneId + '/' + type; }
};
using ConfigRecords = QList<ConfigRecord>;

struct SessionProgress {
    quint64 sessionId = 0;
    Phase phase = Phase::Idle;
    int done = 0;
    int total = 0;
    int devices = 0;
    int scenes = 0;
    int configurations = 0;
    int percent = 0;
    qint64 elapsedMs = 0;
    QString detail;
};

struct SessionSummary {
    quint64 sessionId = 0;
    EndReason reason = EndReason::LoggedOut;
    QString error;
    int devicesLoaded = 0;
    int scenesLoaded = 0;
    int configurationsLoaded = 0;
    quint64 callbackMessages = 0;
    quint64 callbackOverflows = 0;
};

// Only value data crosses into the GUI; SDK handles and mutable session maps stay in Worker.
struct StateUpdate {
    QString key;
    quint64 revision = 0;
    bool online = false;
};
using StateUpdates = QList<StateUpdate>;

} // namespace sessiondemo

Q_DECLARE_METATYPE(sessiondemo::Phase)
Q_DECLARE_METATYPE(sessiondemo::EndReason)
Q_DECLARE_METATYPE(sessiondemo::ControlPtr)
Q_DECLARE_METATYPE(sessiondemo::SessionOptions)
Q_DECLARE_METATYPE(sessiondemo::SessionProgress)
Q_DECLARE_METATYPE(sessiondemo::SessionSummary)
Q_DECLARE_METATYPE(sessiondemo::ConfigRecords)
Q_DECLARE_METATYPE(sessiondemo::StateUpdates)

