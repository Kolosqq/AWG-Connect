#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <windows.h>

// A single service thread submits requests. A timed-out worker may outlive the driver owner.
class SplitDriverRequest
{
public:
    using Control = decltype(&DeviceIoControl);

    explicit SplitDriverRequest(DWORD clearCode, Control control = DeviceIoControl);
    bool ready() const;
    DWORD submit(HANDLE driver, DWORD code, const void *input, DWORD inputSize, std::chrono::milliseconds timeout);

private:
    struct Request;
    const DWORD m_clearCode;
    const Control m_control;
    std::shared_ptr<Request> m_pending;
};
