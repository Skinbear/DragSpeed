#pragma once
// RIFE v4.x AI frame interpolation (ncnn + Vulkan GPU), wrapping nihui/rife-ncnn-vulkan.
//
// RIFE predicts the intermediate flow + occlusion mask for an arbitrary timestep directly,
// avoiding the motion-boundary "jelly" artifacts of classic flow-reversal interpolation.
// Models are loaded lazily from <dir of DragSpeed.aex>\DragSpeedModels\rife-v4.6.

#include <cstdint>

namespace dragspeed {

class RifeEngine {
public:
    // Returns true when a Vulkan GPU and the RIFE model are available (initializes on first call).
    static bool IsAvailable();

    // Interpolates between two interleaved 8-bit BGR frames (rife-ncnn-vulkan uses BGR on Windows) (w*h*3 bytes each) at timestep t in (0,1).
    // Writes w*h*3 bytes to outBgr. Thread-safe (calls are serialized on the GPU).
    static bool Interpolate(
        const uint8_t* bgr0,
        const uint8_t* bgr1,
        int width,
        int height,
        float t,
        uint8_t* outBgr);

    // Releases the GPU instance (call from PF_Cmd_GLOBAL_SETDOWN).
    static void Shutdown();
};

} // namespace dragspeed
