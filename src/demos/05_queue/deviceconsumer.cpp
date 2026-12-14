#include "deviceconsumer.h"
#include <QDateTime>
#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMutexLocker>
#include <cmath>

DeviceConsumer::DeviceConsumer(int parseDelayMs) : parseDelayMs_(qBound(0, parseDelayMs, 1000))
{
    setObjectName(QStringLiteral("DeviceConsumer"));
}
DeviceConsumer::~DeviceConsumer() { requestStop(); wait(); }
bool DeviceConsumer::submitRaw(const char *data, qsizetype size)
{
    QMutexLocker lock(&mutex_);
    if (stats_.stopRequested || !data || size <= 0 || size > MaximumFrameBytes) {
        ++stats_.rejected;
        return false;
    }
    // 深拷贝回调借用的缓冲区。不能使用 fromRawData，不能保存 const char*。
    const QByteArray owned(data, size);
    stats_.rawDropped += raw_.push(owned);
    ++stats_.received;
    stats_.rawPeak = qMax(stats_.rawPeak, raw_.size());
    rawAvailable_.wakeOne();
    return true;
}
QList<DeviceResult> DeviceConsumer::takeResults()
{
    QMutexLocker lock(&mutex_);
    if (stats_.stopRequested) return {};
    auto batch = results_.take(DisplayBatchLimit);
    stats_.taken += quint64(batch.size());
    return batch;
}
void DeviceConsumer::requestStop()
{
    QMutexLocker lock(&mutex_);
    stats_.stopRequested = true;
    rawAvailable_.wakeAll();
    delayWake_.wakeAll();
}
DevicePipelineSnapshot DeviceConsumer::snapshot() const
{
    QMutexLocker lock(&mutex_);
    auto result = stats_;
    result.rawSize = raw_.size(); result.resultSize = results_.size();
    return result;
}
std::optional<DeviceResult> DeviceConsumer::parse(const QByteArray &raw)
{
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(raw, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) return std::nullopt;
    const auto object = doc.object();
    const auto id = object.value(QStringLiteral("sequence"));
    const auto device = object.value(QStringLiteral("deviceId"));
    const auto timestamp = object.value(QStringLiteral("timestamp"));
    const auto temperature = object.value(QStringLiteral("temperature"));
    const auto pressure = object.value(QStringLiteral("pressure"));
    const auto alarm = object.value(QStringLiteral("alarm"));
    if (!id.isDouble() || id.toDouble() < 1 || id.toDouble() > 9007199254740991.0 ||
        std::floor(id.toDouble()) != id.toDouble() || !device.isString() || device.toString().isEmpty() ||
        !timestamp.isString() || !QDateTime::fromString(timestamp.toString(), Qt::ISODateWithMs).isValid() ||
        !temperature.isDouble() || !pressure.isDouble() || !alarm.isBool()) return std::nullopt;
    return DeviceResult{qint64(id.toDouble()), device.toString(), timestamp.toString(),
                        temperature.toDouble(), pressure.toDouble(), alarm.toBool()};
}
void DeviceConsumer::run()
{
    for (;;) {
        QByteArray raw;
        {
            QMutexLocker lock(&mutex_);
            while (raw_.empty() && !stats_.stopRequested) {
                ++stats_.emptyWaits;
                rawAvailable_.wait(&mutex_);
            }
            if (stats_.stopRequested) break; // 先检查退出，不继续消费积压。
            raw = raw_.pop();
            stats_.inFlight = true;
            // 可唤醒延迟用于观察积压，wait 释放锁，回调仍可入队。
            QDeadlineTimer deadline(parseDelayMs_);
            while (!stats_.stopRequested && !deadline.hasExpired())
                delayWake_.wait(&mutex_, deadline);
            if (stats_.stopRequested) {
                ++stats_.inFlightDiscarded;
                stats_.inFlight = false;
                break;
            }
        }
        const auto result = parse(raw); // JSON 解析在锁外。
        {
            QMutexLocker lock(&mutex_);
            stats_.inFlight = false;
            // 取消发生在解析中时，也不再发布其结果。
            if (stats_.stopRequested) {
                ++stats_.inFlightDiscarded;
                break;
            }
            if (!result)
            {
                ++stats_.invalid;
                continue;
            }
            ++stats_.parsed;
            stats_.resultDropped += results_.push(*result);
            stats_.resultPeak = qMax(stats_.resultPeak, results_.size());
        }
    }
    // 只在消费线程清理；拥有者在 wait 返回后检查清理完成。
    QMutexLocker lock(&mutex_);
    stats_.rawDiscarded += quint64(raw_.clear());
    stats_.resultDiscarded += quint64(results_.clear());
    stats_.cleanedByConsumer = true;
}
