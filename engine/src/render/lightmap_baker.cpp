#include "stok/render/lightmap_baker.hpp"

#include "gpu/gpu_device_impl.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <glm/glm.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <numeric>

STOK_DEFINE_LOG_CATEGORY(LightmapLog, "lightmap")

namespace stok {

namespace {

using Clock = std::chrono::steady_clock;

double msSince(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    STOK_LOG_ERROR(LightmapLog, "{}", message);
    return false;
}

constexpr float EDGE_MARGIN =
    0.2f; // texels: the closest a texel's sample point gets to the edge of its triangle
constexpr uint32_t RECT_PAD =
    2; // texels kept free on every side of a rectangle (dilation and bilinear filtering live there)
constexpr uint32_t MAX_TEXTURES = 32;  // the shader's texture array
constexpr uint32_t MIN_ATLAS_SIDE = 4; // BC6H blocks are 4x4
constexpr uint32_t MAX_PATHS_PER_DISPATCH =
    3u << 20; // keeps one dispatch well below the driver's timeout

// ---------------------------------------------------------------------------------------------------------------------------------
// GPU records (mirrored by shaders/lightmap_bake.slang)

struct BakeMaterialGpu {
    float baseColor[4];
    float emissiveTex[4];
};
struct BakeLightGpu {
    float positionRange[4];
    float direction[4];
    float radiance[4];
    float spot[4];
};
struct BakeParamsGpu {
    uint64_t texelPos, texelNormal, accum, positions, uv0, indices, triMaterial, materials, lights;
    uint32_t texelCount, lightCount, bounces, seed, pad0, pad1;
    float sunSky[4];
    float skyColor[4];
};
struct BakePushGpu {
    uint64_t params;
    uint32_t sampleOffset;
    uint32_t sampleCount;
};
static_assert(sizeof(BakeMaterialGpu) == 32 && sizeof(BakeLightGpu) == 64 &&
              sizeof(BakeParamsGpu) == 128 && sizeof(BakePushGpu) == 16);

// ---------------------------------------------------------------------------------------------------------------------------------
// Packing

uint32_t ceilPowerOfTwo(uint32_t v) {
    return std::bit_ceil(std::max(v, MIN_ATLAS_SIDE));
}

struct Shelf {
    uint32_t y = 0, height = 0, x = 0;
};
struct AtlasFill {
    std::vector<Shelf> shelves;
    uint32_t nextY = 0;
    uint32_t usedWidth = 0, usedHeight = 0;
};

// Shelf packing into atlases of side `side`: tallest first, the first atlas and shelf with room.
bool shelfPack(const std::vector<LightmapBakeInstance> &sizes, const std::vector<uint32_t> &order,
               uint32_t side, std::vector<LightmapPlacement> &placements,
               std::vector<AtlasFill> &atlases, bool allowMore) {
    placements.assign(sizes.size(), {});
    atlases.clear();
    for (const uint32_t index : order) {
        const uint32_t cellW = sizes[index].width + 2 * RECT_PAD;
        const uint32_t cellH = sizes[index].height + 2 * RECT_PAD;
        if (cellW > side || cellH > side) {
            return false;
        }
        bool placed = false;
        for (size_t a = 0; a < atlases.size() && !placed; ++a) {
            AtlasFill &atlas = atlases[a];
            for (Shelf &shelf : atlas.shelves) {
                if (cellH <= shelf.height && shelf.x + cellW <= side) {
                    placements[index].atlas = static_cast<int32_t>(a);
                    placements[index].x = shelf.x + RECT_PAD;
                    placements[index].y = shelf.y + RECT_PAD;
                    shelf.x += cellW;
                    placed = true;
                    break;
                }
            }
            if (!placed && atlas.nextY + cellH <= side) {
                atlas.shelves.push_back({atlas.nextY, cellH, cellW});
                placements[index].atlas = static_cast<int32_t>(a);
                placements[index].x = RECT_PAD;
                placements[index].y = atlas.nextY + RECT_PAD;
                atlas.nextY += cellH;
                placed = true;
            }
        }
        if (!placed) {
            if (!atlases.empty() && !allowMore) {
                return false;
            }
            AtlasFill atlas;
            atlas.shelves.push_back({0, cellH, cellW});
            atlas.nextY = cellH;
            atlases.push_back(atlas);
            placements[index].atlas = static_cast<int32_t>(atlases.size() - 1);
            placements[index].x = RECT_PAD;
            placements[index].y = RECT_PAD;
        }
        AtlasFill &atlas = atlases[static_cast<size_t>(placements[index].atlas)];
        atlas.usedWidth =
            std::max(atlas.usedWidth, placements[index].x + sizes[index].width + RECT_PAD);
        atlas.usedHeight =
            std::max(atlas.usedHeight, placements[index].y + sizes[index].height + RECT_PAD);
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Rasterising the second UV set into texels

struct TexelGrid {
    std::vector<uint32_t> base; // first texel of each atlas in the arrays below
    std::vector<uint32_t> width, height;
    std::vector<float> position; // 4 per texel: xyz, w = 1 where a triangle covers the texel
    std::vector<float> normal;   // 4 per texel
    std::vector<uint8_t>
        rank; // 0 empty, 1 reached only by the conservative test, 2 centre inside a triangle
    std::vector<float> distance; // rank 1: how far the texel centre is from the triangle (texels)
    uint32_t total = 0;
};

// the point of triangle (a, b, c) nearest to p, as barycentric weights (Ericson, Real-Time
// Collision Detection 5.1.5)
glm::vec3 closestBarycentric(const glm::vec2 &p, const glm::vec2 &a, const glm::vec2 &b,
                             const glm::vec2 &c) {
    const glm::vec2 ab = b - a, ac = c - a, ap = p - a;
    const float d1 = glm::dot(ab, ap), d2 = glm::dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) {
        return {1, 0, 0};
    }
    const glm::vec2 bp = p - b;
    const float d3 = glm::dot(ab, bp), d4 = glm::dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) {
        return {0, 1, 0};
    }
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        const float v = d1 / (d1 - d3);
        return {1 - v, v, 0};
    }
    const glm::vec2 cp = p - c;
    const float d5 = glm::dot(ab, cp), d6 = glm::dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) {
        return {0, 0, 1};
    }
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        const float w = d2 / (d2 - d6);
        return {1 - w, 0, w};
    }
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return {0, 1 - w, w};
    }
    const float denominator = 1.0f / (va + vb + vc);
    const float v = vb * denominator, w = vc * denominator;
    return {1 - v - w, v, w};
}

void rasterizeGeometry(const LightmapBakeGeometry &geometry, const LightmapPlacement &placement,
                       uint32_t atlas, TexelGrid &grid) {
    const uint32_t atlasW = grid.width[atlas], atlasH = grid.height[atlas];
    const uint32_t base = grid.base[atlas];
    const size_t vertexCount = geometry.positions.size() / 3;
    const bool haveNormals = geometry.normals.size() == geometry.positions.size();
    auto position = [&](uint32_t i) {
        return glm::vec3(geometry.positions[3 * i], geometry.positions[3 * i + 1],
                         geometry.positions[3 * i + 2]);
    };
    auto normalOf = [&](uint32_t i) {
        return glm::vec3(geometry.normals[3 * i], geometry.normals[3 * i + 1],
                         geometry.normals[3 * i + 2]);
    };
    auto texelUv = [&](uint32_t i) {
        return glm::vec2(static_cast<float>(placement.x) +
                             geometry.uv1[2 * i] * static_cast<float>(placement.width),
                         static_cast<float>(placement.y) +
                             geometry.uv1[2 * i + 1] * static_cast<float>(placement.height));
    };
    for (size_t t = 0; t + 2 < geometry.indices.size(); t += 3) {
        const uint32_t i0 = geometry.indices[t], i1 = geometry.indices[t + 1],
                       i2 = geometry.indices[t + 2];
        if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) {
            continue;
        }
        const glm::vec2 a = texelUv(i0), b = texelUv(i1), c = texelUv(i2);
        const float twiceArea = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (!(std::fabs(twiceArea) > 1e-8f)) {
            continue;
        }
        const glm::vec3 p0 = position(i0), p1 = position(i1), p2 = position(i2);
        glm::vec3 faceNormal = glm::cross(p1 - p0, p2 - p0);
        faceNormal = glm::dot(faceNormal, faceNormal) > 1e-20f ? glm::normalize(faceNormal)
                                                               : glm::vec3(0, 1, 0);
        const float minX = std::min({a.x, b.x, c.x}) - 1.0f,
                    maxX = std::max({a.x, b.x, c.x}) + 1.0f;
        const float minY = std::min({a.y, b.y, c.y}) - 1.0f,
                    maxY = std::max({a.y, b.y, c.y}) + 1.0f;
        const int x0 = std::max(0, static_cast<int>(std::floor(minX))),
                  x1 = std::min(static_cast<int>(atlasW) - 1, static_cast<int>(std::ceil(maxX)));
        const int y0 = std::max(0, static_cast<int>(std::floor(minY))),
                  y1 = std::min(static_cast<int>(atlasH) - 1, static_cast<int>(std::ceil(maxY)));
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const glm::vec2 centre(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
                const float w0 =
                    ((b.x - centre.x) * (c.y - centre.y) - (b.y - centre.y) * (c.x - centre.x)) /
                    twiceArea;
                const float w1 =
                    ((c.x - centre.x) * (a.y - centre.y) - (c.y - centre.y) * (a.x - centre.x)) /
                    twiceArea;
                const float w2 = 1.0f - w0 - w1;
                const uint32_t texel =
                    base + static_cast<uint32_t>(y) * atlasW + static_cast<uint32_t>(x);
                glm::vec3 weights(w0, w1, w2);
                uint8_t rank = 2;
                float distance = 0.0f;
                if (w0 < -1e-5f || w1 < -1e-5f ||
                    w2 <
                        -1e-5f) { // the centre is outside: does the triangle still touch the texel?
                    weights = closestBarycentric(centre, a, b, c);
                    const glm::vec2 nearest = weights.x * a + weights.y * b + weights.z * c;
                    distance = glm::length(nearest - centre);
                    if (distance > 0.70711f) {
                        continue;
                    }
                    rank = 1;
                }
                if (grid.rank[texel] > rank ||
                    (grid.rank[texel] == rank && (rank == 2 || grid.distance[texel] <= distance))) {
                    continue;
                }
                // A sample that lies on a chart edge sits on the seam to the neighbouring surface
                // (a wall on the floor): its rays start in the other surface's plane, and whether
                // they hit it or fall through is a coin toss per ray (decision 107). Move it
                // inside, at least EDGE_MARGIN texels from every edge (towards the centroid, so the
                // point stays on the triangle).
                {
                    const float edgeLengthBc = glm::length(c - b),
                                edgeLengthCa = glm::length(a - c),
                                edgeLengthAb = glm::length(b - a);
                    const float area2 = std::fabs(twiceArea);
                    const float minWeights[3] = {EDGE_MARGIN * edgeLengthBc / area2,
                                                 EDGE_MARGIN * edgeLengthCa / area2,
                                                 EDGE_MARGIN * edgeLengthAb / area2};
                    float pull = 0.0f;
                    for (int k = 0; k < 3; ++k) {
                        if (weights[k] < minWeights[k]) {
                            pull = std::max(pull, std::min(1.0f, (minWeights[k] - weights[k]) /
                                                                     (1.0f / 3.0f - weights[k])));
                        }
                    }
                    weights = weights * (1.0f - pull) + glm::vec3(1.0f / 3.0f) * pull;
                }
                const glm::vec3 worldPosition = weights.x * p0 + weights.y * p1 + weights.z * p2;
                glm::vec3 n = faceNormal;
                if (haveNormals) {
                    const glm::vec3 interpolated = weights.x * normalOf(i0) +
                                                   weights.y * normalOf(i1) +
                                                   weights.z * normalOf(i2);
                    if (glm::dot(interpolated, interpolated) > 1e-6f) {
                        n = glm::normalize(interpolated);
                    }
                }
                grid.rank[texel] = rank;
                grid.distance[texel] = distance;
                float *position4 = &grid.position[4u * texel];
                position4[0] = worldPosition.x, position4[1] = worldPosition.y,
                position4[2] = worldPosition.z, position4[3] = 1.0f;
                float *normal4 = &grid.normal[4u * texel];
                normal4[0] = n.x, normal4[1] = n.y, normal4[2] = n.z, normal4[3] = 0.0f;
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Denoise (edge-aware a-trous) and dilation

float luminanceOf(const float *rgb) {
    return 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
}

// Three a-trous passes (steps 1, 2, 4) with the 5-tap B3 kernel. A neighbour counts less the
// further it lies from the centre's tangent plane, the more its normal differs and the more its
// brightness differs (relative to the pair's brightness, loose on the first pass and tighter on
// every next one: the input is the indirect light only, whose noise is heavy-tailed, decision 107).
void denoiseAtlas(uint32_t width, uint32_t height, std::vector<float> &rgb, const float *position,
                  const float *normal, const uint8_t *rank) {
    static constexpr float KERNEL[5] = {1.0f / 16.0f, 1.0f / 4.0f, 3.0f / 8.0f, 1.0f / 4.0f,
                                        1.0f / 16.0f};
    std::vector<float> next(rgb.size());
    for (int pass = 0; pass < 3; ++pass) {
        const int step = 1 << pass;
        const float lumTolerance = 2.0f / static_cast<float>(1 << pass);
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t centre = y * width + x;
                if (rank[centre] == 0) {
                    continue;
                }
                const float *cp = &position[4u * centre];
                const float *cn = &normal[4u * centre];
                const float *cc = &rgb[3u * centre];
                const float centreLum = luminanceOf(cc);
                float sum[3] = {0, 0, 0};
                float weightSum = 0.0f;
                for (int dy = -2; dy <= 2; ++dy) {
                    const int ny = static_cast<int>(y) + dy * step;
                    if (ny < 0 || ny >= static_cast<int>(height)) {
                        continue;
                    }
                    for (int dx = -2; dx <= 2; ++dx) {
                        const int nx = static_cast<int>(x) + dx * step;
                        if (nx < 0 || nx >= static_cast<int>(width)) {
                            continue;
                        }
                        const uint32_t other =
                            static_cast<uint32_t>(ny) * width + static_cast<uint32_t>(nx);
                        if (rank[other] == 0) {
                            continue;
                        }
                        const float *op = &position[4u * other];
                        const float *on = &normal[4u * other];
                        const float *oc = &rgb[3u * other];
                        const float planeDistance = cn[0] * (op[0] - cp[0]) +
                                                    cn[1] * (op[1] - cp[1]) +
                                                    cn[2] * (op[2] - cp[2]);
                        const float wPlane =
                            std::exp(-(planeDistance * planeDistance) / (0.05f * 0.05f));
                        const float nDot =
                            std::max(0.0f, cn[0] * on[0] + cn[1] * on[1] + cn[2] * on[2]);
                        const float wNormal = nDot * nDot * nDot * nDot * nDot * nDot * nDot * nDot;
                        const float otherLum = luminanceOf(oc);
                        const float tolerance =
                            lumTolerance * 0.5f * (centreLum + otherLum) + 0.05f;
                        const float lumDelta = (centreLum - otherLum) / tolerance;
                        const float wLum = std::exp(-lumDelta * lumDelta);
                        const float weight =
                            KERNEL[dx + 2] * KERNEL[dy + 2] * wPlane * wNormal * wLum;
                        sum[0] += weight * oc[0], sum[1] += weight * oc[1],
                            sum[2] += weight * oc[2];
                        weightSum += weight;
                    }
                }
                float *out = &next[3u * centre];
                if (weightSum > 1e-8f) {
                    out[0] = sum[0] / weightSum, out[1] = sum[1] / weightSum,
                    out[2] = sum[2] / weightSum;
                } else {
                    out[0] = cc[0], out[1] = cc[1], out[2] = cc[2];
                }
            }
        }
        for (uint32_t i = 0; i < width * height; ++i) { // keep the empty texels as they are
            if (rank[i] != 0) {
                std::copy(next.begin() + 3 * i, next.begin() + 3 * i + 3, rgb.begin() + 3 * i);
            }
        }
    }
}

// Fills the texels no chart covers, up to `rings` texels from a covered one, with the mean of their
// covered neighbours: the padding that keeps bilinear filtering and mip levels from pulling black
// in at chart edges.
void dilateAtlas(uint32_t width, uint32_t height, std::vector<float> &rgb,
                 std::vector<uint8_t> filled, int rings) {
    std::vector<float> next = rgb;
    std::vector<uint8_t> nextFilled = filled;
    for (int ring = 0; ring < rings; ++ring) {
        bool any = false;
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t index = y * width + x;
                if (filled[index] != 0) {
                    continue;
                }
                float sum[3] = {0, 0, 0};
                int count = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = static_cast<int>(x) + dx, ny = static_cast<int>(y) + dy;
                        if (nx < 0 || ny < 0 || nx >= static_cast<int>(width) ||
                            ny >= static_cast<int>(height)) {
                            continue;
                        }
                        const uint32_t other =
                            static_cast<uint32_t>(ny) * width + static_cast<uint32_t>(nx);
                        if (filled[other] != 0) {
                            sum[0] += rgb[3u * other], sum[1] += rgb[3u * other + 1],
                                sum[2] += rgb[3u * other + 2];
                            ++count;
                        }
                    }
                }
                if (count > 0) {
                    const float inverse = 1.0f / static_cast<float>(count);
                    next[3u * index] = sum[0] * inverse, next[3u * index + 1] = sum[1] * inverse,
                              next[3u * index + 2] = sum[2] * inverse;
                    nextFilled[index] = 1;
                    any = true;
                }
            }
        }
        rgb = next;
        filled = nextFilled;
        if (!any) {
            break;
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// GPU helpers

struct BufferRef {
    GpuBufferHandle handle;
    uint64_t address = 0;
    VkBuffer vk = VK_NULL_HANDLE;
};

// Everything the bake creates; released in the destructor (the GPU is idle by then: every submit
// waits for its fence).
class BakeResources {
public:
    explicit BakeResources(GpuDevice &device) : device_(device), gpu_(gpuInternal(device)) {}
    ~BakeResources() {
        device_.waitIdle();
        VkDevice vk = gpu_.device.device;
        for (const VkAccelerationStructureKHR as : accelerationStructures) {
            vkDestroyAccelerationStructureKHR(vk, as, nullptr);
        }
        for (const VkImageView view : views) {
            vkDestroyImageView(vk, view, nullptr);
        }
        if (sampler != VK_NULL_HANDLE) {
            vkDestroySampler(vk, sampler, nullptr);
        }
        if (pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vk, pipeline, nullptr);
        }
        if (pool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(vk, pool, nullptr);
        }
        if (layout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(vk, layout, nullptr);
        }
        if (setLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(vk, setLayout, nullptr);
        }
        if (module != VK_NULL_HANDLE) {
            vkDestroyShaderModule(vk, module, nullptr);
        }
        for (const GpuBufferHandle buffer : buffers) {
            device_.destroyBuffer(buffer);
        }
        for (const GpuImageHandle image : images) {
            device_.destroyImage(image);
        }
    }
    BakeResources(const BakeResources &) = delete;
    BakeResources &operator=(const BakeResources &) = delete;

    // A device-local buffer holding `data` (or zeros / nothing when data is null; at least 16 bytes
    // so no buffer is empty).
    bool makeBuffer(BufferRef *out, const char *name, GpuBufferUsage usage, uint64_t size,
                    const void *data, std::string *error) {
        GpuBufferDesc desc;
        desc.size = std::max<uint64_t>(size, 16);
        desc.usage = usage | GpuBufferUsage::DeviceAddress | GpuBufferUsage::TransferDst;
        desc.location = GpuMemoryLocation::Device;
        desc.tag = GpuMemoryTag::Misc;
        desc.name = std::string("lightmap.") + name;
        out->handle = device_.createBuffer(desc, error);
        if (out->handle.isNull()) {
            return false;
        }
        buffers.push_back(out->handle);
        out->address = device_.bufferAddress(out->handle);
        {
            std::lock_guard lock(gpu_.resourceMutex);
            out->vk = gpu_.buffers.get(out->handle)->buffer;
        }
        if (data != nullptr && size > 0) {
            return device_.uploadToBuffer(out->handle, 0, data, size, error);
        }
        return true;
    }

    GpuDevice &device_;
    GpuDevice::Impl &gpu_;
    std::vector<GpuBufferHandle> buffers;
    std::vector<GpuImageHandle> images;
    std::vector<VkImageView> views;
    std::vector<VkAccelerationStructureKHR> accelerationStructures;
    VkSampler sampler = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkShaderModule module = VK_NULL_HANDLE;
};

void fullBarrier(VkCommandBuffer commands) {
    VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(commands, &dependency);
}

void packFloat3(float *out, const float *values) {
    out[0] = values[0], out[1] = values[1], out[2] = values[2];
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------------------
// Public pieces

void registerLightmapCVars(CVarRegistry &registry) {
    if (registry.exists("lightmap.bake.samples")) {
        return;
    }
    registry.add<int64_t>("lightmap.bake.samples", 256,
                          "Lightmap baker: paths traced per texel, 1..65536 (Task 11.9b)",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 1 && v <= 65536)
                                         ? std::string()
                                         : "must be between 1 and 65536, got " + std::to_string(v);
                          });
    registry.add<int64_t>("lightmap.bake.bounces", 3,
                          "Lightmap baker: surface hits per path, 1..8 (Task 11.9b)", CVAR_NONE,
                          [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 1 && v <= 8)
                                         ? std::string()
                                         : "must be between 1 and 8, got " + std::to_string(v);
                          });
    registry.add<int64_t>("lightmap.bake.seed", 1337,
                          "Lightmap baker: seed of the random numbers; the same seed gives the "
                          "same atlases (Task 11.9b)",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 0 && v <= 4294967295ll)
                                         ? std::string()
                                         : "must be between 0 and 4294967295, got " +
                                               std::to_string(v);
                          });
    registry.add<bool>(
        "lightmap.bake.denoise", true,
        "Lightmap baker: edge-aware a-trous denoise of the traced result (Task 11.9b)");
    registry.add<int64_t>(
        "lightmap.bake.atlas_size", 2048,
        "Lightmap baker: side of the largest atlas, a power of two 64..4096 (Task 11.9b)",
        CVAR_NONE, [](const CVarValue &value) -> std::string {
            const int64_t v = std::get<int64_t>(value);
            return (v >= 64 && v <= 4096 && (v & (v - 1)) == 0)
                       ? std::string()
                       : "must be a power of two between 64 and 4096, got " + std::to_string(v);
        });
    registry.add<double>("lightmap.bake.texel_density", 1.0,
                         "Lightmap baker: multiplies the lightmap size of every instance (the "
                         "cooked texels per metre times this) (Task 11.9b)",
                         CVAR_NONE, [](const CVarValue &value) -> std::string {
                             const double v = std::get<double>(value);
                             return (v >= 0.05 && v <= 16.0)
                                        ? std::string()
                                        : "must be between 0.05 and 16, got " + std::to_string(v);
                         });
}

bool packLightmapRects(const std::vector<LightmapBakeInstance> &sizes, uint32_t maxAtlasSize,
                       LightmapPacking *out, std::string *error) {
    STOK_PROFILE_ZONE("pack lightmaps");
    out->placements.clear();
    out->atlasSizes.clear();
    if (sizes.empty()) {
        return true;
    }
    maxAtlasSize = std::max(MIN_ATLAS_SIDE, std::bit_floor(maxAtlasSize));
    std::vector<uint32_t> order(sizes.size());
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(),
                     [&](uint32_t l, uint32_t r) { return sizes[l].height > sizes[r].height; });
    for (const LightmapBakeInstance &size : sizes) {
        if (size.width == 0 || size.height == 0 || size.width + 2 * RECT_PAD > maxAtlasSize ||
            size.height + 2 * RECT_PAD > maxAtlasSize) {
            if (error != nullptr) {
                *error = std::format("a lightmap of {}x{} texels does not fit an atlas of {} (with "
                                     "{} texels of margin)",
                                     size.width, size.height, maxAtlasSize, RECT_PAD);
            }
            return false;
        }
    }
    std::vector<AtlasFill> atlases;
    uint32_t side = MIN_ATLAS_SIDE;
    bool packed = false;
    for (; side <= maxAtlasSize && !packed; side *= 2) {
        packed = shelfPack(sizes, order, side, out->placements, atlases, false);
        if (packed) {
            break;
        }
    }
    if (!packed) {
        side = maxAtlasSize;
        packed = shelfPack(sizes, order, side, out->placements, atlases, true);
    }
    if (!packed) {
        if (error != nullptr) {
            *error = "the lightmaps cannot be packed";
        }
        return false;
    }
    for (const AtlasFill &atlas : atlases) {
        out->atlasSizes.emplace_back(std::min(side, ceilPowerOfTwo(atlas.usedWidth)),
                                     std::min(side, ceilPowerOfTwo(atlas.usedHeight)));
    }
    for (size_t i = 0; i < sizes.size(); ++i) {
        LightmapPlacement &p = out->placements[i];
        p.width = sizes[i].width;
        p.height = sizes[i].height;
        const auto [atlasW, atlasH] = out->atlasSizes[static_cast<size_t>(p.atlas)];
        p.scaleOffset[0] = static_cast<float>(p.width) / static_cast<float>(atlasW);
        p.scaleOffset[1] = static_cast<float>(p.height) / static_cast<float>(atlasH);
        p.scaleOffset[2] = static_cast<float>(p.x) / static_cast<float>(atlasW);
        p.scaleOffset[3] = static_cast<float>(p.y) / static_cast<float>(atlasH);
    }
    return true;
}

void publishLightmapStats(const LightmapBakeStats &stats, FrameStats &out) {
    out.setCounter("lightmaps.bake_ms", static_cast<int64_t>(std::llround(stats.totalMs)));
    out.setCounter("lightmaps.texels", stats.texels);
    out.setCounter("lightmaps.rays", stats.rays);
    out.setCounter("lightmaps.atlases", stats.atlases);
    out.setCounter("lightmaps.triangles", stats.triangles);
    out.setCounter("lightmaps.instances", stats.instances);
    out.setCounter("lightmaps.samples", stats.samples);
    out.setCounter("lightmaps.pack_ms", static_cast<int64_t>(std::llround(stats.packMs)));
    out.setCounter("lightmaps.raster_ms", static_cast<int64_t>(std::llround(stats.rasterMs)));
    out.setCounter("lightmaps.accel_ms", static_cast<int64_t>(std::llround(stats.accelerationMs)));
    out.setCounter("lightmaps.trace_ms", static_cast<int64_t>(std::llround(stats.traceMs)));
    out.setCounter("lightmaps.denoise_ms", static_cast<int64_t>(std::llround(stats.denoiseMs)));
}

bool bakeLightmaps(GpuDevice &device, Vfs &vfs, const LightmapBakeInput &input,
                   LightmapBakeResult *out, std::string *error) {
    STOK_PROFILE_ZONE("bake lightmaps");
    const Clock::time_point totalStart = Clock::now();
    *out = {};
    if (!device.info().rayQuery) {
        return failWith(error, "this GPU (or this device) has no VK_KHR_acceleration_structure and "
                               "VK_KHR_ray_query: the lightmap baker cannot run");
    }
    if (input.instances.empty()) {
        return failWith(error, "nothing to bake: no static mesh with lightmap UVs");
    }
    const LightmapBakeSettings &settings = input.settings;
    LightmapBakeStats &stats = out->stats;
    stats.instances = static_cast<int64_t>(input.instances.size());
    stats.samples = settings.samples;

    // --- pack
    // ---------------------------------------------------------------------------------------------------------------------
    LightmapPacking packing;
    {
        const Clock::time_point start = Clock::now();
        std::string packError;
        if (!packLightmapRects(input.instances, settings.maxAtlasSize, &packing, &packError)) {
            return failWith(error, packError);
        }
        stats.packMs = msSince(start);
    }
    out->placements = packing.placements;
    stats.atlases = static_cast<int64_t>(packing.atlasSizes.size());

    // --- rasterise the second UV set
    // --------------------------------------------------------------------------------------------
    TexelGrid grid;
    {
        STOK_PROFILE_ZONE("rasterize lightmap uvs");
        const Clock::time_point start = Clock::now();
        for (const auto &[w, h] : packing.atlasSizes) {
            grid.base.push_back(grid.total);
            grid.width.push_back(w);
            grid.height.push_back(h);
            grid.total += w * h;
        }
        grid.position.assign(4ull * grid.total, 0.0f);
        grid.normal.assign(4ull * grid.total, 0.0f);
        grid.rank.assign(grid.total, 0);
        grid.distance.assign(grid.total, 0.0f);
        for (const LightmapBakeGeometry &geometry : input.geometries) {
            if (geometry.instance < 0 ||
                static_cast<size_t>(geometry.instance) >= input.instances.size() ||
                geometry.uv1.size() != geometry.positions.size() / 3 * 2 || geometry.uv1.empty()) {
                continue;
            }
            const LightmapPlacement &placement =
                packing.placements[static_cast<size_t>(geometry.instance)];
            rasterizeGeometry(geometry, placement, static_cast<uint32_t>(placement.atlas), grid);
        }
        for (uint32_t i = 0; i < grid.total; ++i) {
            stats.texels += grid.rank[i] != 0 ? 1 : 0;
        }
        stats.rasterMs = msSince(start);
    }
    if (stats.texels == 0) {
        return failWith(error, "no texel is covered by a triangle: do the geometries have lightmap "
                               "UVs (uv1) in 0..1?");
    }

    // --- scene geometry for the GPU
    // ---------------------------------------------------------------------------------------------------
    std::vector<float> positions, uv0;
    std::vector<uint32_t> indices, triMaterial;
    for (const LightmapBakeGeometry &geometry : input.geometries) {
        const uint32_t vertexBase = static_cast<uint32_t>(positions.size() / 3);
        const size_t vertexCount = geometry.positions.size() / 3;
        positions.insert(positions.end(), geometry.positions.begin(),
                         geometry.positions.begin() + static_cast<std::ptrdiff_t>(3 * vertexCount));
        for (size_t v = 0; v < vertexCount; ++v) {
            const bool haveUv = geometry.uv0.size() >= 2 * vertexCount;
            uv0.push_back(haveUv ? geometry.uv0[2 * v] : 0.0f);
            uv0.push_back(haveUv ? geometry.uv0[2 * v + 1] : 0.0f);
        }
        const uint32_t material =
            input.materials.empty()
                ? 0u
                : std::min<uint32_t>(geometry.material,
                                     static_cast<uint32_t>(input.materials.size() - 1));
        for (size_t t = 0; t + 2 < geometry.indices.size(); t += 3) {
            const uint32_t i0 = geometry.indices[t], i1 = geometry.indices[t + 1],
                           i2 = geometry.indices[t + 2];
            if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) {
                continue;
            }
            indices.push_back(vertexBase + i0);
            indices.push_back(vertexBase + i1);
            indices.push_back(vertexBase + i2);
            triMaterial.push_back(material);
        }
    }
    const uint32_t triangleCount = static_cast<uint32_t>(indices.size() / 3);
    if (triangleCount == 0) {
        return failWith(error, "the scene has no triangles");
    }
    stats.triangles = triangleCount;

    BakeResources res(device);
    GpuDevice::Impl &gpu = res.gpu_;
    VkDevice vk = gpu.device.device;
    std::string message;

    // materials, lights, environment
    std::vector<BakeMaterialGpu> materials;
    std::vector<const TextureData *> textures;
    for (const TextureData *texture : input.textures) {
        if (textures.size() < MAX_TEXTURES) {
            textures.push_back(texture);
        } else {
            STOK_LOG_WARN(
                LightmapLog,
                "more than {} albedo textures: the rest are baked as their base colour factor",
                MAX_TEXTURES);
            break;
        }
    }
    for (const LightmapBakeMaterial &material : input.materials) {
        BakeMaterialGpu record{};
        packFloat3(record.baseColor, material.baseColor);
        record.baseColor[3] = 1.0f;
        packFloat3(record.emissiveTex, material.emissive);
        const bool textured = material.texture >= 0 &&
                              static_cast<size_t>(material.texture) < textures.size() &&
                              textures[static_cast<size_t>(material.texture)] != nullptr;
        record.emissiveTex[3] = textured ? static_cast<float>(material.texture) : -1.0f;
        materials.push_back(record);
    }
    if (materials.empty()) {
        BakeMaterialGpu record{};
        record.baseColor[0] = record.baseColor[1] = record.baseColor[2] = record.baseColor[3] =
            1.0f;
        record.emissiveTex[3] = -1.0f;
        materials.push_back(record);
    }
    std::vector<BakeLightGpu> lights;
    for (const RenderLight &light : input.lights) {
        BakeLightGpu record{};
        std::copy(light.position, light.position + 3, record.positionRange);
        record.positionRange[3] = light.range;
        glm::vec3 direction(light.direction[0], light.direction[1], light.direction[2]);
        direction = glm::dot(direction, direction) > 1e-12f ? glm::normalize(direction)
                                                            : glm::vec3(0.0f, -1.0f, 0.0f);
        std::memcpy(record.direction, &direction[0], 3 * sizeof(float));
        for (int c = 0; c < 3; ++c) {
            record.radiance[c] = light.color[c] * light.intensity;
        }
        const float outer = glm::radians(std::clamp(light.outerConeDegrees, 0.1f, 89.9f));
        const float inner = std::min(glm::radians(std::max(light.innerConeDegrees, 0.0f)), outer);
        record.spot[0] = 1.0f / std::max(0.001f, std::cos(inner) - std::cos(outer));
        record.spot[1] = -std::cos(outer) * record.spot[0];
        record.spot[2] = light.type == LightType::Directional ? 0.0f
                         : light.type == LightType::Spot      ? 2.0f
                                                              : 1.0f;
        lights.push_back(record);
    }
    BakeParamsGpu params{};
    {
        const EnvironmentSettings &environment = input.environment;
        const glm::vec3 sun =
            glm::dot(glm::vec3(environment.sunDirection[0], environment.sunDirection[1],
                               environment.sunDirection[2]),
                     glm::vec3(environment.sunDirection[0], environment.sunDirection[1],
                               environment.sunDirection[2])) > 1e-12f
                ? glm::normalize(glm::vec3(environment.sunDirection[0], environment.sunDirection[1],
                                           environment.sunDirection[2]))
                : glm::vec3(0, 1, 0);
        params.sunSky[0] = sun.x, params.sunSky[1] = sun.y, params.sunSky[2] = sun.z;
        if (environment.mode == EnvironmentMode::Sky) {
            params.sunSky[3] = 2.0f;
            params.skyColor[0] = params.skyColor[1] = params.skyColor[2] = environment.intensity;
        } else if (environment.mode != EnvironmentMode::Off) { // Color (an HDRI is treated as its
                                                               // average: a constant colour)
            params.sunSky[3] = 1.0f;
            for (int c = 0; c < 3; ++c) {
                params.skyColor[c] = environment.mode == EnvironmentMode::Color
                                         ? environment.color[c] * environment.intensity
                                         : 0.5f * environment.intensity;
            }
        }
    }

    // --- acceleration structures
    // --------------------------------------------------------------------------------------------------
    BufferRef positionBuffer, indexBuffer, uv0Buffer, triMaterialBuffer, materialBuffer,
        lightBuffer;
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    {
        STOK_PROFILE_ZONE("build acceleration structures");
        const Clock::time_point start = Clock::now();
        if (!res.makeBuffer(&positionBuffer, "positions",
                            GpuBufferUsage::Storage | GpuBufferUsage::AccelerationInput,
                            positions.size() * sizeof(float), positions.data(), error) ||
            !res.makeBuffer(&indexBuffer, "indices",
                            GpuBufferUsage::Storage | GpuBufferUsage::AccelerationInput,
                            indices.size() * sizeof(uint32_t), indices.data(), error) ||
            !res.makeBuffer(&uv0Buffer, "uv0", GpuBufferUsage::Storage, uv0.size() * sizeof(float),
                            uv0.data(), error) ||
            !res.makeBuffer(&triMaterialBuffer, "tri_material", GpuBufferUsage::Storage,
                            triMaterial.size() * sizeof(uint32_t), triMaterial.data(), error) ||
            !res.makeBuffer(&materialBuffer, "materials", GpuBufferUsage::Storage,
                            materials.size() * sizeof(BakeMaterialGpu), materials.data(), error) ||
            !res.makeBuffer(&lightBuffer, "lights", GpuBufferUsage::Storage,
                            lights.size() * sizeof(BakeLightGpu),
                            lights.empty() ? nullptr : lights.data(), error)) {
            return false;
        }
        VkPhysicalDeviceAccelerationStructurePropertiesKHR asProperties{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties.pNext = &asProperties;
        vkGetPhysicalDeviceProperties2(gpu.device.physical_device.physical_device, &properties);
        const uint64_t scratchAlignment =
            std::max<uint64_t>(asProperties.minAccelerationStructureScratchOffsetAlignment, 1);

        // bottom level: every triangle of the scene in one geometry (opaque), one instance
        VkAccelerationStructureGeometryKHR geometry{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        geometry.geometry.triangles = {
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
        geometry.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        geometry.geometry.triangles.vertexData.deviceAddress = positionBuffer.address;
        geometry.geometry.triangles.vertexStride = 3 * sizeof(float);
        geometry.geometry.triangles.maxVertex = static_cast<uint32_t>(positions.size() / 3 - 1);
        geometry.geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
        geometry.geometry.triangles.indexData.deviceAddress = indexBuffer.address;
        VkAccelerationStructureBuildGeometryInfoKHR blasInfo{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        blasInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        blasInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        blasInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        blasInfo.geometryCount = 1;
        blasInfo.pGeometries = &geometry;
        VkAccelerationStructureBuildSizesInfoKHR blasSizes{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(vk, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                &blasInfo, &triangleCount, &blasSizes);
        BufferRef blasBuffer, blasScratch;
        if (!res.makeBuffer(&blasBuffer, "blas", GpuBufferUsage::AccelerationStructure,
                            blasSizes.accelerationStructureSize, nullptr, error) ||
            !res.makeBuffer(&blasScratch, "blas_scratch", GpuBufferUsage::Storage,
                            blasSizes.buildScratchSize + scratchAlignment, nullptr, error)) {
            return false;
        }
        VkAccelerationStructureCreateInfoKHR blasCreate{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        blasCreate.buffer = blasBuffer.vk;
        blasCreate.size = blasSizes.accelerationStructureSize;
        blasCreate.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        VkAccelerationStructureKHR blas = VK_NULL_HANDLE;
        if (vkCreateAccelerationStructureKHR(vk, &blasCreate, nullptr, &blas) != VK_SUCCESS) {
            return failWith(error, "cannot create the bottom level acceleration structure");
        }
        res.accelerationStructures.push_back(blas);
        blasInfo.dstAccelerationStructure = blas;
        blasInfo.scratchData.deviceAddress =
            (blasScratch.address + scratchAlignment - 1) / scratchAlignment * scratchAlignment;
        VkAccelerationStructureDeviceAddressInfoKHR blasAddressInfo{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        blasAddressInfo.accelerationStructure = blas;
        const VkDeviceAddress blasAddress =
            vkGetAccelerationStructureDeviceAddressKHR(vk, &blasAddressInfo);

        // top level: one instance of it
        VkAccelerationStructureInstanceKHR instance{};
        instance.transform.matrix[0][0] = instance.transform.matrix[1][1] =
            instance.transform.matrix[2][2] = 1.0f;
        instance.instanceCustomIndex = 0;
        instance.mask = 0xFF;
        instance.instanceShaderBindingTableRecordOffset = 0;
        instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        instance.accelerationStructureReference = blasAddress;
        BufferRef instanceBuffer;
        if (!res.makeBuffer(&instanceBuffer, "tlas_instances", GpuBufferUsage::AccelerationInput,
                            sizeof(instance), &instance, error)) {
            return false;
        }
        VkAccelerationStructureGeometryKHR instanceGeometry{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        instanceGeometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        instanceGeometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        instanceGeometry.geometry.instances = {
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
        instanceGeometry.geometry.instances.data.deviceAddress = instanceBuffer.address;
        VkAccelerationStructureBuildGeometryInfoKHR tlasInfo{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        tlasInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        tlasInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        tlasInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        tlasInfo.geometryCount = 1;
        tlasInfo.pGeometries = &instanceGeometry;
        const uint32_t instanceCount = 1;
        VkAccelerationStructureBuildSizesInfoKHR tlasSizes{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(vk, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                &tlasInfo, &instanceCount, &tlasSizes);
        BufferRef tlasBuffer, tlasScratch;
        if (!res.makeBuffer(&tlasBuffer, "tlas", GpuBufferUsage::AccelerationStructure,
                            tlasSizes.accelerationStructureSize, nullptr, error) ||
            !res.makeBuffer(&tlasScratch, "tlas_scratch", GpuBufferUsage::Storage,
                            tlasSizes.buildScratchSize + scratchAlignment, nullptr, error)) {
            return false;
        }
        VkAccelerationStructureCreateInfoKHR tlasCreate{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        tlasCreate.buffer = tlasBuffer.vk;
        tlasCreate.size = tlasSizes.accelerationStructureSize;
        tlasCreate.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        if (vkCreateAccelerationStructureKHR(vk, &tlasCreate, nullptr, &tlas) != VK_SUCCESS) {
            return failWith(error, "cannot create the top level acceleration structure");
        }
        res.accelerationStructures.push_back(tlas);
        tlasInfo.dstAccelerationStructure = tlas;
        tlasInfo.scratchData.deviceAddress =
            (tlasScratch.address + scratchAlignment - 1) / scratchAlignment * scratchAlignment;

        const VkAccelerationStructureBuildRangeInfoKHR blasRange{triangleCount, 0, 0, 0};
        const VkAccelerationStructureBuildRangeInfoKHR tlasRange{1, 0, 0, 0};
        const VkAccelerationStructureBuildRangeInfoKHR *blasRanges[] = {&blasRange};
        const VkAccelerationStructureBuildRangeInfoKHR *tlasRanges[] = {&tlasRange};
        const bool built = gpu.submitOneShot(
            [&](VkCommandBuffer commands) {
                fullBarrier(commands);
                vkCmdBuildAccelerationStructuresKHR(commands, 1, &blasInfo, blasRanges);
                fullBarrier(commands);
                vkCmdBuildAccelerationStructuresKHR(commands, 1, &tlasInfo, tlasRanges);
                fullBarrier(commands);
            },
            message);
        if (!built) {
            return failWith(error, "acceleration structure build failed: " + message);
        }
        stats.accelerationMs = msSince(start);
        STOK_LOG_INFO(LightmapLog,
                      "acceleration structure: {} triangles, BLAS {} KiB, TLAS {} KiB, {:.1f} ms",
                      triangleCount, blasSizes.accelerationStructureSize / 1024,
                      tlasSizes.accelerationStructureSize / 1024, stats.accelerationMs);
    }

    // --- textures
    // ----------------------------------------------------------------------------------------------------------------------
    {
        VkSampler sampler = VK_NULL_HANDLE;
        GpuSamplerDesc samplerDesc;
        samplerDesc.address = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        samplerDesc.name = "lightmap.sampler";
        sampler = gpu.createSampler(samplerDesc, message);
        if (sampler == VK_NULL_HANDLE) {
            return failWith(error, message);
        }
        res.sampler = sampler;
    }
    std::vector<VkImageView> textureViews;
    for (size_t t = 0; t < textures.size(); ++t) {
        const TextureData *texture = textures[t];
        VkImageView view = VK_NULL_HANDLE;
        if (texture != nullptr && texture->width > 0 && texture->height > 0 &&
            !texture->pixels.empty()) {
            GpuImageDesc desc;
            desc.width = texture->width;
            desc.height = texture->height;
            desc.format = texture->format;
            desc.mipLevels = texture->mipLevels > 0
                                 ? texture->mipLevels
                                 : (texture->generateMips
                                        ? GpuDevice::mipLevelCount(texture->width, texture->height)
                                        : 1u);
            desc.usage =
                GpuImageUsage::Sampled | GpuImageUsage::TransferDst | GpuImageUsage::TransferSrc;
            desc.tag = GpuMemoryTag::Texture;
            desc.name = std::format("lightmap.albedo.{}", t);
            const GpuImageHandle image = device.createImage(desc, &message);
            if (!image.isNull()) {
                res.images.push_back(image);
                const bool uploaded = texture->mipLevels > 0
                                          ? device.uploadMipChain(image, texture->pixels.data(),
                                                                  texture->pixels.size(), &message)
                                          : device.uploadToImage(image, texture->pixels.data(),
                                                                 texture->pixels.size(),
                                                                 texture->generateMips, &message);
                GpuImageViewDesc viewDesc;
                viewDesc.mipCount = desc.mipLevels;
                viewDesc.name = desc.name + ".view";
                if (uploaded) {
                    view = gpu.createImageView(image, viewDesc, message);
                }
            }
            if (view == VK_NULL_HANDLE) {
                STOK_LOG_WARN(LightmapLog,
                              "albedo texture {} is not usable ({}): its material bakes as the "
                              "base colour factor",
                              t, message);
                for (BakeMaterialGpu &record : materials) {
                    if (static_cast<size_t>(record.emissiveTex[3]) == t &&
                        record.emissiveTex[3] >= 0.0f) {
                        record.emissiveTex[3] = -1.0f;
                    }
                }
            } else {
                res.views.push_back(view);
            }
        }
        textureViews.push_back(view);
    }
    if (!materials.empty()) { // textures that failed above changed the records
        BufferRef refreshed;
        if (!device.uploadToBuffer(materialBuffer.handle, 0, materials.data(),
                                   materials.size() * sizeof(BakeMaterialGpu), error)) {
            return false;
        }
    }

    // --- pipeline and descriptors
    // -----------------------------------------------------------------------------------------------------
    {
        std::string readError;
        const std::optional<std::vector<uint8_t>> spirv =
            vfs.readFile("engine://shaders/lightmap_bake.spv", &readError);
        if (!spirv) {
            return failWith(error,
                            std::format("cannot load shader engine://shaders/lightmap_bake.spv: {}",
                                        readError));
        }
        res.module =
            gpu.createShaderModule(spirv->data(), spirv->size(), "lightmap_bake.spv", message);
        if (res.module == VK_NULL_HANDLE) {
            return failWith(error, message);
        }
        VkDescriptorSetLayoutBinding bindings[3]{};
        bindings[0] = {0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1,
                       VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        bindings[1] = {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        bindings[2] = {2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_TEXTURES,
                       VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        const VkDescriptorBindingFlags bindingFlags[3] = {
            0, 0, VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT};
        VkDescriptorSetLayoutBindingFlagsCreateInfo flags{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        flags.bindingCount = 3;
        flags.pBindingFlags = bindingFlags;
        VkDescriptorSetLayoutCreateInfo setInfo{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        setInfo.pNext = &flags;
        setInfo.bindingCount = 3;
        setInfo.pBindings = bindings;
        bool ok = vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &res.setLayout) == VK_SUCCESS;
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(BakePushGpu)};
        VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layoutInfo.setLayoutCount = 1;
        layoutInfo.pSetLayouts = &res.setLayout;
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &range;
        ok = ok && vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &res.layout) == VK_SUCCESS;
        const VkDescriptorPoolSize poolSizes[] = {
            {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1},
            {VK_DESCRIPTOR_TYPE_SAMPLER, 1},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_TEXTURES}};
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 3;
        poolInfo.pPoolSizes = poolSizes;
        ok = ok && vkCreateDescriptorPool(vk, &poolInfo, nullptr, &res.pool) == VK_SUCCESS;
        if (!ok) {
            return failWith(error, "cannot create the baker's descriptors");
        }
        res.pipeline = gpu.createComputePipeline(res.layout, res.module, "main",
                                                 "pipeline.lightmap_bake", message);
        if (res.pipeline == VK_NULL_HANDLE) {
            return failWith(error, message);
        }
    }
    VkDescriptorSet set = VK_NULL_HANDLE;
    {
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = res.pool;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &res.setLayout;
        if (vkAllocateDescriptorSets(vk, &allocate, &set) != VK_SUCCESS) {
            return failWith(error, "cannot allocate the baker's descriptor set");
        }
        VkWriteDescriptorSetAccelerationStructureKHR asWrite{
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
        asWrite.accelerationStructureCount = 1;
        asWrite.pAccelerationStructures = &tlas;
        VkDescriptorImageInfo samplerInfo{res.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        std::vector<VkDescriptorImageInfo> imageInfos;
        for (const VkImageView view : textureViews) {
            if (view != VK_NULL_HANDLE) {
                imageInfos.push_back(
                    {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            }
        }
        std::vector<VkWriteDescriptorSet> writes;
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        write.pNext = &asWrite;
        writes.push_back(write);
        write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = 1;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        write.pImageInfo = &samplerInfo;
        writes.push_back(write);
        // the texture slots are written one by one: a slot whose texture failed stays unwritten
        // (the binding is partially bound)
        uint32_t written = 0;
        for (uint32_t t = 0; t < textureViews.size(); ++t) {
            if (textureViews[t] == VK_NULL_HANDLE) {
                continue;
            }
            write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = set;
            write.dstBinding = 2;
            write.dstArrayElement = t;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            write.pImageInfo = &imageInfos[written++];
            writes.push_back(write);
        }
        vkUpdateDescriptorSets(vk, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    }

    // --- trace
    // ---------------------------------------------------------------------------------------------------------------------------
    BufferRef texelPosBuffer, texelNormalBuffer, accumBuffer, paramsBuffer, readbackRef;
    const uint64_t accumBytes = 32ull * grid.total; // two float4 per texel: [0] the radiance sum
                                                    // and the ray count, [1] the direct light sum
    if (!res.makeBuffer(&texelPosBuffer, "texel_position", GpuBufferUsage::Storage,
                        16ull * grid.total, grid.position.data(), error) ||
        !res.makeBuffer(&texelNormalBuffer, "texel_normal", GpuBufferUsage::Storage,
                        16ull * grid.total, grid.normal.data(), error) ||
        !res.makeBuffer(&accumBuffer, "accum",
                        GpuBufferUsage::Storage | GpuBufferUsage::TransferSrc, accumBytes, nullptr,
                        error)) {
        return false;
    }
    GpuBufferHandle readback;
    {
        GpuBufferDesc desc;
        desc.size = accumBytes;
        desc.usage = GpuBufferUsage::TransferDst;
        desc.location = GpuMemoryLocation::Readback;
        desc.tag = GpuMemoryTag::Readback;
        desc.name = "lightmap.readback";
        readback = device.createBuffer(desc, error);
        if (readback.isNull()) {
            return false;
        }
        res.buffers.push_back(readback);
    }
    VkBuffer readbackVk = VK_NULL_HANDLE;
    {
        std::lock_guard lock(gpu.resourceMutex);
        readbackVk = gpu.buffers.get(readback)->buffer;
    }
    params.texelPos = texelPosBuffer.address;
    params.texelNormal = texelNormalBuffer.address;
    params.accum = accumBuffer.address;
    params.positions = positionBuffer.address;
    params.uv0 = uv0Buffer.address;
    params.indices = indexBuffer.address;
    params.triMaterial = triMaterialBuffer.address;
    params.materials = materialBuffer.address;
    params.lights = lightBuffer.address;
    params.texelCount = grid.total;
    params.lightCount = static_cast<uint32_t>(lights.size());
    params.bounces = std::max<uint32_t>(1, settings.bounces);
    params.seed = settings.seed;
    if (!res.makeBuffer(&paramsBuffer, "params", GpuBufferUsage::Storage, sizeof(params), &params,
                        error)) {
        return false;
    }

    {
        STOK_PROFILE_ZONE("trace lightmaps");
        const Clock::time_point start = Clock::now();
        const uint32_t totalSamples = std::max<uint32_t>(1, settings.samples);
        const uint32_t batch = static_cast<uint32_t>(std::clamp<uint64_t>(
            MAX_PATHS_PER_DISPATCH / std::max<int64_t>(stats.texels, 1), 1, totalSamples));
        const uint32_t groups = (grid.total + 63) / 64;
        bool first = true;
        for (uint32_t offset = 0; offset < totalSamples; offset += batch) {
            const BakePushGpu push{paramsBuffer.address, offset,
                                   std::min(batch, totalSamples - offset)};
            const bool ok = gpu.submitOneShot(
                [&](VkCommandBuffer commands) {
                    if (first) {
                        vkCmdFillBuffer(commands, accumBuffer.vk, 0, accumBytes, 0);
                    }
                    fullBarrier(commands);
                    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, res.pipeline);
                    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, res.layout, 0,
                                            1, &set, 0, nullptr);
                    vkCmdPushConstants(commands, res.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                       sizeof(push), &push);
                    vkCmdDispatch(commands, groups, 1, 1);
                    fullBarrier(commands);
                },
                message);
            if (!ok) {
                return failWith(error, "the bake dispatch failed: " + message);
            }
            first = false;
        }
        const bool copied = gpu.submitOneShot(
            [&](VkCommandBuffer commands) {
                fullBarrier(commands);
                const VkBufferCopy region{0, 0, accumBytes};
                vkCmdCopyBuffer(commands, accumBuffer.vk, readbackVk, 1, &region);
                fullBarrier(commands);
            },
            message);
        if (!copied) {
            return failWith(error, "cannot read the bake back: " + message);
        }
        stats.traceMs = msSince(start);
    }

    // --- collect, denoise, dilate
    // ---------------------------------------------------------------------------------------------------------
    const float *accum = static_cast<const float *>(device.mappedData(readback));
    if (accum == nullptr) {
        return failWith(error, "the readback buffer is not mapped");
    }
    const float inverseSamples = 1.0f / static_cast<float>(std::max<uint32_t>(1, settings.samples));
    for (size_t a = 0; a < packing.atlasSizes.size(); ++a) {
        const uint32_t w = grid.width[a], h = grid.height[a], base = grid.base[a];
        LightmapAtlasResult atlas;
        atlas.width = w;
        atlas.height = h;
        atlas.rgb.assign(3ull * w * h, 0.0f);
        std::vector<float> directRgb(3ull * w * h, 0.0f);
        for (uint32_t i = 0; i < w * h; ++i) {
            const float *texel = accum + 8ull * (base + i);
            if (grid.rank[base + i] != 0) {
                for (int c = 0; c < 3; ++c) {
                    const float v = texel[c] * inverseSamples;
                    const float direct = texel[4 + c] * inverseSamples;
                    atlas.rgb[3ull * i + static_cast<size_t>(c)] = std::isfinite(v) ? v : 0.0f;
                    directRgb[3ull * i + static_cast<size_t>(c)] =
                        std::isfinite(direct)
                            ? std::min(direct, atlas.rgb[3ull * i + static_cast<size_t>(c)])
                            : 0.0f;
                }
            }
            stats.rays += static_cast<int64_t>(texel[3]);
        }
        {
            STOK_PROFILE_ZONE("denoise and dilate lightmap");
            const Clock::time_point start = Clock::now();
            if (settings.denoise) { // only the indirect part is noisy: the direct light is exact
                                    // and keeps its sharp shadow edges
                for (size_t i = 0; i < atlas.rgb.size(); ++i) {
                    atlas.rgb[i] -= directRgb[i];
                }
                denoiseAtlas(w, h, atlas.rgb, &grid.position[4ull * base],
                             &grid.normal[4ull * base], &grid.rank[base]);
                for (size_t i = 0; i < atlas.rgb.size(); ++i) {
                    atlas.rgb[i] += directRgb[i];
                }
            }
            std::vector<uint8_t> filled(w * h);
            for (uint32_t i = 0; i < w * h; ++i) {
                filled[i] = grid.rank[base + i] != 0 ? 1 : 0;
            }
            dilateAtlas(w, h, atlas.rgb, std::move(filled), static_cast<int>(RECT_PAD) + 2);
            stats.denoiseMs += msSince(start);
        }
        out->atlases.push_back(std::move(atlas));
    }
    stats.totalMs = msSince(totalStart);
    STOK_LOG_INFO(LightmapLog,
                  "baked {} instance(s) into {} atlas(es): {} texels, {} samples, {} rays, {:.0f} "
                  "ms (trace {:.0f} ms, denoise {:.0f} ms)",
                  stats.instances, stats.atlases, stats.texels, stats.samples, stats.rays,
                  stats.totalMs, stats.traceMs, stats.denoiseMs);
    return true;
}

} // namespace stok
