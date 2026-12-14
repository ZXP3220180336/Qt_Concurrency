#pragma once
#include "common/lessonwidget.h"
#include <QThread>
#include <atomic>
#include <memory>

struct WorkerControl { std::atomic_bool stop{false}; };

class CalculationWorker : public QObject
{
    Q_OBJECT
public:
    explicit CalculationWorker(std::shared_ptr<WorkerControl> control);
public slots:
    void calculate(int steps, int delayMs);
signals:
    void began(QString execution);
    void progress(int completed);
    void resultReady(bool canceled, int completed, quint64 sum, QString execution);
private:
    std::shared_ptr<WorkerControl> control_;
};

class WorkerWidget : public LessonWidget
{
    Q_OBJECT
public:
    explicit WorkerWidget(QWidget *parent = nullptr);
    ~WorkerWidget() override;
    bool start(int steps = 80, int delayMs = 25);
    void cancel();
signals:
    void requested(int steps, int delayMs);
    void taskBegan();
    void completed(bool canceled, int steps, quint64 sum, bool ranInBackground);
private:
    std::shared_ptr<WorkerControl> control_;
    QThread thread_;
    QPushButton *start_;
    QPushButton *cancel_;
    bool busy_ = false;
    QString guiThread_;
};
