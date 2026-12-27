#include "../platforms/windows/daemon/splitdriverrequest.h"

#include <iostream>
#include <thread>

using namespace std::chrono_literals;

namespace
{
    constexpr DWORD apply = 1;
    constexpr DWORD clear = 2;
    constexpr DWORD readPipe = 3;
    constexpr DWORD fail = 4;
    std::atomic<int> clears { 0 };
    std::atomic<bool> failClear { false };
    std::atomic<bool> copied { false };
    std::atomic<bool> cancelled { false };

    BOOL WINAPI control(HANDLE handle, DWORD code, void *input, DWORD size, void *, DWORD, DWORD *bytes, OVERLAPPED *)
    {
        if (code == clear) {
            ++clears;
            if (failClear) {
                SetLastError(ERROR_ACCESS_DENIED);
                return FALSE;
            }
            return TRUE;
        }
        if (code == readPipe) {
            char byte;
            const BOOL ok = ReadFile(handle, &byte, 1, bytes, nullptr);
            cancelled = !ok && GetLastError() == ERROR_OPERATION_ABORTED;
            return ok;
        }
        if (code == fail) {
            SetLastError(ERROR_INVALID_DATA);
            return FALSE;
        }
        if (WaitForSingleObject(handle, 3000) != WAIT_OBJECT_0)
            return FALSE;
        copied = size == 1 && *static_cast<unsigned char *>(input) == 42;
        return TRUE;
    }

    bool recovered(const SplitDriverRequest &request)
    {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!request.ready() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(5ms);
        return request.ready();
    }
}

int main()
{
    SplitDriverRequest request(clear, control);
    HANDLE event = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    unsigned char value = 42;
    if (!event || request.submit(event, apply, &value, 1, 1s) != ERROR_SUCCESS || !copied || clears != 0)
        return 1;
    if (request.submit(event, fail, nullptr, 0, 1s) != ERROR_INVALID_DATA || !request.ready())
        return 2;

    ResetEvent(event);
    copied = false;
    const auto before = std::chrono::steady_clock::now();
    if (request.submit(event, apply, &value, 1, 150ms) != ERROR_TIMEOUT || request.ready()
        || std::chrono::steady_clock::now() - before > 1s)
        return 3;
    value = 0;
    if (request.submit(event, clear, nullptr, 0, 1s) != ERROR_BUSY
        || request.submit(event, apply, &value, 1, 1s) != ERROR_BUSY || clears != 0)
        return 4;
    SetEvent(event);
    if (!recovered(request) || !copied || clears != 1)
        return 5;

    failClear = true;
    if (request.submit(event, clear, nullptr, 0, 1s) != ERROR_ACCESS_DENIED || request.ready()
        || request.submit(event, apply, &value, 1, 1s) != ERROR_BUSY)
        return 6;
    failClear = false;
    if (request.submit(event, clear, nullptr, 0, 1s) != ERROR_SUCCESS || !request.ready())
        return 7;

    HANDLE reader, writer;
    if (!CreatePipe(&reader, &writer, nullptr, 0))
        return 8;
    if (request.submit(reader, readPipe, nullptr, 0, 250ms) != ERROR_TIMEOUT || !recovered(request) || !cancelled)
        return 9;
    CloseHandle(reader);
    CloseHandle(writer);

    ResetEvent(event);
    const int previous = clears;
    {
        SplitDriverRequest abandoned(clear, control);
        if (abandoned.submit(event, apply, &value, 1, 100ms) != ERROR_TIMEOUT)
            return 10;
    }
    SetEvent(event);
    CloseHandle(event);
    for (int i = 0; i < 200 && clears == previous; ++i)
        std::this_thread::sleep_for(5ms);
    if (clears != previous + 1)
        return 11;
    std::cout << "Split driver timeout, cancellation, late cleanup and recovery passed\n";
    return 0;
}
