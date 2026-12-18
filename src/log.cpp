#include "log.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>

const std::wstring& GameDir()
{
    static std::wstring dir = [] {
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring p = path;
        size_t slash = p.find_last_of(L"\\/");
        return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash + 1);
    }();
    return dir;
}

void Log(const char* fmt, ...)
{
    static std::mutex mtx;
    static FILE* file = nullptr;
    static DWORD start = GetTickCount();

    std::lock_guard<std::mutex> lock(mtx);
    if (!file) {
        // keep the logs of the two previous runs
        const std::wstring dir = GameDir();
        MoveFileExW((dir + L"bcrvr.prev.log").c_str(), (dir + L"bcrvr.prev2.log").c_str(), MOVEFILE_REPLACE_EXISTING);
        MoveFileExW((dir + L"bcrvr.log").c_str(), (dir + L"bcrvr.prev.log").c_str(), MOVEFILE_REPLACE_EXISTING);
        file = _wfsopen((dir + L"bcrvr.log").c_str(), L"w", _SH_DENYWR);
        if (!file) return;
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(file, "log started %04u-%02u-%02u %02u:%02u:%02u\n", st.wYear, st.wMonth, st.wDay, st.wHour,
            st.wMinute, st.wSecond);
    }

    char msg[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    DWORD t = GetTickCount() - start;
    fprintf(file, "[%6lu.%03lu][%5lu] %s\n", t / 1000, t % 1000, GetCurrentThreadId(), msg);
    fflush(file);
}
