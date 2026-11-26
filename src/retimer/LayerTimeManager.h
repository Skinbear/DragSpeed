#pragma once

#include "AEConfig.h"
#include "entry.h"
#include "AE_GeneralPlug.h"
#include "AEGP_SuiteHandler.h"
#include "../common/DragSpeedShared.h"
#include "SpeedRampMath.h"
#include <vector>

namespace dragspeed {

struct ActiveLayerContext {
    AEGP_ItemH  compItemH      = nullptr;
    A_long      compItemId     = 0;
    AEGP_CompH  compH          = nullptr;
    AEGP_LayerH layerH         = nullptr;
    A_long      layerId        = 0;
    double      compFps        = 30.0;
    double      sourceFps      = 30.0;
    double      compTimeSec    = 0.0;
    double      compDurSec     = 10.0;
    double      workAreaDurSec = 10.0;
    double      layerInCompSec = 0.0;
    double      layerOffsetSec = 0.0; // comp time where source frame 0 sits (layer start time)
    double      layerDurSec    = 10.0;
    double      sourceDurSec   = 10.0;
    A_u_long    timeScale      = 30000;

    // Last source frame index (frames of this comp, see QueryActiveTargetLayer)
    double MaxSourceFrame() const { return sourceDurSec * sourceFps - 1.0 > 1.0 ? sourceDurSec * sourceFps - 1.0 : 1.0; }
};

class LayerTimeManager {
public:
    // Inspects the currently active composition and selected AV/footage layer.
    // When nothing is selected (e.g. a Ctrl+click toggled the selection off) or the active item
    // is not a comp (focus left the Timeline), the remembered target (fallbackCompItemId,
    // fallbackLayerId) is used instead -- unless a DIFFERENT comp is active.
    static bool QueryActiveTargetLayer(
        SPBasicSuite* picaBasicP,
        AEGP_PluginID pluginId,
        const DragSpeedSettings& settings,
        ActiveLayerContext& outCtx,
        A_long fallbackCompItemId = 0,
        A_long fallbackLayerId = 0);

    // For each comp time, the source frame the layer currently shows there (existing DragSpeed
    // Source Frame curve / Time Remap curve, or the identity 1.0x mapping when not retimed yet).
    static void EvaluateShownSourceFrames(
        SPBasicSuite* picaBasicP,
        AEGP_PluginID pluginId,
        const ActiveLayerContext& ctx,
        const DragSpeedSettings& settings,
        const std::vector<double>& compTimesSec,
        std::vector<double>& outFrames);

    // Moves the active composition's Playhead (CTI) to targetCompTimeSec
    static bool SetCompPlayheadTime(
        SPBasicSuite* picaBasicP,
        AEGP_ItemH compItemH,
        double targetCompTimeSec,
        A_u_long timeScale);

    // Cheap per-tick refresh: if the active item is still the comp with ID compItemId, reads its
    // Playhead time (3 AEGP calls; uses a fresh handle, never a cached one).
    static bool ReadActiveCompTime(
        SPBasicSuite* picaBasicP,
        A_long compItemId,
        double& outCompTimeSec);

    // Reads the active composition's Playhead (CTI) in seconds
    static bool GetCompPlayheadTime(
        SPBasicSuite* picaBasicP,
        AEGP_ItemH compItemH,
        double& outCompTimeSec,
        A_u_long& outTimeScale);

    // Commits the recorded speed-ramp curve to the layer inside a single Undo group,
    // unlocks & extends layer outPoint without Pre-comp, and configures frame interpolation.
    static bool CommitSpeedRampToLayer(
        SPBasicSuite* picaBasicP,
        AEGP_PluginID pluginId,
        const ActiveLayerContext& ctx,
        const std::vector<SimplifiedKeyframe>& keyframes,
        double minRecordedRatio,
        const DragSpeedSettings& settings);
};

} // namespace dragspeed
