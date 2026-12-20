#ifndef SYSTEMSERVICE_H
#define SYSTEMSERVICE_H

#include <QCoreApplication>

#include "qtservice.h"

#ifdef Q_OS_WIN
    #include "platforms/windows/daemon/windowsservicewatchdog.h"
    #include "platforms/windows/diagnosticworker.h"
    #include <atomic>
    #include <memory>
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
    std::atomic<quint64> m_lastTick { 0 };
    std::unique_ptr<DiagnosticWorker> m_diagnostics;
#endif
    LocalServer *m_localServer = nullptr;
};

#endif // SYSTEMSERVICE_H
