#pragma once
#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <QByteArray>
#include <functional>

// 模拟 SDK 自有回调线程。回调缓冲区仅在本次调用期间有效。
// 注册/注销由拥有者线程调用；禁止在回调中注销并等待自己。
class SimulatedDeviceSource final : public QThread
{
public:
    using Callback = std::function<void(const char *, qsizetype)>;
    ~SimulatedDeviceSource() override;
    bool registerCallback(Callback callback, int framesPerBurst = 1, int intervalMs = 20);
    // 返回时保证：不再开始新回调，已经开始的回调也已返回。
    void unregisterCallback();
    static QByteArray makeFrame(qint64 sequence);
protected:
    void run() override;
private:
    QMutex mutex_;
    QWaitCondition wake_;
    Callback callback_;
    bool stop_ = true;
    int burst_ = 1;
    int intervalMs_ = 20;
};
