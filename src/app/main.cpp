#include <QApplication>
#include <QCloseEvent>
#include <QCommandLineParser>
#include <QDebug>
#include <QDir>
#include <QFontDatabase>
#include <QTabWidget>
#include <QTimer>
#include "demos/01_worker/workerwidget.h"
#include "demos/02_pool/poolwidget.h"
#include "demos/03_promise/promisewidget.h"
#include "demos/04_shared/sharedwidget.h"
#include "demos/05_queue/queuewidget.h"
#include "demos/06_semaphore/semaphorewidget.h"
#include "demos/07_session/sessionwidget.h"

// Keep the GUI event loop alive until the session SDK has completed asynchronous cleanup.
class DemoWindow : public QTabWidget
{
public:
    sessiondemo::SessionWidget *session = nullptr;
protected:
    void closeEvent(QCloseEvent *event) override
    {
        if (session && !session->isClosed()) {
            event->ignore();
            setCurrentWidget(session);
            session->shutdown();
            return;
        }
        QTabWidget::closeEvent(event);
    }
};

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Qt 并发实验室"));
    QThread::currentThread()->setObjectName(QStringLiteral("Main"));
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("七个可操作的 Qt 并发学习实验"));
    parser.addHelpOption();
    parser.addOption({"demo", "Open lesson 1..7", "number", "1"});
    parser.addOption({"capture", "Save all lesson screenshots and exit", "directory"});
    parser.process(app);
    bool valid = false;
    const int selected = parser.value("demo").toInt(&valid);
    if (!valid || selected < 1 || selected > 7) { qCritical() << "--demo must be 1..7"; return 2; }
#ifdef Q_OS_WIN
    if (parser.isSet("capture")) {
        const int fontId = QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") + "/Fonts/msyh.ttc");
        const auto families = QFontDatabase::applicationFontFamilies(fontId);
        if (!families.isEmpty()) app.setFont(QFont(families.first(), 10));
    }
#endif
    DemoWindow tabs;
    tabs.setWindowTitle(QStringLiteral("Qt 并发实验室"));
    tabs.resize(1120, 700);
    tabs.addTab(new WorkerWidget(&tabs), QStringLiteral("1 · 工作线程"));
    tabs.addTab(new PoolWidget(&tabs), QStringLiteral("2 · 线程池"));
    tabs.addTab(new PromiseWidget(&tabs), QStringLiteral("3 · Promise"));
    tabs.addTab(new SharedWidget(&tabs), QStringLiteral("4 · 共享状态"));
    tabs.addTab(new QueueWidget(&tabs), QStringLiteral("5 · 有界队列"));
    tabs.addTab(new SemaphoreWidget(&tabs), QStringLiteral("6 · 信号量"));
    tabs.session = new sessiondemo::SessionWidget(&tabs);
    tabs.addTab(tabs.session, QStringLiteral("7 · 服务器会话"));
    QObject::connect(tabs.session, &sessiondemo::SessionWidget::closed, &tabs, [&tabs] {
        QTimer::singleShot(0, &tabs, &QWidget::close);
    });
    tabs.setCurrentIndex(selected - 1);
    tabs.show();
    if (parser.isSet("capture")) {
        const QString directory = parser.value("capture");
        if (!QDir().mkpath(directory)) return 2;
        auto *timer = new QTimer(&tabs);
        auto index = std::make_shared<int>(0);
        tabs.setCurrentIndex(0);
        QObject::connect(timer, &QTimer::timeout, &tabs, [&, timer, index, directory] {
            const QString path = QDir(directory).filePath(QStringLiteral("demo-%1.png").arg(*index + 1));
            if (!tabs.grab().save(path)) { app.exit(1); return; }
            if (++*index == tabs.count()) { timer->stop(); tabs.close(); }
            else tabs.setCurrentIndex(*index);
        });
        timer->start(150);
    }
    return app.exec();
}
