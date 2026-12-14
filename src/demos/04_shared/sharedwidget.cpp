#include "sharedwidget.h"
#include <QComboBox>
#include <QFutureWatcher>
#include <QMutexLocker>
#include <QPushButton>
#include <QHBoxLayout>
#include <QtConcurrentRun>

bool RoundBarrier::arrive()
{
    QMutexLocker lock(&mutex_);
    if (canceled_)
        return false;
    const int previous = generation_;
    if (++arrived_ == participants_)
    {
        arrived_ = 0;
        ++generation_;
        changed_.wakeAll();
    }
    else
    {
        while (!canceled_ && previous == generation_)
            changed_.wait(&mutex_);
    }
    return !canceled_;
}
void RoundBarrier::cancel()
{
    QMutexLocker lock(&mutex_);
    canceled_ = true;
    changed_.wakeAll();
}
SharedWidget::SharedWidget(QWidget *parent)
    : LessonWidget(QStringLiteral("04 · 共享计数器：互斥锁与原子操作"),
        QStringLiteral("依次运行三种模式。4 个线程各增加 1000 次，正确结果是 4000；拆分读写模式稳定得到 1000。"),
        QStringLiteral("对照模式使用 atomic.load/store + 两道屏障，稳定安排逻辑上的丢失更新；没有执行普通变量数据竞争。\n"
                       "atomic 的单次操作安全，不代表多个操作组成的事务安全。锁保护整个 ++；fetch_add 是一次原子读改写。"), parent)
{
    mode_ = new QComboBox(this);
    mode_->addItems({QStringLiteral("拆分 load / store（逻辑错误）"), QStringLiteral("QMutexLocker 保护 ++"), QStringLiteral("atomic::fetch_add")});
    controls_->addWidget(mode_);
    start_ = button(QStringLiteral("运行计数实验"));
    cancel_ = button(QStringLiteral("取消"));
    cancel_->setEnabled(false);
    connect(start_, &QPushButton::clicked, this, [this] { start(mode_->currentIndex()); });
    connect(cancel_, &QPushButton::clicked, this, &SharedWidget::cancel);
}
SharedWidget::~SharedWidget() { cancel(); pool_.waitForDone(); }
bool SharedWidget::start(int mode, int rounds, int threads)
{
    if (pending_ || mode < 0 || mode > 2 || rounds < 1 || rounds > 1000000 || threads < 2 || threads > 8) return false;
    resetLog();
    state_ = std::make_shared<CounterState>(threads);
    // 屏障参与者必须全部能够运行，不能让它们排在被屏障占满的池后面。
    pool_.setMaxThreadCount(threads);
    pending_ = threads;
    start_->setEnabled(false);
    mode_->setEnabled(false);
    cancel_->setEnabled(true);
    status(QStringLiteral("正在执行，计数结果在全部任务完成后读取"));
    const quint64 expected = quint64(threads) * quint64(rounds);
    for (int id = 0; id < threads; ++id)
    {
        auto *watcher = new QFutureWatcher<void>(this);
        connect(watcher, &QFutureWatcher<void>::finished, this, [this, watcher, mode, expected] {
            watcher->deleteLater();
            if (--pending_) return;

            quint64 actual;
            if (mode == Mutex)
            {
                QMutexLocker lock(&state_->mutex);
                actual = state_->lockedValue;
            }
            else
                actual = state_->atomicValue.load();

            const bool canceled = state_->stop.load();
            const auto text = QStringLiteral("实际 %1 / 完整任务期望 %2 / %3")
                .arg(actual).arg(expected).arg(canceled ? QStringLiteral("已取消，不比较完整结果") : QStringLiteral("完成"));
            log(text);
            status(text);
            start_->setEnabled(true);
            mode_->setEnabled(true);
            cancel_->setEnabled(false);
            emit completed(actual, expected, canceled);
        });
        const auto state = state_;
        watcher->setFuture(QtConcurrent::run(&pool_, [state, mode, rounds] {
            for (int i = 0; i < rounds && !state->stop.load(); ++i)
            {
                if (mode == SplitLoadStore)
                {
                    const auto old = state->atomicValue.load();
                    if (!state->barrier.arrive())
                        return; // 所有人都读到旧值后，才允许写
                    state->atomicValue.store(old + 1);
                    if (!state->barrier.arrive())
                        return; // 所有人都写完后，才进入下一轮
                }
                else if (mode == Mutex)
                {
                    QMutexLocker lock(&state->mutex);
                    ++state->lockedValue;
                } else
                {
                    state->atomicValue.fetch_add(1);
                }
            }
        }));
    }
    return true;
}
void SharedWidget::cancel()
{
    if (!pending_) return;
    state_->stop.store(true);
    state_->barrier.cancel(); // 只改 stop 而不唤醒屏障会导致关窗等待死锁。
}
