#include "queuewidget.h"
#include <QComboBox>
#include <QHeaderView>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

QueueWidget::QueueWidget(QWidget *parent)
    : LessonWidget(QStringLiteral("05 · 设备回调与双有界队列"),
        QStringLiteral("SDK 回调持续送入设备 JSON → 原始队列 300 条 → 消费线程解析 → 结果队列 300 条 → GUI 每 20 ms 至多取 20 条。"),
        QStringLiteral("两队列满后淘汰最旧项；原始队列空时条件等待。结果为空时不刷新数据界面，20 ms 定时器继续尝试。\n"
                       "停止顺序：注销并等待回调 → 置退出标志并唤醒 → 消费线程清空两队列 → wait 返回 → 停止取结果定时器。"), parent)
{
    mode_ = new QComboBox(this);
    mode_->addItems({QStringLiteral("正常：每批 1 条 / 间隔 20 ms"),
                    QStringLiteral("原始队列积压：突发 + 慢解析"),
                    QStringLiteral("结果队列积压：突发 + 快解析")});
    mode_->setPlaceholderText(QStringLiteral("自定义参数（见日志）"));
    controls_->addWidget(mode_);

    start_ = button(QStringLiteral("注册回调并启动"));
    cancel_ = button(QStringLiteral("注销回调并停止"));
    cancel_->setEnabled(false);
    connect(start_, &QPushButton::clicked, this, [this] {
        DeviceDemoConfig config;
        if (mode_->currentIndex() == 1) config = {600, 20, 2};
        if (mode_->currentIndex() == 2) config = {600, 20, 0};
        start(config);
    });
    connect(cancel_, &QPushButton::clicked, this, &QueueWidget::cancel);

    table_ = new QTableWidget(0, 6, this);
    table_->setObjectName(QStringLiteral("deviceResults"));
    table_->setHorizontalHeaderLabels({QStringLiteral("序号"), QStringLiteral("设备"), QStringLiteral("时间（UTC）"),
        QStringLiteral("温度 °C"), QStringLiteral("压力 kPa"), QStringLiteral("告警")});
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setMinimumHeight(260);
    body_->addWidget(table_);

    // 复用实验室日志但给数据表留出空间；展示历史独立限制为最近 300 行。
    if (auto *logView = findChild<QPlainTextEdit *>())
        logView->setMaximumHeight(120);

    poll_ = new QTimer(this);
    poll_->setObjectName(QStringLiteral("deviceResultPoll"));
    poll_->setInterval(20);
    poll_->setTimerType(Qt::PreciseTimer);
    connect(poll_, &QTimer::timeout, this, &QueueWidget::pollResults);

}
QueueWidget::~QueueWidget() { cancel(); }
bool QueueWidget::start(DeviceDemoConfig config)
{
    if (running_ || config.framesPerBurst < 1 || config.framesPerBurst > 1000 ||
        config.intervalMs < 1 || config.intervalMs > 1000 || config.parseDelayMs < 0 || config.parseDelayMs > 1000)
        return false;

    resetLog();
    table_->setRowCount(0);

    const int preset = config.framesPerBurst == 1 && config.intervalMs == 20 && config.parseDelayMs == 2 ? 0
        : config.framesPerBurst == 600 && config.intervalMs == 20 && config.parseDelayMs == 2 ? 1
        : config.framesPerBurst == 600 && config.intervalMs == 20 && config.parseDelayMs == 0 ? 2 : -1;
    mode_->setCurrentIndex(preset);

    pollAttempts_ = displayed_ = 0;

    consumer_ = std::make_unique<DeviceConsumer>(config.parseDelayMs);
    consumer_->start();

    auto *consumer = consumer_.get();
    // 这里注册的是 SDK 普通回调，直接在 SDK 线程执行，不绕经 GUI 信号队列。
    if (!source_.registerCallback([consumer](const char *data, qsizetype size) {
            consumer->submitRaw(data, size);
        }, config.framesPerBurst, config.intervalMs))
    {
        consumer_->requestStop();
        consumer_->wait();
        status(QStringLiteral("回调注册失败"));
        return false;
    }

    running_ = true;
    start_->setEnabled(false);
    mode_->setEnabled(false);
    cancel_->setEnabled(true);
    poll_->start();
    log(QStringLiteral("已注册回调：每批 %1 条，批间隔 %2 ms；模拟解析延迟 %3 ms")
        .arg(config.framesPerBurst).arg(config.intervalMs).arg(config.parseDelayMs));
    log(QStringLiteral("回调借用的 JSON 缓冲区在入原始队列时深拷贝；表格保留最近 300 行。"));
    showStats();
    return true;
}
void QueueWidget::cancel()
{
    if (!running_) return;
    // 严格按协议退出，不排空积压，不使用 quit()/terminate()/processEvents()。
    source_.unregisterCallback(); // 保证在途回调已返回，之后不会再触碰 consumer。
    consumer_->requestStop();     // 同一 mutex 下置标志 + wakeAll，避免丢失唤醒。
    consumer_->wait();            // run 优先退出，并负责清空原始队列和结果队列。
    poll_->stop();
    running_ = false;
    start_->setEnabled(true);
    mode_->setEnabled(true);
    cancel_->setEnabled(false);
    const auto s = snapshot();
    log(QStringLiteral("回调已注销，消费者已退出；原始残留丢弃 %1，处理中丢弃 %2，结果残留丢弃 %3；定时器已停止。")
        .arg(s.rawDiscarded).arg(s.inFlightDiscarded).arg(s.resultDiscarded));
    showStats();
    emit completed();
}
DevicePipelineSnapshot QueueWidget::snapshot() const
{
    return consumer_ ? consumer_->snapshot() : DevicePipelineSnapshot{};
}
bool QueueWidget::polling() const { return poll_->isActive(); }
QList<qint64> QueueWidget::displayedSequences() const
{
    QList<qint64> sequences;
    for (int row = 0; row < table_->rowCount(); ++row) sequences.append(table_->item(row, 0)->text().toLongLong());
    return sequences;
}
void QueueWidget::pollResults()
{
    Q_ASSERT(QThread::currentThread() == thread());
    ++pollAttempts_;
    const auto batch = consumer_->takeResults();
    if (batch.isEmpty()) return; // 不更新表格/状态/日志；不停止或重启定时器。
    table_->setUpdatesEnabled(false);
    for (const auto &r : batch) {
        if (table_->rowCount() == DeviceQueueCapacity) table_->removeRow(0);
        const int row = table_->rowCount(); table_->insertRow(row);
        const QStringList values{QString::number(r.sequence), r.deviceId, r.timestamp,
            QString::number(r.temperature, 'f', 1), QString::number(r.pressure, 'f', 1),
            r.alarm ? QStringLiteral("是") : QStringLiteral("否")};
        for (int col = 0; col < values.size(); ++col) table_->setItem(row, col, new QTableWidgetItem(values[col]));
    }
    table_->setUpdatesEnabled(true);
    displayed_ += quint64(batch.size());
    showStats();
    log(QStringLiteral("本次取 %1 条：序号 %2 → %3（跳号表示存在淘汰）；累计展示 %4")
        .arg(batch.size()).arg(batch.first().sequence).arg(batch.last().sequence).arg(displayed_));
    emit batchDisplayed(int(batch.size()));
}
void QueueWidget::showStats()
{
    const auto s = snapshot();
    status(QStringLiteral("%1 · 原始 %2/300，满时淘汰 %3 · 结果 %4/300，满时淘汰 %5\n"
                          "接收 %6 / 解析 %7 / 非法 JSON %8 / 展示 %9 · 原始空等待 %10 次")
        .arg(running_ ? QStringLiteral("运行中") : QStringLiteral("已停止"))
        .arg(s.rawSize).arg(s.rawDropped).arg(s.resultSize).arg(s.resultDropped)
        .arg(s.received).arg(s.parsed).arg(s.invalid).arg(displayed_).arg(s.emptyWaits));
}
