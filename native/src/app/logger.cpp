#include "app/logger.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace gdsf {
namespace {

std::mutex g_logMu;

std::wstring logFilePath() {
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);
    if (n > 0 && n < MAX_PATH * 2) {
        std::wstring base(buf, n);
        base += L"\\GDSuperFilter";
        CreateDirectoryW(base.c_str(), nullptr);
        std::wstring logs = base + L"\\logs";
        CreateDirectoryW(logs.c_str(), nullptr);
        return logs + L"\\runtime.log";
    }
    n = GetTempPathW(MAX_PATH, buf);
    if (n == 0 || n >= MAX_PATH) return L"gdsf.log";
    return std::wstring(buf, n) + L"gdsf.log";
}

}  // namespace

void logf(const char* fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char line[1152];
    const int n = std::snprintf(
        line, sizeof(line), "[%02u:%02u:%02u.%03u] %s\r\n",
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
    if (n <= 0) return;

    std::lock_guard<std::mutex> lk(g_logMu);
    static const std::wstring path = logFilePath();
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFilePointer(h, 0, nullptr, FILE_END);
    DWORD written = 0;
    WriteFile(h, line, static_cast<DWORD>(n), &written, nullptr);
    CloseHandle(h);
}

}  // namespace gdsf
