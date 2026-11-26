#include "AEConfig.h"
#include "entry.h"
#include "AE_Effect.h"
#include "AE_EffectCB.h"
#include "AE_Macros.h"
#include "Param_Utils.h"
#include "Smart_Utils.h"
#include "AEFX_SuiteHelper.h"
#include "AEGP_SuiteHandler.h"

#include "common/DragSpeedShared.h"
#include "common/DsLog.h"
#include "common/HostStrings.h"
#include "interp/OpticalFlowEngine.h"
#include "interp/RifeEngine.h"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

// Diagnostic logging (common/DsLog.h): enabled when %TEMP%\DragSpeed_debug.flag exists.
using dragspeed::DsLog;
using dragspeed::DsLogEnabled;

#define DS_ERR(expr)                                                        \
    do {                                                                    \
        if (!err) {                                                         \
            err = (expr);                                                   \
            if (err && err != PF_Interrupt_CANCEL) /* cancels are routine while scrubbing */ \
                DsLog("  FAILED err=%d at line %d: %s", static_cast<int>(err), __LINE__, #expr); \
        }                                                                   \
    } while (0)

LONG CALLBACK DsVectoredHandler(PEXCEPTION_POINTERS info)
{
    if (!info || !info->ExceptionRecord) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    // Only log hard faults (ignore C++ throws, debugger notifications, etc.)
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_STACK_OVERFLOW &&
        code != EXCEPTION_ARRAY_BOUNDS_EXCEEDED) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    HMODULE faultMod = nullptr;
    HMODULE selfMod  = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(info->ExceptionRecord->ExceptionAddress), &faultMod);
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&DsVectoredHandler), &selfMod);
    if (faultMod == selfMod) {
        DsLog("!!! HARD FAULT 0x%08lX in DragSpeed.aex at RVA 0x%llX",
              code,
              static_cast<unsigned long long>(
                  reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress) -
                  reinterpret_cast<uintptr_t>(selfMod)));
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

constexpr double kSourceFrameUnset = -1.0; // Source Frame default: not retimed -> passthrough
constexpr int    kBlurTaps         = 17;   // sample positions across the motion-blur shutter
constexpr int    kMaxBlurFrames    = 12;   // distinct source frames those taps can touch
constexpr double kMaxShutterFrames = 8.0;
constexpr A_long kCheckoutBaseId   = 1000;

struct DragSpeedPreRenderInfo {
    PF_Boolean enabled         = TRUE;
    PF_Boolean passthrough     = FALSE;
    A_long     interpMode      = DS_INTERP_OPTICAL_FLOW;
    A_long     flowQuality     = DS_FLOW_QUALITY_BALANCED;
    float      fractionalAlpha = 0.0f;
    PF_Boolean hasSecondFrame  = FALSE;
    // Motion blur (numBlurFrames > 0): checkout i (kCheckoutBaseId + i) is blended with blurWeights[i]
    int        numBlurFrames   = 0;
    float      blurWeights[kMaxBlurFrames] = {};
};

// Checks a parameter out and, as the SDK requires, back in when it goes out of scope.
class ScopedParam {
public:
    ScopedParam(PF_InData* in_data, A_long index, A_long time) : m_in(in_data)
    {
        AEFX_CLR_STRUCT(m_def);
        m_err = PF_CHECKOUT_PARAM(in_data, index, time, in_data->time_step, in_data->time_scale, &m_def);
    }
    ~ScopedParam()
    {
        if (m_err == PF_Err_NONE) {
            PF_CHECKIN_PARAM(m_in, &m_def);
        }
    }
    ScopedParam(const ScopedParam&) = delete;
    ScopedParam& operator=(const ScopedParam&) = delete;
    PF_Err err() const { return m_err; }
    const PF_ParamDef& def() const { return m_def; }

private:
    PF_InData*  m_in;
    PF_ParamDef m_def;
    PF_Err      m_err = PF_Err_NONE;
};

void DisposePreRenderData(void* pre_render_dataPV)
{
    if (pre_render_dataPV) {
        std::free(pre_render_dataPV);
    }
}

A_Time FrameIndexToSourceTime(A_long frameIdx, A_long timeStep, A_u_long timeScale, A_long totalTime)
{
    A_Time t;
    t.scale = (timeScale > 0) ? timeScale : 30000;
    const long long safeStep = (timeStep > 0) ? static_cast<long long>(timeStep) : 1000LL;
    long long ticks = std::max(0LL, static_cast<long long>(frameIdx) * safeStep);
    if (totalTime > safeStep) {
        ticks = std::min<long long>(ticks, static_cast<long long>(totalTime) - safeStep);
    }
    t.value = static_cast<A_long>(std::min<long long>(ticks, 0x7FFFFFF0LL));
    return t;
}

PF_Err About(PF_InData* /*in_data*/, PF_OutData* out_data, PF_ParamDef* /*params*/[], PF_LayerDef* /*output*/)
{
    std::snprintf(
        out_data->return_msg,
        sizeof(out_data->return_msg),
        "%s v%d.%d\r作者：%s\r拖动 Playhead 录制变速曲线，松手后自动写入关键帧\rAI 光流补帧，无需预合成。",
        DRAGSPEED_EFFECT_NAME,
        DRAGSPEED_MAJOR_VERSION,
        DRAGSPEED_MINOR_VERSION,
        DRAGSPEED_AUTHOR);
    return PF_Err_NONE;
}

PF_Err GlobalSetup(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* /*params*/[], PF_LayerDef* /*output*/)
{
    if (DsLogEnabled()) {
        static void* s_vehHandle = AddVectoredExceptionHandler(1, DsVectoredHandler);
        (void)s_vehHandle;
        DsLog("GlobalSetup: host AE %d.%d", static_cast<int>(in_data->version.major), static_cast<int>(in_data->version.minor));
    }

    out_data->my_version = PF_VERSION(
        DRAGSPEED_MAJOR_VERSION,
        DRAGSPEED_MINOR_VERSION,
        DRAGSPEED_BUG_VERSION,
        DRAGSPEED_STAGE_VERSION,
        DRAGSPEED_BUILD_VERSION);

    // 0x02000002 -- deliberately NO PF_OutFlag_NON_PARAM_VARY: the output depends only on the
    // parameters, so AE can keep its RAM-preview cache while the Playhead is being dragged.
    out_data->out_flags =
        PF_OutFlag_WIDE_TIME_INPUT |
        PF_OutFlag_DEEP_COLOR_AWARE;

    // 0x48021400 (must match eGL2 in the PiPL). Names/strings are UTF-8 (Chinese UI).
    out_data->out_flags2 =
        PF_OutFlag2_STRINGS_ARE_UTF8          |
        PF_OutFlag2_SUPPORTS_SMART_RENDER     |
        PF_OutFlag2_FLOAT_COLOR_AWARE         |
        PF_OutFlag2_AUTOMATIC_WIDE_TIME_INPUT |
        PF_OutFlag2_SUPPORTS_THREADED_RENDERING;

    return PF_Err_NONE;
}

PF_Err ParamsSetup(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* /*params*/[], PF_LayerDef* /*output*/)
{
    PF_Err err = PF_Err_NONE;
    PF_ParamDef def;

    // Names in the encoding this AE version reads (see common/HostStrings.h). The strings must
    // stay alive until PF_ADD_PARAM has copied them, i.e. until the end of this function.
    using dragspeed::HostParamString;
    const std::string nameEnable  = HostParamString("启用拖动变速", "Enable Retiming");
    const std::string nameFrame   = HostParamString("源素材帧", "Source Frame");
    const std::string nameEngine  = HostParamString("补帧引擎", "Interpolation");
    const std::string itemsEngine = HostParamString("AI 光流 RIFE v4.6 (GPU)|帧融合 (快速)|最近帧 (不补帧)|DIS 光流 (CPU)",
                                                    "AI RIFE v4.6 (GPU)|Frame Blend (Fast)|Nearest Frame|DIS Optical Flow (CPU)");
    const std::string nameQuality = HostParamString("DIS 光流质量", "DIS Flow Quality");
    const std::string itemsQuality = HostParamString("高 (遮挡边缘更锐利)|均衡 (推荐)|快速预览",
                                                     "High|Balanced (Recommended)|Fast Preview");
    const std::string nameBlur    = HostParamString("快放动态模糊", "Fast-Forward Motion Blur");

    PF_ADD_CHECKBOXX(
        nameEnable.c_str(),
        TRUE,
        0,
        DS_DISK_ID_ENABLE);

    // kSourceFrameUnset (-1) = "not retimed yet": the layer plays unchanged until the hook writes
    // keyframes. (0 is a real value: a hold on the first frame.)
    PF_ADD_FLOAT_SLIDERX(
        nameFrame.c_str(),
        kSourceFrameUnset,
        1000000.0,
        0.0,
        3000.0,
        kSourceFrameUnset,
        PF_Precision_HUNDREDTHS,
        0,
        0,
        DS_DISK_ID_SOURCE_FRAME);

    PF_ADD_POPUPX(
        nameEngine.c_str(),
        4,
        DS_INTERP_OPTICAL_FLOW,
        itemsEngine.c_str(),
        0,
        DS_DISK_ID_INTERP_MODE);

    PF_ADD_POPUPX(
        nameQuality.c_str(),
        3,
        DS_FLOW_QUALITY_BALANCED,
        itemsQuality.c_str(),
        0,
        DS_DISK_ID_FLOW_QUALITY);

    PF_ADD_FLOAT_SLIDERX(
        nameBlur.c_str(),
        0.0,
        200.0,
        0.0,
        150.0,
        65.0,
        PF_Precision_TENTHS,
        PF_ValueDisplayFlag_PERCENT,
        0,
        DS_DISK_ID_MOTION_BLUR);

    out_data->num_params = DS_NUM_PARAMS;
    return err;
}

PF_Err PreRender(PF_InData* in_data, PF_OutData* /*out_data*/, PF_PreRenderExtra* extra)
{
    PF_Err err = PF_Err_NONE;

    auto* infoP = static_cast<DragSpeedPreRenderInfo*>(std::malloc(sizeof(DragSpeedPreRenderInfo)));
    if (!infoP) {
        return PF_Err_OUT_OF_MEMORY;
    }
    *infoP = DragSpeedPreRenderInfo{};
    extra->output->pre_render_data = infoP;
    extra->output->delete_pre_render_data_func = DisposePreRenderData;

    // Parameters (checked back in when these go out of scope)
    double rawFrame = kSourceFrameUnset, rawNext = kSourceFrameUnset, mblurStrength = 0.0;
    {
        const A_long t = in_data->current_time;
        ScopedParam enableP(in_data, DS_PARAM_ENABLE, t);
        ScopedParam frameP(in_data, DS_PARAM_SOURCE_FRAME, t);
        ScopedParam nextP(in_data, DS_PARAM_SOURCE_FRAME, t + in_data->time_step);
        ScopedParam modeP(in_data, DS_PARAM_INTERP_MODE, t);
        ScopedParam qualP(in_data, DS_PARAM_FLOW_QUALITY, t);
        ScopedParam blurP(in_data, DS_PARAM_MOTION_BLUR, t);
        for (const ScopedParam* p : {&enableP, &frameP, &nextP, &modeP, &qualP, &blurP}) {
            if (p->err() != PF_Err_NONE) {
                return p->err();
            }
        }
        infoP->enabled     = enableP.def().u.bd.value;
        infoP->interpMode  = modeP.def().u.pd.value;
        infoP->flowQuality = qualP.def().u.pd.value;
        rawFrame      = frameP.def().u.fs_d.value;
        rawNext       = nextP.def().u.fs_d.value;
        mblurStrength = blurP.def().u.fs_d.value / 100.0;
    }

    // Not retimed yet (Source Frame still at its "unset" default) or disabled -> unchanged layer.
    // (No coupling to the drag hook: rendering never changes while the Playhead is dragged, so
    //  AE's preview cache stays valid. The speed change is written only on mouse release.)
    if (!infoP->enabled || rawFrame < kSourceFrameUnset * 0.5) {
        infoP->passthrough = TRUE;
    }
    const double targetFrame = std::max(0.0, rawFrame);
    const double nextFrame   = std::max(0.0, rawNext);
    const double speedSlope  = std::abs(nextFrame - targetFrame);

    PF_RenderRequest req = extra->input->output_request;
    req.preserve_rgb_of_zero_alpha = FALSE;

    auto checkoutFrame = [&](A_long id, A_long frameIdx, bool unionRect) {
        const A_Time ft = FrameIndexToSourceTime(frameIdx, in_data->time_step, in_data->time_scale, in_data->total_time);
        PF_CheckoutResult res{};
        DS_ERR(extra->cb->checkout_layer(in_data->effect_ref, DS_INPUT, id, &req, ft.value, in_data->time_step,
                                         ft.scale, &res));
        if (unionRect) {
            UnionLRect(&res.result_rect, &extra->output->result_rect);
            UnionLRect(&res.max_result_rect, &extra->output->max_result_rect);
        }
        return ft.value;
    };

    if (infoP->passthrough) {
        PF_CheckoutResult inResult{};
        DS_ERR(extra->cb->checkout_layer(in_data->effect_ref, DS_INPUT, kCheckoutBaseId, &req, in_data->current_time,
                                         in_data->time_step, in_data->time_scale, &inResult));
        UnionLRect(&inResult.result_rect, &extra->output->result_rect);
        UnionLRect(&inResult.max_result_rect, &extra->output->max_result_rect);
    } else if (speedSlope > 1.35 && mblurStrength > 0.05) {
        // Fast-forward motion blur: average the footage over the shutter. Taps sit at fractional
        // frame positions; each tap is split linearly between its two neighbouring frames, so the
        // result has no whole-frame stepping, and every source frame is checked out only once.
        const double span = std::min(kMaxShutterFrames, speedSlope * 0.5 * mblurStrength);
        const double first = std::max(0.0, targetFrame - 0.5 * span);
        const A_long base = static_cast<A_long>(std::floor(first));
        double weights[kMaxBlurFrames] = {};
        for (int k = 0; k < kBlurTaps; ++k) {
            const double pos = std::max(0.0, targetFrame + (static_cast<double>(k) / (kBlurTaps - 1) - 0.5) * span);
            const double f = std::floor(pos);
            const int i = std::clamp(static_cast<int>(f) - static_cast<int>(base), 0, kMaxBlurFrames - 2);
            const double frac = pos - f;
            weights[i]     += (1.0 - frac) / kBlurTaps;
            weights[i + 1] += frac / kBlurTaps;
        }
        int n = kMaxBlurFrames;
        while (n > 1 && weights[n - 1] < 1e-6) {
            --n;
        }
        infoP->numBlurFrames = n;
        for (int i = 0; i < n; ++i) {
            infoP->blurWeights[i] = static_cast<float>(weights[i]);
            checkoutFrame(kCheckoutBaseId + i, base + i, true); // every frame contributes to the bounds
        }
    } else {
        const bool nearest = (infoP->interpMode == DS_INTERP_NEAREST);
        const A_long frame0 = static_cast<A_long>(nearest ? std::llround(targetFrame) : std::floor(targetFrame));
        const float alpha = nearest ? 0.0f : static_cast<float>(targetFrame - static_cast<double>(frame0));
        infoP->fractionalAlpha = alpha;

        const A_long time0 = checkoutFrame(kCheckoutBaseId, frame0, true);
        if (alpha > 0.002f) {
            const A_Time t1 = FrameIndexToSourceTime(frame0 + 1, in_data->time_step, in_data->time_scale, in_data->total_time);
            if (t1.value != time0) {
                infoP->hasSecondFrame = TRUE;
                checkoutFrame(kCheckoutBaseId + 1, frame0 + 1, false);
            }
        }
    }

    return err;
}

// AI RIFE v4.6 interpolation (GPU), straight from AE's buffers: world -> 8-bit BGR -> RIFE ->
// output world (alpha cross-faded linearly). Same result as converting through float planes, with
// ~1/7 of the temporary memory (matters for 4K under multi-frame rendering). Returns false (caller
// falls back to CPU DIS) when the GPU/model is unavailable or the frames differ in size. RIFE works
// on 8-bit BGR, so the colour result is 8-bit precision even in 16/32 bpc projects.
bool InterpolateWorldsWithRife(const PF_EffectWorld& w0, const PF_EffectWorld& w1, int bitDepth, float t,
                               PF_EffectWorld& out)
{
    if (w0.width != w1.width || w0.height != w1.height || w0.width < 8 || w0.height < 8) {
        return false;
    }
    if (!dragspeed::RifeEngine::IsAvailable()) {
        return false;
    }
    const int w = w0.width;
    const int h = w0.height;
    const size_t n = static_cast<size_t>(w) * h * 3;
    std::vector<uint8_t> bgr0(n), bgr1(n), bgrOut(n);
    dragspeed::OpticalFlowEngine::WorldToBgr8(w0, bitDepth, bgr0.data());
    dragspeed::OpticalFlowEngine::WorldToBgr8(w1, bitDepth, bgr1.data());
    if (!dragspeed::RifeEngine::Interpolate(bgr0.data(), bgr1.data(), w, h, t, bgrOut.data())) {
        return false;
    }
    dragspeed::OpticalFlowEngine::ExportBgr8WithAlpha(bgrOut.data(), w, h, w0, w1, t, bitDepth, out);
    return true;
}

PF_Err SmartRender(PF_InData* in_data, PF_OutData* out_data, PF_SmartRenderExtra* extra)
{
    PF_Err err = PF_Err_NONE, err2 = PF_Err_NONE;
    AEGP_SuiteHandler suites(in_data->pica_basicP);

    const auto* infoP = static_cast<const DragSpeedPreRenderInfo*>(extra->input->pre_render_data);
    if (!infoP) {
        return PF_Err_INTERNAL_STRUCT_DAMAGED;
    }

    // SDK order: check out input pixels first, then the output buffer.
    PF_EffectWorld* frame0WorldP = nullptr;
    DS_ERR(extra->cb->checkout_layer_pixels(in_data->effect_ref, kCheckoutBaseId, &frame0WorldP));

    PF_EffectWorld* outWorldP = nullptr;
    DS_ERR(extra->cb->checkout_output(in_data->effect_ref, &outWorldP));

    if (err || !outWorldP || !outWorldP->data) {
        if (err != PF_Interrupt_CANCEL) {
            DsLog("  early exit err=%d out=%p", static_cast<int>(err), static_cast<void*>(outWorldP));
        }
        return err;
    }

    PF_PixelFormat pixFmt = PF_PixelFormat_ARGB32;
    {
        PF_WorldSuite2* wsP = nullptr;
        if (AEFX_AcquireSuite(in_data, out_data, kPFWorldSuite, kPFWorldSuiteVersion2, "PFWorldSuite2",
                              reinterpret_cast<void**>(&wsP)) == PF_Err_NONE && wsP) {
            DS_ERR(wsP->PF_GetPixelFormat(outWorldP, &pixFmt));
            AEFX_ReleaseSuite(in_data, out_data, kPFWorldSuite, kPFWorldSuiteVersion2, "PFWorldSuite2");
        } else {
            DsLog("  could not acquire PFWorldSuite2");
        }
    }

    int bitDepth = 8;
    if (pixFmt == PF_PixelFormat_ARGB128) bitDepth = 32;
    else if (pixFmt == PF_PixelFormat_ARGB64) bitDepth = 16;


    if (!err && frame0WorldP && frame0WorldP->data) {
        if (infoP->passthrough || (infoP->numBlurFrames <= 1 && !infoP->hasSecondFrame)) {
            DS_ERR(suites.WorldTransformSuite1()->copy(
                in_data->effect_ref, frame0WorldP, outWorldP, nullptr, nullptr));
        } else if (infoP->numBlurFrames > 1) {
            // Weighted average of the checked-out frames. Frames whose buffer size differs from
            // frame 0 (layers whose bounds change over time) are left out and the weights renormalised.
            std::vector<dragspeed::PlanarFrame> subFrames;
            std::vector<float> weights;
            subFrames.reserve(infoP->numBlurFrames);
            weights.reserve(infoP->numBlurFrames);

            dragspeed::PlanarFrame pf0;
            dragspeed::OpticalFlowEngine::ImportEffectWorld(*frame0WorldP, bitDepth, pf0);
            subFrames.push_back(std::move(pf0));
            weights.push_back(infoP->blurWeights[0]);

            for (int s = 1; s < infoP->numBlurFrames; ++s) {
                PF_EffectWorld* subW = nullptr;
                const PF_Err subErr = extra->cb->checkout_layer_pixels(in_data->effect_ref, kCheckoutBaseId + s, &subW);
                if (subErr == PF_Err_NONE) {
                    if (subW && subW->data && subW->width == frame0WorldP->width && subW->height == frame0WorldP->height) {
                        dragspeed::PlanarFrame pfs;
                        dragspeed::OpticalFlowEngine::ImportEffectWorld(*subW, bitDepth, pfs);
                        subFrames.push_back(std::move(pfs));
                        weights.push_back(infoP->blurWeights[s]);
                    }
                    ERR2(extra->cb->checkin_layer_pixels(in_data->effect_ref, kCheckoutBaseId + s));
                } else if (subErr != PF_Interrupt_CANCEL) { // cancels are routine while scrubbing
                    DsLog("  blur frame %d checkout failed err=%d", s, static_cast<int>(subErr));
                }
            }

            if (PF_ABORT(in_data)) {
                err = PF_Interrupt_CANCEL;
            } else {
                dragspeed::PlanarFrame blurred;
                dragspeed::OpticalFlowEngine::AccumulateMotionBlur(subFrames, weights, blurred);
                dragspeed::OpticalFlowEngine::ExportEffectWorld(blurred, bitDepth, *outWorldP);
            }
        } else {
            PF_EffectWorld* frame1WorldP = nullptr;
            const PF_Err f1Err = extra->cb->checkout_layer_pixels(in_data->effect_ref, kCheckoutBaseId + 1, &frame1WorldP);
            if (f1Err == PF_Err_NONE && frame1WorldP && frame1WorldP->data) {
                // (Nearest never gets here: it checks out a single, rounded frame.)
                if (PF_ABORT(in_data)) {
                    err = PF_Interrupt_CANCEL; // AE no longer needs this frame (e.g. the user scrubbed on)
                } else if (infoP->interpMode == DS_INTERP_OPTICAL_FLOW &&
                           InterpolateWorldsWithRife(*frame0WorldP, *frame1WorldP, bitDepth,
                                                     infoP->fractionalAlpha, *outWorldP)) {
                    // AI RIFE (GPU) done
                } else {
                    // Frame blend, or DIS optical flow (CPU) when chosen or when RIFE is unavailable
                    dragspeed::PlanarFrame pf0, pf1, pfOut;
                    dragspeed::OpticalFlowEngine::ImportEffectWorld(*frame0WorldP, bitDepth, pf0);
                    dragspeed::OpticalFlowEngine::ImportEffectWorld(*frame1WorldP, bitDepth, pf1);
                    if (infoP->interpMode == DS_INTERP_FRAME_BLEND) {
                        dragspeed::OpticalFlowEngine::BlendFramesLinear(pf0, pf1, infoP->fractionalAlpha, pfOut);
                    } else {
                        dragspeed::OpticalFlowEngine::InterpolateOpticalFlow(
                            pf0, pf1, infoP->fractionalAlpha, infoP->flowQuality, pfOut);
                    }
                    if (PF_ABORT(in_data)) {
                        err = PF_Interrupt_CANCEL;
                    } else {
                        dragspeed::OpticalFlowEngine::ExportEffectWorld(pfOut, bitDepth, *outWorldP);
                    }
                }
            } else {
                DsLog("  frame1 unavailable err=%d -> copy", static_cast<int>(f1Err));
                DS_ERR(suites.WorldTransformSuite1()->copy(
                    in_data->effect_ref, frame0WorldP, outWorldP, nullptr, nullptr));
            }
            if (f1Err == PF_Err_NONE) {
                ERR2(extra->cb->checkin_layer_pixels(in_data->effect_ref, kCheckoutBaseId + 1));
            }
        }
    }

    if (frame0WorldP) {
        ERR2(extra->cb->checkin_layer_pixels(in_data->effect_ref, kCheckoutBaseId));
    }

    return err;
}

} // namespace

// Required by AEGP_SuiteHandler
// Called when this AE version lacks a suite version we ask for (e.g. a suite newer than the host).
// Logged, because the callers catch the exception and would otherwise fail silently.
void AEGP_SuiteHandler::MissingSuiteError() const
{
    DsLog("Missing AE suite in this AE version (host too old for a suite version we use)");
    throw static_cast<A_Err>(A_Err_MISSING_SUITE);
}

extern "C" DllExport PF_Err PluginDataEntryFunction2(
    PF_PluginDataPtr inPtr,
    PF_PluginDataCB2 inPluginDataCallBackPtr,
    SPBasicSuite* /*inSPBasicSuitePtr*/,
    const char* /*inHostName*/,
    const char* /*inHostVersion*/)
{
    PF_Err result = PF_Err_INVALID_CALLBACK;
    result = PF_REGISTER_EFFECT_EXT2(
        inPtr,
        inPluginDataCallBackPtr,
        DRAGSPEED_EFFECT_NAME_REG,
        DRAGSPEED_EFFECT_MATCH_NAME,
        DRAGSPEED_EFFECT_CATEGORY,
        AE_RESERVED_INFO,
        "EffectMain",
        "https://adobe.com");
    return result;
}

extern "C" DllExport PF_Err EffectMain(
    PF_Cmd cmd,
    PF_InData* in_data,
    PF_OutData* out_data,
    PF_ParamDef* params[],
    PF_LayerDef* output,
    void* extra)
{
    PF_Err err = PF_Err_NONE;
    try {
        switch (cmd) {
        case PF_Cmd_ABOUT:
            err = About(in_data, out_data, params, output);
            break;
        case PF_Cmd_GLOBAL_SETUP:
            err = GlobalSetup(in_data, out_data, params, output);
            break;
        case PF_Cmd_GLOBAL_SETDOWN:
            dragspeed::RifeEngine::Shutdown();
            break;
        case PF_Cmd_PARAMS_SETUP:
            err = ParamsSetup(in_data, out_data, params, output);
            break;
        case PF_Cmd_SMART_PRE_RENDER:
            err = PreRender(in_data, out_data, reinterpret_cast<PF_PreRenderExtra*>(extra));
            break;
        case PF_Cmd_SMART_RENDER:
            err = SmartRender(in_data, out_data, reinterpret_cast<PF_SmartRenderExtra*>(extra));
            break;
        default:
            break;
        }
    } catch (PF_Err& thrownErr) {
        DsLog("EffectMain cmd=%d threw PF_Err %d", static_cast<int>(cmd), static_cast<int>(thrownErr));
        err = thrownErr;
    } catch (...) {
        DsLog("EffectMain cmd=%d threw unknown C++ exception", static_cast<int>(cmd));
        err = PF_Err_INTERNAL_STRUCT_DAMAGED;
    }
    if (err) {
        DsLog("EffectMain cmd=%d returning err=%d", static_cast<int>(cmd), static_cast<int>(err));
    }
    return err;
}
