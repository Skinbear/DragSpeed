#pragma once

#include "AEConfig.h"
#include "AE_Effect.h"
#include "../common/DragSpeedShared.h"
#include <cstdint>
#include <vector>

namespace dragspeed {

// Planar float RGBA image in [0.0, 1.0] (or HDR >1.0 for 32bpc float) + Luminance channel
struct PlanarFrame {
    int width  = 0;
    int height = 0;
    std::vector<float> r;
    std::vector<float> g;
    std::vector<float> b;
    std::vector<float> a;
    std::vector<float> luma;

    void Allocate(int w, int h);
    bool Empty() const { return width <= 0 || height <= 0 || luma.empty(); }
};

class OpticalFlowEngine {
public:
    // Converts PF_EffectWorld (8bpc, 16bpc, or 32bpc float) to normalized PlanarFrame
    static void ImportEffectWorld(
        const PF_EffectWorld& world,
        int bitDepth, // 8, 16, or 32
        PlanarFrame& outFrame);

    // Writes PlanarFrame back to PF_EffectWorld (8bpc, 16bpc, or 32bpc float)
    static void ExportEffectWorld(
        const PlanarFrame& frame,
        int bitDepth,
        PF_EffectWorld& outWorld);

    // RIFE path without the float planes: world -> interleaved 8-bit BGR (w*h*3 bytes), with the
    // same normalisation and rounding as ImportEffectWorld followed by the old float->byte step.
    static void WorldToBgr8(const PF_EffectWorld& world, int bitDepth, uint8_t* bgr);

    // Writes an interleaved 8-bit BGR result into outWorld, alpha = lerp(alpha0, alpha1, t) read
    // from the two source worlds; bit-identical to building a PlanarFrame and ExportEffectWorld.
    static void ExportBgr8WithAlpha(const uint8_t* bgr, int width, int height,
                                    const PF_EffectWorld& alpha0, const PF_EffectWorld& alpha1, float t,
                                    int bitDepth, PF_EffectWorld& outWorld);

    // Fast linear cross-blend used during live 60fps Playhead dragging
    static void BlendFramesLinear(
        const PlanarFrame& f0,
        const PlanarFrame& f1,
        float alpha,
        PlanarFrame& outFrame);

    // Bidirectional Dense Inverse Search (DIS) Optical Flow + Forward-Backward Occlusion Masking
    static void InterpolateOpticalFlow(
        const PlanarFrame& f0,
        const PlanarFrame& f1,
        float alpha, // Fractional timestep in (0, 1)
        int qualityMode, // DS_FLOW_QUALITY_HIGH / BALANCED / FAST
        PlanarFrame& outFrame);

    // Fast-forward motion blur: weighted average of frames (weights are renormalised over the
    // frames that have the same size as subFrames[0]).
    static void AccumulateMotionBlur(
        const std::vector<PlanarFrame>& subFrames,
        const std::vector<float>& weights,
        PlanarFrame& outFrame);
};

} // namespace dragspeed
