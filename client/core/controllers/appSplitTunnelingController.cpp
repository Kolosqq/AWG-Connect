#include "appSplitTunnelingController.h"

#include <QDir>
#include <QFileInfo>

AppSplitTunnelingController::AppSplitTunnelingController(SecureAppSettingsRepository* appSettingsRepository)
    : m_appSettingsRepository(appSettingsRepository)
{
    m_currentRouteMode = m_appSettingsRepository->appsRouteMode();
    if (m_currentRouteMode == AppsRouteMode::VpnAllApps) { // for old split tunneling configs
        m_currentRouteMode = AppsRouteMode::VpnAllExceptApps;
        m_apps = m_appSettingsRepository->vpnApps(m_currentRouteMode);
        m_appSettingsRepository->setAppsRouteMode(AppsRouteMode::VpnAllExceptApps);
    } else {
        m_apps = m_appSettingsRepository->vpnApps(m_currentRouteMode);
    }
}

bool AppSplitTunnelingController::addApp(const amnezia::InstalledAppInfo &appInfo)
{
    if (m_apps.contains(appInfo)) {
        return false;
    }

    m_apps.append(appInfo);
    m_appSettingsRepository->setVpnApps(m_currentRouteMode, m_apps);

    return true;
}

bool AppSplitTunnelingController::addFolder(const QString &path)
{
    const QFileInfo folder(path);
    if (!folder.isDir()) {
        return false;
    }
    const QString normalized = QDir::fromNativeSeparators(folder.canonicalFilePath()) + '/';
    return addApp({ folder.fileName(), { }, normalized });
}

void AppSplitTunnelingController::removeApp(int index)
{
    if (index < 0 || index >= m_apps.size()) {
        return;
    }

    m_apps.removeAt(index);
    m_appSettingsRepository->setVpnApps(m_currentRouteMode, m_apps);
}

void AppSplitTunnelingController::clearAppsList()
{
    m_apps.clear();
    m_appSettingsRepository->setVpnApps(m_currentRouteMode, m_apps);
    setWindowsPackageFamilies({ });
}

void AppSplitTunnelingController::setRouteMode(AppsRouteMode routeMode)
{
    m_currentRouteMode = routeMode;
    m_apps = m_appSettingsRepository->vpnApps(m_currentRouteMode);
    m_appSettingsRepository->setAppsRouteMode(routeMode);
}

void AppSplitTunnelingController::toggleSplitTunneling(bool enabled)
{
    m_appSettingsRepository->setAppsSplitTunnelingEnabled(enabled);
}

AppsRouteMode AppSplitTunnelingController::getRouteMode() const
{
    return m_currentRouteMode;
}

bool AppSplitTunnelingController::isSplitTunnelingEnabled() const
{
    return m_appSettingsRepository->isAppsSplitTunnelingEnabled();
}

QVector<amnezia::InstalledAppInfo> AppSplitTunnelingController::getApps() const
{
    return m_apps;
}

bool AppSplitTunnelingController::isChatGptCodexPresetEnabled() const
{
#ifdef Q_OS_WIN
    return m_appSettingsRepository->isChatGptCodexPresetEnabled();
#else
    return false;
#endif
}

bool AppSplitTunnelingController::setChatGptCodexPresetEnabled(bool enabled)
{
#ifdef Q_OS_WIN
    if (m_currentRouteMode == AppsRouteMode::VpnOnlyForwardApps && enabled != isChatGptCodexPresetEnabled()) {
        m_appSettingsRepository->setChatGptCodexPresetEnabled(enabled);
        return true;
    }
#else
    Q_UNUSED(enabled);
#endif
    return false;
}

QStringList AppSplitTunnelingController::windowsPackageFamilies() const
{
#ifdef Q_OS_WIN
    return m_appSettingsRepository->windowsPackageFamilies(m_currentRouteMode);
#else
    return { };
#endif
}

bool AppSplitTunnelingController::setWindowsPackageFamilies(const QStringList &families)
{
#ifdef Q_OS_WIN
    return m_appSettingsRepository->setWindowsPackageFamilies(m_currentRouteMode, families);
#else
    Q_UNUSED(families);
    return false;
#endif
}
