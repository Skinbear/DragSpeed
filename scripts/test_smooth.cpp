// Offline test for SmoothDragSamples + BuildReplayKeyframes with a simulated shaky hand.
// Build: clang++ -std=c++17 -O2 -I src scripts/test_smooth.cpp src/retimer/SpeedRampMath.cpp -o build/test_smooth.exe
#include "retimer/SpeedRampMath.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace dragspeed;
constexpr double kPi = 3.14159265358979323846;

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

constexpr double kFps = 30.0;
constexpr double kSecPerPx = 0.0963; // measured in the user's AE session (1 px ~ 2.9 frames)
constexpr double kA = 2.0;           // comp time at mouse-down

// Cubic Hermite evaluation of the keyframes (= AE Bezier with 1/3 influence handles)
static double EvalKeys(const std::vector<SimplifiedKeyframe>& k, double t, double* speed)
{
    if (t <= k.front().compTimeSec) { *speed = k.front().outSpeedFps; return k.front().sourceFrame; }
    for (size_t i = 0; i + 1 < k.size(); ++i) {
        if (t <= k[i + 1].compTimeSec) {
            const double h = k[i + 1].compTimeSec - k[i].compTimeSec;
            const double u = (t - k[i].compTimeSec) / h;
            const double p0 = k[i].sourceFrame, p1 = k[i + 1].sourceFrame;
            const double m0 = k[i].outSpeedFps * h, m1 = k[i + 1].inSpeedFps * h;
            const double u2 = u * u, u3 = u2 * u;
            const double d = (6 * u2 - 6 * u) * p0 + (3 * u2 - 4 * u + 1) * m0 + (-6 * u2 + 6 * u) * p1 + (3 * u2 - 2 * u) * m1;
            *speed = d / h;
            return (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * m1;
        }
    }
    *speed = k.back().inSpeedFps;
    return k.back().sourceFrame;
}

struct Stats {
    int keys = 0;
    double stopFrac = 0, reverseFrac = 0, jerk = 0, endFrame = 0, duration = 0;
};

static Stats Analyze(const std::vector<SimplifiedKeyframe>& k)
{
    Stats s;
    s.keys = static_cast<int>(k.size());
    if (k.size() < 2) return s;
    const double t0 = k.front().compTimeSec, t1 = k.back().compTimeSec;
    s.duration = t1 - t0;
    s.endFrame = k.back().sourceFrame;
    const double meanSpeed = (k.back().sourceFrame - k.front().sourceFrame) / s.duration;
    int n = 0, stops = 0, rev = 0;
    double prevSpeed = 0, jerkAcc = 0;
    for (double t = t0; t <= t1; t += 1.0 / 240.0, ++n) {
        double v = 0;
        EvalKeys(k, t, &v);
        if (std::abs(v) < 0.15 * std::abs(meanSpeed)) ++stops;
        if (v * meanSpeed < 0) ++rev;
        if (n > 0) jerkAcc += std::abs(v - prevSpeed);
        prevSpeed = v;
    }
    s.stopFrac = static_cast<double>(stops) / n;
    s.reverseFrac = static_cast<double>(rev) / n;
    s.jerk = jerkAcc / s.duration / std::max(1e-9, std::abs(meanSpeed)); // total speed variation per sec, relative
    return s;
}

// Simulates the hook recording: 125 Hz mouse events, integer pixels, sample only when X changes.
// handPx(t) = true (sub-pixel) hand position relative to the stem.
template <typename F>
static std::vector<DragSample> Record(F handPx, double dur, int stemX)
{
    std::vector<DragSample> s;
    s.push_back({0.0, static_cast<double>(stemX)});
    int lastX = stemX;
    for (double t = 0.008; t <= dur + 1e-9; t += 0.008) {
        const int x = stemX + static_cast<int>(std::lround(handPx(t)));
        if (x != lastX) {
            s.push_back({t, static_cast<double>(x)});
            lastX = x;
        }
    }
    return s;
}

// smooth = false: baseline with only idle trimming / pause removal (no deadband, de-quantization
// or low-pass), i.e. the raw pixel staircase.
static std::vector<SimplifiedKeyframe> Run(std::vector<DragSample> rec, int stemX, bool smooth)
{
    for (auto& smp : rec) smp.compTimeSec = kA + (smp.compTimeSec - stemX) * kSecPerPx; // X -> comp
    DragSmoothOptions so;
    if (smooth) {
        so.pixelQuantum = kSecPerPx;
        so.tremorDeadband = 2.5 * kSecPerPx;
        so.smoothSigmaSec = 0.06;
    } else {
        so.smoothSigmaSec = 0.0;
    }
    rec = SmoothDragSamples(rec, so);
    std::vector<double> frames;
    for (const auto& smp : rec) frames.push_back(smp.compTimeSec * kFps); // identity layer
    return BuildReplayKeyframes(rec, frames, kA, 2999.0, 0.35);
}

static void Compare(const char* name, const std::vector<DragSample>& rec, int stemX, double expectEndPx)
{
    const auto oldK = Run(rec, stemX, false);
    const auto newK = Run(rec, stemX, true);
    const Stats o = Analyze(oldK), n = Analyze(newK);
    std::printf("%s  (%d raw samples)\n", name, static_cast<int>(rec.size()));
    std::printf("   raw: %3d keys  dur %.2fs  stopped %5.1f%%  reversed %5.1f%%  speed jitter %7.2f  end frame %.1f\n",
                o.keys, o.duration, 100 * o.stopFrac, 100 * o.reverseFrac, o.jerk, o.endFrame);
    std::printf("   new: %3d keys  dur %.2fs  stopped %5.1f%%  reversed %5.1f%%  speed jitter %7.2f  end frame %.1f\n",
                n.keys, n.duration, 100 * n.stopFrac, 100 * n.reverseFrac, n.jerk, n.endFrame);
    const double expectEnd = (kA + expectEndPx * kSecPerPx) * kFps;
    // the release-moment tremor (<= deadband) is absorbed: the end stays where the hand got to
    CHECK(std::abs(n.endFrame - expectEnd) <= 2.5 * kSecPerPx * kFps + 0.01, "end frame %.2f too far from %.2f", n.endFrame, expectEnd);
    CHECK(std::abs(newK.front().sourceFrame - kA * kFps) < 0.01, "start frame %.2f", newK.front().sourceFrame);
    CHECK(n.stopFrac < 0.5 * o.stopFrac + 0.01, "stops not reduced");
    CHECK(n.jerk < 0.5 * o.jerk, "jitter not reduced");
}

int main()
{
    const int stem = 600;
    std::mt19937 rng(7);
    std::normal_distribution<double> noise(0.0, 0.35);

    // 1) slow shaky drag: 12 px/s (~1.2x at this zoom) with 8 Hz, 1.5 px tremor, 4 s
    {
        auto hand = [&](double t) { return 12.0 * t + 1.5 * std::sin(2 * kPi * 8.0 * t) + noise(rng); };
        const auto rec = Record(hand, 4.0, stem);
        Compare("Slow shaky drag (12 px/s, 8 Hz tremor 1.5 px)", rec, stem, rec.back().compTimeSec - stem);
    }
    // 2) very slow drag (3 px/s -> 1 px every 0.33 s, i.e. a 3-frame staircase) with small tremor
    {
        auto hand = [&](double t) { return 3.0 * t + 0.6 * std::sin(2 * kPi * 6.0 * t); };
        const auto rec = Record(hand, 5.0, stem);
        Compare("Very slow drag (3 px/s, 6 Hz tremor 0.6 px)", rec, stem, rec.back().compTimeSec - stem);
    }
    // 3) speed ramp: slow -> fast -> slow, tremor 1 px
    {
        auto hand = [&](double t) {
            const double base = 20.0 * t - 20.0 / (2 * kPi * 0.25) * std::sin(2 * kPi * 0.25 * t) * 0.8;
            return base + 1.0 * std::sin(2 * kPi * 9.0 * t);
        };
        const auto rec = Record(hand, 4.0, stem);
        Compare("Ramp slow->fast->slow (9 Hz tremor 1 px)", rec, stem, rec.back().compTimeSec - stem);
    }
    // 4) clean constant-speed synthetic (simulated-drag path, not quantized): must stay ~linear
    {
        std::vector<DragSample> s;
        for (double w = 0; w <= 2.0 + 1e-9; w += 1.0 / 60.0) s.push_back({w, kA + 0.5 * w});
        DragSmoothOptions so;
        so.smoothSigmaSec = 0.06;
        const auto sm = SmoothDragSamples(s, so);
        double maxErr = 0;
        for (const auto& p : sm) maxErr = std::max(maxErr, std::abs(p.compTimeSec - (kA + 0.5 * p.wallSec)));
        std::printf("Constant-speed synthetic: max deviation %.6f s over %d samples\n", maxErr, static_cast<int>(sm.size()));
        CHECK(maxErr < 1e-6, "constant speed altered by %.6f", maxErr);
    }
    // 5) intentional reversal survives: forward 40 px, back 25 px
    {
        auto hand = [&](double t) { return t < 2.0 ? 20.0 * t : 40.0 - 25.0 * (t - 2.0); };
        auto rec = Record(hand, 3.0, stem);
        for (auto& smp : rec) smp.compTimeSec = kA + (smp.compTimeSec - stem) * kSecPerPx;
        DragSmoothOptions so;
        so.pixelQuantum = kSecPerPx;
        so.tremorDeadband = 2.5 * kSecPerPx;
        so.smoothSigmaSec = 0.06;
        const auto sm = SmoothDragSamples(rec, so);
        double peak = 0;
        for (const auto& p : sm) peak = std::max(peak, p.compTimeSec);
        std::printf("Reversal: peak %.3fs (raw %.3fs), end %.3fs (raw %.3fs)\n", peak, kA + 40 * kSecPerPx,
                    sm.back().compTimeSec, rec.back().compTimeSec);
        CHECK(std::abs(sm.back().compTimeSec - rec.back().compTimeSec) < 1e-9, "reversal end moved");
        CHECK(peak > kA + 37 * kSecPerPx, "reversal peak lost");
    }

    // ---- Timing fidelity: the replay must last as long as the hand moved (minus real pauses) ----
    auto smoothRun = [&](std::vector<DragSample> rec, double maxDeltaPx, DragSmoothStats* st) {
        for (auto& smp : rec) smp.compTimeSec = kA + (smp.compTimeSec - stem) * kSecPerPx;
        DragSmoothOptions so;
        so.pixelQuantum = kSecPerPx;
        so.tremorDeadband = 2.5 * kSecPerPx;
        so.pauseMaxDeltaComp = maxDeltaPx * kSecPerPx;
        so.smoothSigmaSec = 0.06;
        return SmoothDragSamples(rec, so, st);
    };
    // Max |time error| between replay and hand (hand time shifted so both start moving at 0)
    auto timeError = [&](const std::vector<DragSample>& out, auto handPx, double moveStart, double dur) {
        double worst = 0;
        for (const auto& p : out) {
            const double px = (p.compTimeSec - kA) / kSecPerPx;
            double th = dur;
            for (double t = moveStart; t <= dur; t += 0.001) {
                if (handPx(t) >= px - 0.5) { th = t; break; }
            }
            worst = std::max(worst, std::abs((th - moveStart) - p.wallSec));
        }
        return worst;
    };
    // 6) fast then very slow (0.24x): the slow part must NOT be treated as a pause
    {
        auto hand = [&](double t) { return t < 1.0 ? 60.0 * t : 60.0 + 2.5 * (t - 1.0); };
        DragSmoothStats st;
        const auto out = smoothRun(Record(hand, 5.0, stem), 0.0, &st);
        const double err = timeError(out, hand, 0.0, 5.0);
        std::printf("Fast->very slow: replay %.2fs (hand 5.00s), %d pauses, max time error %.3fs\n",
                    st.replaySec, st.pauses, err);
        CHECK(st.pauses == 0, "slow drag collapsed as pause");
        CHECK(std::abs(st.replaySec - 5.0) < 0.45, "replay %.2f vs 5.0", st.replaySec);
        CHECK(err < 0.45, "time error %.3f", err);
    }
    // 7) real pause with a shaking hand: 1.5 s drag, 1.0 s still (8 Hz 1 px tremor), 1.5 s drag
    {
        auto hand = [&](double t) {
            const double tr = (t > 1.5 && t < 2.5) ? 1.0 * std::sin(2 * kPi * 8.0 * t) : 0.0;
            return 30.0 * std::min(t, 1.5) + 30.0 * std::max(0.0, t - 2.5) + tr;
        };
        DragSmoothStats st;
        smoothRun(Record(hand, 4.0, stem), 0.0, &st);
        std::printf("Pause with tremor: replay %.2fs (moving 3.00s), %d pause(s), removed %.2fs\n",
                    st.replaySec, st.pauses, st.pausedSec);
        CHECK(st.pauses >= 1, "pause not detected");
        CHECK(std::abs(st.replaySec - 3.0) < 0.2, "replay %.2f vs 3.0", st.replaySec);
    }
    // 8) wait after mouse-down, then 20 px/s for 2 s
    {
        auto hand = [&](double t) { return t < 0.8 ? 0.0 : 20.0 * (t - 0.8); };
        DragSmoothStats st;
        const auto out = smoothRun(Record(hand, 2.8, stem), 0.0, &st);
        const double err = timeError(out, hand, 0.8, 2.8);
        std::printf("Wait then drag: replay %.2fs (moving 2.00s), max time error %.3fs\n", st.replaySec, err);
        CHECK(std::abs(st.replaySec - 2.0) < 0.1, "replay %.2f vs 2.0", st.replaySec);
        CHECK(err < 0.1, "time error %.3f", err);
    }
    // 9) sparse AE-thread samples (AE busy: one sample every 300 ms) of a steady 0.7x drag
    {
        const double pxPerSec = 0.7 / kSecPerPx;
        std::vector<DragSample> rec;
        rec.push_back({0.0, double(stem)});
        int last = stem;
        for (double t = 0.3; t <= 4.0 + 1e-9; t += 0.3) {
            const int x = stem + int(std::lround(pxPerSec * t));
            if (x != last) { rec.push_back({t, double(x)}); last = x; }
        }
        DragSmoothStats st;
        smoothRun(rec, 2.5, &st);
        std::printf("Sparse 0.7x drag: replay %.2fs (moving %.2fs), %d pauses\n", st.replaySec, st.movingSec, st.pauses);
        CHECK(st.pauses == 0, "steady sparse drag collapsed");
        CHECK(st.replaySec > st.movingSec - 0.05, "replay %.2f shorter than moving %.2f", st.replaySec, st.movingSec);
    }

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
