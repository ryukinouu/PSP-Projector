#include "log.h"

#include <windows.h>
#include <shlobj.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

namespace ppj {

namespace {

std::atomic<bool> g_on{ false };
std::mutex g_m;
HANDLE g_file = INVALID_HANDLE_VALUE;
DWORD g_t0 = 0;

}  // namespace

void log_enable(const wchar_t* file_name)
{
    std::lock_guard<std::mutex> lock(g_m);
    if (g_file != INVALID_HANDLE_VALUE)
        return;
    PWSTR base = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &base)) || base == nullptr)
        return;
    std::wstring dir = std::wstring(base) + L"\\PSP-Projector";
    CoTaskMemFree(base);
    CreateDirectoryW(dir.c_str(), nullptr);
    g_file = CreateFileW((dir + L"\\" + file_name).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_file == INVALID_HANDLE_VALUE)
        return;
    g_t0 = GetTickCount();
    g_on = true;
}

bool log_enabled() { return g_on; }

void log(const char* fmt, ...)
{
    if (!g_on)
        return;
    char line[600];
    DWORD t = GetTickCount() - g_t0;
    int n = std::snprintf(line, 16, "%7lu.%03lu  ", (unsigned long)(t / 1000), (unsigned long)(t % 1000));
    va_list ap;
    va_start(ap, fmt);
    int m = std::vsnprintf(line + n, sizeof(line) - (size_t)n - 2, fmt, ap);
    va_end(ap);
    if (m < 0)
        m = 0;
    if (m > (int)sizeof(line) - n - 3)
        m = (int)sizeof(line) - n - 3;
    n += m;
    line[n++] = '\r';
    line[n++] = '\n';
    std::lock_guard<std::mutex> lock(g_m);
    DWORD put = 0;
    WriteFile(g_file, line, (DWORD)n, &put, nullptr);
}

}  // namespace ppj
