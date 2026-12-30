// Per-instance data in the main set 0 (engine/Render/RenderBatching.h RenderInstanceRow). An instanced draw's
// firstInstance points into the stream, so stream[gl_InstanceIndex] names the row of each of its instances.
struct InstanceRow {
    mat4 model;
    uint entityId;
    uint flags;
    uint reserved0;
    uint reserved1;
};
layout(std430, set = 0, binding = 7) readonly buffer InstanceRows { InstanceRow rows[]; } instanceRows;
layout(std430, set = 0, binding = 8) readonly buffer InstanceStream { uint rows[]; } instanceStream;

uint currentInstanceRow() { return instanceStream.rows[gl_InstanceIndex]; }
