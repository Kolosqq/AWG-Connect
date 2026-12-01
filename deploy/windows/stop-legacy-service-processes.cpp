// clang-format off
#include <windows.h>
#include <msiquery.h>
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

    class ProcessAccessPrivilege
    {
    public:
        ProcessAccessPrivilege()
        {
            HANDLE token = nullptr;
            LUID privilege { };
            if (!LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &privilege)
                || !OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
                status = GetLastError();
                return;
            }
            m_token.reset(token);
            TOKEN_PRIVILEGES requested { };
            requested.PrivilegeCount = 1;
            requested.Privileges[0].Luid = privilege;
            requested.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            DWORD size = 0;
            m_restore = AdjustTokenPrivileges(token, FALSE, &requested, sizeof(m_previous), &m_previous, &size);
            status = GetLastError();
        }

        ~ProcessAccessPrivilege()
        {
            if (m_restore) {
                AdjustTokenPrivileges(m_token.get(), FALSE, &m_previous, 0, nullptr, nullptr);
            }
        }

        DWORD status = ERROR_SUCCESS;

    private:
        Handle m_token { nullptr, CloseHandle };
        TOKEN_PRIVILEGES m_previous { };
        bool m_restore = false;
    };

    UINT report(MSIHANDLE installer, const wchar_t *operation, DWORD pid, DWORD status)
    {
        const MSIHANDLE record = MsiCreateRecord(3);
        if (record) {
            MsiRecordSetStringW(record, 0, L"AWG service cleanup: [1], PID [2], status [3]");
            MsiRecordSetStringW(record, 1, operation);
            MsiRecordSetInteger(record, 2, static_cast<int>(pid));
            MsiRecordSetInteger(record, 3, static_cast<int>(status));
            MsiProcessMessage(installer, INSTALLMESSAGE_INFO, record);
            MsiCloseHandle(record);
        }
        return status == ERROR_SUCCESS ? ERROR_SUCCESS : ERROR_INSTALL_FAILURE;
    }

    UINT stopLegacyServiceProcesses(MSIHANDLE installer, const wchar_t *installedImage)
    {
        wchar_t systemDirectory[MAX_PATH];
        const UINT length = GetSystemDirectoryW(systemDirectory, MAX_PATH);
        if (length == 0 || length >= MAX_PATH) {
            return report(installer, L"find Windows service manager", 0, ERROR_BAD_PATHNAME);
        }
        const std::wstring serviceManager = std::wstring(systemDirectory, length) + L"\\services.exe";
        const ProcessAccessPrivilege access;
        report(installer, isSystemProcess(GetCurrentProcess()) ? L"LocalSystem privilege" : L"installer privilege",
               GetCurrentProcessId(), access.status);
        const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) {
            return report(installer, L"snapshot processes", 0, GetLastError());
        }
        const Handle snapshotHandle(snapshot, CloseHandle);
        PROCESSENTRY32W entry { };
        entry.dwSize = sizeof(entry);
        if (!Process32FirstW(snapshot, &entry)) {
            return report(installer, L"enumerate processes", 0, GetLastError());
        }
        do {
            if (!samePath(entry.szExeFile, L"AmneziaVPN-service.exe")
                || !isServiceManager(entry.th32ParentProcessID, serviceManager)) {
                continue;
            }
            const DWORD pid = entry.th32ProcessID;
            const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid), CloseHandle);
            if (!process) {
                const DWORD error = GetLastError();
                if (error == ERROR_INVALID_PARAMETER) {
                    continue;
                }
                return report(installer, L"open process for inspection", pid, error);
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
                return report(installer, L"wait for process", pid, GetLastError());
            }
            const Handle termination(OpenProcess(PROCESS_TERMINATE, FALSE, pid), CloseHandle);
            DWORD terminateError = ERROR_SUCCESS;
            if (!termination || !TerminateProcess(termination.get(), ERROR_PROCESS_ABORTED)) {
                terminateError = GetLastError();
            }
            if (terminateError != ERROR_SUCCESS && WaitForSingleObject(process.get(), 0) != WAIT_OBJECT_0) {
                return report(installer, L"terminate legacy process", pid, terminateError);
            }
            if (WaitForSingleObject(process.get(), 5000) != WAIT_OBJECT_0) {
                return report(installer, L"wait for terminated process", pid, ERROR_TIMEOUT);
            }
            report(installer, L"legacy process retired", pid, ERROR_SUCCESS);
        } while (Process32NextW(snapshot, &entry));
        const DWORD status = GetLastError();
        return status == ERROR_NO_MORE_FILES ? ERROR_SUCCESS : report(installer, L"enumerate processes", 0, status);
    }
}

extern "C" __declspec(dllexport) UINT WINAPI AwgStopLegacyServiceProcesses(MSIHANDLE installer)
{
    wchar_t installedImage[32768];
    DWORD length = ARRAYSIZE(installedImage);
    const UINT status = MsiGetPropertyW(installer, L"CustomActionData", installedImage, &length);
    if (status != ERROR_SUCCESS || length == 0) {
        return report(installer, L"read the installed image location", 0,
                      status == ERROR_SUCCESS ? ERROR_BAD_PATHNAME : status);
    }
    return stopLegacyServiceProcesses(installer, installedImage);
}
