#include "windowsservicewatchdog.h"

#include <utility>

thread_local WindowsServiceWatchdog *WindowsServiceWatchdog::s_current = nullptr;

WindowsServiceWatchdog::WindowsServiceWatchdog(std::chrono::milliseconds threshold, Reporter reporter)
    : m_threshold(threshold), m_reporter(std::move(reporter)), m_worker(&WindowsServiceWatchdog::monitor, this)
{
    s_current = this;
}

WindowsServiceWatchdog::~WindowsServiceWatchdog()
{
    s_current = nullptr;
    {
        std::lock_guard lock(m_mutex);
        m_stopping = true;
    }
    m_changed.notify_one();
    m_worker.join();
}

WindowsServiceWatchdog::Scope::Scope(const char *name) : m_watchdog(s_current)
{
    if (m_watchdog) {
        m_previous = m_watchdog->exchange({ name, Clock::now(), false });
    }
}

WindowsServiceWatchdog::Scope::~Scope()
{
    if (m_watchdog) {
        m_watchdog->exchange(m_previous);
    }
}

WindowsServiceWatchdog::Stage WindowsServiceWatchdog::exchange(Stage stage)
{
    std::lock_guard lock(m_mutex);
    const auto previous = std::exchange(m_stage, stage);
    ++m_revision;
    m_changed.notify_one();
    return previous;
}

void WindowsServiceWatchdog::monitor()
{
    std::unique_lock lock(m_mutex);
    while (!m_stopping) {
        m_changed.wait(lock, [this] { return m_stopping || (m_stage.name && !m_stage.reported); });
        if (m_stopping) {
            return;
        }
        const auto revision = m_revision;
        if (m_changed.wait_until(lock, m_stage.started + m_threshold, [this, revision] {
                return m_stopping || revision != m_revision;
            })) {
            continue;
        }
        m_stage.reported = true;
        const auto stage = m_stage;
        lock.unlock();
        m_reporter(stage.name, std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - stage.started));
        lock.lock();
    }
}
