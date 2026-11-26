#pragma once
// Encoding of the A_char strings DragSpeed hands to After Effects (parameter names, popup items,
// menu names). AE has changed how it reads them:
//
//   AE <= 25 (2025 and older)  locale code page (GBK on Chinese Windows); PF_OutFlag2_STRINGS_ARE_UTF8
//                              is ignored. Measured: UTF-8 parameter names showed as mojibake in AE 2024.
//   AE 26.x  (2026)            UTF-8 (verified on 26.0: parameter names and the AEGP menu name).
//   AE 27+                     effects that set PF_OutFlag2_STRINGS_ARE_UTF8 (we do) get UTF-8;
//                              other strings (AEGP menu names) are back to the locale code page.
//
// When the code page cannot represent the Chinese text (non-Chinese Windows), the English
// fallback is used instead of question marks.
//
// The effect NAME is not handled here: AE reads it from the PiPL in the code page in every
// version, so it is stored as GBK (see scripts/generate_pipl_rc.py).

#include <windows.h>
#include <string>

namespace dragspeed {

// Major version of the host application (AfterFX.exe / aerender.exe), e.g. 24, 26; 0 if unknown.
inline int HostAppMajorVersion()
{
    static const int s_major = [] {
        wchar_t exe[MAX_PATH * 2] = {};
        if (GetModuleFileNameW(nullptr, exe, MAX_PATH * 2 - 1) == 0) {
            return 0;
        }
        DWORD dummy = 0;
        const DWORD size = GetFileVersionInfoSizeW(exe, &dummy);
        if (size == 0) {
            return 0;
        }
        std::string buf(size, '\0');
        if (!GetFileVersionInfoW(exe, 0, size, buf.data())) {
            return 0;
        }
        VS_FIXEDFILEINFO* info = nullptr;
        UINT len = 0;
        if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info) {
            return 0;
        }
        return static_cast<int>(HIWORD(info->dwFileVersionMS));
    }();
    return s_major;
}

// UTF-8 -> active code page. Returns false if any character is not representable.
inline bool Utf8ToCodePage(const char* utf8, std::string& out)
{
    const int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, nullptr, 0);
    if (wlen <= 0) {
        return false;
    }
    std::wstring w(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w.data(), wlen);
    BOOL usedDefault = FALSE;
    const int len = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w.c_str(), -1, nullptr, 0, nullptr, &usedDefault);
    if (len <= 0 || usedDefault) {
        return false;
    }
    out.assign(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w.c_str(), -1, out.data(), len, nullptr, &usedDefault);
    out.resize(static_cast<size_t>(len - 1)); // drop the terminator
    return !usedDefault;
}

// Converts to the code page, or returns the English text when the code page cannot hold it.
inline std::string CodePageOrEnglish(const char* utf8, const char* english)
{
    std::string s;
    return Utf8ToCodePage(utf8, s) ? s : std::string(english);
}

// Effect parameter names / popup items (the effect sets PF_OutFlag2_STRINGS_ARE_UTF8).
inline std::string HostParamString(const char* utf8, const char* english)
{
    const int major = HostAppMajorVersion();
    if (major == 0 || major >= 26) {
        return utf8;
    }
    return CodePageOrEnglish(utf8, english);
}

// AEGP menu command names (no UTF-8 opt-in exists for AEGPs).
inline std::string HostMenuString(const char* utf8, const char* english)
{
    const int major = HostAppMajorVersion();
    if (major == 0 || major == 26) {
        return utf8;
    }
    return CodePageOrEnglish(utf8, english);
}

} // namespace dragspeed
