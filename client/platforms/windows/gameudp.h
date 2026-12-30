#pragma once

#include "gamepath.h"

namespace GamePath
{
    inline constexpr wchar_t udpKey[] = L"SOFTWARE\\AWGConnectGameUdpV2";

    struct Direction
    {
        ULONGLONG packets = 0;
        ULONGLONG bytes = 0;
        ULONGLONG lastMs = 0;
        ULONGLONG maxGapMs = 0;
        DWORD interfaceIndex = 0;
        DWORD changes = 0;
        DWORD large = 0;
        DWORD exact1404 = 0;
        DWORD maxSize = 0;
        DWORD gaps = 0;

        void add(ULONGLONG ms, DWORD size, DWORD index)
        {
            if (packets && interfaceIndex != index)
                ++changes;
            interfaceIndex = index;
            large += size >= 1376;
            exact1404 += size == 1404;
            maxSize = (std::max)(maxSize, size);
            if (lastMs && ms > lastMs + 1000)
                ++gaps;
            ++packets;
            bytes += size;
            if (lastMs && ms > lastMs)
                maxGapMs = (std::max)(maxGapMs, ms - lastMs);
            lastMs = (std::max)(ms, lastMs);
        }
    };

    struct UdpReport
    {
        ULONGLONG tick = 0;
        DWORD status = ERROR_NOT_READY;
        DWORD lost = 0;
        Direction received;
        Direction sent;
        DWORD dropStatus = ERROR_NOT_READY;
        DWORD transportDrops = 0;
        DWORD transportReason = 0;
        DWORD networkDrops = 0;
        DWORD networkReason = 0;
        DWORD networkInterface = 0;
        DWORD systemDrops = 0;
        DWORD pathStatus = ERROR_NOT_READY;
        DWORD pathMtu = 0;
    };

    inline DWORD readUdp(UdpReport &report)
    {
        DWORD size = sizeof(report);
        const auto result =
                RegGetValueW(HKEY_LOCAL_MACHINE, udpKey, L"Sample", RRF_RT_REG_BINARY, nullptr, &report, &size);
        if (result != ERROR_SUCCESS)
            return result;
        if (size != sizeof(report) || GetTickCount64() - report.tick > 6000)
            return ERROR_INVALID_DATA;
        return report.status;
    }
}
