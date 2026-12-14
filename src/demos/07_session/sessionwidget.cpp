#include "sessionwidget.h"
#include <QAbstractTableModel>
#include <QCloseEvent>
#include <QComboBox>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QTableView>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <tuple>

namespace sessiondemo {
namespace {
SessionOptions optionsForMode(int mode)
{
    SessionOptions options;
    switch (mode) {
    case 1:
        options.deviceCount = 24;
        options.scenesPerDevice = 12;
        options.requestDelayMs = 3;
        break;
    case 2: options.fault = Fault::QueryTimeoutOnce; break;
    case 3: options.fault = Fault::ConfigurationFailure; break;
    case 4: options.fault = Fault::UnsubscribeOnce; break;
    case 5:
        options.callbackIntervalMs = 1;
        options.callbackBurst = 100;
        break;
    default: break;
    }
    return options;
}

bool sameOptions(const SessionOptions &left, const SessionOptions &right)
{
    return std::tie(left.deviceCount, left.scenesPerDevice, left.configTypes, left.pageSize,
                    left.requestDelayMs, left.timeoutMs, left.callbackIntervalMs, left.callbackBurst,
                    left.maxQueryRetries, left.failConfigOrdinal, left.synchronousSubscribeCallback, left.fault)
        == std::tie(right.deviceCount, right.scenesPerDevice, right.configTypes, right.pageSize,
                    right.requestDelayMs, right.timeoutMs, right.callbackIntervalMs, right.callbackBurst,
                    right.maxQueryRetries, right.failConfigOrdinal, right.synchronousSubscribeCallback, right.fault);
}
}

class ConfigurationModel final : public QAbstractTableModel {
public:
    explicit ConfigurationModel(QObject *parent) : QAbstractTableModel(parent) {}
    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(records_.size());
    }
    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 5;
    }
    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() >= records_.size() ||
            (role != Qt::DisplayRole && role != Qt::ToolTipRole)) return {};
        const auto &record = records_.at(index.row());
        switch (index.column()) {
        case 0: return record.deviceId;
        case 1: return record.sceneId;
        case 2: return record.type;
        case 3: return QString::number(record.revision);
        case 4: return record.value;
        default: return {};
        }
    }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole || orientation != Qt::Horizontal) return {};
        const QStringList titles{QStringLiteral("设备"), QStringLiteral("场景"),
            QStringLiteral("配置类型"), QStringLiteral("版本"), QStringLiteral("配置值（完整快照）")};
        return section >= 0 && section < titles.size() ? titles.at(section) : QVariant{};
    }
    void clear() {
        Q_ASSERT(QThread::currentThread() == thread());
        beginResetModel();
        records_.clear();
        rows_.clear();
        endResetModel();
    }
    void install(const ConfigRecords &records) {
        Q_ASSERT(QThread::currentThread() == thread());
        // 一批至多 32 条；初始化基线和后续完整快照都按同一组合键、严格递增版本合并。
        ConfigRecords additions;
        QHash<QString, int> addedRows;
        for (const auto &record : records) {
            const auto key = record.key();
            const auto existing = rows_.constFind(key);
            if (existing != rows_.cend()) {
                const int row = existing.value();
                if (record.revision <= records_.at(row).revision) continue;
                records_[row] = record;
                emit dataChanged(index(row, 0), index(row, 4), {Qt::DisplayRole, Qt::ToolTipRole});
            } else if (addedRows.contains(key)) {
                auto &pending = additions[addedRows.value(key)];
                if (record.revision > pending.revision) pending = record;
            } else {
                addedRows.insert(key, int(additions.size()));
                additions.append(record);
            }
        }
        if (additions.isEmpty()) return;
        const int first = int(records_.size());
        beginInsertRows({}, first, first + int(additions.size()) - 1);
        for (const auto &record : additions) {
            rows_.insert(record.key(), int(records_.size()));
            records_.append(record);
        }
        endInsertRows();
    }
private:
    ConfigRecords records_;
    QHash<QString, int> rows_;
};

SessionWidget::SessionWidget(QWidget *parent)
    : LessonWidget(QStringLiteral("07 · Worker 服务器会话"),
        QStringLiteral("短超时模拟 SDK：登录服务器 → 注册订阅 → 登录设备并获取场景 → 加载各类配置。"
                       "后台逐步推进；GUI 展示进度、取消与实时变更。"),
        QStringLiteral("所有 SDK 句柄由同一后台 Worker 管理；GUI 每批至多安装 32 条后确认，版本较旧的数据不会覆盖新值。\n"
                       "取消先立即置原子标志，再等当前调用返回并清理；关闭窗口采用异步收尾，不在 GUI 等待 SDK。"), parent),
      controller_(new SessionController(this)), model_(new ConfigurationModel(this))
{
    mode_ = new QComboBox(this);
    mode_->setObjectName(QStringLiteral("sessionMode"));
    mode_->addItems({QStringLiteral("正常：6 设备 × 8 场景 × 3 配置"),
                    QStringLiteral("大数据：24 设备 × 12 场景 × 3 配置"),
                    QStringLiteral("查询首次超时，有限重试"),
                    QStringLiteral("配置失败，完整回滚"),
                    QStringLiteral("退订首次失败，手动重试清理"),
                    QStringLiteral("回调高负载")});
    controls_->addWidget(mode_, 1);
    start_ = button(QStringLiteral("开始登录"));
    start_->setObjectName(QStringLiteral("sessionStart"));
    cancel_ = button(QStringLiteral("取消加载"));
    cancel_->setObjectName(QStringLiteral("sessionCancel"));
    logout_ = button(QStringLiteral("登出"));
    logout_->setObjectName(QStringLiteral("sessionLogout"));
    retry_ = button(QStringLiteral("重试清理"));
    retry_->setObjectName(QStringLiteral("sessionRetry"));

    progress_ = new QProgressBar(this);
    progress_->setObjectName(QStringLiteral("sessionProgress"));
    progress_->setRange(0, 100);
    progress_->setValue(0);
    progress_->setFormat(QStringLiteral("整体进度（估算） %p%"));
    body_->addWidget(progress_);
    detail_ = new QLabel(QStringLiteral("等待开始登录。"), this);
    detail_->setObjectName(QStringLiteral("sessionDetail"));
    detail_->setWordWrap(true);
    body_->addWidget(detail_);
    counts_ = new QLabel(this);
    counts_->setObjectName(QStringLiteral("sessionCounts"));
    body_->addWidget(counts_);
    diagnostics_ = new QLabel(this);
    diagnostics_->setObjectName(QStringLiteral("sessionDiagnostics"));
    diagnostics_->setWordWrap(true);
    body_->addWidget(diagnostics_);
    online_ = new QLabel(this);
    online_->setObjectName(QStringLiteral("sessionOnlineStates"));
    body_->addWidget(online_);

    table_ = new QTableView(this);
    table_->setObjectName(QStringLiteral("sessionTable"));
    table_->setModel(model_);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->setVisible(false);
    table_->verticalHeader()->setDefaultSectionSize(24);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    table_->setColumnWidth(0, 140);
    table_->setColumnWidth(1, 160);
    table_->setColumnWidth(2, 130);
    table_->setColumnWidth(3, 75);
    table_->setMinimumHeight(160);
    body_->addWidget(table_, 1);
    if (auto *logView = findChild<QPlainTextEdit *>()) {
        logView->setMinimumHeight(70);
        logView->setMaximumHeight(100);
    }

    connect(start_, &QPushButton::clicked, this, [this] {
        if (controller_->start(selectedOptions()))
            log(QStringLiteral("开始会话 %1：%2").arg(controller_->sessionId())
                .arg(mode_->currentIndex() < 0 ? mode_->placeholderText() : mode_->currentText()));
    });
    connect(cancel_, &QPushButton::clicked, this, [this] {
        controller_->cancel();
        updateButtons();
        status(QStringLiteral("已请求取消：等待当前 SDK 调用返回，随后逐项清理。"));
    });
    connect(logout_, &QPushButton::clicked, controller_, &SessionController::logout);
    connect(retry_, &QPushButton::clicked, controller_, &SessionController::retryCleanup);
    connect(controller_, &SessionController::phaseChanged, this, [this](Phase phase) {
        if (controller_->sessionId() != shownSession_) prepareSession();
        updateButtons();
        log(QStringLiteral("阶段：%1").arg(phaseName(phase)));
        if (phase == Phase::Stopping)
            status(QStringLiteral("正在清理会话；业务回调已隔离，等待逐项释放资源。"));
        else if (phase == Phase::CleanupPending)
            status(QStringLiteral("清理尚未完成，未释放的句柄与回调上下文仍保留。请点击“重试清理”。"));
        else if (phase != Phase::Idle && phase != Phase::Closed)
            status(phase == Phase::Ready ? QStringLiteral("会话已就绪，订阅持续更新；可登出。")
                                       : QStringLiteral("正在加载：表格为只读预览，失败或取消后移除。"));
        showDiagnostics();
    });
    connect(controller_, &SessionController::progressChanged, this, &SessionWidget::showProgress);
    connect(controller_, &SessionController::notice, this, [this](const QString &message) { log(message); });
    connect(controller_, &SessionController::recordsBatch, this,
        [this](quint64 id, quint64 batchId, const ConfigRecords &records, bool initial) {
            Q_UNUSED(initial);
            // 同步安装 GUI 值对象后立即确认；旧消息和取消中的消息不展示，但仍确认以解除发布等待。
            if (id == controller_->sessionId() && id == shownSession_ &&
                !controller_->cancellationRequested() && !closing_)
                model_->install(records);
            controller_->acknowledgeBatch(id, batchId);
        });
    connect(controller_, &SessionController::statesChanged, this,
        [this](quint64 id, const StateUpdates &updates) {
            if (id != shownSession_ || controller_->cancellationRequested() || closing_) return;
            for (const auto &state : updates) {
                const auto previous = states_.constFind(state.key);
                if (previous == states_.cend() || state.revision > previous->revision)
                    states_.insert(state.key, state);
            }
            showOnlineStates();
        });
    connect(controller_, &SessionController::ready, this, [this](quint64 id) {
        if (id != shownSession_ || controller_->cancellationRequested() || closing_) return;
        progress_->setValue(100);
        log(QStringLiteral("会话 %1 已就绪：GUI 已安装全部初始化批次，继续接收订阅更新。").arg(id));
    });
    connect(controller_, &SessionController::ended, this, [this](const SessionSummary &summary) {
        if (summary.sessionId != shownSession_) return;
        model_->clear();
        states_.clear();
        lastCallbackOverflows_ = summary.callbackOverflows;
        const auto message = QStringLiteral("会话 %1 %2；设备 %3 / 场景 %4 / 配置 %5；回调 %6，溢出 %7。%8")
            .arg(summary.sessionId).arg(endReasonName(summary.reason))
            .arg(summary.devicesLoaded).arg(summary.scenesLoaded).arg(summary.configurationsLoaded)
            .arg(summary.callbackMessages).arg(summary.callbackOverflows).arg(summary.error);
        detail_->setText(message);
        status(summary.error.isEmpty() ? QStringLiteral("资源已清理，可重新登录。") : summary.error);
        log(message);
        updateButtons();
        showDiagnostics();
        showOnlineStates();
    });
    connect(controller_, &SessionController::closed, this, [this] {
        diagnosticTimer_->stop();
        updateButtons();
        showDiagnostics();
        status(QStringLiteral("SDK 资源已收尾，后台线程已退出。"));
        if (closeRequested_) QTimer::singleShot(0, this, &QWidget::close);
        emit closed();
    });

    // 只读取审计快照；独立 GUI 定时器使 SDK 短暂阻塞时耗时和资源状态仍能刷新。
    diagnosticTimer_ = new QTimer(this);
    diagnosticTimer_->setInterval(200);
    connect(diagnosticTimer_, &QTimer::timeout, this, &SessionWidget::showDiagnostics);
    diagnosticTimer_->start();
    updateButtons();
    showDiagnostics();
    showOnlineStates();
}

SessionWidget::~SessionWidget() = default;

SessionOptions SessionWidget::selectedOptions() const
{
    return mode_->currentIndex() < 0 ? customOptions_ : optionsForMode(mode_->currentIndex());
}

void SessionWidget::prepareSession()
{
    shownSession_ = controller_->sessionId();
    customOptions_ = controller_->options();
    int preset = -1;
    for (int index = 0; index < mode_->count(); ++index) {
        if (sameOptions(customOptions_, optionsForMode(index))) {
            preset = index;
            break;
        }
    }
    mode_->setPlaceholderText(QStringLiteral("自定义：%1 设备 × %2 场景 × %3 配置")
        .arg(customOptions_.deviceCount).arg(customOptions_.scenesPerDevice).arg(customOptions_.configTypes));
    mode_->setCurrentIndex(preset);
    lastProgress_ = {};
    lastCallbackOverflows_ = 0;
    states_.clear();
    model_->clear();
    resetLog();
    sessionClock_.restart();
    progress_->setValue(0);
    detail_->setText(QStringLiteral("会话 %1 正在启动。").arg(shownSession_));
    showOnlineStates();
}

void SessionWidget::updateButtons()
{
    const Phase phase = controller_->phase();
    const bool loading = phase != Phase::Idle && phase != Phase::Ready &&
        phase != Phase::Stopping && phase != Phase::CleanupPending && phase != Phase::Closed;
    const bool canStart = !closing_ && !controller_->isClosed() &&
        phase == Phase::Idle && !controller_->busy();
    start_->setEnabled(canStart);
    mode_->setEnabled(canStart);
    cancel_->setEnabled(!closing_ && loading && !controller_->cancellationRequested());
    logout_->setEnabled(!closing_ && phase == Phase::Ready && !controller_->cancellationRequested());
    retry_->setEnabled(!controller_->isClosed() && phase == Phase::CleanupPending);
}

void SessionWidget::showProgress(const SessionProgress &progress)
{
    if (progress.sessionId != shownSession_) return;
    lastProgress_ = progress;
    progress_->setValue(qBound(0, progress.percent, 100));
    QString count;
    if (progress.phase == Phase::Ready)
        count = QStringLiteral("初始数据已就绪");
    else if (progress.total > 0)
        count = QStringLiteral("%1 / %2").arg(progress.done).arg(progress.total);
    else if (progress.phase == Phase::Reconciling)
        count = QStringLiteral("核对订阅更新中");
    else if (progress.phase == Phase::DeviceList)
        count = QStringLiteral("发现设备中（已获取 %1 台）").arg(progress.done);
    else if (progress.phase == Phase::Publishing)
        count = QStringLiteral("无待安装配置");
    else
        count = QStringLiteral("本阶段无待处理条目");
    detail_->setText(QStringLiteral("%1 · %2 · %3").arg(phaseName(progress.phase), count, progress.detail));
    showDiagnostics();
}

void SessionWidget::showDiagnostics()
{
    const auto audit = controller_->audit()->snapshot();
    const qint64 elapsed = controller_->busy() && sessionClock_.isValid()
        ? sessionClock_.elapsed() : lastProgress_.elapsedMs;
    counts_->setText(QStringLiteral("设备 %1 · 场景 %2 · 配置 %3 · 表格 %4 行 · 累计耗时 %5 秒")
        .arg(lastProgress_.devices).arg(lastProgress_.scenes).arg(lastProgress_.configurations)
        .arg(model_->rowCount()).arg(elapsed / 1000.0, 0, 'f', 1));
    diagnostics_->setText(QStringLiteral("SDK 活动资源：服务器 %1 / 设备 %2 / 订阅 %3；回调 %4（在途 %5）；"
        "线程约束违例 %6；当前调用：%7%8")
        .arg(audit.activeServers).arg(audit.activeDevices).arg(audit.activeSubscriptions)
        .arg(audit.callbacks).arg(audit.callbacksInFlight).arg(audit.wrongThreadCalls)
        .arg(audit.activeOperation.isEmpty() ? QStringLiteral("无") : audit.activeOperation)
        .arg(lastCallbackOverflows_ ? QStringLiteral("；本次回调溢出 %1").arg(lastCallbackOverflows_) : QString{}));
}

void SessionWidget::showOnlineStates()
{
    int devices = 0, devicesOnline = 0, scenes = 0, scenesOnline = 0, others = 0;
    QString server = QStringLiteral("尚无状态");
    for (const auto &state : states_) {
        if (state.key == QStringLiteral("server") || state.key.startsWith(QStringLiteral("server/"))) {
            server = state.online ? QStringLiteral("在线") : QStringLiteral("离线");
        } else if (state.key.startsWith(QStringLiteral("device/"))) {
            ++devices;
            if (state.online) ++devicesOnline;
        } else if (state.key.startsWith(QStringLiteral("scene/"))) {
            ++scenes;
            if (state.online) ++scenesOnline;
        } else {
            ++others;
        }
    }
    online_->setText(QStringLiteral("订阅状态：服务器 %1 · 已知设备在线 %2/%3 · 已知场景在线 %4/%5%6")
        .arg(server).arg(devicesOnline).arg(devices).arg(scenesOnline).arg(scenes)
        .arg(others ? QStringLiteral(" · 其他状态 %1").arg(others) : QString{}));
}

void SessionWidget::shutdown()
{
    if (closing_ || controller_->isClosed()) return;
    closing_ = true;
    controller_->shutdown();
    updateButtons();
    if (!controller_->isClosed()) status(QStringLiteral("正在关闭：异步清理会话，后台线程退出后允许关闭。"));
}

void SessionWidget::closeEvent(QCloseEvent *event)
{
    if (controller_->isClosed()) {
        event->accept();
        return;
    }
    event->ignore();
    closeRequested_ = true;
    shutdown();
}

} // namespace sessiondemo
