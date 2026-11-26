// Offline unit test for PlanLocalRampCurve (A->B-only speed ramp).
// Build: clang++ -std=c++17 -O2 -I src scripts/test_curve.cpp src/retimer/SpeedRampMath.cpp -o build/test_curve.exe
#include "retimer/SpeedRampMath.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace dragspeed;

static int g_fail = 0;
#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            ++g_fail;                                     \
            std::printf("  FAIL line %d: ", __LINE__);    \
            std::printf(__VA_ARGS__);                     \
            std::printf("\n");                            \
        }                                                 \
    } while (0)

// Piecewise-linear evaluation of a key list (exact for the Linear segments we check).
static double EvalLinear(const std::vector<CurveKey>& keys, double t)
{
    if (keys.empty()) return 0.0;
    if (t <= keys.front().timeSec) return keys.front().value;
    for (size_t i = 0; i + 1 < keys.size(); ++i) {
        if (t <= keys[i + 1].timeSec) {
            const double u = (t - keys[i].timeSec) / (keys[i + 1].timeSec - keys[i].timeSec);
            return keys[i].value + u * (keys[i + 1].value - keys[i].value);
        }
    }
    return keys.back().value;
}

static std::vector<CurveKey> Apply(const std::vector<CurveKey>& old, const RampCurvePlan& p)
{
    std::vector<CurveKey> out;
    for (const auto& k : old) if (k.timeSec < p.deleteFromSec) out.push_back(k);
    for (const auto& k : p.insertKeys) out.push_back(k);
    return out;
}

static void Dump(const char* title, const std::vector<CurveKey>& keys)
{
    std::printf("%s\n", title);
    for (size_t i = 0; i < keys.size(); ++i) {
        const char* in  = keys[i].inInterp == CurveInterp::Linear ? "LIN" : "BEZ";
        const char* out = keys[i].outInterp == CurveInterp::Linear ? "LIN" : "BEZ";
        double slope = (i + 1 < keys.size())
            ? (keys[i + 1].value - keys[i].value) / (keys[i + 1].timeSec - keys[i].timeSec) / 30.0 : 0.0;
        std::printf("  t=%7.3fs  frame=%8.2f  in=%s out=%s   next-segment speed=%.3fx\n",
                    keys[i].timeSec, keys[i].value, in, out, slope);
    }
}

static SimplifiedKeyframe Kf(double t, double f, double speed)
{
    SimplifiedKeyframe k;
    k.compTimeSec = t; k.sourceFrame = f; k.inSpeedFps = speed; k.outSpeedFps = speed;
    return k;
}

int main()
{
    const double fps = 30.0, endFrame = 2999.0; // Ceshi.mp4: 100 s @ 30 fps

    // --- Case 1: fresh layer, 0.5x slow-mo from A=2s (frame 60) to B=4s (frame 90)
    RampCurveInput in1;
    in1.ramp = {Kf(2.0, 60.0, 15.0), Kf(3.0, 75.0, 15.0), Kf(4.0, 90.0, 15.0)};
    in1.valueScale = 1.0; in1.unitsPerSec = fps; in1.layerOffsetSec = 0.0; in1.layerInSec = 0.0;
    in1.endValue = endFrame;
    const RampCurvePlan p1 = PlanLocalRampCurve(in1, [](double) { return 0.0; });
    const auto c1 = Apply({}, p1);
    Dump("Case 1: fresh layer, 0.5x slow-mo A=2s..B=4s", c1);
    CHECK(std::abs(p1.shiftSec - 1.0) < 1e-6, "shift=%f expected 1.0", p1.shiftSec);
    CHECK(std::abs(EvalLinear(c1, 1.0) - 30.0) < 1e-6, "before A not 1x: f(1s)=%f", EvalLinear(c1, 1.0));
    CHECK(std::abs(EvalLinear(c1, 50.0) - (90.0 + 46.0 * fps)) < 1e-6, "after B not 1x: f(50s)=%f", EvalLinear(c1, 50.0));
    CHECK(c1.front().outInterp == CurveInterp::Linear && c1[1].inInterp == CurveInterp::Linear, "pre-A segment not linear");
    CHECK(c1[c1.size() - 2].outInterp == CurveInterp::Linear && c1.back().inInterp == CurveInterp::Linear, "post-B segment not linear");
    CHECK(std::abs(c1.back().timeSec - (4.0 + (endFrame - 90.0) / fps)) < 1e-6, "tail time %f", c1.back().timeSec);

    // --- Case 2: second drag later on the same layer: 2x fast from A=10s to B=11s
    const double vA2 = EvalLinear(c1, 10.0); // frame shown at A (what the plugin reads from the stream)
    RampCurveInput in2 = in1;
    in2.ramp = {Kf(10.0, vA2, 60.0), Kf(11.0, vA2 + 60.0, 60.0)};
    in2.oldKeys = c1;
    const RampCurvePlan p2 = PlanLocalRampCurve(in2, [&](double t) { return EvalLinear(c1, t); });
    const auto c2 = Apply(c1, p2);
    Dump("Case 2: + 2x fast-forward A=10s..B=11s", c2);
    CHECK(std::abs(p2.shiftSec + 1.0) < 1e-6, "shift=%f expected -1.0", p2.shiftSec);
    for (double t : {0.5, 1.0, 2.5, 3.5, 5.0, 9.0}) {
        CHECK(std::abs(EvalLinear(c2, t) - EvalLinear(c1, t)) < 1e-6, "before A2 changed at t=%f", t);
    }
    CHECK(std::abs((EvalLinear(c2, 60.0) - EvalLinear(c2, 50.0)) / 10.0 - fps) < 1e-6, "after B2 not 1x");
    CHECK(std::abs(EvalLinear(c2, 11.0) - (vA2 + 60.0)) < 1e-6, "B2 frame wrong");

    // --- Case 3: Time Remap stream (seconds), trimmed layer (in-point 1s, source starts at 0s)
    RampCurveInput in3;
    in3.ramp = {Kf(5.0, 150.0, 7.5), Kf(7.0, 165.0, 7.5)}; // 0.25x
    in3.valueScale = 1.0 / fps; in3.unitsPerSec = 1.0; in3.layerOffsetSec = 0.0; in3.layerInSec = 1.0;
    in3.endValue = 100.0;
    const RampCurvePlan p3 = PlanLocalRampCurve(in3, [](double) { return 0.0; });
    const auto c3 = Apply({}, p3);
    CHECK(std::abs(c3.front().timeSec - 1.0) < 1e-9 && std::abs(c3.front().value - 1.0) < 1e-9, "TR anchor wrong");
    CHECK(std::abs(p3.shiftSec - 1.5) < 1e-6, "TR shift=%f expected 1.5", p3.shiftSec);
    CHECK(std::abs(c3.back().timeSec - (7.0 + (100.0 - 5.5))) < 1e-6, "TR tail time %f", c3.back().timeSec);

    // Production pipeline: SmoothDragSamples (trims idle, collapses pauses; no low-pass here so the
    // expected values stay exact) -> frames at the smoothed times -> BuildReplayKeyframes.
    auto replay = [&](const std::vector<DragSample>& raw) {
        DragSmoothOptions so;
        so.smoothSigmaSec = 0.0;
        const std::vector<DragSample> sm = SmoothDragSamples(raw, so);
        std::vector<double> frames;
        for (const auto& smp : sm) frames.push_back(smp.compTimeSec * fps);
        return BuildReplayKeyframes(sm, frames, 2.0, endFrame, 0.35);
    };

    // --- Replay R1: hold 0.5s, then 0.5x (comp 2->3 over 2s), then 2x (3->4 over 0.5s), hold 0.5s
    {
        std::vector<DragSample> s;
        std::vector<double> f;
        auto add = [&](double w, double c) { s.push_back({w, c}); f.push_back(c * fps); };
        for (double w = 0.0; w < 0.5; w += 1.0 / 60) add(w, 2.0);
        for (double w = 0.5; w < 2.5; w += 1.0 / 60) add(w, 2.0 + (w - 0.5) * 0.5);
        for (double w = 2.5; w < 3.0; w += 1.0 / 60) add(w, 3.0 + (w - 2.5) * 2.0);
        for (double w = 3.0; w <= 3.5; w += 1.0 / 60) add(w, 4.0);
        const auto keys = replay(s);
        std::printf("Replay R1 (idle, 0.5x, 2x, idle): %d keys\n", static_cast<int>(keys.size()));
        for (const auto& k : keys) std::printf("  t=%7.3fs frame=%7.2f speed=%.3fx\n", k.compTimeSec, k.sourceFrame, k.outSpeedFps / fps);
        CHECK(!keys.empty() && std::abs(keys.front().compTimeSec - 2.0) < 0.02 && std::abs(keys.front().sourceFrame - 60.0) < 0.5,
              "R1 start wrong");
        CHECK(!keys.empty() && std::abs(keys.back().compTimeSec - 4.5) < 0.04 && std::abs(keys.back().sourceFrame - 120.0) < 0.5,
              "R1 end wrong: t=%f f=%f (expect 4.5s / 120: idle trimmed, 2.5s of drag)",
              keys.empty() ? 0 : keys.back().compTimeSec, keys.empty() ? 0 : keys.back().sourceFrame);
        // A key near the speed change (replay t=4.0s -> frame 90)
        bool hasKnee = false;
        for (const auto& k : keys) hasKnee |= (std::abs(k.compTimeSec - 4.0) < 0.05 && std::abs(k.sourceFrame - 90.0) < 1.5);
        CHECK(hasKnee, "R1 missing knee key at 4.0s/frame 90");

        RampCurveInput ri = in1;
        ri.ramp = keys;
        const RampCurvePlan rp = PlanLocalRampCurve(ri, [](double) { return 0.0; });
        CHECK(std::abs(rp.shiftSec - 0.5) < 0.04, "R1 shift=%f expected 0.5", rp.shiftSec);
    }

    // --- Replay R2: forward 2->3 over 1s, then back to 2.5 over 0.5s (reverse playback)
    {
        std::vector<DragSample> s;
        std::vector<double> f;
        auto add = [&](double w, double c) { s.push_back({w, c}); f.push_back(c * fps); };
        for (double w = 0.0; w < 1.0; w += 1.0 / 60) add(w, 2.0 + w);
        for (double w = 1.0; w <= 1.5 + 1e-9; w += 1.0 / 60) add(w, 3.0 - (w - 1.0));
        const auto keys = replay(s);
        std::printf("Replay R2 (forward then reverse): %d keys\n", static_cast<int>(keys.size()));
        for (const auto& k : keys) std::printf("  t=%7.3fs frame=%7.2f speed=%+.3fx\n", k.compTimeSec, k.sourceFrame, k.outSpeedFps / fps);
        double peak = 0.0;
        for (const auto& k : keys) peak = std::max(peak, k.sourceFrame);
        CHECK(std::abs(peak - 90.0) < 1.5, "R2 peak frame %f expected ~90", peak);
        CHECK(!keys.empty() && std::abs(keys.back().sourceFrame - 75.0) < 1.0 && std::abs(keys.back().compTimeSec - 3.5) < 0.03,
              "R2 end wrong");
    }

    // --- Replay R3: 1x for 1s (comp 2->3), mouse stops for 1s (no events), then 1x for 1s (3->4)
    {
        std::vector<DragSample> s;
        std::vector<double> f;
        auto add = [&](double w, double c) { s.push_back({w, c}); f.push_back(c * fps); };
        for (double w = 0.0; w <= 1.0 + 1e-9; w += 1.0 / 60) add(w, 2.0 + w);
        for (double w = 2.0; w <= 3.0 + 1e-9; w += 1.0 / 60) add(w, 3.0 + (w - 2.0)); // first event after the pause
        const auto keys = replay(s);
        std::printf("Replay R3 (1x, 1s pause, 1x): %d keys, end t=%.3fs frame=%.2f\n", static_cast<int>(keys.size()),
                    keys.empty() ? 0 : keys.back().compTimeSec, keys.empty() ? 0 : keys.back().sourceFrame);
        CHECK(!keys.empty() && std::abs(keys.back().compTimeSec - 4.0) < 0.05,
              "R3 pause not removed: replay ends at %f (expect ~4.0, 4.98 if the pause froze)", keys.empty() ? 0 : keys.back().compTimeSec);
        CHECK(!keys.empty() && std::abs(keys.back().sourceFrame - 120.0) < 0.5, "R3 end frame wrong");
        bool flat = false;
        for (size_t i = 0; i + 1 < keys.size(); ++i) {
            flat |= (keys[i + 1].compTimeSec - keys[i].compTimeSec > 0.2 && std::abs(keys[i + 1].sourceFrame - keys[i].sourceFrame) < 1.0);
        }
        CHECK(!flat, "R3 has a frozen (flat) segment");
    }

    // --- Replay R4: very slow continuous drag: one small move every 0.1s (0.1x) -> stays slow-mo
    {
        std::vector<DragSample> s;
        std::vector<double> f;
        auto add = [&](double w, double c) { s.push_back({w, c}); f.push_back(c * fps); };
        for (double w = 0.0; w <= 5.0 + 1e-9; w += 0.1) add(w, 2.0 + w * 0.1);
        const auto keys = replay(s);
        CHECK(!keys.empty() && std::abs(keys.back().compTimeSec - 7.0) < 0.05,
              "R4 slow drag wrongly compressed: ends at %f (expect 7.0)", keys.empty() ? 0 : keys.back().compTimeSec);
        std::printf("Replay R4 (slow 0.1x drag): end t=%.3fs frame=%.2f\n",
                    keys.empty() ? 0 : keys.back().compTimeSec, keys.empty() ? 0 : keys.back().sourceFrame);
    }

    // ---- Splicing when the drag or the old curve goes backwards ----
    auto kf = [](double t, double f, double s) {
        SimplifiedKeyframe k;
        k.compTimeSec = t;
        k.sourceFrame = f;
        k.inSpeedFps = k.outSpeedFps = s;
        return k;
    };
    // S1: Time Remap identity (0,0)-(10,10); reverse drag A=5s (shows 5s) -> B=6s shows 4s.
    //     After B the footage must continue at 1.0x from 4s: shift = B - t* = 6 - 4 = 2.
    {
        RampCurveInput in;
        in.valueScale = 1.0 / fps;
        in.unitsPerSec = 1.0;
        in.endValue = 10.0 - 1.0 / fps;
        in.oldKeys.resize(2);
        in.oldKeys[1].timeSec = 10.0;
        in.oldKeys[1].value = 10.0;
        in.ramp = {kf(5.0, 150.0, 0.0), kf(6.0, 120.0, -30.0)};
        const auto old = in.oldKeys;
        const RampCurvePlan p = PlanLocalRampCurve(in, [&](double t) { return EvalLinear(old, t); });
        CHECK(std::abs(p.shiftSec - 2.0) < 1e-4, "S1 reverse-drag shift=%f expected 2.0", p.shiftSec);
        std::printf("Splice S1 (reverse drag on Time Remap): shift %.3f\n", p.shiftSec);
    }
    // S2: old curve already contains a reverse section (0..2s forward, 2..3s back to 1s, then 1x).
    //     New drag A=0.5 -> B=1.0 ending on 1.5s: the FIRST crossing after A (t*=1.5) must be used,
    //     so the earlier reverse section is kept (shifted), not skipped.
    {
        RampCurveInput in;
        in.valueScale = 1.0 / fps;
        in.unitsPerSec = 1.0;
        in.endValue = 17.9;
        const double ts[4] = {0, 2, 3, 20}, vs[4] = {0, 2, 1, 18};
        in.oldKeys.resize(4);
        for (int i = 0; i < 4; ++i) {
            in.oldKeys[i].timeSec = ts[i];
            in.oldKeys[i].value = vs[i];
        }
        in.ramp = {kf(0.5, 15.0, 30.0), kf(1.0, 45.0, 30.0)};
        const auto old = in.oldKeys;
        const RampCurvePlan p = PlanLocalRampCurve(in, [&](double t) { return EvalLinear(old, t); });
        CHECK(std::abs((1.0 - p.shiftSec) - 1.5) < 1e-4, "S2 t*=%f expected 1.5", 1.0 - p.shiftSec);
        bool hasReverseKey = false;
        for (const auto& k : p.insertKeys) {
            hasReverseKey |= std::abs(k.timeSec - 2.5) < 1e-4 && std::abs(k.value - 1.0) < 1e-9;
        }
        CHECK(hasReverseKey, "S2 earlier reverse section was dropped");
        std::printf("Splice S2 (old curve with a reverse section): t* %.3f\n", 1.0 - p.shiftSec);
    }

    std::printf(g_fail ? "\n%d CHECK(S) FAILED\n" : "\nALL CHECKS PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
