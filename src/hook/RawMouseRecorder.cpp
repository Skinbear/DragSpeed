#include "RawMouseRecorder.h"
#include "../common/DsLog.h"


namespace dragspeed {

namespace {
// Only one recorder is ever active (one drag at a time); the LL hook proc has no user data.
std::atomic<RawMouseRecorder*> g_active{nullptr};
} // namespace

RawMouseRecorder::~RawMouseRecorder()
{
    if (m_thread) {
        Stop();
    }
}

bool RawMouseRecorder::Start(std::chrono::steady_clock::time_point t0)
{
    if (m_thread) {
        Stop();
        if (m_thread) {
            DsLog("RawMouse: previous hook thread still running -> not starting another");
            return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_samples.clear();
        m_samples.reserve(8192);
        m_lastX    = LONG_MIN;
        m_events   = 0;
        m_injected = 0;
    }
    m_t0 = t0;
    m_hook = nullptr;
    m_hookOk.store(false);
    m_readyEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_active.store(this);
    m_thread = CreateThread(nullptr, 0, &RawMouseRecorder::ThreadMain, this, 0, &m_threadId);
    if (!m_thread) {
        g_active.store(nullptr);
        if (m_readyEvt) {
            CloseHandle(m_readyEvt);
            m_readyEvt = nullptr;
        }
        DsLog("RawMouse: CreateThread failed (%lu)", GetLastError());
        return false;
    }
    // The hook is up within a millisecond or two; wait briefly so the first moves are not missed.
    if (m_readyEvt) {
        WaitForSingleObject(m_readyEvt, 200);
    }
    return m_hookOk.load();
}

std::vector<DragSample> RawMouseRecorder::Stop()
{
    if (m_thread) {
        // The thread may not have its message queue yet if it is still starting: retry the post.
        for (int i = 0; i < 20 && !PostThreadMessageW(m_threadId, WM_QUIT, 0, 0); ++i) {
            Sleep(5);
        }
        if (WaitForSingleObject(m_thread, 2000) != WAIT_OBJECT_0) {
            // Keep the handle (IsRunning() stays true): this object must not be reused while the
            // old thread may still touch it. The next Start()/Stop() tries again.
            DsLog("RawMouse: hook thread did not stop in time");
        } else {
            CloseHandle(m_thread);
            m_thread   = nullptr;
            m_threadId = 0;
        }
    }
    if (m_readyEvt) {
        CloseHandle(m_readyEvt);
        m_readyEvt = nullptr;
    }
    RawMouseRecorder* self = this;
    g_active.compare_exchange_strong(self, nullptr);

    std::lock_guard<std::mutex> lock(m_mutex);
    DsLog("RawMouse: %d mouse events (%d marked injected) -> %d X changes",
          m_events, m_injected, static_cast<int>(m_samples.size()));
    std::vector<DragSample> out;
    out.swap(m_samples);
    return out;
}

DWORD WINAPI RawMouseRecorder::ThreadMain(LPVOID param)
{
    auto* self = static_cast<RawMouseRecorder*>(param);
    // Make sure this thread has a message queue before anyone posts WM_QUIT to it.
    MSG msg{};
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

    HMODULE mod = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&RawMouseRecorder::LowLevelProc), &mod);
    // Windows silently removes a low-level hook that answers too slowly; AE keeps the CPU busy
    // while scrubbing, so give this (tiny) callback thread priority.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    self->m_hook = SetWindowsHookExW(WH_MOUSE_LL, &RawMouseRecorder::LowLevelProc, mod, 0);
    self->m_hookOk.store(self->m_hook != nullptr);
    const DWORD hookErr = self->m_hook ? 0 : GetLastError();
    if (self->m_readyEvt) {
        SetEvent(self->m_readyEvt);
    }
    if (!self->m_hook) {
        DsLog("RawMouse: SetWindowsHookEx(WH_MOUSE_LL) failed (%lu)", hookErr);
        return 1;
    }

    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    UnhookWindowsHookEx(self->m_hook);
    self->m_hook = nullptr;
    return 0;
}

LRESULT CALLBACK RawMouseRecorder::LowLevelProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    // Injected input is NOT filtered: mouse software (e.g. Logitech G HUB) delivers the real hand
    // movement as injected input, and filtering it left the recording empty. Our own SendInput press
    // only moves to the Playhead's start X and back to the press X, which are drag positions anyway.
    if (nCode == HC_ACTION && lParam != 0 &&
        (wParam == WM_MOUSEMOVE || wParam == WM_LBUTTONUP || wParam == WM_RBUTTONUP)) {
        const auto* ll = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        if (RawMouseRecorder* self = g_active.load()) {
            self->OnMove(ll->pt.x, (ll->flags & (LLMHF_INJECTED | LLMHF_LOWER_IL_INJECTED)) != 0);
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

void RawMouseRecorder::OnMove(LONG x, bool injected)
{
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_t0).count();
    std::lock_guard<std::mutex> lock(m_mutex);
    ++m_events;
    m_injected += injected ? 1 : 0;
    if (x == m_lastX) {
        return;
    }
    m_lastX = x;
    m_samples.push_back({wall, static_cast<double>(x)});
}

} // namespace dragspeed
