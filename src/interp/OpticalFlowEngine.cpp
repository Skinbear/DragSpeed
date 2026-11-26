#include "OpticalFlowEngine.h"
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace dragspeed {

void PlanarFrame::Allocate(int w, int h)
{
    width  = w;
    height = h;
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    r.resize(n);
    g.resize(n);
    b.resize(n);
    a.resize(n);
    luma.resize(n);
}

namespace {

// Persistent worker pool for row-parallel loops. Threads are created once (not per call: one DIS
// frame makes dozens of calls), and AE's concurrent render threads (multi-frame rendering) share
// it: each job is split into chunks, the calling thread works on its own job's chunks too, and
// returns when all of them are done. The arithmetic is identical to running the rows in one loop.
class RowThreadPool {
public:
    static RowThreadPool& Get()
    {
        // Intentionally never destroyed: joining threads from a DLL's static destructors (loader
        // lock) can deadlock; the OS ends the idle workers with the process.
        static RowThreadPool* s_pool = new RowThreadPool();
        return *s_pool;
    }

    int Threads() const { return static_cast<int>(m_workers.size()) + 1; } // + the calling thread

    void Run(int totalRows, const std::function<void(int, int)>& fn)
    {
        Job job;
        job.fn        = &fn;
        job.total     = totalRows;
        job.numChunks = std::clamp(Threads() * 4, 1, std::max(1, totalRows / 8));
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_jobs.push_back(&job);
        }
        m_wake.notify_all();

        // Help with our own job until every chunk has been taken
        for (;;) {
            int idx = 0;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                idx = job.next++;
            }
            if (idx >= job.numChunks) {
                break;
            }
            RunChunk(job, idx);
        }
        std::unique_lock<std::mutex> lock(m_mutex);
        m_done.wait(lock, [&] { return job.finished == job.numChunks; });
        // Make sure no worker can see this (stack) job any more before returning
        m_jobs.erase(std::remove(m_jobs.begin(), m_jobs.end(), &job), m_jobs.end());
        lock.unlock();
        if (job.error) {
            std::rethrow_exception(job.error);
        }
    }

private:
    struct Job {
        const std::function<void(int, int)>* fn = nullptr;
        int total     = 0;
        int numChunks = 1;
        int next      = 0; // next chunk to take (guarded by m_mutex)
        int finished  = 0; // chunks completed (guarded by m_mutex)
        std::exception_ptr error;
    };

    RowThreadPool()
    {
        unsigned int hw = std::thread::hardware_concurrency();
        const int workers = std::clamp(static_cast<int>(hw == 0 ? 4 : hw) - 1, 0, 15);
        try {
            for (int i = 0; i < workers; ++i) {
                m_workers.emplace_back([this] { WorkerLoop(); });
            }
        } catch (...) {
            // Fewer workers (or none: the calling thread then does all the work)
        }
    }

    void RunChunk(Job& job, int idx)
    {
        const int chunk = (job.total + job.numChunks - 1) / job.numChunks;
        const int y0 = idx * chunk;
        const int y1 = std::min(job.total, y0 + chunk);
        std::exception_ptr err;
        if (y0 < y1) {
            try {
                (*job.fn)(y0, y1);
            } catch (...) {
                err = std::current_exception();
            }
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        if (err && !job.error) {
            job.error = err;
        }
        if (++job.finished == job.numChunks) {
            m_done.notify_all();
        }
    }

    void WorkerLoop()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        for (;;) {
            m_wake.wait(lock, [&] { return !m_jobs.empty(); });
            Job* job = m_jobs.front();
            const int idx = job->next++;
            if (idx >= job->numChunks) {
                // Every chunk is taken: drop it from the queue (its owner waits for completion)
                m_jobs.erase(std::remove(m_jobs.begin(), m_jobs.end(), job), m_jobs.end());
                continue;
            }
            lock.unlock();
            RunChunk(*job, idx);
            lock.lock();
        }
    }

    std::mutex                m_mutex;
    std::condition_variable   m_wake;
    std::condition_variable   m_done;
    std::deque<Job*>          m_jobs;
    std::vector<std::thread>  m_workers;
};

template <typename Func>
void ParallelForRows(int totalRows, Func&& fn)
{
    if (totalRows <= 0) {
        return;
    }
    if (totalRows < 32 || RowThreadPool::Get().Threads() <= 1) {
        fn(0, totalRows);
        return;
    }
    const std::function<void(int, int)> f = [&fn](int y0, int y1) { fn(y0, y1); };
    RowThreadPool::Get().Run(totalRows, f);
}

struct GrayImage {
    int w = 0;
    int h = 0;
    std::vector<float> data;

    void Allocate(int width, int height)
    {
        w = width;
        h = height;
        data.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0.0f);
    }
};

struct FlowField {
    int w = 0;
    int h = 0;
    std::vector<float> u;
    std::vector<float> v;

    void Allocate(int width, int height)
    {
        w = width;
        h = height;
        const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
        u.assign(n, 0.0f);
        v.assign(n, 0.0f);
    }
};

inline float SampleGrayBilinear(const GrayImage& img, float x, float y)
{
    x = std::clamp(x, 0.0f, static_cast<float>(img.w - 1));
    y = std::clamp(y, 0.0f, static_cast<float>(img.h - 1));
    const int x0 = static_cast<int>(x);
    const int y0 = static_cast<int>(y);
    const int x1 = std::min(x0 + 1, img.w - 1);
    const int y1 = std::min(y0 + 1, img.h - 1);
    const float fx = x - static_cast<float>(x0);
    const float fy = y - static_cast<float>(y0);

    const float* row0 = img.data.data() + static_cast<size_t>(y0) * img.w;
    const float* row1 = img.data.data() + static_cast<size_t>(y1) * img.w;
    const float top = row0[x0] * (1.0f - fx) + row0[x1] * fx;
    const float bot = row1[x0] * (1.0f - fx) + row1[x1] * fx;
    return top * (1.0f - fy) + bot * fy;
}

inline void SamplePlanarBilinear(
    const PlanarFrame& img,
    float x,
    float y,
    float& outR,
    float& outG,
    float& outB,
    float& outA)
{
    x = std::clamp(x, 0.0f, static_cast<float>(img.width - 1));
    y = std::clamp(y, 0.0f, static_cast<float>(img.height - 1));
    const int x0 = static_cast<int>(x);
    const int y0 = static_cast<int>(y);
    const int x1 = std::min(x0 + 1, img.width - 1);
    const int y1 = std::min(y0 + 1, img.height - 1);
    const float fx = x - static_cast<float>(x0);
    const float fy = y - static_cast<float>(y0);

    const float w00 = (1.0f - fx) * (1.0f - fy);
    const float w10 = fx * (1.0f - fy);
    const float w01 = (1.0f - fx) * fy;
    const float w11 = fx * fy;

    const size_t i00 = static_cast<size_t>(y0) * img.width + x0;
    const size_t i10 = static_cast<size_t>(y0) * img.width + x1;
    const size_t i01 = static_cast<size_t>(y1) * img.width + x0;
    const size_t i11 = static_cast<size_t>(y1) * img.width + x1;

    outR = img.r[i00] * w00 + img.r[i10] * w10 + img.r[i01] * w01 + img.r[i11] * w11;
    outG = img.g[i00] * w00 + img.g[i10] * w10 + img.g[i01] * w01 + img.g[i11] * w11;
    outB = img.b[i00] * w00 + img.b[i10] * w10 + img.b[i01] * w01 + img.b[i11] * w11;
    outA = img.a[i00] * w00 + img.a[i10] * w10 + img.a[i01] * w01 + img.a[i11] * w11;
}

GrayImage Downsample2x(const GrayImage& src)
{
    const int nw = std::max(16, src.w / 2);
    const int nh = std::max(16, src.h / 2);
    GrayImage dst;
    dst.Allocate(nw, nh);

    ParallelForRows(nh, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const int sy0 = std::min(src.h - 1, y * 2);
            const int sy1 = std::min(src.h - 1, sy0 + 1);
            for (int x = 0; x < nw; ++x) {
                const int sx0 = std::min(src.w - 1, x * 2);
                const int sx1 = std::min(src.w - 1, sx0 + 1);
                dst.data[static_cast<size_t>(y) * nw + x] = 0.25f * (
                    src.data[static_cast<size_t>(sy0) * src.w + sx0] +
                    src.data[static_cast<size_t>(sy0) * src.w + sx1] +
                    src.data[static_cast<size_t>(sy1) * src.w + sx0] +
                    src.data[static_cast<size_t>(sy1) * src.w + sx1]);
            }
        }
    });
    return dst;
}

void UpsampleFlow(const FlowField& src, int dstW, int dstH, FlowField& dst)
{
    dst.Allocate(dstW, dstH);
    const float scaleX = static_cast<float>(dstW) / static_cast<float>(src.w);
    const float scaleY = static_cast<float>(dstH) / static_cast<float>(src.h);

    ParallelForRows(dstH, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float sy = std::clamp((y + 0.5f) / scaleY - 0.5f, 0.0f, static_cast<float>(src.h - 1));
            const int iy0 = static_cast<int>(sy);
            const int iy1 = std::min(iy0 + 1, src.h - 1);
            const float fy = sy - static_cast<float>(iy0);

            for (int x = 0; x < dstW; ++x) {
                const float sx = std::clamp((x + 0.5f) / scaleX - 0.5f, 0.0f, static_cast<float>(src.w - 1));
                const int ix0 = static_cast<int>(sx);
                const int ix1 = std::min(ix0 + 1, src.w - 1);
                const float fx = sx - static_cast<float>(ix0);

                const float w00 = (1.0f - fx) * (1.0f - fy);
                const float w10 = fx * (1.0f - fy);
                const float w01 = (1.0f - fx) * fy;
                const float w11 = fx * fy;

                const size_t i00 = static_cast<size_t>(iy0) * src.w + ix0;
                const size_t i10 = static_cast<size_t>(iy0) * src.w + ix1;
                const size_t i01 = static_cast<size_t>(iy1) * src.w + ix0;
                const size_t i11 = static_cast<size_t>(iy1) * src.w + ix1;

                const size_t outIdx = static_cast<size_t>(y) * dstW + x;
                dst.u[outIdx] = (src.u[i00] * w00 + src.u[i10] * w10 + src.u[i01] * w01 + src.u[i11] * w11) * scaleX;
                dst.v[outIdx] = (src.v[i00] * w00 + src.v[i10] * w10 + src.v[i01] * w01 + src.v[i11] * w11) * scaleY;
            }
        }
    });
}

// Single-level Dense Inverse Search (DIS) patch refinement + edge-aware densification
void RefineDISLevel(
    const GrayImage& refImg,
    const GrayImage& tgtImg,
    int patchSize,
    int patchStride,
    int newtonIters,
    FlowField& flow)
{
    const int w = refImg.w;
    const int h = refImg.h;
    if (w < patchSize + 2 || h < patchSize + 2) {
        return;
    }

    // Precompute spatial gradients of reference image
    std::vector<float> gradX(static_cast<size_t>(w) * h, 0.0f);
    std::vector<float> gradY(static_cast<size_t>(w) * h, 0.0f);

    ParallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const int ym = std::max(0, y - 1);
            const int yp = std::min(h - 1, y + 1);
            for (int x = 0; x < w; ++x) {
                const int xm = std::max(0, x - 1);
                const int xp = std::min(w - 1, x + 1);
                const size_t idx = static_cast<size_t>(y) * w + x;
                gradX[idx] = 0.5f * (refImg.data[static_cast<size_t>(y) * w + xp] -
                                     refImg.data[static_cast<size_t>(y) * w + xm]);
                gradY[idx] = 0.5f * (refImg.data[static_cast<size_t>(yp) * w + x] -
                                     refImg.data[static_cast<size_t>(ym) * w + x]);
            }
        }
    });

    const int gridW = std::max(1, (w - patchSize) / patchStride + 1);
    const int gridH = std::max(1, (h - patchSize) / patchStride + 1);
    std::vector<float> patchU(static_cast<size_t>(gridW) * gridH, 0.0f);
    std::vector<float> patchV(static_cast<size_t>(gridW) * gridH, 0.0f);

    // Phase 1: Inverse Compositional Gauss-Newton patch search in parallel
    ParallelForRows(gridH, [&](int gy0, int gy1) {
        for (int gy = gy0; gy < gy1; ++gy) {
            const int py0 = gy * patchStride;
            for (int gx = 0; gx < gridW; ++gx) {
                const int px0 = gx * patchStride;
                const int cx  = std::min(w - 1, px0 + patchSize / 2);
                const int cy  = std::min(h - 1, py0 + patchSize / 2);

                float u = flow.u[static_cast<size_t>(cy) * w + cx];
                float v = flow.v[static_cast<size_t>(cy) * w + cx];

                // Precompute patch structure tensor (Hessian) on refImg
                float hxx = 0.0f, hxy = 0.0f, hyy = 0.0f;
                for (int dy = 0; dy < patchSize; ++dy) {
                    const size_t rowOff = static_cast<size_t>(py0 + dy) * w + px0;
                    for (int dx = 0; dx < patchSize; ++dx) {
                        const float ix = gradX[rowOff + dx];
                        const float iy = gradY[rowOff + dx];
                        hxx += ix * ix;
                        hxy += ix * iy;
                        hyy += iy * iy;
                    }
                }

                // Tikhonov regularization prevents aperture-problem blowup in flat regions
                hxx += 1e-3f;
                hyy += 1e-3f;
                const float det = hxx * hyy - hxy * hxy;
                if (det > 1e-7f) {
                    const float invDet = 1.0f / det;
                    for (int iter = 0; iter < newtonIters; ++iter) {
                        float bx = 0.0f, by = 0.0f;
                        for (int dy = 0; dy < patchSize; ++dy) {
                            const int ry = py0 + dy;
                            const size_t rowOff = static_cast<size_t>(ry) * w + px0;
                            for (int dx = 0; dx < patchSize; ++dx) {
                                const int rx = px0 + dx;
                                const float warpedVal = SampleGrayBilinear(tgtImg, rx + u, ry + v);
                                const float err = warpedVal - refImg.data[rowOff + dx];
                                bx += gradX[rowOff + dx] * err;
                                by += gradY[rowOff + dx] * err;
                            }
                        }

                        const float du = -( hyy * bx - hxy * by) * invDet;
                        const float dv = -(-hxy * bx + hxx * by) * invDet;
                        u = std::clamp(u + du, -static_cast<float>(w / 2), static_cast<float>(w / 2));
                        v = std::clamp(v + dv, -static_cast<float>(h / 2), static_cast<float>(h / 2));

                        if (du * du + dv * dv < 1e-4f) {
                            break;
                        }
                    }
                }

                patchU[static_cast<size_t>(gy) * gridW + gx] = u;
                patchV[static_cast<size_t>(gy) * gridW + gx] = v;
            }
        }
    });

    // Phase 2: Photometric-residual-weighted densification (parallel by pixel row, lock-free!)
    FlowField dense;
    dense.Allocate(w, h);

    ParallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const int gyMin = std::max(0, (y - patchSize + patchStride) / patchStride);
            const int gyMax = std::min(gridH - 1, y / patchStride);

            for (int x = 0; x < w; ++x) {
                const int gxMin = std::max(0, (x - patchSize + patchStride) / patchStride);
                const int gxMax = std::min(gridW - 1, x / patchStride);

                const float refLum = refImg.data[static_cast<size_t>(y) * w + x];
                float sumW = 0.0f, sumU = 0.0f, sumV = 0.0f;

                for (int gy = gyMin; gy <= gyMax; ++gy) {
                    for (int gx = gxMin; gx <= gxMax; ++gx) {
                        const size_t pIdx = static_cast<size_t>(gy) * gridW + gx;
                        const float pu = patchU[pIdx];
                        const float pv = patchV[pIdx];
                        const float diff = std::abs(SampleGrayBilinear(tgtImg, x + pu, y + pv) - refLum);
                        const float wgt = 1.0f / std::max(0.015f, diff);
                        sumW += wgt;
                        sumU += wgt * pu;
                        sumV += wgt * pv;
                    }
                }

                const size_t outIdx = static_cast<size_t>(y) * w + x;
                if (sumW > 1e-6f) {
                    dense.u[outIdx] = sumU / sumW;
                    dense.v[outIdx] = sumV / sumW;
                } else {
                    dense.u[outIdx] = flow.u[outIdx];
                    dense.v[outIdx] = flow.v[outIdx];
                }
            }
        }
    });

    // Phase 3: Lightweight edge-preserving bilateral 3x3 smoothing
    ParallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t cIdx = static_cast<size_t>(y) * w + x;
                const float cLum  = refImg.data[cIdx];
                float sw = 0.0f, su = 0.0f, sv = 0.0f;
                for (int ky = -1; ky <= 1; ++ky) {
                    const int ny = std::clamp(y + ky, 0, h - 1);
                    for (int kx = -1; kx <= 1; ++kx) {
                        const int nx = std::clamp(x + kx, 0, w - 1);
                        const size_t nIdx = static_cast<size_t>(ny) * w + nx;
                        const float lumDiff = std::abs(refImg.data[nIdx] - cLum);
                        const float wgt = std::exp(-lumDiff * 14.0f);
                        sw += wgt;
                        su += wgt * dense.u[nIdx];
                        sv += wgt * dense.v[nIdx];
                    }
                }
                flow.u[cIdx] = su / sw;
                flow.v[cIdx] = sv / sw;
            }
        }
    });
}

FlowField ComputePyramidalDISFlow(const GrayImage& img0, const GrayImage& img1, int qualityMode)
{
    // Choose working resolution ceiling according to quality preset
    int maxBaseDim = 960;
    int patchSize  = 8;
    int stride     = 4;
    int iters      = 5;

    if (qualityMode == DS_FLOW_QUALITY_HIGH) {
        maxBaseDim = 1280;
        patchSize  = 8;
        stride     = 3;
        iters      = 6;
    } else if (qualityMode == DS_FLOW_QUALITY_FAST) {
        maxBaseDim = 540;
        patchSize  = 8;
        stride     = 4;
        iters      = 3;
    }

    std::vector<GrayImage> pyr0, pyr1;
    pyr0.push_back(img0);
    pyr1.push_back(img1);

    // Build pyramid down to ~48px minimum dimension
    while (pyr0.back().w > 64 && pyr0.back().h > 64 && pyr0.size() < 6) {
        pyr0.push_back(Downsample2x(pyr0.back()));
        pyr1.push_back(Downsample2x(pyr1.back()));
    }

    // Determine finest pyramid level to evaluate directly before upsampling to full resolution
    int finestEvalLevel = 0;
    while (finestEvalLevel + 1 < static_cast<int>(pyr0.size()) &&
           std::max(pyr0[finestEvalLevel].w, pyr0[finestEvalLevel].h) > maxBaseDim) {
        ++finestEvalLevel;
    }

    const int coarsest = static_cast<int>(pyr0.size()) - 1;
    FlowField flow;
    flow.Allocate(pyr0[coarsest].w, pyr0[coarsest].h);

    for (int lvl = coarsest; lvl >= finestEvalLevel; --lvl) {
        if (lvl < coarsest) {
            FlowField upFlow;
            UpsampleFlow(flow, pyr0[lvl].w, pyr0[lvl].h, upFlow);
            flow = std::move(upFlow);
        }
        RefineDISLevel(pyr0[lvl], pyr1[lvl], patchSize, stride, iters, flow);
    }

    if (finestEvalLevel > 0) {
        FlowField fullFlow;
        UpsampleFlow(flow, img0.w, img0.h, fullFlow);
        return fullFlow;
    }
    return flow;
}

} // namespace

void OpticalFlowEngine::ImportEffectWorld(
    const PF_EffectWorld& world,
    int bitDepth,
    PlanarFrame& outFrame)
{
    const int w = world.width;
    const int h = world.height;
    outFrame.Allocate(w, h);
    const char* basePtr = reinterpret_cast<const char*>(world.data);

    ParallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const char* rowBytes = basePtr + static_cast<ptrdiff_t>(y) * world.rowbytes;
            const size_t rowIdx  = static_cast<size_t>(y) * w;

            if (bitDepth == 32) {
                const PF_PixelFloat* px = reinterpret_cast<const PF_PixelFloat*>(rowBytes);
                for (int x = 0; x < w; ++x) {
                    const float r = px[x].red;
                    const float g = px[x].green;
                    const float b = px[x].blue;
                    outFrame.r[rowIdx + x] = r;
                    outFrame.g[rowIdx + x] = g;
                    outFrame.b[rowIdx + x] = b;
                    outFrame.a[rowIdx + x] = px[x].alpha;
                    outFrame.luma[rowIdx + x] = std::clamp(0.299f * r + 0.587f * g + 0.114f * b, 0.0f, 1.0f);
                }
            } else if (bitDepth == 16) {
                const PF_Pixel16* px = reinterpret_cast<const PF_Pixel16*>(rowBytes);
                constexpr float inv16 = 1.0f / static_cast<float>(PF_MAX_CHAN16);
                for (int x = 0; x < w; ++x) {
                    const float r = px[x].red * inv16;
                    const float g = px[x].green * inv16;
                    const float b = px[x].blue * inv16;
                    outFrame.r[rowIdx + x] = r;
                    outFrame.g[rowIdx + x] = g;
                    outFrame.b[rowIdx + x] = b;
                    outFrame.a[rowIdx + x] = px[x].alpha * inv16;
                    outFrame.luma[rowIdx + x] = 0.299f * r + 0.587f * g + 0.114f * b;
                }
            } else {
                const PF_Pixel8* px = reinterpret_cast<const PF_Pixel8*>(rowBytes);
                constexpr float inv8 = 1.0f / 255.0f;
                for (int x = 0; x < w; ++x) {
                    const float r = px[x].red * inv8;
                    const float g = px[x].green * inv8;
                    const float b = px[x].blue * inv8;
                    outFrame.r[rowIdx + x] = r;
                    outFrame.g[rowIdx + x] = g;
                    outFrame.b[rowIdx + x] = b;
                    outFrame.a[rowIdx + x] = px[x].alpha * inv8;
                    outFrame.luma[rowIdx + x] = 0.299f * r + 0.587f * g + 0.114f * b;
                }
            }
        }
    });
}

void OpticalFlowEngine::ExportEffectWorld(
    const PlanarFrame& frame,
    int bitDepth,
    PF_EffectWorld& outWorld)
{
    const int w = std::min(frame.width, static_cast<int>(outWorld.width));
    const int h = std::min(frame.height, static_cast<int>(outWorld.height));
    char* basePtr = reinterpret_cast<char*>(outWorld.data);

    ParallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            char* rowBytes = basePtr + static_cast<ptrdiff_t>(y) * outWorld.rowbytes;
            const size_t rowIdx = static_cast<size_t>(y) * frame.width;

            if (bitDepth == 32) {
                PF_PixelFloat* px = reinterpret_cast<PF_PixelFloat*>(rowBytes);
                for (int x = 0; x < w; ++x) {
                    px[x].red   = frame.r[rowIdx + x];
                    px[x].green = frame.g[rowIdx + x];
                    px[x].blue  = frame.b[rowIdx + x];
                    px[x].alpha = std::clamp(frame.a[rowIdx + x], 0.0f, 1.0f);
                }
            } else if (bitDepth == 16) {
                PF_Pixel16* px = reinterpret_cast<PF_Pixel16*>(rowBytes);
                constexpr float max16 = static_cast<float>(PF_MAX_CHAN16);
                for (int x = 0; x < w; ++x) {
                    px[x].red   = static_cast<A_u_short>(std::clamp(frame.r[rowIdx + x], 0.0f, 1.0f) * max16 + 0.5f);
                    px[x].green = static_cast<A_u_short>(std::clamp(frame.g[rowIdx + x], 0.0f, 1.0f) * max16 + 0.5f);
                    px[x].blue  = static_cast<A_u_short>(std::clamp(frame.b[rowIdx + x], 0.0f, 1.0f) * max16 + 0.5f);
                    px[x].alpha = static_cast<A_u_short>(std::clamp(frame.a[rowIdx + x], 0.0f, 1.0f) * max16 + 0.5f);
                }
            } else {
                PF_Pixel8* px = reinterpret_cast<PF_Pixel8*>(rowBytes);
                for (int x = 0; x < w; ++x) {
                    px[x].red   = static_cast<A_u_char>(std::clamp(frame.r[rowIdx + x], 0.0f, 1.0f) * 255.0f + 0.5f);
                    px[x].green = static_cast<A_u_char>(std::clamp(frame.g[rowIdx + x], 0.0f, 1.0f) * 255.0f + 0.5f);
                    px[x].blue  = static_cast<A_u_char>(std::clamp(frame.b[rowIdx + x], 0.0f, 1.0f) * 255.0f + 0.5f);
                    px[x].alpha = static_cast<A_u_char>(std::clamp(frame.a[rowIdx + x], 0.0f, 1.0f) * 255.0f + 0.5f);
                }
            }
        }
    });
}

namespace {
// Normalised channel values, exactly as ImportEffectWorld computes them
inline void ReadNormalized(const char* row, int x, int bitDepth, float& r, float& g, float& b, float& a)
{
    if (bitDepth == 32) {
        const PF_PixelFloat& p = reinterpret_cast<const PF_PixelFloat*>(row)[x];
        r = p.red; g = p.green; b = p.blue; a = p.alpha;
    } else if (bitDepth == 16) {
        constexpr float inv16 = 1.0f / static_cast<float>(PF_MAX_CHAN16);
        const PF_Pixel16& p = reinterpret_cast<const PF_Pixel16*>(row)[x];
        r = p.red * inv16; g = p.green * inv16; b = p.blue * inv16; a = p.alpha * inv16;
    } else {
        constexpr float inv8 = 1.0f / 255.0f;
        const PF_Pixel8& p = reinterpret_cast<const PF_Pixel8*>(row)[x];
        r = p.red * inv8; g = p.green * inv8; b = p.blue * inv8; a = p.alpha * inv8;
    }
}

inline uint8_t ToByte(float v)
{
    return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}
} // namespace

void OpticalFlowEngine::WorldToBgr8(const PF_EffectWorld& world, int bitDepth, uint8_t* bgr)
{
    const int w = world.width;
    const char* basePtr = reinterpret_cast<const char*>(world.data);
    ParallelForRows(world.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const char* row = basePtr + static_cast<ptrdiff_t>(y) * world.rowbytes;
            uint8_t* out = bgr + static_cast<size_t>(y) * w * 3;
            for (int x = 0; x < w; ++x) {
                float r, g, b, a;
                ReadNormalized(row, x, bitDepth, r, g, b, a);
                out[x * 3 + 0] = ToByte(b);
                out[x * 3 + 1] = ToByte(g);
                out[x * 3 + 2] = ToByte(r);
            }
        }
    });
}

void OpticalFlowEngine::ExportBgr8WithAlpha(const uint8_t* bgr, int width, int height,
                                            const PF_EffectWorld& alpha0, const PF_EffectWorld& alpha1, float t,
                                            int bitDepth, PF_EffectWorld& outWorld)
{
    const int w = std::min(width, static_cast<int>(outWorld.width));
    const int h = std::min(height, static_cast<int>(outWorld.height));
    const char* base0 = reinterpret_cast<const char*>(alpha0.data);
    const char* base1 = reinterpret_cast<const char*>(alpha1.data);
    char* basePtr = reinterpret_cast<char*>(outWorld.data);
    constexpr float inv255 = 1.0f / 255.0f;
    ParallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const char* row0 = base0 + static_cast<ptrdiff_t>(y) * alpha0.rowbytes;
            const char* row1 = base1 + static_cast<ptrdiff_t>(y) * alpha1.rowbytes;
            char* rowOut = basePtr + static_cast<ptrdiff_t>(y) * outWorld.rowbytes;
            const uint8_t* in = bgr + static_cast<size_t>(y) * width * 3;
            for (int x = 0; x < w; ++x) {
                float r0, g0, b0, a0, r1, g1, b1, a1;
                ReadNormalized(row0, x, bitDepth, r0, g0, b0, a0);
                ReadNormalized(row1, x, bitDepth, r1, g1, b1, a1);
                const float r = in[x * 3 + 2] * inv255;
                const float g = in[x * 3 + 1] * inv255;
                const float b = in[x * 3 + 0] * inv255;
                const float a = a0 * (1.0f - t) + a1 * t;
                // Same conversions as ExportEffectWorld
                if (bitDepth == 32) {
                    PF_PixelFloat& p = reinterpret_cast<PF_PixelFloat*>(rowOut)[x];
                    p.red = r; p.green = g; p.blue = b; p.alpha = std::clamp(a, 0.0f, 1.0f);
                } else if (bitDepth == 16) {
                    constexpr float max16 = static_cast<float>(PF_MAX_CHAN16);
                    PF_Pixel16& p = reinterpret_cast<PF_Pixel16*>(rowOut)[x];
                    p.red   = static_cast<A_u_short>(std::clamp(r, 0.0f, 1.0f) * max16 + 0.5f);
                    p.green = static_cast<A_u_short>(std::clamp(g, 0.0f, 1.0f) * max16 + 0.5f);
                    p.blue  = static_cast<A_u_short>(std::clamp(b, 0.0f, 1.0f) * max16 + 0.5f);
                    p.alpha = static_cast<A_u_short>(std::clamp(a, 0.0f, 1.0f) * max16 + 0.5f);
                } else {
                    PF_Pixel8& p = reinterpret_cast<PF_Pixel8*>(rowOut)[x];
                    p.red   = static_cast<A_u_char>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f);
                    p.green = static_cast<A_u_char>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
                    p.blue  = static_cast<A_u_char>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f);
                    p.alpha = static_cast<A_u_char>(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
                }
            }
        }
    });
}

void OpticalFlowEngine::BlendFramesLinear(
    const PlanarFrame& f0,
    const PlanarFrame& f1,
    float alpha,
    PlanarFrame& outFrame)
{
    const int w = std::min(f0.width, f1.width);
    const int h = std::min(f0.height, f1.height);
    outFrame.Allocate(w, h);
    const float w1 = std::clamp(alpha, 0.0f, 1.0f);
    const float w0 = 1.0f - w1;

    ParallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const size_t row0   = static_cast<size_t>(y) * f0.width;
            const size_t row1   = static_cast<size_t>(y) * f1.width;
            const size_t rowOut = static_cast<size_t>(y) * w;
            for (int x = 0; x < w; ++x) {
                outFrame.r[rowOut + x] = f0.r[row0 + x] * w0 + f1.r[row1 + x] * w1;
                outFrame.g[rowOut + x] = f0.g[row0 + x] * w0 + f1.g[row1 + x] * w1;
                outFrame.b[rowOut + x] = f0.b[row0 + x] * w0 + f1.b[row1 + x] * w1;
                outFrame.a[rowOut + x] = f0.a[row0 + x] * w0 + f1.a[row1 + x] * w1;
            }
        }
    });
}

void OpticalFlowEngine::InterpolateOpticalFlow(
    const PlanarFrame& f0,
    const PlanarFrame& f1,
    float alpha,
    int qualityMode,
    PlanarFrame& outFrame)
{
    if (f0.width != f1.width || f0.height != f1.height) {
        // Mismatched checkouts (e.g. different layer bounds): per-pixel indexing below
        // assumes a shared stride, so fall back to a plain cross-blend.
        BlendFramesLinear(f0, f1, alpha, outFrame);
        return;
    }
    const int w = f0.width;
    const int h = f0.height;
    outFrame.Allocate(w, h);

    const float t = std::clamp(alpha, 0.0f, 1.0f);
    if (t <= 0.001f) {
        outFrame = f0;
        return;
    }
    if (t >= 0.999f) {
        outFrame = f1;
        return;
    }

    GrayImage g0, g1;
    g0.w = w; g0.h = h; g0.data.assign(f0.luma.begin(), f0.luma.begin() + static_cast<size_t>(w) * h);
    g1.w = w; g1.h = h; g1.data.assign(f1.luma.begin(), f1.luma.begin() + static_cast<size_t>(w) * h);

    // Bidirectional DIS optical flow: F_{0->1} and F_{1->0}
    const FlowField flow01 = ComputePyramidalDISFlow(g0, g1, qualityMode);
    const FlowField flow10 = ComputePyramidalDISFlow(g1, g0, qualityMode);

    // Static-region gate: where the two source frames are (locally) identical there is no
    // motion to compensate, but DIS still returns small spurious vectors in flat / gradient
    // areas, and warping 8-bit banding along them produces ring-shaped shimmer. Build a
    // local-max map of the temporal luma difference (separable max filter, radius kGateR)
    // and fade from a plain zero-motion blend to the flow result as real change appears.
    constexpr int   kGateR    = 3;
    constexpr float kGateLow  = 1.5f / 255.0f;
    constexpr float kGateHigh = 6.0f / 255.0f;
    std::vector<float> tdiff(static_cast<size_t>(w) * h);
    std::vector<float> tmaxH(static_cast<size_t>(w) * h);
    std::vector<float> tmax(static_cast<size_t>(w) * h);
    ParallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const size_t row = static_cast<size_t>(y) * w;
            for (int x = 0; x < w; ++x) {
                tdiff[row + x] = std::abs(g0.data[row + x] - g1.data[row + x]);
            }
            for (int x = 0; x < w; ++x) {
                float m = 0.0f;
                for (int k = std::max(0, x - kGateR); k <= std::min(w - 1, x + kGateR); ++k) {
                    m = std::max(m, tdiff[row + k]);
                }
                tmaxH[row + x] = m;
            }
        }
    });
    ParallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const int ky0 = std::max(0, y - kGateR);
            const int ky1 = std::min(h - 1, y + kGateR);
            for (int x = 0; x < w; ++x) {
                float m = 0.0f;
                for (int k = ky0; k <= ky1; ++k) {
                    m = std::max(m, tmaxH[static_cast<size_t>(k) * w + x]);
                }
                tmax[static_cast<size_t>(y) * w + x] = m;
            }
        }
    });

    // Forward-Backward consistency occlusion-aware synthesis
    ParallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const size_t rowIdx = static_cast<size_t>(y) * w;
            for (int x = 0; x < w; ++x) {
                const size_t idx = rowIdx + x;
                const float u01 = flow01.u[idx];
                const float v01 = flow01.v[idx];
                const float u10 = flow10.u[idx];
                const float v10 = flow10.v[idx];

                // Check forward-backward cycle error to detect occlusions & disocclusions
                const int fx1 = std::clamp(static_cast<int>(std::lround(x + u01)), 0, w - 1);
                const int fy1 = std::clamp(static_cast<int>(std::lround(y + v01)), 0, h - 1);
                const size_t idxF = static_cast<size_t>(fy1) * w + fx1;
                const float err0 = std::hypot(u01 + flow10.u[idxF], v01 + flow10.v[idxF]);

                const int bx0 = std::clamp(static_cast<int>(std::lround(x + u10)), 0, w - 1);
                const int by0 = std::clamp(static_cast<int>(std::lround(y + v10)), 0, h - 1);
                const size_t idxB = static_cast<size_t>(by0) * w + bx0;
                const float err1 = std::hypot(u10 + flow01.u[idxB], v10 + flow01.v[idxB]);

                // Symmetric intermediate motion field estimate at time t
                const float vx0 = (1.0f - t) * u01 - t * u10;
                const float vy0 = (1.0f - t) * v01 - t * v10;

                float r0, g0c, b0, a0;
                float r1, g1c, b1, a1;
                SamplePlanarBilinear(f0, x - t * vx0, y - t * vy0, r0, g0c, b0, a0);
                SamplePlanarBilinear(f1, x + (1.0f - t) * vx0, y + (1.0f - t) * vy0, r1, g1c, b1, a1);

                // Occlusion-aware blending weights
                const float occScale = 0.18f;
                const float conf0 = std::exp(-err0 * err0 * occScale);
                const float conf1 = std::exp(-err1 * err1 * occScale);

                float w0 = (1.0f - t) * (0.05f + 0.95f * conf0);
                float w1 = t * (0.05f + 0.95f * conf1);
                const float wSum = w0 + w1;
                w0 /= wSum;
                w1 /= wSum;

                const float flowR = r0 * w0 + r1 * w1;
                const float flowG = g0c * w0 + g1c * w1;
                const float flowB = b0 * w0 + b1 * w1;
                const float flowA = a0 * w0 + a1 * w1;

                // Zero-motion blend at this pixel (exact for static content)
                const float sR = f0.r[idx] * (1.0f - t) + f1.r[idx] * t;
                const float sG = f0.g[idx] * (1.0f - t) + f1.g[idx] * t;
                const float sB = f0.b[idx] * (1.0f - t) + f1.b[idx] * t;
                const float sA = f0.a[idx] * (1.0f - t) + f1.a[idx] * t;

                float motion = (tmax[idx] - kGateLow) / (kGateHigh - kGateLow);
                motion = std::clamp(motion, 0.0f, 1.0f);
                motion = motion * motion * (3.0f - 2.0f * motion); // smoothstep

                outFrame.r[idx] = sR + (flowR - sR) * motion;
                outFrame.g[idx] = sG + (flowG - sG) * motion;
                outFrame.b[idx] = sB + (flowB - sB) * motion;
                outFrame.a[idx] = sA + (flowA - sA) * motion;
            }
        }
    });
}

void OpticalFlowEngine::AccumulateMotionBlur(
    const std::vector<PlanarFrame>& subFrames,
    const std::vector<float>& weights,
    PlanarFrame& outFrame)
{
    if (subFrames.empty() || weights.size() != subFrames.size()) {
        return;
    }
    const int w = subFrames[0].width;
    const int h = subFrames[0].height;
    // Only frames of the same size contribute; their weights are renormalised to sum to 1.
    std::vector<const PlanarFrame*> used;
    std::vector<float> wts;
    float total = 0.0f;
    for (size_t i = 0; i < subFrames.size(); ++i) {
        if (subFrames[i].width == w && subFrames[i].height == h && weights[i] > 0.0f) {
            used.push_back(&subFrames[i]);
            wts.push_back(weights[i]);
            total += weights[i];
        }
    }
    if (used.size() <= 1 || total <= 0.0f) {
        outFrame = subFrames[0];
        return;
    }
    for (float& wt : wts) {
        wt /= total;
    }

    outFrame.Allocate(w, h);
    ParallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const size_t row = static_cast<size_t>(y) * w;
            for (int x = 0; x < w; ++x) {
                const size_t i = row + x;
                float sr = 0.0f, sg = 0.0f, sb = 0.0f, sa = 0.0f;
                for (size_t k = 0; k < used.size(); ++k) {
                    const float wt = wts[k];
                    sr += used[k]->r[i] * wt;
                    sg += used[k]->g[i] * wt;
                    sb += used[k]->b[i] * wt;
                    sa += used[k]->a[i] * wt;
                }
                outFrame.r[i] = sr;
                outFrame.g[i] = sg;
                outFrame.b[i] = sb;
                outFrame.a[i] = sa;
            }
        }
    });
}

} // namespace dragspeed
