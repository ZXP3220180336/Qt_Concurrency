#pragma once

#include "common/lessonwidget.h"
#include "sessioncontroller.h"
#include <QElapsedTimer>
#include <QHash>

class QCloseEvent;
class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QTableView;
class QTimer;

namespace sessiondemo {
class ConfigurationModel;

// 页面只有 GUI 值数据；句柄、SDK 调用与业务状态均由控制器后的 Worker 管理。
class SessionWidget final : public LessonWidget {
    Q_OBJECT
public:
    explicit SessionWidget(QWidget *parent = nullptr);
    ~SessionWidget() override;
    SessionController *controller() const { return controller_; }
    void shutdown();
    bool isClosed() const { return controller_->isClosed(); }

signals:
    void closed();

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    SessionOptions selectedOptions() const;
    void prepareSession();
    void updateButtons();
    void showProgress(const SessionProgress &progress);
    void showDiagnostics();
    void showOnlineStates();

    SessionController *controller_;
    ConfigurationModel *model_;
    QComboBox *mode_;
    QPushButton *start_;
    QPushButton *cancel_;
    QPushButton *logout_;
    QPushButton *retry_;
    QProgressBar *progress_;
    QLabel *detail_;
    QLabel *counts_;
    QLabel *diagnostics_;
    QLabel *online_;
    QTableView *table_;
    QTimer *diagnosticTimer_;
    QElapsedTimer sessionClock_;
    SessionProgress lastProgress_;
    SessionOptions customOptions_;
    QHash<QString, StateUpdate> states_;
    quint64 shownSession_ = 0;
    quint64 lastCallbackOverflows_ = 0;
    bool closing_ = false;
    bool closeRequested_ = false;
};
} // namespace sessiondemo
