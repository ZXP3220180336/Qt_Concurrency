#include "workerwidget.h"
#include <QPushButton>

CalculationWorker::CalculationWorker(std::shared_ptr<WorkerControl> control)
    : control_(std::move(control)) {}

void CalculationWorker::calculate(int steps, int delayMs)
{
    Q_ASSERT(QThread::currentThread() == thread());
    emit began(executionThread());
    quint64 sum = 0;
    int done = 0;
    for (; done < steps; ++done) {
        // 不依赖队列取消槽：长槽运行期间，工作线程不能分发其他槽。
        if (control_->stop.load() || QThread::currentThread()->isInterruptionRequested())
            break;
        sum += quint64(done + 1);
        if (delayMs) QThread::msleep(static_cast<unsigned long>(delayMs));
        emit progress(done + 1);
    }
    emit resultReady(done != steps, done, sum, executionThread());
}

WorkerWidget::WorkerWidget(QWidget *parent)
    : LessonWidget(QStringLiteral("01 · QThread 与工作对象"),
        QStringLiteral("点击开始：计算交给 Worker；主线程接收进度与结果。运行中取消，再次开始，观察同一工作线程复用。"),
        QStringLiteral("moveToThread 改变对象归属；普通成员调用不会切换线程。长槽内采用原子停止标志，不能等待队列取消槽。\n"
                       "每步短暂 sleep 仅为观察调度，不代表实际计算性能；关闭时请求中断、quit、wait。"), parent),
      control_(std::make_shared<WorkerControl>()), guiThread_(executionThread())
{
    start_ = button(QStringLiteral("开始求和"));
    cancel_ = button(QStringLiteral("协作取消"));
    cancel_->setEnabled(false);

    thread_.setObjectName(QStringLiteral("Calculation"));
    auto *worker = new CalculationWorker(control_); // 无 parent 才能移动

    qDebug() << QStringLiteral("%1")
                    .arg(worker->thread()->objectName());

    worker->moveToThread(&thread_);

    qDebug() << QStringLiteral("%1")
                    .arg(worker->thread()->objectName());

    connect(&thread_, &QThread::finished, worker, &QObject::deleteLater);
    connect(this, &WorkerWidget::requested, worker, &CalculationWorker::calculate, Qt::QueuedConnection);
    connect(worker, &CalculationWorker::began, this, [this](const QString &where) {
        log(QStringLiteral("Worker 开始，实际执行线程：%1").arg(where));
        emit taskBegan();
    });
    connect(worker, &CalculationWorker::progress, this, [this](int value) {
        status(QStringLiteral("已完成 %1 步；界面回调在 %2").arg(value).arg(executionThread()));
    });
    connect(worker, &CalculationWorker::resultReady, this,
        [this](bool canceled, int steps, quint64 sum, const QString &where) {
            busy_ = false;
            start_->setEnabled(true);
            cancel_->setEnabled(false);
            const auto text = QStringLiteral("%1：%2 步，sum=%3；结果来自 %4")
                .arg(canceled ? QStringLiteral("已取消") : QStringLiteral("完成"))
                .arg(steps).arg(sum).arg(where);
            status(text);
            log(text);
            emit completed(canceled, steps, sum, where != guiThread_);
        });
    connect(start_, &QPushButton::clicked, this, [this] { start(); });
    connect(cancel_, &QPushButton::clicked, this, &WorkerWidget::cancel);

    thread_.start();
}
WorkerWidget::~WorkerWidget()
{
    control_->stop.store(true);
    thread_.requestInterruption();
    thread_.quit();
    thread_.wait(); // worker 不等待 GUI，因此这里无循环等待。
}
bool WorkerWidget::start(int steps, int delayMs)
{
    if (busy_ || steps < 1 || steps > 100000 || delayMs < 0 || delayMs > 100) return false;
    busy_ = true;
    control_->stop.store(false); // 上次结果已到达；不存在重叠任务。
    start_->setEnabled(false);
    cancel_->setEnabled(true);
    resetLog();
    log(QStringLiteral("发送请求：%1；QThread 对象仍归属主线程").arg(executionThread()));
    emit requested(steps, delayMs);
    return true;
}
void WorkerWidget::cancel()
{
    if (!busy_) return;
    control_->stop.store(true);
    log(QStringLiteral("主线程设置原子停止标志，下一步边界检查"));
}
