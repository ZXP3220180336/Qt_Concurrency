#include "semaphorewidget.h"
#include <QFutureWatcher>
#include <QMutexLocker>
#include <QPushButton>
#include <QSpinBox>
#include <QLabel>
#include <QTimer>
#include <QThread>
#include <QHBoxLayout>
#include <QtConcurrentRun>

SemaphoreWidget::SemaphoreWidget(QWidget *parent)
    : LessonWidget(QStringLiteral("06 · QSemaphore 限制资源并发"),
        QStringLiteral("8 个任务共享有限许可，模拟只能同时使用少量连接的资源。改变许可数，观察资源区峰值。"),
        QStringLiteral("线程池并发数与资源许可数是不同限制。tryAcquire 使用短超时检查取消，QSemaphoreReleaser 在退出时归还许可。\n"
                       "本例以等待占用工作线程演示信号量，任务规模固定；高吞吐系统应在提交前调度，避免大量池线程阻塞。"), parent)
{
    controls_->addWidget(new QLabel(QStringLiteral("资源许可数"), this));

    limit_ = new QSpinBox(this);
    limit_->setRange(1, 4);
    limit_->setValue(2);
    controls_->addWidget(limit_);

    start_ = button(QStringLiteral("启动 8 个任务"));
    cancel_ = button(QStringLiteral("取消并归还许可"));
    cancel_->setEnabled(false);
    connect(start_, &QPushButton::clicked, this, [this] { start(limit_->value()); });
    connect(cancel_, &QPushButton::clicked, this, &SemaphoreWidget::cancel);

    auto *poll = new QTimer(this);
    connect(poll, &QTimer::timeout, this, [this] {
        if (!pending_) return;
        int active, peak;
        {
            QMutexLocker lock(&state_->mutex);
            active = state_->active;
            peak = state_->peak;
        }
        status(QStringLiteral("资源区当前 %1 / 峰值 %2；等待 %3 个结果").arg(active).arg(peak).arg(pending_));
    });
    poll->start(50);
}
SemaphoreWidget::~SemaphoreWidget() { cancel(); pool_.waitForDone(); }
bool SemaphoreWidget::start(int limit, int tasks, int steps, int delayMs)
{
    if (pending_ || limit < 1 || limit > 8 || tasks < 1 || tasks > 16 || steps < 1 || steps > 10000 || delayMs < 0 || delayMs > 100) return false;

    resetLog();

    state_ = std::make_shared<PermitState>(limit);
    pool_.setMaxThreadCount(tasks);
    pending_ = tasks;
    successful_ = canceled_ = 0;
    start_->setEnabled(false);
    limit_->setEnabled(false);
    cancel_->setEnabled(true);

    for (int id = 1; id <= tasks; ++id) {

        auto *watcher = new QFutureWatcher<PermitResult>(this);
        connect(watcher, &QFutureWatcher<PermitResult>::finished, this, [this, watcher] {
            const auto r = watcher->result();
            if (r.canceled)
                ++canceled_;
            else
                ++successful_;
            log(QStringLiteral("任务 %1：%2；%3").arg(r.id)
                .arg(r.canceled ? QStringLiteral("取消") : QStringLiteral("完成")).arg(r.execution));
            watcher->deleteLater();

            if (--pending_)
                return;

            int peak;
            {
                QMutexLocker lock(&state_->mutex);
                peak = state_->peak;
            }
            const int available = state_->permits.available();
            status(QStringLiteral("完成 %1 / 取消 %2 / 资源峰值 %3 / 已归还许可 %4")
                .arg(successful_).arg(canceled_).arg(peak).arg(available));
            start_->setEnabled(true);
            limit_->setEnabled(true);
            cancel_->setEnabled(false);
            emit completed(successful_, canceled_, peak, available);
        });

        const auto state = state_;
        watcher->setFuture(QtConcurrent::run(&pool_, [state, id, steps, delayMs] {
            PermitResult result;
            result.id = id;
            result.execution = executionThread();
            for (;;) {
                if (state->stop.load())
                {
                    result.canceled = true;
                    return result;
                }
                if (state->permits.tryAcquire(1, 20))
                    break;
            }
            // 获得许可后立即建立 RAII；取消、return 都不会泄漏许可。
            QSemaphoreReleaser release(state->permits, 1);
            {
                QMutexLocker lock(&state->mutex);
                ++state->active;
                state->peak = qMax(state->peak, state->active);
            }
            for (int i = 0; i < steps; ++i) {
                if (state->stop.load())
                {
                    result.canceled = true;
                    break;
                }
                if (delayMs)
                    QThread::msleep(static_cast<unsigned long>(delayMs));
            }
            {
                QMutexLocker lock(&state->mutex);
                --state->active;
            }
            return result;
        }));
    }
    return true;
}
void SemaphoreWidget::cancel()
{
    if (pending_) state_->stop.store(true);
}
