#pragma once

#include "AEConfig.h"
#include "AE_GeneralPlug.h"
#include "../common/DragSpeedShared.h"
#include "../retimer/LayerTimeManager.h"
#include "../retimer/SpeedRampMath.h"
#include "OverlayHUD.h"
#include "RawMouseRecorder.h"

#include <windows.h>
#include <chrono>
#include <climits>
#include <map>
#include <vector>

namespace dragspeed {

// Top-down 32-bit DIB selected into a memory DC, used to BitBlt small screen patches.
struct ScratchDib {
    HDC       dc  = nullptr;
    HBITMAP   bmp = nullptr;
    HGDIOBJ   old = nullptr; // bitmap originally selected into dc (restored before deleting bmp)
    uint32_t* px  = nullptr;
    int       w   = 0;
    int       h   = 0;

    bool Create(int width, int height);
    void Destroy();
};

class TimelineHookWin32 {
public:
    static TimelineHookWin32& Instance();

    void Initialize(
        SPBasicSuite* picaBasicP,
        AEGP_PluginID pluginId,
        DragSpeedSettings* settings);

    void Shutdown();

    // Called periodically from AEGP IdleHook to refresh lightweight layer eligibility & safety checks
    void OnIdleTick();

    // True while a drag is active or queued AE work is pending (idle hook should poll faster)
    bool WantsFastIdle() const;

private:
    TimelineHookWin32() = default;

    static LRESULT CALLBACK MouseHookProc(int nCode, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMouseEvent(int nCode, WPARAM wParam, MOUSEHOOKSTRUCT* mhs);

    // Hit-tests whether screenPt is over the MIDDLE vertical stem of AE's Playhead (CTI)
    // inside the Timeline layer-stack area (excluding the top Time Ruler head & wide layer bars).
    bool HitTestPlayheadMiddleStem(
        POINT screenPt,
        HWND& outTimelineHwnd,
        int& outStemScreenX);

    // Hit-tests whether screenPt is on the Playhead HEAD (the filled handle on the time ruler):
    // the cursor is on CTI-coloured pixels and the same column continues down as a thin stem.
    bool HitTestPlayheadHead(
        POINT screenPt,
        HWND& outTimelineHwnd,
        int& outStemScreenX,
        bool logDiagnostics = false);

    // Follows the Playhead stem upward from stemPt to its head (the handle on the time ruler).
    bool FindPlayheadHeadAbove(HWND timelineHwnd, int stemScreenX, int fromScreenY, POINT& outHeadPt);

    // Re-issues the press on the Playhead head (SendInput) so AE drags the Playhead NATIVELY
    // (smooth, uses AE's own scrubbing/caching); the cursor returns to originPt immediately.
    bool InjectNativePlayheadGrab(POINT headPt, POINT originPt);

    static bool PrimaryButtonDown();     // physical primary button, honours swapped buttons
    static void InjectPrimaryButtonUp();

    // Screen X of the Playhead stem on row screenY between x0 and x1 (pixel scan), or INT_MIN.
    int FindStemXOnRow(int screenY, int x0, int x1);

    void BeginDrag(POINT screenPt, HWND timelineHwnd, int stemScreenX);
    void UpdateDrag(POINT screenPt);
    void EndDrag(bool commitResult);

    // IMPORTANT: AEGP suites may only be called from inside an AE callback (idle/command/death
    // hooks). Calling them from the Win32 mouse hook raises "internal verification failure
    // {no current context}". The mouse hook therefore only queues work here; OnIdleTick()
    // executes it via ProcessPendingAeWork().
    void ProcessPendingAeWork();
    void RunSimulatedDragIfRequested(); // debug-only synthetic drag (see .cpp)

    ActiveLayerContext    m_cachedCtx{};              // refreshed every idle tick while not dragging

    bool                  m_pendingCommit     = false;
    ActiveLayerContext    m_commitCtx{};
    // Replay recording. For real drags compTimeSec temporarily holds the mouse SCREEN X
    // (m_*SamplesAreScreenX = true); it is mapped to comp time after release, when the final
    // Playhead position is known. Simulated (debug) drags record comp times directly.
    std::vector<DragSample> m_dragSamples;
    std::vector<DragSample> m_pendingSamples;
    bool                  m_dragSamplesAreScreenX    = false;
    bool                  m_pendingSamplesAreScreenX = false;
    bool                  m_pendingSamplesDense      = false; // full-rate hand samples (RawMouseRecorder)
    RawMouseRecorder      m_rawRecorder{};
    int                   m_pendingStemX      = 0;     // screen X where the Playhead was at A
    int                   m_pendingEndX       = 0;     // mouse X at release (Playhead ends there)
    std::chrono::steady_clock::time_point m_dragWallStart{};
    double                m_lastSecPerPx      = 0.0;   // last measured timeline scale (sec/px)
    double                m_hudRatio          = 1.0;
    double                m_hudScale          = 1.0;   // display scale of the timeline (HUD size)
    int                   m_lastSampleX       = 0;
    double                m_lastSampleWall    = 0.0;
    bool                  m_injectPending     = false; // our injected button-down is in flight
    bool                  m_injectNeedsRelease = false; // user let go before AE got the injected press
    int                   m_dragPressY        = 0;     // screen Y of the press (row used to find the stem later)
    int                   m_pendingPressY     = 0;
    std::map<A_long, double> m_secPerPxByComp;         // last measured timeline scale per comp

    SPBasicSuite*         m_picaBasicP     = nullptr;
    AEGP_PluginID         m_pluginId       = 0;
    HHOOK                 m_mouseHook      = nullptr;
    DragSpeedSettings*    m_settings       = nullptr; // owned by DragSpeedAEGP.cpp

    ScratchDib            m_stemBuf{};  // 512 x 64: stem hit-test around the cursor
    ScratchDib            m_colBuf{};   // 8 x 2048: follow the stem up to the Playhead head
    ScratchDib            m_headBuf{};  // 64 x 512: Playhead head + the stem below it

    bool                  m_hasEligibleLayer = false;
    bool                  m_isHoveringStem   = false;
    bool                  m_isDragging       = false;

    int                   m_dragStartX       = 0;      // stem X (Playhead at A)
    double                m_secPerPx         = 0.01;   // HUD estimate only

    ActiveLayerContext    m_activeCtx{};
    OverlayHUD            m_hud{};

    std::chrono::steady_clock::time_point m_lastHoverProbeClock{};
    std::chrono::steady_clock::time_point m_lastFullProbe{};   // last full target-layer query
    bool                  m_buttonUpSeen = false;              // idle guard: button found released...
    std::chrono::steady_clock::time_point m_buttonUpSince{};   // ...since this time
};

} // namespace dragspeed
