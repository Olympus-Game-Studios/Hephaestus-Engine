#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <vector>

namespace Hephaestus {

/// GPU work the frame renderer times with timestamp queries. A pass that did not run this frame reports no time.
enum class GpuPass : uint8_t {
    IdPicking,
    DirectionalShadow,
    ProbeScene,      ///< probe ray-query acceleration structures and scene trace
    LocalShadows,
    ProbeGI,
    OutlineMask,     ///< editor: selected meshes' depth (only when something is outlined)
    MainScene,
    MotionVectors,   ///< what moves by itself, for temporal accumulation, FSR 3.1 and motion blur (only when they run)
    Temporal,        ///< temporal accumulation, or keeping the frame for screen-space reflections (only when they run)
    Upscaling,       ///< FSR 1 or 3.1 (the engine's own upscaler is part of Temporal)
    PostEffects,     ///< depth of field and motion blur
    Bloom,
    ToneMap,
    Overlays,        ///< editor grid, billboards, outlines, gizmos and runtime HUI
    CameraViews,     ///< editor camera previews, every pass of theirs
    Capture,
    Count
};
const char* GpuPassName(GpuPass pass);
constexpr size_t kGpuPassCount = static_cast<size_t>(GpuPass::Count);

/// One rendered frame. CPU fields are known when RenderFrame returns; GPU fields arrive a few frames later.
struct FrameSample {
    uint64_t frame = 0;
    float cpuFrameMs = 0.0f;      ///< whole RenderFrame call
    float cpuWaitMs = 0.0f;       ///< fences, image acquire and pick readback
    float cpuPrepareMs = 0.0f;    ///< uniforms, lights, environment and probe preparation
    float cpuRecordMs = 0.0f;     ///< command recording, including scene traversal
    float cpuSubmitMs = 0.0f;     ///< queue submit and present
    float frameIntervalMs = 0.0f; ///< time between this frame's pacing point and the previous one
    float gpuFrameMs = -1.0f;     ///< first to last timestamp, negative until known
    std::array<float, kGpuPassCount> gpuPassMs{};  ///< negative when the pass did not run or is not known
    uint32_t draws = 0;
    uint32_t dispatches = 0;
    uint32_t accelerationStructureBuilds = 0;
    uint64_t indexedTriangles = 0; ///< triangles submitted by indexed draws, all passes and instances
    uint64_t vmaBytes = 0;         ///< bytes VMA has allocated from device memory at the end of the frame
    uint64_t vmaUsedBytes = 0;     ///< the part of vmaBytes that resources occupy
    uint64_t vmaBudgetBytes = 0;   ///< what the driver lets the process use of device-local memory, as VMA estimates it
    uint32_t pointLights = 0;      ///< lights the main view is lit by
    uint32_t spotLights = 0;
    uint32_t areaLights = 0;
    uint32_t emissiveLights = 0;   ///< glowing objects lighting their surroundings
    uint32_t emissiveReads = 0;    ///< records read again for them this frame
    uint32_t lightsDropped = 0;    ///< enabled local lights beyond the renderer's or the setting's limit
    uint32_t meshesReduced = 0;    ///< drawn by the main view at a coarser level (meshDetailError)
    uint64_t trianglesSaved = 0;   ///< by those levels
    uint32_t sceneWidth = 0;       ///< what the scene was drawn at, before upscaling
    uint32_t sceneHeight = 0;
    uint32_t localShadowTiles = 0; ///< spot and point light shadow views
    uint32_t localShadowTilesCached = 0; ///< of them, kept from an earlier frame instead of drawn
    uint64_t uploadBytes = 0;      ///< per-frame scene data written for the GPU: camera, lighting, material, bone uniforms
    uint64_t resourceUploadBytes = 0; ///< geometry and textures since the previous frame, uploads between frames included
    // Shared render scene synchronization that preceded this frame (host side, before RenderFrame).
    float sceneSyncMs = -1.0f;     ///< negative when the frame had no render scene
    uint32_t sceneObjects = 0;
    uint32_t sceneCreated = 0;
    uint32_t sceneDestroyed = 0;
    uint32_t sceneTransformChanged = 0;
    uint32_t sceneContentChanged = 0;
    uint32_t scenePosesChanged = 0;
    uint64_t sceneMemoryBytes = 0;

    // Main-view visibility (camera culling of the main and ID passes).
    uint8_t visibilityMode = 0;         ///< Hephaestus::VisibilityMode actually applied (0 off, 1 linear, 2 spatial)
    uint32_t visibilityCandidates = 0;  ///< mesh records in the render scene
    uint32_t visibilityEligible = 0;    ///< records the main pass would draw before camera culling
    uint32_t visibilityCulled = 0;      ///< eligible records outside the camera frustum
    uint32_t visibilityFallback = 0;    ///< records without usable bounds, never culled
    uint32_t visibilityBoxesTested = 0; ///< record and hierarchy node boxes the query classified
    float visibilityQueryMs = -1.0f;    ///< negative when the frame had no render scene
    float spatialUpdateMs = 0.0f;       ///< spatial index maintenance in the scene's last sync, including a rebuild
    float spatialBuildMs = 0.0f;        ///< hierarchy rebuild in that sync, 0 when none
    uint32_t spatialTreeObjects = 0;
    uint32_t spatialListObjects = 0;    ///< new or moving records tested linearly
    uint64_t spatialMemoryBytes = 0;    ///< spatial index and the main view's visibility set
    uint32_t mainDraws = 0;             ///< draws recorded by the main pass
    uint64_t mainTriangles = 0;
    uint32_t mainCulledDraws = 0;       ///< draws the culled records would have issued
    uint64_t mainCulledTriangles = 0;

    // Automatic instancing and draw batching (scene geometry passes: main, shadows, probe sun map, ID).
    bool instancing = true;             ///< compatible draws were merged this frame
    uint32_t mainInstances = 0;         ///< opaque and masked instances the main pass drew
    uint32_t mainBatches = 0;           ///< their draws
    uint32_t mainInstancedBatches = 0;  ///< draws of more than one instance
    uint32_t mainLargestBatch = 0;
    uint32_t translucentDraws = 0;      ///< sorted back to front, never merged
    uint32_t shadowInstances = 0;       ///< submitted, summed over shadow views (each cascade and face counts)
    uint32_t shadowBatches = 0;

    // Shadow caster culling (per shadow view: each directional cascade, spot light and point light face).
    uint8_t shadowCullingMode = 0;      ///< Hephaestus::VisibilityMode actually applied (0 off, 1 linear, 2 spatial)
    uint32_t shadowViews = 0;
    uint32_t shadowCasters = 0;         ///< shadow-eligible records (before any view's culling)
    uint32_t shadowEligibleRecords = 0; ///< caster records times views: what unculled views would draw
    uint32_t shadowKeptRecords = 0;     ///< caster records kept, summed over views
    uint32_t shadowCollectedRecords = 0; ///< caster records some view kept (the only ones whose draw items are built)
    uint32_t shadowFallback = 0;        ///< records without usable bounds, kept by every view
    uint32_t shadowDraws = 0;           ///< draws recorded by the directional and local shadow passes
    uint64_t shadowTriangles = 0;       ///< their triangles, all instances
    float shadowCollectMs = 0.0f;       ///< gathering caster instances once per frame
    float shadowQueryMs = 0.0f;         ///< per-view visibility queries and instance filtering, all views
    float shadowBatchMs = 0.0f;         ///< per-view batching, all views
    float shadowRecordMs = 0.0f;        ///< recording the directional and local shadow passes
    uint64_t shadowCullMemoryBytes = 0; ///< caster list, the shared visibility set and per-view statistics
    bool materialCache = true;          ///< persistent resolved materials on (off: resolved again every frame)
    uint32_t uniqueMaterials = 0;       ///< live material registry entries (distinct material data), the default included
    uint32_t materialIds = 0;           ///< registry ids, live and free: the table size every image needs
    uint32_t materialRecordHits = 0;    ///< records whose cached materials were current
    uint32_t materialRecordMisses = 0;  ///< records whose materials were resolved and built again
    uint32_t materialSharedMisses = 0;  ///< asset and built-in materials whose data was built again
    uint32_t materialEntriesUploaded = 0; ///< registry entries written to this image's table
    bool materialFullUpload = false;    ///< this image's table was rewritten whole (new or grown buffer)
    uint64_t materialUploadBytes = 0;
    uint64_t materialsCreated = 0;      ///< registry entries given new data since the registry was reset
    uint64_t materialsFreed = 0;
    float materialResolveMs = 0.0f;     ///< source revalidation and rebuilding stale material caches (inside batchBuildMs)
    float materialSyncMs = 0.0f;        ///< writing changed entries to this image's table (inside instanceUploadMs)
    uint64_t materialRegistryBytes = 0; ///< registry data, ids, lookup and change log (CPU)
    uint64_t materialCacheBytes = 0;    ///< per-record and shared material caches (CPU)
    uint32_t materialIdentities = 0;    ///< live MaterialStore identities: assets, record overrides, built-ins
    uint64_t materialIdentityBytes = 0; ///< the MaterialStore's slots and free list (CPU)
    // A4.7: compiled graph programs, parameter blocks and invalidation. "Total" fields count since the renderer
    // started; the others are this frame or current.
    uint32_t graphPrograms = 0;           ///< distinct compiled graph programs loaded
    uint32_t graphBindings = 0;           ///< materials (assets and editor overrides) drawn with one of them
    uint64_t programLoadsTotal = 0;       ///< programs created
    uint64_t programReusesTotal = 0;      ///< bindings that found their program already loaded
    uint64_t pipelinesCreatedTotal = 0;   ///< graph pipeline sets built (prepared and draw-time)
    float pipelineCreateMs = 0.0f;        ///< building them this frame
    // A5.1 pipeline preparation: sets built before recording, from the materials the scene's records name.
    uint64_t pipelinesPreparedTotal = 0;  ///< sets built by preparation (scene load, new records, edits, recreation)
    uint64_t pipelinesLateTotal = 0;      ///< of those, for requirements that appeared after the scene was prepared
    uint64_t pipelinesDrawTimeTotal = 0;  ///< sets built while recording draws: not prepared (expected 0)
    float pipelinePrepareMs = 0.0f;       ///< preparation this frame: record scan, material loads and set builds
    uint32_t pipelinePrepareRecords = 0;  ///< records scanned by it
    uint64_t pipelinesRetiredTotal = 0;   ///< pipeline sets retired (destroyed after the frames in flight)
    uint32_t pipelinesRetiredPending = 0; ///< retired and not destroyed yet
    uint32_t parameterBlocks = 0;         ///< live parameter blocks
    uint32_t parameterValues = 0;         ///< vec4s they hold
    uint32_t parameterBlocksUploaded = 0; ///< blocks written to this image's copy
    uint64_t parameterUploadBytes = 0;
    uint64_t parameterBufferBytes = 0;    ///< every image's parameter buffer (GPU)
    uint64_t invalidationsTotal = 0;          ///< global material cache invalidations
    uint64_t materialInvalidationsTotal = 0;  ///< per-material and per-record invalidations
    uint64_t recordsInvalidatedTotal = 0;     ///< records they made stale
    float mainPrepareMs = 0.0f;         ///< collecting main pass draw items (inside batchBuildMs)
    float mainBatchMs = 0.0f;           ///< batching them
    uint32_t materialCapacity = 0;      ///< entries the table holds before it must grow
    uint32_t materialOverflow = 0;      ///< draws given the default material because the table could not grow
    uint32_t instanceOverflow = 0;      ///< instances not drawn because the instance buffers could not grow
    uint32_t pipelineBinds = 0;
    uint32_t descriptorBinds = 0;
    uint64_t instanceRowsWritten = 0;   ///< rows uploaded this frame (changed records and transient rows)
    uint64_t instanceUploadBytes = 0;   ///< rows, stream and material table written this frame
    uint64_t instanceBufferBytes = 0;   ///< instance rows, streams and material tables allocated (all images)
    float batchBuildMs = 0.0f;          ///< collecting and batching draws (CPU, before recording)
    float instanceUploadMs = 0.0f;      ///< writing rows, stream and material table

    FrameSample() { gpuPassMs.fill(-1.0f); }
};

/// The most recent frames, oldest overwritten first.
class FrameSampleHistory {
public:
    static constexpr size_t kCapacity = 4096;
    FrameSample& Push(const FrameSample& sample);
    /// Null when the frame was never pushed or has been overwritten.
    FrameSample* Find(uint64_t frame);
    const FrameSample* Find(uint64_t frame) const;
    /// Frames [first, first + count) that are still held, in order.
    std::vector<FrameSample> Collect(uint64_t first, uint64_t count) const;

private:
    std::vector<FrameSample> m_samples;
};

struct TimeSummary {
    size_t count = 0;
    double mean = 0.0, median = 0.0, p95 = 0.0, p99 = 0.0, min = 0.0, max = 0.0;
};
/// Nearest-rank percentiles of the values; negative values (unknown) are ignored.
TimeSummary SummarizeTimes(std::vector<float> values);

/// Draws, dispatches and builds recorded on the calling thread. The frame renderer clears them when a frame starts
/// and reads them when it ends; recording happens on that thread, so other threads' work never mixes in. Plain
/// per-thread counters keep the cost to an increment per draw (a draw-heavy frame records tens of thousands).
struct RenderCommandCounters {
    uint32_t draws = 0;
    uint32_t dispatches = 0;
    uint32_t accelerationStructureBuilds = 0;
    uint64_t indexedTriangles = 0;
    uint64_t uploadBytes = 0;
    uint32_t pipelineBinds = 0;
    uint32_t descriptorBinds = 0;
};
RenderCommandCounters& CommandCounters();
inline void CountUpload(uint64_t bytes) { CommandCounters().uploadBytes += bytes; }
inline void CountDraw() { ++CommandCounters().draws; }
inline void CountIndexedDraw(uint32_t indexCount, uint32_t instanceCount = 1)
{
    RenderCommandCounters& counters = CommandCounters();
    ++counters.draws;
    counters.indexedTriangles += static_cast<uint64_t>(indexCount / 3) * instanceCount;
}
inline void CountPipelineBind() { ++CommandCounters().pipelineBinds; }
inline void CountDescriptorBind() { ++CommandCounters().descriptorBinds; }
inline void CountDispatch() { ++CommandCounters().dispatches; }
inline void CountAccelerationStructureBuild() { ++CommandCounters().accelerationStructureBuilds; }

/// Cumulative count and duration of one kind of costly renderer operation since the process started.
struct RenderCost {
    std::atomic<uint64_t> count{0};
    std::atomic<uint64_t> nanoseconds{0};
    std::atomic<uint64_t> maxNanoseconds{0};
    void Add(uint64_t ns, uint64_t items = 1);
};
struct RenderCosts {
    RenderCost graphicsPipelines;
    RenderCost computePipelines;
    RenderCost shaderModules;  ///< vkCreateShaderModule (engine renderer and probe GI)
    /// Graphics pipelines the driver reported as found (hit) or not (miss) in the application's pipeline cache
    /// (VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT, Vulkan 1.3). Both stay 0 without feedback.
    /// A miss can still be fast when the driver's own shader cache holds the compiled code.
    std::atomic<uint64_t> pipelineCacheHits{0};
    std::atomic<uint64_t> pipelineCacheMisses{0};
    std::atomic<bool> pipelineFeedback{false}; ///< creation feedback is requested (device supports Vulkan 1.3)
    RenderCost textureLoads;   ///< decode, mips and upload of image files
    RenderCost meshUploads;    ///< static, skinned and dynamic mesh buffers
    std::atomic<uint64_t> resourceBytes{0}; ///< geometry and texture bytes copied for the GPU
};
RenderCosts& Costs();

/// Adds its lifetime to a cost.
class ScopedRenderCost {
public:
    explicit ScopedRenderCost(RenderCost& cost) : m_cost(cost), m_start(std::chrono::steady_clock::now()) {}
    ~ScopedRenderCost();
    ScopedRenderCost(const ScopedRenderCost&) = delete;
    ScopedRenderCost& operator=(const ScopedRenderCost&) = delete;

private:
    RenderCost& m_cost;
    std::chrono::steady_clock::time_point m_start;
};

/// vkCreateGraphicsPipelines / vkCreateComputePipelines that also record count and time in Costs().
/// A VK_NULL_HANDLE cache uses the device's persistent cache registered with SetDefaultPipelineCache.
VkResult CreateGraphicsPipelinesCounted(VkDevice device, VkPipelineCache cache, uint32_t count,
                                        const VkGraphicsPipelineCreateInfo* infos,
                                        const VkAllocationCallbacks* allocator, VkPipeline* pipelines);
VkResult CreateComputePipelinesCounted(VkDevice device, VkPipelineCache cache, uint32_t count,
                                       const VkComputePipelineCreateInfo* infos,
                                       const VkAllocationCallbacks* allocator, VkPipeline* pipelines);
/// Registered by VulkanDevice, which owns the cache; pass VK_NULL_HANDLE to unregister before destroying it.
void SetDefaultPipelineCache(VkDevice device, VkPipelineCache cache);
/// vkCreateShaderModule that also records count and time in Costs().shaderModules.
VkResult CreateShaderModuleCounted(VkDevice device, const VkShaderModuleCreateInfo* info,
                                   const VkAllocationCallbacks* allocator, VkShaderModule* module);

/**
 * GPU pass timing with timestamp queries, one query range per swapchain image. Results for an image are read when
 * its command buffer is recorded again; the caller has already waited for that image's fence, so reading never
 * stalls. A range that was recorded but never submitted is discarded.
 */
class GpuPassTimer {
public:
    static constexpr uint32_t kMaxImages = 8;
    static constexpr uint32_t kMaxMarks = static_cast<uint32_t>(kGpuPassCount) + 1;

    struct Result {
        uint64_t frame = 0;
        float totalMs = -1.0f;
        std::array<float, kGpuPassCount> passMs{};
    };

    /// False (and timing disabled) when the graphics queue has no timestamp support or creation fails.
    bool Init(VkPhysicalDevice physicalDevice, VkDevice device, uint32_t graphicsFamily);
    void Shutdown();
    bool Enabled() const { return m_pool != VK_NULL_HANDLE; }
    float PeriodNanoseconds() const { return m_periodNs; }
    uint32_t ValidBits() const { return m_validBits; }

    /// Reads the image's previous results into previous (returns true when there were any), then starts a new range.
    bool Begin(VkCommandBuffer cmd, uint32_t imageIndex, uint64_t frame, Result& previous);
    /// Marks the end of a pass. Time since the previous mark is attributed to it.
    void Mark(VkCommandBuffer cmd, GpuPass pass);
    /// The range started by the last Begin was submitted.
    void Submitted();

private:
    struct ImageRange {
        uint64_t frame = 0;
        uint32_t marks = 0;
        bool submitted = false;
        std::array<GpuPass, kMaxMarks> passes{};
    };
    VkDevice m_device = VK_NULL_HANDLE;
    VkQueryPool m_pool = VK_NULL_HANDLE;
    float m_periodNs = 0.0f;
    uint32_t m_validBits = 0;
    std::array<ImageRange, kMaxImages> m_ranges{};
    ImageRange* m_recording = nullptr;
    uint32_t m_recordingImage = 0;
};

} // namespace Hephaestus
