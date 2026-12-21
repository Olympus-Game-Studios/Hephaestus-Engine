#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Hephaestus {

/**
 * Stage timings of one scene lifecycle operation (open, reload, Play start and stop).
 * A host opens a trace around the operation; code it calls adds named stages with
 * SceneLifecycleStage or AddStage. Stages with the same name accumulate. Time inside
 * the trace that no stage claims is reported as "other". When the outermost trace on
 * a thread ends it logs one "[SceneLifecycle]" line; a nested trace folds its stages
 * into the outer one. Without an active trace the stage calls do nothing.
 */
class SceneLifecycleTrace {
public:
    struct Report {
        std::string operation;
        std::string subject;
        double totalMs = 0.0;
        std::vector<std::pair<std::string, double>> stages;     ///< in first-seen order
        std::vector<std::pair<std::string, uint64_t>> counts;
        double StageMs(const std::string& name) const;
        std::string Format() const;
    };

    SceneLifecycleTrace(std::string operation, std::string subject = {});
    ~SceneLifecycleTrace();
    SceneLifecycleTrace(const SceneLifecycleTrace&) = delete;
    SceneLifecycleTrace& operator=(const SceneLifecycleTrace&) = delete;

    void SetSubject(std::string subject);

    static bool Active();
    static void AddStage(const char* name, double ms);
    static void AddCount(const char* name, uint64_t count);
    /// The last outermost trace that ended on this thread.
    static const Report& Last();

private:
    SceneLifecycleTrace* m_outer = nullptr;
    Report m_report;
    int64_t m_startTicks = 0;
};

/// Adds the duration of a scope to the active trace as the named stage.
class SceneLifecycleStage {
public:
    explicit SceneLifecycleStage(const char* name);
    ~SceneLifecycleStage();
    SceneLifecycleStage(const SceneLifecycleStage&) = delete;
    SceneLifecycleStage& operator=(const SceneLifecycleStage&) = delete;

private:
    const char* m_name;
    int64_t m_startTicks;
};

/// Monotonic clock in nanoseconds, for code that accumulates many short intervals itself.
int64_t SceneLifecycleNowNs();

} // namespace Hephaestus
