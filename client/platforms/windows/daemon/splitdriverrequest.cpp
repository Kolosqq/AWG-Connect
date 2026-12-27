#include "splitdriverrequest.h"

#include <condition_variable>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

struct SplitDriverRequest::Request
{
    HANDLE driver = nullptr;
    std::vector<unsigned char> input;
    std::mutex mutex;
    std::condition_variable completed;
    DWORD threadId = 0;
    bool expired = false;
    bool returned = false;
    DWORD result = ERROR_IO_PENDING;
    std::atomic<DWORD> recovery { ERROR_IO_PENDING };

    ~Request()
    {
        if (driver)
            CloseHandle(driver);
    }

    void run(Control control, DWORD code, DWORD clearCode)
    {
        {
            std::lock_guard lock(mutex);
            if (!expired)
                threadId = GetCurrentThreadId();
        }
        DWORD bytes = 0;
        DWORD error = ERROR_OPERATION_ABORTED;
        if (threadId) {
            const BOOL ok = control(driver, code, input.empty() ? nullptr : input.data(),
                                    static_cast<DWORD>(input.size()), nullptr, 0, &bytes, nullptr);
            error = ok ? ERROR_SUCCESS : GetLastError();
        }
        {
            std::lock_guard lock(mutex);
            returned = true;
            if (!expired) {
                result = error;
                completed.notify_one();
                return;
            }
        }

        // Even a cancelled request can have installed filters. Never let a late clear race the next connection.
        if (code != clearCode || error != ERROR_SUCCESS) {
            const BOOL cleared = control(driver, clearCode, nullptr, 0, nullptr, 0, &bytes, nullptr);
            error = cleared ? ERROR_SUCCESS : GetLastError();
        }
        recovery.store(error);
    }

    void cancel()
    {
        // Keep cancellation away from the cleanup IOCTL and from any later reuse of the thread ID.
        std::lock_guard lock(mutex);
        if (returned || !threadId)
            return;
        HANDLE thread = OpenThread(THREAD_TERMINATE, FALSE, threadId);
        if (thread) {
            CancelSynchronousIo(thread);
            CloseHandle(thread);
        }
    }
};

SplitDriverRequest::SplitDriverRequest(DWORD clearCode, Control control) : m_clearCode(clearCode), m_control(control)
{
}

bool SplitDriverRequest::ready() const
{
    return !m_pending || m_pending->recovery.load() == ERROR_SUCCESS;
}

DWORD SplitDriverRequest::submit(HANDLE driver, DWORD code, const void *input, DWORD inputSize,
                                 std::chrono::milliseconds timeout)
{
    if (!ready() && (code != m_clearCode || m_pending->recovery.load() == ERROR_IO_PENDING))
        return ERROR_BUSY;

    auto request = std::make_shared<Request>();
    if (!DuplicateHandle(GetCurrentProcess(), driver, GetCurrentProcess(), &request->driver, 0, FALSE,
                         DUPLICATE_SAME_ACCESS))
        return GetLastError();
    if (inputSize) {
        const auto *data = static_cast<const unsigned char *>(input);
        request->input.assign(data, data + inputSize);
    }

    std::thread worker;
    try {
        worker = std::thread(&Request::run, request, m_control, code, m_clearCode);
    } catch (const std::system_error &) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    std::unique_lock lock(request->mutex);
    if (request->completed.wait_for(lock, timeout, [&] { return request->returned; })) {
        lock.unlock();
        worker.join();
        if (request->result == ERROR_SUCCESS) {
            m_pending.reset();
        } else if (code == m_clearCode) {
            request->recovery.store(request->result);
            m_pending = request;
        }
        return request->result;
    }

    request->expired = true;
    m_pending = request;
    lock.unlock();
    worker.detach();
    try {
        std::thread(&Request::cancel, request).detach();
    } catch (const std::system_error &) {
        // The worker still owns its buffers and will clear the filters when the driver returns.
    }
    return ERROR_TIMEOUT;
}
