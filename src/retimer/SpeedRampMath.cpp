#include "SpeedRampMath.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace dragspeed {

namespace {

struct TimeFrame {
    double t = 0.0; // comp seconds
    double f = 0.0; // source frame
};

// Ramer-Douglas-Peucker on the frame axis: the error of a point is how many FRAMES the straight
// chord misses it by (vertical distance), so the tolerance means the same at any speed.
// Iterative (explicit stack): long drags produce thousands of samples and this runs on AE's thread.
void SimplifyRDP(const std::vector<TimeFrame>& pts, size_t first, size_t last, double epsilonFrames,
                 std::vector<bool>& keep)
{
    std::vector<std::pair<size_t, size_t>> stack{{first, last}};
    while (!stack.empty()) {
        const auto [lo, hi] = stack.back();
        stack.pop_back();
        if (hi <= lo + 1) {
            continue;
        }
        const TimeFrame& a = pts[lo];
        const TimeFrame& b = pts[hi];
        const double span = b.t - a.t;
        double maxErr = -1.0;
        size_t split = lo;
        for (size_t i = lo + 1; i < hi; ++i) {
            const double u = (span > 1e-12) ? (pts[i].t - a.t) / span : 0.0;
            const double err = std::abs(pts[i].f - (a.f + u * (b.f - a.f)));
            if (err > maxErr) {
                maxErr = err;
                split = i;
            }
        }
        if (maxErr > epsilonFrames) {
            keep[split] = true;
            stack.push_back({lo, split});
            stack.push_back({split, hi});
        }
    }
}

// Indices of samples kept after trimming leading/trailing idle; empty if the Playhead never moved.
std::vector<size_t> TrimDragIdle(const std::vector<DragSample>& samples)
{
    std::vector<size_t> kept;
    if (samples.size() < 2) {
        return kept;
    }
    constexpr double kMoveEps = 1e-4; // comp seconds
    const double c0 = samples.front().compTimeSec;

    // First sample whose comp time differs from the start -> movement begins right before it
    size_t firstMove = 0;
    while (firstMove < samples.size() && std::abs(samples[firstMove].compTimeSec - c0) <= kMoveEps) {
        ++firstMove;
    }
    if (firstMove >= samples.size()) {
        return kept; // never moved
    }
    // Last sample where the comp time changed relative to its predecessor
    size_t lastMove = samples.size() - 1;
    while (lastMove > firstMove &&
           std::abs(samples[lastMove].compTimeSec - samples[lastMove - 1].compTimeSec) <= kMoveEps) {
        --lastMove;
    }
    for (size_t i = firstMove - 1; i <= lastMove; ++i) {
        kept.push_back(i);
    }
    return kept;
}

} // namespace

std::vector<DragSample> SmoothDragSamples(const std::vector<DragSample>& samples,
                                          const DragSmoothOptions& options,
                                          DragSmoothStats* stats)
{
    std::vector<DragSample> out;
    DragSmoothStats st;
    const std::vector<size_t> kept = TrimDragIdle(samples);
    if (kept.size() < 2) {
        if (stats) {
            *stats = st;
        }
        return out;
    }

    // 1) trimmed copy with non-decreasing wall time
    std::vector<double> wall, pos;
    wall.reserve(kept.size());
    pos.reserve(kept.size());
    for (size_t idx : kept) {
        const double w = wall.empty() ? samples[idx].wallSec : std::max(wall.back(), samples[idx].wallSec);
        wall.push_back(w);
        pos.push_back(samples[idx].compTimeSec);
    }
    const size_t n = wall.size();
    st.movingSec = wall[n - 1] - wall[1];

    // 2) tremor deadband (ratchet): hold the extreme until the hand really reverses
    std::vector<double> held(n);
    {
        const double band = std::max(0.0, options.tremorDeadband);
        int dir = 0;
        double ext = pos[0];
        for (size_t k = 0; k < n; ++k) {
            const double x = pos[k];
            if (dir == 0) {
                if (x != ext) {
                    dir = (x > ext) ? 1 : -1;
                    ext = x;
                }
            } else if ((x - ext) * dir >= 0.0) {
                ext = x;
            } else if ((ext - x) * dir > band) {
                dir = -dir;
                ext = x;
            }
            held[k] = ext;
        }
    }

    // 3) change events of the deadbanded signal and the (pause-collapsed) wall time of each
    std::vector<size_t> ev;
    ev.push_back(0);
    for (size_t k = 1; k < n; ++k) {
        if (held[k] != held[k - 1]) {
            ev.push_back(k);
        }
    }
    const size_t ne = ev.size();
    std::vector<double> gap(ne, 0.0);
    for (size_t j = 1; j < ne; ++j) {
        gap[j] = std::max(0.0, wall[ev[j]] - wall[ev[j - 1]]);
    }
    auto medianGap = [&](size_t from, size_t to) { // gaps [from, to); -1 when empty
        if (from >= to) {
            return -1.0;
        }
        std::vector<double> tmp(gap.begin() + static_cast<std::ptrdiff_t>(from),
                                gap.begin() + static_cast<std::ptrdiff_t>(to));
        std::nth_element(tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(tmp.size() / 2), tmp.end());
        return tmp[tmp.size() / 2];
    };
    constexpr size_t kWin = 5;
    std::vector<double> evWall(ne, 0.0);
    for (size_t j = 1; j < ne; ++j) {
        double g = gap[j];
        if (options.collapsePauses) {
            const double before = (j > 1) ? medianGap(std::max<size_t>(1, j > kWin ? j - kWin : 1), j) : -1.0;
            const double after  = (j + 1 < ne) ? medianGap(j + 1, std::min(ne, j + 1 + kWin)) : -1.0;
            double typical = 1.0 / 60.0;
            if (before >= 0.0 && after >= 0.0) {
                typical = std::min(before, after);
            } else if (before >= 0.0) {
                typical = before;
            } else if (after >= 0.0) {
                typical = after;
            }
            typical = std::clamp(typical, 1.0 / 500.0, 0.1);
            if (j == 1) {
                // Mouse-down -> first move: the hand was still until about one step before it moved.
                if (g > typical) {
                    st.pausedSec += g - typical;
                    g = typical;
                }
            } else {
                const double local = std::max(std::max(before, 0.0), std::max(after, 0.0));
                const double threshold = std::max(options.pauseGapSec, options.pauseRatio * local);
                const double moved = std::abs(held[ev[j]] - held[ev[j - 1]]);
                const bool smallMove = options.pauseMaxDeltaComp <= 0.0 || moved <= options.pauseMaxDeltaComp;
                if (smallMove && g > threshold) {
                    st.pausedSec += g - typical;
                    ++st.pauses;
                    g = typical;
                }
            }
        }
        evWall[j] = evWall[j - 1] + g;
    }

    // 4) de-quantized knots: every change becomes a knot at the step midpoint (time of crossing)
    std::vector<double> kt, kv;
    kt.push_back(evWall[0]);
    kv.push_back(held[0]);
    const bool quantized = options.pixelQuantum > 0.0;
    for (size_t j = 1; j < ne; ++j) {
        const size_t k = ev[j];
        const double v = quantized ? 0.5 * (held[k - 1] + held[k]) : held[k];
        if (evWall[j] - kt.back() < 1e-6) {
            kv.back() = v; // same instant: keep the latest
        } else {
            kt.push_back(evWall[j]);
            kv.push_back(v);
        }
    }
    // the drag ends exactly where the hand stopped
    if (kt.size() == 1) {
        kt.push_back(kt.front() + 1.0 / 60.0);
        kv.push_back(held[n - 1]);
    } else {
        kv.back() = held[ev.back()];
    }
    st.replaySec = kt.back() - kt.front();
    if (stats) {
        *stats = st;
    }

    // 5a) uniform resample (linear between knots)
    const double hz = std::clamp(options.resampleHz, 30.0, 1000.0);
    const double t0 = kt.front();
    const double span = std::max(1e-3, kt.back() - t0);
    const size_t m = std::max<size_t>(2, static_cast<size_t>(std::ceil(span * hz)) + 1);
    const double dt = span / static_cast<double>(m - 1);
    std::vector<double> grid(m);
    size_t seg = 0;
    for (size_t i = 0; i < m; ++i) {
        const double t = (i + 1 == m) ? kt.back() : t0 + dt * static_cast<double>(i);
        while (seg + 2 < kt.size() && t > kt[seg + 1]) {
            ++seg;
        }
        const double h = kt[seg + 1] - kt[seg];
        const double u = (h > 1e-9) ? std::clamp((t - kt[seg]) / h, 0.0, 1.0) : 1.0;
        grid[i] = kv[seg] + u * (kv[seg + 1] - kv[seg]);
    }

    // 5b) zero-phase Gaussian low-pass with point-reflection padding (endpoints fixed)
    std::vector<double> smooth = grid;
    const double sigma = options.smoothSigmaSec / dt;
    if (sigma >= 0.5 && m >= 3) {
        const int radius = static_cast<int>(std::ceil(3.0 * sigma));
        std::vector<double> w(static_cast<size_t>(radius) + 1);
        for (int j = 0; j <= radius; ++j) {
            w[static_cast<size_t>(j)] = std::exp(-0.5 * (j * j) / (sigma * sigma));
        }
        const long last = static_cast<long>(m) - 1;
        auto at = [&](long j) {
            if (j < 0) {
                return 2.0 * grid[0] - grid[static_cast<size_t>(std::min(-j, last))];
            }
            if (j > last) {
                return 2.0 * grid[static_cast<size_t>(last)] - grid[static_cast<size_t>(std::max(2 * last - j, 0L))];
            }
            return grid[static_cast<size_t>(j)];
        };
        for (long i = 0; i <= last; ++i) {
            double acc = w[0] * grid[static_cast<size_t>(i)];
            double wsum = w[0];
            for (int j = 1; j <= radius; ++j) {
                acc += w[static_cast<size_t>(j)] * (at(i - j) + at(i + j));
                wsum += 2.0 * w[static_cast<size_t>(j)];
            }
            smooth[static_cast<size_t>(i)] = acc / wsum;
        }
        smooth.front() = grid.front();
        smooth.back() = grid.back();
    }

    out.resize(m);
    for (size_t i = 0; i < m; ++i) {
        out[i].wallSec = dt * static_cast<double>(i);
        out[i].compTimeSec = smooth[i];
    }
    return out;
}

std::vector<SimplifiedKeyframe> BuildReplayKeyframes(
    const std::vector<DragSample>& samples,
    const std::vector<double>& framesAtSamples,
    double startCompSec,
    double maxSourceFrames,
    double rdpToleranceFrames)
{
    std::vector<SimplifiedKeyframe> result;
    if (samples.size() < 2 || samples.size() != framesAtSamples.size()) {
        return result;
    }

    // 1) (comp time, shown frame) pairs: the replay starts at A and follows the drag's wall time
    const double frameLimit = std::max(1.0, maxSourceFrames);
    const double w0 = samples.front().wallSec;
    std::vector<TimeFrame> pts;
    pts.reserve(samples.size());
    for (size_t i = 0; i < samples.size(); ++i) {
        TimeFrame p;
        p.t = startCompSec + (samples[i].wallSec - w0);
        p.f = std::clamp(framesAtSamples[i], 0.0, frameLimit);
        if (!pts.empty() && p.t - pts.back().t < 1e-4) {
            pts.back().f = p.f; // same instant: keep the latest frame
            continue;
        }
        pts.push_back(p);
    }
    if (pts.size() < 2) {
        return result;
    }

    // 2) Ramer-Douglas-Peucker simplification
    std::vector<bool> keep(pts.size(), false);
    keep.front() = keep.back() = true;
    SimplifyRDP(pts, 0, pts.size() - 1, std::clamp(rdpToleranceFrames, 0.05, 5.0), keep);
    std::vector<TimeFrame> reduced;
    for (size_t i = 0; i < pts.size(); ++i) {
        if (keep[i]) {
            reduced.push_back(pts[i]);
        }
    }

    // 3) PCHIP tangents (shape-preserving, supports forward AND reverse scrubbing):
    //    tangent = 0 at local extrema / flat spots, weighted harmonic mean elsewhere.
    const size_t n = reduced.size();
    std::vector<double> h(n - 1), d(n - 1);
    for (size_t i = 0; i + 1 < n; ++i) {
        h[i] = std::max(1e-5, reduced[i + 1].t - reduced[i].t);
        d[i] = (reduced[i + 1].f - reduced[i].f) / h[i];
    }
    std::vector<double> m(n, 0.0);
    m[0] = d[0];
    m[n - 1] = d[n - 2];
    for (size_t i = 1; i + 1 < n; ++i) {
        if (d[i - 1] * d[i] <= 0.0) {
            m[i] = 0.0;
        } else {
            const double w1 = 2.0 * h[i] + h[i - 1];
            const double w2 = h[i] + 2.0 * h[i - 1];
            m[i] = (w1 + w2) / (w1 / d[i - 1] + w2 / d[i]);
        }
    }

    result.resize(n);
    for (size_t i = 0; i < n; ++i) {
        result[i].compTimeSec = reduced[i].t;
        result[i].sourceFrame = reduced[i].f;
        result[i].inSpeedFps  = m[i];
        result[i].outSpeedFps = m[i];
    }
    return result;
}

} // namespace dragspeed
