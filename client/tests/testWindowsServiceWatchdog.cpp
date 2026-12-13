#include "../platforms/windows/daemon/windowsservicewatchdog.h"

#include <iostream>
#include <string>
#include <vector>

using namespace std::chrono_literals;

int main()
{
    std::mutex mutex;
    std::condition_variable reported;
    std::vector<std::string> stages;
    bool elapsedValid = true;
    WindowsServiceWatchdog watchdog(50ms, [&](const char *name, std::chrono::milliseconds elapsed) {
        std::lock_guard lock(mutex);
        stages.emplace_back(name);
        elapsedValid = elapsedValid && elapsed >= 50ms;
        reported.notify_one();
    });
    const auto awaitReport = [&](size_t count) {
        std::unique_lock lock(mutex);
        return reported.wait_for(lock, 2s, [&] { return stages.size() >= count; });
    };

    {
        const WindowsServiceWatchdog::Scope outer("activation");
        {
            const WindowsServiceWatchdog::Scope blocked("driver operation");
            if (!awaitReport(1)) {
                std::cerr << "The watchdog did not report a blocked operation\n";
                return 1;
            }
            std::this_thread::sleep_for(100ms);
        }
        if (!awaitReport(2)) {
            std::cerr << "The watchdog did not resume monitoring the outer operation\n";
            return 1;
        }
    }
    {
        const WindowsServiceWatchdog::Scope fast("fast operation");
    }
    std::this_thread::sleep_for(100ms);

    std::lock_guard lock(mutex);
    if (!elapsedValid || stages != std::vector<std::string> { "driver operation", "activation" }) {
        std::cerr << "Unexpected watchdog reports\n";
        return 1;
    }
    return 0;
}
