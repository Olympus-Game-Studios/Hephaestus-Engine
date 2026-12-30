#pragma once
#include <string>
#include <vector>
#include <filesystem>
#include <cstdint>

#include "../Core/Math.h"
#include "../Gfx/Vertex.h"
#include "../Gfx/VulkanBuffer.h"
#include "../Render/RenderVisibility.h"

struct MeshData {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    struct Submesh {
        uint32_t indexOffset = 0;
        uint32_t indexCount = 0;
        int materialSlot = 0;
        std::string name;
        AABB bounds{};
    };
    std::vector<Submesh> submeshes;
    AABB bounds{};

    void Clear() {
        vertices.clear();
        indices.clear();
        submeshes.clear();
        bounds = AABB();
    }
};

// A coarser version of a static mesh (AG1, MeshLod.h): the original's vertices, fewer triangles. Its index ranges sit
// after the original's in the mesh's index buffer, so the original stays at offset 0 (ray tracing and editor tools
// use it).
struct MeshLodLevel {
    float error = 0.0f;  // the largest distance from the original surface, in mesh units
    uint32_t indexOffset = 0;
    uint32_t indexCount = 0;
    std::vector<MeshData::Submesh> submeshes;  // one per original submesh, same materials, offsets into the buffer
};

struct MeshGPU {
    // Read for every draw of every frame, so together at the start.
    VulkanBuffer vertexBuffer;
    VulkanBuffer indexBuffer;
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;
    std::vector<MeshData::Submesh> submeshes;
    std::vector<MeshLodLevel> lods;  // coarser levels, finest first (automatic decimation)
    VkDescriptorSet boneDescriptorSet = VK_NULL_HANDLE;
    int previewLod = -1;             // editor comparison: always draw this level (0 = original); -1 chooses by distance
    bool imported = false;
    bool skinned = false;
    bool lodsFromCache = false;      // read from derived data rather than built when the mesh loaded
    uint32_t boneCount = 0;
    AABB bounds{};
    std::string detailNormals;       // surface detail maps (DetailBake.h PrepareSurfaceDetail); empty without
    uint32_t detailResolution = 0;   // what the surface detail decision measured and chose (editor statistics)
    float detailShadingShare = 0.0f;
    uint64_t detailMapBytes = 0;
    std::string detailReason;
    std::string name;
    std::filesystem::path sourcePath;
    std::string sourceKey;
    /// Skinned: per-bone bind-space bounds and the bounds under the palette in boneBuffer, for culling.
    Hephaestus::SkinBounds skinBounds;
    AABB restPoseBounds = Hephaestus::EmptyAabb();
    VulkanBuffer boneBuffer;
    // Editor only: object-space triangles for probe baking.
    std::vector<Vec3> cpuPositions;
    std::vector<uint32_t> cpuIndices;

    void Destroy(VmaAllocator allocator) {
        vertexBuffer.Destroy(allocator);
        indexBuffer.Destroy(allocator);
        boneBuffer.Destroy(allocator);
        vertexCount = 0;
        indexCount = 0;
        boneCount = 0;
        skinned = false;
        skinBounds = {};
        restPoseBounds = Hephaestus::EmptyAabb();
        boneDescriptorSet = VK_NULL_HANDLE;
        submeshes.clear();
        lods.clear();
        cpuPositions.clear();
        cpuIndices.clear();
        imported = false;
        sourceKey.clear();
        sourcePath.clear();
    }
};
