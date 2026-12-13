#include "systemservice.h"
#include "localserver.h"
#include "logger.h"
#include "version.h"

SystemService::SystemService(int argc, char **argv)
    : QtService<QCoreApplication>(argc, argv, SERVICE_NAME)
#ifdef Q_OS_WIN
      ,
      m_watchdog(std::chrono::seconds(10), [](const char *stage, std::chrono::milliseconds elapsed) {
          Logger::windowsServiceStall(stage, elapsed.count());
      })
#endif
{
    setServiceDescription("Service for AmneziaVPN");
}

void SystemService::start()
{
#ifdef Q_OS_WIN
    const WindowsServiceWatchdog::Scope stage("Start main VPN service");
#endif
    m_localServer = new LocalServer();
}

void SystemService::stop()
{
#ifdef Q_OS_WIN
    const WindowsServiceWatchdog::Scope stage("Stop main VPN service");
    if (m_localServer) {
        m_localServer->daemon.deactivate();
    }
#endif
    delete m_localServer;
    m_localServer = nullptr;
}
