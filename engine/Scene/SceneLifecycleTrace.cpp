#include "SceneLifecycleTrace.h"

#include <chrono>
#include <cstdio>
#include <iostream>

namespace Hephaestus {
namespace {
thread_local SceneLifecycleTrace* t_active = nullptr;
thread_local SceneLifecycleTrace::Report t_last;

double MsBetween(int64_t startNs, int64_t endNs)
{
    return static_cast<double>(endNs - startNs) / 1.0e6;
}

template <typename T>
void Accumulate(std::vector<std::pair<std::string, T>>& entries, const std::string& name, T value)
{
    for (auto& entry : entries) {
        if (entry.first == name) {
            entry.second += value;
            return;
        }
    }
    entries.emplace_back(name, value);
}
} // namespace

int64_t SceneLifecycleNowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

double SceneLifecycleTrace::Report::StageMs(const std::string& name) const
{
    for (const auto& [stage, ms] : stages) {
        if (stage == name) return ms;
    }
    return 0.0;
}

std::string SceneLifecycleTrace::Report::Format() const
{
    std::string line = "[SceneLifecycle] " + operation;
    if (!subject.empty()) line += " '" + subject + "'";
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), " %.2f ms:", totalMs);
    line += buffer;
    double claimed = 0.0;
    for (const auto& [stage, ms] : stages) {
        std::snprintf(buffer, sizeof(buffer), " %s=%.2f", stage.c_str(), ms);
        line += buffer;
        claimed += ms;
    }
    std::snprintf(buffer, sizeof(buffer), " other=%.2f", totalMs - claimed);
    line += buffer;
    for (const auto& [name, count] : counts) {
        line += " " + name + "#" + std::to_string(count);
    }
    return line;
}

SceneLifecycleTrace::SceneLifecycleTrace(std::string operation, std::string subject)
    : m_outer(t_active), m_startTicks(SceneLifecycleNowNs())
{
    m_report.operation = std::move(operation);
    m_report.subject = std::move(subject);
    t_active = this;
}

SceneLifecycleTrace::~SceneLifecycleTrace()
{
    m_report.totalMs = MsBetween(m_startTicks, SceneLifecycleNowNs());
    t_active = m_outer;
    if (m_outer) {
        // Nested: the outer trace owns the timeline; keep the detail, drop the inner total.
        for (const auto& [stage, ms] : m_report.stages) Accumulate(m_outer->m_report.stages, stage, ms);
        for (const auto& [name, count] : m_report.counts) Accumulate(m_outer->m_report.counts, name, count);
        return;
    }
    std::cout << m_report.Format() << std::endl;
    t_last = std::move(m_report);
}

void SceneLifecycleTrace::SetSubject(std::string subject)
{
    m_report.subject = std::move(subject);
}

bool SceneLifecycleTrace::Active()
{
    return t_active != nullptr;
}

void SceneLifecycleTrace::AddStage(const char* name, double ms)
{
    if (t_active) Accumulate(t_active->m_report.stages, std::string(name), ms);
}

void SceneLifecycleTrace::AddCount(const char* name, uint64_t count)
{
    if (t_active) Accumulate(t_active->m_report.counts, std::string(name), count);
}

const SceneLifecycleTrace::Report& SceneLifecycleTrace::Last()
{
    return t_last;
}

SceneLifecycleStage::SceneLifecycleStage(const char* name)
    : m_name(name), m_startTicks(t_active ? SceneLifecycleNowNs() : 0)
{
}

SceneLifecycleStage::~SceneLifecycleStage()
{
    if (t_active && m_startTicks != 0) SceneLifecycleTrace::AddStage(m_name, MsBetween(m_startTicks, SceneLifecycleNowNs()));
}

} // namespace Hephaestus
