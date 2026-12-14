#include "lessonwidget.h"
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

LessonWidget::LessonWidget(const QString &title, const QString &description,
                           const QString &note, QWidget *parent) : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);

    auto *heading = new QLabel(title, this);
    heading->setStyleSheet("font-size:22px; font-weight:600;");
    layout->addWidget(heading);

    auto *intro = new QLabel(description, this);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    controls_ = new QHBoxLayout;
    layout->addLayout(controls_);

    body_ = new QVBoxLayout;
    layout->addLayout(body_);

    status_ = new QLabel(QStringLiteral("就绪"), this);
    status_->setWordWrap(true);
    layout->addWidget(status_);

    heartbeat_ = new QLabel(this);
    layout->addWidget(heartbeat_);

    log_ = new QPlainTextEdit(this);
    log_->setReadOnly(true);
    log_->setMaximumBlockCount(500);
    layout->addWidget(log_, 1);

    auto *footer = new QLabel(note, this);
    footer->setWordWrap(true);
    layout->addWidget(footer);

    auto *clear = new QPushButton(QStringLiteral("清空日志"), this);
    connect(clear, &QPushButton::clicked, log_, &QPlainTextEdit::clear);
    layout->addWidget(clear, 0, Qt::AlignRight);

    clock_.start();
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        heartbeat_->setText(QStringLiteral("主线程心跳：%1（每 50 ms 尝试更新）").arg(++beats_));
    });
    timer->start(50);
}
QPushButton *LessonWidget::button(const QString &text)
{
    auto *result = new QPushButton(text, this);
    controls_->addWidget(result);
    return result;
}
void LessonWidget::log(const QString &message)
{
    Q_ASSERT(QThread::currentThread() == thread());
    log_->appendPlainText(QStringLiteral("[%1 ms] %2").arg(clock_.elapsed()).arg(message));
}
void LessonWidget::status(const QString &message) { status_->setText(message); }
void LessonWidget::resetLog() { log_->clear(); clock_.restart(); }
QString executionThread()
{
    return QStringLiteral("%1 / 0x%2")
        .arg(QThread::currentThread()->objectName())
        .arg(quintptr(QThread::currentThreadId()), 0, 16);
}
