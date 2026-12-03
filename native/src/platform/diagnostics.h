#pragma once

#include <windows.h>
#include <cstdint>
#include <string>

namespace mmoni {

// Lightweight bounded transition/diagnostic logger writing to %LOCALAPPDATA%\Mmoni\diagnostics.log.
// Strictly event-driven (never called on steady 1 Hz sensor ticks).
class Diagnostics {
public:
    static void logf(const char* category, const char* fmt, ...) noexcept;
    static std::wstring log_path();
};

} // namespace mmoni
