#pragma once

#include "RenderProfiling.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace Hephaestus {

// Frame-time figures for a run: the interval between frames as the player saw them.
struct FrameTimeSummary {
    size_t frames = 0;
    double meanMs = 0.0;
    double p50Ms = 0.0;
    double p95Ms = 0.0;
    double p99Ms = 0.0;
    double maxMs = 0.0;
    double onePercentLowFps = 0.0;    // frames per second over the slowest 1% of frames
    double pointOnePercentLowFps = 0.0;
    size_t hitches = 0;               // frames over twice the median
};

FrameTimeSummary SummarizeFrameTimes(std::vector<double> intervalsMs);

// Records one row per rendered frame to a CSV and summarises it when the run ends. A fixed step makes the game
// advance the same amount each frame however long it takes (a cost benchmark); without one the game runs on the
// wall clock as a player sees it (a playback test).
class FrameBenchmark {
public:
    struct Options {
        std::filesystem::path csvPath;
        double seconds = 30.0;   // of game time
        float fixedStep = 0.0f;  // seconds per frame; 0 runs in real time
    };

    bool Begin(const Options& options, std::string& outError);
    bool Active() const { return m_active; }
    // The delta the game should advance this frame.
    float GameDelta(float wallDelta) const { return m_options.fixedStep > 0.0f ? m_options.fixedStep : wallDelta; }
    // After RenderFrame: the frame's sample, and the newest one whose GPU times are known (null: none yet). GPU times
    // arrive a few frames late, so a row's belong to gpuFrame. Returns false once the run's game time is used up.
    bool Record(const FrameSample& frame, const FrameSample* gpu, float gameDelta);
    // Real-time cinematic playback: a frame in a cinematic, its audio drift (seconds) and whether its camera cut.
    void NoteCinematic(double audioDrift, bool cut);
    // Writes the summary to the log and beside the CSV (<csv>.summary.txt); returns it as text.
    std::string Finish(const std::string& description);

private:
    Options m_options;
    std::ofstream m_csv;
    bool m_active = false;
    double m_gameTime = 0.0;
    size_t m_frame = 0;
    std::vector<double> m_intervals;
    double m_gpuTotal = 0.0, m_cpuRender = 0.0, m_cpuWait = 0.0, m_cpuPresent = 0.0;
    double m_triangles = 0.0, m_trianglesSaved = 0.0, m_drawCalls = 0.0;
    size_t m_gpuSamples = 0;
    size_t m_cinematicFrames = 0, m_cinematicCuts = 0;
    double m_maxAudioDrift = 0.0;
    std::vector<double> m_audioDrifts; // every cinematic frame's, for the 95th percentile
    bool m_pendingCut = false;
    std::vector<double> m_cutIntervals; // frame interval at each cut (a cut must not stall)
};

} // namespace Hephaestus
