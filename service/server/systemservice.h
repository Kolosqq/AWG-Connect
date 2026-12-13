#ifndef SYSTEMSERVICE_H
#define SYSTEMSERVICE_H

#include <QCoreApplication>

#include "qtservice.h"

#ifdef Q_OS_WIN
    #include "platforms/windows/daemon/windowsservicewatchdog.h"
#endif

class LocalServer;

class SystemService : public QtService<QCoreApplication>
{

public:
    SystemService(int argc, char **argv);

protected:
    void start() override;
    void stop() override;

private:
#ifdef Q_OS_WIN
    WindowsServiceWatchdog m_watchdog;
#endif
    LocalServer *m_localServer = nullptr;
};

#endif // SYSTEMSERVICE_H
