/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "windowsdaemon.h"

#include <Windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <qassert.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocalSocket>
#include <QNetworkInterface>
#include <QTextStream>
#include <QtGlobal>

#include "daemon/daemonerrors.h"
#include "dnsutilswindows.h"
#include "killswitch.h"
#include "leakdetector.h"
#include "logger.h"
#include "platforms/windows/windowscommons.h"
#include "platforms/windows/daemon/windowsfirewall.h"
#include "platforms/windows/daemon/windowssplittunnel.h"
#include "windowsfirewall.h"
#include "windowsservicewatchdog.h"

#include "core/utils/appSelection.h"
#include "core/utils/networkUtilities.h"

namespace {
Logger logger("WindowsDaemon");
constexpr int APP_SELECTION_INTERVAL_MSEC = 2000;
}

WindowsDaemon::WindowsDaemon() : Daemon(nullptr) {
  MZ_COUNT_CTOR(WindowsDaemon);
  m_firewallManager = WindowsFirewall::create(this);
  Q_ASSERT(m_firewallManager != nullptr);

  m_wgutils = WireguardUtilsWindows::create(m_firewallManager, this);
  m_dnsutils = new DnsUtilsWindows(this);
  m_splitTunnelManager = WindowsSplitTunnel::create(m_firewallManager);
  m_handshakeDiagnostic.setSingleShot(true);
  m_handshakeDiagnostic.setInterval(20000);
  connect(&m_handshakeDiagnostic, &QTimer::timeout, this, [] {
      Logger::windowsNetworkAnomaly(QStringLiteral("VPN handshake not reported after setup"),
                                    QStringLiteral("threshold_ms=20000"));
  });
  connect(this, &Daemon::connected, &m_handshakeDiagnostic, &QTimer::stop);
  m_appSelectionTimer.setInterval(APP_SELECTION_INTERVAL_MSEC);
  connect(&m_appSelectionTimer, &QTimer::timeout, this, &WindowsDaemon::refreshAppSelection);

  connect(m_wgutils.get(), &WireguardUtilsWindows::backendFailure, this,
          &WindowsDaemon::monitorBackendFailure);
  connect(this, &WindowsDaemon::activationFailure,
          [this]() { m_firewallManager->disableKillSwitch(); });
}

WindowsDaemon::~WindowsDaemon() {
  MZ_COUNT_DTOR(WindowsDaemon);
  logger.debug() << "Daemon released";
}

bool WindowsDaemon::activate(const InterfaceConfig &config)
{
    const WindowsServiceWatchdog::Scope diagnosticStage("Activate VPN and prepare application policy");
    if (m_splitTunnelManager && !m_splitTunnelManager->ensureReady()) {
        emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_START_FAILURE);
        return false;
    }
    m_handshakeDiagnostic.stop();
    m_appSelectionTimer.stop();
    QStringList paths;
    for (const auto &entry : config.m_vpnDisabledApps) {
        paths.append(appSelection::localPath(entry));
    }
    const auto selection = appSelection::resolve(paths);
    if (!selection.error.isEmpty()) {
        emit activationFailure();
        emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_EXCLUDE_FAILURE);
        return false;
    }
    InterfaceConfig resolved = config;
    resolved.m_vpnDisabledApps = selection.executables;
    if (config.m_positiveSplitTunnel) {
        const WindowsServiceWatchdog::Scope policyStage("Prepare app-scoped Kill Switch policy");
        if ((!m_connections.isEmpty() && !deactivate(false))
            || !KillSwitch::instance()->beginPositiveConnection(paths, config.m_killSwitchEnabled)) {
            emit activationFailure();
            emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_EXCLUDE_FAILURE);
            return false;
        }
    }
    const bool activated = Daemon::activate(resolved);
    if (!activated) {
        if (m_splitTunnelManager) {
            m_splitTunnelManager->stop();
        }
        if (!deactivate(false)) {
            logger.error() << "Failed to clean up tunnel activation";
        }
    }
    if (activated) {
        m_handshakeDiagnostic.start();
        m_appSelection = paths;
        m_splitInterfaceCounters = {};
        m_splitVpnAdapterIndex = resolved.m_positiveSplitTunnel ? WindowsCommons::VPNAdapterIndex() : 0;
        m_splitSampleClock.start();
        if (!paths.isEmpty()) {
            m_appSelectionTimer.start();
        }
    }
    return activated;
}

bool WindowsDaemon::deactivate(bool emitSignals)
{
    const WindowsServiceWatchdog::Scope diagnosticStage("Deactivate VPN and clear connection state");
    m_handshakeDiagnostic.stop();
    m_appSelectionTimer.stop();
    if (!KillSwitch::instance()->endPositiveConnection(false)) {
        return false;
    }
    return Daemon::deactivate(emitSignals);
}

bool WindowsDaemon::deactivateManually()
{
    const WindowsServiceWatchdog::Scope diagnosticStage("Process manual VPN disconnect");
    if (!KillSwitch::instance()->endPositiveConnection(true)) {
        return false;
    }
    return deactivate();
}

void WindowsDaemon::refreshAppSelection()
{
    const WindowsServiceWatchdog::Scope diagnosticStage("Refresh split application selection");
    if (m_connections.isEmpty()) {
        return;
    }
    const auto selection = appSelection::resolve(m_appSelection);
    auto &config = m_connections.begin().value().m_config;
    if (config.m_positiveSplitTunnel) {
        sampleSplitNetwork();
    }
    if (!selection.error.isEmpty() || !applyAppSelection(selection.executables, config)) {
        monitorBackendFailure();
    }
}

void WindowsDaemon::sampleSplitNetwork()
{
    const qint64 interval = m_splitSampleClock.restart();
    if (interval >= APP_SELECTION_INTERVAL_MSEC + 1000) {
        Logger::windowsNetworkAnomaly(QStringLiteral("Split service polling delay"),
                                      QStringLiteral("interval_ms=%1").arg(interval));
    }
    const std::array<int, 2> adapters { m_inetAdapterIndex, m_splitVpnAdapterIndex };
    for (size_t i = 0; i < adapters.size(); ++i) {
        auto &previous = m_splitInterfaceCounters[i];
        MIB_IF_ROW2 row {};
        row.InterfaceIndex = adapters[i];
        if (adapters[i] <= 0 || GetIfEntry2(&row) != NO_ERROR) {
            previous.reset();
            continue;
        }
        const quint64 total = row.InDiscards + row.OutDiscards + row.InErrors + row.OutErrors;
        if (previous && total > *previous) {
            Logger::windowsNetworkAnomaly(i == 0 ? QStringLiteral("Direct adapter discards or errors")
                                                  : QStringLiteral("Tunnel adapter discards or errors"),
                                          QStringLiteral("count=%1 interval_ms=%2").arg(total - *previous).arg(interval));
        }
        previous = total;
    }
}

bool WindowsDaemon::addUpdatedAppPackageFolders(const QString &connectionId, const QStringList &folders)
{
    if (connectionId.isEmpty() || m_connections.isEmpty()) {
        return false;
    }
    auto &config = m_connections.begin().value().m_config;
    if (config.m_appPackageRefreshId != connectionId) {
        return false;
    }

    QStringList paths = m_appSelection;
    for (const auto &folder : folders) {
        const QFileInfo package(QDir::cleanPath(folder));
        if (!folder.endsWith('/') || !package.isAbsolute()
            || package.dir().dirName().compare("WindowsApps", Qt::CaseInsensitive) != 0) {
            return false;
        }
        if (!paths.contains(folder, Qt::CaseInsensitive)) {
            paths.append(folder);
        }
    }
    if (paths == m_appSelection) {
        return true;
    }

    const auto selection = appSelection::resolve(paths);
    if (!selection.error.isEmpty()
        || (config.m_positiveSplitTunnel && !KillSwitch::instance()->protectNewAppPackageFolders(folders))
        || !applyAppSelection(selection.executables, config)) {
        return false;
    }
    m_appSelection = paths;
    if (!m_appSelectionTimer.isActive()) {
        m_appSelectionTimer.start();
    }
    return true;
}

bool WindowsDaemon::applyAppSelection(const QStringList &executables, InterfaceConfig &config)
{
    if (executables == config.m_vpnDisabledApps) {
        return true;
    }
    if (!m_splitTunnelManager) {
        return false;
    }
    if (executables.isEmpty()) {
        if (!m_splitTunnelManager->stop()) {
            return false;
        }
    } else if ((!m_splitTunnelManager->isRunning()
                && !m_splitTunnelManager->start(m_inetAdapterIndex, 0, config.m_positiveSplitTunnel))
               || !m_splitTunnelManager->excludeApps(executables, true) || !m_splitTunnelManager->isRunning()) {
        return false;
    }
    config.m_vpnDisabledApps = executables;
    return true;
}

void WindowsDaemon::prepareActivation(const InterfaceConfig& config, int inetAdapterIndex) {
  const WindowsServiceWatchdog::Scope diagnosticStage("Select direct Internet interface");
  // Before creating the interface we need to check which adapter
  // routes to the server endpoint
  if (inetAdapterIndex == 0) {
      auto serveraddr = QHostAddress(config.m_serverIpv4AddrIn);
      m_inetAdapterIndex = NetworkUtilities::AdapterIndexTo(serveraddr);
  } else {
      m_inetAdapterIndex = inetAdapterIndex;
  }
}

void WindowsDaemon::activateSplitTunnel(const InterfaceConfig& config, int vpnAdapterIndex) {
    if (m_splitTunnelManager == nullptr) {
        if (config.m_vpnDisabledApps.length() > 0) {
            logger.error() << "Split tunnel manager is not initialized";
            emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_INIT_FAILURE);
        }
        return;
    }

  if (config.m_vpnDisabledApps.length() > 0) {
      if (!m_splitTunnelManager->start(m_inetAdapterIndex, vpnAdapterIndex, config.m_positiveSplitTunnel)) {
          logger.error() << "Failed to start split tunnel";
          emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_START_FAILURE);
          return;
      }
      if (!m_splitTunnelManager->excludeApps(config.m_vpnDisabledApps, config.m_positiveSplitTunnel)) {
          logger.error() << "Failed to apply split tunnel app exclusions";
          emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_EXCLUDE_FAILURE);
          return;
      }
      if (!m_splitTunnelManager->isRunning()) {
          logger.error() << "Split tunnel did not reach running state";
          emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_START_FAILURE);
      }
  } else if (!m_splitTunnelManager->stop()) {
      emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_START_FAILURE);
  }
}

bool WindowsDaemon::run(Op op, const InterfaceConfig& config) {
    const WindowsServiceWatchdog::Scope diagnosticStage("Apply or remove split tunnel rules");
  if (!m_splitTunnelManager) {
    if (config.m_vpnDisabledApps.length() > 0) {
      // The Client has sent us a list of disabled apps, but we failed
      // to init the the split tunnel driver.
      // So let the client know this was not possible
      logger.error() << "Split tunnel manager is not initialized";
      emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_INIT_FAILURE);
      return false;
    }
    return true;
  }

  if (op == Down) {
    m_splitTunnelManager->stop();
    return true;
  }
  if (config.m_vpnDisabledApps.length() > 0) {
      if (!m_splitTunnelManager->start(m_inetAdapterIndex, 0, config.m_positiveSplitTunnel)) {
          logger.error() << "Split tunnel start failed";
          emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_START_FAILURE);
          return false;
      };
      if (!m_splitTunnelManager->excludeApps(config.m_vpnDisabledApps, config.m_positiveSplitTunnel)) {
          logger.error() << "Split tunnel app exclusion failed";
          emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_EXCLUDE_FAILURE);
          return false;
      };
    // Now the driver should be running (State == 4)
    if (!m_splitTunnelManager->isRunning()) {
      logger.error() << "Split tunnel did not reach running state";
      emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_START_FAILURE);
      return false;
    }
    return true;
  }
  if (!m_splitTunnelManager->stop()) {
    emit backendFailure(DaemonError::ERROR_SPLIT_TUNNEL_START_FAILURE);
    return false;
  }
  return true;
}

void WindowsDaemon::monitorBackendFailure() {
  logger.warning() << "Tunnel service is down";

  emit backendFailure();
  deactivate();
}
