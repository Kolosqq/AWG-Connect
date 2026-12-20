#pragma once
#include <atomic>

namespace ConnectionDiagnostics
{
    inline std::atomic<int> state { 0 };
    inline std::atomic<int> replica { -1 };
    int sample();
}
