#pragma once
#include "common/lessonwidget.h"
#include <QThreadPool>
#include <QMutex>
#include <QVector>
#include <atomic>
#include <memory>

struct PoolResult {
    int id = 0;
    quint64 checksum = 0;
    bool canceled = false;
    QString execution;
};
struct PoolState {
    std::atomic_bool stop{false};
    QMutex mutex;
    int active = 0;
    int peak = 0;
};
class QSpinBox;
class PoolWidget : public LessonWidget
{
    Q_OBJECT
public:
    explicit PoolWidget(QWidget *parent = nullptr);
    ~PoolWidget() override;
    bool start(int threads = 3, int tasks = 8, int blocks = 250);
    void cancel();
    QVector<PoolResult> results() const { return results_; }
    static quint64 checksum(int id, int blocks);
signals:
    void completed(int finished, int canceled, int peak);
private:
    QThreadPool pool_;
    std::shared_ptr<PoolState> state_;
    QVector<PoolResult> results_;
    QSpinBox *threads_;
    QPushButton *start_;
    QPushButton *cancel_;
    int pending_ = 0;
};
