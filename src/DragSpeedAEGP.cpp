#include "common/DsLog.h"
#include "AEConfig.h"
#include "entry.h"
#include "AE_GeneralPlug.h"
#include "AEGP_SuiteHandler.h"

#include "common/DragSpeedShared.h"
#include "common/HostStrings.h"
#include "hook/TimelineHookWin32.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string>

namespace {

SPBasicSuite*        g_picaBasicP = nullptr;
AEGP_PluginID        g_pluginId   = 0;
AEGP_Command         g_settingsCmd = 0;
DragSpeedSettings    g_settings{};
bool                 g_hookInitialized = false;
bool                 g_hookDisabled    = false; // no interactive UI (aerender): never hook

// ---------------------------------------------------------------------------
// Settings persistence: %APPDATA%\DragSpeed\settings.ini (survives AE restarts and plug-in updates)
// ---------------------------------------------------------------------------
std::wstring SettingsIniPath(bool createDir)
{
    wchar_t appData[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
    if (n == 0 || n >= MAX_PATH - 40) {
        return std::wstring();
    }
    std::wstring dir = std::wstring(appData) + L"\\DragSpeed";
    if (createDir) {
        CreateDirectoryW(dir.c_str(), nullptr);
    }
    return dir + L"\\settings.ini";
}

double IniReadDouble(const std::wstring& path, const wchar_t* key, double fallback, double lo, double hi)
{
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"DragSpeed", key, L"", buf, 63, path.c_str());
    if (buf[0] == 0) {
        return fallback;
    }
    wchar_t* endP = nullptr;
    const double v = std::wcstod(buf, &endP);
    return (endP != buf && v >= lo && v <= hi) ? v : fallback;
}

void IniWriteDouble(const std::wstring& path, const wchar_t* key, double v)
{
    wchar_t buf[64] = {};
    _snwprintf(buf, 63, L"%.6g", v);
    WritePrivateProfileStringW(L"DragSpeed", key, buf, path.c_str());
}

void LoadSettingsFromDisk(DragSpeedSettings& s)
{
    const std::wstring path = SettingsIniPath(false);
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    s.enabled          = IniReadDouble(path, L"Enabled", s.enabled ? 1 : 0, 0, 1) != 0.0;
    s.triggerMode      = static_cast<int>(IniReadDouble(path, L"TriggerMode", s.triggerMode, 0, 1));
    s.backendMode      = static_cast<int>(IniReadDouble(path, L"BackendMode", s.backendMode, 0, 2));
    s.autoExtendLayer  = IniReadDouble(path, L"AutoExtendLayer", s.autoExtendLayer ? 1 : 0, 0, 1) != 0.0;
    s.dragSmoothingMs  = IniReadDouble(path, L"DragSmoothingMs", s.dragSmoothingMs, 0.0, 300.0);
    s.disableGpu       = IniReadDouble(path, L"DisableGpu", s.disableGpu ? 1 : 0, 0, 1) != 0.0;
    dragspeed::DsLog("Settings loaded: trigger=%d backend=%d enabled=%d smoothing=%.0f ms",
                     s.triggerMode, s.backendMode, s.enabled ? 1 : 0, s.dragSmoothingMs);
}

void SaveSettingsToDisk(const DragSpeedSettings& s)
{
    const std::wstring path = SettingsIniPath(true);
    if (path.empty()) {
        return;
    }
    IniWriteDouble(path, L"Enabled", s.enabled ? 1 : 0);
    IniWriteDouble(path, L"TriggerMode", s.triggerMode);
    IniWriteDouble(path, L"BackendMode", s.backendMode);
    IniWriteDouble(path, L"AutoExtendLayer", s.autoExtendLayer ? 1 : 0);
    IniWriteDouble(path, L"DragSmoothingMs", s.dragSmoothingMs);
    IniWriteDouble(path, L"DisableGpu", s.disableGpu ? 1 : 0);
    dragspeed::DsLog("Settings saved: trigger=%d backend=%d enabled=%d smoothing=%.0f ms",
                     s.triggerMode, s.backendMode, s.enabled ? 1 : 0, s.dragSmoothingMs);
}

// Native Win32 Settings Modal Dialog built dynamically in memory (zero external .rc dialog dependency)
enum SettingsCtrlId {
    IDC_CHK_ENABLE      = 101,
    IDC_CMB_TRIGGER     = 105,
    IDC_CMB_BACKEND     = 106,
    IDC_CHK_AUTO_EXTEND = 107,
    IDC_EDIT_SMOOTHING  = 108,
    IDC_BTN_ABOUT       = 109,
    IDC_CHK_NO_GPU      = 110
};

// The dialog is laid out in 96-DPI units and scaled to the display scale of the AE window.
double g_dialogScale = 1.0;
HFONT  g_dialogFont  = nullptr; // created per dialog (for its scale), deleted in WM_DESTROY

int DlgPx(int v)
{
    return static_cast<int>(v * g_dialogScale + 0.5);
}

double WindowDpiScale(HWND hwnd)
{
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    static const auto s_getDpi = reinterpret_cast<GetDpiForWindowFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    const UINT dpi = (s_getDpi && hwnd) ? s_getDpi(hwnd) : 96;
    return (dpi >= 72 && dpi <= 480) ? dpi / 96.0 : 1.0;
}

HINSTANCE ThisModule()
{
    HMODULE mod = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&WindowDpiScale), &mod);
    return mod;
}

LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE: {
        g_dialogFont = CreateFontW(
            -DlgPx(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        HFONT hFont = g_dialogFont;

        auto makeCtrl = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h, int id) {
            HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, DlgPx(x), DlgPx(y), DlgPx(w), DlgPx(h),
                                     hwnd, reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), ThisModule(), nullptr);
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);
            return c;
        };

        const auto& s = g_settings;
        wchar_t buf[64] = {0};

        HWND chkEn = makeCtrl(L"BUTTON", L"启用拖动 Playhead 变速", BS_AUTOCHECKBOX, 20, 18, 390, 24, IDC_CHK_ENABLE);
        SendMessageW(chkEn, BM_SETCHECK, s.enabled ? BST_CHECKED : BST_UNCHECKED, 0);

        makeCtrl(L"STATIC", L"触发手势:", 0, 20, 56, 110, 22, 0);
        HWND cmbTrig = makeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 140, 52, 300, 120, IDC_CMB_TRIGGER);
        SendMessageW(cmbTrig, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"直接左键拖动 Playhead 中部竖线"));
        SendMessageW(cmbTrig, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"按住 Ctrl 拖动 Playhead（竖线或顶部滑块）"));
        SendMessageW(cmbTrig, CB_SETCURSEL, s.triggerMode, 0);

        makeCtrl(L"STATIC", L"自动补帧内核:", 0, 20, 92, 110, 22, 0);
        HWND cmbBack = makeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 140, 88, 300, 120, IDC_CMB_BACKEND);
        SendMessageW(cmbBack, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"内置 AI 光流补帧 + 快放动态模糊（推荐）"));
        SendMessageW(cmbBack, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"AE 原生时间重映射 + 像素运动"));
        SendMessageW(cmbBack, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"优先使用图层上的 Twixtor Pro / SpeedX"));
        SendMessageW(cmbBack, CB_SETCURSEL, s.backendMode, 0);

        HWND chkExt = makeCtrl(L"BUTTON", L"慢放时自动延长图层出点（无需预合成）", BS_AUTOCHECKBOX, 20, 128, 390, 24, IDC_CHK_AUTO_EXTEND);
        SendMessageW(chkExt, BM_SETCHECK, s.autoExtendLayer ? BST_CHECKED : BST_UNCHECKED, 0);

        makeCtrl(L"STATIC", L"防手抖平滑强度 (ms，0 = 关闭，越大越顺滑):", 0, 20, 164, 300, 22, 0);
        _snwprintf(buf, 63, L"%.0f", s.dragSmoothingMs);
        makeCtrl(L"EDIT", buf, WS_BORDER | ES_AUTOHSCROLL, 355, 161, 85, 24, IDC_EDIT_SMOOTHING);

        HWND chkGpu = makeCtrl(L"BUTTON", L"不使用显卡补帧（显卡驱动异常时勾选，重启 AE 生效）", BS_AUTOCHECKBOX,
                               20, 198, 390, 24, IDC_CHK_NO_GPU);
        SendMessageW(chkGpu, BM_SETCHECK, s.disableGpu ? BST_CHECKED : BST_UNCHECKED, 0);

        makeCtrl(L"BUTTON", L"关于", 0, 20, 238, 80, 30, IDC_BTN_ABOUT);
        makeCtrl(L"BUTTON", L"保存", BS_DEFPUSHBUTTON, 240, 238, 95, 30, IDOK);
        makeCtrl(L"BUTTON", L"取消", 0, 345, 238, 95, 30, IDCANCEL);
        return 0;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        if (id == IDOK) {
            auto& s = g_settings;
            s.enabled         = (SendMessageW(GetDlgItem(hwnd, IDC_CHK_ENABLE), BM_GETCHECK, 0, 0) == BST_CHECKED);
            s.autoExtendLayer = (SendMessageW(GetDlgItem(hwnd, IDC_CHK_AUTO_EXTEND), BM_GETCHECK, 0, 0) == BST_CHECKED);

            wchar_t buf[64] = {0};
            GetWindowTextW(GetDlgItem(hwnd, IDC_EDIT_SMOOTHING), buf, 63);
            wchar_t* endP = nullptr;
            const double sm = std::wcstod(buf, &endP);
            if (endP != buf && sm >= 0.0 && sm <= 300.0) s.dragSmoothingMs = sm;

            s.triggerMode = static_cast<int>(SendMessageW(GetDlgItem(hwnd, IDC_CMB_TRIGGER), CB_GETCURSEL, 0, 0));
            s.disableGpu  = (SendMessageW(GetDlgItem(hwnd, IDC_CHK_NO_GPU), BM_GETCHECK, 0, 0) == BST_CHECKED);
            s.backendMode = static_cast<int>(SendMessageW(GetDlgItem(hwnd, IDC_CMB_BACKEND), CB_GETCURSEL, 0, 0));
            SaveSettingsToDisk(s);

            DestroyWindow(hwnd);
            return 0;
        }
        if (id == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == IDC_BTN_ABOUT) {
            wchar_t msgText[512] = {0};
            _snwprintf(msgText, 511,
                       L"DragSpeed 拖动变速  v%d.%d.%d\n\n"
                       L"作者：%ls\n\n"
                       L"拖动 Playhead 录制变速曲线，松手后自动写入关键帧；\n"
                       L"AI 光流补帧，无需预合成。",
                       DRAGSPEED_MAJOR_VERSION, DRAGSPEED_MINOR_VERSION, DRAGSPEED_BUG_VERSION,
                       DRAGSPEED_AUTHOR_W);
            MessageBoxW(hwnd, msgText, L"关于 DragSpeed", MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (g_dialogFont) {
            DeleteObject(g_dialogFont); // the controls are destroyed right after; they no longer draw
            g_dialogFont = nullptr;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ShowDragSpeedSettingsWindow(HWND parentHwnd)
{
    static bool s_registered = false;
    constexpr const wchar_t* kCls = L"DragSpeedSettingsDialogClass";
    if (!s_registered) {
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(WNDCLASSEXW);
        wc.lpfnWndProc   = SettingsWndProc;
        wc.hInstance     = ThisModule(); // the window procedure lives in this DLL
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = kCls;
        RegisterClassExW(&wc);
        s_registered = true;
    }

    RECT rcParent = {200, 200, 1200, 800};
    if (parentHwnd) {
        GetWindowRect(parentHwnd, &rcParent);
    }
    g_dialogScale = WindowDpiScale(parentHwnd);
    RECT rcWnd{0, 0, DlgPx(460), DlgPx(282)}; // client area in 96-DPI units, scaled
    AdjustWindowRectEx(&rcWnd, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_DLGMODALFRAME);
    const int w = rcWnd.right - rcWnd.left;
    const int h = rcWnd.bottom - rcWnd.top;
    const int x = rcParent.left + ((rcParent.right - rcParent.left) - w) / 2;
    const int y = rcParent.top  + ((rcParent.bottom - rcParent.top) - h) / 2;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kCls,
        L"DragSpeed 拖动变速设置",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, w, h,
        parentHwnd, nullptr, ThisModule(), nullptr);

    if (!dlg) {
        return;
    }

    if (parentHwnd) {
        EnableWindow(parentHwnd, FALSE);
    }

    MSG msg{};
    while (IsWindow(dlg)) {
        const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got <= 0) {
            if (got == 0) {
                PostQuitMessage(static_cast<int>(msg.wParam)); // AE is quitting: hand WM_QUIT back to it
            }
            DestroyWindow(dlg);
            break;
        }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (parentHwnd) {
        EnableWindow(parentHwnd, TRUE);
        SetForegroundWindow(parentHwnd);
    }
}

A_Err IdleHook(AEGP_GlobalRefcon /*plugin_refconP*/, AEGP_IdleRefcon /*refconP*/, A_long* max_sleepPL)
{
    if (max_sleepPL) {
        *max_sleepPL = 30;
    }

    if (!g_hookInitialized && !g_hookDisabled && g_picaBasicP) {
        try {
            AEGP_SuiteHandler suites(g_picaBasicP);
            A_Boolean uiSuppressed = FALSE;
            DS_CALL(suites.UtilitySuite6()->AEGP_GetSuppressInteractiveUI(&uiSuppressed));
            if (uiSuppressed) {
                g_hookDisabled = true; // aerender / no UI: nothing to hook, stop retrying
                dragspeed::DsLog("Interactive UI suppressed (e.g. aerender) -> drag hook disabled");
            } else {
                HWND mainHwnd = nullptr;
                DS_CALL(suites.UtilitySuite6()->AEGP_GetMainHWND(&mainHwnd));
                if (mainHwnd) {
                    dragspeed::TimelineHookWin32::Instance().Initialize(
                        g_picaBasicP, g_pluginId, &g_settings);
                    g_hookInitialized = true;
                }
            }
        } catch (...) {
        }
    }

    if (g_hookInitialized) {
        dragspeed::TimelineHookWin32::Instance().OnIdleTick();
        if (max_sleepPL && dragspeed::TimelineHookWin32::Instance().WantsFastIdle()) {
            *max_sleepPL = 8;
        }
    } else if (g_hookDisabled && max_sleepPL) {
        *max_sleepPL = 1000;
    }

    return A_Err_NONE;
}

A_Err UpdateMenuHook(
    AEGP_GlobalRefcon /*plugin_refconPV*/,
    AEGP_UpdateMenuRefcon /*refconPV*/,
    AEGP_WindowType /*active_window*/)
{
    if (g_picaBasicP && g_settingsCmd) {
        try {
            AEGP_SuiteHandler suites(g_picaBasicP);
            DS_CALL(suites.CommandSuite1()->AEGP_EnableCommand(g_settingsCmd));
        } catch (...) {
        }
    }

    return A_Err_NONE;
}

A_Err CommandHook(
    AEGP_GlobalRefcon /*plugin_refconPV*/,
    AEGP_CommandRefcon /*refconPV*/,
    AEGP_Command command,
    AEGP_HookPriority /*hook_priority*/,
    A_Boolean /*already_handledB*/,
    A_Boolean* handledPB)
{
    if (command == g_settingsCmd && g_settingsCmd != 0) {
        dragspeed::DsLog("CommandHook: settings");
        if (handledPB) {
            *handledPB = TRUE;
        }
        HWND mainHwnd = nullptr;
        try {
            AEGP_SuiteHandler suites(g_picaBasicP);
            DS_CALL(suites.UtilitySuite6()->AEGP_GetMainHWND(&mainHwnd));
        } catch (...) {
        }
        ShowDragSpeedSettingsWindow(mainHwnd);
    }
    return A_Err_NONE;
}

A_Err DeathHook(AEGP_GlobalRefcon /*plugin_refconP*/, AEGP_DeathRefcon /*refconP*/)
{
    if (g_hookInitialized) {
        dragspeed::TimelineHookWin32::Instance().Shutdown();
        g_hookInitialized = false;
    }
    return A_Err_NONE;
}

} // namespace

// Required by AEGP_SuiteHandler
// Called when this AE version lacks a suite version we ask for (e.g. a suite newer than the host).
// Logged, because the callers catch the exception and would otherwise fail silently.
void AEGP_SuiteHandler::MissingSuiteError() const
{
    dragspeed::DsLog("Missing AE suite in this AE version (host too old for a suite version we use)");
    throw static_cast<A_Err>(A_Err_MISSING_SUITE);
}

extern "C" DllExport A_Err EntryPointFunc(
    struct SPBasicSuite* pica_basicP,
    A_long /*major_versionL*/,
    A_long /*minor_versionL*/,
    AEGP_PluginID aegp_plugin_id,
    AEGP_GlobalRefcon* /*global_refconP*/)
{
    g_picaBasicP = pica_basicP;
    g_pluginId   = aegp_plugin_id;
    LoadSettingsFromDisk(g_settings);
    dragspeed::DsLog("DragSpeedHook EntryPointFunc (plugin id %d)", static_cast<int>(aegp_plugin_id));

    try {
        AEGP_SuiteHandler suites(pica_basicP);

        if (DS_CALL(suites.CommandSuite1()->AEGP_GetUniqueCommand(&g_settingsCmd)) == A_Err_NONE && g_settingsCmd != 0) {
            // Encoding depends on the AE version (see common/HostStrings.h)
            const std::string menuName = dragspeed::HostMenuString("DragSpeed 拖动变速设置...", "DragSpeed Settings...");
            dragspeed::DsLog("Host AE %d: menu name in %s", dragspeed::HostAppMajorVersion(),
                             menuName == "DragSpeed Settings..." ? "English" : "native encoding");
            DS_CALL(suites.CommandSuite1()->AEGP_InsertMenuCommand(
                g_settingsCmd,
                menuName.c_str(),
                AEGP_Menu_KF_ASSIST,
                AEGP_MENU_INSERT_AT_BOTTOM));
        }

        if (g_settingsCmd != 0) { // only our own menu command, not every AE command
            DS_CALL(suites.RegisterSuite5()->AEGP_RegisterCommandHook(
                g_pluginId, AEGP_HP_BeforeAE, g_settingsCmd, CommandHook, nullptr));
        }
        DS_CALL(suites.RegisterSuite5()->AEGP_RegisterUpdateMenuHook(
            g_pluginId, UpdateMenuHook, nullptr));
        DS_CALL(suites.RegisterSuite5()->AEGP_RegisterIdleHook(
            g_pluginId, IdleHook, nullptr));
        DS_CALL(suites.RegisterSuite5()->AEGP_RegisterDeathHook(
            g_pluginId, DeathHook, nullptr));
    } catch (...) {
        return A_Err_MISSING_SUITE;
    }

    return A_Err_NONE;
}
