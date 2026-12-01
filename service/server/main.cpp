#include <QByteArrayView>
#include <QDir>

#include "core/utils/utilities.h"
#include "localserver.h"
#include "logger.h"
#include "systemservice.h"
#include "version.h"

#ifdef Q_OS_WIN
    #include "platforms/windows/daemon/windowsdaemontunnel.h"
#endif

int runApplication(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

#ifdef Q_OS_WIN
    if (argc >= 2 && QByteArrayView(argv[1]) == "tunneldaemon") {
        QStringList tokens;
        for (int i = 1; i < argc; ++i) {
            tokens.append(QString(argv[i]));
        }
        WindowsDaemonTunnel daemon;
        return daemon.run(tokens);
    }
#endif

    LocalServer localServer;
    return app.exec();
}

int main(int argc, char **argv)
{
    Utils::initializePath(Logger::systemLogDir());

    if (argc >= 2) {
        qInfo() << "Started as console application";
        return runApplication(argc, argv);
    }
    else {
        qInfo() << "Started as system service";
#ifdef Q_OS_WIN
        SystemService systemService(argc, argv);
        return systemService.exec();
#else
    return runApplication(argc, argv);
#endif

    }
}
