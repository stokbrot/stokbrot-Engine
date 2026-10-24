// Shared by the task and the mesh stage of the meshlet path (Task 10.6, decision 086). The two stages are separate shader modules: with the task
// stage in the same module, the validation layers take the mesh stage for a reader of DrawIndex.

#include "mesh_common.slang"

struct TaskPayload {
    uint slot;
    uint meshlets[32]; // indices into MeshletTables.meshlets
};

