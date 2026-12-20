#include "ipcClient.h"
#include "ipc.h"
#include <QRemoteObjectNode>
#include <QtNetwork/qlocalsocket.h>
#ifdef Q_OS_WIN
    #include "../../platforms/windows/connectiondiagnostics.h"
    #include <QCoreApplication>
    #include <QThread>
#endif

IpcClient::IpcClient(QObject *parent) : QObject(parent)
{
    QUrl serviceUrl("local:" + amnezia::getIpcServiceUrl());
#ifdef AMNEZIA_BUILD_TESTS
    if (qEnvironmentVariableIsSet("AMNEZIA_TEST_IPC_URL")) {
        serviceUrl = QUrl(qEnvironmentVariable("AMNEZIA_TEST_IPC_URL"));
    }
#endif
    m_node.connectToNode(serviceUrl);
    m_interface.reset(m_node.acquire<IpcInterfaceReplica>());
#ifdef Q_OS_WIN
    if (m_interface && QCoreApplication::instance() && QThread::currentThread() == QCoreApplication::instance()->thread()) {
        ConnectionDiagnostics::replica = int(m_interface->state());
        connect(m_interface.data(), &QRemoteObjectReplica::stateChanged, this, [](QRemoteObjectReplica::State state) {
            ConnectionDiagnostics::replica = int(state);
        });
    }
#endif
}

IpcClient& IpcClient::Instance()
{
    thread_local IpcClient ipcClient;
    return ipcClient;
}

#ifdef Q_OS_WIN
QString IpcClient::serviceConnectionError()
{
    const auto &client = Instance();
    if (client.m_interface.isNull()) {
        return QStringLiteral("Client: could not create the service IPC replica");
    }
    return QStringLiteral("Client: service IPC unavailable, replica state %1, QtRO error %2")
            .arg(client.m_interface->state())
            .arg(client.m_node.lastError());
}

QSharedPointer<IpcInterfaceReplica> IpcClient::readyInterface()
{
    const auto replica = Instance().m_interface;
    return replica && replica->isReplicaValid() ? replica : nullptr;
}
#endif

QSharedPointer<IpcInterfaceReplica> IpcClient::Interface()
{
    QSharedPointer<IpcInterfaceReplica> rep = Instance().m_interface;
    if (rep.isNull()) {
        qCritical() << "IpcClient::Interface(): Failed to acquire replica";
        return nullptr;
    }
    if (!rep->waitForSource(1000)) {
        qCritical() << "IpcClient::Interface(): Failed to initialize replica";
        return nullptr;
    }
    if (!rep->isReplicaValid()) {
        qWarning() << "IpcClient::Interface(): Replica is invalid";
    }
    return rep;
}

QSharedPointer<IpcProcessInterfaceReplica> IpcClient::CreatePrivilegedProcess()
{
    return withInterface([](QSharedPointer<IpcInterfaceReplica> &iface) -> QSharedPointer<IpcProcessInterfaceReplica> {
        auto createPrivilegedProcess = iface->createPrivilegedProcess();
        if (!createPrivilegedProcess.waitForFinished()) {
            qCritical() << "Failed to create privileged process";
            return nullptr;
        }

        const int pid = createPrivilegedProcess.returnValue();

        auto* node = new QRemoteObjectNode();
        node->connectToNode(QUrl(QString("local:%1").arg(amnezia::getIpcProcessUrl(pid))));

        QSharedPointer<IpcProcessInterfaceReplica> rep(
            node->acquire<IpcProcessInterfaceReplica>(),
            [node] (IpcProcessInterfaceReplica *ptr) {
                delete ptr;
                node->deleteLater();
            }
        );
        if (rep.isNull()) {
            qCritical() << "IpcClient::CreatePrivilegedProcess(): Failed to acquire replica";
            return nullptr;
        }
        if (!rep->waitForSource()) {
            qCritical() << "IpcClient::CreatePrivilegedProcess(): Failed to initialize replica";
            return nullptr;
        }
        if (!rep->isReplicaValid()) {
            qCritical() << "IpcClient::CreatePrivilegedProcess(): Replica is invalid";
            return nullptr;
        }

        return rep;
    },
    []() -> QSharedPointer<IpcProcessInterfaceReplica> {
        return nullptr;
    });
}
