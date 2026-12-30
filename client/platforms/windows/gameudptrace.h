#pragma once

// clang-format off
#include "gameudpdrop.h"
#include <evntprov.h>
#include <evntrace.h>
#include <evntcons.h>
// clang-format on
#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>

namespace GamePath
{
    inline constexpr GUID networkProvider { 0x7dd42a49, 0x5329, 0x4832, { 0x8d, 0xfd, 0x43, 0xd9, 0x79, 0x15, 0x3a, 0x88 } };

    inline void countUdp(UdpReport &report, const std::vector<DWORD> &games, const EVENT_RECORD &event, UdpPaths &paths)
    {
        const auto &header = event.EventHeader;
        const auto id = header.EventDescriptor.Id;
        if (header.ProviderId == dropProvider) {
            paths.drop(report, id, header.EventDescriptor.Version, static_cast<const BYTE *>(event.UserData),
                       event.UserDataLength, header.TimeStamp.QuadPart / 10000);
            return;
        }
        if (header.ProviderId != networkProvider || header.EventDescriptor.Version != 0
            || (id != 42 && id != 43 && id != 58 && id != 59))
            return;

        // Kernel-Network UDP v0 uses the payload PID, not the thread that delivered the event.
        const auto *data = static_cast<const BYTE *>(event.UserData);
        const unsigned width = id < 58 ? 4 : 16;
        if (!data || event.UserDataLength < 12 + 2 * width)
            return;
        DWORD pid, size;
        std::memcpy(&pid, data, 4);
        if (std::find(games.begin(), games.end(), pid) == games.end())
            return;
        for (const auto *addr : { data + 8, data + 8 + width }) {
            if (width == 4 ? addr[0] == 127 : !std::memcmp(addr, &in6addr_loopback, 16))
                return;
        }
        std::memcpy(&size, data + 4, 4);
        auto &direction = (id == 43 || id == 59) ? report.received : report.sent;
        const auto ms = header.TimeStamp.QuadPart / 10000;
        direction.add(ms, size, paths.observe(data + 8, width, id == 43 || id == 59, ms));
    }

    class UdpTrace
    {
    public:
        ~UdpTrace()
        {
            stop();
        }

        void sample(const std::vector<DWORD> &games)
        {
            if (m_first) {
                m_first = false;
                // A service crash can leave its real-time session running without a consumer.
                Properties previous;
                if (ControlTraceW(0, name, &previous.info, EVENT_TRACE_CONTROL_QUERY) == ERROR_SUCCESS
                    && previous.info.Wnode.Guid == sessionId)
                    ControlTraceW(0, name, &previous.info, EVENT_TRACE_CONTROL_STOP);
            }
            if (games != m_games) {
                stop();
                m_paths = { };
                m_games = games;
                m_retry = 0;
                m_report = { };
            }
            if (games.empty())
                return;
            const auto now = GetTickCount64();
            if (!m_session && now >= m_retry) {
                m_report = { };
                m_paths = { };
                m_paths.refresh(now);
                m_nextCheck = now + 1500;
                m_report.status = start();
                if (m_report.status != ERROR_SUCCESS) {
                    closeSession();
                    m_retry = now + 60000;
                }
            }
            if (m_session) {
                Properties query;
                auto status = ControlTraceW(m_session, nullptr, &query.info, EVENT_TRACE_CONTROL_QUERY);
                if (m_busy.load())
                    status = ERROR_BUSY;
                if (m_ended.load())
                    status = ERROR_BROKEN_PIPE;
                if (status != ERROR_SUCCESS) {
                    closeSession();
                    m_retry = now + 30000;
                    m_report.status = status;
                }
                m_report.lost = query.info.EventsLost + query.info.RealTimeBuffersLost;
            }
            UdpReport copy;
            UdpPaths snapshot;
            const bool inspect = m_session && now >= m_nextCheck;
            {
                std::lock_guard lock(m_mutex);
                if (m_session)
                    m_paths.refresh(now);
                copy = m_report;
                if (inspect)
                    snapshot.recent = m_paths.recent;
                m_report.received.maxSize = m_report.sent.maxSize = 0;
                m_report.received.maxGapMs = m_report.sent.maxGapMs = 0;
            }
            if (inspect) {
                snapshot.checkPath(copy);
                m_nextCheck = now + 15000;
            }
            copy.tick = now;
            // A single volatile value passes aggregates from LocalSystem to the unprivileged client.
            if (!m_key)
                RegCreateKeyExW(HKEY_LOCAL_MACHINE, udpKey, 0, nullptr, REG_OPTION_VOLATILE, KEY_SET_VALUE, nullptr,
                                &m_key, nullptr);
            if (m_key)
                RegSetValueExW(m_key, L"Sample", 0, REG_BINARY, reinterpret_cast<const BYTE *>(&copy), sizeof(copy));
        }

    private:
        inline static wchar_t name[] = L"AWGConnect-GameUDP-v1";
        inline static constexpr GUID sessionId {
            0xd79a3e41, 0x80dd, 0x47d2, { 0x90, 0x92, 0x90, 0x4c, 0x99, 0x63, 0x6c, 0x30 }
        };
        struct Properties
        {
            EVENT_TRACE_PROPERTIES info { };
            wchar_t names[1024] { };
            Properties()
            {
                info.Wnode.BufferSize = sizeof(*this);
                info.LoggerNameOffset = sizeof(info);
            }
        };

        static void WINAPI eventCallback(EVENT_RECORD *record)
        {
            auto &self = *static_cast<UdpTrace *>(record->UserContext);
            if (self.m_busy.load())
                return;
            const auto second = record->EventHeader.TimeStamp.QuadPart / 10000000;
            if (second != self.m_second) {
                self.m_second = second;
                self.m_events = 0;
            }
            if (++self.m_events > 6000) {
                self.m_busy = true;
                return;
            }
            std::lock_guard lock(self.m_mutex);
            countUdp(self.m_report, self.m_games, *record, self.m_paths);
        }

        DWORD start()
        {
            Properties settings;
            auto &p = settings.info;
            p.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
            p.Wnode.Guid = sessionId;
            p.Wnode.ClientContext = 1;
            p.BufferSize = 32;
            p.MinimumBuffers = 4;
            p.MaximumBuffers = 16;
            p.FlushTimer = 1;
            p.LogFileMode = EVENT_TRACE_REAL_TIME_MODE | EVENT_TRACE_NO_PER_PROCESSOR_BUFFERING;
            TRACEHANDLE session = 0;
            auto result = StartTraceW(&session, name, &p);
            if (result != ERROR_SUCCESS)
                return result;
            m_session = session;
            EVENT_TRACE_LOGFILEW log { };
            log.LoggerName = name;
            log.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
            log.Context = this;
            log.EventRecordCallback = eventCallback;
            m_reader = OpenTraceW(&log);
            if (m_reader == INVALID_PROCESSTRACE_HANDLE)
                return GetLastError();

            // EVENT_FILTER_EVENT_ID with four IDs. Do not enable broad tracing on filter failure.
            struct
            {
                BOOLEAN include;
                BYTE reserved;
                USHORT count;
                USHORT ids[4];
            } filter { TRUE, 0, 4, { 42, 43, 58, 59 } };
            EVENT_FILTER_DESCRIPTOR descriptor { reinterpret_cast<ULONGLONG>(&filter), sizeof(filter), 0x80000200 };
            ENABLE_TRACE_PARAMETERS options { };
            options.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
            options.EnableFilterDesc = &descriptor;
            options.FilterDescCount = 1;
            result = EnableTraceEx2(session, &networkProvider, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_VERBOSE,
                                    0x30, 0, 1000, &options);
            if (result != ERROR_SUCCESS)
                return result;
            filter.count = 2;
            filter.ids[0] = 1214;
            filter.ids[1] = 1215;
            descriptor.Size = 8;
            m_report.dropStatus = EnableTraceEx2(session, &dropProvider, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                                                 TRACE_LEVEL_VERBOSE, 1ULL << 40, 0, 1000, &options);
            m_busy = m_ended = false;
            m_events = 0;
            try {
                m_thread = std::thread([this] {
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                    ProcessTrace(&m_reader, 1, nullptr, nullptr);
                    m_ended = true;
                });
            } catch (const std::system_error &) {
                return ERROR_NOT_ENOUGH_MEMORY;
            }
            return ERROR_SUCCESS;
        }

        void closeSession()
        {
            if (m_session) {
                Properties properties;
                ControlTraceW(m_session, nullptr, &properties.info, EVENT_TRACE_CONTROL_STOP);
                m_session = 0;
            }
            if (m_reader != INVALID_PROCESSTRACE_HANDLE)
                CloseTrace(m_reader);
            if (m_thread.joinable())
                m_thread.join();
            m_reader = INVALID_PROCESSTRACE_HANDLE;
        }

        void stop()
        {
            closeSession();
            if (m_key) {
                RegDeleteValueW(m_key, L"Sample");
                RegCloseKey(m_key);
                m_key = nullptr;
            }
        }

        std::vector<DWORD> m_games;
        bool m_first = true;
        UdpReport m_report;
        UdpPaths m_paths;
        HKEY m_key = nullptr;
        TRACEHANDLE m_session = 0;
        TRACEHANDLE m_reader = INVALID_PROCESSTRACE_HANDLE;
        std::thread m_thread;
        std::mutex m_mutex;
        std::atomic<bool> m_busy { false }, m_ended { false };
        LONGLONG m_second = 0;
        DWORD m_events = 0;
        ULONGLONG m_retry = 0;
        ULONGLONG m_nextCheck = 0;
    };
}
