#include "ProbeRayTracer.h"
#include "ProbeGpuUtil.h"
#include "RenderProfiling.h"

#include "ShaderBinaries.h"
#include "VulkanDevice.h"
#include "../Assets/MeshAsset.h"

#include <algorithm>
#include <cstring>
#include <iostream>

namespace Hephaestus {

namespace {


enum Binding : uint32_t {
    kParams = 0,
    kLighting = 1,
    kOffsets = 3,
    kScene = 11,
    kInstances = 12,
    kHits = 13,
};

VkDeviceAddress AlignUp(VkDeviceAddress value, VkDeviceSize alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

// Structures and scratch memory alive at once while meshes are built; one mesh may need more.
constexpr VkDeviceSize kBuildBudget = VkDeviceSize(64) << 20;
// Scratch memory for one group of refits; more characters than fit go in further groups.
constexpr VkDeviceSize kRefitScratch = VkDeviceSize(4) << 20;
constexpr uint32_t kFramesUntilUnused = 8; // more than can be in flight
constexpr uint32_t kPosedVertexFloats = 3;
static_assert(sizeof(VkAccelerationStructureInstanceKHR) == 64);

struct SkinPush {  // shaders/skin_vertices.comp
    VkDeviceAddress source;
    VkDeviceAddress bones;
    VkDeviceAddress posed;
    uint32_t vertexCount;
};

constexpr VkPipelineStageFlags kBuildStage = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
constexpr VkAccessFlags kBuildAccess =
    VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;

// The triangles of a mesh, read from vertices of stride bytes whose position comes first.
VkAccelerationStructureGeometryKHR Triangles(const MeshGPU& mesh, VkDeviceAddress vertices, VkDeviceSize stride,
                                             VkDeviceAddress indices) {
    VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    auto& triangles = geometry.geometry.triangles;
    triangles = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
    triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    triangles.vertexData.deviceAddress = vertices;
    triangles.vertexStride = stride;
    triangles.maxVertex = mesh.vertexCount > 0 ? mesh.vertexCount - 1 : 0;
    triangles.indexType = VK_INDEX_TYPE_UINT32;
    triangles.indexData.deviceAddress = indices;
    return geometry;
}

VkBuildAccelerationStructureFlagsKHR MeshFlags(bool skinned) {
    VkBuildAccelerationStructureFlagsKHR flags =
        VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
    if (skinned) flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    return flags;
}

void Barrier(VkCommandBuffer cmd, VkPipelineStageFlags src, VkAccessFlags srcAccess, VkPipelineStageFlags dst,
             VkAccessFlags dstAccess) {
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = srcAccess;
    barrier.dstAccessMask = dstAccess;
    vkCmdPipelineBarrier(cmd, src, dst, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

} // namespace

VkDeviceAddress ProbeRayTracer::bufferAddress(VkBuffer buffer) const {
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = buffer;
    return vkGetBufferDeviceAddress(m_device->device, &info);
}

bool ProbeRayTracer::Init(VulkanDevice* device) {
    m_device = device;
    if (!device->SupportsRayQuery()) {
        return false;
    }
    VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    props.pNext = &asProps;
    vkGetPhysicalDeviceProperties2(device->physicalDevice, &props);
    m_scratchAlignment = std::max<VkDeviceSize>(1, asProps.minAccelerationStructureScratchOffsetAlignment);

    const VkShaderStageFlags compute = VK_SHADER_STAGE_COMPUTE_BIT;
    const VkDescriptorSetLayoutBinding bindings[] = {
        {kParams, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, compute, nullptr},
        {kLighting, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, compute, nullptr},
        {kOffsets, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, compute, nullptr},
        {kScene, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, compute, nullptr},
        {kInstances, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, compute, nullptr},
        {kHits, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, compute, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.bindingCount = static_cast<uint32_t>(std::size(bindings));
    layoutInfo.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device->device, &layoutInfo, nullptr, &m_setLayout) != VK_SUCCESS) return false;
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &m_setLayout;
    if (vkCreatePipelineLayout(device->device, &pl, nullptr, &m_pipelineLayout) != VK_SUCCESS) return false;

    VkShaderModule module = LoadShaderModule(device->device, "probe_trace.comp.spv");
    if (!module) return false;
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                  module, "main", nullptr};
    info.layout = m_pipelineLayout;
    const VkResult result = Hephaestus::CreateComputePipelinesCounted(device->device, VK_NULL_HANDLE, 1, &info, nullptr, &m_pipeline);
    vkDestroyShaderModule(device->device, module, nullptr);
    if (result != VK_SUCCESS) {
        m_pipeline = VK_NULL_HANDLE;
        return false;
    }
    if (!initSkinning()) {
        std::cerr << "[ProbeRayTracer] Skinning pipeline unavailable; animated meshes stay out of ray tracing\n";
    }
    return true;
}

bool ProbeRayTracer::initSkinning() {
    static_assert(sizeof(SkinnedVertex) == 17 * 4, "shaders/skin_vertices.comp reads 17 words per vertex");
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SkinPush)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(m_device->device, &pl, nullptr, &m_skinPipelineLayout) != VK_SUCCESS) return false;
    VkShaderModule module = LoadShaderModule(m_device->device, "skin_vertices.comp.spv");
    if (!module) return false;
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                  module, "main", nullptr};
    info.layout = m_skinPipelineLayout;
    const VkResult result =
        CreateComputePipelinesCounted(m_device->device, VK_NULL_HANDLE, 1, &info, nullptr, &m_skinPipeline);
    vkDestroyShaderModule(m_device->device, module, nullptr);
    if (result != VK_SUCCESS) m_skinPipeline = VK_NULL_HANDLE;
    return result == VK_SUCCESS;
}

void ProbeRayTracer::retire(PosedMesh& posed) {
    m_retired.push_back({m_sceneFrame, posed.blas, posed.vertices});
    posed = {};
}

void ProbeRayTracer::destroyRetired(bool all) {
    std::erase_if(m_retired, [&](Retired& retired) {
        if (!all && retired.frame + kFramesUntilUnused >= m_sceneFrame) return false;
        destroyStructure(retired.structure);
        retired.buffer.Destroy(m_device->allocator);
        return true;
    });
}

ProbeRayTracer::PosedMesh* ProbeRayTracer::posedMesh(const ProbeTraceInstance& instance) {
    const MeshGPU& mesh = *instance.mesh;
    const auto source = m_meshStructures.find(mesh.vertexBuffer.buffer);
    if (!m_skinPipeline || !instance.bones || source == m_meshStructures.end()) return nullptr;
    PosedMesh& posed = m_posed[instance.poseKey];
    if (posed.mesh && posed.source != mesh.vertexBuffer.buffer) retire(posed); // the entity now shows a different mesh
    if (!posed.mesh) {
        posed.vertexBytes = static_cast<VkDeviceSize>(mesh.vertexCount) * kPosedVertexFloats * sizeof(float);
        bool made = false;
        try {
            posed.vertices.Create(m_device->allocator, posed.vertexBytes,
                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                      VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
                                  VMA_MEMORY_USAGE_GPU_ONLY);
            made = createStructure(posed.blas, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, source->second.size);
        } catch (const std::exception& e) {
            std::cerr << "[ProbeRayTracer] " << e.what() << "\n";
        }
        if (!made) {
            posed.vertices.Destroy(m_device->allocator);
            m_posed.erase(instance.poseKey);
            return nullptr;  // traced without this mesh
        }
        posed.blas.updateScratch = source->second.updateScratch;
        posed.source = mesh.vertexBuffer.buffer;
    }
    posed.mesh = &mesh;
    if (posed.lastFrame != m_sceneFrame) {
        posed.lastFrame = m_sceneFrame;
        if (!posed.posed || posed.poseVersion != instance.poseVersion) {
            posed.wantedPose = instance.poseVersion;
            posed.bones = instance.bones;
            m_posedThisFrame.push_back(instance.poseKey);
        }
    }
    return &posed;
}

void ProbeRayTracer::recordPosing(VkCommandBuffer cmd) {
    if (m_posedThisFrame.empty()) return;
    bool copied = false;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_skinPipeline);
    for (uint64_t key : m_posedThisFrame) {
        PosedMesh& posed = m_posed.at(key);
        if (!posed.posed) {
            VkCopyAccelerationStructureInfoKHR copy{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
            copy.src = m_meshStructures.at(posed.source).handle;
            copy.dst = posed.blas.handle;
            copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_CLONE_KHR;
            m_device->RayTracing().cmdCopyAccelerationStructure(cmd, &copy);
            copied = true;
        }
        const SkinPush push{bufferAddress(posed.source), bufferAddress(posed.bones), bufferAddress(posed.vertices.buffer),
                            posed.mesh->vertexCount};
        vkCmdPushConstants(cmd, m_skinPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        CountDispatch();
        vkCmdDispatch(cmd, (push.vertexCount + 63) / 64, 1, 1);
        posed.posed = true;
        posed.poseVersion = posed.wantedPose;
    }
    Barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | (copied ? kBuildStage : 0),
            VK_ACCESS_SHADER_WRITE_BIT | (copied ? VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR : 0), kBuildStage,
            VK_ACCESS_SHADER_READ_BIT | kBuildAccess);

    // Refits in groups that fit the scratch memory.
    std::vector<VkAccelerationStructureGeometryKHR> geometries(m_posedThisFrame.size());
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges(m_posedThisFrame.size());
    std::vector<VkAccelerationStructureBuildGeometryInfoKHR> builds;
    std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> rangeOf;
    const VkDeviceAddress scratch = AlignUp(bufferAddress(m_scratch.buffer), m_scratchAlignment);
    VkDeviceSize used = 0;
    const auto flush = [&] {
        m_device->RayTracing().cmdBuildAccelerationStructures(cmd, static_cast<uint32_t>(builds.size()), builds.data(),
                                                              rangeOf.data());
        builds.clear();
        rangeOf.clear();
        used = 0;
        Barrier(cmd, kBuildStage, kBuildAccess, kBuildStage, kBuildAccess);
    };
    for (size_t i = 0; i < m_posedThisFrame.size(); ++i) {
        const PosedMesh& posed = m_posed.at(m_posedThisFrame[i]);
        const VkDeviceSize needed = AlignUp(posed.blas.updateScratch, m_scratchAlignment);
        if (!builds.empty() && used + needed + m_scratchAlignment > m_scratchBytes) flush();
        geometries[i] = Triangles(*posed.mesh, bufferAddress(posed.vertices.buffer), kPosedVertexFloats * sizeof(float),
                                  bufferAddress(posed.mesh->indexBuffer.buffer));
        ranges[i] = {posed.mesh->indexCount / 3, 0, 0, 0};
        VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        build.flags = MeshFlags(true);
        build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
        build.srcAccelerationStructure = posed.blas.handle;
        build.dstAccelerationStructure = posed.blas.handle;
        build.geometryCount = 1;
        build.pGeometries = &geometries[i];
        build.scratchData.deviceAddress = scratch + used;
        used += needed;
        builds.push_back(build);
        rangeOf.push_back(&ranges[i]);
        CountAccelerationStructureBuild();
    }
    flush();
}

bool ProbeRayTracer::CreateSwapchainResources(uint32_t imageCount) {
    if (!Ready()) return true;
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * imageCount},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * imageCount},
        {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, imageCount},
    };
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = imageCount;
    pool.poolSizeCount = static_cast<uint32_t>(std::size(sizes));
    pool.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(m_device->device, &pool, nullptr, &m_pool) != VK_SUCCESS) return false;
    m_frames.assign(imageCount, FrameResources{});
    std::vector<VkDescriptorSetLayout> layouts(imageCount, m_setLayout);
    std::vector<VkDescriptorSet> sets(imageCount);
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = m_pool;
    alloc.descriptorSetCount = imageCount;
    alloc.pSetLayouts = layouts.data();
    if (vkAllocateDescriptorSets(m_device->device, &alloc, sets.data()) != VK_SUCCESS) return false;
    for (uint32_t i = 0; i < imageCount; ++i) {
        m_frames[i].set = sets[i];
        if (!ensureCapacity(m_frames[i], 1)) return false;
    }
    return true;
}

bool ProbeRayTracer::createStructure(AccelerationStructure& as, VkAccelerationStructureTypeKHR type, VkDeviceSize size) {
    try {
        as.buffer.Create(m_device->allocator, size,
                         VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                         VMA_MEMORY_USAGE_GPU_ONLY);
    } catch (const std::exception& e) {
        std::cerr << "[ProbeRayTracer] " << e.what() << "\n";
        return false;
    }
    VkAccelerationStructureCreateInfoKHR create{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    create.buffer = as.buffer.buffer;
    create.size = size;
    create.type = type;
    if (m_device->RayTracing().createAccelerationStructure(m_device->device, &create, nullptr, &as.handle) != VK_SUCCESS) {
        as.handle = VK_NULL_HANDLE;
        destroyStructure(as);
        return false;
    }
    VkAccelerationStructureDeviceAddressInfoKHR addressInfo{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    addressInfo.accelerationStructure = as.handle;
    as.address = m_device->RayTracing().getAccelerationStructureAddress(m_device->device, &addressInfo);
    as.size = size;
    return true;
}

void ProbeRayTracer::destroyStructure(AccelerationStructure& as) {
    if (as.handle) m_device->RayTracing().destroyAccelerationStructure(m_device->device, as.handle, nullptr);
    as.buffer.Destroy(m_device->allocator);
    as = AccelerationStructure{};
}

void ProbeRayTracer::ForgetMesh(VkBuffer vertexBuffer) {
    auto found = m_meshStructures.find(vertexBuffer);
    if (found == m_meshStructures.end()) return;
    destroyStructure(found->second);
    m_meshStructures.erase(found);
    std::erase_if(m_posed, [&](auto& entry) {
        if (entry.second.source != vertexBuffer) return false;
        retire(entry.second);
        return true;
    });
}

void ProbeRayTracer::destroyFrame(FrameResources& frame) {
    destroyStructure(frame.tlas);
    frame.instanceBuffer.Destroy(m_device->allocator);
    frame.instanceData.Destroy(m_device->allocator);
    frame.capacity = 0;
    frame.count = 0;
    frame.uploaded = 0;
    frame.built = 0;
}

void ProbeRayTracer::DestroySwapchainResources() {
    if (!m_device) return;
    for (FrameResources& frame : m_frames) destroyFrame(frame);
    m_frames.clear();
    if (m_pool) vkDestroyDescriptorPool(m_device->device, m_pool, nullptr);
    m_pool = VK_NULL_HANDLE;
}

void ProbeRayTracer::releaseScene() {
    for (auto& entry : m_posed) retire(entry.second);
    m_posed.clear();
    m_posedThisFrame.clear();
    destroyRetired(true);
    for (auto& entry : m_meshStructures) destroyStructure(entry.second);
    m_meshStructures.clear();
    m_scratch.Destroy(m_device->allocator);
    m_scratchBytes = 0;
    m_instances = {};
    m_instanceData = {};
    m_chunkVersions = {};
}

void ProbeRayTracer::Shutdown() {
    if (!m_device) return;
    DestroySwapchainResources();
    releaseScene();
    if (m_skinPipeline) vkDestroyPipeline(m_device->device, m_skinPipeline, nullptr);
    if (m_skinPipelineLayout) vkDestroyPipelineLayout(m_device->device, m_skinPipelineLayout, nullptr);
    m_skinPipeline = VK_NULL_HANDLE;
    m_skinPipelineLayout = VK_NULL_HANDLE;
    if (m_pipeline) vkDestroyPipeline(m_device->device, m_pipeline, nullptr);
    if (m_pipelineLayout) vkDestroyPipelineLayout(m_device->device, m_pipelineLayout, nullptr);
    if (m_setLayout) vkDestroyDescriptorSetLayout(m_device->device, m_setLayout, nullptr);
    m_pipeline = VK_NULL_HANDLE;
    m_pipelineLayout = VK_NULL_HANDLE;
    m_setLayout = VK_NULL_HANDLE;
    m_device = nullptr;
}

// Builds in groups within kBuildBudget, then keeps a compacted copy of each. Waits for the GPU, but once per group
// rather than once per mesh. A skinned mesh is built in its bind pose, only to be copied and refitted.
void ProbeRayTracer::buildMeshStructures(const std::vector<const MeshGPU*>& meshes) {
    const auto& rt = m_device->RayTracing();
    struct Build {
        const MeshGPU* mesh = nullptr;
        VkAccelerationStructureGeometryKHR geometry{};
        VkAccelerationStructureBuildRangeInfoKHR range{};
        AccelerationStructure loose;
        VkDeviceSize scratchOffset = 0, updateScratch = 0;
    };
    const auto infoOf = [](const Build& build) {
        VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        info.flags = MeshFlags(build.mesh->skinned);
        info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        info.geometryCount = 1;
        info.pGeometries = &build.geometry;
        return info;
    };
    std::vector<Build> group;
    VkDeviceSize scratchBytes = 0, structureBytes = 0;
    const auto finish = [&] {
        const uint32_t count = static_cast<uint32_t>(group.size());
        if (count == 0) return;
        VulkanBuffer scratch;
        try {
            scratch.Create(m_device->allocator, scratchBytes + m_scratchAlignment,
                           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                           VMA_MEMORY_USAGE_GPU_ONLY);
        } catch (const std::exception& e) {
            std::cerr << "[ProbeRayTracer] " << e.what() << "\n";
            for (Build& build : group) destroyStructure(build.loose);
            group.clear();
            scratchBytes = structureBytes = 0;
            return;
        }
        VkQueryPool sizes = VK_NULL_HANDLE;
        VkQueryPoolCreateInfo queries{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        queries.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
        queries.queryCount = count;
        if (vkCreateQueryPool(m_device->device, &queries, nullptr, &sizes) != VK_SUCCESS) sizes = VK_NULL_HANDLE;
        ProbeGpu::SubmitOnce(m_device, [&](VkCommandBuffer cmd) {
            std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos;
            std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> ranges;
            std::vector<VkAccelerationStructureKHR> handles;
            const VkDeviceAddress base = AlignUp(bufferAddress(scratch.buffer), m_scratchAlignment);
            for (const Build& build : group) {
                infos.push_back(infoOf(build));
                infos.back().dstAccelerationStructure = build.loose.handle;
                infos.back().scratchData.deviceAddress = base + build.scratchOffset;
                ranges.push_back(&build.range);
                handles.push_back(build.loose.handle);
                CountAccelerationStructureBuild();
            }
            rt.cmdBuildAccelerationStructures(cmd, count, infos.data(), ranges.data());
            Barrier(cmd, kBuildStage, kBuildAccess, kBuildStage, kBuildAccess);
            if (!sizes) return;
            vkCmdResetQueryPool(cmd, sizes, 0, count);
            rt.cmdWriteAccelerationStructuresProperties(cmd, count, handles.data(),
                                                        VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, sizes, 0);
        });
        scratch.Destroy(m_device->allocator);
        std::vector<VkDeviceSize> compacted(count, 0);
        if (sizes) {
            if (vkGetQueryPoolResults(m_device->device, sizes, 0, count, count * sizeof(VkDeviceSize), compacted.data(),
                                      sizeof(VkDeviceSize), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) != VK_SUCCESS) {
                compacted.assign(count, 0);
            }
            vkDestroyQueryPool(m_device->device, sizes, nullptr);
        }
        std::vector<AccelerationStructure> small(count);
        ProbeGpu::SubmitOnce(m_device, [&](VkCommandBuffer cmd) {
            for (uint32_t i = 0; i < count; ++i) {
                if (compacted[i] == 0 || compacted[i] >= group[i].loose.size ||
                    !createStructure(small[i], VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, compacted[i])) {
                    continue;
                }
                VkCopyAccelerationStructureInfoKHR copy{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
                copy.src = group[i].loose.handle;
                copy.dst = small[i].handle;
                copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
                rt.cmdCopyAccelerationStructure(cmd, &copy);
            }
            Barrier(cmd, kBuildStage, kBuildAccess, kBuildStage, kBuildAccess);
        });
        for (uint32_t i = 0; i < count; ++i) {
            AccelerationStructure& kept = small[i].handle ? small[i] : group[i].loose;
            kept.updateScratch = group[i].updateScratch;
            m_meshStructures[group[i].mesh->vertexBuffer.buffer] = kept;
            if (small[i].handle) destroyStructure(group[i].loose);
        }
        group.clear();
        scratchBytes = structureBytes = 0;
    };
    for (const MeshGPU* mesh : meshes) {
        Build build;
        build.mesh = mesh;
        build.geometry = Triangles(*mesh, bufferAddress(mesh->vertexBuffer.buffer),
                                   mesh->skinned ? sizeof(SkinnedVertex) : sizeof(Vertex),
                                   bufferAddress(mesh->indexBuffer.buffer));
        build.range.primitiveCount = mesh->indexCount / 3;
        const auto info = infoOf(build);
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        rt.getBuildSizes(m_device->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info,
                         &build.range.primitiveCount, &sizes);
        const VkDeviceSize scratch = AlignUp(sizes.buildScratchSize, m_scratchAlignment);
        if (scratchBytes + structureBytes + scratch + sizes.accelerationStructureSize > kBuildBudget) finish();
        if (!createStructure(build.loose, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, sizes.accelerationStructureSize)) {
            continue;
        }
        build.scratchOffset = scratchBytes;
        build.updateScratch = sizes.updateScratchSize;
        scratchBytes += scratch;
        structureBytes += sizes.accelerationStructureSize;
        group.push_back(build);
    }
    finish();
}

// The image's previous frame has finished (its fence was waited on), so its own resources can go at once.
bool ProbeRayTracer::ensureCapacity(FrameResources& frame, uint32_t instanceCount) {
    const uint32_t needed = std::max(1u, instanceCount);
    if (frame.capacity >= needed) return true;
    const uint32_t capacity = std::max(needed, frame.capacity * 2);
    destroyFrame(frame);

    VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geometry.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
    VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.geometryCount = 1;
    build.pGeometries = &geometry;
    VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    m_device->RayTracing().getBuildSizes(m_device->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build,
                                         &capacity, &sizes);
    try {
        frame.instanceBuffer.Create(m_device->allocator, capacity * sizeof(VkAccelerationStructureInstanceKHR),
                                    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                    VMA_MEMORY_USAGE_CPU_TO_GPU);
        frame.instanceData.Create(m_device->allocator, capacity * sizeof(GpuInstance), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                  VMA_MEMORY_USAGE_CPU_TO_GPU);
    } catch (const std::exception& e) {
        std::cerr << "[ProbeRayTracer] " << e.what() << "\n";
        return false;
    }
    if (!createStructure(frame.tlas, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, sizes.accelerationStructureSize)) return false;
    frame.buildScratch = sizes.buildScratchSize;
    frame.capacity = capacity;
    return true;
}

bool ProbeRayTracer::ensureScratch(VkDeviceSize bytes) {
    bytes += m_scratchAlignment;
    if (m_scratchBytes >= bytes) return true;
    VulkanBuffer larger;
    try {
        larger.Create(m_device->allocator, bytes,
                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, VMA_MEMORY_USAGE_GPU_ONLY);
    } catch (const std::exception& e) {
        std::cerr << "[ProbeRayTracer] " << e.what() << "\n";
        return false;
    }
    if (m_scratch.buffer) m_retired.push_back({m_sceneFrame, {}, m_scratch});
    m_scratch = larger;
    m_scratchBytes = bytes;
    return true;
}

// Writes the place as the GPU reads it. True when that differs from what it held.
bool ProbeRayTracer::writePlace(uint32_t place, const ProbeTraceInstance& instance, uint64_t version) {
    VkAccelerationStructureInstanceKHR as{};  // without a structure the instance is inactive
    GpuInstance data;
    if (const MeshGPU* mesh = instance.mesh) {
        VkDeviceAddress structure = 0;
        VkBuffer vertices = mesh->vertexBuffer.buffer;
        uint32_t stride = sizeof(Vertex) / sizeof(float);
        if (mesh->skinned) {
            if (const PosedMesh* posed = posedMesh(instance)) {
                structure = posed->blas.address;
                vertices = posed->vertices.buffer;
                stride = kPosedVertexFloats;
            }
        } else if (const auto found = m_meshStructures.find(vertices); found != m_meshStructures.end()) {
            structure = found->second.address;
        }
        if (structure) {
            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 4; ++col) as.transform.matrix[row][col] = instance.world.m[col * 4 + row];
            }
            as.instanceCustomIndex = place;
            as.mask = 0xFF;
            as.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
            as.accelerationStructureReference = structure;
            data.albedo = Vec4(instance.albedo.x, instance.albedo.y, instance.albedo.z, static_cast<float>(stride));
            data.emissive = Vec4(instance.emissive.x, instance.emissive.y, instance.emissive.z, 0.0f);
            data.vertices = bufferAddress(vertices);
            data.indices = bufferAddress(mesh->indexBuffer.buffer);
        }
    }
    if (std::memcmp(&as, &m_instances[place], sizeof(as)) == 0 &&
        std::memcmp(&data, &m_instanceData[place], sizeof(data)) == 0) {
        return false;
    }
    m_instances[place] = as;
    m_instanceData[place] = data;
    m_chunkVersions[place / kChunk] = version;
    return true;
}

bool ProbeRayTracer::PrepareScene(uint32_t imageIndex, ProbeTraceScene& scene) {
    if (!Ready() || imageIndex >= m_frames.size()) return false;
    m_skippedFrames = 0;
    ++m_sceneFrame;
    m_posedThisFrame.clear();

    const uint64_t version = m_version + 1;
    const uint32_t count = static_cast<uint32_t>(scene.instances.size());
    const uint32_t before = static_cast<uint32_t>(m_instances.size());
    const bool all = scene.rebuilt || before == 0;
    bool changed = before != count;
    m_instances.resize(count);
    m_instanceData.resize(count);
    m_chunkVersions.resize((count + kChunk - 1) / kChunk, version);
    if (count > before && before % kChunk != 0) m_chunkVersions[before / kChunk] = version; // places no buffer holds yet

    const auto visit = [&](auto&& each) {
        if (all) {
            for (uint32_t place = 0; place < count; ++place) each(place);
        } else {
            for (uint32_t place : scene.changed) each(place);
        }
    };
    std::vector<const MeshGPU*> missing;
    visit([&](uint32_t place) {
        const MeshGPU* mesh = scene.instances[place].mesh;
        if (!mesh || mesh->indexCount < 3 || !mesh->vertexBuffer.buffer || !mesh->indexBuffer.buffer) return;
        if (m_meshStructures.try_emplace(mesh->vertexBuffer.buffer).second) missing.push_back(mesh);
    });
    if (!missing.empty()) {
        buildMeshStructures(missing);
        // One that could not be built stays out of the scene until its instances change.
        std::erase_if(m_meshStructures, [](const auto& entry) { return !entry.second.handle; });
        changed = true; // a new structure may have an old one's address
    }
    visit([&](uint32_t place) { changed |= writePlace(place, scene.instances[place], version); });
    for (uint32_t place : scene.skinned) changed |= writePlace(place, scene.instances[place], version);
    scene.changed.clear();
    scene.rebuilt = false;
    if (changed || !m_posedThisFrame.empty()) m_version = version;

    // Posed meshes unused for a while belong to despawned entities.
    std::erase_if(m_posed, [&](auto& entry) {
        if (entry.second.lastFrame + kFramesUntilUnused >= m_sceneFrame) return false;
        retire(entry.second);
        return true;
    });
    destroyRetired(false);

    FrameResources& frame = m_frames[imageIndex];
    if (!ensureCapacity(frame, count)) return false;
    frame.count = count;
    VkDeviceSize largest = 0, total = 0;
    for (uint64_t key : m_posedThisFrame) {
        const VkDeviceSize needed = AlignUp(m_posed.at(key).blas.updateScratch, m_scratchAlignment);
        largest = std::max(largest, needed);
        total += needed;
    }
    if (!ensureScratch(std::max({frame.buildScratch, largest, std::min(total, kRefitScratch)}))) return false;
    if (!missing.empty()) {
        const RayTracingMemory memory = Memory();
        std::cout << "[ProbeRayTracer] " << memory.places << " instances of " << memory.meshes << " meshes, " << memory.posed
                  << " posed: " << memory.Total() / 1048576.0 << " MB (meshes " << memory.meshStructures / 1048576.0
                  << ", posed structures " << memory.posedStructures / 1048576.0 << ", posed vertices "
                  << memory.posedVertices / 1048576.0 << ", scene " << memory.sceneStructures / 1048576.0 << ", instances "
                  << memory.instances / 1048576.0 << ", scratch " << memory.scratch / 1048576.0 << ")\n";
    }
    if (count == 0 || frame.uploaded == m_version) return true;

    void* instances = nullptr;
    void* data = nullptr;
    if (vmaMapMemory(m_device->allocator, frame.instanceBuffer.allocation, &instances) != VK_SUCCESS) return false;
    if (vmaMapMemory(m_device->allocator, frame.instanceData.allocation, &data) != VK_SUCCESS) {
        vmaUnmapMemory(m_device->allocator, frame.instanceBuffer.allocation);
        return false;
    }
    const auto upload = [&](VulkanBuffer& buffer, void* mapped, const auto& values, size_t from, size_t to) {
        const VkDeviceSize offset = from * sizeof(values[0]), bytes = (to - from) * sizeof(values[0]);
        std::memcpy(static_cast<uint8_t*>(mapped) + offset, &values[from], bytes);
        vmaFlushAllocation(m_device->allocator, buffer.allocation, offset, bytes);
        CountUpload(bytes);
    };
    for (size_t chunk = 0; chunk < m_chunkVersions.size(); ++chunk) {
        if (m_chunkVersions[chunk] <= frame.uploaded) continue;
        const size_t from = chunk * kChunk;
        while (chunk + 1 < m_chunkVersions.size() && m_chunkVersions[chunk + 1] > frame.uploaded) ++chunk;
        const size_t to = std::min<size_t>((chunk + 1) * kChunk, count);
        upload(frame.instanceBuffer, instances, m_instances, from, to);
        upload(frame.instanceData, data, m_instanceData, from, to);
    }
    vmaUnmapMemory(m_device->allocator, frame.instanceBuffer.allocation);
    vmaUnmapMemory(m_device->allocator, frame.instanceData.allocation);
    frame.uploaded = m_version;
    return true;
}

void ProbeRayTracer::SkipScene(uint32_t imageIndex) {
    if (!Ready() || imageIndex >= m_frames.size()) return;
    if (m_skippedFrames < kFramesUntilUnused && ++m_skippedFrames == kFramesUntilUnused) releaseScene();
    FrameResources& frame = m_frames[imageIndex];
    if (m_skippedFrames == kFramesUntilUnused && frame.capacity > 1) {
        destroyFrame(frame);
        ensureCapacity(frame, 1);
    }
}

RayTracingMemory ProbeRayTracer::Memory() const {
    RayTracingMemory memory;
    for (const auto& [buffer, structure] : m_meshStructures) memory.meshStructures += structure.size;
    for (const auto& [key, posed] : m_posed) {
        memory.posedStructures += posed.blas.size;
        memory.posedVertices += posed.vertexBytes;
    }
    for (const FrameResources& frame : m_frames) {
        memory.sceneStructures += frame.tlas.size;
        memory.instances += frame.capacity * (sizeof(VkAccelerationStructureInstanceKHR) + sizeof(GpuInstance));
    }
    memory.scratch = m_scratchBytes;
    memory.meshes = static_cast<uint32_t>(m_meshStructures.size());
    memory.posed = static_cast<uint32_t>(m_posed.size());
    memory.places = static_cast<uint32_t>(m_instances.size());
    return memory;
}

void ProbeRayTracer::WriteTraceSet(uint32_t imageIndex, VkBuffer params, VkBuffer lighting, VkBuffer offsets,
                                   VkBuffer hits) {
    FrameResources& frame = m_frames[imageIndex];
    VkWriteDescriptorSetAccelerationStructureKHR asWrite{
        VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    asWrite.accelerationStructureCount = 1;
    asWrite.pAccelerationStructures = &frame.tlas.handle;
    const VkDescriptorBufferInfo paramsInfo{params, 0, VK_WHOLE_SIZE};
    const VkDescriptorBufferInfo lightingInfo{lighting, 0, VK_WHOLE_SIZE};
    const VkDescriptorBufferInfo offsetsInfo{offsets, 0, VK_WHOLE_SIZE};
    const VkDescriptorBufferInfo instancesInfo{frame.instanceData.buffer, 0, VK_WHOLE_SIZE};
    const VkDescriptorBufferInfo hitsInfo{hits, 0, VK_WHOLE_SIZE};
    auto write = [&](uint32_t binding, VkDescriptorType type, const VkDescriptorBufferInfo* buffer) {
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = frame.set;
        w.dstBinding = binding;
        w.descriptorCount = 1;
        w.descriptorType = type;
        w.pBufferInfo = buffer;
        return w;
    };
    VkWriteDescriptorSet sceneWrite = write(kScene, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, nullptr);
    sceneWrite.pNext = &asWrite;
    const VkWriteDescriptorSet writes[] = {
        write(kParams, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &paramsInfo),
        write(kLighting, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &lightingInfo),
        write(kOffsets, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &offsetsInfo),
        sceneWrite,
        write(kInstances, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &instancesInfo),
        write(kHits, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &hitsInfo),
    };
    vkUpdateDescriptorSets(m_device->device, static_cast<uint32_t>(std::size(writes)), writes, 0, nullptr);
}

void ProbeRayTracer::RecordScene(VkCommandBuffer cmd, uint32_t imageIndex) {
    FrameResources& frame = m_frames[imageIndex];
    if (frame.built == m_version) return;
    // Earlier frames may still trace the posed meshes, and their builds used the same scratch memory.
    Barrier(cmd, kBuildStage | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            kBuildAccess | VK_ACCESS_SHADER_READ_BIT, kBuildStage | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            kBuildAccess | VK_ACCESS_SHADER_WRITE_BIT);
    recordPosing(cmd);
    VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geometry.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
    geometry.geometry.instances.data.deviceAddress = bufferAddress(frame.instanceBuffer.buffer);
    VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.geometryCount = 1;
    build.pGeometries = &geometry;
    build.dstAccelerationStructure = frame.tlas.handle;
    build.scratchData.deviceAddress = AlignUp(bufferAddress(m_scratch.buffer), m_scratchAlignment);
    VkAccelerationStructureBuildRangeInfoKHR range{frame.count, 0, 0, 0};
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
    CountAccelerationStructureBuild();
    m_device->RayTracing().cmdBuildAccelerationStructures(cmd, 1, &build, &ranges);
    Barrier(cmd, kBuildStage, kBuildAccess, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
    frame.built = m_version;
}

void ProbeRayTracer::Record(VkCommandBuffer cmd, uint32_t imageIndex, uint32_t tilesX, uint32_t tilesY) {
    FrameResources& frame = m_frames[imageIndex];
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipelineLayout, 0, 1, &frame.set, 0, nullptr);
    Hephaestus::CountDispatch();
    vkCmdDispatch(cmd, tilesX, tilesY, 1);

    VkMemoryBarrier traced{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    traced.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    traced.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                         &traced, 0, nullptr, 0, nullptr);
}

} // namespace Hephaestus
