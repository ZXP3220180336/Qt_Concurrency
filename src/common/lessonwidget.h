#pragma once
#include <QWidget>
#include <QElapsedTimer>

class QLabel;
class QPlainTextEdit;
class QVBoxLayout;
class QHBoxLayout;
class QPushButton;

// 只负责公共界面。业务线程从不访问此类或其子控件。
class LessonWidget : public QWidget
{
    Q_OBJECT
public:
    LessonWidget(const QString &title, const QString &description,
                 const QString &note, QWidget *parent = nullptr);
    int heartbeats() const { return beats_; }
protected:
    QPushButton *button(const QString &text);
    void log(const QString &message);
    void status(const QString &message);
    void resetLog();
    QVBoxLayout *body_;
    QHBoxLayout *controls_;
private:
    QLabel *status_;
    QLabel *heartbeat_;
    QPlainTextEdit *log_;
    QElapsedTimer clock_;
    int beats_ = 0;
};

// 在线程实际执行处获取，仅用于教学日志，不用作同步或业务标识。
QString executionThread();
