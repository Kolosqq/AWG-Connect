#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QUuid>

#include "core/utils/appSelection.h"
#include "core/utils/routeModes.h"
#include "daemon/daemon.h"
#include "daemon/interfaceconfig.h"
#include "mozilla/localsocketcontroller.h"

#ifdef Q_OS_WIN
    #include <QScopeGuard>
    #include <QThread>

    #include "platforms/windows/codexPackageFolders.h"
    #include "vpnConnection.h"
#endif

class ConfigOnlyDaemon : public Daemon
{
public:
    ConfigOnlyDaemon() : Daemon(nullptr)
    {
    }

    bool canReuseInterface(const InterfaceConfig &current, const InterfaceConfig &next)
    {
        m_connections.insert(current.m_hopType, ConnectionState(current));
        return supportServerSwitching(next);
    }

protected:
    WireguardUtils *wgutils() const override
    {
        return nullptr;
    }
};

class TestPositiveSplitTunnel : public QObject
{
    Q_OBJECT

private:
    static InterfaceConfig configuration()
    {
        InterfaceConfig config;
        config.m_hopType = InterfaceConfig::SingleHop;
        config.m_killSwitchEnabled = false;
        config.m_privateKey = QStringLiteral("");
        config.m_serverPublicKey = QStringLiteral("");
        config.m_deviceIpv4Address = QStringLiteral("10.233.0.2");
        config.m_serverIpv4AddrIn = QStringLiteral("192.0.2.1");
        config.m_serverIpv4Gateway = config.m_serverIpv4AddrIn;
        config.m_primaryDnsServer = QStringLiteral("192.0.2.53");
        config.m_allowedIPAddressRanges.append(IPAddress(QStringLiteral("0.0.0.0/0")));
        return config;
    }

private slots:
    void distinguishesManualDisconnect()
    {
        QLocalServer server;
        const auto name = "amnezia-disconnect-test-" + QUuid::createUuid().toString(QUuid::Id128);
        QVERIFY(server.listen(name));
        LocalSocketController controller;
        controller.m_daemonState = LocalSocketController::eInitializing;
        controller.m_socket->connectToServer(name);
        QTRY_VERIFY(server.hasPendingConnections());
        QScopedPointer<QLocalSocket> peer(server.nextPendingConnection());
        QTRY_VERIFY(peer->canReadLine());
        peer->readLine();
        controller.m_daemonState = LocalSocketController::eReady;
        controller.deactivate();
        QTRY_VERIFY(peer->canReadLine());
        const auto automatic = QJsonDocument::fromJson(peer->readLine()).object();
        QCOMPARE(automatic.value("type").toString(), QString("deactivate"));
        QVERIFY(!automatic.value("manual").toBool());
        controller.deactivateManually();
        QTRY_VERIFY(peer->canReadLine());
        const auto manual = QJsonDocument::fromJson(peer->readLine()).object();
        QCOMPARE(manual.value("type").toString(), QString("deactivate"));
        QVERIFY(manual.value("manual").toBool());
    }

#ifdef Q_OS_WIN
    void packageRefreshTimerRunsOnConnectionThread()
    {
        QThread worker;
        auto *connection = new VpnConnection(nullptr, nullptr);
        auto *timer = &connection->m_packageRefreshTimer;
        timer->setSingleShot(true);
        bool timedOut = false;
        QObject observer;
        connect(timer, &QTimer::timeout, &observer, [&timedOut] { timedOut = true; }, Qt::QueuedConnection);
        connect(&worker, &QThread::finished, connection, &QObject::deleteLater);
        connection->moveToThread(&worker);
        worker.start();
        const auto cleanup = qScopeGuard([&worker] {
            worker.quit();
            worker.wait();
        });

        QCOMPARE(timer->thread(), &worker);
        QVERIFY(QMetaObject::invokeMethod(connection, [timer] { timer->start(1); }, Qt::QueuedConnection));
        QTRY_VERIFY(timedOut);
    }

    void followsSelectedCodexPackagesAcrossUpdates()
    {
        const QString root = "Q:/Program Files/WindowsApps/";
        const QString oldMain = root + "OpenAI.Codex_1.2.3.4_x64__2p2nqsd0c76g0/";
        const QString main = root + "OpenAI.Codex_1.2.3.5_x64__2p2nqsd0c76g0/";
        const QString oldRuntime = root + "OpenAI.CodexPrimaryRuntime.v1-2-3-4_1.2.3.4_x64__3k8sg7r9htsxt/";
        const QString runtime = root + "OpenAI.CodexPrimaryRuntime.v1-2-3-5_1.2.3.5_x64__3k8sg7r9htsxt/";
        const auto entry = [](const QString &path) { return amnezia::InstalledAppInfo { "selected", { }, path }; };
        int lookups = 0;
        const auto lookup = [&] {
            ++lookups;
            return QStringList { main, runtime, root + "OpenAI.Codex_1.2.3.5_x64__aaaaaaaaaaaaa/",
                                 root + "OpenAI.Codex_1.2.3.5_arm64__2p2nqsd0c76g0/" };
        };
        const auto apps =
                codexPackageFolders::currentSelection({ entry(oldMain), entry(main), entry(oldRuntime) }, lookup);
        QCOMPARE(lookups, 1);
        QCOMPARE(apps.size(), 2);
        QCOMPARE(apps[0].appPath, main);
        QCOMPARE(apps[1].appPath, runtime);
        QCOMPARE(codexPackageFolders::currentSelection({ entry(oldMain) }, lookup).size(), 1);
        QCOMPARE(codexPackageFolders::currentSelection({ entry(oldRuntime) }, [] { return QStringList { }; })[0].appPath,
                 oldRuntime);
        const QVector<amnezia::InstalledAppInfo> ordinary { entry("Q:/Other/"), entry(oldMain + "app/ChatGPT.exe") };
        lookups = 0;
        QCOMPARE(codexPackageFolders::currentSelection(ordinary, lookup), ordinary);
        QCOMPARE(lookups, 0);
    }

    void resolvesWindowsApplicationsByPackageFamily()
    {
        const QString family = "Example.App_123456789abcd";
        const QString oldFolder = "C:/Program Files/WindowsApps/Example.App_1.0.0.0_x64__123456789abcd/";
        const QString newFolder = "D:/WindowsApps/Example.App_2.0.0.0_x64__123456789abcd/";
        const QString differentPublisher = "D:/WindowsApps/Example.App_2.0.0.0_x64__aaaaaaaaaaaaa/";
        const QStringList saved { family.toLower() };

        QCOMPARE(windowsAppPackages::folders(saved, { { family, "Example", oldFolder } }), QStringList { oldFolder });
        const QList<windowsAppPackages::Package> afterUpdate { { family, "Example", newFolder },
                                                               { family, "Example", newFolder },
                                                               { "Example.App_aaaaaaaaaaaaa",
                                                                 "Example",
                                                                 differentPublisher } };
        QCOMPARE(windowsAppPackages::folders(saved, afterUpdate), QStringList { newFolder });
        QVERIFY(windowsAppPackages::folders(saved, { }, false).isEmpty());
    }

    void tracksOnlySelectedWindowsPackagesAndEnabledPreset()
    {
        const QString root = "C:/Program Files/WindowsApps/";
        const QString codex = root + "OpenAI.Codex_26.1123.12889.0_x64__2p2nqsd0c76g0/";
        const QString runtime = root + "OpenAI.CodexPrimaryRuntime.v26-1201-1055-0_26.1201.1055.0_x64__3k8sg7r9htsxt/";
        const QString selected = root + "Example.Reader_2.0.0.0_x64__123456789abcd/";
        const QString other = root + "Example.Player_2.0.0.0_x64__123456789abcd/";
        const QString wrongPublisher = root + "OpenAI.Codex_26.1123.12889.0_x64__aaaaaaaaaaaaa/";
        const QList<windowsAppPackages::Package> inventory {
            { "OpenAI.Codex_2p2nqsd0c76g0", "ChatGPT", codex },
            { "OpenAI.CodexPrimaryRuntime.v26-1201-1055-0_3k8sg7r9htsxt", "Runtime", runtime },
            { "Example.Reader_123456789abcd", "Reader", selected },
            { "Example.Player_123456789abcd", "Player", other },
            { "OpenAI.Codex_aaaaaaaaaaaaa", "Other publisher", wrongPublisher },
        };
        const QStringList families { "example.reader_123456789abcd" };
        QCOMPARE(windowsAppPackages::folders(families, inventory, false), QStringList { selected });
        QCOMPARE(windowsAppPackages::folders(families, inventory, true), (QStringList { selected, codex, runtime }));
        QCOMPARE(windowsAppPackages::folders({ }, inventory, true), (QStringList { codex, runtime }));
        QVERIFY(windowsAppPackages::folders({ }, inventory, false).isEmpty());
    }
#endif

    void resolvesFoldersRecursivelyAndRefreshes()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QDir root(directory.path());
        QVERIFY(root.mkpath("selected/nested"));
        QVERIFY(root.mkpath("sibling"));
        const QString first = root.filePath("selected/first.exe");
        const QString nested = root.filePath("selected/nested/second.EXE");
        for (const auto &path :
             { first, nested, root.filePath("selected/readme.txt"), root.filePath("sibling/other.exe") }) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        const QString folder = root.filePath("selected/");
        auto result = appSelection::resolve({ folder, nested });
        QVERIFY(result.error.isEmpty());
        QCOMPARE(result.executables, (QStringList { first, nested }));
        QCOMPARE(result.directories.size(), 1);
        const QString added = root.filePath("selected/new.exe");
        QFile file(added);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        result = appSelection::resolve({ folder });
        QVERIFY(result.error.isEmpty());
        QVERIFY(result.executables.contains(added));
        QVERIFY(QFile::remove(first));
        result = appSelection::resolve({ folder });
        QVERIFY(result.error.isEmpty());
        QVERIFY(!result.executables.contains(first));
        const QString missingFolder = root.filePath("missing/");
        result = appSelection::resolve({ QUrl::fromLocalFile(nested).toString(), first, missingFolder });
        QVERIFY(result.error.isEmpty());
        QCOMPARE(result.executables, QStringList { nested });
        QCOMPARE(result.directories, QStringList { missingFolder });
        QVERIFY(root.mkpath("missing"));
        QFile restored(root.filePath("missing/restored.exe"));
        QVERIFY(restored.open(QIODevice::WriteOnly));
        restored.close();
        result = appSelection::resolve({ missingFolder });
        QCOMPARE(result.executables, QStringList { restored.fileName() });
        QVERIFY(root.mkdir("empty"));
        result = appSelection::resolve({ root.filePath("empty/") });
        QVERIFY(result.error.isEmpty());
        QVERIFY(result.executables.isEmpty());
        QCOMPARE(result.directories.size(), 1);
    }

    void negotiatesServiceSupport_data()
    {
        QTest::addColumn<int>("version");
        QTest::addColumn<bool>("folder");
        QTest::newRow("original-service") << 0 << false;
        QTest::newRow("release-1.0-service") << 1 << false;
        QTest::newRow("folder-only-beta-service") << 2 << false;
        QTest::newRow("matching-service") << 3 << false;
        QTest::newRow("folder-original-service") << 0 << true;
        QTest::newRow("folder-release-1.0-service") << 1 << true;
        QTest::newRow("folder-matching-service") << 3 << true;
    }

    void negotiatesServiceSupport()
    {
#ifndef Q_OS_WIN
        QSKIP("Windows-only mode");
#else
        QFETCH(int, version);
        QFETCH(bool, folder);
        const bool supported = version >= 3;
        QLocalServer server;
        const auto name = "amnezia-positive-test-" + QUuid::createUuid().toString(QUuid::Id128);
        QVERIFY(server.listen(name));
        LocalSocketController controller;
        QSignalSpy failed(&controller, &ControllerImpl::positiveSplitTunnelUnsupported);
        controller.m_daemonState = LocalSocketController::eInitializing;
        controller.m_socket->connectToServer(name);
        QTRY_VERIFY(server.hasPendingConnections());
        QScopedPointer<QLocalSocket> peer(server.nextPendingConnection());
        QTRY_VERIFY(peer->canReadLine());
        QCOMPARE(QJsonDocument::fromJson(peer->readLine()).object().value("type").toString(), QString("status"));

        QJsonObject raw;
        raw.insert("appSplitTunnelType", int(amnezia::AppsRouteMode::VpnOnlyForwardApps));
        const QJsonArray apps { folder ? "example/" : "example.exe" };
        raw.insert("splitTunnelApps", apps);
        raw.insert("appPackageRefreshId", "package-refresh-test");
        controller.activate(raw);
        QVERIFY(!controller.m_pendingPositiveActivation.isEmpty());
        QJsonObject status { { "type", "status" }, { "connected", false } };
        if (version > 0) {
            status.insert("positiveSplitTunnelSupported", true);
            status.insert("appSelectionVersion", version);
        }
        peer->write(QJsonDocument(status).toJson(QJsonDocument::Compact) + '\n');
        peer->flush();
        if (supported) {
            QTRY_VERIFY(peer->canReadLine());
            const auto activation = QJsonDocument::fromJson(peer->readLine()).object();
            QCOMPARE(activation.value("type").toString(), QString("activate"));
            QVERIFY(activation.value("positiveSplitTunnel").toBool());
            QCOMPARE(activation.value("vpnDisabledApps").toArray(), apps);
            QCOMPARE(activation.value("appPackageRefreshId").toString(), QString("package-refresh-test"));
            QCOMPARE(failed.count(), 0);
        } else {
            QTRY_COMPARE(failed.count(), 1);
            QCOMPARE(peer->bytesAvailable(), qint64(0));
        }
        QVERIFY(controller.m_pendingPositiveActivation.isEmpty());
#endif
    }

    void recreatesInterfaceForPositiveReconnect()
    {
        ConfigOnlyDaemon daemon;
        auto config = configuration();
        QVERIFY(daemon.canReuseInterface(config, config));
        config.m_positiveSplitTunnel = true;
        QVERIFY(!daemon.canReuseInterface(config, config));
        auto negative = config;
        negative.m_positiveSplitTunnel = false;
        QVERIFY(!daemon.canReuseInterface(config, negative));
    }

    void legacyIpcRemainsExclusionMode()
    {
        auto json = configuration().toJson();
        json.remove("positiveSplitTunnel");
        json.insert("vpnDisabledApps", QJsonArray { QStringLiteral("example.exe") });
        InterfaceConfig parsed;
        QVERIFY(Daemon::parseConfig(json, parsed));
        QVERIFY(!parsed.m_positiveSplitTunnel);
        QCOMPARE(parsed.m_vpnDisabledApps, QStringList { QStringLiteral("example.exe") });
    }

    void modeRoundTripWithEmptyList()
    {
        auto config = configuration();
        config.m_positiveSplitTunnel = true;
        InterfaceConfig parsed;
#ifdef Q_OS_WIN
        config.m_appPackageRefreshId = "package-refresh-test";
        QVERIFY(Daemon::parseConfig(config.toJson(), parsed));
        QVERIFY(parsed.m_positiveSplitTunnel);
        QCOMPARE(parsed.m_appPackageRefreshId, config.m_appPackageRefreshId);
        QVERIFY(parsed.m_vpnDisabledApps.isEmpty());
#else
        QVERIFY(!Daemon::parseConfig(config.toJson(), parsed));
#endif
    }

    void rejectsMalformedMode_data()
    {
        QTest::addColumn<QJsonValue>("value");
        QTest::newRow("string") << QJsonValue("true");
        QTest::newRow("integer") << QJsonValue(1);
        QTest::newRow("null") << QJsonValue(QJsonValue::Null);
        QTest::newRow("array") << QJsonValue(QJsonArray { });
    }

    void rejectsMalformedMode()
    {
        QFETCH(QJsonValue, value);
        auto json = configuration().toJson();
        json.insert("positiveSplitTunnel", value);
        InterfaceConfig parsed;
        QVERIFY(!Daemon::parseConfig(json, parsed));
    }

    void keepsSystemDnsInPositiveMode()
    {
        auto config = configuration();
        const QMap<QString, QString> options { { "Table", "off" } };
        QVERIFY(config.toWgConf(options).contains("DNS = 192.0.2.53"));
        config.m_positiveSplitTunnel = true;
        const QString wg = config.toWgConf(options);
        QVERIFY(!wg.isEmpty());
        QVERIFY(!wg.contains("DNS ="));
        QVERIFY(wg.contains("Table = off"));
        QVERIFY(wg.contains("AllowedIPs = 0.0.0.0/0"));
    }
};

QTEST_GUILESS_MAIN(TestPositiveSplitTunnel)
#include "testPositiveSplitTunnel.moc"
