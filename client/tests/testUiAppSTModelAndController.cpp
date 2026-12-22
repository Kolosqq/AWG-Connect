#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <algorithm>

#include "core/models/serverDescription.h"
#include "core/protocols/qmlRegisterProtocols.h"
#include "secureQSettings.h"
#include "ui/utils/mtProxyPublicHostInput.h"
#include "ui/models/containerProps.h"
#include "ui/models/installedAppsModel.h"
#include "ui/utils/pageEnum.h"
#include "utils/testCoreController.h"
#include "vpnConnection.h"

using namespace amnezia;

class TestUiAppSTModelAndController : public QObject
{
    Q_OBJECT

private:
    TestCoreController *m_coreController;
    SecureQSettings *m_settings;

private slots:
    void testPageLoads()
    {
        QQuickStyle::setStyle("Basic");
        PageLoader::declareQmlPageEnum();
        declareQmlProtocolEnum();
        qmlRegisterType<PublicHostInputValidator>("MtProxyConfig", 1, 0, "PublicHostInputValidator");
        qmlRegisterType<InstalledAppsModel>("InstalledAppsModel", 1, 0, "InstalledAppsModel");
        ContainerProps containerProps;
        qmlRegisterSingletonInstance("ContainerProps", 1, 0, "ContainerProps", &containerProps);
        const QString qmlDirectory = qEnvironmentVariable("AMNEZIA_TEST_QML_DIR", QStringLiteral(AMNEZIA_TEST_QML_DIR));
        qmlRegisterSingletonType(QUrl::fromLocalFile(qmlDirectory + "/Filters/ContainersModelFilters.qml"),
                                 "ContainersModelFilters", 1, 0, "ContainersModelFilters");
        QQmlApplicationEngine engine;
        engine.addImportPath(qmlDirectory + "/Modules");
        engine.rootContext()->setContextProperty("windowHeight", 680);
        engine.rootContext()->setContextProperty("windowWidth", 380);
        auto vpnConnection = QSharedPointer<VpnConnection>::create(nullptr, nullptr);
        TestCoreController controller(vpnConnection, m_settings, &engine);
        const QStringList pages { "PageDevMenu",
                                  "PageProtocolAwgClientSettings",
                                  "PageProtocolAwgSettings",
                                  "PageProtocolWireGuardClientSettings",
                                  "PageProtocolWireGuardSettings",
                                  "PageProtocolXraySecuritySettings",
                                  "PageSettingsServerInfo",
                                  "PageStart" };
        for (const auto &page : pages) {
            QQmlComponent settingsPage(&engine, QUrl::fromLocalFile(qmlDirectory + "/Pages2/" + page + ".qml"));
            QTRY_VERIFY_WITH_TIMEOUT(settingsPage.status() != QQmlComponent::Loading, 10000);
            QVERIFY2(settingsPage.isReady(), qPrintable(settingsPage.errorString()));
        }
        QQmlComponent component(&engine, QUrl::fromLocalFile(qmlDirectory + "/Pages2/PageSettingsAppSplitTunneling.qml"));
        QTRY_VERIFY_WITH_TIMEOUT(component.status() != QQmlComponent::Loading, 10000);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> page(component.create());
        QVERIFY2(page, qPrintable(component.errorString()));
        QQuickWindow window;
        window.resize(380, 680);
        auto pageItem = qobject_cast<QQuickItem *>(page.data());
        QVERIFY(pageItem);
        pageItem->setParentItem(window.contentItem());
        window.show();
        QVERIFY(page->property("pageEnabled").toBool());
        auto selector = page->findChild<QObject *>("appRouteModeSelector");
        QVERIFY(selector);
#ifdef Q_OS_WIN
        QVERIFY(selector->property("enabled").toBool());
        auto choices = page->findChild<QObject *>("appSelectionDrawer");
        auto processes = page->findChild<QObject *>("runningAppsDialog");
        QVERIFY(choices);
        QVERIFY(processes);
        QVERIFY(QMetaObject::invokeMethod(choices, "open"));
        QTRY_VERIFY(choices->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(choices, "close"));
        QVERIFY(QMetaObject::invokeMethod(choices, "runningAppsRequested"));
        QTRY_VERIFY(processes->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(processes, "close"));
        auto windowsApplications = page->findChild<QObject *>("windowsApplicationsDialog");
        QVERIFY(windowsApplications);
        QVERIFY(QMetaObject::invokeMethod(choices, "windowsAppsRequested"));
        QTRY_VERIFY(windowsApplications->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(windowsApplications, "close"));
#endif
        QVERIFY(QMetaObject::invokeMethod(selector, "activated", Q_ARG(int, 0)));
        QCOMPARE(controller.m_appSplitTunnelingUiController->getRouteMode(), int(AppsRouteMode::VpnOnlyForwardApps));
        QCOMPARE(page->property("routeModeIndex").toInt(), 0);
#ifdef Q_OS_WIN
        QVERIFY(choices->property("showPopularApps").toBool());
        auto popular = page->findChild<QObject *>("popularAppsDrawer");
        QVERIFY(popular);
        QVERIFY(QMetaObject::invokeMethod(choices, "popularAppsRequested"));
        QTRY_VERIFY(popular->property("opened").toBool());
        auto preset = popular->findChild<QObject *>("chatGptCodexPreset");
        QVERIFY(preset);
        QVERIFY(preset->property("checked").toBool());
        QVERIFY(controller.m_appSplitTunnelingUiController->setChatGptCodexPresetEnabled(false));
        QVERIFY(!preset->property("checked").toBool());
        QVERIFY(controller.m_appSplitTunnelingUiController->setChatGptCodexPresetEnabled(true));
        QVERIFY(QMetaObject::invokeMethod(popular, "close"));
#endif
        controller.m_appSplitTunnelingUiController->setRouteMode(AppsRouteMode::VpnAllExceptApps);
        QCOMPARE(page->property("routeModeIndex").toInt(), 1);
#ifdef Q_OS_WIN
        QVERIFY(!choices->property("showPopularApps").toBool());
#endif
        page->setProperty("pageEnabled", false);
        QVERIFY(!selector->property("enabled").toBool());
        page.reset();
        QQmlComponent sitesComponent(&engine, QUrl::fromLocalFile(qmlDirectory + "/Pages2/PageSettingsSplitTunneling.qml"));
        QTRY_VERIFY_WITH_TIMEOUT(sitesComponent.status() != QQmlComponent::Loading, 10000);
        QVERIFY2(sitesComponent.isReady(), qPrintable(sitesComponent.errorString()));
        QScopedPointer<QObject> sitesPage(sitesComponent.create());
        QVERIFY2(sitesPage, qPrintable(sitesComponent.errorString()));
#ifdef Q_OS_WIN
        controller.m_appSplitTunnelingUiController->toggleSplitTunneling(true);
        controller.m_appSplitTunnelingUiController->setRouteMode(AppsRouteMode::VpnOnlyForwardApps);
        QQmlComponent killSwitchComponent(&engine,
                                          QUrl::fromLocalFile(qmlDirectory + "/Pages2/PageSettingsKillSwitch.qml"));
        QTRY_VERIFY_WITH_TIMEOUT(killSwitchComponent.status() != QQmlComponent::Loading, 10000);
        QVERIFY2(killSwitchComponent.isReady(), qPrintable(killSwitchComponent.errorString()));
        QScopedPointer<QObject> killSwitchPage(killSwitchComponent.create());
        QVERIFY2(killSwitchPage, qPrintable(killSwitchComponent.errorString()));
        auto strictChoice = killSwitchPage->findChild<QObject *>("strictKillSwitchChoice");
        QVERIFY(strictChoice);
        QVERIFY(strictChoice->property("visible").toBool());
        QVERIFY(strictChoice->property("enabled").toBool());
        controller.m_appSplitTunnelingUiController->setRouteMode(AppsRouteMode::VpnAllExceptApps);
        QVERIFY(!strictChoice->property("visible").toBool());
#endif
    }

    void testSeparateApplicationLists()
    {
        auto controller = m_coreController->m_appSplitTunnelingUiController;
        auto model = m_coreController->m_appSplitTunnelingModel;
        controller->setRouteMode(AppsRouteMode::VpnOnlyForwardApps);
        QCOMPARE(model->rowCount(), 0);
        controller->addApp(QCoreApplication::applicationFilePath());
        QCOMPARE(model->rowCount(), 1);
        controller->setRouteMode(AppsRouteMode::VpnAllExceptApps);
        QCOMPARE(model->rowCount(), 0);
        controller->setRouteMode(AppsRouteMode::VpnOnlyForwardApps);
        QCOMPARE(model->rowCount(), 1);
        controller->removeApp(0);
        QCOMPARE(controller->getRouteMode(), int(AppsRouteMode::VpnOnlyForwardApps));
        QCOMPARE(model->rowCount(), 0);
    }

    void testWindowsApplicationSelectionIsSeparateByRouteMode()
    {
#ifdef Q_OS_WIN
        auto controller = m_coreController->m_appSplitTunnelingUiController;
        controller->setRouteMode(AppsRouteMode::VpnOnlyForwardApps);
        const QString family = "example.app_123456789abcd";
        QVERIFY(controller->windowsPackageFamilies().isEmpty());
        QVERIFY(controller->setWindowsPackageFamilies({ family, family.toUpper() }));
        QCOMPARE(controller->windowsPackageFamilies(), QStringList { family });
        QVERIFY(!controller->setWindowsPackageFamilies({ family }));
        const auto apps = controller->windowsApplications();
        QVERIFY(std::any_of(apps.cbegin(), apps.cend(),
                            [&](const QVariant &entry) { return entry.toMap().value("family").toString() == family; }));
        controller->setRouteMode(AppsRouteMode::VpnAllExceptApps);
        QVERIFY(controller->windowsPackageFamilies().isEmpty());
        controller->setRouteMode(AppsRouteMode::VpnOnlyForwardApps);
        QCOMPARE(controller->windowsPackageFamilies(), QStringList { family });
        QVERIFY(controller->setWindowsPackageFamilies({ }));
#endif
    }

    void testFolderAndRunningProcessSelection()
    {
#ifdef Q_OS_WIN
        auto controller = m_coreController->m_appSplitTunnelingUiController;
        auto model = m_coreController->m_appSplitTunnelingModel;
        controller->setRouteMode(AppsRouteMode::VpnOnlyForwardApps);
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        controller->addFolder(QUrl::fromLocalFile(folder.path()));
        controller->updateModel();
        QCOMPARE(model->rowCount(), 1);
        const QString stored =
                m_coreController->m_appSettingsRepository->vpnApps(AppsRouteMode::VpnOnlyForwardApps).first().appPath;
        QVERIFY(stored.endsWith('/'));
        QCOMPARE(model->data(model->index(0, 0), AppSplitTunnelingModel::EntryGroupRole).toInt(), 2);
        QCOMPARE(QFileInfo(stored).canonicalFilePath(), QFileInfo(folder.path()).canonicalFilePath());
        controller->addFolder(QUrl::fromLocalFile(folder.path()));
        controller->updateModel();
        QCOMPARE(model->rowCount(), 1);
        controller->removeApp(0);
        InstalledAppsModel processes;
        processes.updateModel();
        int current = -1;
        QSet<QString> paths;
        for (int row = 0; row < processes.rowCount(); ++row) {
            const QString path = processes.data(processes.index(row, 0), InstalledAppsModel::PackageNameRole).toString();
            QVERIFY(!paths.contains(path.toCaseFolded()));
            paths.insert(path.toCaseFolded());
            if (path.compare(QCoreApplication::applicationFilePath(), Qt::CaseInsensitive) == 0) {
                current = row;
            }
        }
        QVERIFY(current >= 0);
        processes.selectedStateChanged(current, true);
        controller->addApps(processes.getSelectedAppsInfo());
        controller->updateModel();
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(m_coreController->m_appSettingsRepository->vpnApps(AppsRouteMode::VpnOnlyForwardApps).first().appPath,
                 QCoreApplication::applicationFilePath());
        AppSplitTunnelingController reopened(m_coreController->m_appSettingsRepository);
        const auto saved = reopened.getApps();
        QCOMPARE(saved.size(), 1);
        QVERIFY(saved.first().selectedFromProcess);
        QCOMPARE(model->data(model->index(0, 0), AppSplitTunnelingModel::EntryGroupRole).toInt(), 0);

        InstalledAppsModel reopenedPicker;
        reopenedPicker.markSavedExecutables({ QUrl::fromLocalFile(saved.first().appPath).toString() });
        reopenedPicker.updateModel();
        bool foundSaved = false;
        for (int row = 0; row < reopenedPicker.rowCount(); ++row) {
            const auto index = reopenedPicker.index(row, 0);
            if (reopenedPicker.data(index, InstalledAppsModel::PackageNameRole)
                        .toString()
                        .compare(saved.first().appPath, Qt::CaseInsensitive)
                == 0) {
                QVERIFY(reopenedPicker.data(index, InstalledAppsModel::IsAppSavedRole).toBool());
                foundSaved = true;
            }
        }
        QVERIFY(foundSaved);
        QVERIFY(reopenedPicker.getSelectedAppsInfo().isEmpty());
        controller->removeApp(0);
        QVERIFY(controller->addApp(QCoreApplication::applicationFilePath()));
        controller->updateModel();
        QCOMPARE(model->data(model->index(0, 0), AppSplitTunnelingModel::EntryGroupRole).toInt(), 1);
        controller->removeApp(0);
#endif
    }

    void initTestCase()
    {
        QString testOrg = "AmneziaVPN-Test-" + QUuid::createUuid().toString();
        m_settings = new SecureQSettings(testOrg, "amnezia-client", nullptr, false);

        auto vpnConnection = QSharedPointer<VpnConnection>::create(nullptr, nullptr);

        m_coreController = new TestCoreController(vpnConnection, m_settings, nullptr, this);
    }

    void cleanupTestCase()
    {
        m_settings->clearSettings();
        delete m_coreController;
        delete m_settings;
    }

    void init()
    {
        m_settings->clearSettings();
        m_coreController->m_appSplitTunnelingUiController->setRouteMode(AppsRouteMode::VpnOnlyForwardApps);
        if (m_coreController->m_serversModel) {
            m_coreController->m_serversModel->updateModel(QVector<ServerDescription>(), QString{});
        }
    }

    void testRolesAndSignals()
    {
        QSignalSpy finishedSpy(m_coreController->m_appSplitTunnelingUiController, &AppSplitTunnelingUiController::finished);
        QSignalSpy errorOccurredSpy(m_coreController->m_appSplitTunnelingUiController, &AppSplitTunnelingUiController::errorOccurred);
        QSignalSpy isSplitTunnelingChangedSpy(m_coreController->m_appSplitTunnelingUiController, &AppSplitTunnelingUiController::isSplitTunnelingEnabledChanged);

        m_coreController->m_appSplitTunnelingUiController->toggleSplitTunneling(true);
        QVERIFY2(isSplitTunnelingChangedSpy.count() == 1, "isSplitTunnelingChangedSpy signal should be emitted");
        QVERIFY2(m_coreController->m_appSplitTunnelingUiController->isSplitTunnelingEnabled() == true, "AppSplitTunneling should be enabled");

        m_coreController->m_appSplitTunnelingUiController->toggleSplitTunneling(false);
        QVERIFY2(isSplitTunnelingChangedSpy.count() == 2, "isSplitTunnelingChangedSpy signal should be emitted 2nd time");
        QVERIFY2(m_coreController->m_appSplitTunnelingUiController->isSplitTunnelingEnabled() == false, "AppSplitTunneling should be disabled");

        const QString app = QCoreApplication::applicationFilePath();

        m_coreController->m_appSplitTunnelingUiController->addApp(app);
        m_coreController->m_appSplitTunnelingUiController->updateModel();
        QVERIFY2(finishedSpy.count() == 1, "finished signal should be emitted");
        QVERIFY2(m_coreController->m_appSplitTunnelingModel->rowCount() == 1, "AppSplitTunnelingModel should have 1 row");

        QModelIndex appSTModelIndex = m_coreController->m_appSplitTunnelingModel->index(0, 0);
        QVERIFY2(appSTModelIndex.isValid(), "Site model index should be valid");

        auto appPath = m_coreController->m_appSplitTunnelingModel->data(appSTModelIndex, AppSplitTunnelingModel::AppPathRole);
        QString msg = QString("app path should be %1, got %2").arg(app, appPath.toString());
        QVERIFY2(app.contains(appPath.toString()) == true, msg.toLocal8Bit().constData());

        auto pkgAppName = m_coreController->m_appSplitTunnelingModel->data(appSTModelIndex, AppSplitTunnelingModel::PackageAppNameRole);
        QVERIFY2(pkgAppName == true, "app name should be set");

        auto pkgAppIcon = m_coreController->m_appSplitTunnelingModel->data(appSTModelIndex, AppSplitTunnelingModel::PackageAppIconRole);
        QVERIFY2(pkgAppIcon == true, "app image should be set");

        m_coreController->m_appSplitTunnelingUiController->addApp(app);
        m_coreController->m_appSplitTunnelingUiController->updateModel();
        QVERIFY2(errorOccurredSpy.count() == 1, "errorOccurred signal should be emitted");
        QVERIFY2(m_coreController->m_appSplitTunnelingModel->rowCount() == 1, "AppSplitTunnelingModel should have 3 rows (same app should not be added)");

        m_coreController->m_appSplitTunnelingUiController->removeApp(0);
        m_coreController->m_appSplitTunnelingUiController->updateModel();
        QVERIFY2(finishedSpy.count() == 2, "finished signal should be emitted");
        QVERIFY2(m_coreController->m_appSplitTunnelingModel->rowCount() == 0, "AppSplitTunnelingModel should have 0 rows");
    }
};

QTEST_MAIN(TestUiAppSTModelAndController)
#include "testUiAppSTModelAndController.moc"
