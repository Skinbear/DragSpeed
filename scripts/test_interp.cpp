// Offline quality/speed harness for DragSpeed's interpolation engines (no After Effects needed).
// Usage: test_interp <frame0.rgb> <frame2.rgb> <width> <height> <outPrefix>
// Synthesizes the midpoint (t=0.5) with Frame Blend, DIS optical flow (CPU) and RIFE v4.6 (GPU),
// writing <outPrefix>_{blend,dis,rife}.rgb (raw RGB24) and printing timings.
#include "interp/OpticalFlowEngine.h"
#include "interp/RifeEngine.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace dragspeed;

static bool ReadRgb(const char* path, int w, int h, std::vector<uint8_t>& buf)
{
    buf.resize(static_cast<size_t>(w) * h * 3);
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    const size_t n = std::fread(buf.data(), 1, buf.size(), f);
    std::fclose(f);
    return n == buf.size();
}

static void WriteRgb(const std::string& path, const std::vector<uint8_t>& buf)
{
    if (FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(buf.data(), 1, buf.size(), f);
        std::fclose(f);
    }
}

static void ToPlanar(const std::vector<uint8_t>& rgb, int w, int h, PlanarFrame& p)
{
    p.Allocate(w, h);
    for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
        p.r[i] = rgb[i * 3 + 0] / 255.0f;
        p.g[i] = rgb[i * 3 + 1] / 255.0f;
        p.b[i] = rgb[i * 3 + 2] / 255.0f;
        p.a[i] = 1.0f;
        p.luma[i] = 0.299f * p.r[i] + 0.587f * p.g[i] + 0.114f * p.b[i];
    }
}

static std::vector<uint8_t> FromPlanar(const PlanarFrame& p)
{
    std::vector<uint8_t> rgb(static_cast<size_t>(p.width) * p.height * 3);
    auto b = [](float v) { return static_cast<uint8_t>(std::min(1.0f, std::max(0.0f, v)) * 255.0f + 0.5f); };
    for (size_t i = 0; i < static_cast<size_t>(p.width) * p.height; ++i) {
        rgb[i * 3 + 0] = b(p.r[i]);
        rgb[i * 3 + 1] = b(p.g[i]);
        rgb[i * 3 + 2] = b(p.b[i]);
    }
    return rgb;
}

static double Ms(std::chrono::steady_clock::time_point a)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
}

int main(int argc, char** argv)
{
    if (argc < 6) {
        std::fprintf(stderr, "usage: test_interp f0.rgb f2.rgb w h outPrefix\n");
        return 2;
    }
    const int w = std::atoi(argv[3]);
    const int h = std::atoi(argv[4]);
    const std::string prefix = argv[5];

    std::vector<uint8_t> rgb0, rgb1;
    if (!ReadRgb(argv[1], w, h, rgb0) || !ReadRgb(argv[2], w, h, rgb1)) {
        std::fprintf(stderr, "failed to read input frames\n");
        return 1;
    }
    PlanarFrame p0, p1, out;
    ToPlanar(rgb0, w, h, p0);
    ToPlanar(rgb1, w, h, p1);

    auto t0 = std::chrono::steady_clock::now();
    OpticalFlowEngine::BlendFramesLinear(p0, p1, 0.5f, out);
    std::printf("blend: %.1f ms\n", Ms(t0));
    WriteRgb(prefix + "_blend.rgb", FromPlanar(out));

    t0 = std::chrono::steady_clock::now();
    OpticalFlowEngine::InterpolateOpticalFlow(p0, p1, 0.5f, DS_FLOW_QUALITY_BALANCED, out);
    std::printf("dis:   %.1f ms\n", Ms(t0));
    WriteRgb(prefix + "_dis.rgb", FromPlanar(out));

    // RIFE expects BGR on Windows
    std::vector<uint8_t> bgr0(rgb0.size()), bgr1(rgb1.size()), bgrOut(rgb0.size()), rgbOut(rgb0.size());
    for (size_t i = 0; i < rgb0.size(); i += 3) {
        bgr0[i] = rgb0[i + 2]; bgr0[i + 1] = rgb0[i + 1]; bgr0[i + 2] = rgb0[i];
        bgr1[i] = rgb1[i + 2]; bgr1[i + 1] = rgb1[i + 1]; bgr1[i + 2] = rgb1[i];
    }
    t0 = std::chrono::steady_clock::now();
    const bool avail = RifeEngine::IsAvailable();
    std::printf("rife init: %.1f ms (available=%d)\n", Ms(t0), avail ? 1 : 0);
    if (avail) {
        for (int run = 0; run < 3; ++run) {
            t0 = std::chrono::steady_clock::now();
            const bool ok = RifeEngine::Interpolate(bgr0.data(), bgr1.data(), w, h, 0.5f, bgrOut.data());
            std::printf("rife run %d: %.1f ms ok=%d\n", run, Ms(t0), ok ? 1 : 0);
        }
        for (size_t i = 0; i < bgrOut.size(); i += 3) {
            rgbOut[i] = bgrOut[i + 2]; rgbOut[i + 1] = bgrOut[i + 1]; rgbOut[i + 2] = bgrOut[i];
        }
        WriteRgb(prefix + "_rife.rgb", rgbOut);
    }
    RifeEngine::Shutdown();
    return 0;
}
