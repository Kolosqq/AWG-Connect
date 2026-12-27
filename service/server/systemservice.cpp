// clang-format off
#ifdef _WIN32
#include "platforms/windows/gameudptrace.h"
#endif
// clang-format on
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
    m_lastTick = GetTickCount64();
    m_diagnostics = std::make_unique<DiagnosticWorker>(
            [this, reported = false, udp = std::make_shared<GamePath::UdpTrace>()]() mutable {
                const auto last = m_lastTick.load();
                const auto delay = GetTickCount64() - last;
                if (delay >= 10000 && !reported)
                    Logger::windowsServiceStall("Service event loop unresponsive", delay);
                reported = delay >= 10000;
                const auto games = GamePath::gameProcesses();
                udp->sample(games);
                if (games.empty())
                    return 5000;
                const GamePath::Snapshot snapshot(games, true);
                for (const auto &sample : snapshot.samples) {
                    if (sample.status != NO_ERROR) {
                        Logger::windowsNetworkAnomaly(QStringLiteral("Game TCP statistics unavailable"),
                                                      QStringLiteral("code=%1").arg(sample.status));
                        break;
                    }
                }
                return 2000;
            });
    m_diagnostics->start(QThread::LowPriority);
#endif
    m_localServer = new LocalServer();
#ifdef Q_OS_WIN
    auto *heartbeat = new QTimer(m_localServer);
    QObject::connect(heartbeat, &QTimer::timeout, heartbeat, [this] { m_lastTick = GetTickCount64(); });
    heartbeat->start(2000);
#endif
}

void SystemService::stop()
{
#ifdef Q_OS_WIN
    const WindowsServiceWatchdog::Scope stage("Stop main VPN service");
    m_diagnostics.reset();
    if (m_localServer) {
        m_localServer->daemon.deactivate();
    }
#endif
    delete m_localServer;
    m_localServer = nullptr;
}
