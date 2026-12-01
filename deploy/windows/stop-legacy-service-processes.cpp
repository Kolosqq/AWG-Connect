// clang-format off
#include <windows.h>
#include <tlhelp32.h>
// clang-format on

#include <memory>
#include <string>

namespace
{
    using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

    bool samePath(const wchar_t *left, const wchar_t *right)
    {
        return CompareStringOrdinal(left, -1, right, -1, TRUE) == CSTR_EQUAL;
    }

    std::wstring imagePath(HANDLE process)
    {
        std::wstring path(32768, L'\0');
        auto length = static_cast<DWORD>(path.size());
        if (!QueryFullProcessImageNameW(process, 0, path.data(), &length)) {
            return { };
        }
        path.resize(length);
        return path;
    }

    bool isSystemProcess(HANDLE process)
    {
        HANDLE token = nullptr;
        if (!OpenProcessToken(process, TOKEN_QUERY, &token)) {
            return false;
        }
        const Handle tokenHandle(token, CloseHandle);
        alignas(TOKEN_USER) BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
        DWORD length = 0;
        return GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &length)
                && IsWellKnownSid(reinterpret_cast<TOKEN_USER *>(buffer)->User.Sid, WinLocalSystemSid);
    }

    bool isServiceManager(DWORD pid, const std::wstring &systemServiceManager)
    {
        const Handle parent(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), CloseHandle);
        return parent && samePath(imagePath(parent.get()).c_str(), systemServiceManager.c_str());
    }

    void enableProcessAccessPrivilege()
    {
        HANDLE token = nullptr;
        LUID privilege { };
        if (!LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &privilege)
            || !OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) {
            return;
        }
        const Handle tokenHandle(token, CloseHandle);
        TOKEN_PRIVILEGES privileges { };
        privileges.PrivilegeCount = 1;
        privileges.Privileges[0].Luid = privilege;
        privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(token, FALSE, &privileges, 0, nullptr, nullptr);
    }
}

int wmain(int argc, wchar_t **argv)
{
    if (argc != 2) {
        return ERROR_INVALID_PARAMETER;
    }
    const wchar_t *const installedImage = argv[1];
    wchar_t systemDirectory[MAX_PATH];
    const UINT length = GetSystemDirectoryW(systemDirectory, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return ERROR_BAD_PATHNAME;
    }
    const std::wstring serviceManager = std::wstring(systemDirectory, length) + L"\\services.exe";
    enableProcessAccessPrivilege();
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return GetLastError();
    }
    const Handle snapshotHandle(snapshot, CloseHandle);
    PROCESSENTRY32W entry { };
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snapshot, &entry)) {
        return GetLastError();
    }
    do {
        if (!samePath(entry.szExeFile, L"AmneziaVPN-service.exe")
            || !isServiceManager(entry.th32ParentProcessID, serviceManager)) {
            continue;
        }
        const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, entry.th32ProcessID),
                             CloseHandle);
        if (!process) {
            const DWORD error = GetLastError();
            if (error == ERROR_INVALID_PARAMETER) {
                continue;
            }
            return static_cast<int>(0x10000 | error);
        }
        if (!samePath(imagePath(process.get()).c_str(), installedImage) || !isSystemProcess(process.get())) {
            continue;
        }
        // SCM can report Stopped before the legacy tunnel process exits.
        const DWORD wait = WaitForSingleObject(process.get(), 3000);
        if (wait == WAIT_OBJECT_0) {
            continue;
        }
        if (wait != WAIT_TIMEOUT) {
            return static_cast<int>(0x20000 | GetLastError());
        }
        const Handle termination(OpenProcess(PROCESS_TERMINATE, FALSE, entry.th32ProcessID), CloseHandle);
        DWORD terminateError = ERROR_SUCCESS;
        if (!termination || !TerminateProcess(termination.get(), ERROR_PROCESS_ABORTED)) {
            terminateError = GetLastError();
        }
        if (terminateError != ERROR_SUCCESS && WaitForSingleObject(process.get(), 0) != WAIT_OBJECT_0) {
            return static_cast<int>(0x30000 | terminateError);
        }
        if (WaitForSingleObject(process.get(), 5000) != WAIT_OBJECT_0) {
            return ERROR_TIMEOUT;
        }
    } while (Process32NextW(snapshot, &entry));
    return GetLastError() == ERROR_NO_MORE_FILES ? ERROR_SUCCESS : GetLastError();
}
