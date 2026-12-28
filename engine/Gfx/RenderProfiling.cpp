#include "RenderProfiling.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace Hephaestus {

const char* GpuPassName(GpuPass pass)
{
    switch (pass) {
    case GpuPass::IdPicking: return "idPicking";
    case GpuPass::DirectionalShadow: return "directionalShadow";
    case GpuPass::OutlineMask: return "outlineMask";
    case GpuPass::CameraViews: return "cameraViews";
    case GpuPass::ProbeScene: return "probeScene";
    case GpuPass::LocalShadows: return "localShadows";
    case GpuPass::ProbeGI: return "probeGI";
    case GpuPass::MainScene: return "mainScene";
    case GpuPass::MotionVectors: return "motionVectors";
    case GpuPass::Temporal: return "temporal";
    case GpuPass::Upscaling: return "upscaling";
    case GpuPass::PostEffects: return "postEffects";
    case GpuPass::Bloom: return "bloom";
    case GpuPass::ToneMap: return "toneMap";
    case GpuPass::Overlays: return "overlays";
    case GpuPass::Capture: return "capture";
    case GpuPass::Count: break;
    }
    return "unknown";
}

FrameSample& FrameSampleHistory::Push(const FrameSample& sample)
{
    if (m_samples.empty()) m_samples.resize(kCapacity);
    FrameSample& slot = m_samples[sample.frame % kCapacity];
    slot = sample;
    return slot;
}

FrameSample* FrameSampleHistory::Find(uint64_t frame)
{
    if (m_samples.empty() || frame == 0) return nullptr;
    FrameSample& slot = m_samples[frame % kCapacity];
    return slot.frame == frame ? &slot : nullptr;
}

const FrameSample* FrameSampleHistory::Find(uint64_t frame) const
{
    return const_cast<FrameSampleHistory*>(this)->Find(frame);
}

std::vector<FrameSample> FrameSampleHistory::Collect(uint64_t first, uint64_t count) const
{
    std::vector<FrameSample> out;
    if (m_samples.empty()) return out;
    out.reserve(static_cast<size_t>(std::min<uint64_t>(count, kCapacity)));
    for (uint64_t frame = first; frame < first + count; ++frame) {
        const FrameSample& slot = m_samples[frame % kCapacity];
        if (frame != 0 && slot.frame == frame) out.push_back(slot);
    }
    return out;
}

TimeSummary SummarizeTimes(std::vector<float> values)
{
    values.erase(std::remove_if(values.begin(), values.end(), [](float v) { return !(v >= 0.0f); }), values.end());
    TimeSummary s;
    s.count = values.size();
    if (values.empty()) return s;
    std::sort(values.begin(), values.end());
    // Nearest rank: the smallest value with at least p of the samples at or below it.
    auto rank = [&](double p) {
        const size_t index = static_cast<size_t>(std::ceil(p * static_cast<double>(values.size())));
        return static_cast<double>(values[std::clamp<size_t>(index, 1, values.size()) - 1]);
    };
    s.mean = std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(values.size());
    s.median = rank(0.5);
    s.p95 = rank(0.95);
    s.p99 = rank(0.99);
    s.min = values.front();
    s.max = values.back();
    return s;
}

RenderCommandCounters& CommandCounters()
{
    thread_local RenderCommandCounters counters;
    return counters;
}

void RenderCost::Add(uint64_t ns, uint64_t items)
{
    count.fetch_add(items, std::memory_order_relaxed);
    nanoseconds.fetch_add(ns, std::memory_order_relaxed);
    uint64_t previous = maxNanoseconds.load(std::memory_order_relaxed);
    while (ns > previous && !maxNanoseconds.compare_exchange_weak(previous, ns, std::memory_order_relaxed)) {
    }
}

RenderCosts& Costs()
{
    static RenderCosts costs;
    return costs;
}

ScopedRenderCost::~ScopedRenderCost()
{
    const auto elapsed = std::chrono::steady_clock::now() - m_start;
    m_cost.Add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()));
}

namespace {
template <typename Create>
VkResult CountPipelines(RenderCost& cost, uint32_t count, Create&& create)
{
    const auto start = std::chrono::steady_clock::now();
    const VkResult result = create();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    cost.Add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()), count);
    return result;
}
// One device per process today; the wrappers are the single path every pipeline is created through.
VkDevice g_cacheDevice = VK_NULL_HANDLE;
VkPipelineCache g_defaultCache = VK_NULL_HANDLE;

VkPipelineCache ResolveCache(VkDevice device, VkPipelineCache cache)
{
    return cache != VK_NULL_HANDLE || device != g_cacheDevice ? cache : g_defaultCache;
}

} // namespace

void SetDefaultPipelineCache(VkDevice device, VkPipelineCache cache)
{
    g_cacheDevice = cache != VK_NULL_HANDLE ? device : VK_NULL_HANDLE;
    g_defaultCache = cache;
}

VkResult CreateGraphicsPipelinesCounted(VkDevice device, VkPipelineCache cache, uint32_t count,
                                        const VkGraphicsPipelineCreateInfo* infos,
                                        const VkAllocationCallbacks* allocator, VkPipeline* pipelines)
{
    RenderCosts& costs = Costs();
    constexpr uint32_t kMaxFeedback = 8; // every caller creates one to four at a time
    const VkPipelineCache resolved = ResolveCache(device, cache);
    if (!costs.pipelineFeedback.load(std::memory_order_relaxed) || count > kMaxFeedback || resolved == VK_NULL_HANDLE) {
        return CountPipelines(costs.graphicsPipelines, count, [&] {
            return vkCreateGraphicsPipelines(device, resolved, count, infos, allocator, pipelines);
        });
    }
    // Ask the driver whether each pipeline came from the application's cache; the caller's chain follows ours.
    std::array<VkGraphicsPipelineCreateInfo, kMaxFeedback> chained{};
    std::array<VkPipelineCreationFeedback, kMaxFeedback> feedback{};
    std::array<VkPipelineCreationFeedbackCreateInfo, kMaxFeedback> feedbackInfo{};
    for (uint32_t i = 0; i < count; ++i) {
        feedbackInfo[i] = {VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, infos[i].pNext, &feedback[i], 0,
                           nullptr};
        chained[i] = infos[i];
        chained[i].pNext = &feedbackInfo[i];
    }
    const VkResult result = CountPipelines(costs.graphicsPipelines, count, [&] {
        return vkCreateGraphicsPipelines(device, resolved, count, chained.data(), allocator, pipelines);
    });
    for (uint32_t i = 0; i < count && result == VK_SUCCESS; ++i) {
        if (!(feedback[i].flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT)) continue;
        const bool hit = (feedback[i].flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) != 0;
        (hit ? costs.pipelineCacheHits : costs.pipelineCacheMisses).fetch_add(1, std::memory_order_relaxed);
    }
    return result;
}

VkResult CreateShaderModuleCounted(VkDevice device, const VkShaderModuleCreateInfo* info,
                                   const VkAllocationCallbacks* allocator, VkShaderModule* module)
{
    return CountPipelines(Costs().shaderModules, 1, [&] { return vkCreateShaderModule(device, info, allocator, module); });
}

VkResult CreateComputePipelinesCounted(VkDevice device, VkPipelineCache cache, uint32_t count,
                                       const VkComputePipelineCreateInfo* infos,
                                       const VkAllocationCallbacks* allocator, VkPipeline* pipelines)
{
    return CountPipelines(Costs().computePipelines, count, [&] {
        return vkCreateComputePipelines(device, ResolveCache(device, cache), count, infos, allocator, pipelines);
    });
}

bool GpuPassTimer::Init(VkPhysicalDevice physicalDevice, VkDevice device, uint32_t graphicsFamily)
{
    Shutdown();
    uint32_t familyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount, families.data());
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physicalDevice, &props);
    if (graphicsFamily >= familyCount || families[graphicsFamily].timestampValidBits == 0 ||
        props.limits.timestampPeriod <= 0.0f) {
        return false;
    }
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = kMaxImages * kMaxMarks;
    if (vkCreateQueryPool(device, &info, nullptr, &m_pool) != VK_SUCCESS) {
        m_pool = VK_NULL_HANDLE;
        return false;
    }
    m_device = device;
    m_periodNs = props.limits.timestampPeriod;
    m_validBits = families[graphicsFamily].timestampValidBits;
    return true;
}

void GpuPassTimer::Shutdown()
{
    if (m_pool) vkDestroyQueryPool(m_device, m_pool, nullptr);
    m_pool = VK_NULL_HANDLE;
    m_device = VK_NULL_HANDLE;
    m_ranges = {};
    m_recording = nullptr;
}

bool GpuPassTimer::Begin(VkCommandBuffer cmd, uint32_t imageIndex, uint64_t frame, Result& previous)
{
    m_recording = nullptr;
    // shortcut: swapchains with more than kMaxImages images go untimed; raise the limit if one appears.
    if (!m_pool || imageIndex >= kMaxImages) return false;
    ImageRange& range = m_ranges[imageIndex];
    const uint32_t base = imageIndex * kMaxMarks;
    bool have = false;
    if (range.submitted && range.marks >= 2) {
        std::array<uint64_t, kMaxMarks> stamps{};
        // No WAIT flag: the image's fence has signalled, and VK_NOT_READY just drops the sample.
        if (vkGetQueryPoolResults(m_device, m_pool, base, range.marks, sizeof(uint64_t) * range.marks, stamps.data(),
                                  sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            const uint64_t mask = m_validBits >= 64 ? ~0ull : ((1ull << m_validBits) - 1ull);
            auto ms = [&](uint64_t a, uint64_t b) {
                return static_cast<float>(static_cast<double>((b - a) & mask) * m_periodNs / 1.0e6);
            };
            previous = Result{};
            previous.passMs.fill(-1.0f);
            previous.frame = range.frame;
            previous.totalMs = ms(stamps[0], stamps[range.marks - 1]);
            for (uint32_t i = 1; i < range.marks; ++i) {
                float& pass = previous.passMs[static_cast<size_t>(range.passes[i])];
                pass = std::max(pass, 0.0f) + ms(stamps[i - 1], stamps[i]);
            }
            have = true;
        }
    }
    range = ImageRange{};
    range.frame = frame;
    vkCmdResetQueryPool(cmd, m_pool, base, kMaxMarks);
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_pool, base);
    range.marks = 1;
    m_recording = &range;
    m_recordingImage = imageIndex;
    return have;
}

void GpuPassTimer::Mark(VkCommandBuffer cmd, GpuPass pass)
{
    if (!m_recording || m_recording->marks >= kMaxMarks) return;
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_pool,
                        m_recordingImage * kMaxMarks + m_recording->marks);
    m_recording->passes[m_recording->marks++] = pass;
}

void GpuPassTimer::Submitted()
{
    if (m_recording) m_recording->submitted = true;
    m_recording = nullptr;
}

} // namespace Hephaestus
