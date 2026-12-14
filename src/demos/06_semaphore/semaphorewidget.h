#pragma once
#include "common/lessonwidget.h"
#include <QSemaphore>
#include <QMutex>
#include <QThreadPool>
#include <atomic>
#include <memory>

struct PermitState {
    explicit PermitState(int limit) : permits(limit) {}
    QSemaphore permits;
    QMutex mutex;
    std::atomic_bool stop{false};
    int active = 0;
    int peak = 0;
};
struct PermitResult { bool canceled = false; int id = 0; QString execution; };
class QSpinBox;
class SemaphoreWidget : public LessonWidget
{
    Q_OBJECT
public:
    explicit SemaphoreWidget(QWidget *parent = nullptr);
    ~SemaphoreWidget() override;
    bool start(int limit = 2, int tasks = 8, int steps = 30, int delayMs = 20);
    void cancel();
signals:
    void completed(int successful, int canceled, int peak, int available);
private:
    QThreadPool pool_;
    std::shared_ptr<PermitState> state_;
    QSpinBox *limit_;
    QPushButton *start_;
    QPushButton *cancel_;
    int pending_ = 0;
    int successful_ = 0;
    int canceled_ = 0;
};
