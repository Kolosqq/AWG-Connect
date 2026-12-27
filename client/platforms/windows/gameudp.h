#pragma once

#include "gamepath.h"

namespace GamePath
{
    inline constexpr wchar_t udpKey[] = L"SOFTWARE\\AWGConnectGameUdpV1";

    struct Direction
    {
        ULONGLONG packets = 0;
        ULONGLONG bytes = 0;
        ULONGLONG lastMs = 0;
        ULONGLONG maxGapMs = 0;

        void add(ULONGLONG ms, DWORD size)
        {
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
