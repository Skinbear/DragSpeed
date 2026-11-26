#include "TimelineHookWin32.h"
#include "../common/DsLog.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace dragspeed {

namespace {

// Matches Adobe After Effects Playhead (CTI) vertical stem colors across Spectrum Dark/Darkest/Light themes,
// including alpha-blended 1px-2px stems over dark gray track backgrounds:
// 1. Spectrum Accent Blue: B >= 125, B - R >= 55, B >= G + 18, R <= 130
// 2. Classic AE Red CTI:   R >= 165, R - G >= 85, R - B >= 85
inline bool IsPlayheadStemColor(uint32_t bgra)
{
    const int b = static_cast<int>(bgra & 0xFF);
    const int g = static_cast<int>((bgra >> 8) & 0xFF);
    const int r = static_cast<int>((bgra >> 16) & 0xFF);

    const bool isSpectrumBlue = (b >= 125) && (r <= 130) && (b - r >= 55) && (b >= g + 18);
    const bool isClassicRed   = (r >= 165) && (r - g >= 85) && (r - b >= 85);
    return isSpectrumBlue || isClassicRed;
}

double QueryWindowDpiScale(HWND hwnd)
{
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    static GetDpiForWindowFn s_getDpi = reinterpret_cast<GetDpiForWindowFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    if (s_getDpi && hwnd) {
        const UINT dpi = s_getDpi(hwnd);
        if (dpi >= 72 && dpi <= 480) {
            return static_cast<double>(dpi) / 96.0;
        }
    }
    return 1.0;
}

} // namespace

namespace {
// Debug only: writes "wallSec,compSec" rows to %TEMP%\<name> for offline timing analysis.
void DumpDragSamplesCsv(const wchar_t* name, const std::vector<DragSample>& samples)
{
    if (!DsLogEnabled()) {
        return;
    }
    wchar_t tmp[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tmp) == 0) {
        return;
    }
    const std::wstring path = std::wstring(tmp) + name;
    if (FILE* f = _wfopen(path.c_str(), L"w")) {
        std::fputs("wall_sec,value\n", f);
        for (const auto& smp : samples) {
            std::fprintf(f, "%.6f,%.6f\n", smp.wallSec, smp.compTimeSec);
        }
        std::fclose(f);
    }
}
} // namespace

// Physical state of the primary mouse button (GetAsyncKeyState reads physical buttons, which are
// swapped for left-handed users).
bool TimelineHookWin32::PrimaryButtonDown()
{
    const int vk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

void TimelineHookWin32::InjectPrimaryButtonUp()
{
    INPUT up{};
    up.type = INPUT_MOUSE;
    up.mi.dwFlags = GetSystemMetrics(SM_SWAPBUTTON) ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
    SendInput(1, &up, sizeof(INPUT));
}

bool ScratchDib::Create(int width, int height)
{
    Destroy();
    HDC screen = GetDC(nullptr);
    if (!screen) {
        return false;
    }
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = width;
    bmi.bmiHeader.biHeight      = -height; // top-down
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    dc  = CreateCompatibleDC(screen);
    bmp = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!dc || !bmp || !bits) {
        Destroy();
        return false;
    }
    old = SelectObject(dc, bmp);
    px  = static_cast<uint32_t*>(bits);
    w   = width;
    h   = height;
    return true;
}

void ScratchDib::Destroy()
{
    if (dc && old) {
        SelectObject(dc, old); // a bitmap still selected into a DC cannot be deleted
    }
    if (bmp) {
        DeleteObject(bmp);
    }
    if (dc) {
        DeleteDC(dc);
    }
    *this = ScratchDib{};
}

TimelineHookWin32& TimelineHookWin32::Instance()
{
    static TimelineHookWin32 s_instance;
    return s_instance;
}

void TimelineHookWin32::Initialize(
    SPBasicSuite* picaBasicP,
    AEGP_PluginID pluginId,
    DragSpeedSettings* settings)
{
    m_picaBasicP  = picaBasicP;
    m_pluginId    = pluginId;
    m_settings    = settings;

    m_stemBuf.Create(512, 64);
    m_colBuf.Create(8, 2048);
    m_headBuf.Create(64, 512); // tall enough for the head + stem test up to 350% display scaling

    m_hud.Initialize();

    if (!m_mouseHook) {
        m_mouseHook = SetWindowsHookExW(
            WH_MOUSE,
            TimelineHookWin32::MouseHookProc,
            nullptr,
            GetCurrentThreadId());
    }

    m_lastHoverProbeClock = std::chrono::steady_clock::now();
}

void TimelineHookWin32::Shutdown()
{
    if (m_isDragging) {
        EndDrag(false);
    }
    if (m_rawRecorder.IsRunning()) {
        m_rawRecorder.Stop();
    }
    if (m_mouseHook) {
        UnhookWindowsHookEx(m_mouseHook);
        m_mouseHook = nullptr;
    }
    m_hud.Shutdown();

    m_stemBuf.Destroy();
    m_colBuf.Destroy();
    m_headBuf.Destroy();
}

bool TimelineHookWin32::WantsFastIdle() const
{
    return m_isDragging || m_pendingCommit;
}

void TimelineHookWin32::OnIdleTick()
{
    if (!m_picaBasicP || !m_settings) {
        return;
    }

    // Safety guard: the button was released but the button-up never reached our hook (e.g. it was
    // released outside AE). Give the queued button-up 150 ms to arrive first, so the drag still
    // ends with the exact release position.
    if (m_isDragging && !PrimaryButtonDown()) {
        const auto now = std::chrono::steady_clock::now();
        if (!m_buttonUpSeen) {
            m_buttonUpSeen  = true;
            m_buttonUpSince = now;
        } else if (now - m_buttonUpSince >= std::chrono::milliseconds(150)) {
            EndDrag(true);
        }
    } else {
        m_buttonUpSeen = false;
    }

    // Execute everything the mouse hook queued (Playhead moves, calibration, keyframe commit).
    ProcessPendingAeWork();

    if (!m_isDragging && !m_pendingCommit && m_settings->enabled) {
        // The full target-layer query costs ~20 AEGP calls (more when it has to search the project),
        // so it runs every 200 ms (1 s while AE is in the background). The Playhead time, which
        // becomes the drag's start A, is still refreshed every tick, so A is never stale.
        const auto now = std::chrono::steady_clock::now();
        DWORD fgPid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &fgPid);
        const auto interval = std::chrono::milliseconds(fgPid == GetCurrentProcessId() ? 200 : 1000);
        if (now - m_lastFullProbe < interval) {
            double t = 0.0;
            if (m_hasEligibleLayer &&
                LayerTimeManager::ReadActiveCompTime(m_picaBasicP, m_cachedCtx.compItemId, t)) {
                m_cachedCtx.compTimeSec = t;
            }
            return;
        }
        m_lastFullProbe = now;

        ActiveLayerContext probeCtx{};
        const bool wasEligible = m_hasEligibleLayer;
        m_hasEligibleLayer = LayerTimeManager::QueryActiveTargetLayer(
            m_picaBasicP, m_pluginId, *m_settings, probeCtx,
            m_cachedCtx.compItemId, m_cachedCtx.layerId);
        if (m_hasEligibleLayer != wasEligible || (m_hasEligibleLayer && probeCtx.layerId != m_cachedCtx.layerId)) {
            DsLog("Target layer: %s (comp item %d, layer %d)", m_hasEligibleLayer ? "ready" : "none",
                  static_cast<int>(probeCtx.compItemId), static_cast<int>(probeCtx.layerId));
        }
        if (m_hasEligibleLayer) {
            m_cachedCtx = probeCtx;
            RunSimulatedDragIfRequested();
        }
    }
}

// Debug-only test hook (active only when %TEMP%\DragSpeed_debug.flag exists):
// %TEMP%\DragSpeed_simulate_drag.txt containing "<endCompSec> <speedRatio>" replays a synthetic
// constant-speed drag from the CURRENT Playhead time through the exact commit path a real drag uses.
void TimelineHookWin32::RunSimulatedDragIfRequested()
{
    if (!DsLogEnabled() || m_isDragging || m_pendingCommit) {
        return;
    }
    wchar_t tmp[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tmp) == 0) {
        return;
    }
    const std::wstring simPath = std::wstring(tmp) + L"DragSpeed_simulate_drag.txt";
    FILE* f = _wfopen(simPath.c_str(), L"r");
    if (!f) {
        return;
    }
    double endSec = 0.0, ratio = 1.0;
    const int got = std::fscanf(f, "%lf %lf", &endSec, &ratio);
    std::fclose(f);
    DeleteFileW(simPath.c_str());
    if (got != 2 || endSec <= m_cachedCtx.compTimeSec || ratio <= 0.0) {
        DsLog("SimDrag: ignored (got=%d end=%.3f ratio=%.3f)", got, endSec, ratio);
        return;
    }

    // Scrub the Playhead from A to endSec at `ratio` comp-seconds per wall-second (60 Hz samples)
    m_activeCtx = m_cachedCtx;
    m_dragSamples.clear();
    const double a  = m_activeCtx.compTimeSec;
    const double dt = 1.0 / 60.0;
    for (double w = 0.0;; w += dt) {
        const double c = std::min(endSec, a + ratio * w);
        m_dragSamples.push_back({w, c});
        if (c >= endSec) {
            break;
        }
    }
    DsLog("SimDrag: A=%.3fs -> %.3fs scrubbed at %.2fx (%d samples)",
          a, endSec, ratio, static_cast<int>(m_dragSamples.size()));
    m_dragSamplesAreScreenX = false;
    m_dragWallStart = std::chrono::steady_clock::now();
    m_isDragging = true; // EndDrag expects an active session
    EndDrag(true);
    ProcessPendingAeWork();
}

void TimelineHookWin32::ProcessPendingAeWork()
{
    if (!m_pendingCommit) {
        return;
    }
    m_pendingCommit = false;

    // Re-validate the target: handles cached at mouse-down may be stale if the project changed.
    ActiveLayerContext fresh{};
    if (!LayerTimeManager::QueryActiveTargetLayer(m_picaBasicP, m_pluginId, *m_settings, fresh,
                                                  m_commitCtx.compItemId, m_commitCtx.layerId) ||
        fresh.layerId != m_commitCtx.layerId) {
        DsLog("Commit replay: target layer changed -> discarded");
        m_pendingSamples.clear();
        return;
    }
    m_commitCtx.compItemH = fresh.compItemH;
    m_commitCtx.compH     = fresh.compH;
    m_commitCtx.layerH    = fresh.layerH;

    // Real drags recorded mouse X; AE dragged the Playhead natively to the X under the mouse.
    // The Playhead's final time (read now) calibrates the timeline scale exactly:
    //   comp(x) = A + (x - stemX) * secPerPx,   secPerPx = (B - A) / (xEnd - stemX)
    double secPerPx = 0.0;
    if (m_pendingSamplesAreScreenX) {
        double endSec = m_commitCtx.compTimeSec;
        A_u_long scale = m_commitCtx.timeScale;
        LayerTimeManager::GetCompPlayheadTime(m_picaBasicP, m_commitCtx.compItemH, endSec, scale);
        const double frameDur = 1.0 / std::max(1.0, m_commitCtx.compFps);
        const double lastFrameSec = std::max(endSec, std::max(0.0, m_commitCtx.compDurSec - frameDur));

        // If the drag ran past the start or end of the comp, AE stopped the Playhead there while the
        // mouse went on, so the release X is not where the Playhead is: find the stem on screen.
        int endX = m_pendingEndX;
        const bool atEdge = (endSec <= 0.5 * frameDur) || (endSec >= lastFrameSec - 0.5 * frameDur);
        if (atEdge) {
            endX = FindStemXOnRow(m_pendingPressY, m_pendingStemX, m_pendingEndX);
            DsLog("Native drag: Playhead stopped at the comp %s; stem found on screen at x=%d",
                  endSec <= 0.5 * frameDur ? "start" : "end", endX == INT_MIN ? -1 : endX);
        }
        if (endX != INT_MIN && std::abs(endX - m_pendingStemX) >= 5) {
            const double measured = (endSec - m_commitCtx.compTimeSec) / static_cast<double>(endX - m_pendingStemX);
            if (measured > 1e-5 && measured < 2.0) {
                secPerPx = measured;
                m_lastSecPerPx = measured;
                m_secPerPxByComp[m_commitCtx.compItemId] = measured;
            }
        }
        if (secPerPx <= 0.0) {
            // Too little net movement to measure (or the stem was not found): reuse this comp's
            // last measurement, then any measurement, then the HUD estimate.
            const auto it = m_secPerPxByComp.find(m_commitCtx.compItemId);
            secPerPx = (it != m_secPerPxByComp.end()) ? it->second : (m_lastSecPerPx > 0.0) ? m_lastSecPerPx : m_secPerPx;
        }
        for (auto& smp : m_pendingSamples) {
            const double x = smp.compTimeSec;
            // AE never shows a time outside the comp: clamp like the Playhead was clamped
            smp.compTimeSec = std::clamp(m_commitCtx.compTimeSec + (x - m_pendingStemX) * secPerPx, 0.0, lastFrameSec);
        }
        DsLog("Native drag: A=%.3fs at x=%d, Playhead ended at %.3fs (x=%d) -> %.5f s/px",
              m_commitCtx.compTimeSec, m_pendingStemX, endSec, endX == INT_MIN ? m_pendingEndX : endX, secPerPx);
    } else {
        secPerPx = (m_lastSecPerPx > 0.0) ? m_lastSecPerPx : 0.01;
    }

    // Hand-tremor / pixel-staircase smoothing. Pauses are collapsed inside, so the replay
    // builder below must not collapse them again.
    const double smoothSec = std::clamp(m_settings->dragSmoothingMs, 0.0, 300.0) / 1000.0;
    const size_t rawCount = m_pendingSamples.size();
    DumpDragSamplesCsv(L"DragSpeed_lastdrag_raw.csv", m_pendingSamples);
    DragSmoothStats stats;
    {
        DragSmoothOptions so;
        so.pixelQuantum      = m_pendingSamplesAreScreenX ? secPerPx : 0.0;
        so.tremorDeadband    = (m_pendingSamplesAreScreenX && smoothSec > 0.0) ? 2.5 * secPerPx : 0.0;
        so.collapsePauses    = true;
        so.pauseGapSec       = 0.25;
        so.pauseRatio        = 3.0;
        // Full-rate samples: a long gap really means the hand was still. Sparse AE-thread samples:
        // a long gap may hide movement, so only gaps with ~no movement (~2.5 px) count as pauses.
        so.pauseMaxDeltaComp = m_pendingSamplesDense ? 0.0 : 2.5 * secPerPx;
        so.smoothSigmaSec    = smoothSec;
        so.resampleHz        = 120.0;
        std::vector<DragSample> smoothed = SmoothDragSamples(m_pendingSamples, so, &stats);
        for (auto& smp : smoothed) {
            smp.compTimeSec = std::max(0.0, smp.compTimeSec);
        }
        m_pendingSamples.swap(smoothed);
    }
    DsLog("Smoothing: %d %s samples -> %d (sigma %.0f ms, deadband %.1f px)",
          static_cast<int>(rawCount), m_pendingSamplesDense ? "full-rate" : "AE-thread",
          static_cast<int>(m_pendingSamples.size()), smoothSec * 1000.0,
          m_pendingSamplesAreScreenX ? 2.5 : 0.0);
    DsLog("Timing: moved for %.3fs, removed %.3fs (wait before first move + %d pause(s)) -> replay %.3fs",
          stats.movingSec, stats.pausedSec, stats.pauses, stats.replaySec);
    DumpDragSamplesCsv(L"DragSpeed_lastdrag_smooth.csv", m_pendingSamples);
    // A click (or a twitch) on the Playhead is not a speed ramp: AE has already moved the
    // Playhead; writing it would put a near-instant jump into the footage.
    constexpr double kMinDragSec = 0.12;
    if (m_pendingSamples.size() >= 2 && stats.replaySec < kMinDragSec) {
        DsLog("Commit replay: only %.3fs of movement (a click) -> nothing written", stats.replaySec);
        m_pendingSamples.clear();
        return;
    }
    if (m_pendingSamples.size() < 2) {
        DsLog("Commit replay: Playhead did not move -> nothing to write");
        m_pendingSamples.clear();
        return;
    }

    // Which frame was on screen at each recorded Playhead time (evaluated in AE context)
    std::vector<double> times;
    times.reserve(m_pendingSamples.size());
    for (const auto& smp : m_pendingSamples) {
        times.push_back(smp.compTimeSec);
    }
    std::vector<double> frames;
    LayerTimeManager::EvaluateShownSourceFrames(
        m_picaBasicP, m_pluginId, m_commitCtx, *m_settings, times, frames);

    const double maxSourceFrames = m_commitCtx.MaxSourceFrame();
    const auto keyframes = BuildReplayKeyframes(
        m_pendingSamples, frames, m_commitCtx.compTimeSec, maxSourceFrames, kRdpToleranceFrames);

    if (keyframes.size() >= 2) {
        double minRatio = 1e9;
        for (const auto& k : keyframes) {
            minRatio = std::min(minRatio, std::abs(k.outSpeedFps) / std::max(1.0, m_commitCtx.sourceFps));
        }
        DsLog("Commit replay: layer %d, %d samples -> %d keyframes, A=%.3fs -> %.3fs (frames %.1f -> %.1f)",
              static_cast<int>(m_commitCtx.layerId), static_cast<int>(m_pendingSamples.size()),
              static_cast<int>(keyframes.size()), keyframes.front().compTimeSec, keyframes.back().compTimeSec,
              keyframes.front().sourceFrame, keyframes.back().sourceFrame);
        if (LayerTimeManager::CommitSpeedRampToLayer(
                m_picaBasicP, m_pluginId, m_commitCtx, keyframes, minRatio, *m_settings)) {
            LayerTimeManager::SetCompPlayheadTime(
                m_picaBasicP, m_commitCtx.compItemH, keyframes.back().compTimeSec, m_commitCtx.timeScale);
        } else {
            DsLog("Commit replay: writing the speed ramp failed -> layer left unchanged");
        }
    } else {
        DsLog("Commit replay: Playhead did not move -> nothing to write");
    }
    m_pendingSamples.clear();
}

LRESULT CALLBACK TimelineHookWin32::MouseHookProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode >= 0 && lParam != 0) {
        auto* mhs = reinterpret_cast<MOUSEHOOKSTRUCT*>(lParam);
        const LRESULT handled = Instance().HandleMouseEvent(nCode, wParam, mhs);
        if (handled != 0) {
            return 1; // Swallow event so AE's Drover layer bar click doesn't fire
        }
    }
    return CallNextHookEx(Instance().m_mouseHook, nCode, wParam, lParam);
}

LRESULT TimelineHookWin32::HandleMouseEvent(int /*nCode*/, WPARAM wParam, MOUSEHOOKSTRUCT* mhs)
{
    if (!m_settings || !m_settings->enabled) {
        return 0;
    }

    const POINT pt = mhs->pt;

    // Our own injected press on the Playhead head: let AE have it (starts its native drag).
    // If the user already let go before AE got to it, release it right away, otherwise AE would
    // keep dragging the Playhead with no button held.
    if (m_injectPending && wParam == WM_LBUTTONDOWN) {
        m_injectPending = false;
        if (m_injectNeedsRelease) {
            m_injectNeedsRelease = false;
            InjectPrimaryButtonUp();
            DsLog("Drag: button was released before AE took the press -> injected release");
        }
        return 0;
    }

    // Active DragSpeed recording: AE drags the Playhead natively; we only observe (never swallow)
    if (m_isDragging) {
        if (wParam == WM_MOUSEMOVE) {
            UpdateDrag(pt);
        } else if (wParam == WM_LBUTTONUP) {
            UpdateDrag(pt);
            EndDrag(true);
        } else if (wParam == WM_RBUTTONDOWN) {
            EndDrag(false); // right-click cancels the recording (nothing is written)
        }
        return 0;
    }

    // Modifiers: Space (hand pan), Shift (AE snaps the Playhead to keyframes/markers, so the
    // recording would no longer match what AE shows) and Alt are never intercepted. Ctrl is
    // required in Ctrl mode and excluded in direct mode (multi-select).
    auto keyDown = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
    const bool ctrlRequired = (m_settings->triggerMode == DS_TRIGGER_CTRL_STEM);
    if (keyDown(VK_SPACE) || keyDown(VK_SHIFT) || keyDown(VK_MENU) || keyDown(VK_CONTROL) != ctrlRequired) {
        m_isHoveringStem = false;
        return 0;
    }

    if (wParam == WM_LBUTTONDOWN) {
        HWND tlHwnd = nullptr;
        int stemX = 0;
        // No AEGP calls here (no AE context inside a Win32 hook): use the layer context
        // cached by the last idle tick.
        // Ctrl mode also accepts the Playhead head itself (in direct mode the head stays native).
        const bool ctrlMode = (m_settings->triggerMode == DS_TRIGGER_CTRL_STEM);
        bool viaHead = false;
        bool hit = false;
        POINT headPt{};
        if (m_hasEligibleLayer && !m_pendingCommit) {
            hit = HitTestPlayheadMiddleStem(pt, tlHwnd, stemX);
            if (hit && !FindPlayheadHeadAbove(tlHwnd, stemX, pt.y, headPt)) {
                // The CTI is under the cursor but there is no head above it: the press is ON the
                // head (whose lower part looks like the stem). Ctrl mode drags it; direct mode
                // leaves the head to AE.
                hit = false;
                if (ctrlMode) {
                    hit = viaHead = true;
                } else {
                    DsLog("Drag: press on the Playhead head (direct mode) -> passed to AE");
                }
            }
            if (!hit && ctrlMode && HitTestPlayheadHead(pt, tlHwnd, stemX, DsLogEnabled())) {
                hit = viaHead = true;
            }
        }
        if (hit) {
            if (viaHead) {
                headPt = POINT{stemX, pt.y}; // press where the user pressed, on the stem column
                DsLog("Drag: Playhead head pressed directly at (%d,%d)", static_cast<int>(headPt.x),
                      static_cast<int>(headPt.y));
            }
            if (!PrimaryButtonDown()) {
                // AE was busy and the click is already over: leave it to AE as a plain click.
                DsLog("Drag: button already released when the press arrived -> passed to AE");
                return 0;
            }
            m_activeCtx = m_cachedCtx;
            BeginDrag(pt, tlHwnd, stemX);
            if (!InjectNativePlayheadGrab(headPt, pt)) {
                EndDrag(false); // also stops the full-rate recorder BeginDrag started
                return 0;
            }
            return 1; // swallow the press on the layer area; AE gets the injected one on the head
        }
        if (ctrlMode && DsLogEnabled()) {
            // Diagnostics for Ctrl+presses that hit neither the stem nor the head
            HDC sdc = GetDC(nullptr);
            const COLORREF c = sdc ? GetPixel(sdc, pt.x, pt.y) : CLR_INVALID;
            if (sdc) {
                ReleaseDC(nullptr, sdc);
            }
            DsLog("Ctrl press at (%d,%d) not on Playhead (eligible=%d pending=%d, pixel RGB %d,%d,%d)",
                  static_cast<int>(pt.x), static_cast<int>(pt.y), m_hasEligibleLayer ? 1 : 0,
                  m_pendingCommit ? 1 : 0, GetRValue(c), GetGValue(c), GetBValue(c));
        }
        return 0;
    }

    if (wParam == WM_MOUSEMOVE && m_hasEligibleLayer) {
        const auto now = std::chrono::steady_clock::now();
        const double msSinceProbe = std::chrono::duration<double, std::milli>(now - m_lastHoverProbeClock).count();
        if (msSinceProbe >= 16.0) {
            m_lastHoverProbeClock = now;
            HWND tlHwnd = nullptr;
            int stemX = 0;
            m_isHoveringStem = HitTestPlayheadMiddleStem(pt, tlHwnd, stemX) ||
                (m_settings->triggerMode == DS_TRIGGER_CTRL_STEM &&
                 HitTestPlayheadHead(pt, tlHwnd, stemX));
        }
        if (m_isHoveringStem) {
            SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
        }
    }

    return 0;
}

bool TimelineHookWin32::HitTestPlayheadMiddleStem(
    POINT screenPt,
    HWND& outTimelineHwnd,
    int& outStemScreenX)
{
    if (!m_stemBuf.dc || !m_stemBuf.px) {
        return false;
    }

    HWND hwndUnder = WindowFromPoint(screenPt);
    if (!hwndUnder || !IsWindowVisible(hwndUnder)) {
        return false;
    }

    // Must belong to After Effects process (ignore popup menus / external windows)
    DWORD wndPid = 0;
    GetWindowThreadProcessId(hwndUnder, &wndPid);
    if (wndPid != GetCurrentProcessId()) {
        return false;
    }

    wchar_t clsName[64] = {0};
    GetClassNameW(hwndUnder, clsName, 63);
    if (std::wcscmp(clsName, L"#32768") == 0 || std::wcscmp(clsName, L"DragSpeedOverlayHUDClass") == 0) {
        return false;
    }

    RECT rcClient{};
    GetClientRect(hwndUnder, &rcClient);
    const int clientW = rcClient.right - rcClient.left;
    const int clientH = rcClient.bottom - rcClient.top;
    if (clientW < 280 || clientH < 90) {
        return false;
    }

    POINT ptClient = screenPt;
    ScreenToClient(hwndUnder, &ptClient);

    const double dpiScale = QueryWindowDpiScale(hwndUnder);
    const int edgeGuard = static_cast<int>(std::lround(20.0 * dpiScale));
    if (ptClient.y < edgeGuard || ptClient.y > clientH - edgeGuard) {
        return false;
    }

    const int hitRadius = std::clamp(
        static_cast<int>(std::lround(kStemHitRadiusPx * dpiScale)),
        4, 14);
    const int maxStemThickness = std::max(3, static_cast<int>(std::ceil(3.5 * dpiScale)));
    const int flankOffset = maxStemThickness + 3;

    const int patchHalfW = hitRadius + flankOffset + 2;
    const int patchW = std::min(m_stemBuf.w, patchHalfW * 2 + 1);
    const int patchH = std::min(m_stemBuf.h, 41);
    const int halfH  = patchH / 2;

    if (ptClient.x - patchHalfW < 0 || ptClient.x + patchHalfW >= clientW ||
        ptClient.y - halfH < 0 || ptClient.y + halfH >= clientH) {
        return false;
    }

    // Capture from Desktop Screen DC (GetDC(nullptr)) so DirectX 12 / DirectComposition
    // hardware-accelerated AE 2026 Drover panels never return black uncomposited pixels!
    HDC screenDC = GetDC(nullptr);
    if (!screenDC) {
        return false;
    }
    const BOOL bltOk = BitBlt(
        m_stemBuf.dc, 0, 0, patchW, patchH,
        screenDC, screenPt.x - patchHalfW, screenPt.y - halfH, SRCCOPY);
    ReleaseDC(nullptr, screenDC);

    if (!bltOk) {
        return false;
    }

    // Search columns within [-hitRadius, +hitRadius] around cursor X for the Playhead MIDDLE vertical stem:
    // 1) Must have thin CTI stem BOTH above cursor (dy < 0) AND below cursor (dy > 0) -> naturally
    //    excludes the top Time Ruler Playhead cap (which has no stem above it AND is wide) regardless
    //    of whether Timeline is docked inside a monolithic Drover HWND or floating!
    // 2) Horizontally thin (flanking pixels at cx +- flankOffset are NOT both CTI color -> rejects blue layer bars!)
    const int sampleOffsetsY[] = {-18, -12, -6, 0, 6, 12, 18};
    constexpr int numSamplesY = 7;

    int bestDx = 999;
    for (int dx = -hitRadius; dx <= hitRadius; ++dx) {
        const int cx = patchHalfW + dx;
        int upperHits = 0;
        int lowerHits = 0;
        int totalHits = 0;
        int flankHits = 0;

        for (int s = 0; s < numSamplesY; ++s) {
            const int py = halfH + sampleOffsetsY[s];
            const uint32_t* row = m_stemBuf.px + static_cast<size_t>(py) * m_stemBuf.w;
            if (IsPlayheadStemColor(row[cx])) {
                ++totalHits;
                if (sampleOffsetsY[s] < 0) ++upperHits;
                if (sampleOffsetsY[s] > 0) ++lowerHits;
            }
            if (IsPlayheadStemColor(row[cx - flankOffset]) &&
                IsPlayheadStemColor(row[cx + flankOffset])) {
                ++flankHits;
            }
        }

        if (totalHits >= 5 && upperHits >= 2 && lowerHits >= 2 && flankHits <= 1) {
            if (std::abs(dx) < std::abs(bestDx)) {
                bestDx = dx;
            }
        }
    }

    if (bestDx <= hitRadius) {
        outTimelineHwnd = hwndUnder;
        outStemScreenX  = screenPt.x + bestDx;
        return true;
    }
    return false;
}

bool TimelineHookWin32::HitTestPlayheadHead(
    POINT screenPt,
    HWND& outTimelineHwnd,
    int& outStemScreenX,
    bool logDiagnostics)
{
    if (!m_headBuf.dc || !m_headBuf.px) {
        return false;
    }
    HWND hwndUnder = WindowFromPoint(screenPt);
    if (!hwndUnder || !IsWindowVisible(hwndUnder)) {
        return false;
    }
    DWORD wndPid = 0;
    GetWindowThreadProcessId(hwndUnder, &wndPid);
    if (wndPid != GetCurrentProcessId()) {
        return false;
    }
    wchar_t clsName[64] = {0};
    GetClassNameW(hwndUnder, clsName, 63);
    if (std::wcscmp(clsName, L"#32768") == 0 || std::wcscmp(clsName, L"DragSpeedOverlayHUDClass") == 0) {
        return false;
    }
    RECT rcClient{};
    GetClientRect(hwndUnder, &rcClient);
    if (rcClient.right - rcClient.left < 280 || rcClient.bottom - rcClient.top < 90) {
        return false;
    }

    // The AE 2026 head is barely wider than the stem, so it is recognised by POSITION instead of
    // width: the press is on CTI-coloured pixels, the CTI ends a short way ABOVE the press (the
    // top of the Playhead = its head) and continues far BELOW as a thin stem.
    const double dpiScale = QueryWindowDpiScale(hwndUnder);
    const int hitRadius = std::clamp(
        static_cast<int>(std::lround(kStemHitRadiusPx * dpiScale)), 4, 14);
    const int maxStemW = std::max(3, static_cast<int>(std::ceil(3.5 * dpiScale)));
    const int halfW    = (m_headBuf.w - 1) / 2;
    const int w        = halfW * 2 + 1;
    const int maxAbove = static_cast<int>(std::lround(22.0 * dpiScale)); // press -> top of the CTI
    const int maxHead  = static_cast<int>(std::lround(26.0 * dpiScale)); // press -> start of the stem
    // Thin stem below the head. It is crossed by the ruler edge / work-area bar right under the
    // head, so look over a longer stretch and accept half of it.
    const int needStem = static_cast<int>(std::lround(60.0 * dpiScale));
    const int cursorRow = maxAbove + 6;                                   // rows captured above
    const int h = std::min(m_headBuf.h, cursorRow + maxHead + needStem + 4);
    if (cursorRow + maxHead + needStem > h) {
        return false;
    }

    HDC screenDC = GetDC(nullptr);
    if (!screenDC) {
        return false;
    }
    const BOOL ok = BitBlt(m_headBuf.dc, 0, 0, w, h, screenDC,
                           screenPt.x - halfW, screenPt.y - cursorRow, SRCCOPY);
    ReleaseDC(nullptr, screenDC);
    if (!ok) {
        return false;
    }
    auto blue = [&](int row, int col) -> bool {
        return row >= 0 && row < h && col >= 0 && col < w &&
               IsPlayheadStemColor(m_headBuf.px[static_cast<size_t>(row) * m_headBuf.w + col]);
    };
    auto blueNear = [&](int row, int col) { return blue(row, col - 1) || blue(row, col) || blue(row, col + 1); };
    // Width of the contiguous CTI-coloured run through (row, col); 0 if not CTI-coloured
    auto runWidth = [&](int row, int col) -> int {
        if (!blue(row, col)) {
            return 0;
        }
        int l = col, r = col;
        while (blue(row, l - 1)) --l;
        while (blue(row, r + 1)) ++r;
        return r - l + 1;
    };
    auto thinNear = [&](int row, int col) {
        for (int c = col - 1; c <= col + 1; ++c) {
            const int rw = runWidth(row, c);
            if (rw > 0 && rw <= maxStemW) return true;
        }
        return false;
    };

    int bestDx = 999;
    int diagAbove = -1, diagStem = -1, diagHits = -1;
    for (int dx = -hitRadius; dx <= hitRadius; ++dx) {
        const int cx = halfW + dx;
        if (!blue(cursorRow, cx)) {
            continue;
        }
        // 1) distance to the top of the CTI along this column (short gaps tolerated)
        int top = cursorRow, gap = 0;
        for (int r = cursorRow - 1; r >= 0; --r) {
            if (blueNear(r, cx)) {
                top = r;
                gap = 0;
            } else if (++gap > 2) {
                break;
            }
        }
        const int above = cursorRow - top;
        if (top <= 1 || above > maxAbove) {
            if (diagAbove < 0) diagAbove = (top <= 1) ? 999 : above;
            continue; // CTI continues far above -> this is the stem, not the head
        }
        // 2) going down, the CTI continues (through the rest of the head) into a thin stem
        int stemStart = -1;
        gap = 0;
        for (int r = cursorRow; r <= cursorRow + maxHead; ++r) {
            if (thinNear(r, cx)) {
                stemStart = r;
                break;
            }
            if (!blueNear(r, cx) && ++gap > 2) {
                break;
            }
        }
        if (stemStart < 0) {
            if (diagAbove < 0 || std::abs(dx) <= 1) { diagAbove = above; diagStem = -1; }
            continue;
        }
        int hits = 0;
        for (int r = stemStart; r < stemStart + needStem; ++r) {
            if (thinNear(r, cx)) {
                ++hits;
            }
        }
        if (diagHits < 0 || std::abs(dx) <= 1) {
            diagAbove = above;
            diagStem = stemStart - cursorRow;
            diagHits = hits;
        }
        if (hits * 2 >= needStem && std::abs(dx) < std::abs(bestDx)) {
            bestDx = dx;
        }
    }
    if (bestDx > hitRadius) {
        if (logDiagnostics) {
            DsLog("  head test: CTI top %d px above press (max %d; 999 = far), stem starts %d px below, "
                  "stem hits %d/%d",
                  diagAbove, maxAbove, diagStem, diagHits, needStem);
        }
        return false;
    }
    outTimelineHwnd = hwndUnder;
    outStemScreenX  = screenPt.x + bestDx;
    return true;
}

bool TimelineHookWin32::FindPlayheadHeadAbove(HWND timelineHwnd, int stemScreenX, int fromScreenY, POINT& outHeadPt)
{
    if (!m_colBuf.dc || !m_colBuf.px || !timelineHwnd) {
        return false;
    }
    RECT wr{};
    GetWindowRect(timelineHwnd, &wr);
    const int top    = std::max(static_cast<int>(wr.top), fromScreenY - (m_colBuf.h - 1));
    const int height = fromScreenY - top + 1;
    if (height < 24) {
        return false;
    }
    const int half = m_colBuf.w / 2;
    HDC screenDC = GetDC(nullptr);
    if (!screenDC) {
        return false;
    }
    const BOOL ok = BitBlt(m_colBuf.dc, 0, 0, m_colBuf.w, height, screenDC, stemScreenX - half, top, SRCCOPY);
    ReleaseDC(nullptr, screenDC);
    if (!ok) {
        return false;
    }

    // Walk up from the click row while the stem continues (tolerating short gaps where it is
    // hidden behind other UI); the topmost stem-coloured row is the top of the Playhead head.
    int topRow = height - 1;
    int gap = 0;
    for (int row = height - 1; row >= 0; --row) {
        const uint32_t* line = m_colBuf.px + static_cast<size_t>(row) * m_colBuf.w;
        bool hit = false;
        for (int c = half - 2; c <= half + 2; ++c) {
            hit |= IsPlayheadStemColor(line[c]);
        }
        if (hit) {
            topRow = row;
            gap = 0;
        } else if (++gap > 10) {
            break;
        }
    }
    const int headTopY = top + topRow;
    if (fromScreenY - headTopY < 20) {
        return false; // no stem above the click -> not the middle stem after all
    }
    outHeadPt.x = stemScreenX;
    outHeadPt.y = headTopY + 4; // inside the handle
    DsLog("Drag: Playhead head found at (%d,%d), click at y=%d", static_cast<int>(outHeadPt.x),
          static_cast<int>(outHeadPt.y), fromScreenY);
    return true;
}

bool TimelineHookWin32::InjectNativePlayheadGrab(POINT headPt, POINT originPt)
{
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN) - 1);
    const int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1);
    auto absX = [&](int x) { return static_cast<LONG>(((x - vx) * 65535LL) / vw); };
    auto absY = [&](int y) { return static_cast<LONG>(((y - vy) * 65535LL) / vh); };

    INPUT in[6] = {};
    UINT count = 0;

    // Ctrl+drag trigger mode: the user is still holding Ctrl. AE treats a Ctrl+drag of the
    // Playhead as an audio scrub, so release Ctrl (for the system/AE only) before handing the
    // press to AE; AE then performs a plain, live-previewing Playhead drag.
    const bool lCtrl = (GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0;
    const bool rCtrl = (GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0;
    if (lCtrl) {
        in[count].type = INPUT_KEYBOARD;
        in[count].ki.wVk = VK_LCONTROL;
        in[count].ki.dwFlags = KEYEVENTF_KEYUP;
        ++count;
    }
    if (rCtrl) {
        in[count].type = INPUT_KEYBOARD;
        in[count].ki.wVk = VK_RCONTROL;
        in[count].ki.dwFlags = KEYEVENTF_KEYUP | KEYEVENTF_EXTENDEDKEY;
        ++count;
    }

    // 1) jump to the head, 2) press there (AE starts its native Playhead drag), 3) jump back
    INPUT& mv = in[count++];
    mv.type = INPUT_MOUSE;
    mv.mi.dx = absX(headPt.x);
    mv.mi.dy = absY(headPt.y);
    mv.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    INPUT& down = in[count++];
    down = mv;
    // Injected buttons are physical buttons: with swapped buttons (left-handed setting) the
    // primary button is the physical right one.
    const DWORD primaryDown = GetSystemMetrics(SM_SWAPBUTTON) ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN;
    down.mi.dwFlags = primaryDown | MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    INPUT& back = in[count++];
    back.type = INPUT_MOUSE;
    // Back to where the hand is now (it may have moved since the press while AE was busy)
    POINT nowPt = originPt;
    GetCursorPos(&nowPt);
    back.mi.dx = absX(nowPt.x);
    back.mi.dy = absY(nowPt.y);
    back.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;

    m_injectPending      = true;
    m_injectNeedsRelease = false;
    const UINT sent = SendInput(count, in, sizeof(INPUT));
    if (sent != count) {
        m_injectPending = false;
        DsLog("Drag: SendInput failed (%u/%u, err %lu)", sent, count, GetLastError());
        return false;
    }
    if (lCtrl || rCtrl) {
        DsLog("Drag: Ctrl released for AE (plain native Playhead drag)");
    }
    return true;
}

int TimelineHookWin32::FindStemXOnRow(int screenY, int x0, int x1)
{
    // Called from the idle hook after release, when AE has redrawn the Playhead at its final place.
    // Scan from the release side back towards the drag start; the stem test looks a few pixels
    // either side of each probe, so probing every 4 px cannot step over it.
    const int step = (x1 >= x0) ? -4 : 4;
    for (int x = x1; (step < 0) ? (x >= x0 - 4) : (x <= x0 + 4); x += step) {
        HWND hwnd = nullptr;
        int stemX = 0;
        if (HitTestPlayheadMiddleStem(POINT{x, screenY}, hwnd, stemX)) {
            return stemX;
        }
    }
    return INT_MIN;
}

void TimelineHookWin32::BeginDrag(POINT screenPt, HWND timelineHwnd, int stemScreenX)
{
    m_isDragging       = true;
    m_dragStartX       = stemScreenX;
    m_dragPressY       = screenPt.y;

    // HUD-only scale estimate (the committed curve uses the exact scale measured after release)
    RECT rcClient{};
    GetClientRect(timelineHwnd, &rcClient);
    const double trackWidthPx = std::max(250.0, (rcClient.right - rcClient.left) * 0.72);
    m_secPerPx = (m_lastSecPerPx > 0.0)
        ? m_lastSecPerPx
        : std::clamp(m_activeCtx.workAreaDurSec / trackWidthPx, 1.0 / (m_activeCtx.compFps * 60.0), 0.5);

    // Recording of (wall time, mouse screen X); X -> comp time happens after release
    m_dragWallStart         = std::chrono::steady_clock::now();
    m_dragSamplesAreScreenX = true;
    m_dragSamples.clear();
    m_dragSamples.reserve(2048);
    m_dragSamples.push_back({0.0, static_cast<double>(stemScreenX)});
    m_lastSampleX    = stemScreenX;
    m_lastSampleWall = 0.0;
    m_hudRatio       = 1.0;

    // Full-rate hand recording on its own thread (AE's UI thread is busy rendering while scrubbing,
    // so the samples seen by our WH_MOUSE hook arrive late and sparse).
    if (!m_rawRecorder.Start(m_dragWallStart)) {
        DsLog("Drag: full-rate mouse recorder unavailable -> using AE-thread samples");
    }

    // Nothing in the project or the effect changes until mouse release -> AE's cache stays valid
    m_hudScale = QueryWindowDpiScale(timelineHwnd);
    m_hud.ShowAndUpdate(screenPt.x, screenPt.y, 1.0, m_settings->backendMode, m_hudScale);
}

void TimelineHookWin32::UpdateDrag(POINT screenPt)
{
    // Observe only: AE moves the Playhead itself (native drag). Record when the mouse X changes.
    const double wallSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_dragWallStart).count();
    if (screenPt.x == m_lastSampleX) {
        return;
    }
    const double dt = std::max(1e-3, wallSec - m_lastSampleWall);
    const double inst = std::abs(screenPt.x - m_lastSampleX) * m_secPerPx / dt;
    m_hudRatio = 0.35 * inst + 0.65 * m_hudRatio;
    m_lastSampleX    = screenPt.x;
    m_lastSampleWall = wallSec;
    m_dragSamples.push_back({wallSec, static_cast<double>(screenPt.x)});

    m_hud.ShowAndUpdate(screenPt.x, screenPt.y, m_hudRatio, m_settings->backendMode, m_hudScale);
}

void TimelineHookWin32::EndDrag(bool commitResult)
{
    if (!m_isDragging) {
        return;
    }
    m_isDragging = false;
    // The injected press has not reached AE yet: release it as soon as it does (see HandleMouseEvent)
    m_injectNeedsRelease = m_injectPending;
    m_hud.Hide();

    std::vector<DragSample> raw;
    if (m_rawRecorder.IsRunning()) {
        raw = m_rawRecorder.Stop();
    }

    // Prefer the full-rate recording. It is in physical screen pixels; check it is the same
    // coordinate space as the AE-thread samples (same DPI awareness): around the time of the last
    // AE-thread sample the full-rate recording must have passed through the same X.
    bool dense = false;
    int endX = m_lastSampleX;
    if (commitResult && m_dragSamplesAreScreenX && raw.size() >= 2) {
        bool agrees = (m_dragSamples.size() < 2); // nothing to compare with: trust it
        for (const auto& r : raw) {
            agrees |= std::abs(r.wallSec - m_lastSampleWall) <= 0.15 &&
                      std::abs(r.compTimeSec - static_cast<double>(m_lastSampleX)) <= 1.0;
        }
        if (agrees) {
            std::vector<DragSample> merged;
            merged.reserve(raw.size() + 1);
            merged.push_back({0.0, static_cast<double>(m_dragStartX)});
            for (const auto& r : raw) {
                if (r.wallSec > 0.0) {
                    merged.push_back(r);
                }
            }
            DsLog("Drag: %d full-rate samples (AE thread saw %d)", static_cast<int>(merged.size()),
                  static_cast<int>(m_dragSamples.size()));
            m_dragSamples.swap(merged);
            endX = static_cast<int>(std::lround(raw.back().compTimeSec)); // the real release position
            dense = true;
        } else {
            DsLog("Drag: full-rate samples do not match the AE-thread samples at x=%d (DPI mismatch?) "
                  "-> AE-thread samples", m_lastSampleX);
        }
    }

    if (commitResult && m_dragSamples.size() >= 2) {
        // Mapping and writing keyframes needs AE context -> hand off to the idle hook.
        m_commitCtx                = m_activeCtx;
        m_pendingSamples           = std::move(m_dragSamples);
        m_pendingSamplesAreScreenX = m_dragSamplesAreScreenX;
        m_pendingSamplesDense      = dense;
        m_pendingStemX             = m_dragStartX;
        m_pendingPressY            = m_dragPressY;
        m_pendingEndX              = endX;
        m_pendingCommit            = true;
    }
    m_dragSamples.clear();
}

} // namespace dragspeed
