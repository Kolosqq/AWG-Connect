#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

class WindowsServiceWatchdog
{
    using Clock = std::chrono::steady_clock;
    struct Stage
    {
        const char *name = nullptr;
        Clock::time_point started;
        bool reported = false;
    };

public:
    using Reporter = std::function<void(const char *, std::chrono::milliseconds)>;

    WindowsServiceWatchdog(std::chrono::milliseconds threshold, Reporter reporter);
    ~WindowsServiceWatchdog();

    class Scope
    {
    public:
        explicit Scope(const char *name);
        ~Scope();
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;

    private:
        WindowsServiceWatchdog *m_watchdog;
        Stage m_previous;
    };

private:
    Stage exchange(Stage stage);
    void monitor();

    static thread_local WindowsServiceWatchdog *s_current;
    const std::chrono::milliseconds m_threshold;
    const Reporter m_reporter;
    std::mutex m_mutex;
    std::condition_variable m_changed;
    Stage m_stage;
    unsigned long long m_revision = 0;
    bool m_stopping = false;
    std::thread m_worker;
};
