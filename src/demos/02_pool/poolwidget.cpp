#include "poolwidget.h"
#include <QFutureWatcher>
#include <QMutexLocker>
#include <QPushButton>
#include <QSpinBox>
#include <QLabel>
#include <QHBoxLayout>
#include <QtConcurrentRun>

namespace {
quint64 mixBlock(quint64 value)
{
    for (int i = 0; i < 4096; ++i) {
        value ^= value << 13;
        value ^= value >> 7;
        value ^= value << 17;
    }
    return value;
}
}
PoolWidget::PoolWidget(QWidget *parent)
    : LessonWidget(QStringLiteral("02 · 线程池与 QFutureWatcher"),
        QStringLiteral("先选择 1 个线程，再选择 3 个线程运行。比较任务完成顺序、线程复用与实际峰值并发。"),
        QStringLiteral("每项任务持有输入和共享状态，不捕获 QWidget。基础 run 模式通过自己的原子标志取消。\n"
                       "主线程只在 finished 后读取 result；最大线程数不限制排队长度，本例只提交有限批次。"), parent)
{
    controls_->addWidget(new QLabel(QStringLiteral("最大线程数"), this));

    threads_ = new QSpinBox(this);
    threads_->setRange(1, 8);
    threads_->setValue(3);
    controls_->addWidget(threads_);

    start_ = button(QStringLiteral("提交 8 个计算任务"));
    cancel_ = button(QStringLiteral("取消整批"));
    cancel_->setEnabled(false);

    connect(start_, &QPushButton::clicked, this, [this] { start(threads_->value(), 32); });
    connect(cancel_, &QPushButton::clicked, this, &PoolWidget::cancel);
}
PoolWidget::~PoolWidget()
{
    if (state_)
        state_->stop.store(true);
    pool_.waitForDone();
}
quint64 PoolWidget::checksum(int id, int blocks)
{
    quint64 value = quint64(id);
    for (int i = 0; i < blocks; ++i) value = mixBlock(value);
    return value;
}
bool PoolWidget::start(int threads, int tasks, int blocks)
{
    if (pending_ || threads < 1 || threads > 8 || tasks < 1 || tasks > 32 || blocks < 1 || blocks > 100000) return false;
    resetLog();
    results_.clear();
    state_ = std::make_shared<PoolState>();
    pool_.setMaxThreadCount(threads);
    pending_ = tasks;
    start_->setEnabled(false);
    threads_->setEnabled(false);
    cancel_->setEnabled(true);

    status(QStringLiteral("计算中：主线程不等待 future"));
    for (int id = 1; id <= tasks; ++id)
    {
        auto *watcher = new QFutureWatcher<PoolResult>(this);
        connect(watcher, &QFutureWatcher<PoolResult>::finished, this, [this, watcher] {
            const auto result = watcher->result();
            results_.append(result);
            log(QStringLiteral("收到第 %1 个结果：任务 %2 / %3 / %4 / checksum=%5")
                .arg(results_.size()).arg(result.id)
                .arg(result.canceled ? QStringLiteral("取消") : QStringLiteral("完成"))
                .arg(result.execution).arg(result.checksum));
            watcher->deleteLater();

            if (--pending_)
                return;

            int canceled = 0;
            for (const auto &r : results_)
                canceled += r.canceled;

            int peak;
            {
                QMutexLocker lock(&state_->mutex);
                peak = state_->peak;
            }
            status(QStringLiteral("整批结束：完成 %1 / 取消 %2 / 峰值并发 %3")
                .arg(results_.size() - canceled).arg(canceled).arg(peak));
            start_->setEnabled(true);
            threads_->setEnabled(true);
            cancel_->setEnabled(false);
            emit completed(int(results_.size()) - canceled, canceled, peak);
        });

        const auto state = state_;
        watcher->setFuture(QtConcurrent::run(&pool_, [state, id, tasks, blocks] {
            PoolResult result;
            result.id = id;
            result.checksum = quint64(id);
            result.execution = executionThread();
            {
                QMutexLocker lock(&state->mutex);
                ++state->active;
                state->peak = qMax(state->peak, state->active);
            }
            // 不同任务的工作量不同；不承诺固定的完成顺序。
            for (int i = 0; i < blocks * (tasks - id + 1); ++i)
            {
                if (state->stop.load())
                {
                    result.canceled = true;
                    break;
                }
                result.checksum = mixBlock(result.checksum);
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
void PoolWidget::cancel()
{
    if (!pending_) return;
    state_->stop.store(true);
    log(QStringLiteral("取消请求已发出；排队任务也会启动并检查标志，已完成结果保留"));
}
