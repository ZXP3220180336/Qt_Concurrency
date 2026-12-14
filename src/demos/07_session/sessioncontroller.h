#pragma once

#include "sdkadapter.h"
#include <QObject>
#include <QThread>

namespace sessiondemo {
class SessionWorker;

// GUI-thread facade. Normal shutdown is asynchronous; call shutdown() before destruction.
class SessionController : public QObject {
    Q_OBJECT
public:
    explicit SessionController(QObject *parent = nullptr, SdkFactory factory = makeMockSdk);
    ~SessionController() override;
    bool start(SessionOptions options = {});
    void cancel();
    void logout();
    void retryCleanup();
    void shutdown();
    void acknowledgeBatch(quint64 sessionId, quint64 batchId);
    Phase phase() const { return phase_; }
    SessionOptions options() const { return options_; }
    quint64 sessionId() const { return sessionId_; }
    bool busy() const { return busy_; }
    bool isClosed() const { return closed_; }
    bool cancellationRequested() const { return cancelRequested_; }
    std::shared_ptr<SdkAudit> audit() const { return audit_; }

signals:
    void phaseChanged(sessiondemo::Phase phase);
    void progressChanged(sessiondemo::SessionProgress progress);
    // Exactly one batch is outstanding. Receiver must acknowledge after model installation.
    void recordsBatch(quint64 sessionId, quint64 batchId, sessiondemo::ConfigRecords records, bool initial);
    void statesChanged(quint64 sessionId, sessiondemo::StateUpdates states);
    void notice(QString message);
    void ready(quint64 sessionId);
    void ended(sessiondemo::SessionSummary summary);
    void closed();

private:
    // Persistent queued connections also protect the receiver's destruction window:
    // emitting a signal never dereferences a potentially already-deleted Worker.
    Q_SIGNAL void beginRequested(quint64 id, sessiondemo::SessionOptions options,
                                 sessiondemo::ControlPtr control, sessiondemo::AuditPtr audit);
    Q_SIGNAL void stopRequested(quint64 id, sessiondemo::EndReason reason);
    Q_SIGNAL void cleanupRequested(quint64 id);
    Q_SIGNAL void shutdownRequested();
    Q_SIGNAL void batchAcknowledged(quint64 id, quint64 batchId);
    void stop(EndReason reason);
    void setPhase(Phase phase);
    QThread thread_;
    SessionWorker *worker_ = nullptr;
    std::shared_ptr<LoadControl> control_;
    std::shared_ptr<SdkAudit> audit_ = std::make_shared<SdkAudit>();
    quint64 sessionId_ = 0;
    SessionOptions options_;
    Phase phase_ = Phase::Idle;
    bool busy_ = false;
    bool cancelRequested_ = false;
    bool closing_ = false;
    bool closed_ = false;
};
} // namespace sessiondemo
