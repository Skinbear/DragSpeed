#pragma once

#include <vector>

namespace dragspeed {

struct SimplifiedKeyframe {
    double compTimeSec  = 0.0;
    double sourceFrame  = 0.0;
    double inSpeedFps   = 30.0; // Incoming derivative d(SourceFrame)/d(CompSec)
    double outSpeedFps  = 30.0; // Outgoing derivative d(SourceFrame)/d(CompSec)
    double influence    = 1.0 / 3.0;  // 1/3 handles = cubic Hermite (AEGP_KeyframeEase::influenceF is 0.01..1)
};

// ---------------------------------------------------------------------------
// "What you scrub is what you get" replay recording
//
// While dragging, the Playhead shows the frame under the mouse (normal AE scrubbing). We record
// (wall-clock seconds since the drag started, comp time under the Playhead). On release, every
// comp time is mapped to the frame that was on screen, and the result replays those frames at
// the exact pace of the drag, starting at A: comp time A + wall -> frame shown at that wall time.
// Dragging fast = fast, slow = slow, dragging back = reverse. Pauses and the idle time before the
// first / after the last move are removed by SmoothDragSamples (below) before the replay is built.
// ---------------------------------------------------------------------------
struct DragSample {
    double wallSec     = 0.0; // seconds since mouse-down
    double compTimeSec = 0.0; // comp time under the Playhead (the frame being previewed)
};

// ---------------------------------------------------------------------------
// Hand-tremor / pixel-quantization smoothing of a recorded drag (applied before frames are
// evaluated). Mouse X is integer pixels and, at typical timeline zoom, 1 px is several frames, so
// the raw recording is a staircase ("jump, stop, jump, stop"); a shaky hand adds tiny reversals.
//   1. trim leading/trailing idle
//   2. tremor deadband: direction reversals smaller than tremorDeadband are ignored
//   3. collapse mid-drag pauses. Measured on the deadbanded signal (so a shaking but resting hand
//      is still a pause) and relative to the pace on BOTH sides: a stretch counts as a pause only
//      when it is much longer than the steps before AND after it. A slow but steady drag
//      (every step long) therefore keeps its real duration and stays slow-mo; the wait between
//      mouse-down and the first move is always removed.
//   4. de-quantize: a pixel step means the real hand position crossed the pixel boundary at that
//      instant, so knots are placed at step midpoints and joined linearly (staircase -> ramp)
//   5. resample on a uniform grid and apply a zero-phase Gaussian low-pass (endpoints preserved
//      exactly via point reflection; monotone stretches stay monotone, no new reversals)
// Output samples are on a uniform wall-time grid starting at 0 (the moment movement starts).
// ---------------------------------------------------------------------------
struct DragSmoothOptions {
    double pixelQuantum      = 0.0;   // comp seconds per screen pixel (0 = values not quantized)
    double tremorDeadband    = 0.0;   // comp seconds; reversals up to this size are ignored
    bool   collapsePauses    = true;  // remove mid-drag pauses from the replay
    double pauseGapSec       = 0.25;  // minimum still time that can count as a pause
    double pauseRatio        = 3.0;   // ... and it must be this many times the surrounding step time
    double pauseMaxDeltaComp = 0.0;   // comp seconds moved across the gap; <= 0 = no limit
                                      // (use a limit only for sparse samples, where a long gap may
                                      //  hide real movement)
    double smoothSigmaSec    = 0.06;  // Gaussian sigma in wall seconds (0 = no low-pass)
    double resampleHz        = 120.0;
};

struct DragSmoothStats {
    double movingSec    = 0.0; // first move -> last move, real wall time
    double pausedSec    = 0.0; // time removed by pause collapsing (incl. the wait before moving)
    int    pauses       = 0;   // collapsed mid-drag pauses
    double replaySec    = 0.0; // duration of the output
};

std::vector<DragSample> SmoothDragSamples(const std::vector<DragSample>& samples,
                                          const DragSmoothOptions& options,
                                          DragSmoothStats* stats = nullptr);

// samples: output of SmoothDragSamples. framesAtSamples[i] = source frame shown at samples[i].
// Returns Bezier keyframes (comp time = startCompSec + wall time, value = source frame), simplified
// to within rdpToleranceFrames, with shape-preserving (PCHIP) tangents.
std::vector<SimplifiedKeyframe> BuildReplayKeyframes(
    const std::vector<DragSample>& samples,
    const std::vector<double>& framesAtSamples,
    double startCompSec,
    double maxSourceFrames,
    double rdpToleranceFrames);

// ---------------------------------------------------------------------------
// Local speed-ramp curve planning (pure math, no AE dependency -> unit-testable)
//
// Goal: only the A->B section (drag start -> drag end) changes speed.
//   * before A : the existing curve is untouched (identity 1.0x on a fresh layer)
//   * A -> B   : the recorded ramp
//   * after B  : footage continues at the existing speed from the frame shown at B;
//                later keyframes keep their shape and move in time by `shiftSec`.
// ---------------------------------------------------------------------------
enum class CurveInterp { Linear, Bezier, Hold };

struct CurveKey {
    double      timeSec    = 0.0;   // comp time
    double      value      = 0.0;   // stream units (frames, or seconds for Time Remap)
    CurveInterp inInterp   = CurveInterp::Linear;
    CurveInterp outInterp  = CurveInterp::Linear;
    bool        hasEase    = false; // apply the ease fields below (Bezier keys)
    double      inSpeed    = 0.0;   // stream units per comp second
    double      inInfluence  = 0.3333;
    double      outSpeed   = 0.0;
    double      outInfluence = 0.3333;
    bool        continuous = false; // AEGP_KeyframeFlag_TEMPORAL_CONTINUOUS
    bool        autoBezier = false; // AEGP_KeyframeFlag_TEMPORAL_AUTOBEZIER
};

struct RampCurvePlan {
    double deleteFromSec = 0.0;        // delete every existing key with time >= this
    std::vector<CurveKey> insertKeys;  // keys to (re)insert, ascending time
    double shiftSec = 0.0;             // how far content after B moved (+ = later)
    double rampStartSec = 0.0;
    double rampEndSec = 0.0;
};

struct RampCurveInput {
    std::vector<SimplifiedKeyframe> ramp; // recorded A->B keys, values in source frames
    double valueScale    = 1.0;  // frames -> stream units (1 for Source Frame, 1/fps for Time Remap)
    double unitsPerSec   = 30.0; // stream units per comp second at 1.0x (= sourceFps * valueScale)
    double layerOffsetSec = 0.0; // comp time of source frame 0 (identity curve when no keys)
    double layerInSec    = 0.0;  // layer in-point (comp time)
    double endValue      = 0.0;  // stream value of the last source frame
    std::vector<CurveKey> oldKeys; // existing keys, ascending time (empty -> identity curve)
};

// evalOld(t): value of the existing curve at comp time t (only called when oldKeys is non-empty).
template <typename EvalFn>
RampCurvePlan PlanLocalRampCurve(const RampCurveInput& in, EvalFn evalOld);

} // namespace dragspeed

#include "SpeedRampMath.inl"
