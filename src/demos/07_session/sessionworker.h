#pragma once

#include "callbackbridge.h"
#include "sdkadapter.h"
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QTimer>

namespace sessiondemo {

class SessionWorker final : public QObject {
    Q_OBJECT
public:
    explicit SessionWorker(SdkFactory factory);
    void begin(quint64 id, SessionOptions options, std::shared_ptr<LoadControl> control,
               std::shared_ptr<SdkAudit> audit);
    void requestStop(quint64 id, EndReason reason);
    void retryCleanup(quint64 id);
    void shutdown();
    void acknowledgeBatch(quint64 id, quint64 batchId);

signals:
    void phaseChanged(quint64 id, sessiondemo::Phase phase);
    void progressChanged(sessiondemo::SessionProgress progress);
    void recordsBatch(quint64 id, quint64 batchId, sessiondemo::ConfigRecords records, bool initial);
    void statesChanged(quint64 id, sessiondemo::StateUpdates states);
    void notice(quint64 id, QString message);
    void ready(quint64 id);
    void ended(sessiondemo::SessionSummary summary);

private:
    struct Device { QString id; QString name; };
    struct Scene { QString deviceId; QString id; QStringList types; };
    void setPhase(Phase phase, const QString &detail = {});
    void scheduleAdvance();
    void advance();
    bool stopping() const;
    bool checkStop();
    void beginStopping(EndReason reason, const QString &error = {});
    void cleanupOneStep();
    void cleanupFailed(const QString &error);
    void finish();
    bool handleReply(const SdkReply &reply);
    void query(SdkHandle handle, const QJsonObject &request);
    void consumeResponse();
    void finishDeviceScenes();
    void beginConfigurationLoad();
    void reconcile();
    void drainCallbacks(quint64 id);
    bool parseRecord(const QJsonObject &object, ConfigRecord &record) const;
    void acceptRecord(const ConfigRecord &record);
    void publishOneBatch();
    void reportProgress();
    void flushStates();

    SdkFactory factory_;
    std::unique_ptr<ISessionSdk> sdk_;
    std::shared_ptr<CallbackBridge> bridge_;
    std::shared_ptr<LoadControl> control_;
    std::shared_ptr<SdkAudit> audit_;
    SessionOptions options_;
    quint64 id_ = 0;
    Phase phase_ = Phase::Idle;
    bool shutdownRequested_ = false;
    bool advanceQueued_ = false;
    bool retryWaiting_ = false;
    quint64 retryTicket_ = 0;
    int queryRetries_ = 0;
    QTimer *tick_ = nullptr;
    QElapsedTimer elapsed_;
    QString detail_;
    QByteArray response_;
    QJsonObject lastRequest_;

    // Resource ledger is independent of the data containers being cleared during logout.
    SdkHandle server_ = 0;
    QList<SdkHandle> subscriptions_;
    QHash<QString, SdkHandle> deviceHandles_;
    QStringList loggedDevices_;
    QList<Device> devices_;
    QSet<QString> deviceIds_;
    QMap<QString, Scene> scenes_;
    QList<ConfigRecord> plans_;
    QSet<QString> planKeys_;
    QMap<QString, ConfigRecord> configurations_;
    QHash<QString, ConfigRecord> earlyConfigurations_;
    QSet<QString> dirtyConfigurations_;
    QHash<QString, StateUpdate> states_;
    QSet<QString> dirtyStates_;
    int deviceIndex_ = 0;
    int deviceOffset_ = 0;
    int sceneOffset_ = 0;
    int configIndex_ = 0;
    bool needsResync_ = false;
    bool resyncing_ = false;
    int resyncRounds_ = 0;
    bool hadReady_ = false;
    int published_ = 0;
    quint64 nextBatchId_ = 0;
    quint64 outstandingBatch_ = 0;
    int cleanupStage_ = 0;
    int cleanupDone_ = 0;
    int cleanupTotal_ = 0;
    SessionSummary summary_;
};
} // namespace sessiondemo
