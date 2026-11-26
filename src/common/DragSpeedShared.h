#pragma once


// Match names & UI strings
#define DRAGSPEED_EFFECT_NAME        "DragSpeed 拖动变速" // UTF-8 (PF_OutFlag2_STRINGS_ARE_UTF8), for messages
// Name given to AE at registration: AE reads it in the ANSI code page, so GBK bytes of
// "DragSpeed 拖动变速" (must match the PiPL name written by scripts/generate_pipl_rc.py).
#define DRAGSPEED_EFFECT_NAME_REG    "DragSpeed \xCD\xCF\xB6\xAF\xB1\xE4\xCB\xD9"
#define DRAGSPEED_EFFECT_MATCH_NAME  "ADBE DragSpeed Retimer"
#define DRAGSPEED_EFFECT_CATEGORY    "DragSpeed"
#define DRAGSPEED_AUTHOR             "MoonBear"
#define DRAGSPEED_AUTHOR_W           L"MoonBear"

#define DRAGSPEED_MAJOR_VERSION      1
#define DRAGSPEED_MINOR_VERSION      0
#define DRAGSPEED_BUG_VERSION        0
#define DRAGSPEED_STAGE_VERSION      PF_Stage_RELEASE
#define DRAGSPEED_BUILD_VERSION      1

// Effect parameter indices (must match ParamsSetup order)
enum DragSpeedParamIndex {
    DS_INPUT = 0,
    DS_PARAM_ENABLE,
    DS_PARAM_SOURCE_FRAME,
    DS_PARAM_INTERP_MODE,
    DS_PARAM_FLOW_QUALITY,
    DS_PARAM_MOTION_BLUR,
    DS_NUM_PARAMS
};

// Disk IDs for effect parameters
enum DragSpeedDiskID {
    DS_DISK_ID_ENABLE = 1,
    DS_DISK_ID_SOURCE_FRAME = 2,
    DS_DISK_ID_INTERP_MODE = 3,
    DS_DISK_ID_FLOW_QUALITY = 4,
    DS_DISK_ID_MOTION_BLUR = 5
};

// Interpolation mode popup values (1-based in AE PF_Param_POPUP)
enum DragSpeedInterpMode {
    DS_INTERP_OPTICAL_FLOW = 1, // AI RIFE v4.6 (GPU), falls back to DIS (CPU) if unavailable
    DS_INTERP_FRAME_BLEND  = 2,
    DS_INTERP_NEAREST      = 3,
    DS_INTERP_DIS_CPU      = 4  // Classic bidirectional DIS optical flow (CPU)
};

// Optical flow quality popup values (1-based)
enum DragSpeedFlowQuality {
    DS_FLOW_QUALITY_HIGH     = 1,
    DS_FLOW_QUALITY_BALANCED = 2,
    DS_FLOW_QUALITY_FAST     = 3
};

// Trigger mode for Timeline Playhead middle-part drag
enum DragSpeedTriggerMode {
    DS_TRIGGER_DIRECT_STEM = 0, // Drag Playhead middle vertical line directly
    DS_TRIGGER_CTRL_STEM   = 1  // Hold Ctrl + drag the Playhead stem or its head
                                // (not Alt: AE's own Alt+drag of the Playhead scrubs without updating the viewer)
};

// Retiming & frame interpolation backend target
enum DragSpeedBackendMode {
    DS_BACKEND_BUILTIN_OPTICAL_FLOW = 0, // Auto-apply the DragSpeed effect (AI RIFE / DIS frame interpolation)
    DS_BACKEND_AE_PIXEL_MOTION      = 1, // Drive AE Time Remap + Native Pixel Motion
    DS_BACKEND_EXTERNAL_PLUGIN      = 2  // Drive Twixtor Pro / SpeedX if present (fallback to Built-in)
};

// Hook settings (settings dialog, %APPDATA%\DragSpeed\settings.ini). Only DragSpeedHook.aex uses them.
struct DragSpeedSettings {
    int    triggerMode     = DS_TRIGGER_DIRECT_STEM;
    int    backendMode     = DS_BACKEND_BUILTIN_OPTICAL_FLOW;
    bool   autoExtendLayer = true;  // Unlock & extend layer outPoint without Pre-comp
    bool   enabled         = true;  // Global enable toggle
    double dragSmoothingMs = 60.0;  // Hand-tremor smoothing of the recorded drag (Gaussian sigma, 0 = off)
    bool   disableGpu      = false; // no GPU (RIFE) interpolation; read by DragSpeed.aex from settings.ini
};

constexpr double kRdpToleranceFrames = 0.35; // keyframe simplification tolerance (frames)
constexpr int    kStemHitRadiusPx    = 6;    // hit-test half-width around the Playhead stem (at 100% DPI)
