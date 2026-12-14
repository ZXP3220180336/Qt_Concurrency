#include <QtTest>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QPushButton>
#include <QSet>
#include <QSignalSpy>
#include <QTableView>
#include <QThread>
#include "demos/07_session/callbackbridge.h"
#include "demos/07_session/sessioncontroller.h"
#include "demos/07_session/sessionwidget.h"

using namespace sessiondemo;

namespace {
SessionOptions smallSession()
{
    SessionOptions options;
    options.deviceCount = 2;
    options.scenesPerDevice = 3;
    options.configTypes = 3;
    options.pageSize = 2;
    options.requestDelayMs = 2;
    options.timeoutMs = 100;
    options.callbackIntervalMs = 20;
    return options;
}

// If an assertion returns early, still give asynchronous shutdown its event loop.
// The normal path explicitly asserts closed() and checks the resource ledger.
struct CloseOnExit {
    SessionController &controller;
    ~CloseOnExit()
    {
        controller.shutdown();
        QElapsedTimer deadline;
        deadline.start();
        while (!controller.isClosed() && deadline.elapsed() < 10000) {
            if (controller.phase() == Phase::CleanupPending) controller.retryCleanup();
            QTest::qWait(10);
        }
    }
};

struct ReceivedRecords {
    QMap<QString, ConfigRecord> current;
    QSet<QString> initialKeys;
    int initialRows = 0;
    int liveBatches = 0;
    int largestBatch = 0;
    bool duplicateInitial = false;
    bool revisionRegressed = false;
    bool wrongSession = false;
    bool malformed = false;

    void connectTo(SessionController &controller)
    {
        QObject::connect(&controller, &SessionController::recordsBatch, &controller,
            [this, &controller](quint64 id, quint64 batchId, const ConfigRecords &records, bool initial) {
                wrongSession |= id != controller.sessionId();
                largestBatch = qMax(largestBatch, int(records.size()));
                if (!initial) ++liveBatches;
                for (const auto &record : records) {
                    malformed |= record.deviceId.isEmpty() || record.sceneId.isEmpty()
                        || record.type.isEmpty() || record.revision == 0;
                    if (initial) {
                        duplicateInitial |= initialKeys.contains(record.key());
                        initialKeys.insert(record.key());
                        ++initialRows;
                    }
                    const auto old = current.constFind(record.key());
                    if (old != current.cend() && record.revision < old->revision)
                        revisionRegressed = true;
                    current.insert(record.key(), record);
                }
                controller.acknowledgeBatch(id, batchId);
            });
    }
};

void verifyReleased(const SdkAuditSnapshot &audit)
{
    QCOMPARE(audit.activeServers, 0);
    QCOMPARE(audit.activeDevices, 0);
    QCOMPARE(audit.activeSubscriptions, 0);
    QCOMPARE(audit.callbacksInFlight, 0);
    QCOMPARE(audit.wrongThreadCalls, 0);
}

int firstCall(const QStringList &calls, const QString &prefix)
{
    for (int i = 0; i < calls.size(); ++i)
        if (calls.at(i).startsWith(prefix)) return i;
    return -1;
}

int lastCall(const QStringList &calls, const QString &prefix)
{
    for (int i = int(calls.size()) - 1; i >= 0; --i)
        if (calls.at(i).startsWith(prefix)) return i;
    return -1;
}

enum class CallbackInjection { OldOfflineAfterNewOnline, ConfigurationBurst, ServerBurst };

// Preserve the mock's ownership, handle validation and callback barrier while
// injecting protocol corner cases at the SDK/application callback boundary.
class InjectingSdk final : public ISessionSdk {
public:
    InjectingSdk(std::unique_ptr<ISessionSdk> sdk, CallbackInjection injection)
        : sdk_(std::move(sdk)), injection_(injection) {}

    SdkReply loginServer() override { return sdk_->loginServer(); }
    SdkReply loginDevice(SdkHandle server, const QString &id) override {
        return sdk_->loginDevice(server, id);
    }
    SdkReply query(SdkHandle handle, const QByteArray &request) override {
        return sdk_->query(handle, request);
    }
    SdkReply logoutDevice(SdkHandle handle) override { return sdk_->logoutDevice(handle); }
    SdkReply unsubscribe(SdkHandle handle) override { return sdk_->unsubscribe(handle); }
    SdkReply logoutServer(SdkHandle handle) override { return sdk_->logoutServer(handle); }

    SdkReply subscribe(SdkHandle server, SubscriptionKind kind, SdkCallback callback) override
    {
        const bool selected = injection_ == CallbackInjection::ConfigurationBurst
            ? kind == SubscriptionKind::ConfigurationChanges : kind == SubscriptionKind::ServerStatus;
        if (!selected) return sdk_->subscribe(server, kind, std::move(callback));
        const auto injected = std::make_shared<std::atomic_bool>(false);
        const auto injection = injection_;
        return sdk_->subscribe(server, kind,
            [callback = std::move(callback), injected, injection](const char *data, qsizetype size) {
                if (injected->exchange(true)) {
                    callback(data, size);
                    return;
                }
                if (injection == CallbackInjection::OldOfflineAfterNewOnline) {
                    const auto online = QJsonDocument(QJsonObject{{"kind", "server"},
                        {"revision", 10}, {"online", true}}).toJson(QJsonDocument::Compact);
                    const auto oldOffline = QJsonDocument(QJsonObject{{"kind", "server"},
                        {"revision", 9}, {"online", false}}).toJson(QJsonDocument::Compact);
                    callback(online.constData(), online.size());
                    callback(oldOffline.constData(), oldOffline.size());
                    callback(data, size);
                } else {
                    // Synchronous first subscribe callback: the Worker cannot drain
                    // its inbox until this method and the surrounding SDK call return.
                    for (int i = 0; i < 200; ++i) callback(data, size);
                }
            });
    }
private:
    std::unique_ptr<ISessionSdk> sdk_;
    CallbackInjection injection_;
};

SdkFactory injectingFactory(CallbackInjection injection)
{
    return [injection](const SessionOptions &options, const std::shared_ptr<SdkAudit> &audit) {
        return std::make_unique<InjectingSdk>(makeMockSdk(options, audit), injection);
    };
}
}

class SessionTests : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QThread::currentThread()->setObjectName(QStringLiteral("SessionTestGui"));
#ifdef Q_OS_WIN
        qputenv("QT_QPA_FONTDIR", (qEnvironmentVariable("WINDIR") + "/Fonts").toLocal8Bit());
        const int id = QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") + "/Fonts/msyh.ttc");
        const auto families = QFontDatabase::applicationFontFamilies(id);
        if (!families.isEmpty()) QApplication::setFont(QFont(families.first(), 10));
#endif
    }

    void callbackBridgeOwnsBuffersAndCoalescesNotifications()
    {
        int wakes = 0;
        CallbackBridge bridge([&] { ++wakes; });
        QByteArray transient("first callback");
        bridge.submit(transient.constData(), transient.size());
        transient.fill('x'); // Foreign SDK may recycle its buffer immediately.
        bridge.submit("second", 6);
        QCOMPARE(wakes, 1);
        const auto first = bridge.take(1);
        QCOMPARE(first.messages.size(), 1);
        QCOMPARE(first.messages.first(), QByteArray("first callback"));
        QCOMPARE(wakes, 2); // The remaining message schedules exactly one continuation.
        const auto second = bridge.take();
        QCOMPARE(second.messages.size(), 1);
        QCOMPARE(second.messages.first(), QByteArray("second"));
        QCOMPARE(wakes, 2);
        bridge.submit("third", 5);
        QCOMPARE(wakes, 3);
        const auto received = bridge.statistics().received;
        bridge.close();
        bridge.submit("late", 4);
        QCOMPARE(wakes, 3);
        QCOMPARE(bridge.statistics().received, received);
        QCOMPARE(bridge.statistics().pending, 0);
        QCOMPARE(bridge.statistics().bytes, qsizetype(0));
    }

    void callbackBridgeReportsLossAtCountAndByteLimits()
    {
        CallbackBridge countLimited([] {});
        for (int i = 0; i < CallbackBridge::Capacity + 2; ++i)
            countLimited.submit("x", 1);
        QCOMPARE(countLimited.statistics().pending, CallbackBridge::Capacity);
        QCOMPARE(countLimited.statistics().dropped, quint64(2));
        QVERIFY(countLimited.take().overflowed);
        QVERIFY(!countLimited.take().overflowed);

        CallbackBridge byteLimited([] {});
        const QByteArray frame(CallbackBridge::MaximumMessageBytes, 'x');
        const int fittingMessages = int(CallbackBridge::MaximumBytes / frame.size());
        for (int i = 0; i < fittingMessages + 2; ++i)
            byteLimited.submit(frame.constData(), frame.size());
        QCOMPARE(byteLimited.statistics().pending, fittingMessages);
        QVERIFY(byteLimited.statistics().bytes <= CallbackBridge::MaximumBytes);
        QCOMPARE(byteLimited.statistics().dropped, quint64(2));
        QVERIFY(byteLimited.take().overflowed);
        byteLimited.submit(nullptr, 1);
        const QByteArray oversized(CallbackBridge::MaximumMessageBytes + 1, 'x');
        byteLimited.submit(oversized.constData(), oversized.size());
        QCOMPARE(byteLimited.statistics().dropped, quint64(4));
        QVERIFY(byteLimited.take().overflowed);
    }

    void callbackBridgeDistinguishesRecoverableConfigurationLoss_data()
    {
        QTest::addColumn<int>("discardedKind");
        QTest::addColumn<bool>("lostStatus");
        QTest::newRow("configuration") << int(SubscriptionKind::ConfigurationChanges) << false;
        QTest::newRow("server-status") << int(SubscriptionKind::ServerStatus) << true;
        QTest::newRow("device-scene-status") << int(SubscriptionKind::DeviceSceneStatus) << true;
    }

    void callbackBridgeDistinguishesRecoverableConfigurationLoss()
    {
        QFETCH(int, discardedKind);
        QFETCH(bool, lostStatus);
        CallbackBridge bridge([] {});
        bridge.submit("old", 3, static_cast<SubscriptionKind>(discardedKind));
        for (int i = 0; i < CallbackBridge::Capacity; ++i)
            bridge.submit("new", 3, SubscriptionKind::ConfigurationChanges);
        const auto batch = bridge.take();
        QVERIFY(batch.overflowed);
        QCOMPARE(batch.lostStatus, lostStatus);
        QCOMPARE(bridge.statistics().dropped, quint64(1));
        const auto next = bridge.take();
        QVERIFY(!next.overflowed);
        QVERIFY(!next.lostStatus);
    }

    void oldOfflineCallbackCannotOverrideNewOnlineStatus()
    {
        SessionController controller(nullptr, injectingFactory(CallbackInjection::OldOfflineAfterNewOnline));
        ReceivedRecords records;
        CloseOnExit guard{controller};
        records.connectTo(controller);
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        QSignalSpy states(&controller, &SessionController::statesChanged);
        auto options = smallSession();
        options.callbackIntervalMs = 10000;
        QVERIFY(controller.start(options));
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 1, 10000);
        QCOMPARE(ended.size(), 0);
        bool sawNewOnline = false;
        for (const auto &arguments : states) {
            for (const auto &state : qvariant_cast<StateUpdates>(arguments.at(1))) {
                if (state.key == QStringLiteral("server")) {
                    QVERIFY(state.online);
                    QCOMPARE(state.revision, quint64(10));
                    sawNewOnline = true;
                }
            }
        }
        QVERIFY(sawNewOnline);
        controller.logout();
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 5000);
        QCOMPARE(qvariant_cast<SessionSummary>(ended.first().at(0)).reason, EndReason::LoggedOut);
        verifyReleased(controller.audit()->snapshot());
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void configurationCallbackLossRequiresBaselineRequery()
    {
        SessionController controller(nullptr, injectingFactory(CallbackInjection::ConfigurationBurst));
        ReceivedRecords records;
        CloseOnExit guard{controller};
        records.connectTo(controller);
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        auto options = smallSession();
        options.callbackIntervalMs = 10000;
        const int expected = options.deviceCount * options.scenesPerDevice * options.configTypes;
        QVERIFY(controller.start(options));
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 1, 10000);
        QCOMPARE(ended.size(), 0);
        QCOMPARE(records.initialRows, expected);
        QVERIFY(!records.duplicateInitial);
        QVERIFY(!records.revisionRegressed);
        // The second query pass repairs the lost callback history before Ready.
        QCOMPARE(controller.audit()->snapshot().calls.count(QStringLiteral("query:configuration")),
                 2 * expected);
        controller.logout();
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 5000);
        const auto summary = qvariant_cast<SessionSummary>(ended.first().at(0));
        QCOMPARE(summary.reason, EndReason::LoggedOut);
        QVERIFY(summary.callbackOverflows >= quint64(200 - CallbackBridge::Capacity));
        verifyReleased(controller.audit()->snapshot());
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void statusCallbackLossFailsAndReleasesSession()
    {
        SessionController controller(nullptr, injectingFactory(CallbackInjection::ServerBurst));
        ReceivedRecords records;
        CloseOnExit guard{controller};
        records.connectTo(controller);
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        auto options = smallSession();
        options.callbackIntervalMs = 10000;
        QVERIFY(controller.start(options));
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 10000);
        QCOMPARE(ready.size(), 0);
        const auto summary = qvariant_cast<SessionSummary>(ended.first().at(0));
        QCOMPARE(summary.reason, EndReason::Failed);
        QVERIFY(!summary.error.isEmpty());
        QVERIFY(summary.callbackOverflows >= quint64(200 - CallbackBridge::Capacity));
        verifyReleased(controller.audit()->snapshot());
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void paginatedLoadLiveUpdatesAndOrderedLogout()
    {
        SessionController controller;
        ReceivedRecords records;
        CloseOnExit guard{controller};
        records.connectTo(controller);
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        QSignalSpy progress(&controller, &SessionController::progressChanged);
        QSignalSpy states(&controller, &SessionController::statesChanged);
        const auto options = smallSession();
        QVERIFY(controller.start(options));
        QVERIFY(!controller.start(options));
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 1, 10000);
        QCOMPARE(controller.phase(), Phase::Ready);
        QCOMPARE(records.initialRows, options.deviceCount * options.scenesPerDevice * options.configTypes);
        QCOMPARE(records.initialKeys.size(), records.initialRows);
        QVERIFY(!records.duplicateInitial);
        QVERIFY(!records.malformed);
        QVERIFY(!records.wrongSession);
        QVERIFY(records.largestBatch > 0 && records.largestBatch <= 32);
        QVERIFY(!progress.isEmpty());
        const auto lastProgress = qvariant_cast<SessionProgress>(progress.last().at(0));
        QCOMPARE(lastProgress.percent, 100);
        QCOMPARE(lastProgress.sessionId, controller.sessionId());

        // Establish a new baseline after Ready: subsequent callbacks must remain live.
        const int priorCallbacks = controller.audit()->snapshot().callbacks;
        const int priorBatches = records.liveBatches;
        const auto priorStates = states.size();
        QTRY_VERIFY_WITH_TIMEOUT(controller.audit()->snapshot().callbacks > priorCallbacks, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(records.liveBatches > priorBatches || states.size() > priorStates, 3000);
        QVERIFY(!records.revisionRegressed);
        const auto active = controller.audit()->snapshot();
        QCOMPARE(active.activeServers, 1);
        QCOMPARE(active.activeDevices, options.deviceCount);
        QCOMPARE(active.activeSubscriptions, 3);
        QVERIFY(!active.callerThreads.isEmpty());
        const auto ownerThread = active.callerThreads.first();
        QVERIFY(ownerThread != reinterpret_cast<quintptr>(QThread::currentThreadId()));
        for (const auto thread : active.callerThreads) QCOMPARE(thread, ownerThread);

        controller.logout();
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 10000);
        const auto summary = qvariant_cast<SessionSummary>(ended.first().at(0));
        QCOMPARE(summary.reason, EndReason::LoggedOut);
        QCOMPARE(summary.devicesLoaded, options.deviceCount);
        QCOMPARE(summary.scenesLoaded, options.deviceCount * options.scenesPerDevice);
        QCOMPARE(summary.configurationsLoaded, records.initialRows);
        const auto cleaned = controller.audit()->snapshot();
        verifyReleased(cleaned);
        QVERIFY(firstCall(cleaned.calls, QStringLiteral("logoutDevice")) >= 0);
        QVERIFY(lastCall(cleaned.calls, QStringLiteral("logoutDevice"))
                < firstCall(cleaned.calls, QStringLiteral("unsubscribe")));
        QVERIFY(lastCall(cleaned.calls, QStringLiteral("unsubscribe"))
                < firstCall(cleaned.calls, QStringLiteral("logoutServer")));
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void cancelInFlightLoginReclaimsReturnedHandle_data()
    {
        QTest::addColumn<QString>("operation");
        QTest::newRow("server-login") << QStringLiteral("loginServer");
        QTest::newRow("device-login") << QStringLiteral("loginDevice");
        QTest::newRow("subscribe") << QStringLiteral("subscribe");
    }

    void cancelInFlightLoginReclaimsReturnedHandle()
    {
        QFETCH(QString, operation);
        SessionController controller;
        CloseOnExit guard{controller};
        QSignalSpy ended(&controller, &SessionController::ended);
        QSignalSpy ready(&controller, &SessionController::ready);
        auto options = smallSession();
        options.requestDelayMs = 80;
        options.timeoutMs = 200;
        QVERIFY(controller.start(options));
        QTRY_VERIFY_WITH_TIMEOUT(controller.audit()->snapshot().activeOperation.startsWith(operation), 5000);
        controller.cancel();
        QVERIFY(controller.cancellationRequested());
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 10000);
        QCOMPARE(ready.size(), 0);
        QCOMPARE(qvariant_cast<SessionSummary>(ended.first().at(0)).reason, EndReason::Canceled);
        const auto audit = controller.audit()->snapshot();
        verifyReleased(audit);
        QVERIFY(firstCall(audit.calls, QStringLiteral("logoutServer")) >= 0);
        if (operation == QStringLiteral("loginDevice"))
            QVERIFY(firstCall(audit.calls, QStringLiteral("logoutDevice")) >= 0);
        if (operation == QStringLiteral("subscribe"))
            QVERIFY(firstCall(audit.calls, QStringLiteral("unsubscribe")) >= 0);
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void activeDestructionRetriesCleanupWithoutGuiAcknowledgement()
    {
        auto controller = std::make_unique<SessionController>();
        auto options = smallSession();
        options.fault = Fault::UnsubscribeOnce;
        options.requestDelayMs = 20;
        QVERIFY(controller->start(options));
        const auto audit = controller->audit();
        // Wait for a subscription too, so the destructor actually exercises the
        // failed-unsubscribe retry, rather than merely logging out a server.
        QTRY_VERIFY_WITH_TIMEOUT(audit->snapshot().activeServers == 1
                                && audit->snapshot().activeSubscriptions > 0, 5000);
        QElapsedTimer deletion;
        deletion.start();
        QTest::ignoreMessage(QtWarningMsg,
            "SessionController destroyed before closed(); waiting for SDK cleanup");
        controller.reset(); // No GUI event processing can occur inside this caller.
        QVERIFY(deletion.elapsed() < 5000);
        const auto cleaned = audit->snapshot();
        verifyReleased(cleaned);
        const auto unsubscribeCalls = cleaned.calls.filter(QStringLiteral("unsubscribe:"));
        QVERIFY(unsubscribeCalls.size() >= 2); // Includes the one-shot failure and retry.
        QVERIFY(!cleaned.calls.contains(QStringLiteral("destroyWithLiveResources")));
    }

    void cancelThenRestartUsesNewSession()
    {
        SessionController controller;
        ReceivedRecords records;
        CloseOnExit guard{controller};
        records.connectTo(controller);
        QSignalSpy ended(&controller, &SessionController::ended);
        QSignalSpy ready(&controller, &SessionController::ready);
        auto options = smallSession();
        options.requestDelayMs = 40;
        QVERIFY(controller.start(options));
        const quint64 firstId = controller.sessionId();
        controller.cancel(); // Includes cancellation before the Worker sees begin().
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 5000);
        verifyReleased(controller.audit()->snapshot());
        QVERIFY(controller.start(smallSession()));
        QVERIFY(controller.sessionId() > firstId);
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 1, 10000);
        QCOMPARE(ready.first().at(0).toULongLong(), controller.sessionId());
        QVERIFY(!records.wrongSession);
        controller.logout();
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 2, 5000);
        verifyReleased(controller.audit()->snapshot());
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void retryableQueryTimeoutEventuallyLoads()
    {
        SessionController controller;
        ReceivedRecords records;
        CloseOnExit guard{controller};
        records.connectTo(controller);
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        QSignalSpy notices(&controller, &SessionController::notice);
        auto options = smallSession();
        options.fault = Fault::QueryTimeoutOnce;
        QVERIFY(controller.start(options));
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 1, 10000);
        QCOMPARE(records.initialRows, options.deviceCount * options.scenesPerDevice * options.configTypes);
        QVERIFY(!notices.isEmpty());
        controller.logout();
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 5000);
        QCOMPARE(qvariant_cast<SessionSummary>(ended.first().at(0)).reason, EndReason::LoggedOut);
        verifyReleased(controller.audit()->snapshot());
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void cancelFromRetryNoticeInvalidatesScheduledRetry()
    {
        SessionController controller;
        CloseOnExit guard{controller};
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        bool canceledFromNotice = false;
        qsizetype queriesAtCancel = 0;
        connect(&controller, &SessionController::notice, &controller, [&](const QString &) {
            if (canceledFromNotice) return;
            canceledFromNotice = true;
            queriesAtCancel = controller.audit()->snapshot().calls.count(QStringLiteral("query:devices"));
            controller.cancel();
        });
        auto options = smallSession();
        options.fault = Fault::QueryTimeoutOnce;
        QVERIFY(controller.start(options));
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 10000);
        QVERIFY(canceledFromNotice);
        QCOMPARE(ready.size(), 0);
        QCOMPARE(qvariant_cast<SessionSummary>(ended.first().at(0)).reason, EndReason::Canceled);
        const auto audit = controller.audit()->snapshot();
        QCOMPARE(audit.calls.count(QStringLiteral("query:devices")), queriesAtCancel);
        verifyReleased(audit);
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void configurationFailureRollsBackWholeSession()
    {
        SessionController controller;
        ReceivedRecords records;
        CloseOnExit guard{controller};
        records.connectTo(controller);
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        auto options = smallSession();
        options.fault = Fault::ConfigurationFailure;
        options.failConfigOrdinal = 2;
        QVERIFY(controller.start(options));
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 10000);
        QCOMPARE(ready.size(), 0);
        const auto summary = qvariant_cast<SessionSummary>(ended.first().at(0));
        QCOMPARE(summary.reason, EndReason::Failed);
        QVERIFY(!summary.error.isEmpty());
        verifyReleased(controller.audit()->snapshot());
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void unsubscribeFailureRetainsOwnershipUntilRetry_data()
    {
        QTest::addColumn<bool>("closing");
        QTest::newRow("logout") << false;
        QTest::newRow("close-window") << true;
    }

    void unsubscribeFailureRetainsOwnershipUntilRetry()
    {
        QFETCH(bool, closing);
        SessionController controller;
        ReceivedRecords records;
        CloseOnExit guard{controller};
        records.connectTo(controller);
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        auto options = smallSession();
        options.fault = Fault::UnsubscribeOnce;
        QVERIFY(controller.start(options));
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 1, 10000);
        if (closing) controller.shutdown();
        else controller.logout();
        QTRY_COMPARE_WITH_TIMEOUT(controller.phase(), Phase::CleanupPending, 5000);
        QCOMPARE(ended.size(), 0);
        QVERIFY(!controller.isClosed());
        const auto pending = controller.audit()->snapshot();
        QCOMPARE(pending.activeServers, 1);
        QCOMPARE(pending.activeDevices, 0);
        QVERIFY(pending.activeSubscriptions > 0);
        QVERIFY(!controller.start(smallSession()));
        controller.retryCleanup();
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 5000);
        QCOMPARE(qvariant_cast<SessionSummary>(ended.first().at(0)).reason,
                 closing ? EndReason::Shutdown : EndReason::LoggedOut);
        verifyReleased(controller.audit()->snapshot());
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void emptyHierarchyCompletes_data()
    {
        QTest::addColumn<int>("devices");
        QTest::addColumn<int>("scenes");
        QTest::addColumn<int>("types");
        QTest::newRow("no-devices") << 0 << 4 << 3;
        QTest::newRow("no-scenes") << 2 << 0 << 3;
        QTest::newRow("no-configurations") << 2 << 3 << 0;
    }

    void emptyHierarchyCompletes()
    {
        QFETCH(int, devices);
        QFETCH(int, scenes);
        QFETCH(int, types);
        SessionController controller;
        ReceivedRecords records;
        CloseOnExit guard{controller};
        records.connectTo(controller);
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        auto options = smallSession();
        options.deviceCount = devices;
        options.scenesPerDevice = scenes;
        options.configTypes = types;
        QVERIFY(controller.start(options));
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 1, 5000);
        QCOMPARE(records.initialRows, 0);
        controller.logout();
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 5000);
        const auto summary = qvariant_cast<SessionSummary>(ended.first().at(0));
        QCOMPARE(summary.devicesLoaded, devices);
        QCOMPARE(summary.scenesLoaded, devices * scenes);
        QCOMPARE(summary.configurationsLoaded, 0);
        verifyReleased(controller.audit()->snapshot());
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void cancelWhenFinalBatchArrivesSuppressesReady()
    {
        SessionController controller;
        CloseOnExit guard{controller};
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        int initialRows = 0;
        auto options = smallSession();
        const int expected = options.deviceCount * options.scenesPerDevice * options.configTypes;
        connect(&controller, &SessionController::recordsBatch, &controller,
            [&](quint64 id, quint64 batch, const ConfigRecords &rows, bool initial) {
                if (initial) initialRows += int(rows.size());
                if (initialRows == expected) controller.cancel();
                controller.acknowledgeBatch(id, batch);
            });
        QVERIFY(controller.start(options));
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 10000);
        QCOMPARE(initialRows, expected);
        QCOMPARE(ready.size(), 0);
        QCOMPARE(qvariant_cast<SessionSummary>(ended.first().at(0)).reason, EndReason::Canceled);
        verifyReleased(controller.audit()->snapshot());
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void cancelOnReadyPhaseSuppressesAlreadyQueuedSuccess()
    {
        SessionController controller;
        ReceivedRecords records;
        CloseOnExit guard{controller};
        records.connectTo(controller);
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        bool canceledFromReadyPhase = false;
        connect(&controller, &SessionController::phaseChanged, &controller, [&](Phase phase) {
            if (phase == Phase::Ready && !canceledFromReadyPhase) {
                canceledFromReadyPhase = true;
                controller.cancel();
            }
        });
        QVERIFY(controller.start(smallSession()));
        QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 10000);
        QVERIFY(canceledFromReadyPhase);
        QCOMPARE(ready.size(), 0);
        QCOMPARE(qvariant_cast<SessionSummary>(ended.first().at(0)).reason, EndReason::Canceled);
        verifyReleased(controller.audit()->snapshot());
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
    }

    void shutdownWhileWaitingForBatchAcknowledgement()
    {
        SessionController controller;
        CloseOnExit guard{controller};
        QSignalSpy batches(&controller, &SessionController::recordsBatch);
        QSignalSpy ready(&controller, &SessionController::ready);
        QSignalSpy ended(&controller, &SessionController::ended);
        // Deliberately leave the first batch unacknowledged, as when a view is closing.
        QVERIFY(controller.start(smallSession()));
        QTRY_VERIFY_WITH_TIMEOUT(!batches.isEmpty(), 10000);
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(controller.isClosed(), 5000);
        QCOMPARE(ended.size(), 1);
        QCOMPARE(ready.size(), 0);
        verifyReleased(controller.audit()->snapshot());
    }

    void guiRemainsResponsiveThroughLoadCancelAndClose();
};

void SessionTests::guiRemainsResponsiveThroughLoadCancelAndClose()
{
    SessionWidget page;
    auto *controller = page.controller();
    CloseOnExit guard{*controller};
    QSignalSpy ended(controller, &SessionController::ended);
    QSignalSpy ready(controller, &SessionController::ready);
    QSignalSpy batches(controller, &SessionController::recordsBatch);
    page.resize(1200, 860);
    page.show();
    auto options = smallSession();
    options.deviceCount = 3;
    options.scenesPerDevice = 4;
    options.requestDelayMs = 20;
    const auto firstHeartbeat = page.heartbeats();
    QVERIFY(controller->start(options));
    QTRY_COMPARE_WITH_TIMEOUT(controller->phase(), Phase::ConfigurationLoad, 10000);
    QVERIFY(page.heartbeats() > firstHeartbeat);
    auto *cancelButton = page.findChild<QPushButton *>(QStringLiteral("sessionCancel"));
    QVERIFY(cancelButton);
    QVERIFY(cancelButton->isEnabled());
    QTest::mouseClick(cancelButton, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 1, 5000);
    QCOMPARE(qvariant_cast<SessionSummary>(ended.first().at(0)).reason, EndReason::Canceled);
    verifyReleased(controller->audit()->snapshot());

    QVERIFY(controller->start(options));
    QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 1, 10000);
    auto *table = page.findChild<QTableView *>(QStringLiteral("sessionTable"));
    QVERIFY(table);
    QVERIFY(table->model());
    QCOMPARE(table->model()->rowCount(), options.deviceCount * options.scenesPerDevice * options.configTypes);
    QVERIFY(!batches.isEmpty());
    for (const auto &batch : batches) {
        const auto rows = qvariant_cast<ConfigRecords>(batch.at(2));
        QVERIFY(!rows.isEmpty() && rows.size() <= 32);
    }
    QVERIFY(page.grab().save(QStringLiteral("session-running.png")));
    const auto beforeClose = page.heartbeats();
    QElapsedTimer closeDuration;
    closeDuration.start();
    page.close(); // The initial event is ignored while asynchronous SDK cleanup runs.
    QVERIFY(closeDuration.elapsed() < 100);
    QTRY_VERIFY_WITH_TIMEOUT(controller->isClosed(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!page.isVisible(), 2000);
    QVERIFY(page.heartbeats() > beforeClose);
    QCOMPARE(ended.size(), 2);
    verifyReleased(controller->audit()->snapshot());
}

QTEST_MAIN(SessionTests)
#include "sessiontests.moc"
