#pragma once
#include "common/lessonwidget.h"
#include <QFutureWatcher>
#include <QThreadPool>
#include <QVector>

class QProgressBar;
class PromiseWidget : public LessonWidget
{
    Q_OBJECT
public:
    explicit PromiseWidget(QWidget *parent = nullptr);
    ~PromiseWidget() override;
    bool start(int steps = 100, int delayMs = 30);
    void suspend();
    void resume();
    void cancel();
    bool isSuspended() const { return watcher_.isSuspended(); }
    QVector<quint64> results() const { return values_; }
signals:
    void suspended();
    void resultObserved();
    void completed(bool canceled, int observedResults);
private:
    QThreadPool pool_;
    QFutureWatcher<quint64> watcher_;
    QVector<quint64> values_;
    QProgressBar *progress_;
    QPushButton *start_;
    QPushButton *suspend_;
    QPushButton *resume_;
    QPushButton *cancel_;
    bool busy_ = false;
};
