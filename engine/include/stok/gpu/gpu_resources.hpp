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
};
constexpr GpuBufferUsage operator|(GpuBufferUsage a, GpuBufferUsage b) {
    return static_cast<GpuBufferUsage>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}
constexpr bool hasUsage(GpuBufferUsage usage, GpuBufferUsage bit) {
    return (static_cast<uint32_t>(usage) & static_cast<uint32_t>(bit)) != 0;
}

enum class GpuFormat { Rgba8Unorm, Rgba8Srgb, Bgra8Srgb, Rgba16Float, Depth32Float }; // Bgra8Srgb: usual swapchain format
STOK_API const char *gpuFormatName(GpuFormat format);
STOK_API uint32_t gpuFormatBytesPerPixel(GpuFormat format);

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
};

struct GpuBufferTag;
struct GpuImageTag;
using GpuBufferHandle = Handle<GpuBufferTag>; // null/stale handles are harmless: destroy returns false
using GpuImageHandle = Handle<GpuImageTag>;

} // namespace stok
