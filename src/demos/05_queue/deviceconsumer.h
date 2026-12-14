#pragma once
#include "boundedqueue.h"
#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <QByteArray>
#include <QString>
#include <optional>

struct DeviceResult {
    qint64 sequence = 0;
    QString deviceId;
    QString timestamp;
    double temperature = 0;
    double pressure = 0;
    bool alarm = false;
};
struct DevicePipelineSnapshot {
    int rawSize = 0, resultSize = 0, rawPeak = 0, resultPeak = 0;
    quint64 received = 0, rejected = 0, rawDropped = 0, rawDiscarded = 0;
    quint64 parsed = 0, invalid = 0, inFlightDiscarded = 0;
    quint64 resultDropped = 0, resultDiscarded = 0, taken = 0, emptyWaits = 0;
    bool inFlight = false, stopRequested = false, cleanedByConsumer = false;
};

// QThread 对象在 GUI 线程，run 在消费线程。跨线程普通方法专门由 mutex 保护。
// 两队列都属于本对象；不使用排队槽取消阻塞的 run。
class DeviceConsumer final : public QThread
{
public:
    static constexpr qsizetype MaximumFrameBytes = 4096;
    static constexpr int DisplayBatchLimit = 20;
    explicit DeviceConsumer(int parseDelayMs = 0);
    ~DeviceConsumer() override;
    bool submitRaw(const char *data, qsizetype size);
    QList<DeviceResult> takeResults(); // 空时立即返回；至多 20 条，不等待数据到来。
    void requestStop();               // 只置标志和唤醒；队列由 run 清理。
    DevicePipelineSnapshot snapshot() const;
    static std::optional<DeviceResult> parse(const QByteArray &raw);
protected:
    void run() override;
private:
    const int parseDelayMs_;
    mutable QMutex mutex_;
    QWaitCondition rawAvailable_;
    QWaitCondition delayWake_; // 可取消的模拟解析延迟，不是“队列满等待”。
    DropOldestQueue<QByteArray> raw_;
    DropOldestQueue<DeviceResult> results_;
    DevicePipelineSnapshot stats_;
};
