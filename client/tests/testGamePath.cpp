#include "../platforms/windows/gamepath.h"

// Isolated Windows CI only. Both ends belong to this process on the runner's own NIC.
int main(int argc, char **argv)
{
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
    closesocket(client);
    closesocket(server);
    closesocket(listener);
    WSACleanup();
    return 0;
}
