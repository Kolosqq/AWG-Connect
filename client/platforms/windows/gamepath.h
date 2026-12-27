#pragma once

// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
// clang-format on
#include <algorithm>
#include <type_traits>
#include <vector>

namespace GamePath
{
    inline std::vector<DWORD> gameProcesses()
    {
        std::vector<DWORD> result;
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE)
            return result;
        PROCESSENTRY32W entry { };
        entry.dwSize = sizeof(entry);
        for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry)) {
            if (!_wcsicmp(entry.szExeFile, L"Wow.exe") || !_wcsicmp(entry.szExeFile, L"WowClassic.exe"))
                result.push_back(entry.th32ProcessID);
        }
        CloseHandle(snapshot);
        return result;
    }

    struct Sample
    {
        DWORD localPort;
        DWORD remotePort;
        DWORD status;
        bool enabled;
        TCP_ESTATS_PATH_ROD_v0 stats;
        SOCKADDR_INET local;
        DWORD dataStatus;
        bool dataEnabled;
        TCP_ESTATS_DATA_ROD_v0 data;
    };

    template<class Table, class ReadTable, class GetStats, class SetStats>
    DWORD collect(const std::vector<DWORD> &games, bool enable, std::vector<Sample> &samples, ReadTable readTable,
                  GetStats getStats, SetStats setStats)
    {
        std::vector<unsigned char> storage(32768);
        ULONG bytes = static_cast<ULONG>(storage.size());
        auto table = reinterpret_cast<Table *>(storage.data());
        DWORD status = readTable(table, &bytes, FALSE);
        if (status == ERROR_INSUFFICIENT_BUFFER && bytes <= 16 * 1024 * 1024) {
            storage.resize(bytes);
            table = reinterpret_cast<Table *>(storage.data());
            status = readTable(table, &bytes, FALSE);
        }
        if (status != NO_ERROR)
            return status;

        constexpr bool ipv4 = std::is_same_v<Table, MIB_TCPTABLE2>;
        for (DWORD i = 0; i < table->dwNumEntries && samples.size() < 16; ++i) {
            const auto &source = table->table[i];
            if (std::find(games.begin(), games.end(), source.dwOwningPid) == games.end())
                continue;
            std::conditional_t<ipv4, MIB_TCPROW, MIB_TCP6ROW> row { };
            if constexpr (ipv4) {
                if (source.dwState != MIB_TCP_STATE_ESTAB || (ntohl(source.dwRemoteAddr) >> 24) == 127)
                    continue;
                row.dwState = source.dwState;
                row.dwLocalAddr = source.dwLocalAddr;
                row.dwRemoteAddr = source.dwRemoteAddr;
            } else {
                if (source.State != MIB_TCP_STATE_ESTAB || IN6_IS_ADDR_LOOPBACK(&source.RemoteAddr))
                    continue;
                row.State = MIB_TCP_STATE_ESTAB;
                row.LocalAddr = source.LocalAddr;
                row.RemoteAddr = source.RemoteAddr;
                row.dwLocalScopeId = source.dwLocalScopeId;
                row.dwRemoteScopeId = source.dwRemoteScopeId;
            }
            row.dwLocalPort = source.dwLocalPort;
            row.dwRemotePort = source.dwRemotePort;
            Sample sample { };
            sample.localPort = ntohs(static_cast<u_short>(row.dwLocalPort));
            sample.remotePort = ntohs(static_cast<u_short>(row.dwRemotePort));
            if constexpr (ipv4) {
                sample.local.Ipv4.sin_family = AF_INET;
                sample.local.Ipv4.sin_addr.s_addr = row.dwLocalAddr;
            } else {
                sample.local.Ipv6.sin6_family = AF_INET6;
                sample.local.Ipv6.sin6_addr = row.LocalAddr;
            }
            TCP_ESTATS_PATH_RW_v0 options { };
            auto rw = reinterpret_cast<PUCHAR>(&options);
            sample.status = getStats(&row, TcpConnectionEstatsPath, rw, 0, sizeof(options), nullptr, 0, 0,
                                     reinterpret_cast<PUCHAR>(&sample.stats), 0, sizeof(sample.stats));
            sample.enabled = sample.status == NO_ERROR && options.EnableCollection;
            if (enable && sample.status == NO_ERROR && !sample.enabled) {
                options.EnableCollection = TRUE;
                sample.status = setStats(&row, TcpConnectionEstatsPath, rw, 0, sizeof(options), 0);
            }
            TCP_ESTATS_DATA_RW_v0 transfer { };
            auto dataRw = reinterpret_cast<PUCHAR>(&transfer);
            sample.dataStatus = getStats(&row, TcpConnectionEstatsData, dataRw, 0, sizeof(transfer), nullptr, 0, 0,
                                         reinterpret_cast<PUCHAR>(&sample.data), 0, sizeof(sample.data));
            sample.dataEnabled = sample.dataStatus == NO_ERROR && transfer.EnableCollection;
            if (enable && sample.dataStatus == NO_ERROR && !sample.dataEnabled) {
                transfer.EnableCollection = TRUE;
                sample.dataStatus = setStats(&row, TcpConnectionEstatsData, dataRw, 0, sizeof(transfer), 0);
            }
            samples.push_back(sample);
        }
        return NO_ERROR;
    }

    struct Snapshot
    {
        std::vector<Sample> samples;
        DWORD ipv4;
        DWORD ipv6;
        Snapshot(const std::vector<DWORD> &games, bool enable)
        {
            ipv4 = collect<MIB_TCPTABLE2>(games, enable, samples, GetTcpTable2, GetPerTcpConnectionEStats,
                                          SetPerTcpConnectionEStats);
            ipv6 = collect<MIB_TCP6TABLE2>(games, enable, samples, GetTcp6Table2, GetPerTcp6ConnectionEStats,
                                           SetPerTcp6ConnectionEStats);
        }
    };
}
