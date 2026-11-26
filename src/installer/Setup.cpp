// DragSpeed installer / uninstaller (Win32, no external installer tooling).
//
// Built twice from this file:
//   DragSpeed_Setup.exe       (DS_SETUP)       - embeds the plug-in files + the uninstaller
//   Uninstall_DragSpeed.exe   (DS_UNINSTALLER) - copied into the install folder by Setup
//
// Setup command line:  [/S] [/uninstall] [/D=<install dir> ...]   (/S = silent; exit code = result)
//   Without /D=: install into every detected After Effects / uninstall every recorded copy.
// Uninstaller:         [/S]   (the install folder is the folder the uninstaller lives in)
//
// One plug-in build serves every AE version from 2018 (15.0) on, so the window lists all installed
// After Effects (HKLM\SOFTWARE\Adobe\After Effects\<version>\PluginInstallPath) as a checklist and
// installs into each checked <...>\Support Files\Plug-ins\DragSpeed; other folders can be added.
// Every copy gets its own entry in Settings > Apps. Elevation (one UAC prompt) is requested only
// when a chosen folder is not writable.

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwchar>
#include <string>
#include <vector>

#include "../common/DragSpeedShared.h"

namespace {

// ---------------------------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------------------------
enum ExitCode {
    kOk            = 0,
    kCancelled     = 1,
    kAeRunning     = 2,
    kWriteFailed   = 3,
    kNotInstalled  = 4,
    kElevateFailed = 5,
};

enum PayloadId {
    kResEffect      = 101,
    kResHook        = 102,
    kResModelBin    = 103,
    kResModelParam  = 104,
    kResUninstaller = 105,
};

constexpr const wchar_t* kUninstallExe  = L"Uninstall_DragSpeed.exe";
constexpr const wchar_t* kProductName   = L"DragSpeed 拖动变速";
constexpr const wchar_t* kDefaultPlugin = L"C:\\Program Files\\Adobe\\Adobe After Effects 2026\\Support Files\\Plug-ins";

std::wstring VersionString()
{
    wchar_t buf[32];
    _snwprintf(buf, 31, L"%d.%d.%d", DRAGSPEED_MAJOR_VERSION, DRAGSPEED_MINOR_VERSION, DRAGSPEED_BUG_VERSION);
    return buf;
}

// Files written into the install folder (relative paths), in install order
struct PayloadFile {
    int            resId;
    const wchar_t* relPath;
};
const PayloadFile kPayload[] = {
    {kResEffect,      L"DragSpeed.aex"},
    {kResHook,        L"DragSpeedHook.aex"},
    {kResModelBin,    L"DragSpeedModels\\rife-v4.6\\flownet.bin"},
    {kResModelParam,  L"DragSpeedModels\\rife-v4.6\\flownet.param"},
    {kResUninstaller, kUninstallExe},
};
const wchar_t* const kPayloadDirs[] = {L"DragSpeedModels\\rife-v4.6", L"DragSpeedModels"}; // deepest first

// ---------------------------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------------------------
std::wstring ExePath()
{
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 2 - 1);
    return buf;
}

std::wstring ParentDir(const std::wstring& p)
{
    std::wstring s = p;
    while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) {
        s.pop_back();
    }
    const size_t pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? std::wstring() : s.substr(0, pos);
}

std::wstring LeafName(const std::wstring& p)
{
    std::wstring s = p;
    while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) {
        s.pop_back();
    }
    const size_t pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? s : s.substr(pos + 1);
}

std::wstring Join(const std::wstring& a, const std::wstring& b)
{
    if (a.empty()) {
        return b;
    }
    return (a.back() == L'\\' || a.back() == L'/') ? a + b : a + L"\\" + b;
}

std::wstring Trim(std::wstring s)
{
    while (!s.empty() && (iswspace(s.back()) || s.back() == L'\\' || s.back() == L'/' || s.back() == L'"')) {
        s.pop_back();
    }
    size_t i = 0;
    while (i < s.size() && (iswspace(s[i]) || s[i] == L'"')) {
        ++i;
    }
    return s.substr(i);
}

bool FileExists(const std::wstring& p)
{
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool DirExists(const std::wstring& p)
{
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool IsElevated()
{
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        return false;
    }
    TOKEN_ELEVATION el{};
    DWORD len = 0;
    const BOOL ok = GetTokenInformation(tok, TokenElevation, &el, sizeof(el), &len);
    CloseHandle(tok);
    return ok && el.TokenIsElevated;
}

bool IsAeRunning()
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return false;
    }
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        // AE itself and its command-line renderer both load (and lock) the plug-in files
        if (_wcsicmp(pe.szExeFile, L"AfterFX.exe") == 0 || _wcsicmp(pe.szExeFile, L"aerender.exe") == 0) {
            found = true;
            break;
        }
    }
    CloseHandle(snap);
    return found;
}

bool EnsureDir(const std::wstring& dir)
{
    const int r = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return r == ERROR_SUCCESS || r == ERROR_ALREADY_EXISTS || r == ERROR_FILE_EXISTS;
}

// Can we create files in dir (creating dir if needed)? Leaves no trace when it fails.
bool CanWriteTo(const std::wstring& dir)
{
    std::wstring probe = dir;
    while (!probe.empty() && !DirExists(probe)) {
        probe = ParentDir(probe); // nearest existing ancestor decides
    }
    if (probe.empty()) {
        return false;
    }
    const std::wstring test = Join(probe, L".dragspeed_write_test");
    HANDLE h = CreateFileW(test.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    CloseHandle(h);
    return true;
}

// Is there an AfterFX.exe in one of the 3 folders above dir? (dir = ...\Support Files\Plug-ins\DragSpeed)
bool LooksLikeAePluginDir(const std::wstring& dir)
{
    std::wstring p = ParentDir(dir);
    for (int i = 0; i < 3 && !p.empty(); ++i) {
        if (FileExists(Join(p, L"AfterFX.exe"))) {
            return true;
        }
        p = ParentDir(p);
    }
    return false;
}

// Picking "...\Plug-ins" means "...\Plug-ins\DragSpeed"; picking a folder named DragSpeed keeps it.
std::wstring NormalizeInstallDir(const std::wstring& chosen)
{
    const std::wstring d = Trim(chosen);
    if (d.empty()) {
        return d;
    }
    return (_wcsicmp(LeafName(d).c_str(), L"DragSpeed") == 0) ? d : Join(d, L"DragSpeed");
}

// ---------------------------------------------------------------------------------------------
// After Effects detection & previous install
// ---------------------------------------------------------------------------------------------
struct AeInstall {
    std::wstring name;       // e.g. "Adobe After Effects 2026"
    std::wstring pluginDir;  // ...\Support Files\Plug-ins
    double       version = 0.0;
};

std::wstring RegReadString(HKEY root, const std::wstring& subKey, const wchar_t* value)
{
    wchar_t buf[1024] = {};
    DWORD size = sizeof(buf) - sizeof(wchar_t);
    if (RegGetValueW(root, subKey.c_str(), value, RRF_RT_REG_SZ /* 64-bit process: native view */, nullptr, buf, &size) != ERROR_SUCCESS) {
        return std::wstring();
    }
    return buf;
}

std::vector<AeInstall> DetectAfterEffects()
{
    std::vector<AeInstall> out;
    const std::wstring base = L"SOFTWARE\\Adobe\\After Effects";
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, base.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) {
        return out;
    }
    for (DWORD i = 0;; ++i) {
        wchar_t sub[128] = {};
        DWORD subLen = 127;
        if (RegEnumKeyExW(key, i, sub, &subLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
        const std::wstring verKey = base + L"\\" + sub;
        std::wstring plugin = Trim(RegReadString(HKEY_LOCAL_MACHINE, verKey, L"PluginInstallPath"));
        const std::wstring install = Trim(RegReadString(HKEY_LOCAL_MACHINE, verKey, L"InstallPath"));
        if (plugin.empty() && !install.empty()) {
            plugin = Join(install, L"Plug-ins");
        }
        if (plugin.empty() || !DirExists(plugin)) {
            continue;
        }
        AeInstall ae;
        ae.pluginDir = plugin;
        ae.version   = _wtof(sub);
        // ...\Adobe After Effects 2026\Support Files  ->  "Adobe After Effects 2026"
        // InstallPath is ...\Adobe After Effects 2026\Support Files -> "Adobe After Effects 2026"
        ae.name = install.empty() ? std::wstring(L"After Effects ") + sub : LeafName(ParentDir(install));
        out.push_back(ae);
    }
    RegCloseKey(key);
    std::sort(out.begin(), out.end(), [](const AeInstall& a, const AeInstall& b) { return a.version > b.version; });
    return out;
}

// ---------------------------------------------------------------------------------------------
// Install / uninstall core
// ---------------------------------------------------------------------------------------------
bool WriteResourceToFile(int resId, const std::wstring& path)
{
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(resId), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    if (!res) {
        return false;
    }
    HGLOBAL hg = LoadResource(nullptr, res);
    const void* data = hg ? LockResource(hg) : nullptr;
    const DWORD size = SizeofResource(nullptr, res);
    if (!data) {
        return false;
    }
    if (!EnsureDir(ParentDir(path))) {
        return false;
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const BOOL ok = WriteFile(h, data, size, &written, nullptr);
    CloseHandle(h);
    return ok && written == size;
}

// ---------------------------------------------------------------------------------------------
// Uninstall registration: one entry per install folder (one per AE version), so every copy shows in
// Settings > Apps with its AE version and can be removed on its own.
//   ...\Uninstall\DragSpeed_<hash of the folder>   (older builds used a single "DragSpeed" key)
// ---------------------------------------------------------------------------------------------
constexpr const wchar_t* kUninstallRoot = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
constexpr const wchar_t* kLegacyKeyName = L"DragSpeed";

std::wstring Lower(std::wstring s)
{
    CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
}

bool SameDir(const std::wstring& a, const std::wstring& b)
{
    return Lower(Trim(a)) == Lower(Trim(b));
}

std::wstring UninstallKeyFor(const std::wstring& dir)
{
    unsigned long long h = 1469598103934665603ULL; // FNV-1a over the lower-case folder path
    for (wchar_t c : Lower(Trim(dir))) {
        h = (h ^ static_cast<unsigned long long>(c)) * 1099511628211ULL;
    }
    wchar_t buf[32];
    _snwprintf(buf, 31, L"DragSpeed_%016llX", h);
    return std::wstring(kUninstallRoot) + L"\\" + buf;
}

// "Adobe After Effects 2024" for ...\Adobe After Effects 2024\Support Files\Plug-ins\DragSpeed
std::wstring AeNameForDir(const std::wstring& dir)
{
    for (std::wstring p = ParentDir(dir); !p.empty(); p = ParentDir(p)) {
        const std::wstring leaf = LeafName(p);
        if (Lower(leaf).find(L"after effects") != std::wstring::npos) {
            return leaf;
        }
    }
    return L"自定义位置";
}

// Every DragSpeed install folder recorded in the registry (current and legacy keys) that still exists.
std::vector<std::wstring> RecordedInstallDirs()
{
    std::vector<std::wstring> dirs;
    for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(root, kUninstallRoot, 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) {
            continue;
        }
        for (DWORD i = 0;; ++i) {
            wchar_t sub[256] = {};
            DWORD subLen = 255;
            if (RegEnumKeyExW(key, i, sub, &subLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
                break;
            }
            if (_wcsnicmp(sub, kLegacyKeyName, 9) != 0) {
                continue; // "DragSpeed" or "DragSpeed_<hash>"
            }
            const std::wstring loc =
                Trim(RegReadString(root, std::wstring(kUninstallRoot) + L"\\" + sub, L"InstallLocation"));
            if (!loc.empty() && FileExists(Join(loc, L"DragSpeed.aex"))) {
                bool known = false;
                for (const auto& d : dirs) {
                    known |= SameDir(d, loc);
                }
                if (!known) {
                    dirs.push_back(loc);
                }
            }
        }
        RegCloseKey(key);
    }
    return dirs;
}

DWORD PayloadSizeKB()
{
    DWORD total = 0;
    for (const auto& f : kPayload) {
        if (HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(f.resId), MAKEINTRESOURCEW(10))) {
            total += SizeofResource(nullptr, r);
        }
    }
    return total / 1024;
}

// Removes the legacy single "DragSpeed" key if it belongs to this folder (it is replaced by the
// per-folder key). Machine-wide keys can only be removed with admin rights; failures are harmless.
void RemoveLegacyEntry(const std::wstring& dir)
{
    const std::wstring legacy = std::wstring(kUninstallRoot) + L"\\" + kLegacyKeyName;
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        if (SameDir(RegReadString(root, legacy, L"InstallLocation"), dir)) {
            RegDeleteKeyExW(root, legacy.c_str(), KEY_WOW64_64KEY, 0);
        }
    }
}

void RegisterUninstall(const std::wstring& dir)
{
    RemoveLegacyEntry(dir);
    // Machine-wide entry when elevated, per-user entry otherwise (both show in Settings > Apps)
    const HKEY root = IsElevated() ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, UninstallKeyFor(dir).c_str(), 0, nullptr, 0, KEY_WRITE | KEY_WOW64_64KEY, nullptr,
                        &key, nullptr) != ERROR_SUCCESS) {
        return;
    }
    auto setStr = [&](const wchar_t* name, const std::wstring& v) {
        RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()),
                       static_cast<DWORD>((v.size() + 1) * sizeof(wchar_t)));
    };
    auto setDword = [&](const wchar_t* name, DWORD v) {
        RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
    };
    const std::wstring uninst = Join(dir, kUninstallExe);
    setStr(L"DisplayName", std::wstring(kProductName) + L" (" + AeNameForDir(dir) + L")");
    setStr(L"DisplayVersion", VersionString());
    setStr(L"Publisher", DRAGSPEED_AUTHOR_W);
    setStr(L"InstallLocation", dir);
    setStr(L"UninstallString", L"\"" + uninst + L"\"");
    setStr(L"QuietUninstallString", L"\"" + uninst + L"\" /S");
    setStr(L"DisplayIcon", uninst);
    setDword(L"NoModify", 1);
    setDword(L"NoRepair", 1);
    setDword(L"EstimatedSize", PayloadSizeKB());
    RegCloseKey(key);
}

// A machine-wide entry for this folder can only be removed with admin rights.
bool MachineEntryExists(const std::wstring& dir)
{
    for (const std::wstring& sub : {UninstallKeyFor(dir), std::wstring(kUninstallRoot) + L"\\" + kLegacyKeyName}) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
            RegCloseKey(key);
            if (sub == UninstallKeyFor(dir) || SameDir(RegReadString(HKEY_LOCAL_MACHINE, sub, L"InstallLocation"), dir)) {
                return true;
            }
        }
    }
    return false;
}

bool UninstallNeedsElevation(const std::wstring& dir)
{
    return !IsElevated() && (!CanWriteTo(dir) || MachineEntryExists(dir));
}

void UnregisterUninstall(const std::wstring& dir)
{
    RemoveLegacyEntry(dir);
    const std::wstring key = UninstallKeyFor(dir);
    RegDeleteKeyExW(HKEY_CURRENT_USER, key.c_str(), KEY_WOW64_64KEY, 0);
    RegDeleteKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), KEY_WOW64_64KEY, 0); // fails harmlessly when not elevated
}

int DoInstall(const std::wstring& dir, std::wstring& error)
{
    if (IsAeRunning()) {
        error = L"After Effects 正在运行，插件文件被占用。请先关闭 AE。";
        return kAeRunning;
    }
    if (!EnsureDir(dir)) {
        error = L"无法创建安装目录：\n" + dir;
        return kWriteFailed;
    }
    // Write every file under a temporary name first and swap them in only when all were written,
    // so a failure (disk full, file locked) never leaves a mix of old and new plug-in files.
    std::vector<std::wstring> written;
    for (const auto& f : kPayload) {
        const std::wstring target = Join(dir, f.relPath);
        if (!WriteResourceToFile(f.resId, target + L".new")) {
            for (const auto& w : written) {
                DeleteFileW((w + L".new").c_str());
            }
            DeleteFileW((target + L".new").c_str());
            error = L"写入文件失败：\n" + target;
            return kWriteFailed;
        }
        written.push_back(target);
    }
    for (const auto& target : written) {
        if (!MoveFileExW((target + L".new").c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            error = L"替换文件失败（文件可能被占用）：\n" + target;
            return kWriteFailed;
        }
    }
    RegisterUninstall(dir);
    return kOk;
}

// Deletes a file, retrying for a few seconds (the uninstaller that launched us may still be exiting)
bool DeleteWithRetry(const std::wstring& path, int tries = 25)
{
    for (int i = 0; i < tries; ++i) {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) {
            return true;
        }
        Sleep(200);
    }
    return !FileExists(path);
}

// deferFile: a file that is still in use (the uninstaller that started us); it is left for the
// caller to delete once that process has exited.
int DoUninstall(const std::wstring& dir, std::wstring& error, const std::wstring& deferFile = std::wstring())
{
    if (IsAeRunning()) {
        error = L"After Effects 正在运行，插件文件被占用。请先关闭 AE。";
        return kAeRunning;
    }
    if (!FileExists(Join(dir, L"DragSpeed.aex")) && !FileExists(Join(dir, L"DragSpeedHook.aex")) &&
        !FileExists(Join(dir, kUninstallExe))) {
        UnregisterUninstall(dir);
        error = L"在以下位置没有找到 DragSpeed：\n" + dir;
        return kNotInstalled;
    }
    bool ok = true;
    for (const auto& f : kPayload) {
        const std::wstring path = Join(dir, f.relPath);
        if (!deferFile.empty() && _wcsicmp(path.c_str(), deferFile.c_str()) == 0) {
            continue;
        }
        ok &= DeleteWithRetry(path);
    }
    for (const wchar_t* d : kPayloadDirs) {
        RemoveDirectoryW(Join(dir, d).c_str());
    }
    RemoveDirectoryW(dir.c_str()); // only if now empty
    UnregisterUninstall(dir);
    if (!ok) {
        error = L"部分文件无法删除，请手动删除：\n" + dir;
        return kWriteFailed;
    }
    return kOk;
}

void DeleteSavedSettings()
{
    wchar_t appData[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH) == 0) {
        return;
    }
    const std::wstring dir = Join(appData, L"DragSpeed");
    DeleteFileW(Join(dir, L"settings.ini").c_str());
    RemoveDirectoryW(dir.c_str());
}

// Runs this exe again with `args`, elevated (UAC prompt). Returns its exit code, or kElevateFailed.
int RunSelfElevated(const std::wstring& exe, const std::wstring& args, bool wait = true)
{
    SHELLEXECUTEINFOW sei{};
    sei.cbSize       = sizeof(sei);
    sei.fMask        = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb       = L"runas";
    sei.lpFile       = exe.c_str();
    sei.lpParameters = args.c_str();
    sei.nShow        = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) {
        return kElevateFailed;
    }
    DWORD code = kOk;
    if (wait) {
        WaitForSingleObject(sei.hProcess, INFINITE);
        GetExitCodeProcess(sei.hProcess, &code);
    }
    CloseHandle(sei.hProcess);
    return static_cast<int>(code);
}

std::wstring MessageForCode(int code)
{
    switch (code) {
    case kAeRunning:     return L"After Effects 正在运行，插件文件被占用。请先关闭 AE 再试。";
    case kWriteFailed:   return L"写入或删除文件失败，请检查目录权限。";
    case kNotInstalled:  return L"没有找到已安装的 DragSpeed。";
    case kElevateFailed: return L"没有获得管理员权限（已取消或被拒绝）。";
    default:             return L"操作失败（错误码 " + std::to_wstring(code) + L"）。";
    }
}

// ---------------------------------------------------------------------------------------------
// Command line
// ---------------------------------------------------------------------------------------------
struct Args {
    bool         silent    = false;
    bool         uninstall = false;
    bool         inTemp    = false; // uninstaller: running from its %TEMP% copy
    std::vector<std::wstring> dirs; // every /D=<folder>
    std::wstring dir;               // the first one (the uninstaller works on one folder)
};

Args ParseArgs()
{
    Args a;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        const std::wstring s = argv[i];
        if (_wcsicmp(s.c_str(), L"/S") == 0) {
            a.silent = true;
        } else if (_wcsicmp(s.c_str(), L"/uninstall") == 0) {
            a.uninstall = true;
        } else if (_wcsicmp(s.c_str(), L"/intemp") == 0) {
            a.inTemp = true;
        } else if (s.size() > 3 && _wcsnicmp(s.c_str(), L"/D=", 3) == 0) {
            a.dirs.push_back(Trim(s.substr(3)));
        }
    }
    if (argv) {
        LocalFree(argv);
    }
    if (!a.dirs.empty()) {
        a.dir = a.dirs.front();
    }
    return a;
}

std::wstring Quote(const std::wstring& s) { return L"\"" + s + L"\""; }

// ---------------------------------------------------------------------------------------------
// UI helpers (system-DPI aware; all coordinates are in 96-DPI units and scaled)
// ---------------------------------------------------------------------------------------------
int g_dpi = 96;
int S(int v) { return MulDiv(v, g_dpi, 96); }

HFONT MakeFont(int px, int weight)
{
    return CreateFontW(-S(px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
}

void InitDpi()
{
    HDC dc = GetDC(nullptr);
    if (dc) {
        g_dpi = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(nullptr, dc);
    }
}

int Ask(HWND owner, const std::wstring& text, UINT flags)
{
    return MessageBoxW(owner, text.c_str(), (std::wstring(kProductName) + L" 安装程序").c_str(), flags);
}

} // namespace

#if defined(DS_SETUP)
// =============================================================================================
// Setup.exe
// =============================================================================================
namespace {

enum CtrlId {
    IDC_LIST        = 201,
    IDC_BTN_ADD     = 203,
    IDC_LBL_STATUS  = 204,
    IDC_BTN_INSTALL = 205,
    IDC_BTN_UNINST  = 206,
};

enum ListColumn { kColVersion = 0, kColState = 1, kColDir = 2 };

struct Target {
    std::wstring name; // "Adobe After Effects 2024" or "自定义位置"
    std::wstring dir;  // ...\Plug-ins\DragSpeed
};

std::vector<Target> g_targets; // one per list row
HWND  g_list      = nullptr;
HFONT g_font      = nullptr;
HFONT g_titleFont = nullptr;

bool IsInstalledAt(const std::wstring& dir)
{
    return FileExists(Join(dir, L"DragSpeed.aex"));
}

// Every installed After Effects, plus any other folder DragSpeed is already installed in.
std::vector<Target> CollectTargets()
{
    std::vector<Target> targets;
    for (const AeInstall& ae : DetectAfterEffects()) {
        targets.push_back({ae.name, NormalizeInstallDir(ae.pluginDir)});
    }
    for (const std::wstring& d : RecordedInstallDirs()) {
        bool known = false;
        for (const Target& t : targets) {
            known |= SameDir(t.dir, d);
        }
        if (!known) {
            targets.push_back({AeNameForDir(d), d});
        }
    }
    if (targets.empty()) {
        targets.push_back({L"Adobe After Effects 2026（未检测到 AE，默认位置）", NormalizeInstallDir(kDefaultPlugin)});
    }
    return targets;
}

// The folders a silent run uses when no /D= is given
std::vector<std::wstring> DefaultDirs(bool uninstall)
{
    std::vector<std::wstring> dirs;
    if (uninstall) {
        return RecordedInstallDirs();
    }
    for (const Target& t : CollectTargets()) {
        dirs.push_back(t.dir);
    }
    return dirs;
}

void SetCell(int row, int col, const std::wstring& text)
{
    LVITEMW it{};
    it.iSubItem = col;
    it.pszText  = const_cast<LPWSTR>(text.c_str());
    SendMessageW(g_list, LVM_SETITEMTEXTW, static_cast<WPARAM>(row), reinterpret_cast<LPARAM>(&it));
}

bool RowChecked(int row)
{
    const UINT state = static_cast<UINT>(SendMessageW(g_list, LVM_GETITEMSTATE, static_cast<WPARAM>(row), LVIS_STATEIMAGEMASK));
    return ((state & LVIS_STATEIMAGEMASK) >> 12) == 2;
}

void SetRowChecked(int row, bool checked)
{
    LVITEMW it{};
    it.stateMask = LVIS_STATEIMAGEMASK;
    it.state     = INDEXTOSTATEIMAGEMASK(checked ? 2 : 1);
    SendMessageW(g_list, LVM_SETITEMSTATE, static_cast<WPARAM>(row), reinterpret_cast<LPARAM>(&it));
}

void AddRow(const Target& t, bool checked)
{
    LVITEMW it{};
    it.mask    = LVIF_TEXT;
    it.iItem   = static_cast<int>(g_targets.size());
    it.pszText = const_cast<LPWSTR>(t.name.c_str());
    const int row = static_cast<int>(SendMessageW(g_list, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&it)));
    g_targets.push_back(t);
    SetCell(row, kColState, IsInstalledAt(t.dir) ? L"已安装" : L"未安装");
    SetCell(row, kColDir, t.dir);
    SetRowChecked(row, checked);
}

void RefreshStates()
{
    for (size_t i = 0; i < g_targets.size(); ++i) {
        SetCell(static_cast<int>(i), kColState, IsInstalledAt(g_targets[i].dir) ? L"已安装" : L"未安装");
    }
}

std::vector<Target> CheckedTargets(bool installedOnly)
{
    std::vector<Target> out;
    for (size_t i = 0; i < g_targets.size(); ++i) {
        if (RowChecked(static_cast<int>(i)) && (!installedOnly || IsInstalledAt(g_targets[i].dir))) {
            out.push_back(g_targets[i]);
        }
    }
    return out;
}

std::wstring NameList(const std::vector<Target>& targets)
{
    std::wstring s;
    for (const Target& t : targets) {
        s += L"  • " + t.name + L"\n";
    }
    return s;
}

void UpdateStatus(HWND wnd)
{
    const auto checked = CheckedTargets(false);
    const auto installed = CheckedTargets(true);
    std::wstring status;
    if (checked.empty()) {
        status = L"请勾选要安装到的 After Effects 版本（可多选）。";
    } else {
        status = L"已勾选 " + std::to_wstring(checked.size()) + L" 个位置";
        if (!installed.empty()) {
            status += L"，其中 " + std::to_wstring(installed.size()) + L" 个已安装（点“安装”会覆盖更新）";
        }
        status += L"。";
        for (const Target& t : checked) {
            if (!LooksLikeAePluginDir(t.dir)) {
                status += L"\n注意：“" + t.dir + L"”的上级目录中没有 AfterFX.exe。";
                break;
            }
        }
    }
    SetWindowTextW(GetDlgItem(wnd, IDC_LBL_STATUS), status.c_str());
    EnableWindow(GetDlgItem(wnd, IDC_BTN_INSTALL), !checked.empty());
    EnableWindow(GetDlgItem(wnd, IDC_BTN_UNINST), !installed.empty());
}

void OnAddFolder(HWND wnd)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        return;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(L"选择 After Effects 的 Plug-ins 文件夹");
    std::wstring start = g_targets.empty() ? std::wstring() : ParentDir(g_targets.front().dir);
    while (!start.empty() && !DirExists(start)) {
        start = ParentDir(start);
    }
    if (!start.empty()) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
            dlg->SetFolder(item);
            item->Release();
        }
    }
    if (SUCCEEDED(dlg->Show(wnd))) {
        IShellItem* result = nullptr;
        if (SUCCEEDED(dlg->GetResult(&result))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(result->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                const std::wstring dir = NormalizeInstallDir(path);
                CoTaskMemFree(path);
                bool found = false;
                for (size_t i = 0; i < g_targets.size(); ++i) {
                    if (SameDir(g_targets[i].dir, dir)) {
                        SetRowChecked(static_cast<int>(i), true);
                        found = true;
                    }
                }
                if (!found) {
                    AddRow({AeNameForDir(dir), dir}, true);
                }
            }
            result->Release();
        }
    }
    dlg->Release();
    UpdateStatus(wnd);
}

bool WaitUntilAeClosed(HWND wnd)
{
    while (IsAeRunning()) {
        if (Ask(wnd, L"After Effects 正在运行，插件文件会被占用。\n\n请先保存工程并关闭所有 After Effects，然后点“重试”。",
                MB_RETRYCANCEL | MB_ICONWARNING) != IDRETRY) {
            return false;
        }
    }
    return true;
}

// Installs into / uninstalls from every folder. Asks for admin rights once (UAC) when any folder
// needs it; the elevated copy then does all of them. Returns the first failure, or kOk.
int RunForDirs(const std::vector<std::wstring>& dirs, bool uninstall, std::wstring& error)
{
    bool needAdmin = false;
    for (const std::wstring& d : dirs) {
        needAdmin |= uninstall ? UninstallNeedsElevation(d) : (!IsElevated() && !CanWriteTo(d));
    }
    if (needAdmin) {
        std::wstring args = std::wstring(L"/S ") + (uninstall ? L"/uninstall" : L"");
        for (const std::wstring& d : dirs) {
            args += L" " + Quote(L"/D=" + d);
        }
        return RunSelfElevated(ExePath(), args);
    }
    int result = kOk;
    for (const std::wstring& d : dirs) {
        std::wstring err;
        const int code = uninstall ? DoUninstall(d, err) : DoInstall(d, err);
        if (code != kOk && result == kOk) {
            result = code;
            error = err;
        }
    }
    return result;
}

void OnInstall(HWND wnd)
{
    const auto targets = CheckedTargets(false);
    if (targets.empty()) {
        Ask(wnd, L"请先勾选要安装到的 After Effects 版本。", MB_OK | MB_ICONWARNING);
        return;
    }
    for (const Target& t : targets) {
        if (!LooksLikeAePluginDir(t.dir) &&
            Ask(wnd, L"上级目录中没有找到 AfterFX.exe，这里可能不是 After Effects 的 Plug-ins 目录：\n\n" + t.dir +
                         L"\n\n仍然安装到这里吗？",
                MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
            return;
        }
    }
    if (!WaitUntilAeClosed(wnd)) {
        return;
    }
    std::vector<std::wstring> dirs;
    for (const Target& t : targets) {
        dirs.push_back(t.dir);
    }
    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    std::wstring error;
    const int code = RunForDirs(dirs, false, error);
    RefreshStates();
    UpdateStatus(wnd);
    if (code == kOk) {
        Ask(wnd, L"安装完成！已安装到：\n\n" + NameList(targets) +
                 L"\n请重新启动 After Effects。之后可在“动画 → 关键帧辅助 → DragSpeed 拖动变速设置...”中调整设置。\n\n"
                 L"卸载：Windows“设置 → 应用”中的“" + std::wstring(kProductName) + L" (版本)”，或再次运行本安装程序。",
            MB_OK | MB_ICONINFORMATION);
        DestroyWindow(wnd);
        return;
    }
    Ask(wnd, error.empty() ? MessageForCode(code) : error, MB_OK | MB_ICONERROR);
}

void OnUninstall(HWND wnd)
{
    const auto targets = CheckedTargets(true);
    if (targets.empty()) {
        Ask(wnd, L"勾选的版本中没有已安装的 DragSpeed。", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (Ask(wnd, L"确定要从以下版本卸载 DragSpeed 吗？\n\n" + NameList(targets), MB_YESNO | MB_ICONQUESTION) != IDYES ||
        !WaitUntilAeClosed(wnd)) {
        return;
    }
    std::vector<std::wstring> dirs;
    for (const Target& t : targets) {
        dirs.push_back(t.dir);
    }
    std::wstring error;
    const int code = RunForDirs(dirs, true, error);
    RefreshStates();
    UpdateStatus(wnd);
    if (code != kOk) {
        Ask(wnd, error.empty() ? MessageForCode(code) : error, MB_OK | MB_ICONERROR);
        return;
    }
    // Settings are shared by all AE versions: offer to delete them only when no copy is left
    if (RecordedInstallDirs().empty()) {
        if (Ask(wnd, L"卸载完成。\n\n是否同时删除保存的插件设置？", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
            DeleteSavedSettings();
        }
    } else {
        Ask(wnd, L"卸载完成。", MB_OK | MB_ICONINFORMATION);
    }
}

LRESULT CALLBACK SetupWndProc(HWND wnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE: {
        g_font      = MakeFont(14, FW_NORMAL);
        g_titleFont = MakeFont(20, FW_SEMIBOLD);
        auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id,
                        HFONT font, DWORD exStyle = 0) {
            HWND c = CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), wnd,
                                     reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            return c;
        };
        make(L"STATIC", (std::wstring(kProductName) + L"  v" + VersionString()).c_str(), 0, 20, 14, 560, 30, 0, g_titleFont);
        make(L"STATIC", (std::wstring(L"作者：") + DRAGSPEED_AUTHOR_W +
                         L"        拖动 Playhead 录制变速曲线 · AI 光流补帧 · 无需预合成").c_str(),
             0, 20, 46, 560, 22, 0, g_font);
        make(L"STATIC", L"安装到这些 After Effects 版本（可多选，适用于 AE 2018 及以上）：", 0, 20, 80, 560, 22, 0, g_font);

        g_list = make(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_TABSTOP,
                      20, 104, 560, 150, IDC_LIST, g_font, WS_EX_CLIENTEDGE);
        SendMessageW(g_list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT);
        const struct { const wchar_t* title; int width; } cols[] = {
            {L"After Effects 版本", 210}, {L"状态", 70}, {L"插件位置", 270}};
        for (int i = 0; i < 3; ++i) {
            LVCOLUMNW c{};
            c.mask    = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<LPWSTR>(cols[i].title);
            c.cx      = S(cols[i].width);
            SendMessageW(g_list, LVM_INSERTCOLUMNW, i, reinterpret_cast<LPARAM>(&c));
        }
        for (const Target& t : CollectTargets()) {
            AddRow(t, true); // every detected version is checked by default
        }

        make(L"BUTTON", L"添加其他位置...", BS_PUSHBUTTON | WS_TABSTOP, 20, 262, 130, 28, IDC_BTN_ADD, g_font);
        make(L"STATIC", L"", 0, 20, 298, 560, 42, IDC_LBL_STATUS, g_font);

        make(L"BUTTON", L"卸载所选", BS_PUSHBUTTON | WS_TABSTOP, 20, 346, 100, 32, IDC_BTN_UNINST, g_font);
        make(L"BUTTON", L"安装", BS_DEFPUSHBUTTON | WS_TABSTOP, 384, 346, 96, 32, IDC_BTN_INSTALL, g_font);
        make(L"BUTTON", L"取消", BS_PUSHBUTTON | WS_TABSTOP, 486, 346, 94, 32, IDCANCEL, g_font);
        UpdateStatus(wnd);
        return 0;
    }
    case WM_NOTIFY: {
        const auto* nm = reinterpret_cast<const NMHDR*>(lParam);
        if (nm && nm->idFrom == IDC_LIST && nm->code == LVN_ITEMCHANGED) {
            const auto* lv = reinterpret_cast<const NMLISTVIEW*>(lParam);
            if (lv->uChanged & LVIF_STATE) {
                UpdateStatus(wnd); // a checkbox was toggled
            }
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetBkMode(dc, TRANSPARENT);
        if (GetDlgCtrlID(reinterpret_cast<HWND>(lParam)) == IDC_LBL_STATUS) {
            SetTextColor(dc, RGB(70, 70, 70));
        }
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
    }
    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        if (id == IDC_BTN_ADD) {
            OnAddFolder(wnd);
        } else if (id == IDC_BTN_INSTALL) {
            OnInstall(wnd);
        } else if (id == IDC_BTN_UNINST) {
            OnUninstall(wnd);
        } else if (id == IDCANCEL) {
            DestroyWindow(wnd);
        }
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(wnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(wnd, msg, wParam, lParam);
}

int RunSetupUi(HINSTANCE inst)
{
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = SetupWndProc;
    wc.hInstance     = inst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = L"DragSpeedSetupWindow";
    RegisterClassExW(&wc);

    RECT rc{0, 0, S(600), S(394)};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    const int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2, y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    HWND wnd = CreateWindowExW(0, wc.lpszClassName, (std::wstring(kProductName) + L" 安装程序").c_str(), style,
                               x, y, w, h, nullptr, nullptr, inst, nullptr);
    if (!wnd) {
        return kWriteFailed;
    }
    ShowWindow(wnd, SW_SHOWNORMAL);
    UpdateWindow(wnd);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(wnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return kOk;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int)
{
    InitDpi();
    const Args args = ParseArgs();
    if (args.silent) {
        // /S [/uninstall] [/D=<folder> ...]: without /D= every detected AE version (install) or
        // every recorded install (uninstall) is used.
        const std::vector<std::wstring> dirs = args.dirs.empty() ? DefaultDirs(args.uninstall) : args.dirs;
        if (dirs.empty()) {
            return args.uninstall ? kNotInstalled : kWriteFailed;
        }
        std::wstring error;
        return RunForDirs(dirs, args.uninstall, error);
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const int r = RunSetupUi(inst);
    CoUninitialize();
    return r;
}

#elif defined(DS_UNINSTALLER)
// =============================================================================================
// Uninstall_DragSpeed.exe (lives in the install folder)
// =============================================================================================
namespace {

// Shortly after we (and the stage-1 uninstaller waiting for us) have exited: delete the original
// uninstaller, the then-empty install folders (rmdir without /s never removes anything else) and
// our own %TEMP% copy.
void ScheduleCleanup(const std::wstring& dir)
{
    wchar_t sysDir[MAX_PATH] = {};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring cmd = Quote(Join(sysDir, L"cmd.exe")) + L" /c ping 127.0.0.1 -n 3 > nul";
    if (!dir.empty()) {
        cmd += L" & del /f /q " + Quote(Join(dir, kUninstallExe));
        for (const wchar_t* d : kPayloadDirs) {
            cmd += L" & rmdir " + Quote(Join(dir, d));
        }
        cmd += L" & rmdir " + Quote(dir);
    }
    cmd += L" & del /f /q " + Quote(ExePath());
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int)
{
    InitDpi();
    const Args args = ParseArgs();

    if (!args.inTemp) {
        // Stage 1 (in the install folder): run a copy from %TEMP% so this exe and its folder can be
        // deleted, then exit at once. The copy asks for elevation only if the folder needs it.
        const std::wstring dir = ParentDir(ExePath());
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const std::wstring copy = Join(tmp, L"DragSpeed_Uninstall_" + std::to_wstring(GetCurrentProcessId()) + L".exe");
        if (!CopyFileW(ExePath().c_str(), copy.c_str(), FALSE)) {
            if (!args.silent) {
                Ask(nullptr, L"无法启动卸载程序（复制到临时目录失败）。", MB_OK | MB_ICONERROR);
            }
            return kWriteFailed;
        }
        const std::wstring params = std::wstring(L"/intemp ") + (args.silent ? L"/S " : L"") + Quote(L"/D=" + dir);
        // Wait for the copy and pass its result on, so "Uninstall_DragSpeed.exe /S" reports the
        // real outcome. (The copy deletes this exe only after we have exited.)
        int code = kOk;
        if (UninstallNeedsElevation(dir)) {
            code = RunSelfElevated(copy, params, true);
            if (code == kElevateFailed) {
                DeleteFileW(copy.c_str());
                if (!args.silent) {
                    Ask(nullptr, MessageForCode(kElevateFailed), MB_OK | MB_ICONERROR);
                }
            }
        } else {
            SHELLEXECUTEINFOW sei{};
            sei.cbSize       = sizeof(sei);
            sei.fMask        = SEE_MASK_NOCLOSEPROCESS;
            sei.lpVerb       = L"open";
            sei.lpFile       = copy.c_str();
            sei.lpParameters = params.c_str();
            sei.lpDirectory  = tmp;
            sei.nShow        = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&sei) || !sei.hProcess) {
                DeleteFileW(copy.c_str());
                return kWriteFailed;
            }
            WaitForSingleObject(sei.hProcess, INFINITE);
            DWORD exitCode = kOk;
            GetExitCodeProcess(sei.hProcess, &exitCode);
            CloseHandle(sei.hProcess);
            code = static_cast<int>(exitCode);
        }
        return code;
    }

    // Stage 2 (the %TEMP% copy): do the uninstall. Never keep the install folder as the working
    // directory, or Windows cannot remove the (then empty) folder.
    {
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        SetCurrentDirectoryW(tmp);
    }
    const std::wstring dir = args.dir;
    int code = kCancelled;
    if (args.silent) {
        std::wstring error;
        code = DoUninstall(dir, error, Join(dir, kUninstallExe));
    } else if (Ask(nullptr, L"确定要卸载 " + std::wstring(kProductName) + L" 吗？\n\n安装位置：\n" + dir,
                   MB_YESNO | MB_ICONQUESTION) == IDYES) {
        while (IsAeRunning() &&
               Ask(nullptr, L"After Effects 正在运行，插件文件会被占用。\n\n请先保存工程并关闭 After Effects，然后点“重试”。",
                   MB_RETRYCANCEL | MB_ICONWARNING) == IDRETRY) {
        }
        if (IsAeRunning()) {
            code = kAeRunning;
        } else {
            std::wstring error;
            code = DoUninstall(dir, error, Join(dir, kUninstallExe));
            if (code == kOk) {
                if (Ask(nullptr, L"卸载完成。\n\n是否同时删除保存的插件设置？", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
                    DeleteSavedSettings();
                }
            } else {
                Ask(nullptr, error.empty() ? MessageForCode(code) : error, MB_OK | MB_ICONERROR);
            }
        }
    }
    ScheduleCleanup(code == kOk ? dir : std::wstring());
    return code;
}

#else
#error "Define DS_SETUP or DS_UNINSTALLER"
#endif
