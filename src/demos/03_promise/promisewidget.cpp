#include "promisewidget.h"
#include <QPromise>
#include <QProgressBar>
#include <QPushButton>
#include <QThread>
#include <QVBoxLayout>
#include <QtConcurrentRun>

PromiseWidget::PromiseWidget(QWidget *parent)
    : LessonWidget(QStringLiteral("03 · QPromise：进度、暂停与取消"),
        QStringLiteral("开始后暂停，观察心跳继续而任务暂停；恢复后继续累加，也可以在暂停期间取消。"),
        QStringLiteral("暂停请求不等于已经暂停：收到 suspended 才确认。任务在 suspendIfRequested / isCanceled 边界配合。\n"
                       "QtConcurrent 自动管理 promise 的 start/finish；界面只读取已就绪结果。短 sleep 用于放慢观察。"), parent)
{
    pool_.setMaxThreadCount(1);

    start_ = button(QStringLiteral("开始"));
    suspend_ = button(QStringLiteral("请求暂停"));
    resume_ = button(QStringLiteral("恢复"));
    cancel_ = button(QStringLiteral("取消"));
    suspend_->setEnabled(false);
    resume_->setEnabled(false);
    cancel_->setEnabled(false);

    progress_ = new QProgressBar(this);
    body_->addWidget(progress_);

    connect(start_, &QPushButton::clicked, this, [this] { start(); });
    connect(suspend_, &QPushButton::clicked, this, &PromiseWidget::suspend);
    connect(resume_, &QPushButton::clicked, this, &PromiseWidget::resume);
    connect(cancel_, &QPushButton::clicked, this, &PromiseWidget::cancel);
    connect(&watcher_, &QFutureWatcher<quint64>::progressValueChanged, progress_, &QProgressBar::setValue);
    connect(&watcher_, &QFutureWatcher<quint64>::resultReadyAt, this, [this](int index) {
        values_.append(watcher_.resultAt(index)); // 已就绪，不等待后续结果。
        log(QStringLiteral("结果[%1] = %2").arg(index).arg(values_.last()));
        emit resultObserved();
    });
    connect(&watcher_, &QFutureWatcher<quint64>::suspended, this, [this] {
        status(QStringLiteral("已确认暂停：工作线程等待恢复，主线程仍响应"));
        log(QStringLiteral("收到 suspended"));
        emit suspended();
    });
    connect(&watcher_, &QFutureWatcher<quint64>::finished, this, [this] {
        busy_ = false;
        const bool canceled = watcher_.isCanceled();
        start_->setEnabled(true);
        suspend_->setEnabled(false);
        resume_->setEnabled(false);
        cancel_->setEnabled(false);
        status(QStringLiteral("%1；界面收到 %2 个结果通知")
            .arg(canceled ? QStringLiteral("已取消") : QStringLiteral("全部完成")).arg(values_.size()));
        log(QStringLiteral("finished：取消不是回滚，已经展示的结果可以保留"));
        emit completed(canceled, int(values_.size()));
    });
}
PromiseWidget::~PromiseWidget()
{
    if (busy_) { watcher_.cancel(); watcher_.resume(); }
    pool_.waitForDone(); // 必须先取消/恢复，避免等待一个永远暂停的任务。
}
bool PromiseWidget::start(int steps, int delayMs)
{
    if (busy_ || steps < 1 || steps > 10000 || delayMs < 0 || delayMs > 100) return false;
    resetLog();
    values_.clear();
    busy_ = true;
    progress_->setRange(0, steps);
    progress_->setValue(0);
    start_->setEnabled(false);
    suspend_->setEnabled(true);
    resume_->setEnabled(false);
    cancel_->setEnabled(true);
    status(QStringLiteral("正在产生累加结果"));
    watcher_.setFuture(QtConcurrent::run(&pool_, [steps, delayMs](QPromise<quint64> &promise) {
        promise.setProgressRange(0, steps);
        quint64 sum = 0;
        for (int i = 1; i <= steps; ++i) {
            promise.suspendIfRequested();
            if (promise.isCanceled()) return;
            if (delayMs) QThread::msleep(static_cast<unsigned long>(delayMs));
            if (promise.isCanceled()) return;
            sum += quint64(i);
            promise.addResult(sum);
            promise.setProgressValue(i);
        }
    }));
    return true;
}
void PromiseWidget::suspend()
{
    if (!busy_ || watcher_.isCanceled()) return;
    watcher_.suspend();
    suspend_->setEnabled(false);
    resume_->setEnabled(true);
    status(QStringLiteral("已请求暂停，等待任务到达检查点"));
}
void PromiseWidget::resume()
{
    if (!busy_ || watcher_.isCanceled()) return;
    watcher_.resume();
    suspend_->setEnabled(true);
    resume_->setEnabled(false);
    status(QStringLiteral("已请求恢复"));
}
void PromiseWidget::cancel()
{
    if (!busy_) return;
    watcher_.cancel();
    watcher_.resume();
    suspend_->setEnabled(false);
    resume_->setEnabled(false);
    cancel_->setEnabled(false);
    status(QStringLiteral("已请求取消，等待 finished"));
}
