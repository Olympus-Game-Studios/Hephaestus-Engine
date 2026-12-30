#include "FrameBenchmark.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <sstream>

namespace Hephaestus {

FrameTimeSummary SummarizeFrameTimes(std::vector<double> intervalsMs)
{
    FrameTimeSummary s;
    s.frames = intervalsMs.size();
    if (intervalsMs.empty()) return s;
    std::sort(intervalsMs.begin(), intervalsMs.end());
    const auto at = [&](double fraction) {
        const size_t index = static_cast<size_t>(std::ceil(fraction * static_cast<double>(intervalsMs.size()))) - 1;
        return intervalsMs[std::min(index, intervalsMs.size() - 1)];
    };
    s.meanMs = std::accumulate(intervalsMs.begin(), intervalsMs.end(), 0.0) / static_cast<double>(s.frames);
    s.p50Ms = at(0.50);
    s.p95Ms = at(0.95);
    s.p99Ms = at(0.99);
    s.maxMs = intervalsMs.back();
    const auto lowFps = [&](double fraction) {
        const size_t count = std::max<size_t>(1, static_cast<size_t>(static_cast<double>(s.frames) * fraction));
        const double slowest = std::accumulate(intervalsMs.end() - static_cast<std::ptrdiff_t>(count), intervalsMs.end(), 0.0);
        return slowest > 0.0 ? 1000.0 * static_cast<double>(count) / slowest : 0.0;
    };
    s.onePercentLowFps = lowFps(0.01);
    s.pointOnePercentLowFps = lowFps(0.001);
    s.hitches = static_cast<size_t>(std::count_if(intervalsMs.begin(), intervalsMs.end(),
                                                  [&](double ms) { return ms > 2.0 * s.p50Ms; }));
    return s;
}

bool FrameBenchmark::Begin(const Options& options, std::string& outError)
{
    m_options = options;
    std::error_code ec;
    if (options.csvPath.has_parent_path()) std::filesystem::create_directories(options.csvPath.parent_path(), ec);
    m_csv.open(options.csvPath, std::ios::trunc);
    if (!m_csv) {
        outError = "Cannot write " + options.csvPath.string();
        return false;
    }
    m_csv << "frame,gameTime,frameIntervalMs,cpuWaitMs,cpuRenderMs,cpuPresentMs,sceneSyncMs,drawCalls,triangles,meshesCulled,"
             "pointLights,spotLights,lightsDropped,localShadowTiles,gpuMemoryMB,meshesReduced,trianglesSaved,shadowTilesCached,sceneWidth,sceneHeight,gpuFrame,gpuTotalMs";
    for (size_t i = 0; i < kGpuPassCount; ++i) m_csv << ',' << GpuPassName(static_cast<GpuPass>(i)) << "Ms";
    m_csv << '\n';
    m_active = true;
    return true;
}

bool FrameBenchmark::Record(const FrameSample& s, const FrameSample* gpu, float gameDelta)
{
    if (!m_active) return false;
    ++m_frame;
    m_gameTime += gameDelta;
    const float cpuRenderMs = s.cpuPrepareMs + s.cpuRecordMs;
    const bool timed = gpu && gpu->gpuFrameMs >= 0.0f;
    // The first frames carry loading and first-use pipeline work; they are written but kept out of the summary.
    if (m_pendingCut && s.frameIntervalMs > 0.0f) m_cutIntervals.push_back(s.frameIntervalMs); // the frame that showed the new shot
    m_pendingCut = false;
    if (m_frame > 3) {
        if (s.frameIntervalMs > 0.0f) m_intervals.push_back(s.frameIntervalMs);
        m_cpuRender += cpuRenderMs;
        m_cpuWait += s.cpuWaitMs;
        m_cpuPresent += s.cpuSubmitMs;
        m_triangles += static_cast<double>(s.indexedTriangles);
        m_trianglesSaved += static_cast<double>(s.trianglesSaved);
        m_drawCalls += s.draws;
        if (timed) {
            m_gpuTotal += gpu->gpuFrameMs;
            ++m_gpuSamples;
        }
    }
    m_csv << m_frame << ',' << m_gameTime << ',' << s.frameIntervalMs << ',' << s.cpuWaitMs << ',' << cpuRenderMs << ','
          << s.cpuSubmitMs << ',' << s.sceneSyncMs << ',' << s.draws << ',' << s.indexedTriangles << ','
          << s.visibilityCulled << ',' << s.pointLights << ',' << s.spotLights << ',' << s.lightsDropped << ','
          << s.localShadowTiles << ',' << static_cast<double>(s.vmaBytes) / (1024.0 * 1024.0) << ',' << s.meshesReduced << ',' << s.trianglesSaved << ','
          << s.localShadowTilesCached << ','
          << s.sceneWidth << ',' << s.sceneHeight << ',';
    if (timed) m_csv << gpu->frame << ',' << gpu->gpuFrameMs;
    else m_csv << ',';
    for (size_t i = 0; i < kGpuPassCount; ++i) {
        m_csv << ',';
        if (timed && gpu->gpuPassMs[i] >= 0.0f) m_csv << gpu->gpuPassMs[i];
    }
    m_csv << '\n';
    return m_gameTime < m_options.seconds;
}

void FrameBenchmark::NoteCinematic(double audioDrift, bool cut)
{
    if (!m_active) return;
    ++m_cinematicFrames;
    m_maxAudioDrift = std::max(m_maxAudioDrift, std::fabs(audioDrift));
    m_audioDrifts.push_back(std::fabs(audioDrift));
    if (cut) {
        ++m_cinematicCuts;
        m_pendingCut = true;
    }
}

std::string FrameBenchmark::Finish(const std::string& description)
{
    if (!m_active) return {};
    m_active = false;
    m_csv.close();
    const FrameTimeSummary f = SummarizeFrameTimes(m_intervals);
    const double n = f.frames > 0 ? static_cast<double>(f.frames) : 1.0;
    std::ostringstream out;
    out << std::fixed << std::setprecision(2);
    out << "Benchmark: " << description << "\n"
        << "  mode: " << (m_options.fixedStep > 0.0f ? "fixed step" : "real time") << ", " << m_frame << " frames, "
        << m_gameTime << " s of game time\n"
        << "  frame interval ms: mean " << f.meanMs << ", p50 " << f.p50Ms << ", p95 " << f.p95Ms << ", p99 "
        << f.p99Ms << ", max " << f.maxMs << "\n"
        << "  1% low " << f.onePercentLowFps << " fps, 0.1% low " << f.pointOnePercentLowFps << " fps, "
        << f.hitches << " hitches (over twice the median)\n"
        << "  CPU ms: record " << m_cpuRender / n << ", wait " << m_cpuWait / n << ", present " << m_cpuPresent / n << "\n"
        << "  GPU ms: " << (m_gpuSamples ? m_gpuTotal / static_cast<double>(m_gpuSamples) : 0.0)
        << (m_gpuSamples ? "" : " (no timestamps)") << "\n"
        << "  scene: " << std::setprecision(0) << m_drawCalls / n << " draws, " << m_triangles / n << " triangles, "
        << m_trianglesSaved / n << " left out by automatic levels\n" << std::setprecision(2);
    if (m_cinematicFrames > 0) {
        // Real-time playback test: does the picture keep to the music, and do cuts land without a stall?
        const double worstCut = m_cutIntervals.empty() ? 0.0 : *std::max_element(m_cutIntervals.begin(), m_cutIntervals.end());
        std::vector<double> drifts = m_audioDrifts;
        std::sort(drifts.begin(), drifts.end());
        const double p95 = drifts.empty() ? 0.0 : drifts[std::min(drifts.size() - 1, drifts.size() * 95 / 100)];
        out << "  cinematic: " << m_cinematicFrames << " frames, audio drift p95 " << p95 * 1000.0 << " ms, largest "
            << m_maxAudioDrift * 1000.0 << " ms, "
            << m_cinematicCuts << " camera cuts, slowest frame at a cut " << worstCut << " ms\n";
    }
    out << "  rows: " << m_options.csvPath.string() << "\n";
    std::ofstream summary(m_options.csvPath.string() + ".summary.txt", std::ios::trunc);
    summary << out.str();
    std::cout << out.str();
    return out.str();
}

} // namespace Hephaestus
