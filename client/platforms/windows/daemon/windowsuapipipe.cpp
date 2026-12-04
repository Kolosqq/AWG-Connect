#include "windowsuapipipe.h"

#include <Windows.h>

#include <limits>
#include <memory>

namespace
{
    DWORD remainingTime(ULONGLONG deadline)
    {
        const auto now = GetTickCount64();
        return now < deadline ? static_cast<DWORD>(deadline - now) : 0;
    }

    bool finishPipeIo(HANDLE pipe, OVERLAPPED &operation, BOOL completed, DWORD &transferred, ULONGLONG deadline)
    {
        if (!completed && GetLastError() != ERROR_IO_PENDING) {
            return false;
        }

        if (GetOverlappedResultEx(pipe, &operation, &transferred, remainingTime(deadline), FALSE)) {
            return true;
        }

        const DWORD error = GetLastError();
        if (error == WAIT_TIMEOUT || error == ERROR_IO_INCOMPLETE) {
            CancelIoEx(pipe, &operation);
            // The buffers and OVERLAPPED must outlive cancellation completion.
            GetOverlappedResult(pipe, &operation, &transferred, TRUE);
        }
        return false;
    }
}

std::string exchangeWindowsUapiCommand(const wchar_t *pipeName, std::string command, unsigned int timeoutMs)
{
    const auto deadline = GetTickCount64() + timeoutMs;
    HANDLE handle;
    while (true) {
        handle = CreateFileW(pipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED,
                             nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
            break;
        }
        if (GetLastError() != ERROR_PIPE_BUSY) {
            return { };
        }
        const auto remaining = remainingTime(deadline);
        if (!remaining || !WaitNamedPipeW(pipeName, remaining)) {
            return { };
        }
    }
    const std::unique_ptr<void, decltype(&CloseHandle)> pipe(handle, CloseHandle);
    const std::unique_ptr<void, decltype(&CloseHandle)> event(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
    if (!event) {
        return { };
    }

    while (command.size() < 2 || command.compare(command.size() - 2, 2, "\n\n") != 0) {
        command += '\n';
    }
    if (command.size() > (std::numeric_limits<DWORD>::max)()) {
        return { };
    }
    DWORD written = 0;
    OVERLAPPED writeOperation { };
    writeOperation.hEvent = event.get();
    const auto size = static_cast<DWORD>(command.size());
    const BOOL wrote = WriteFile(pipe.get(), command.data(), size, nullptr, &writeOperation);
    if (!finishPipeIo(pipe.get(), writeOperation, wrote, written, deadline) || written != size) {
        return { };
    }

    std::string reply;
    while (GetTickCount64() < deadline) {
        char buffer[512];
        DWORD read = 0;
        OVERLAPPED readOperation { };
        readOperation.hEvent = event.get();
        const BOOL received = ReadFile(pipe.get(), buffer, sizeof(buffer), nullptr, &readOperation);
        if (!finishPipeIo(pipe.get(), readOperation, received, read, deadline) || read == 0) {
            return { };
        }

        const auto searchFrom = reply.empty() ? 0 : reply.size() - 1;
        reply.append(buffer, read);
        const auto end = reply.find("\n\n", searchFrom);
        if (end != std::string::npos) {
            reply.resize(end);
            return reply;
        }
    }

    return { };
}
