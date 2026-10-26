#pragma once

#include "stok/core/handle.hpp"

#include <cstdint>
#include <string>

// GPU buffers and images, as plain descriptions and generational handles. No Vulkan or VMA type appears here
// (decision 013); they are created and destroyed through GpuDevice (stok/gpu/gpu_device.hpp).

namespace stok {

// What a resource is for, so GPU memory is visible per system (stats `gpu.memory.<tag>.bytes`).
// This counts video/upload memory; the CPU-side MemoryTag in stok/core/memory.hpp counts system memory.
enum class GpuMemoryTag : int { Staging, Geometry, Texture, RenderTarget, Readback, Misc, Count_ };
inline constexpr int GPU_MEMORY_TAG_COUNT = static_cast<int>(GpuMemoryTag::Count_);
STOK_API const char *gpuMemoryTagName(GpuMemoryTag tag); // "staging", "geometry", ...

// Where a buffer lives.
enum class GpuMemoryLocation {
    Device,   // video memory, not CPU-visible; filled by a copy from a Staging buffer
    Upload,   // CPU writes sequentially, GPU reads (staging, per-frame data); persistently mapped
    Readback, // GPU writes, CPU reads (screenshots, queries); persistently mapped
};

enum class GpuBufferUsage : uint32_t {
    None = 0,
    TransferSrc = 1u << 0,
    TransferDst = 1u << 1,
    Vertex = 1u << 2,
    Index = 1u << 3,
    Uniform = 1u << 4,
    Storage = 1u << 5,
    Indirect = 1u << 6,
    DeviceAddress = 1u << 7, // the shader gets the buffer's address (vertex pulling, Task 2.7)
    // Task 11.9b (ray query devices only): storage of an acceleration structure, and geometry the builder reads. Combine with DeviceAddress.
    AccelerationStructure = 1u << 8,
    AccelerationInput = 1u << 9,
};
constexpr GpuBufferUsage operator|(GpuBufferUsage a, GpuBufferUsage b) {
    return static_cast<GpuBufferUsage>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}
constexpr bool hasUsage(GpuBufferUsage usage, GpuBufferUsage bit) {
    return (static_cast<uint32_t>(usage) & static_cast<uint32_t>(bit)) != 0;
}

// Bgra8Srgb: usual swapchain format. The BC formats (Task 3.4a) are block-compressed in 4x4 texel blocks (8 bytes for BC1 and BC4, 16 for
// the others); sRGB variants exist for the colour formats (BC1, BC3, BC7), BC4/BC5/BC6H are data formats. BC6H is the unsigned float one.
enum class GpuFormat {
    Rgba8Unorm, Rgba8Srgb, Bgra8Srgb, Rgba16Float, Depth32Float,
    Bc1Unorm, Bc1Srgb, Bc3Unorm, Bc3Srgb, Bc4Unorm, Bc5Unorm, Bc6hUfloat, Bc7Unorm, Bc7Srgb,
    // Task 5.4a, appended so the values above stay as they are: render-target and compute formats for the Phase 5 passes
    // (shadow and IBL maps, BRDF LUT, post chain, histograms).
    R8Unorm, R16Float, Rg16Float, R32Float, Rg32Float, Rgba32Float, Rg11B10Float,
    R32Uint // Task 5.8: the exposure histogram (a storage image with atomic adds)
};
STOK_API const char *gpuFormatName(GpuFormat format);
STOK_API bool gpuFormatIsCompressed(GpuFormat format);
// Bytes of one texel; 0 for the block-compressed formats (use gpuFormatBlockBytes).
STOK_API uint32_t gpuFormatBytesPerPixel(GpuFormat format);
STOK_API uint32_t gpuFormatBlockWidth(GpuFormat format); // texels per block side: 4 for BC, 1 otherwise
STOK_API uint32_t gpuFormatBlockBytes(GpuFormat format); // bytes of one block (a texel for the uncompressed formats)
// Bytes of one mip level, tightly packed: whole blocks, so a 1x1 BC level still takes one block. 0 for a zero size.
STOK_API uint64_t gpuImageLevelBytes(GpuFormat format, uint32_t width, uint32_t height);
// Bytes of `levels` mip levels stored one after the other (level 0 first, each tightly packed): what GpuDevice::uploadMipChain takes.
STOK_API uint64_t gpuImageChainBytes(GpuFormat format, uint32_t width, uint32_t height, uint32_t levels);

enum class GpuImageUsage : uint32_t {
    None = 0,
    TransferSrc = 1u << 0,
    TransferDst = 1u << 1,
    Sampled = 1u << 2,
    Storage = 1u << 3,
    ColorTarget = 1u << 4,
    DepthTarget = 1u << 5,
};
constexpr GpuImageUsage operator|(GpuImageUsage a, GpuImageUsage b) {
    return static_cast<GpuImageUsage>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}
constexpr bool hasUsage(GpuImageUsage usage, GpuImageUsage bit) {
    return (static_cast<uint32_t>(usage) & static_cast<uint32_t>(bit)) != 0;
}

struct GpuBufferDesc {
    uint64_t size = 0; // bytes, must be > 0
    GpuBufferUsage usage = GpuBufferUsage::None;
    GpuMemoryLocation location = GpuMemoryLocation::Device;
    GpuMemoryTag tag = GpuMemoryTag::Misc;
    std::string name; // shown in validation messages, RenderDoc and the leak report
};

struct GpuImageDesc {
    uint32_t width = 0; // all of width, height, mipLevels must be > 0
    uint32_t height = 0;
    uint32_t mipLevels = 1;
    GpuFormat format = GpuFormat::Rgba8Unorm;
    GpuImageUsage usage = GpuImageUsage::None;
    GpuMemoryTag tag = GpuMemoryTag::Misc;
    std::string name;
    // Views of other formats of the same size class are allowed (an sRGB image seen as UNORM, Task 2.12b).
    bool mutableFormat = false;
    // Array layers (Task 5.4a). 1 = a plain 2D image. A cube image has 6 layers (+X -X +Y -Y +Z -Z; a multiple of 6 makes a cube array, Task 11.8a) and width == height;
    // `cube` makes it cube-compatible so a cube view can be made of it (and still per-face 2D views). Uploads (uploadToImage,
    // uploadMipChain) fill layer 0 of a single-layer image only; array and cube images are written by passes.
    uint32_t layers = 1;
    bool cube = false;
};

struct GpuBufferTag;
struct GpuImageTag;
using GpuBufferHandle = Handle<GpuBufferTag>; // null/stale handles are harmless: destroy returns false
using GpuImageHandle = Handle<GpuImageTag>;

} // namespace stok
