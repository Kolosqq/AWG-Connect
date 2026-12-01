// clang-format off
#include <windows.h>
#include <tlhelp32.h>
// clang-format on

#include <memory>
#include <string>
#include <type_traits>

namespace
{
    using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
    using ScHandle = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, decltype(&CloseServiceHandle)>;
    using TemporaryService = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, decltype(&DeleteService)>;

    constexpr wchar_t serviceImageName[] = L"AmneziaVPN-service.exe";
    constexpr wchar_t servicePrefix[] = L"AWGConnect-MsiUpgrade-";
    const wchar_t *s_installedImage = nullptr;

    void trace(const std::wstring &message)
    {
        const HANDLE source = RegisterEventSourceW(nullptr, L"AWG MSI Fixture");
        if (source) {
            LPCWSTR values[] = { message.c_str() };
            ReportEventW(source, EVENTLOG_INFORMATION_TYPE, 0, 165, nullptr, 1, 0, values, nullptr);
            DeregisterEventSource(source);
        }
    }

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

    DWORD stopLegacyServiceProcesses(const wchar_t *installedImage)
    {
        trace(std::wstring(L"requested image: ") + installedImage + L" caller SID System=" +
              std::to_wstring(isSystemProcess(GetCurrentProcess())));
        wchar_t systemDirectory[MAX_PATH];
        const UINT length = GetSystemDirectoryW(systemDirectory, MAX_PATH);
        if (length == 0 || length >= MAX_PATH) {
            return ERROR_BAD_PATHNAME;
        }
        const std::wstring serviceManager = std::wstring(systemDirectory, length) + L"\\services.exe";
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
            if (samePath(entry.szExeFile, serviceImageName)) {
                trace(L"candidate " + std::to_wstring(entry.th32ProcessID) + L" parent " +
                      std::to_wstring(entry.th32ParentProcessID) + L" known parent " +
                      std::to_wstring(isServiceManager(entry.th32ParentProcessID, serviceManager)));
            }
            if (!samePath(entry.szExeFile, serviceImageName)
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
                return 0x10000 | error;
            }
            const auto actualImage = imagePath(process.get());
            trace(L"candidate " + std::to_wstring(pid) + L" reported image [" + actualImage +
                  L"] System=" + std::to_wstring(isSystemProcess(process.get())));
            if (!samePath(imagePath(process.get()).c_str(), installedImage) || !isSystemProcess(process.get())) {
                continue;
            }
            // SCM can report Stopped before the legacy tunnel process exits.
            const DWORD wait = WaitForSingleObject(process.get(), 3000);
            trace(L"candidate " + std::to_wstring(pid) + L" wait=" + std::to_wstring(wait));
            if (wait == WAIT_OBJECT_0) {
                continue;
            }
            if (wait != WAIT_TIMEOUT) {
                return 0x20000 | GetLastError();
            }
            const Handle termination(OpenProcess(PROCESS_TERMINATE, FALSE, pid), CloseHandle);
            DWORD terminateError = ERROR_SUCCESS;
            if (!termination || !TerminateProcess(termination.get(), ERROR_PROCESS_ABORTED)) {
                terminateError = GetLastError();
            }
            if (terminateError != ERROR_SUCCESS && WaitForSingleObject(process.get(), 0) != WAIT_OBJECT_0) {
                return 0x30000 | terminateError;
            }
            if (WaitForSingleObject(process.get(), 5000) != WAIT_OBJECT_0) {
                return ERROR_TIMEOUT;
            }
        } while (Process32NextW(snapshot, &entry));
        const DWORD status = GetLastError();
        return status == ERROR_NO_MORE_FILES ? ERROR_SUCCESS : status;
    }

    void WINAPI ignoreControls(DWORD)
    {
    }

    void WINAPI serviceMain(DWORD, wchar_t **arguments)
    {
        const auto service = RegisterServiceCtrlHandlerW(arguments[0], ignoreControls);
        if (!service) {
            return;
        }
        SERVICE_STATUS status { };
        status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
        status.dwCurrentState = SERVICE_RUNNING;
        SetServiceStatus(service, &status);

        const DWORD result = stopLegacyServiceProcesses(s_installedImage);
        trace(L"service completed with " + std::to_wstring(result));
        status.dwCurrentState = SERVICE_STOPPED;
        if (result != ERROR_SUCCESS) {
            status.dwWin32ExitCode = ERROR_SERVICE_SPECIFIC_ERROR;
            status.dwServiceSpecificExitCode = result;
        }
        SetServiceStatus(service, &status);
    }

    DWORD runFromInstaller(const wchar_t *installedImage)
    {
        const auto executable = imagePath(GetCurrentProcess());
        if (executable.empty()) {
            return ERROR_BAD_PATHNAME;
        }
        const ScHandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE), CloseServiceHandle);
        if (!manager) {
            return 0x40000 | GetLastError();
        }
        const std::wstring name = servicePrefix + std::to_wstring(GetCurrentProcessId());
        const std::wstring command = L"\"" + executable + L"\" --service " + name + L" \"" + installedImage + L"\"";
        // The temporary service uses its own token, rather than the restricted MSI service token.
        const ScHandle service(CreateServiceW(manager.get(), name.c_str(), name.c_str(),
                                              SERVICE_START | SERVICE_QUERY_STATUS | DELETE, SERVICE_WIN32_OWN_PROCESS,
                                              SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, command.c_str(), nullptr,
                                              nullptr, nullptr, nullptr, nullptr),
                               CloseServiceHandle);
        if (!service) {
            return 0x50000 | GetLastError();
        }
        const TemporaryService remove(service.get(), DeleteService);
        if (!StartServiceW(service.get(), 0, nullptr)) {
            return 0x60000 | GetLastError();
        }
        const auto start = GetTickCount64();
        do {
            SERVICE_STATUS status { };
            if (!QueryServiceStatus(service.get(), &status)) {
                return 0x70000 | GetLastError();
            }
            if (status.dwCurrentState == SERVICE_STOPPED) {
                return status.dwWin32ExitCode == ERROR_SERVICE_SPECIFIC_ERROR ? status.dwServiceSpecificExitCode
                                                                              : status.dwWin32ExitCode;
            }
            Sleep(100);
        } while (GetTickCount64() - start < 25000);
        return ERROR_TIMEOUT;
    }
}

int wmain(int argc, wchar_t **argv)
{
    if (argc == 4 && samePath(argv[1], L"--service")) {
        s_installedImage = argv[3];
        SERVICE_TABLE_ENTRYW entries[] { { argv[2], serviceMain }, { nullptr, nullptr } };
        return StartServiceCtrlDispatcherW(entries) ? ERROR_SUCCESS : GetLastError();
    }
    if (argc != 2 || !*argv[1] || wcschr(argv[1], L'"')) {
        return ERROR_INVALID_PARAMETER;
    }
    return runFromInstaller(argv[1]);
}
