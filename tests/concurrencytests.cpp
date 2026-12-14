#include <QtTest>
#include <QSignalSpy>
#include <QScopeGuard>
#include <QFontDatabase>
#include <QtConcurrentRun>
#include "demos/01_worker/workerwidget.h"
#include "demos/02_pool/poolwidget.h"
#include "demos/03_promise/promisewidget.h"
#include "demos/04_shared/sharedwidget.h"
#include "demos/05_queue/queuewidget.h"
#include "demos/06_semaphore/semaphorewidget.h"

class ConcurrencyTests : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QThread::currentThread()->setObjectName(QStringLiteral("Main"));
#ifdef Q_OS_WIN
        // Windows offscreen 插件不一定枚举系统字体；与截图入口使用同样的回退。
        const int id = QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") + "/Fonts/msyh.ttc");
        const auto families = QFontDatabase::applicationFontFamilies(id);
        if (!families.isEmpty()) QApplication::setFont(QFont(families.first(), 10));
#endif
    }
    void workerResultAndRestart()
    {
        WorkerWidget page;
        QSignalSpy done(&page, &WorkerWidget::completed);
        QVERIFY(page.start(20, 5));
        QVERIFY(!page.start()); // 不允许重叠提交。
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 3000);
        QCOMPARE(done[0][0].toBool(), false);
        QCOMPARE(done[0][1].toInt(), 20);
        QCOMPARE(done[0][2].toULongLong(), 210ULL);
        QVERIFY(done[0][3].toBool()); // 计算确实位于后台。
        QVERIFY(page.heartbeats() > 0);
        QVERIFY(page.start(10, 0));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 2, 3000);
        QCOMPARE(done[1][2].toULongLong(), 55ULL);
    }
    void workerCancellation()
    {
        WorkerWidget page;
        QSignalSpy began(&page, &WorkerWidget::taskBegan);
        QSignalSpy done(&page, &WorkerWidget::completed);
        QVERIFY(page.start(10000, 5));
        QTRY_COMPARE_WITH_TIMEOUT(began.size(), 1, 2000);
        page.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 2000);
        QVERIFY(done[0][0].toBool());
        QVERIFY(done[0][1].toInt() < 10000);
        QVERIFY(page.start(10, 0));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 2, 2000);
        QVERIFY(!done[1][0].toBool());
        QCOMPARE(done[1][2].toULongLong(), 55ULL);
    }
    void poolResults_data()
    {
        QTest::addColumn<int>("threads");
        QTest::newRow("serial") << 1;
        QTest::newRow("parallel") << 3;
    }
    void poolResults()
    {
        QFETCH(int, threads);
        PoolWidget page;
        QSignalSpy done(&page, &PoolWidget::completed);
        QVERIFY(page.start(threads, 6, 30));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 5000);
        QCOMPARE(done[0][0].toInt(), 6);
        QCOMPARE(done[0][1].toInt(), 0);
        QVERIFY(done[0][2].toInt() >= 1 && done[0][2].toInt() <= threads);
        QSet<int> ids;
        for (const auto &result : page.results()) {
            ids.insert(result.id);
            QCOMPARE(result.checksum, PoolWidget::checksum(result.id, 30 * (6 - result.id + 1)));
        }
        QCOMPARE(ids.size(), 6); // 不断言由调度决定的完成次序。
    }
    void poolCancellation()
    {
        PoolWidget page;
        QSignalSpy done(&page, &PoolWidget::completed);
        QVERIFY(page.start(2, 8, 100000));
        page.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 3000);
        QCOMPARE(done[0][0].toInt() + done[0][1].toInt(), 8);
        QVERIFY(done[0][1].toInt() > 0);
    }
    void promiseResultsAndRestart()
    {
        PromiseWidget page;
        QSignalSpy done(&page, &PromiseWidget::completed);
        QVERIFY(page.start(10, 1));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 3000);
        QVERIFY(!done[0][0].toBool());
        QCOMPARE(page.results().size(), 10);
        for (int i = 0; i < 10; ++i)
            QCOMPARE(page.results()[i], quint64((i + 1) * (i + 2) / 2));
        QVERIFY(page.start(3, 0));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 2, 3000);
        QCOMPARE(page.results().last(), quint64(6));
    }
    void promisePauseResumeCancel()
    {
        PromiseWidget page;
        QSignalSpy observed(&page, &PromiseWidget::resultObserved);
        QSignalSpy paused(&page, &PromiseWidget::suspended);
        QSignalSpy done(&page, &PromiseWidget::completed);
        QVERIFY(page.start(1000, 5));
        QTRY_VERIFY_WITH_TIMEOUT(observed.size() > 0, 2000);
        page.suspend();
        QTRY_COMPARE_WITH_TIMEOUT(paused.size(), 1, 2000);
        QVERIFY(page.isSuspended());
        // 给已发出的结果通知一次排空机会，然后确认暂停期间不再产生结果。
        QTest::qWait(30);
        const int count = int(observed.size());
        const int beats = page.heartbeats();
        QTest::qWait(100);
        QCOMPARE(observed.size(), count);
        QVERIFY(page.heartbeats() > beats);
        page.resume();
        QTRY_VERIFY_WITH_TIMEOUT(observed.size() > count, 2000);
        page.suspend();
        QTRY_COMPARE_WITH_TIMEOUT(paused.size(), 2, 2000);
        page.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 2000);
        QVERIFY(done[0][0].toBool());
    }
    void sharedCounter_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("split-load-store") << int(SharedWidget::SplitLoadStore);
        QTest::newRow("mutex") << int(SharedWidget::Mutex);
        QTest::newRow("atomic-rmw") << int(SharedWidget::Atomic);
    }
    void sharedCounter()
    {
        QFETCH(int, mode);
        SharedWidget page;
        QSignalSpy done(&page, &SharedWidget::completed);
        QVERIFY(page.start(mode, 100, 4));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 3000);
        QCOMPARE(done[0][0].toULongLong(), mode == SharedWidget::SplitLoadStore ? 100ULL : 400ULL);
        QCOMPARE(done[0][1].toULongLong(), 400ULL);
        QVERIFY(!done[0][2].toBool());
    }
    void sharedCancelWhileWaiting()
    {
        SharedWidget page;
        QSignalSpy done(&page, &SharedWidget::completed);
        QVERIFY(page.start(SharedWidget::SplitLoadStore, 1000000, 4));
        QTest::qWait(30);
        page.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 3000);
        QVERIFY(done[0][2].toBool());
    }
    void semaphoreLimitAndCancellation()
    {
        SemaphoreWidget page;
        QSignalSpy done(&page, &SemaphoreWidget::completed);
        QVERIFY(page.start(2, 8, 10, 2));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 3000);
        QCOMPARE(done[0][0].toInt(), 8);
        QVERIFY(done[0][2].toInt() >= 1 && done[0][2].toInt() <= 2);
        QCOMPARE(done[0][3].toInt(), 2);
        QVERIFY(page.start(1, 8, 1000, 5));
        QTest::qWait(30); page.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 2, 3000);
        QCOMPARE(done[1][0].toInt() + done[1][1].toInt(), 8);
        QVERIFY(done[1][1].toInt() > 0);
        QCOMPARE(done[1][3].toInt(), 1); // 取消也必须全部归还许可。
    }
    void closeWhileRunning()
    {
        // 同时覆盖提交后立即关闭和任务已经启动后关闭。
        for (int delay : {0, 30}) {
            { WorkerWidget p; QVERIFY(p.start(10000, 5)); QTest::qWait(delay); }
            { PoolWidget p; QVERIFY(p.start(2, 8, 100000)); QTest::qWait(delay); }
            { PromiseWidget p; QVERIFY(p.start(10000, 5)); QTest::qWait(delay); }
            { SharedWidget p; QVERIFY(p.start(0, 1000000, 4)); QTest::qWait(delay); }
            { QueueWidget p; QVERIFY(p.start({600, 20, 2})); QTest::qWait(delay); }
            { SemaphoreWidget p; QVERIFY(p.start(1, 8, 10000, 5)); QTest::qWait(delay); }
        }
        {
            PromiseWidget p;
            QSignalSpy paused(&p, &PromiseWidget::suspended);
            QVERIFY(p.start(10000, 5)); p.suspend();
            QTRY_COMPARE_WITH_TIMEOUT(paused.size(), 1, 2000);
        } // 暂停中的关闭不能挂死。
        QTest::qWait(30); // 分发已经销毁接收方的待处理事件。
    }
};

QTEST_MAIN(ConcurrencyTests)
#include "concurrencytests.moc"
