#pragma once
#include "common/lessonwidget.h"
#include <QMutex>
#include <QWaitCondition>
#include <QThreadPool>
#include <atomic>
#include <memory>

// 可取消的循环屏障：用于安排可复现的交错，不是待测计数器的保护锁。
class RoundBarrier
{
public:
    explicit RoundBarrier(int participants) : participants_(participants) {}
    bool arrive();
    void cancel();
private:
    QMutex mutex_;
    QWaitCondition changed_;
    int participants_;
    int arrived_ = 0;
    int generation_ = 0;
    bool canceled_ = false;
};
struct CounterState {
    explicit CounterState(int threads) : barrier(threads) {}
    QMutex mutex;
    quint64 lockedValue = 0;
    std::atomic<quint64> atomicValue{0};
    std::atomic_bool stop{false};
    RoundBarrier barrier;
};
class QComboBox;
class SharedWidget : public LessonWidget
{
    Q_OBJECT
public:
    enum Mode { SplitLoadStore, Mutex, Atomic };
    explicit SharedWidget(QWidget *parent = nullptr);
    ~SharedWidget() override;
    bool start(int mode, int rounds = 1000, int threads = 4);
    void cancel();
signals:
    void completed(quint64 actual, quint64 expected, bool canceled);
private:
    QThreadPool pool_;
    std::shared_ptr<CounterState> state_;
    QComboBox *mode_;
    QPushButton *start_;
    QPushButton *cancel_;
    int pending_ = 0;
};
