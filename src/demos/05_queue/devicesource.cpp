#include "devicesource.h"
#include <QDateTime>
#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>

SimulatedDeviceSource::~SimulatedDeviceSource() { unregisterCallback(); }
bool SimulatedDeviceSource::registerCallback(Callback callback, int framesPerBurst, int intervalMs)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!callback || framesPerBurst < 1 || framesPerBurst > 1000 || intervalMs < 1 || intervalMs > 1000)
        return false;
    QMutexLocker lock(&mutex_);
    if (!stop_ || isRunning()) return false;
    callback_ = std::move(callback);
    burst_ = framesPerBurst;
    intervalMs_ = intervalMs;
    stop_ = false;
    setObjectName(QStringLiteral("DeviceCallback"));
    start();
    return true;
}
void SimulatedDeviceSource::unregisterCallback()
{
    Q_ASSERT(QThread::currentThread() != this);
    {
        QMutexLocker lock(&mutex_);
        callback_ = {};
        stop_ = true;
        wake_.wakeAll();
    }
    wait(); // 锁外等待：run 可能已复制回调，必须等这次调用结束。
}
QByteArray SimulatedDeviceSource::makeFrame(qint64 sequence)
{
    const QJsonObject object{
        {QStringLiteral("sequence"), sequence},
        {QStringLiteral("deviceId"), QStringLiteral("device-%1").arg(sequence % 4 + 1)},
        {QStringLiteral("timestamp"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {QStringLiteral("temperature"), 20.0 + double(sequence % 500) / 10.0},
        {QStringLiteral("pressure"), 90.0 + double(sequence % 150) / 10.0},
        {QStringLiteral("alarm"), sequence % 7 == 0}
    };
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}
void SimulatedDeviceSource::run()
{
    qint64 sequence = 0;
    for (;;) {
        for (int i = 0; i < burst_; ++i) {
            Callback callback;
            {
                QMutexLocker lock(&mutex_);
                if (stop_) return;
                callback = callback_;
            }
            const QByteArray frame = makeFrame(++sequence);
            callback(frame.constData(), frame.size()); // 不持 SDK 锁调用外部代码。
            // frame 即将销毁；接收方不能保留这个裸指针。
        }
        QMutexLocker lock(&mutex_);
        QDeadlineTimer deadline(intervalMs_);
        while (!stop_ && !deadline.hasExpired()) wake_.wait(&mutex_, deadline);
        if (stop_) return;
    }
}
