#include <QtTest>
#include <QFontDatabase>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTimer>
#include <atomic>
#include "demos/05_queue/queuewidget.h"

namespace {
bool submit(DeviceConsumer &consumer, qint64 sequence)
{
    const auto frame = SimulatedDeviceSource::makeFrame(sequence);
    return consumer.submitRaw(frame.constData(), frame.size());
}
void verifyStopped(const DevicePipelineSnapshot &s)
{
    QVERIFY(s.stopRequested);
    QVERIFY(s.cleanedByConsumer);
    QVERIFY(!s.inFlight);
    QCOMPARE(s.rawSize, 0);
    QCOMPARE(s.resultSize, 0);
    // 在途数据计入单独的取消丢弃；解析成功包括之后被结果队列淘汰的数据。
    QCOMPARE(s.received, s.rawDropped + s.rawDiscarded + s.parsed + s.invalid + s.inFlightDiscarded);
    QCOMPARE(s.parsed, s.resultDropped + s.resultDiscarded + s.taken);
}
}

class QueueTests : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QThread::currentThread()->setObjectName(QStringLiteral("Main"));
#ifdef Q_OS_WIN
        qputenv("QT_QPA_FONTDIR", (qEnvironmentVariable("WINDIR") + "/Fonts").toLocal8Bit());
        const int id = QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") + "/Fonts/msyh.ttc");
        const auto families = QFontDatabase::applicationFontFamilies(id);
        if (!families.isEmpty()) QApplication::setFont(QFont(families.first(), 10));
#endif
    }
    void rawCapacityDropsOldest()
    {
        DeviceConsumer consumer;
        // 在线程启动前灌入 400 条，稳定检查淘汰策略而不依赖调度速度。
        for (int i = 1; i <= 400; ++i) QVERIFY(submit(consumer, i));
        QCOMPARE(consumer.snapshot().rawSize, 300);
        QCOMPARE(consumer.snapshot().rawPeak, 300);
        QCOMPARE(consumer.snapshot().rawDropped, quint64(100));
        consumer.start();
        QTRY_COMPARE_WITH_TIMEOUT(consumer.snapshot().parsed, quint64(300), 3000);
        QCOMPARE(consumer.snapshot().resultSize, 300);
        QList<DeviceResult> all;
        while (consumer.snapshot().resultSize) {
            const auto batch = consumer.takeResults();
            QVERIFY(batch.size() > 0 && batch.size() <= 20);
            all.append(batch);
        }
        QCOMPARE(all.size(), 300);
        for (int i = 0; i < all.size(); ++i) QCOMPARE(all[i].sequence, qint64(i + 101));
        QVERIFY(consumer.takeResults().isEmpty());
        consumer.requestStop(); QVERIFY(consumer.wait(2000));
        verifyStopped(consumer.snapshot());
    }
    void resultCapacityDropsOldest()
    {
        DeviceConsumer consumer;
        consumer.start();
        for (int i = 1; i <= 200; ++i) QVERIFY(submit(consumer, i));
        QTRY_COMPARE_WITH_TIMEOUT(consumer.snapshot().parsed, quint64(200), 3000);
        for (int i = 201; i <= 400; ++i) QVERIFY(submit(consumer, i));
        QTRY_COMPARE_WITH_TIMEOUT(consumer.snapshot().parsed, quint64(400), 3000);
        const auto s = consumer.snapshot();
        QCOMPARE(s.rawDropped, quint64(0));
        QCOMPARE(s.resultSize, 300);
        QCOMPARE(s.resultPeak, 300);
        QCOMPARE(s.resultDropped, quint64(100));
        const auto batch = consumer.takeResults();
        QCOMPARE(batch.size(), 20);
        QCOMPARE(batch.first().sequence, qint64(101));
        QCOMPARE(batch.last().sequence, qint64(120));
        consumer.requestStop(); QVERIFY(consumer.wait(2000));
        QCOMPARE(consumer.snapshot().resultDiscarded, quint64(280));
        verifyStopped(consumer.snapshot());
    }
    void callbackBufferIsOwnedAndJsonValidated()
    {
        DeviceConsumer consumer;
        auto frame = SimulatedDeviceSource::makeFrame(7);
        QVERIFY(consumer.submitRaw(frame.constData(), frame.size()));
        frame.fill('x'); // 模拟 SDK 立即覆盖/复用回调缓冲区。
        QVERIFY(consumer.submitRaw("not-json", 8));
        QVERIFY(consumer.submitRaw("{}", 2));
        QVERIFY(!consumer.submitRaw(nullptr, 1));
        const QByteArray oversized(DeviceConsumer::MaximumFrameBytes + 1, 'x');
        QVERIFY(!consumer.submitRaw(oversized.constData(), oversized.size()));
        consumer.start();
        QTRY_COMPARE_WITH_TIMEOUT(consumer.snapshot().invalid, quint64(2), 3000);
        QCOMPARE(consumer.snapshot().rejected, quint64(2));
        const auto batch = consumer.takeResults();
        QCOMPARE(batch.size(), 1);
        QCOMPARE(batch[0].sequence, qint64(7));
        QCOMPARE(batch[0].deviceId, QStringLiteral("device-4"));
        QCOMPARE(batch[0].temperature, 20.7);
        QCOMPARE(batch[0].pressure, 90.7);
        QVERIFY(batch[0].alarm);
        consumer.requestStop(); QVERIFY(consumer.wait(2000));
        QVERIFY(!submit(consumer, 8));
        verifyStopped(consumer.snapshot());
    }
    void stopWakesEmptyConsumer()
    {
        DeviceConsumer consumer;
        consumer.start();
        QTRY_VERIFY_WITH_TIMEOUT(consumer.snapshot().emptyWaits > 0, 2000);
        consumer.requestStop(); QVERIFY(consumer.wait(2000));
        verifyStopped(consumer.snapshot());
    }
    void stopBeforeStartDiscardsBacklog()
    {
        DeviceConsumer consumer;
        for (int i = 1; i <= 300; ++i) QVERIFY(submit(consumer, i));
        consumer.requestStop();
        QCOMPARE(consumer.snapshot().rawSize, 300); // requestStop 本身不抢先清理。
        consumer.start(); QVERIFY(consumer.wait(2000));
        QCOMPARE(consumer.snapshot().parsed, quint64(0));
        QCOMPARE(consumer.snapshot().rawDiscarded, quint64(300));
        verifyStopped(consumer.snapshot());
    }
    void stopDuringProcessingDoesNotDrain()
    {
        DeviceConsumer consumer(1000);
        QVERIFY(submit(consumer, 1));
        consumer.start();
        QTRY_VERIFY_WITH_TIMEOUT(consumer.snapshot().inFlight, 2000);
        for (int i = 2; i <= 301; ++i) QVERIFY(submit(consumer, i));
        consumer.requestStop(); QVERIFY(consumer.wait(2000));
        QCOMPARE(consumer.snapshot().parsed, quint64(0));
        QCOMPARE(consumer.snapshot().inFlightDiscarded, quint64(1));
        QCOMPARE(consumer.snapshot().rawDiscarded, quint64(300));
        verifyStopped(consumer.snapshot());
    }
    void unregisterWaitsForInflightCallback()
    {
        QSemaphore entered, release;
        std::atomic_bool returned{false}, background{false};
        SimulatedDeviceSource source;
        QThread *const mainThread = QThread::currentThread();
        // 即便断言提前返回，也先放行回调再注销，避免测试清理自己挂死。
        const auto cleanup = qScopeGuard([&] { release.release(); source.unregisterCallback(); });
        QVERIFY(source.registerCallback([&](const char *, qsizetype) {
            background.store(QThread::currentThread() != mainThread);
            entered.release();
            release.acquire();
            returned.store(true);
        }, 1, 1000));
        QVERIFY(entered.tryAcquire(1, 2000));
        QVERIFY(!returned.load());
        auto releaser = std::unique_ptr<QThread>(QThread::create([&] {
            QThread::msleep(30); release.release();
        }));
        releaser->start();
        source.unregisterCallback();
        releaser->wait();
        QVERIFY(returned.load()); QVERIFY(background.load()); QVERIFY(!source.isRunning());
        QVERIFY(!entered.tryAcquire()); // 没有第二个回调启动。
    }
    void continuousCallbackAndReregister()
    {
        std::atomic_int calls{0};
        SimulatedDeviceSource source;
        QVERIFY(source.registerCallback([&](const char *, qsizetype) { ++calls; }, 5, 5));
        QVERIFY(!source.registerCallback([](const char *, qsizetype) {}));
        QTRY_VERIFY_WITH_TIMEOUT(calls.load() >= 50, 2000);
        source.unregisterCallback();
        const int stoppedAt = calls.load();
        QTest::qWait(30); QCOMPARE(calls.load(), stoppedAt);
        QVERIFY(source.registerCallback([&](const char *, qsizetype) { ++calls; }, 1, 5));
        QTRY_VERIFY_WITH_TIMEOUT(calls.load() > stoppedAt, 2000);
        source.unregisterCallback();
    }
    void emptyPollKeepsTimerWithoutRefreshing()
    {
        QueueWidget page;
        QSignalSpy batches(&page, &QueueWidget::batchDisplayed);
        QVERIFY(page.start({1, 1000, 0}));
        QTRY_COMPARE_WITH_TIMEOUT(batches.size(), 1, 2000);
        const auto attempts = page.pollAttempts();
        const auto rows = page.displayedSequences();
        auto *table = page.findChild<QTableWidget *>(QStringLiteral("deviceResults"));
        auto *timer = page.findChild<QTimer *>(QStringLiteral("deviceResultPoll"));
        QVERIFY(table); QVERIFY(timer); QCOMPARE(timer->interval(), 20);
        QSignalSpy changes(table, &QTableWidget::itemChanged);
        QTest::qWait(120);
        QVERIFY(page.pollAttempts() > attempts);
        QVERIFY(page.polling());
        QCOMPARE(batches.size(), 1); QCOMPARE(changes.size(), 0);
        QCOMPARE(page.displayedSequences(), rows);
        page.cancel(); verifyStopped(page.snapshot());
        QVERIFY(!page.polling());
        const auto stoppedAt = page.pollAttempts();
        QTest::qWait(50); QCOMPARE(page.pollAttempts(), stoppedAt);
    }
    void guiBatchesAndShutdown_data()
    {
        QTest::addColumn<int>("parseDelay");
        QTest::newRow("raw-overload") << 2;
        QTest::newRow("fast-parser") << 0;
    }
    void guiBatchesAndShutdown()
    {
        QFETCH(int, parseDelay);
        QueueWidget page;
        QSignalSpy batches(&page, &QueueWidget::batchDisplayed);
        QSignalSpy stopped(&page, &QueueWidget::completed);
        QVERIFY(page.start({600, 20, parseDelay}));
        QVERIFY(!page.start());
        QTRY_VERIFY_WITH_TIMEOUT(page.displayedCount() >= 40, 4000);
        for (const auto &args : batches) QVERIFY(args[0].toInt() > 0 && args[0].toInt() <= 20);
        const auto ids = page.displayedSequences();
        QVERIFY(ids.size() <= 300);
        for (int i = 1; i < ids.size(); ++i) QVERIFY(ids[i] > ids[i - 1]);
        QTRY_VERIFY_WITH_TIMEOUT(page.heartbeats() > 0, 2000);
        page.resize(1120, 700);
        QVERIFY(page.grab().save(QStringLiteral("queue-%1.png").arg(parseDelay ? "raw-overload" : "fast-parser")));
        page.cancel(); QCOMPARE(stopped.size(), 1);
        const auto s = page.snapshot();
        verifyStopped(s);
        QVERIFY(s.rawPeak <= 300 && s.resultPeak <= 300);
        QCOMPARE(s.taken, page.displayedCount());
        QVERIFY(!page.polling());
        page.cancel(); QCOMPARE(stopped.size(), 1); // 重复取消无副作用。
        QVERIFY(page.start({1, 20, 0}));
        QTRY_VERIFY_WITH_TIMEOUT(page.displayedCount() > 0, 2000);
        QCOMPARE(page.displayedSequences().first(), qint64(1));
        page.cancel(); verifyStopped(page.snapshot());
    }
    void closeImmediatelyAndWhileBusy()
    {
        for (int delay : {0, 30}) {
            QueueWidget page;
            QVERIFY(page.start({600, 20, 1000}));
            QTest::qWait(delay);
        }
        QTest::qWait(30);
    }
};
QTEST_MAIN(QueueTests)
#include "queuetests.moc"
