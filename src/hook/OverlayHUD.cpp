#include "OverlayHUD.h"
#include "../common/DragSpeedShared.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>

namespace dragspeed {

namespace {
constexpr const wchar_t* kHudClassName = L"DragSpeedOverlayHUDClass";
constexpr int kBaseWidth  = 210; // at 100% display scale
constexpr int kBaseHeight = 38;
constexpr int kBaseFontPx = 15;
constexpr int kBaseGapPx  = 28;  // gap between the pill and the cursor
} // namespace

LRESULT CALLBACK OverlayHUD::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    if (msg == WM_ERASEBKGND) {
        return 1;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void OverlayHUD::Initialize()
{
    if (m_hwnd) {
        return;
    }
    // Register the class under THIS module (the window procedure lives in this DLL, not in AfterFX.exe)
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&OverlayHUD::WndProc), &m_module);

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc   = OverlayHUD::WndProc;
    wc.hInstance     = m_module;
    wc.lpszClassName = kHudClassName;
    wc.hCursor       = LoadCursorW(nullptr, IDC_SIZEWE);
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kHudClassName, L"", WS_POPUP, 0, 0, kBaseWidth, kBaseHeight,
        nullptr, nullptr, m_module, nullptr);
}

void OverlayHUD::Shutdown()
{
    if (m_hwnd) {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    ReleaseSurface();
    if (m_module) {
        UnregisterClassW(kHudClassName, m_module);
    }
    m_visible = false;
}

bool OverlayHUD::EnsureSurface(double dpiScale)
{
    const double scale = std::clamp(dpiScale, 0.75, 4.0);
    if (m_memDC && std::abs(scale - m_scale) < 1e-3) {
        return true;
    }
    ReleaseSurface();
    m_scale  = scale;
    m_width  = static_cast<int>(std::lround(kBaseWidth * scale));
    m_height = static_cast<int>(std::lround(kBaseHeight * scale));

    HDC screenDC = GetDC(nullptr);
    if (!screenDC) {
        return false;
    }
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = m_width;
    bmi.bmiHeader.biHeight      = -m_height; // top-down 32-bit BGRA
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    m_memDC = CreateCompatibleDC(screenDC);
    m_bmp   = CreateDIBSection(screenDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screenDC);
    if (!m_memDC || !m_bmp || !bits) {
        ReleaseSurface();
        return false;
    }
    m_oldBmp = SelectObject(m_memDC, m_bmp);
    m_bits   = static_cast<uint32_t*>(bits);
    m_font   = CreateFontW(-static_cast<int>(std::lround(kBaseFontPx * scale)), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE,
                           FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
    m_oldFont = SelectObject(m_memDC, m_font);
    SetBkMode(m_memDC, TRANSPARENT);
    return true;
}

void OverlayHUD::ReleaseSurface()
{
    if (m_memDC) {
        if (m_oldFont) {
            SelectObject(m_memDC, m_oldFont);
        }
        if (m_oldBmp) {
            SelectObject(m_memDC, m_oldBmp);
        }
    }
    if (m_font) {
        DeleteObject(m_font);
    }
    if (m_bmp) {
        DeleteObject(m_bmp);
    }
    if (m_memDC) {
        DeleteDC(m_memDC);
    }
    m_memDC = nullptr;
    m_bmp = nullptr;
    m_font = nullptr;
    m_oldBmp = m_oldFont = nullptr;
    m_bits = nullptr;
    m_scale = 0.0;
}

void OverlayHUD::ShowAndUpdate(
    int cursorScreenX,
    int cursorScreenY,
    double speedRatio,
    int backendMode,
    double dpiScale)
{
    if (!m_hwnd) {
        Initialize();
    }
    if (!m_hwnd) {
        return;
    }
    const double oldScale = m_scale;
    if (!EnsureSurface(dpiScale)) {
        return;
    }
    if (std::abs(speedRatio - m_lastRatio) >= 0.01 || !m_visible || m_scale != oldScale) {
        RenderLayeredPill(speedRatio, backendMode);
        m_lastRatio = speedRatio;
    }

    const int posX = cursorScreenX - m_width / 2;
    const int posY = cursorScreenY - m_height - static_cast<int>(std::lround(kBaseGapPx * m_scale));
    // Z-order only when it first appears; afterwards just move it
    SetWindowPos(m_hwnd, HWND_TOPMOST, posX, posY, m_width, m_height,
                 SWP_NOACTIVATE | (m_visible ? SWP_NOZORDER : SWP_SHOWWINDOW));
    m_visible = true;
}

void OverlayHUD::Hide()
{
    if (m_hwnd && m_visible) {
        ShowWindow(m_hwnd, SW_HIDE);
        m_visible = false;
        m_lastRatio = -1.0;
    }
}

void OverlayHUD::RenderLayeredPill(double speedRatio, int backendMode)
{
    if (!m_bits) {
        return;
    }

    // Accent colour: blue for slow-mo (<0.93x), green for 1.0x, orange for fast (>1.07x)
    uint8_t accR = 72, accG = 219, accB = 151;
    const wchar_t* modeTag = L"原速";
    if (speedRatio < 0.93) {
        accR = 56; accG = 178; accB = 255;
        modeTag = (backendMode == DS_BACKEND_AE_PIXEL_MOTION) ? L"慢放 · 像素运动" : L"慢放 · 光流补帧";
    } else if (speedRatio > 1.07) {
        accR = 255; accG = 168; accB = 52;
        modeTag = L"快放 · 动态模糊";
    }

    // Rounded pill with premultiplied alpha, drawn directly into the DIB
    uint32_t* px = m_bits;
    const float radius = m_height * 0.5f - 1.0f;
    const float border = 1.3f * static_cast<float>(m_scale);
    for (int y = 0; y < m_height; ++y) {
        for (int x = 0; x < m_width; ++x) {
            float cx = static_cast<float>(x);
            if (cx < radius) cx = radius;
            else if (cx > m_width - 1.0f - radius) cx = m_width - 1.0f - radius;
            const float cy = m_height * 0.5f - 0.5f;
            const float dist = std::hypot(x - cx, y - cy);

            const float cov = std::clamp(radius + 0.5f - dist, 0.0f, 1.0f);
            if (cov <= 0.0f) {
                px[y * m_width + x] = 0;
                continue;
            }
            const bool isBorder = (dist >= radius - border);
            const float alphaF = cov * (isBorder ? 0.95f : 0.88f);
            const uint8_t a = static_cast<uint8_t>(alphaF * 255.0f + 0.5f);
            const uint8_t r = static_cast<uint8_t>((isBorder ? accR : 22) * alphaF + 0.5f);
            const uint8_t g = static_cast<uint8_t>((isBorder ? accG : 25) * alphaF + 0.5f);
            const uint8_t b = static_cast<uint8_t>((isBorder ? accB : 32) * alphaF + 0.5f);
            px[y * m_width + x] = (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) |
                                  (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
        }
    }

    // Text via GDI, then restore the alpha GDI clears on the pixels it draws
    SetTextColor(m_memDC, RGB(accR, accG, accB));
    wchar_t label[96] = {0};
    _snwprintf(label, 95, L"%.2fx   %ls", speedRatio, modeTag);
    const int pad = static_cast<int>(std::lround(10 * m_scale));
    RECT rcText = {pad, 0, m_width - pad, m_height};
    DrawTextW(m_memDC, label, -1, &rcText, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    GdiFlush();
    for (int i = 0; i < m_width * m_height; ++i) {
        const uint32_t c = px[i];
        if ((c >> 24) == 0 && (c & 0x00FFFFFF) != 0) {
            px[i] = c | 0xFF000000u;
        }
    }

    HDC screenDC = GetDC(nullptr);
    POINT ptSrc = {0, 0};
    SIZE  szWnd = {m_width, m_height};
    BLENDFUNCTION blend{};
    blend.BlendOp             = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat         = AC_SRC_ALPHA;
    UpdateLayeredWindow(m_hwnd, screenDC, nullptr, &szWnd, m_memDC, &ptSrc, 0, &blend, ULW_ALPHA);
    if (screenDC) {
        ReleaseDC(nullptr, screenDC);
    }
}

} // namespace dragspeed
