#include "../platforms/windows/daemon/windowsuapipipe.h"

#include <Windows.h>

#include <iostream>
#include <string_view>
#include <thread>
#include <utility>

namespace
{
    enum class Response {
        Complete,
        Truncated,
        Silent,
        Delayed
    };

    bool checkExchange(Response response)
    {
        const std::wstring pipeName = LR"(\\.\pipe\awg-uapi-test-)" + std::to_wstring(GetCurrentProcessId()) + L"-"
                + std::to_wstring(static_cast<int>(response));
        const HANDLE server =
                CreateNamedPipeW(pipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                 PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr);
        if (server == INVALID_HANDLE_VALUE) {
            return false;
        }

        // Split the end marker across the client's 512-byte reads.
        const std::string reply = std::string(503, 'x') + "\nerrno=0";
        bool requestValid = false;
        std::thread tunnel([&] {
            if (ConnectNamedPipe(server, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
                char request[64];
                DWORD received = 0;
                requestValid = ReadFile(server, request, sizeof(request), &received, nullptr)
                        && std::string_view(request, received) == "get=1\n\n";
                if (requestValid && response != Response::Silent) {
                    if (response == Response::Delayed) {
                        Sleep(250);
                    }
                    const std::string firstChunk = reply + '\n';
                    DWORD written = 0;
                    WriteFile(server, firstChunk.data(), static_cast<DWORD>(firstChunk.size()), &written, nullptr);
                    if (response == Response::Delayed) {
                        Sleep(250);
                    }
                    if (response != Response::Truncated) {
                        WriteFile(server, "\n", 1, &written, nullptr);
                    }
                    FlushFileBuffers(server);
                } else if (requestValid) {
                    Sleep(1000);
                }
            }
            CloseHandle(server);
        });

        const auto start = GetTickCount64();
        const auto result = exchangeWindowsUapiCommand(pipeName.c_str(), "get=1", 400);
        const auto duration = GetTickCount64() - start;
        tunnel.join();
        return requestValid && result == (response == Response::Complete ? reply : "") && duration < 900;
    }
}

int main()
{
    using ResponseCase = std::pair<Response, std::string_view>;
    for (const auto &[response, description] :
         { ResponseCase { Response::Complete, "complete reply" },
           ResponseCase { Response::Truncated, "truncated reply" }, ResponseCase { Response::Silent, "silent tunnel" },
           ResponseCase { Response::Delayed, "delayed end marker" } }) {
        if (!checkExchange(response)) {
            std::cerr << "Failed: " << description << '\n';
            return 1;
        }
    }
    std::cout << "All four tunnel pipe cases passed\n";
    return 0;
}
