#include "platform/diagnostics.h"
#include "platform/settings.h"

#include <shlobj.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

namespace mmoni {

namespace {

constexpr LONGLONG kMaxLogBytes = 256LL * 1024LL;
std::mutex g_log_mutex;

} // namespace

std::wstring Diagnostics::log_path() {
    const std::wstring settings = UserSettings::settings_path();
    const auto slash = settings.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return L"diagnostics.log";
    }
    return settings.substr(0, slash + 1) + L"diagnostics.log";
}

void Diagnostics::logf(const char* category, const char* fmt, ...) noexcept {
    if (!category || !fmt) return;

    char msg_buf[1024]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg_buf, sizeof(msg_buf), fmt, args);
    va_end(args);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    const uint64_t tick = GetTickCount64();

    char line[1280]{};
    const int n = std::snprintf(
        line,
        sizeof(line),
        "%04u-%02u-%02u %02u:%02u:%02u.%03u [+%llums] [%s] %s\r\n",
        st.wYear, st.wMonth, st.wDay,
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
        static_cast<unsigned long long>(tick),
        category,
        msg_buf);
    if (n <= 0) return;

    try {
        std::lock_guard lock(g_log_mutex);
        const std::wstring path = log_path();
        const auto slash = path.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            SHCreateDirectoryExW(nullptr, path.substr(0, slash).c_str(), nullptr);
        }

        HANDLE file = CreateFileW(
            path.c_str(),
            FILE_APPEND_DATA | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (file == INVALID_HANDLE_VALUE) return;

        LARGE_INTEGER sz{};
        if (GetFileSizeEx(file, &sz) && sz.QuadPart >= kMaxLogBytes) {
            CloseHandle(file);
            const std::wstring old_path = path + L".old";
            MoveFileExW(path.c_str(), old_path.c_str(), MOVEFILE_REPLACE_EXISTING);
            file = CreateFileW(
                path.c_str(),
                FILE_APPEND_DATA,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr,
                CREATE_ALWAYS,
                FILE_ATTRIBUTE_NORMAL,
                nullptr);
            if (file == INVALID_HANDLE_VALUE) return;
        }

        DWORD written = 0;
        const DWORD bytes = static_cast<DWORD>(n < static_cast<int>(sizeof(line)) ? n : sizeof(line) - 1);
        WriteFile(file, line, bytes, &written, nullptr);
        CloseHandle(file);
    } catch (...) {
    }
}

} // namespace mmoni
