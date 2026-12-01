#include "systemservice.h"
#include "localserver.h"
#include "version.h"

SystemService::SystemService(int argc, char **argv) : QtService<QCoreApplication>(argc, argv, SERVICE_NAME)
{
    setServiceDescription("Service for AmneziaVPN");
}

void SystemService::start()
{
    m_localServer = new LocalServer();
}

void SystemService::stop()
{
#ifdef Q_OS_WIN
    if (m_localServer) {
        m_localServer->daemon.deactivate();
    }
#endif
    delete m_localServer;
    m_localServer = nullptr;
}
