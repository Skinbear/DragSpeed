#include "../common/DsLog.h"
#include "LayerTimeManager.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace dragspeed {

namespace {

// Negative times are valid (a layer may start before the comp). Coarse scales (e.g. one tick per
// frame) are refined by an integer factor so sub-frame keyframe times survive and frame-aligned
// times stay exact.
A_Time SecondsToATime(double sec, A_u_long scale)
{
    A_u_long safeScale = (scale > 0) ? scale : 30000;
    if (safeScale < 10000) {
        safeScale *= (10000 + safeScale - 1) / safeScale;
    }
    A_Time t;
    t.scale = safeScale;
    const double ticks = std::clamp(sec * static_cast<double>(safeScale), -2.0e9, 2.0e9);
    t.value = static_cast<A_long>(std::llround(ticks));
    return t;
}

double ATimeToSeconds(const A_Time& t)
{
    if (t.scale == 0) {
        return 0.0;
    }
    return static_cast<double>(t.value) / static_cast<double>(t.scale);
}

// Finds an installed effect key by match name (or UI name fallback)
bool FindInstalledEffectKey(
    AEGP_SuiteHandler& suites,
    const char* targetMatchName,
    AEGP_InstalledEffectKey& outKey)
{
    outKey = AEGP_InstalledEffectKey_NONE;
    AEGP_InstalledEffectKey curKey = AEGP_InstalledEffectKey_NONE;
    AEGP_InstalledEffectKey nextKey = AEGP_InstalledEffectKey_NONE;

    while (DS_CALL(suites.EffectSuite4()->AEGP_GetNextInstalledEffect(curKey, &nextKey)) == A_Err_NONE &&
           nextKey != AEGP_InstalledEffectKey_NONE) {
        A_char matchName[AEGP_MAX_EFFECT_MATCH_NAME_SIZE + 1] = {0};
        if (DS_CALL(suites.EffectSuite4()->AEGP_GetEffectMatchName(nextKey, matchName)) == A_Err_NONE) {
            if (std::strcmp(matchName, targetMatchName) == 0) {
                outKey = nextKey;
                return true;
            }
        }
        curKey = nextKey;
    }
    return false;
}

// Finds an already-applied effect on layerH matching any of matchNames, or applies applyMatchName if non-null
AEGP_EffectRefH FindOrApplyEffectOnLayer(
    AEGP_SuiteHandler& suites,
    AEGP_PluginID pluginId,
    AEGP_LayerH layerH,
    const char* const* candidateMatchNames,
    size_t numCandidates,
    const char* autoApplyMatchName)
{
    A_long numEffects = 0;
    if (DS_CALL(suites.EffectSuite4()->AEGP_GetLayerNumEffects(layerH, &numEffects)) == A_Err_NONE) {
        for (A_long i = 0; i < numEffects; ++i) {
            AEGP_EffectRefH effH = nullptr;
            if (DS_CALL(suites.EffectSuite4()->AEGP_GetLayerEffectByIndex(pluginId, layerH, i, &effH)) == A_Err_NONE && effH) {
                AEGP_InstalledEffectKey key = AEGP_InstalledEffectKey_NONE;
                if (DS_CALL(suites.EffectSuite4()->AEGP_GetInstalledKeyFromLayerEffect(effH, &key)) == A_Err_NONE) {
                    A_char matchName[AEGP_MAX_EFFECT_MATCH_NAME_SIZE + 1] = {0};
                    if (DS_CALL(suites.EffectSuite4()->AEGP_GetEffectMatchName(key, matchName)) == A_Err_NONE) {
                        for (size_t c = 0; c < numCandidates; ++c) {
                            if (std::strcmp(matchName, candidateMatchNames[c]) == 0) {
                                return effH; // Caller disposes
                            }
                        }
                    }
                }
                DS_CALL(suites.EffectSuite4()->AEGP_DisposeEffect(effH));
            }
        }
    }

    if (autoApplyMatchName != nullptr) {
        AEGP_InstalledEffectKey installKey = AEGP_InstalledEffectKey_NONE;
        if (FindInstalledEffectKey(suites, autoApplyMatchName, installKey)) {
            AEGP_EffectRefH newEffH = nullptr;
            if (DS_CALL(suites.EffectSuite4()->AEGP_ApplyEffect(pluginId, layerH, installKey, &newEffH)) == A_Err_NONE) {
                return newEffH;
            }
        }
    }
    return nullptr;
}

// Zero Pre-comp Trick:
// Enabling Time Remap (AE creates an identity curve between the layer's in and out points) lifts a
// footage layer's out-point ceiling, so the layer can be extended while the effect still checks out
// the exact source frames.
// AEGP_SetLayerFlag(AEGP_LayerFlag_TIME_REMAPPING, TRUE) is a known no-op in AE (returns no
// error but leaves time remapping off). The reliable route is ExtendScript via AEGP_ExecuteScript.
// Returns true when the layer ends up with time remapping enabled.
bool EnableTimeRemapping(AEGP_SuiteHandler& suites, AEGP_PluginID pluginId, const ActiveLayerContext& ctx)
{
    AEGP_LayerFlags flags = 0;
    DS_CALL(suites.LayerSuite8()->AEGP_GetLayerFlags(ctx.layerH, &flags));
    if (flags & AEGP_LayerFlag_TIME_REMAPPING) {
        return true;
    }
    A_long itemId = 0, layerIdx = 0;
    if (DS_CALL(suites.ItemSuite8()->AEGP_GetItemID(ctx.compItemH, &itemId)) != A_Err_NONE ||
        DS_CALL(suites.LayerSuite8()->AEGP_GetLayerIndex(ctx.layerH, &layerIdx)) != A_Err_NONE) {
        return false;
    }
    char script[256];
    std::snprintf(script, sizeof(script),
                  "(function(){var c=app.project.itemByID(%d);var l=c.layer(%d);"
                  "if(l.canSetTimeRemapEnabled){l.timeRemapEnabled=true;}return l.timeRemapEnabled;})();",
                  static_cast<int>(itemId), static_cast<int>(layerIdx + 1)); // ExtendScript is 1-based
    AEGP_MemHandle resultH = nullptr, errorH = nullptr;
    DS_CALL(suites.UtilitySuite6()->AEGP_ExecuteScript(pluginId, script, FALSE, &resultH, &errorH));
    auto readAndFree = [&](AEGP_MemHandle h) {
        std::string text;
        if (h) {
            void* ptr = nullptr;
            if (DS_CALL(suites.MemorySuite1()->AEGP_LockMemHandle(h, &ptr)) == A_Err_NONE && ptr) {
                text = static_cast<const char*>(ptr);
                DS_CALL(suites.MemorySuite1()->AEGP_UnlockMemHandle(h));
            }
            DS_CALL(suites.MemorySuite1()->AEGP_FreeMemHandle(h));
        }
        return text;
    };
    const std::string result = readAndFree(resultH);
    const std::string error  = readAndFree(errorH);

    flags = 0;
    DS_CALL(suites.LayerSuite8()->AEGP_GetLayerFlags(ctx.layerH, &flags));
    const bool on = (flags & AEGP_LayerFlag_TIME_REMAPPING) != 0;
    DsLog("EnableTimeRemapping via script: result='%s' error='%s' -> %s",
          result.c_str(), error.c_str(), on ? "ON" : "still OFF");
    return on;
}

void ShiftLayerOutPoint(
    AEGP_SuiteHandler& suites,
    AEGP_PluginID pluginId,
    const ActiveLayerContext& ctx,
    double shiftSec,              // + = content after B moved later (slow-mo), - = earlier (fast)
    bool keepIdentityTimeRemap)
{
    if (std::abs(shiftSec) <= 1e-4) {
        return;
    }

    AEGP_LayerFlags flags = 0;
    DS_CALL(suites.LayerSuite8()->AEGP_GetLayerFlags(ctx.layerH, &flags));
    const bool alreadyTimeRemapped = (flags & AEGP_LayerFlag_TIME_REMAPPING) != 0;

    if (shiftSec > 0.0 && !alreadyTimeRemapped && keepIdentityTimeRemap &&
        EnableTimeRemapping(suites, pluginId, ctx)) {

        // Enabling time remapping creates 2 identity keyframes at the layer's in and out points.
        // Never delete all Time Remap keyframes: AE switches time remapping off at 0 keyframes.
        AEGP_StreamRefH trStreamH = nullptr;
        if (DS_CALL(suites.StreamSuite5()->AEGP_GetNewLayerStream(
                pluginId, ctx.layerH, AEGP_LayerStream_TIME_REMAP, &trStreamH)) == A_Err_NONE &&
            trStreamH) {
            A_long numKfs = 0;
            DS_CALL(suites.KeyframeSuite4()->AEGP_GetStreamNumKFs(trStreamH, &numKfs));
            if (numKfs >= 2) {
                DS_CALL(suites.KeyframeSuite4()->AEGP_SetKeyframeInterpolation(
                    trStreamH, 0, AEGP_KeyInterp_LINEAR, AEGP_KeyInterp_LINEAR));
                DS_CALL(suites.KeyframeSuite4()->AEGP_SetKeyframeInterpolation(
                    trStreamH, numKfs - 1, AEGP_KeyInterp_LINEAR, AEGP_KeyInterp_HOLD));
            }
            DS_CALL(suites.StreamSuite5()->AEGP_DisposeStream(trStreamH));
        }
    }

    // Move the out-point by the same amount the content after B moved (keeps user trims intact)
    A_Time inPtComp{}, durComp{};
    if (DS_CALL(suites.LayerSuite8()->AEGP_GetLayerInPoint(ctx.layerH, AEGP_LTimeMode_CompTime, &inPtComp)) == A_Err_NONE &&
        DS_CALL(suites.LayerSuite8()->AEGP_GetLayerDuration(ctx.layerH, AEGP_LTimeMode_CompTime, &durComp)) == A_Err_NONE) {
        const double minDur    = 1.0 / std::max(1.0, ctx.compFps);
        const double newDurSec = std::max(minDur, ATimeToSeconds(durComp) + shiftSec);
        const A_Time newDurT   = SecondsToATime(newDurSec, durComp.scale ? durComp.scale : ctx.timeScale);

        // Extend the composition FIRST: AE clamps a layer's out-point to the comp end, so
        // lengthening the layer before the comp silently cut it back to the old comp duration.
        const double newLayerOutSec = ATimeToSeconds(inPtComp) + newDurSec;
        A_Time compDurT{};
        double compDurSec = ctx.compDurSec;
        if (DS_CALL(suites.ItemSuite8()->AEGP_GetItemDuration(ctx.compItemH, &compDurT)) == A_Err_NONE) {
            compDurSec = ATimeToSeconds(compDurT);
        }
        if (newLayerOutSec > compDurSec + 1e-6) {
            // One second of headroom, rounded up to a whole comp frame
            const double fps = (ctx.compFps > 1.0) ? ctx.compFps : 30.0;
            const double newCompDurSec = std::ceil((newLayerOutSec + 1.0) * fps - 1e-6) / fps;
            const A_Time newCompDurT = SecondsToATime(newCompDurSec, ctx.timeScale);
            DS_CALL(suites.CompSuite10()->AEGP_SetCompDuration(ctx.compH, &newCompDurT));
        }

        DS_CALL(suites.LayerSuite8()->AEGP_SetLayerInPointAndDuration(
            ctx.layerH, AEGP_LTimeMode_CompTime, &inPtComp, &newDurT));

        // Read back so the log shows what AE actually accepted
        A_Time gotDurT{};
        AEGP_LayerFlags gotFlags = 0;
        DS_CALL(suites.LayerSuite8()->AEGP_GetLayerDuration(ctx.layerH, AEGP_LTimeMode_CompTime, &gotDurT));
        DS_CALL(suites.LayerSuite8()->AEGP_GetLayerFlags(ctx.layerH, &gotFlags));
        DsLog("Layer out-point shift %+.3fs: duration %.3fs -> requested %.3fs, AE now %.3fs (time remap %s, comp %.3fs)",
              shiftSec, ATimeToSeconds(durComp), newDurSec, ATimeToSeconds(gotDurT),
              (gotFlags & AEGP_LayerFlag_TIME_REMAPPING) ? "on" : "off", compDurSec);
    }
}

AEGP_KeyframeInterpolationType ToAeInterp(CurveInterp c)
{
    switch (c) {
    case CurveInterp::Bezier: return AEGP_KeyInterp_BEZIER;
    case CurveInterp::Hold:   return AEGP_KeyInterp_HOLD;
    default:                  return AEGP_KeyInterp_LINEAR;
    }
}

CurveInterp FromAeInterp(AEGP_KeyframeInterpolationType t)
{
    if (t == AEGP_KeyInterp_BEZIER) return CurveInterp::Bezier;
    if (t == AEGP_KeyInterp_HOLD)   return CurveInterp::Hold;
    return CurveInterp::Linear;
}

// Writes the recorded A->B ramp into a 1D stream (Source Frame in frames, or Time Remap in seconds)
// so that ONLY the A->B section changes speed (see PlanLocalRampCurve). Later keyframes keep
// their shape and move in time; outShiftSec reports how far (+ = later) the content after B moved.
bool WriteCurveToOneDStream(
    AEGP_SuiteHandler& suites,
    AEGP_PluginID pluginId,
    AEGP_LayerH layerH,
    AEGP_StreamRefH streamH,
    const std::vector<SimplifiedKeyframe>& keyframes,
    double valueScale,    // 1.0 for frame streams, 1.0/sourceFps for Time Remap (seconds)
    double unitsPerSec,   // stream units per comp second at 1.0x
    double layerOffsetSec,
    A_u_long timeScale,
    double endValue,      // stream value of the last source frame
    double* outShiftSec)
{
    if (outShiftSec) {
        *outShiftSec = 0.0;
    }
    if (!streamH || keyframes.size() < 2) {
        return false;
    }

    A_short tempDims = 1;
    DS_CALL(suites.KeyframeSuite4()->AEGP_GetStreamTemporalDimensionality(streamH, &tempDims));
    const A_long dimIdx = (tempDims > 0) ? (tempDims - 1) : 0;

    // 1) Snapshot the existing keyframes (time, value, interpolation, ease, flags)
    RampCurveInput input;
    input.ramp           = keyframes;
    input.valueScale     = valueScale;
    input.unitsPerSec    = unitsPerSec;
    input.layerOffsetSec = layerOffsetSec;
    input.endValue       = endValue;

    A_Time layerInT{};
    if (DS_CALL(suites.LayerSuite8()->AEGP_GetLayerInPoint(layerH, AEGP_LTimeMode_CompTime, &layerInT)) == A_Err_NONE) {
        input.layerInSec = ATimeToSeconds(layerInT);
    }

    A_long existingCount = 0;
    DS_CALL(suites.KeyframeSuite4()->AEGP_GetStreamNumKFs(streamH, &existingCount));
    for (A_long k = 0; k < existingCount; ++k) {
        CurveKey ck;
        A_Time kt{};
        if (DS_CALL(suites.KeyframeSuite4()->AEGP_GetKeyframeTime(streamH, k, AEGP_LTimeMode_CompTime, &kt)) != A_Err_NONE) {
            DsLog("Curve write: cannot read existing keyframe %d -> nothing changed", static_cast<int>(k));
            return false;
        }
        ck.timeSec = ATimeToSeconds(kt);
        AEGP_StreamValue2 kv{};
        if (DS_CALL(suites.KeyframeSuite4()->AEGP_GetNewKeyframeValue(pluginId, streamH, k, &kv)) == A_Err_NONE) {
            ck.value = kv.val.one_d;
            DS_CALL(suites.StreamSuite5()->AEGP_DisposeStreamValue(&kv));
        }
        AEGP_KeyframeInterpolationType inI = AEGP_KeyInterp_LINEAR, outI = AEGP_KeyInterp_LINEAR;
        DS_CALL(suites.KeyframeSuite4()->AEGP_GetKeyframeInterpolation(streamH, k, &inI, &outI));
        ck.inInterp  = FromAeInterp(inI);
        ck.outInterp = FromAeInterp(outI);
        AEGP_KeyframeEase inE{}, outE{};
        if (DS_CALL(suites.KeyframeSuite4()->AEGP_GetKeyframeTemporalEase(streamH, k, dimIdx, &inE, &outE)) == A_Err_NONE) {
            ck.hasEase      = true;
            ck.inSpeed      = inE.speedF;
            ck.inInfluence  = inE.influenceF;
            ck.outSpeed     = outE.speedF;
            ck.outInfluence = outE.influenceF;
        }
        AEGP_KeyframeFlags flags = AEGP_KeyframeFlag_NONE;
        if (DS_CALL(suites.KeyframeSuite4()->AEGP_GetKeyframeFlags(streamH, k, &flags)) == A_Err_NONE) {
            ck.continuous = (flags & AEGP_KeyframeFlag_TEMPORAL_CONTINUOUS) != 0;
            ck.autoBezier = (flags & AEGP_KeyframeFlag_TEMPORAL_AUTOBEZIER) != 0;
        }
        input.oldKeys.push_back(ck);
    }

    // 2) Plan (pure math; the old curve is evaluated through AE so Bezier segments are exact)
    auto evalOld = [&](double tSec) {
        const A_Time t = SecondsToATime(tSec, timeScale);
        AEGP_StreamValue2 v{};
        double out = 0.0;
        if (DS_CALL(suites.StreamSuite5()->AEGP_GetNewStreamValue(
                pluginId, streamH, AEGP_LTimeMode_CompTime, &t, TRUE, &v)) == A_Err_NONE) {
            out = v.val.one_d;
            DS_CALL(suites.StreamSuite5()->AEGP_DisposeStreamValue(&v));
        }
        return out;
    };
    const RampCurvePlan plan = PlanLocalRampCurve(input, evalOld);
    if (plan.insertKeys.empty()) {
        return false;
    }
    DsLog("Curve plan: A=%.3fs B=%.3fs shift=%+.3fs, %d old keys, %d keys to insert",
          plan.rampStartSec, plan.rampEndSec, plan.shiftSec,
          static_cast<int>(input.oldKeys.size()), static_cast<int>(plan.insertKeys.size()));

    // Writes one key (value, then interpolation, then flags and ease); false if AE refused it.
    auto writeKey = [&](const CurveKey& ck) {
        const A_Time kt = SecondsToATime(ck.timeSec, timeScale);
        AEGP_KeyframeIndex idx = 0;
        if (DS_CALL(suites.KeyframeSuite4()->AEGP_InsertKeyframe(streamH, AEGP_LTimeMode_CompTime, &kt, &idx)) != A_Err_NONE) {
            return false;
        }
        bool ok = false;
        AEGP_StreamValue2 kv{};
        if (DS_CALL(suites.KeyframeSuite4()->AEGP_GetNewKeyframeValue(pluginId, streamH, idx, &kv)) == A_Err_NONE) {
            kv.val.one_d = ck.value;
            ok = DS_CALL(suites.KeyframeSuite4()->AEGP_SetKeyframeValue(streamH, idx, &kv)) == A_Err_NONE;
            DS_CALL(suites.StreamSuite5()->AEGP_DisposeStreamValue(&kv));
        }
        DS_CALL(suites.KeyframeSuite4()->AEGP_SetKeyframeInterpolation(
            streamH, idx, ToAeInterp(ck.inInterp), ToAeInterp(ck.outInterp)));
        DS_CALL(suites.KeyframeSuite4()->AEGP_SetKeyframeFlag(
            streamH, idx, AEGP_KeyframeFlag_TEMPORAL_AUTOBEZIER, ck.autoBezier ? TRUE : FALSE));
        DS_CALL(suites.KeyframeSuite4()->AEGP_SetKeyframeFlag(
            streamH, idx, AEGP_KeyframeFlag_TEMPORAL_CONTINUOUS, ck.continuous ? TRUE : FALSE));
        if (ck.hasEase && (ck.inInterp == CurveInterp::Bezier || ck.outInterp == CurveInterp::Bezier)) {
            AEGP_KeyframeEase inE{}, outE{};
            inE.speedF      = ck.inSpeed;
            inE.influenceF  = std::clamp(ck.inInfluence, 0.01, 1.0);
            outE.speedF     = ck.outSpeed;
            outE.influenceF = std::clamp(ck.outInfluence, 0.01, 1.0);
            DS_CALL(suites.KeyframeSuite4()->AEGP_SetKeyframeTemporalEase(streamH, idx, dimIdx, &inE, &outE));
        }
        return ok;
    };

    // Replaces every key at/after fromSec with `keys`. One temporary survivor is kept if deleting
    // would empty the stream (Time Remap switches itself off at 0 keyframes) and removed afterwards.
    auto replaceKeysFrom = [&](double fromSec, const std::vector<CurveKey>& keys) {
        A_long count = 0;
        DS_CALL(suites.KeyframeSuite4()->AEGP_GetStreamNumKFs(streamH, &count));
        std::vector<A_long> toDelete; // descending order keeps indices valid while deleting
        std::vector<double> deletedTimes;
        for (A_long k = count - 1; k >= 0; --k) {
            A_Time kt{};
            if (DS_CALL(suites.KeyframeSuite4()->AEGP_GetKeyframeTime(streamH, k, AEGP_LTimeMode_CompTime, &kt)) == A_Err_NONE &&
                ATimeToSeconds(kt) >= fromSec) {
                toDelete.push_back(k);
                deletedTimes.push_back(ATimeToSeconds(kt));
            }
        }
        double survivorSec = -1.0;
        if (!toDelete.empty() && static_cast<A_long>(toDelete.size()) >= count) {
            survivorSec = deletedTimes.back(); // earliest key
            toDelete.pop_back();
        }
        for (A_long k : toDelete) {
            DS_CALL(suites.KeyframeSuite4()->AEGP_DeleteKeyframe(streamH, k));
        }
        bool ok = true;
        for (const CurveKey& ck : keys) {
            if (!writeKey(ck)) {
                ok = false;
                break;
            }
        }
        if (survivorSec >= 0.0) {
            bool replaced = false;
            for (const CurveKey& ck : keys) {
                replaced |= std::abs(ck.timeSec - survivorSec) < 5e-4;
            }
            A_long curCount = 0;
            DS_CALL(suites.KeyframeSuite4()->AEGP_GetStreamNumKFs(streamH, &curCount));
            for (A_long k = curCount - 1; !replaced && k >= 0 && curCount > 1; --k) {
                A_Time kt{};
                if (DS_CALL(suites.KeyframeSuite4()->AEGP_GetKeyframeTime(streamH, k, AEGP_LTimeMode_CompTime, &kt)) == A_Err_NONE &&
                    std::abs(ATimeToSeconds(kt) - survivorSec) < 5e-4) {
                    DS_CALL(suites.KeyframeSuite4()->AEGP_DeleteKeyframe(streamH, k));
                    break;
                }
            }
        }
        return ok;
    };

    // 3+4) Delete the keys at/after A and insert the planned ones. If AE refuses a key midway, put
    //      the original keys back instead of leaving a half-written curve.
    if (!replaceKeysFrom(plan.deleteFromSec, plan.insertKeys)) {
        std::vector<CurveKey> original;
        for (const CurveKey& ok : input.oldKeys) {
            if (ok.timeSec >= plan.deleteFromSec) {
                original.push_back(ok);
            }
        }
        const bool restored = replaceKeysFrom(plan.deleteFromSec, original);
        DsLog("Curve write failed midway -> original keyframes %s", restored ? "restored" : "could NOT be fully restored");
        return false;
    }

    if (outShiftSec) {
        *outShiftSec = plan.shiftSec;
    }
    return true;
}

} // namespace

bool LayerTimeManager::QueryActiveTargetLayer(
    SPBasicSuite* picaBasicP,
    AEGP_PluginID pluginId,
    const DragSpeedSettings& settings,
    ActiveLayerContext& outCtx,
    A_long fallbackCompItemId,
    A_long fallbackLayerId)
{
    if (!picaBasicP) {
        return false;
    }

    try {
        AEGP_SuiteHandler suites(picaBasicP);
        outCtx = ActiveLayerContext{};
        const bool haveFallback = (fallbackCompItemId != 0 && fallbackLayerId != 0);

        auto isComp = [&](AEGP_ItemH itemH) {
            AEGP_ItemType t = AEGP_ItemType_NONE;
            return itemH && DS_CALL(suites.ItemSuite8()->AEGP_GetItemType(itemH, &t)) == A_Err_NONE &&
                   t == AEGP_ItemType_COMP;
        };
        auto itemId = [&](AEGP_ItemH itemH) {
            A_long id = 0;
            DS_CALL(suites.ItemSuite8()->AEGP_GetItemID(itemH, &id));
            return id;
        };
        // Looks the remembered comp up by item ID (handles may be stale; IDs are stable)
        auto findCompById = [&](A_long wantedId) -> AEGP_ItemH {
            AEGP_ProjectH projH = nullptr;
            if (DS_CALL(suites.ProjSuite6()->AEGP_GetProjectByIndex(0, &projH)) != A_Err_NONE || !projH) {
                return nullptr;
            }
            AEGP_ItemH it = nullptr;
            DS_CALL(suites.ItemSuite9()->AEGP_GetFirstProjItem(projH, &it));
            while (it) {
                if (isComp(it) && itemId(it) == wantedId) {
                    return it;
                }
                AEGP_ItemH next = nullptr;
                if (DS_CALL(suites.ItemSuite9()->AEGP_GetNextProjItem(projH, it, &next)) != A_Err_NONE) {
                    break;
                }
                it = next;
            }
            return nullptr;
        };

        AEGP_ItemH activeItemH = nullptr;
        DS_CALL(suites.ItemSuite8()->AEGP_GetActiveItem(&activeItemH));
        const bool activeIsComp = isComp(activeItemH);
        if (!activeIsComp) {
            // Focus is not on a comp (Project panel, a dialog was just closed, ...):
            // keep driving the remembered comp
            activeItemH = haveFallback ? findCompById(fallbackCompItemId) : nullptr;
            if (!activeItemH) {
                return false;
            }
        }

        AEGP_CompH compH = nullptr;
        if (DS_CALL(suites.CompSuite10()->AEGP_GetCompFromItem(activeItemH, &compH)) != A_Err_NONE || !compH) {
            return false;
        }
        const A_long compItemId = itemId(activeItemH);

        // Find selected layer: first try AEGP_GetActiveLayer (1 layer selected), else first selected in collection
        AEGP_LayerH targetLayerH = nullptr;
        if (activeIsComp) {
            DS_CALL(suites.LayerSuite8()->AEGP_GetActiveLayer(&targetLayerH));
        }

        if (!targetLayerH && activeIsComp) {
            AEGP_Collection2H selH = nullptr;
            if (DS_CALL(suites.CompSuite10()->AEGP_GetNewCollectionFromCompSelection(pluginId, compH, &selH)) == A_Err_NONE && selH) {
                A_u_long count = 0;
                DS_CALL(suites.CollectionSuite2()->AEGP_GetCollectionNumItems(selH, &count));
                for (A_u_long i = 0; i < count; ++i) {
                    AEGP_CollectionItemV2 item{};
                    if (DS_CALL(suites.CollectionSuite2()->AEGP_GetCollectionItemByIndex(selH, i, &item)) == A_Err_NONE) {
                        if (item.type == AEGP_CollectionItemType_LAYER && item.u.layer.layerH) {
                            targetLayerH = item.u.layer.layerH;
                            break;
                        }
                    }
                }
                DS_CALL(suites.CollectionSuite2()->AEGP_DisposeCollection(selH));
            }
        }

        // Nothing selected in the remembered comp -> the remembered layer (if it still exists)
        if (!targetLayerH && haveFallback && compItemId == fallbackCompItemId) {
            AEGP_LayerH byId = nullptr;
            if (DS_CALL(suites.LayerSuite8()->AEGP_GetLayerFromLayerID(
                    compH, static_cast<AEGP_LayerIDVal>(fallbackLayerId), &byId)) == A_Err_NONE) {
                targetLayerH = byId;
            }
        }

        if (!targetLayerH) {
            return false;
        }

        AEGP_ObjectType objType = AEGP_ObjectType_NONE;
        if (DS_CALL(suites.LayerSuite8()->AEGP_GetLayerObjectType(targetLayerH, &objType)) != A_Err_NONE ||
            objType != AEGP_ObjectType_AV) {
            return false;
        }

        outCtx.compItemH  = activeItemH;
        outCtx.compItemId = compItemId;
        outCtx.compH      = compH;
        outCtx.layerH    = targetLayerH;

        AEGP_LayerIDVal layerIdVal = 0;
        if (DS_CALL(suites.LayerSuite8()->AEGP_GetLayerID(targetLayerH, &layerIdVal)) == A_Err_NONE) {
            outCtx.layerId = static_cast<A_long>(layerIdVal);
        }

        A_FpLong compFps = 30.0;
        if (DS_CALL(suites.CompSuite10()->AEGP_GetCompFramerate(compH, &compFps)) == A_Err_NONE && compFps > 1.0) {
            outCtx.compFps = compFps;
        }
        outCtx.sourceFps = outCtx.compFps;

        A_Time curCompT{}, compDurT{};
        if (DS_CALL(suites.ItemSuite8()->AEGP_GetItemCurrentTime(activeItemH, &curCompT)) == A_Err_NONE) {
            outCtx.compTimeSec = ATimeToSeconds(curCompT);
            outCtx.timeScale   = (curCompT.scale > 0) ? curCompT.scale : 30000;
        }
        if (DS_CALL(suites.ItemSuite8()->AEGP_GetItemDuration(activeItemH, &compDurT)) == A_Err_NONE) {
            outCtx.compDurSec = ATimeToSeconds(compDurT);
        }
        outCtx.workAreaDurSec = outCtx.compDurSec;
        A_Time workAreaDurT{};
        if (DS_CALL(suites.CompSuite10()->AEGP_GetCompWorkAreaDuration(compH, &workAreaDurT)) == A_Err_NONE) {
            const double wad = ATimeToSeconds(workAreaDurT);
            if (wad > 0.1) {
                outCtx.workAreaDurSec = wad;
            }
        }

        A_Time inPtT{}, layerDurT{};
        if (DS_CALL(suites.LayerSuite8()->AEGP_GetLayerInPoint(targetLayerH, AEGP_LTimeMode_CompTime, &inPtT)) == A_Err_NONE) {
            outCtx.layerInCompSec = ATimeToSeconds(inPtT);
        }
        outCtx.layerOffsetSec = outCtx.layerInCompSec;
        A_Time offsetT{};
        if (DS_CALL(suites.LayerSuite8()->AEGP_GetLayerOffset(targetLayerH, &offsetT)) == A_Err_NONE) {
            outCtx.layerOffsetSec = ATimeToSeconds(offsetT);
        }
        if (DS_CALL(suites.LayerSuite8()->AEGP_GetLayerDuration(targetLayerH, AEGP_LTimeMode_CompTime, &layerDurT)) == A_Err_NONE) {
            outCtx.layerDurSec = ATimeToSeconds(layerDurT);
        }

        outCtx.sourceDurSec = outCtx.layerDurSec;
        AEGP_ItemH srcItemH = nullptr;
        if (DS_CALL(suites.LayerSuite8()->AEGP_GetLayerSourceItem(targetLayerH, &srcItemH)) == A_Err_NONE && srcItemH) {
            A_Time srcDurT{};
            if (DS_CALL(suites.ItemSuite8()->AEGP_GetItemDuration(srcItemH, &srcDurT)) == A_Err_NONE) {
                const double sd = ATimeToSeconds(srcDurT);
                if (sd > 0.01) {
                    outCtx.sourceDurSec = sd;
                }
            }
            // Note: "frames" are always frames of THIS comp (sourceFps = compFps), also for nested
            // comps with another frame rate. The DragSpeed effect turns Source Frame N into layer
            // time N * (comp frame duration), and Time Remap works in seconds, so using the nested
            // comp's own rate here made a 24 fps precomp in a 30 fps comp play at the wrong speed.
        }

        return true;
    } catch (...) {
        return false;
    }
}

void LayerTimeManager::EvaluateShownSourceFrames(
    SPBasicSuite* picaBasicP,
    AEGP_PluginID pluginId,
    const ActiveLayerContext& ctx,
    const DragSpeedSettings& settings,
    const std::vector<double>& compTimesSec,
    std::vector<double>& outFrames)
{
    const double fps = (ctx.sourceFps > 1.0) ? ctx.sourceFps : 30.0;
    const double maxFrames = ctx.MaxSourceFrame();
    outFrames.clear();
    for (double t : compTimesSec) {
        outFrames.push_back(std::clamp((t - ctx.layerOffsetSec) * fps, 0.0, maxFrames)); // identity
    }
    if (!picaBasicP || !ctx.layerH) {
        return;
    }
    try {
        AEGP_SuiteHandler suites(picaBasicP);
        AEGP_StreamRefH streamH = nullptr;
        AEGP_EffectRefH effH = nullptr;
        double toFrames = 1.0;

        if (settings.backendMode != DS_BACKEND_AE_PIXEL_MOTION) {
            const char* names[] = {DRAGSPEED_EFFECT_MATCH_NAME};
            effH = FindOrApplyEffectOnLayer(suites, pluginId, ctx.layerH, names, 1, nullptr);
            if (effH) {
                DS_CALL(suites.StreamSuite5()->AEGP_GetNewEffectStreamByIndex(
                    pluginId, effH, DS_PARAM_SOURCE_FRAME, &streamH));
            }
        } else {
            AEGP_LayerFlags flags = 0;
            DS_CALL(suites.LayerSuite8()->AEGP_GetLayerFlags(ctx.layerH, &flags));
            if (flags & AEGP_LayerFlag_TIME_REMAPPING) {
                DS_CALL(suites.StreamSuite5()->AEGP_GetNewLayerStream(
                    pluginId, ctx.layerH, AEGP_LayerStream_TIME_REMAP, &streamH));
                toFrames = fps;
            }
        }

        if (streamH) {
            A_long numKfs = 0;
            DS_CALL(suites.KeyframeSuite4()->AEGP_GetStreamNumKFs(streamH, &numKfs));
            if (numKfs > 0) {
                for (size_t i = 0; i < compTimesSec.size(); ++i) {
                    const A_Time at = SecondsToATime(compTimesSec[i], ctx.timeScale);
                    AEGP_StreamValue2 v{};
                    if (DS_CALL(suites.StreamSuite5()->AEGP_GetNewStreamValue(
                            pluginId, streamH, AEGP_LTimeMode_CompTime, &at, FALSE /* with expressions: what AE shows */, &v)) == A_Err_NONE) {
                        outFrames[i] = std::clamp(v.val.one_d * toFrames, 0.0, maxFrames);
                        DS_CALL(suites.StreamSuite5()->AEGP_DisposeStreamValue(&v));
                    }
                }
            }
            DS_CALL(suites.StreamSuite5()->AEGP_DisposeStream(streamH));
        }
        if (effH) {
            DS_CALL(suites.EffectSuite4()->AEGP_DisposeEffect(effH));
        }
    } catch (...) {
    }
}

bool LayerTimeManager::SetCompPlayheadTime(
    SPBasicSuite* picaBasicP,
    AEGP_ItemH compItemH,
    double targetCompTimeSec,
    A_u_long timeScale)
{
    if (!picaBasicP || !compItemH) {
        return false;
    }
    try {
        AEGP_SuiteHandler suites(picaBasicP);
        const A_Time t = SecondsToATime(targetCompTimeSec, timeScale);
        return DS_CALL(suites.ItemSuite8()->AEGP_SetItemCurrentTime(compItemH, &t)) == A_Err_NONE;
    } catch (...) {
        return false;
    }
}

bool LayerTimeManager::ReadActiveCompTime(
    SPBasicSuite* picaBasicP,
    A_long compItemId,
    double& outCompTimeSec)
{
    if (!picaBasicP || compItemId == 0) {
        return false;
    }
    try {
        AEGP_SuiteHandler suites(picaBasicP);
        AEGP_ItemH itemH = nullptr;
        A_long id = 0;
        A_Time t{};
        if (DS_CALL(suites.ItemSuite8()->AEGP_GetActiveItem(&itemH)) != A_Err_NONE || !itemH ||
            DS_CALL(suites.ItemSuite8()->AEGP_GetItemID(itemH, &id)) != A_Err_NONE || id != compItemId ||
            DS_CALL(suites.ItemSuite8()->AEGP_GetItemCurrentTime(itemH, &t)) != A_Err_NONE) {
            return false;
        }
        outCompTimeSec = ATimeToSeconds(t);
        return true;
    } catch (...) {
        return false;
    }
}

bool LayerTimeManager::GetCompPlayheadTime(
    SPBasicSuite* picaBasicP,
    AEGP_ItemH compItemH,
    double& outCompTimeSec,
    A_u_long& outTimeScale)
{
    if (!picaBasicP || !compItemH) {
        return false;
    }
    try {
        AEGP_SuiteHandler suites(picaBasicP);
        A_Time t{};
        if (DS_CALL(suites.ItemSuite8()->AEGP_GetItemCurrentTime(compItemH, &t)) != A_Err_NONE) {
            return false;
        }
        outCompTimeSec = ATimeToSeconds(t);
        outTimeScale   = (t.scale > 0) ? t.scale : 30000;
        return true;
    } catch (...) {
        return false;
    }
}

bool LayerTimeManager::CommitSpeedRampToLayer(
    SPBasicSuite* picaBasicP,
    AEGP_PluginID pluginId,
    const ActiveLayerContext& ctx,
    const std::vector<SimplifiedKeyframe>& keyframes,
    double minRecordedRatio,
    const DragSpeedSettings& settings)
{
    if (!picaBasicP || !ctx.layerH || keyframes.size() < 2) {
        return false;
    }

    try {
        AEGP_SuiteHandler suites(picaBasicP);
        DS_CALL(suites.UtilitySuite6()->AEGP_StartUndoGroup("DragSpeed Speed Ramp"));

        const double maxFrames = ctx.MaxSourceFrame();

        bool committed = false;
        bool attempted = false; // a curve write was tried on some stream (success or not)
        double shiftSec = 0.0;

        // Optional external plugin bridge (Twixtor Pro / SpeedX) if requested
        if (settings.backendMode == DS_BACKEND_EXTERNAL_PLUGIN) {
            const char* extCandidates[] = {
                "RE:Vision Plug-ins Twixtor Pro",
                "RE:Vision Plug-ins Twixtor",
                "SpeedX",
                "ADBE Timewarp"
            };
            AEGP_EffectRefH extEffH = FindOrApplyEffectOnLayer(
                suites, pluginId, ctx.layerH, extCandidates, 4, nullptr);
            if (extEffH) {
                // Search for a "Frame" or "Frame Number" 1D stream inside the external plugin
                A_long numParams = 0;
                DS_CALL(suites.StreamSuite5()->AEGP_GetEffectNumParamStreams(extEffH, &numParams));
                for (A_long p = 1; p < numParams; ++p) {
                    AEGP_StreamRefH pStreamH = nullptr;
                    if (DS_CALL(suites.StreamSuite5()->AEGP_GetNewEffectStreamByIndex(pluginId, extEffH, p, &pStreamH)) == A_Err_NONE && pStreamH) {
                        AEGP_StreamType sType = AEGP_StreamType_NO_DATA;
                        DS_CALL(suites.StreamSuite5()->AEGP_GetStreamType(pStreamH, &sType));
                        if (sType == AEGP_StreamType_OneD) {
                            A_char matchName[AEGP_MAX_STREAM_MATCH_NAME_SIZE + 1] = {0};
                            DS_CALL(suites.DynamicStreamSuite4()->AEGP_GetMatchName(pStreamH, matchName));
                            if (std::strstr(matchName, "Frame") != nullptr || std::strstr(matchName, "frame") != nullptr) {
                                attempted = true;
                                committed = WriteCurveToOneDStream(
                                    suites, pluginId, ctx.layerH, pStreamH, keyframes, 1.0, ctx.sourceFps,
                                    ctx.layerOffsetSec, ctx.timeScale, maxFrames, &shiftSec);
                                if (committed && settings.autoExtendLayer) {
                                    ShiftLayerOutPoint(suites, pluginId, ctx, shiftSec, true);
                                }
                                DS_CALL(suites.StreamSuite5()->AEGP_DisposeStream(pStreamH));
                                break;
                            }
                        }
                        DS_CALL(suites.StreamSuite5()->AEGP_DisposeStream(pStreamH));
                    }
                }
                DS_CALL(suites.EffectSuite4()->AEGP_DisposeEffect(extEffH));
            }
        }

        // Built-in DragSpeed Bidirectional DIS Optical Flow Effect (default & fallback)
        if (!attempted && settings.backendMode != DS_BACKEND_AE_PIXEL_MOTION) {
            const char* builtInNames[] = {DRAGSPEED_EFFECT_MATCH_NAME};
            AEGP_EffectRefH dsEffH = FindOrApplyEffectOnLayer(
                suites, pluginId, ctx.layerH, builtInNames, 1, DRAGSPEED_EFFECT_MATCH_NAME);
            if (dsEffH) {
                AEGP_StreamRefH frmStreamH = nullptr;
                if (DS_CALL(suites.StreamSuite5()->AEGP_GetNewEffectStreamByIndex(
                        pluginId, dsEffH, DS_PARAM_SOURCE_FRAME, &frmStreamH)) == A_Err_NONE &&
                    frmStreamH) {
                    attempted = true;
                    committed = WriteCurveToOneDStream(
                        suites, pluginId, ctx.layerH, frmStreamH, keyframes, 1.0, ctx.sourceFps,
                        ctx.layerOffsetSec, ctx.timeScale, maxFrames, &shiftSec);
                    DS_CALL(suites.StreamSuite5()->AEGP_DisposeStream(frmStreamH));
                    if (committed && settings.autoExtendLayer) {
                        ShiftLayerOutPoint(suites, pluginId, ctx, shiftSec, true);
                    }
                }
                DS_CALL(suites.EffectSuite4()->AEGP_DisposeEffect(dsEffH));
            }
        }

        // Time Remap + Pixel Motion: the chosen backend, or the fallback when no effect could be
        // used at all. (A write that was attempted and failed is NOT retried on another stream:
        // that would leave two competing curves on the layer.)
        bool timeRemapOn = false;
        if (!attempted) {
            timeRemapOn = EnableTimeRemapping(suites, pluginId, ctx);
            if (!timeRemapOn) {
                DsLog("Time Remap backend: could not enable time remapping on layer %d -> nothing written",
                      static_cast<int>(ctx.layerId));
            }
        }
        if (timeRemapOn) {
            if (minRecordedRatio < 0.95) {
                DS_CALL(suites.LayerSuite8()->AEGP_SetLayerFlag(ctx.layerH, AEGP_LayerFlag_FRAME_BLENDING, TRUE));
                DS_CALL(suites.LayerSuite8()->AEGP_SetLayerFlag(ctx.layerH, AEGP_LayerFlag_ADVANCED_FRAME_BLENDING, TRUE));
                DS_CALL(suites.LayerSuite8()->AEGP_SetLayerQuality(ctx.layerH, AEGP_LayerQual_BEST));
            }

            AEGP_StreamRefH trStreamH = nullptr;
            if (DS_CALL(suites.StreamSuite5()->AEGP_GetNewLayerStream(
                    pluginId, ctx.layerH, AEGP_LayerStream_TIME_REMAP, &trStreamH)) == A_Err_NONE &&
                trStreamH) {
                const double valueScaleSec = 1.0 / ctx.sourceFps;
                committed = WriteCurveToOneDStream(
                    suites, pluginId, ctx.layerH, trStreamH, keyframes, valueScaleSec, 1.0,
                    ctx.layerOffsetSec, ctx.timeScale, maxFrames * valueScaleSec, &shiftSec);
                DS_CALL(suites.StreamSuite5()->AEGP_DisposeStream(trStreamH));
                if (committed && settings.autoExtendLayer) {
                    ShiftLayerOutPoint(suites, pluginId, ctx, shiftSec, false);
                }
            }
        }

        DS_CALL(suites.UtilitySuite6()->AEGP_EndUndoGroup());
        return committed;
    } catch (...) {
        try {
            AEGP_SuiteHandler suites(picaBasicP);
            DS_CALL(suites.UtilitySuite6()->AEGP_EndUndoGroup());
        } catch (...) {
        }
        return false;
    }
}

} // namespace dragspeed
