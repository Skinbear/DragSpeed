#include "RifeEngine.h"
#include "../common/DsLog.h"

#include <windows.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>

// ncnn + rife-ncnn-vulkan
#include "gpu.h"
#include "net.h"
#include "rife.h"

namespace dragspeed {

namespace {

std::mutex g_rifeMutex;          // serializes init + GPU inference (one model, one GPU queue)
RIFE*      g_rife       = nullptr;
bool       g_initTried  = false;
bool       g_available  = false;
bool       g_gpuCreated = false;
// Init result readable without the mutex, so IsAvailable() never waits for another thread's inference
std::atomic<int> g_state{0}; // 0 = not tried yet, 1 = available, 2 = unavailable

// Settings dialog option "不使用显卡": %APPDATA%\DragSpeed\settings.ini [DragSpeed] DisableGpu=1
bool GpuDisabledByUser()
{
    wchar_t appData[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH) == 0) {
        return false;
    }
    const std::wstring ini = std::wstring(appData) + L"\\DragSpeed\\settings.ini";
    return GetPrivateProfileIntW(L"DragSpeed", L"DisableGpu", 0, ini.c_str()) != 0;
}

std::wstring ModuleDirectory()
{
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&ModuleDirectory), &self);
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring dir(path);
    const size_t slash = dir.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? std::wstring() : dir.substr(0, slash);
}

// Must be called with g_rifeMutex held.
void InitLocked()
{
    if (g_initTried) {
        return;
    }
    g_initTried = true;
    g_state.store(2);

    if (GpuDisabledByUser()) {
        DsLog("RIFE: GPU disabled in the DragSpeed settings -> CPU optical flow");
        return;
    }
    try {
        const std::wstring modelDir = ModuleDirectory() + L"\\DragSpeedModels\\rife-v4.6";
        // RIFE::load cannot report failure: it opens both files into 256-character path buffers
        // and calls fclose() without a NULL check, so a missing/empty file or an over-long path
        // would crash AE. Check everything here and fall back to CPU optical flow instead.
        auto fileSize = [](const std::wstring& path) -> long long {
            WIN32_FILE_ATTRIBUTE_DATA fa{};
            if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) ||
                (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                return -1;
            }
            return (static_cast<long long>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
        };
        if (modelDir.size() > 200) {
            DsLog("RIFE: model path too long (%d chars) -> CPU optical flow fallback", static_cast<int>(modelDir.size()));
            return;
        }
        if (fileSize(modelDir + L"\\flownet.param") <= 0 || fileSize(modelDir + L"\\flownet.bin") <= 0) {
            DsLog("RIFE: model files missing or empty next to plugin -> CPU optical flow fallback");
            return;
        }

        if (ncnn::create_gpu_instance() != 0) {
            DsLog("RIFE: Vulkan instance creation failed -> CPU optical flow fallback");
            return;
        }
        g_gpuCreated = true;
        if (ncnn::get_gpu_count() <= 0) {
            DsLog("RIFE: no Vulkan GPU -> CPU optical flow fallback");
            return;
        }

        const int gpuId = ncnn::get_default_gpu_index();
        // (gpuid, tta, tta_temporal, uhd, num_threads, rife_v2, rife_v4)
        g_rife = new RIFE(gpuId, false, false, false, 1, false, true);
        g_rife->load(modelDir); // always returns 0; the files were validated above
        g_available = true;
        g_state.store(1);
        DsLog("RIFE: ready on GPU %d (%s)", gpuId, ncnn::get_gpu_info(gpuId).device_name());
    } catch (...) {
        DsLog("RIFE: exception during init -> CPU optical flow fallback");
        delete g_rife;
        g_rife      = nullptr;
        g_available = false;
    }
}

} // namespace

bool RifeEngine::IsAvailable()
{
    const int state = g_state.load();
    if (state != 0) {
        return state == 1;
    }
    std::lock_guard<std::mutex> lock(g_rifeMutex);
    InitLocked();
    return g_available;
}

bool RifeEngine::Interpolate(
    const uint8_t* bgr0,
    const uint8_t* bgr1,
    int width,
    int height,
    float t,
    uint8_t* outBgr)
{
    if (!bgr0 || !bgr1 || !outBgr || width < 8 || height < 8) {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_rifeMutex);
    InitLocked();
    if (!g_available || !g_rife) {
        return false;
    }

    try {
        // Same packed-BGR layout rife-ncnn-vulkan's CLI uses on Windows (elemsize 3, elempack 3).
        const ncnn::Mat in0(width, height, const_cast<uint8_t*>(bgr0), static_cast<size_t>(3), 3);
        const ncnn::Mat in1(width, height, const_cast<uint8_t*>(bgr1), static_cast<size_t>(3), 3);
        ncnn::Mat out(width, height, outBgr, static_cast<size_t>(3), 3);

        const int ret = g_rife->process(in0, in1, t, out);
        if (ret != 0) {
            DsLog("RIFE: process failed ret=%d", ret);
            return false;
        }
        // process() writes into out's buffer for t in (0,1); for the t<=0 / t>=1 shortcuts it
        // reassigns the Mat instead, so copy if the data pointer changed.
        if (out.data != outBgr && out.data) {
            std::memcpy(outBgr, out.data, static_cast<size_t>(width) * height * 3);
        }
        return true;
    } catch (...) {
        DsLog("RIFE: exception during process");
        return false;
    }
}

void RifeEngine::Shutdown()
{
    std::lock_guard<std::mutex> lock(g_rifeMutex);
    delete g_rife;
    g_rife      = nullptr;
    g_available = false;
    if (g_gpuCreated) {
        ncnn::destroy_gpu_instance();
        g_gpuCreated = false;
    }
    g_initTried = false;
    g_state.store(0);
}

} // namespace dragspeed
