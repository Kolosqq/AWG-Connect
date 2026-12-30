#pragma once
#include "gameudp.h"
#include <array>
#include <cstring>

namespace GamePath
{
    inline constexpr GUID dropProvider { 0x2f07e2ee, 0x15db, 0x40f1, { 0x90, 0xef, 0x9d, 0x7b, 0xa2, 0x82, 0x18, 0x8a } };

    // Short-lived socket tuples stay in service memory. Only counts and reason codes reach the client.
    struct UdpPaths
    {
        struct Pair
        {
            BYTE local[16], remote[16], ports[4];
            unsigned width;
            ULONGLONG time, lastSend;
        };
        std::array<Pair, 16> recent { };
        std::vector<MIB_UNICASTIPADDRESS_ROW> addresses;
        ULONGLONG nextRefresh = 0;

        void refresh(ULONGLONG now)
        {
            if (now < nextRefresh)
                return;
            nextRefresh = now + 10000;
            MIB_UNICASTIPADDRESS_TABLE *table = nullptr;
            addresses.clear();
            if (GetUnicastIpAddressTable(AF_UNSPEC, &table) == NO_ERROR) {
                addresses.assign(table->Table, table->Table + table->NumEntries);
                FreeMibTable(table);
            }
        }

        DWORD observe(const BYTE *data, unsigned width, bool rx, ULONGLONG time)
        {
            const auto local = data + (rx ? 0 : width);
            const auto remote = data + (rx ? width : 0);
            const auto ports = data + width * 2;
            BYTE key[4];
            std::memcpy(key, ports + (rx ? 0 : 2), 2);
            std::memcpy(key + 2, ports + (rx ? 2 : 0), 2);
            Pair *slot = &recent.front();
            bool match = false;
            for (auto &p : recent) {
                if (p.width == width && !std::memcmp(p.ports, key, 4) && !std::memcmp(local, p.local, width)
                    && !std::memcmp(remote, p.remote, width)) {
                    slot = &p;
                    match = true;
                    break;
                }
                if (p.time < slot->time)
                    slot = &p;
            }
            if (!match)
                slot->lastSend = 0;
            std::memcpy(slot->local, local, width);
            std::memcpy(slot->remote, remote, width);
            std::memcpy(slot->ports, key, 4);
            slot->width = width;
            slot->time = time;
            if (!rx)
                slot->lastSend = time;
            DWORD index = 0;
            for (const auto &row : addresses) {
                const auto &a = row.Address;
                if ((width == 4 && a.si_family == AF_INET && !std::memcmp(local, &a.Ipv4.sin_addr, 4))
                    || (width == 16 && a.si_family == AF_INET6 && !std::memcmp(local, &a.Ipv6.sin6_addr, 16))) {
                    if (index && index != row.InterfaceIndex)
                        return 0;
                    index = row.InterfaceIndex;
                }
            }
            return index;
        }

        // Query the cached path off the event callback. No packets are sent.
        void checkPath(UdpReport &copy) const
        {
            if (!copy.sent.lastMs || !copy.sent.interfaceIndex)
                return;
            for (const auto &p : recent) {
                if (!p.width || p.lastSend != copy.sent.lastMs)
                    continue;
                MIB_IPPATH_TABLE *table = nullptr;
                copy.pathStatus = GetIpPathTable(p.width == 4 ? AF_INET : AF_INET6, &table);
                if (copy.pathStatus != NO_ERROR)
                    return;
                copy.pathStatus = ERROR_NOT_FOUND;
                for (ULONG i = 0; i < table->NumEntries; i++) {
                    const auto &row = table->Table[i];
                    const auto offset =
                            p.width == 4 ? offsetof(sockaddr_in, sin_addr) : offsetof(sockaddr_in6, sin6_addr);
                    if (row.InterfaceIndex == copy.sent.interfaceIndex
                        && !std::memcmp(reinterpret_cast<const BYTE *>(&row.Source) + offset, p.local, p.width)
                        && !std::memcmp(reinterpret_cast<const BYTE *>(&row.Destination) + offset, p.remote, p.width)) {
                        copy.pathStatus = NO_ERROR;
                        copy.pathMtu = row.PathMtu;
                        break;
                    }
                }
                FreeMibTable(table);
                return;
            }
        }

        struct Reader
        {
            const BYTE *data;
            unsigned left;
            const BYTE *take(unsigned n)
            {
                if (n > left) {
                    left = 0;
                    return nullptr;
                }
                auto start = data;
                data += n;
                left -= n;
                return start;
            }
            bool word(DWORD &value)
            {
                auto p = take(4);
                if (!p)
                    return false;
                std::memcpy(&value, p, 4);
                return true;
            }
            const BYTE *field(DWORD expected)
            {
                DWORD length;
                return word(length) && length == expected ? take(length) : nullptr;
            }
            bool skip()
            {
                DWORD length;
                return word(length) && take(length);
            }
        };

        // Microsoft-Windows-TCPIP 1214 has both socket addresses. 1215 may only identify an IP pair.
        void drop(UdpReport &report, unsigned id, unsigned version, const BYTE *data, unsigned size, ULONGLONG time) const
        {
            if (!data || !((id == 1214 && version == 0) || (id == 1215 && version <= 2)))
                return;
            Reader r { data, size };
            DWORD proto, family, reason, count, index = 0;
            if (!r.word(proto) || !r.word(family) || (family != AF_INET && family != AF_INET6))
                return;
            const auto width = family == AF_INET ? 4u : 16u;
            const BYTE *a, *b;
            BYTE ports[4] { };
            if (id == 1214) {
                if (proto != IPPROTO_UDP)
                    return;
                auto len = width == 4 ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
                a = r.field(len);
                b = r.field(len);
                if (!a || !b || !r.word(reason) || !r.word(count))
                    return;
                std::memcpy(ports, a + 2, 2);
                std::memcpy(ports + 2, b + 2, 2);
                a += width == 4 ? 4 : 8;
                b += width == 4 ? 4 : 8;
            } else {
                a = r.take(4);
                b = r.take(4);
                if (width == 16) {
                    a = r.field(16);
                    b = r.field(16);
                } else if (!r.skip() || !r.skip())
                    return;
                DWORD ip;
                if (!a || !b || !r.word(reason) || !r.word(count) || !r.word(ip) || ip != IPPROTO_UDP)
                    return;
                if (version && (!r.skip() || !r.skip() || !r.word(index)))
                    return;
            }
            report.systemDrops += count;
            for (const auto &p : recent) {
                if (p.width != width || time > p.time + 30000 || p.time > time + 1000)
                    continue;
                const bool forward = !std::memcmp(a, p.local, width) && !std::memcmp(b, p.remote, width);
                if (id == 1214) {
                    if (!forward || std::memcmp(ports, p.ports, 4))
                        continue;
                    report.transportDrops += count;
                    report.transportReason = reason;
                } else {
                    if (!forward && (std::memcmp(b, p.local, width) || std::memcmp(a, p.remote, width)))
                        continue;
                    report.networkDrops += count;
                    report.networkReason = reason;
                    report.networkInterface = index;
                }
                break;
            }
        }
    };
}
