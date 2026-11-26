#pragma once

#include "../retimer/SpeedRampMath.h"

#include <windows.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>

namespace dragspeed {

// Records the REAL hand movement during a Playhead drag at full mouse rate.
//
// Why: the WH_MOUSE hook runs on AE's UI thread. While AE scrubs it renders every frame
// synchronously, so mouse-move messages pile up and Windows coalesces them: we only got a
// sample every ~100-300 ms, timestamped whenever AE got round to it. Slow or steady stretches
// then looked like "pauses" and were collapsed, so the replay no longer matched the drag.
//
// This recorder runs a low-level mouse hook (WH_MOUSE_LL) on its own thread with its own
// message loop, so it sees every physical mouse move with an accurate timestamp no matter how
// busy AE is. The hook is installed only for the duration of a drag. Injected input is recorded
// too (mouse software such as Logitech G HUB delivers real movement as injected input).
class RawMouseRecorder {
public:
    ~RawMouseRecorder();

    // Starts recording; wall time 0 = t0. Returns false if the hook thread could not start.
    bool Start(std::chrono::steady_clock::time_point t0);

    // Stops recording and returns (wall seconds, screen X in physical pixels) for every change of X.
    std::vector<DragSample> Stop();

    bool IsRunning() const { return m_thread != nullptr; }

private:
    static DWORD WINAPI ThreadMain(LPVOID param);
    static LRESULT CALLBACK LowLevelProc(int nCode, WPARAM wParam, LPARAM lParam);
    void OnMove(LONG x, bool injected);

    HANDLE m_thread    = nullptr;
    DWORD  m_threadId  = 0;
    HANDLE m_readyEvt  = nullptr;
    HHOOK  m_hook      = nullptr;
    std::atomic<bool> m_hookOk{false}; // set by the hook thread once the hook is installed
    std::chrono::steady_clock::time_point m_t0{};

    std::mutex              m_mutex;
    std::vector<DragSample> m_samples;
    LONG                    m_lastX    = LONG_MIN;
    int                     m_events   = 0; // diagnostics: all moves seen / how many were injected
    int                     m_injected = 0;
};

} // namespace dragspeed
