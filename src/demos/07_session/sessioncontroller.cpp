#include "sessioncontroller.h"
#include "sessionworker.h"
#include <QDebug>

namespace sessiondemo {
SessionController::SessionController(QObject *parent, SdkFactory factory) : QObject(parent)
{
    qRegisterMetaType<Phase>();
    qRegisterMetaType<EndReason>();
    qRegisterMetaType<SessionOptions>();
    qRegisterMetaType<ControlPtr>();
    qRegisterMetaType<AuditPtr>();
    qRegisterMetaType<SessionProgress>();
    qRegisterMetaType<SessionSummary>();
    qRegisterMetaType<ConfigRecords>();
    qRegisterMetaType<StateUpdates>();
    thread_.setObjectName(QStringLiteral("ServerSession"));
    worker_ = new SessionWorker(std::move(factory));
    worker_->moveToThread(&thread_);
    connect(this, &SessionController::beginRequested, worker_, &SessionWorker::begin, Qt::QueuedConnection);
    connect(this, &SessionController::stopRequested, worker_, &SessionWorker::requestStop, Qt::QueuedConnection);
    connect(this, &SessionController::cleanupRequested, worker_, &SessionWorker::retryCleanup, Qt::QueuedConnection);
    connect(this, &SessionController::shutdownRequested, worker_, &SessionWorker::shutdown, Qt::QueuedConnection);
    connect(this, &SessionController::batchAcknowledged, worker_, &SessionWorker::acknowledgeBatch, Qt::QueuedConnection);
    connect(&thread_, &QThread::finished, worker_, &QObject::deleteLater);
    connect(&thread_, &QThread::finished, this, [this] {
        closed_ = true;
        busy_ = false;
        worker_ = nullptr;
        setPhase(Phase::Closed);
        emit closed();
    });
    connect(worker_, &SessionWorker::phaseChanged, this, [this](quint64 id, Phase phase) {
        if (id != sessionId_) return;
        if (cancelRequested_ && phase != Phase::Stopping && phase != Phase::CleanupPending)
            return;
        setPhase(phase);
    });
    connect(worker_, &SessionWorker::progressChanged, this, [this](const SessionProgress &progress) {
        if (progress.sessionId != sessionId_ || !busy_) return;
        if (cancelRequested_ && progress.phase != Phase::Stopping && progress.phase != Phase::CleanupPending)
            return;
        emit progressChanged(progress);
    });
    connect(worker_, &SessionWorker::recordsBatch, this,
        [this](quint64 id, quint64 batch, const ConfigRecords &records, bool initial) {
            if (id != sessionId_ || !busy_ || cancelRequested_ || closing_) {
                acknowledgeBatch(id, batch);
                return;
            }
            emit recordsBatch(id, batch, records, initial);
        });
    connect(worker_, &SessionWorker::statesChanged, this, [this](quint64 id, const StateUpdates &states) {
        if (id == sessionId_ && busy_ && !cancelRequested_ && !closing_)
            emit statesChanged(id, states);
    });
    connect(worker_, &SessionWorker::notice, this, [this](quint64 id, const QString &message) {
        if (id == sessionId_) emit notice(message);
    });
    connect(worker_, &SessionWorker::ready, this, [this](quint64 id) {
        if (id != sessionId_ || !busy_) return;
        // A user may have canceled after Worker emitted Ready but before GUI receives it.
        if (cancelRequested_ || closing_) {
            stop(closing_ ? EndReason::Shutdown : control_->reason.load());
            return;
        }
        setPhase(Phase::Ready);
        emit ready(id);
    });
    connect(worker_, &SessionWorker::ended, this, [this](SessionSummary summary) {
        if (summary.sessionId != sessionId_ || !busy_) return;
        busy_ = false;
        control_.reset();
        setPhase(Phase::Idle);
        emit ended(summary);
    });
    thread_.start();
}

SessionController::~SessionController()
{
    // Normal GUI/application close has already awaited closed() asynchronously.
    // Defensive fallback for a caller deleting an active service: never delete a running QThread.
    // Such callers must resolve permanent CleanupPending failures before destruction.
    if (thread_.isRunning()) {
        if (!closing_)
            qWarning() << "SessionController destroyed before closed(); waiting for SDK cleanup";
        shutdown();
        // Worker quits itself without GUI acknowledgement. This defensive blocking path
        // also retries CleanupPending without requiring a blocked GUI slot to run.
        // Permanent SDK cleanup failure has no safe forced-release shortcut.
        while (!thread_.wait(100))
            emit cleanupRequested(sessionId_);
    }
    thread_.wait(); // Includes final thread-local cleanup, even after finished() was delivered.
}

void SessionController::setPhase(Phase phase)
{
    if (phase_ == phase) return;
    phase_ = phase;
    emit phaseChanged(phase_);
}

bool SessionController::start(SessionOptions options)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (busy_ || closing_ || closed_ || !validOptions(options))
        return false;
    busy_ = true;
    cancelRequested_ = false;
    options_ = options;
    ++sessionId_;
    control_ = std::make_shared<LoadControl>();
    audit_ = std::make_shared<SdkAudit>();
    const auto id = sessionId_;
    const auto control = control_;
    const auto audit = audit_;
    setPhase(Phase::ServerLogin);
    emit beginRequested(id, options, control, audit);
    return true;
}

void SessionController::stop(EndReason reason)
{
    if (!busy_ || closed_ || !worker_) return;
    cancelRequested_ = true;
    control_->reason.store(reason);
    control_->stopRequested.store(true);
    const auto id = sessionId_;
    emit stopRequested(id, reason);
    // Immediate GUI feedback is independent of the blocked SDK call.
    if (phase_ != Phase::CleanupPending)
        setPhase(Phase::Stopping);
}

void SessionController::cancel()
{
    if (!cancelRequested_)
        stop(EndReason::Canceled);
}
void SessionController::logout()
{
    if (!cancelRequested_)
        stop(EndReason::LoggedOut);
}
void SessionController::retryCleanup()
{
    if (!busy_ || phase_ != Phase::CleanupPending || closed_) return;
    const auto id = sessionId_;
    setPhase(Phase::Stopping);
    emit cleanupRequested(id);
}
void SessionController::shutdown()
{
    if (closed_ || closing_) return;
    closing_ = true;
    stop(EndReason::Shutdown);
    emit shutdownRequested();
}
void SessionController::acknowledgeBatch(quint64 id, quint64 batch)
{
    if (closed_ || !worker_) return;
    emit batchAcknowledged(id, batch);
}
} // namespace sessiondemo
