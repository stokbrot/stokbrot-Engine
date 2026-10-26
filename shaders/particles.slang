// GPU particles (Task 11.6, decision 097). One pool of `capacity` particles in video memory. Every frame, in this order (the C++ side puts a barrier
// between the dispatches):
//   csEmit    one thread per particle to spawn: finds its emitter request, takes the next slot of the free list and initialises the particle with a
//             counter-based hash RNG (emitter seed + running particle index: no wall clock, no atomics that decide values), so a run is reproducible.
//             Threads past the end of the free list drop their particle and count it (control[5]).
//   csSim     one thread per slot: age += dt, the particle dies when age >= life (life is set to 0), otherwise gravity and drag, semi-implicit Euler.
//   csCompact one workgroup of 1024 threads: an exclusive scan over chunks of slots writes the alive list and the free list, both in ascending slot
//             order (so the next frame's spawns take the lowest free slots, and the draw order is the slot order: the picture does not depend on the
//             order GPU threads happened to run in), the indirect draw arguments and the counters the host reads two frames late (stats).
// vsMain / fsMain draw the alive list as camera-facing billboards (or velocity-aligned streaks) with one indirect draw into the HDR scene target
// after the opaque scene: premultiplied blending, so the effect picks alpha (rgb * a, a) or additive (rgb * a, 0) per particle; the fragment fades
// by the distance to the opaque surface behind it (soft particles, which is also their depth test: no depth attachment).

#include "lib/gpu_records.slang"

struct Particle {
    float4 posAge;  // xyz position, w age in seconds
    float4 velLife; // xyz velocity, w lifetime in seconds (<= 0: the slot is free)
    uint4 misc;     // x effect index, y seed (shape and spin are derived from it)
};

struct EffectGpu {
    float4 lifeSpeed; // x, y lifetime min and max (seconds); z, w initial speed min and max (m/s)
    float4 shape;     // x cone half angle (radians) around the emitter's +Z, y spawn radius (m), z drag (1/s), w soft fade distance (m)
    float4 look;      // x size at birth, y size at death (metres across), z streak length per m/s of speed (0 = billboard), w spin (rad/s, random sign)
    float4 gravity;   // xyz acceleration (m/s^2), w 1 = additive
    float4 color0;    // linear rgb (HDR) and opacity at birth
    float4 color1;    // ... at death
};

struct EmitRequest {
    float4 axisX; // the emitter's transform: three axes and the position
    float4 axisY;
    float4 axisZ;
    float4 position;
    uint4 info;   // x effect index, y particles to spawn, z index of the first (running counter of the emitter), w emitter seed
};

struct ParticlePush {
    Particle *particles;
    uint *freeList;
    uint *aliveList;
    Atomic<uint> *control; // 0..3: VkDrawIndirectCommand (6, alive, 0, 0); 4: free slots; 5: spawns dropped this frame; 6: spawns done this frame
    EffectGpu *effects;
    EmitRequest *requests;
    Atomic<uint> *stats;   // host-visible: 0 alive, 1 free, 2 dropped, 3 spawned (this frame)
    SceneGpu *scene;
    uint capacity;
    uint requestCount;
    uint spawnCount;
    float dt;
    uint mode;             // 1 = the debug view: flat additive quads
    uint pad0;
    uint pad1;
    uint pad2;
};
[[vk::push_constant]] ParticlePush pc;

[[vk::binding(0, 0)]] Texture2D<float> sceneDepth;

uint hashU(uint x) {
    x = x * 747796405u + 2891336453u;
    const uint w = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
    return (w >> 22u) ^ w;
}

// a uniform number in [0, 1) from a particle's seed and the number of the draw
float rand01(uint seed, uint k) {
    return float(hashU(seed ^ hashU(k * 0x9E3779B9u + 0x85EBCA6Bu)) >> 8u) * (1.0 / 16777216.0);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csEmit(uint3 id : SV_DispatchThreadID) {
    const uint t = id.x;
    if (t >= pc.spawnCount) {
        return;
    }
    if (t >= pc.control[4].load()) {
        pc.control[5].add(1); // the pool is full
        return;
    }
    uint request = 0;
    uint first = 0;
    for (uint r = 0; r < pc.requestCount; ++r) {
        const uint count = pc.requests[r].info.y;
        if (t < first + count) {
            request = r;
            break;
        }
        first += count;
    }
    EmitRequest req = pc.requests[request];
    EffectGpu fx = pc.effects[req.info.x];
    const uint index = req.info.z + (t - first);
    const uint seed = hashU(req.info.w ^ hashU(index + 0x1234567u));

    const float cosCone = cos(fx.shape.x);
    const float cosTheta = lerp(1.0, cosCone, rand01(seed, 0));
    const float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    const float phi = 6.28318530718 * rand01(seed, 1);
    const float3 local = float3(sinTheta * cos(phi), sinTheta * sin(phi), cosTheta);
    const float3 direction = normalize(req.axisX.xyz * local.x + req.axisY.xyz * local.y + req.axisZ.xyz * local.z);
    // a point in a ball of the spawn radius
    const float cosB = rand01(seed, 2) * 2.0 - 1.0;
    const float sinB = sqrt(max(0.0, 1.0 - cosB * cosB));
    const float phiB = 6.28318530718 * rand01(seed, 3);
    const float3 ball = float3(sinB * cos(phiB), sinB * sin(phiB), cosB) * (fx.shape.y * pow(rand01(seed, 4), 1.0 / 3.0));

    Particle p;
    p.posAge = float4(req.position.xyz + ball, 0.0);
    p.velLife = float4(direction * lerp(fx.lifeSpeed.z, fx.lifeSpeed.w, rand01(seed, 5)), max(fx.lifeSpeed.x + (fx.lifeSpeed.y - fx.lifeSpeed.x) * rand01(seed, 6), 0.001));
    p.misc = uint4(req.info.x, seed, 0, 0);
    pc.particles[pc.freeList[t]] = p;
    pc.control[6].add(1);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csSim(uint3 id : SV_DispatchThreadID) {
    const uint slot = id.x;
    if (slot >= pc.capacity) {
        return;
    }
    Particle p = pc.particles[slot];
    if (p.velLife.w <= 0.0) {
        return;
    }
    p.posAge.w += pc.dt;
    if (p.posAge.w >= p.velLife.w) {
        p.velLife.w = 0.0;
        pc.particles[slot] = p;
        return;
    }
    EffectGpu fx = pc.effects[p.misc.x];
    float3 velocity = p.velLife.xyz + fx.gravity.xyz * pc.dt;
    velocity *= max(0.0, 1.0 - fx.shape.z * pc.dt);
    p.velLife.xyz = velocity;
    p.posAge.xyz += velocity * pc.dt;
    pc.particles[slot] = p;
}

groupshared uint g_scan[1024];

[shader("compute")]
[numthreads(1024, 1, 1)]
void csCompact(uint3 id : SV_GroupThreadID) {
    const uint t = id.x;
    const uint chunk = (pc.capacity + 1023u) / 1024u;
    const uint begin = min(t * chunk, pc.capacity);
    const uint end = min(begin + chunk, pc.capacity);
    uint alive = 0;
    for (uint s = begin; s < end; ++s) {
        alive += pc.particles[s].velLife.w > 0.0 ? 1u : 0u;
    }
    g_scan[t] = alive;
    GroupMemoryBarrierWithGroupSync();
    // inclusive scan (Hillis-Steele), then the exclusive prefix is the value minus our own count
    for (uint offset = 1; offset < 1024u; offset <<= 1) {
        uint add = 0;
        if (t >= offset) {
            add = g_scan[t - offset];
        }
        GroupMemoryBarrierWithGroupSync();
        g_scan[t] += add;
        GroupMemoryBarrierWithGroupSync();
    }
    const uint total = g_scan[1023];
    uint aliveAt = g_scan[t] - alive;
    uint freeAt = begin - aliveAt;
    for (uint s = begin; s < end; ++s) {
        if (pc.particles[s].velLife.w > 0.0) {
            pc.aliveList[aliveAt++] = s;
        } else {
            pc.freeList[freeAt++] = s;
        }
    }
    if (t == 0) {
        const uint dropped = pc.control[5].load();
        const uint spawned = pc.control[6].load();
        pc.control[0].store(6u);
        pc.control[1].store(total);
        pc.control[2].store(0u);
        pc.control[3].store(0u);
        pc.control[4].store(pc.capacity - total);
        pc.control[5].store(0u);
        pc.control[6].store(0u);
        pc.stats[0].store(total);
        pc.stats[1].store(pc.capacity - total);
        pc.stats[2].store(dropped);
        pc.stats[3].store(spawned);
    }
}

struct VsOut {
    float4 position : SV_Position;
    float4 color : TEXCOORD0;
    float2 corner : TEXCOORD1;
    float viewW : TEXCOORD2;
    float softness : TEXCOORD3;
};

static const float2 CORNERS[4] = {float2(-1, -1), float2(1, -1), float2(-1, 1), float2(1, 1)};
static const uint CORNER_OF[6] = {0, 1, 2, 2, 1, 3};

[shader("vertex")]
VsOut vsMain(uint vertexId : SV_VertexID, uint instance : SV_InstanceID) {
    const Particle p = pc.particles[pc.aliveList[instance]];
    const EffectGpu fx = pc.effects[p.misc.x];
    SceneGpu *scene = pc.scene;
    const float t = saturate(p.posAge.w / p.velLife.w);
    const float size = lerp(fx.look.x, fx.look.y, t);
    const float2 corner = CORNERS[CORNER_OF[vertexId]];
    const float4x4 vp = scene->viewProjNoJitter;
    float3 offset;
    if (fx.look.z > 0.0) { // a streak along the velocity, turned to face the camera
        const float speed = length(p.velLife.xyz);
        const float3 axis = speed > 1e-4 ? p.velLife.xyz / speed : float3(0, 1, 0);
        const float3 view = normalize(p.posAge.xyz - scene->cameraExposure.xyz);
        float3 side = cross(axis, view);
        side = length(side) > 1e-4 ? normalize(side) : float3(1, 0, 0);
        offset = axis * (corner.y * (size + speed * fx.look.z) * 0.5) + side * (corner.x * size * 0.5);
    } else {
        const float3 right = normalize(vp[0].xyz);
        const float3 up = normalize(vp[1].xyz);
        const float angle = 6.28318530718 * rand01(p.misc.y, 7) + (rand01(p.misc.y, 8) * 2.0 - 1.0) * fx.look.w * p.posAge.w;
        const float c = cos(angle);
        const float s = sin(angle);
        const float2 rotated = float2(corner.x * c - corner.y * s, corner.x * s + corner.y * c);
        offset = (right * rotated.x + up * rotated.y) * (size * 0.5);
    }
    const float3 world = p.posAge.xyz + offset;
    VsOut output;
    output.position = mul(scene->viewProj, float4(world, 1.0));
    output.viewW = mul(vp, float4(world, 1.0)).w;
    output.corner = corner;
    const float exposure = scene->cameraExposure.w;
    const float4 color = lerp(fx.color0, fx.color1, t);
    // premultiplied: alpha blending uses (rgb * a, a); additive adds rgb * a and leaves what is behind (a = 0)
    output.color = float4(color.rgb * exposure, color.a * (fx.gravity.w > 0.5 ? 0.0 : 1.0));
    output.color.rgb *= color.a;
    output.softness = fx.shape.w;
    return output;
}

[shader("fragment")]
float4 fsMain(VsOut input) : SV_Target {
    if (pc.mode == 1) {
        return float4(0.16, 0.06, 0.01, 0.0); // overdraw: every particle quad adds the same, a lot of layers burn out
    }
    SceneGpu *scene = pc.scene;
    const float4x4 vp = scene->viewProjNoJitter;
    const float3 zRow = vp[2].xyz;
    const float3 wRow = vp[3].xyz;
    const float alpha = dot(zRow, wRow) / dot(wRow, wRow);
    const float beta = vp[2].w - alpha * vp[3].w;
    const float depth = sceneDepth.Load(int3(int2(input.position.xy), 0));
    const float sceneW = beta / max(depth - alpha, 1e-9);
    float fade = input.softness > 0.0 ? saturate((sceneW - input.viewW) / input.softness) : (sceneW > input.viewW ? 1.0 : 0.0);
    const float r = length(input.corner);
    const float shape = saturate((1.0 - r) * 2.5);
    const float a = fade * shape * shape * (3.0 - 2.0 * shape);
    // color.a (alpha mode) was folded into rgb above; scale the whole premultiplied value by the shape and the fade
    return input.color * a;
}
