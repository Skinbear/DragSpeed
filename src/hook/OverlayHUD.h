#pragma once

#include <windows.h>
#include <cstdint>

namespace dragspeed {

// Small translucent popup next to the cursor showing the current drag speed while scrubbing.
// Drawn into a cached premultiplied-alpha DIB (re-created only when the display scale changes) and
// shown as a click-through layered window.
class OverlayHUD {
public:
    void Initialize();
    void Shutdown();

    // dpiScale: display scale of the monitor under the cursor (1.0 = 100%)
    void ShowAndUpdate(
        int cursorScreenX,
        int cursorScreenY,
        double speedRatio,
        int backendMode,
        double dpiScale);

    void Hide();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    bool EnsureSurface(double dpiScale);
    void ReleaseSurface();
    void RenderLayeredPill(double speedRatio, int backendMode);

    HWND      m_hwnd      = nullptr;
    HINSTANCE m_module    = nullptr;
    bool      m_visible   = false;
    double    m_lastRatio = -1.0;

    // Cached drawing surface for the current scale
    double    m_scale     = 0.0;
    int       m_width     = 0;
    int       m_height    = 0;
    HDC       m_memDC     = nullptr;
    HBITMAP   m_bmp       = nullptr;
    HGDIOBJ   m_oldBmp    = nullptr;
    uint32_t* m_bits      = nullptr;
    HFONT     m_font      = nullptr;
    HGDIOBJ   m_oldFont   = nullptr;
};

} // namespace dragspeed
