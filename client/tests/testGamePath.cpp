#include "../platforms/windows/gameudptrace.h"
#include <cstdio>

static bool testRecords()
{
    GamePath::UdpReport report;
    std::vector<DWORD> games { 71 };
    DWORD data[12] { 72, 80 };
    EVENT_RECORD event { };
    event.EventHeader.ProviderId = GamePath::networkProvider;
    event.UserData = data;
    event.UserDataLength = sizeof(data);
    auto &id = event.EventHeader.EventDescriptor.Id;
    id = 43;
    event.EventHeader.TimeStamp.QuadPart = 10000000;
    GamePath::countUdp(report, games, event);
    data[0] = 71;
    data[2] = 127;
    GamePath::countUdp(report, games, event);
    data[2] = 0;
    GamePath::countUdp(report, games, event);
    event.EventHeader.TimeStamp.QuadPart += 11760000;
    id = 59;
    GamePath::countUdp(report, games, event);
    id = 58;
    GamePath::countUdp(report, games, event);
    id = 42;
    GamePath::countUdp(report, games, event);
    id = 10;
    GamePath::countUdp(report, games, event);
    id = 43;
    event.UserDataLength = 7;
    GamePath::countUdp(report, games, event);
    return report.received.packets == 2 && report.received.bytes == 160 && report.received.maxGapMs == 1176
            && report.sent.packets == 2 && report.sent.bytes == 160;
}

// Isolated Windows CI only. Both ends belong to this process on the runner's own NIC.
int main(int argc, char **argv)
{
    if (!testRecords())
        return 10;
    if (argc == 1)
        return 0;
    WSADATA data { };
    if (argc != 2 || WSAStartup(MAKEWORD(2, 2), &data))
        return 1;
    sockaddr_in address { };
    address.sin_family = AF_INET;
    if (inet_pton(AF_INET, argv[1], &address.sin_addr) != 1)
        return 2;
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int length = sizeof(address);
    auto endpoint = reinterpret_cast<sockaddr *>(&address);
    if (bind(listener, endpoint, length) || getsockname(listener, endpoint, &length) || listen(listener, 1))
        return 3;
    SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (connect(client, endpoint, length))
        return 4;
    SOCKET server = accept(listener, nullptr, nullptr);
    const std::vector<DWORD> owner { GetCurrentProcessId() };
    const GamePath::Snapshot initial(owner, true);
    if (initial.samples.size() != 2)
        return 5;
    char byte = 'x';
    if (send(client, &byte, 1, 0) != 1 || recv(server, &byte, 1, 0) != 1)
        return 6;
    const GamePath::Snapshot sample(owner, false);
    if (sample.samples.size() != 2 || !sample.samples.front().enabled || !sample.samples.back().enabled)
        return 7;
    if (!sample.samples.front().dataEnabled || !sample.samples.back().dataEnabled
        || sample.samples.front().data.DataBytesIn + sample.samples.back().data.DataBytesIn == 0)
        return 8;
    closesocket(client);
    closesocket(server);
    closesocket(listener);
    GamePath::UdpTrace trace;
    trace.sample(owner);
    GamePath::UdpReport report;
    if (auto status = GamePath::readUdp(report)) {
        std::printf("UDP start error %lu\n", status);
        return 11;
    }
    SOCKET receiver = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    SOCKET sender = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    address.sin_port = 0;
    DWORD timeout = 1000;
    if (bind(receiver, endpoint, length) || getsockname(receiver, endpoint, &length)
        || setsockopt(receiver, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char *>(&timeout), sizeof(timeout)))
        return 12;
    for (int i = 0; i < 32; ++i) {
        if (sendto(sender, &byte, 1, 0, endpoint, length) != 1 || recv(receiver, &byte, 1, 0) != 1)
            return 13;
        Sleep(10);
    }
    Sleep(2200);
    trace.sample(owner);
    const auto result = GamePath::readUdp(report);
    std::printf("UDP status=%lu sent=%llu received=%llu lost=%lu\n", result, report.sent.packets,
                report.received.packets, report.lost);
    if (result || !report.sent.packets || !report.received.packets || report.lost)
        return 14;
    trace.sample({ });
    if (GamePath::readUdp(report) == ERROR_SUCCESS)
        return 15;
    closesocket(receiver);
    closesocket(sender);
    WSACleanup();
    return 0;
}
