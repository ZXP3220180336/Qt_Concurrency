#pragma once
#include "common/lessonwidget.h"
#include "deviceconsumer.h"
#include "devicesource.h"
#include <memory>

struct DeviceDemoConfig {
    int framesPerBurst = 1;
    int intervalMs = 20;
    int parseDelayMs = 2;
};
class QTimer;
class QComboBox;
class QTableWidget;
class QueueWidget : public LessonWidget
{
    Q_OBJECT
public:
    explicit QueueWidget(QWidget *parent = nullptr);
    ~QueueWidget() override;
    bool start(DeviceDemoConfig config = {});
    void cancel();
    DevicePipelineSnapshot snapshot() const;
    bool polling() const;
    quint64 pollAttempts() const { return pollAttempts_; }
    quint64 displayedCount() const { return displayed_; }
    QList<qint64> displayedSequences() const;
signals:
    void batchDisplayed(int count);
    void completed();
private:
    void pollResults();
    void showStats();
    // 回调只捕获 consumer 裸指针，cancel 必须先注销并等待回调，再允许释放 consumer。
    std::unique_ptr<DeviceConsumer> consumer_;
    SimulatedDeviceSource source_;
    QTimer *poll_;
    QComboBox *mode_;
    QTableWidget *table_;
    QPushButton *start_;
    QPushButton *cancel_;
    bool running_ = false;
    quint64 pollAttempts_ = 0;
    quint64 displayed_ = 0;
};
