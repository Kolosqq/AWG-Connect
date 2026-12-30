// clang-format off
#include "gameudp.h"
#include <icmpapi.h>
// clang-format on
#include "connectiondiagnostics.h"
#include "version.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QTextStream>

namespace
{
    void serviceStatus(QTextStream &out, SC_HANDLE manager, const wchar_t *name)
    {
        auto service = OpenServiceW(manager, name, SERVICE_QUERY_STATUS);
        SERVICE_STATUS_PROCESS status { };
        DWORD bytes = 0;
        if (service
            && QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE *>(&status), sizeof(status),
                                    &bytes)) {
            out << status.dwCurrentState << ',' << status.dwProcessId << ',' << status.dwCheckPoint << ','
                << status.dwWin32ExitCode;
        } else {
            out << "error-" << GetLastError();
        }
        if (service)
            CloseServiceHandle(service);
    }

    void gatewayLatency(QTextStream &out, ULONG index)
    {
        MIB_IPFORWARD_TABLE2 *routes = nullptr;
        if (GetIpForwardTable2(AF_INET, &routes) != NO_ERROR)
            return;
        for (ULONG i = 0; i < routes->NumEntries; ++i) {
            const auto &route = routes->Table[i];
            if (route.InterfaceIndex != index || route.DestinationPrefix.PrefixLength != 0)
                continue;
            const auto gateway = route.NextHop.Ipv4.sin_addr.s_addr;
            const auto ip = ntohl(gateway);
            if (ip >> 24 != 10 && ip >> 20 != 0xac1 && ip >> 16 != 0xc0a8)
                continue;
            HANDLE handle = IcmpCreateFile();
            if (handle == INVALID_HANDLE_VALUE)
                break;
            alignas(ICMP_ECHO_REPLY) unsigned char buffer[128] { };
            ULONG payload = 0;
            const DWORD replies =
                    IcmpSendEcho(handle, gateway, &payload, sizeof(payload), nullptr, buffer, sizeof(buffer), 350);
            const auto *reply = reinterpret_cast<const ICMP_ECHO_REPLY *>(buffer);
            if (replies && reply->Status == IP_SUCCESS)
                out << " gatewayMs=" << reply->RoundTripTime;
            else
                out << " gatewayError=" << (replies ? reply->Status : GetLastError());
            IcmpCloseHandle(handle);
            break;
        }
        FreeMibTable(routes);
    }

    void network(QTextStream &out, bool probe)
    {
        MIB_TCPSTATS tcp { };
        if (GetTcpStatisticsEx(&tcp, AF_INET) == NO_ERROR)
            out << " tcp4=" << tcp.dwOutSegs << ',' << tcp.dwRetransSegs << ',' << tcp.dwEstabResets;
        MIB_IF_TABLE2 *table = nullptr;
        const auto result = GetIfTable2(&table);
        if (result != NO_ERROR) {
            out << " ifError=" << result;
            return;
        }
        for (ULONG i = 0; i < table->NumEntries; ++i) {
            const auto &row = table->Table[i];
            const bool vpn = wcsstr(row.Alias, L"AmneziaVPN") != nullptr;
            if (!vpn && (!row.InterfaceAndOperStatusFlags.HardwareInterface || row.OperStatus != IfOperStatusUp))
                continue;
            out << (vpn ? " vpn=" : " nic=") << row.InterfaceIndex << ',' << row.OperStatus << ',' << row.InOctets
                << ',' << row.OutOctets << ',' << row.InErrors << ',' << row.OutErrors << ',' << row.InDiscards << ','
                << row.OutDiscards;
            if (probe && !vpn) {
                gatewayLatency(out, row.InterfaceIndex);
                probe = false;
            }
        }
        FreeMibTable(table);
    }

    void gameUdp(QTextStream &out, qint64 now)
    {
        GamePath::UdpReport report;
        const auto status = GamePath::readUdp(report);
        out << " gameUdp=" << status;
        if (status == ERROR_SUCCESS) {
            out << ',' << report.tick << ',' << report.lost;
            for (const auto &d : { report.received, report.sent }) {
                const qint64 last = qint64(d.lastMs) - 11644473600000LL;
                out << ',' << d.packets << ',' << d.bytes << ',' << (d.lastMs ? qMax<qint64>(0, now - last) : -1) << ','
                    << d.maxGapMs;
            }
            out << " udpPath=";
            for (const auto &d : { report.received, report.sent })
                out << d.interfaceIndex << ',' << d.changes << ',' << d.large << ',' << d.exact1404 << ',' << d.maxSize
                    << ',' << d.gaps << ',';
            out << report.dropStatus << ',' << report.transportDrops << ',' << report.transportReason << ','
                << report.networkDrops << ',' << report.networkReason << ',' << report.networkInterface << ','
                << report.systemDrops;
            if (report.pathStatus != ERROR_NOT_READY)
                out << " udpMtu=" << report.pathStatus << ',' << report.pathMtu;
        }
        for (const auto family : { AF_INET, AF_INET6 }) {
            MIB_IPSTATS ip { };
            if (GetIpStatisticsEx(&ip, family) == NO_ERROR)
                out << (family == AF_INET ? " frag4=" : " frag6=") << ip.dwFragFails << ',' << ip.dwReasmFails << ','
                    << ip.dwReasmReqds << ',' << ip.dwReasmOks << ',' << ip.dwFragOks;
            MIB_UDPSTATS stats { };
            out << (family == AF_INET ? " udp4=" : " udp6=");
            const auto result = GetUdpStatisticsEx(&stats, family);
            if (result == NO_ERROR)
                out << stats.dwInDatagrams << ',' << stats.dwOutDatagrams << ',' << stats.dwInErrors << ','
                    << stats.dwNoPorts;
            else
                out << "error-" << result;
        }
    }

    void appendRecord(const QDateTime &now, const QByteArray &record)
    {
        const auto root = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
        if (root.isEmpty())
            return;
        QDir dir(root + QStringLiteral("/AWGConnect/Diagnostics/Network"));
        const QString pattern = QStringLiteral("yyyyMMddHH");
        const QString hour = now.toString(pattern);
        static QString lastHour;
        if (lastHour != hour) {
            if (!dir.mkpath(QStringLiteral(".")))
                return;
            const auto oldest = now.addSecs(-48 * 3600).toString(pattern);
            for (const auto &name :
                 dir.entryList({ QStringLiteral("awg-??????????.log") }, QDir::Files | QDir::NoSymLinks)) {
                const auto stamp = name.mid(4, 10);
                if (stamp < oldest || stamp > hour)
                    dir.remove(name);
            }
            lastHour = hour;
        }
        QFile file(dir.filePath(QStringLiteral("awg-%1.log").arg(hour)));
        if (file.size() + record.size() <= 1024 * 1024 && file.open(QIODevice::Append))
            file.write(record);
    }
}

int ConnectionDiagnostics::sample()
{
    static const auto started = GetTickCount64();
    static quint64 nextScan = 0;
    static std::vector<DWORD> games;
    const auto tick = GetTickCount64();
    if (tick >= nextScan) {
        games = GamePath::gameProcesses();
        nextScan = tick + 5000;
    }
    const auto now = QDateTime::currentDateTimeUtc();
    QString line;
    QTextStream out(&line);
    out << now.toString(Qt::ISODateWithMs) << " build=" << AWG_CONNECT_VERSION << " uptime=" << tick
        << " state=" << state.load() << " ipc=" << replica.load();
    auto manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (manager) {
        out << " service=";
        serviceStatus(out, manager, L"AmneziaVPN-service");
        out << " tunnel=";
        serviceStatus(out, manager, L"AmneziaWGTunnel$AmneziaVPN");
        CloseServiceHandle(manager);
    } else {
        out << " scmError=" << GetLastError();
    }
    network(out, !games.empty());
    if (!games.empty()) {
        gameUdp(out, now.toMSecsSinceEpoch());
        const GamePath::Snapshot snapshot(games, false);
        out << " wow=" << games.size() << ',' << snapshot.ipv4 << ',' << snapshot.ipv6;
        MIB_UNICASTIPADDRESS_TABLE *addresses = nullptr;
        GetUnicastIpAddressTable(AF_UNSPEC, &addresses);
        for (const auto &s : snapshot.samples) {
            ULONG index = 0;
            for (ULONG i = 0; addresses && i < addresses->NumEntries; ++i) {
                const auto &row = addresses->Table[i];
                if (row.Address.si_family != s.local.si_family)
                    continue;
                if (s.local.si_family == AF_INET
                            ? row.Address.Ipv4.sin_addr.s_addr == s.local.Ipv4.sin_addr.s_addr
                            : IN6_ARE_ADDR_EQUAL(&row.Address.Ipv6.sin6_addr, &s.local.Ipv6.sin6_addr)) {
                    index = row.InterfaceIndex;
                    break;
                }
            }
            out << " flow=" << index << ',' << s.localPort << ',' << s.remotePort << ',' << s.status << ','
                << int(s.enabled);
            if (s.enabled) {
                const auto &p = s.stats;
                out << ',' << p.CountRtt << ',' << p.SampleRtt << ',' << p.SmoothedRtt << ',' << p.MaxRtt << ','
                    << p.PktsRetrans << ',' << p.Timeouts << ',' << p.DupAcksIn << ',' << p.CurRto;
            }
            out << " transfer=" << s.localPort << ',' << s.dataStatus << ',' << int(s.dataEnabled);
            if (s.dataEnabled)
                out << ',' << s.data.DataBytesIn << ',' << s.data.DataBytesOut << ',' << s.data.ThruBytesAcked;
        }
        if (addresses)
            FreeMibTable(addresses);
    }
    out << '\n';
    out.flush();
    const auto record = line.toUtf8();
    appendRecord(now, record);
    const int interval = !games.empty() || tick - started < 180000 ? 2000 : 5000;
    return qMax(interval, int(record.size()) * 4);
}
