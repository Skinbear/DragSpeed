// Template implementation of PlanLocalRampCurve (included from SpeedRampMath.h)
#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace dragspeed {

template <typename EvalFn>
RampCurvePlan PlanLocalRampCurve(const RampCurveInput& in, EvalFn evalOld)
{
    RampCurvePlan plan;
    if (in.ramp.size() < 2 || in.unitsPerSec <= 0.0) {
        return plan;
    }

    constexpr double kEps = 1e-4;
    const double tA   = in.ramp.front().compTimeSec;
    const double tB   = in.ramp.back().compTimeSec;
    const double vB   = in.ramp.back().sourceFrame * in.valueScale;
    const bool hasOld = !in.oldKeys.empty();

    plan.rampStartSec  = tA;
    plan.rampEndSec    = tB;
    plan.deleteFromSec = tA - kEps;

    // 1) t*: the moment the OLD curve showed the frame we now show at B. What the old curve played
    //    after t* is what must play after B -> shift = B - t*.
    //    The old curve may go backwards (an earlier reverse drag), so no monotonicity is assumed:
    //    net-forward drags take the FIRST time at/after A the old curve reaches vB; net-reverse
    //    drags take the LAST time at/before A it was at vB (the content we went back to).
    double tStar = tB;
    if (!hasOld) {
        tStar = in.layerOffsetSec + vB / in.unitsPerSec; // identity 1.0x curve
    } else {
        const double tFirst = in.oldKeys.front().timeSec;
        const double tLast  = in.oldKeys.back().timeSec;
        const double vA     = evalOld(tA);

        // Probe times from t0 towards t1: every old key in between, each key interval split into
        // 16 steps (Bezier segments may bend), so crossings inside a segment are not missed.
        auto probeGrid = [&](double t0, double t1) {
            std::vector<double> knots{t0, t1};
            for (const auto& k : in.oldKeys) {
                if (k.timeSec > std::min(t0, t1) && k.timeSec < std::max(t0, t1)) {
                    knots.push_back(k.timeSec);
                }
            }
            std::sort(knots.begin(), knots.end());
            if (t0 > t1) {
                std::reverse(knots.begin(), knots.end());
            }
            std::vector<double> grid{knots.front()};
            for (size_t i = 1; i < knots.size(); ++i) {
                for (int j = 1; j <= 16; ++j) {
                    grid.push_back(knots[i - 1] + (knots[i] - knots[i - 1]) * (j / 16.0));
                }
            }
            return grid;
        };
        // First probe time where reached(old(t)) holds, refined by bisection; NaN if never.
        auto firstCrossing = [&](const std::vector<double>& grid, auto reached) {
            double prev = grid.front();
            if (reached(evalOld(prev))) {
                return prev;
            }
            for (size_t i = 1; i < grid.size(); ++i) {
                const double t = grid[i];
                if (reached(evalOld(t))) {
                    double lo = prev, hi = t;
                    for (int it = 0; it < 40 && std::abs(hi - lo) > 1e-6; ++it) {
                        const double mid = 0.5 * (lo + hi);
                        if (reached(evalOld(mid))) hi = mid; else lo = mid;
                    }
                    return hi;
                }
                prev = t;
            }
            return std::numeric_limits<double>::quiet_NaN();
        };

        if (vB >= vA - 1e-9) {
            double t = std::numeric_limits<double>::quiet_NaN();
            if (tA < tLast) {
                t = firstCrossing(probeGrid(tA, tLast), [&](double v) { return v >= vB - 1e-9; });
            }
            // Never reached before the last key: beyond it the curve holds; treat the rest as 1.0x
            tStar = std::isnan(t) ? std::max(tA, tLast) + (vB - evalOld(std::max(tA, tLast))) / in.unitsPerSec : t;
        } else {
            double t = std::numeric_limits<double>::quiet_NaN();
            if (tA > tFirst) {
                t = firstCrossing(probeGrid(tA, tFirst), [&](double v) { return v <= vB + 1e-9; });
            }
            // Never that early in the old curve: extrapolate at 1.0x before its first key
            tStar = std::isnan(t) ? std::min(tA, tFirst) - (evalOld(std::min(tA, tFirst)) - vB) / in.unitsPerSec : t;
        }
    }
    plan.shiftSec = tB - tStar;

    // 2) Pre-A anchor on a fresh (identity) stream so the section before A stays exactly 1.0x.
    if (!hasOld && tA > in.layerInSec + kEps) {
        CurveKey anchor;
        anchor.timeSec   = in.layerInSec;
        anchor.value     = (in.layerInSec - in.layerOffsetSec) * in.unitsPerSec;
        anchor.inInterp  = CurveInterp::Linear;
        anchor.outInterp = CurveInterp::Linear;
        plan.insertKeys.push_back(anchor);
    }

    // 3) The recorded ramp: Bezier inside, LINEAR at the outer edges so the ramp's ease
    //    cannot bend the 1.0x segments before A / after B.
    const size_t n = in.ramp.size();
    for (size_t i = 0; i < n; ++i) {
        const auto& r = in.ramp[i];
        CurveKey k;
        k.timeSec      = r.compTimeSec;
        k.value        = r.sourceFrame * in.valueScale;
        k.inInterp     = (i == 0) ? CurveInterp::Linear : CurveInterp::Bezier;
        k.outInterp    = (i + 1 == n) ? CurveInterp::Linear : CurveInterp::Bezier;
        k.hasEase      = true;
        k.inSpeed      = r.inSpeedFps * in.valueScale;
        k.outSpeed     = r.outSpeedFps * in.valueScale;
        k.inInfluence  = std::clamp(r.influence, 0.05, 0.95);
        k.outInfluence = std::clamp(r.influence, 0.05, 0.95);
        k.continuous   = (i > 0 && i + 1 < n);
        plan.insertKeys.push_back(k);
    }

    // 4) After B: move the old curve's later keys by `shift` (keeping their shape),
    //    or, if there are none, continue at 1.0x to the last source frame.
    bool hasDownstream = false;
    if (hasOld) {
        for (const auto& ok : in.oldKeys) {
            if (ok.timeSec > tStar + kEps) {
                CurveKey moved = ok;
                moved.timeSec += plan.shiftSec;
                if (moved.timeSec <= tB + kEps) {
                    continue; // would collide with the ramp (numerical edge case)
                }
                plan.insertKeys.push_back(moved);
                hasDownstream = true;
            }
        }
    }
    if (!hasDownstream && in.endValue > vB + 1e-6) {
        CurveKey tail;
        tail.timeSec   = tB + (in.endValue - vB) / in.unitsPerSec;
        tail.value     = in.endValue;
        tail.inInterp  = CurveInterp::Linear;
        tail.outInterp = CurveInterp::Linear;
        plan.insertKeys.push_back(tail);
    }

    return plan;
}

} // namespace dragspeed
