#pragma once
// Diagnostic logging shared by DragSpeed.aex and DragSpeedHook.aex.
// Enabled only when %TEMP%\DragSpeed_debug.flag exists; writes to %TEMP%\DragSpeed_fx.log.

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <mutex>

namespace dragspeed {

inline std::mutex& DsLogMutex()
{
    static std::mutex m;
    return m;
}

inline bool DsLogEnabled()
{
    static const bool s_enabled = [] {
        wchar_t tmp[MAX_PATH] = {};
        const DWORD n = GetTempPathW(MAX_PATH, tmp);
        if (n == 0 || n >= MAX_PATH - 32) {
            return false;
        }
        wchar_t flag[MAX_PATH] = {};
        std::swprintf(flag, MAX_PATH, L"%lsDragSpeed_debug.flag", tmp);
        return GetFileAttributesW(flag) != INVALID_FILE_ATTRIBUTES;
    }();
    return s_enabled;
}

inline void DsLog(const char* fmt, ...)
{
    if (!DsLogEnabled()) {
        return;
    }
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    static wchar_t s_path[MAX_PATH] = {};
    std::lock_guard<std::mutex> lock(DsLogMutex());
    if (s_path[0] == 0) {
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        std::swprintf(s_path, MAX_PATH, L"%lsDragSpeed_fx.log", tmp);
    }
    if (FILE* f = _wfopen(s_path, L"a")) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        std::fprintf(f, "%02u:%02u:%02u.%03u [tid %lu] %s\n", st.wHour, st.wMinute, st.wSecond,
                     st.wMilliseconds, GetCurrentThreadId(), buf);
        std::fclose(f);
    }
    OutputDebugStringA(buf);
}

} // namespace dragspeed

// Evaluates an AEGP/PF call; logs the call site when it returns a non-zero error.
// Yields the error code so it can be used inside conditions.
#define DS_CALL(expr)                                                                         \
    ([&]() {                                                                                  \
        const auto ds_call_err_ = (expr);                                                     \
        if (ds_call_err_) {                                                                   \
            ::dragspeed::DsLog("  AE call FAILED err=%d at %s:%d: %s",                        \
                               static_cast<int>(ds_call_err_), __FILE__, __LINE__, #expr);    \
        }                                                                                     \
        return ds_call_err_;                                                                  \
    }())
