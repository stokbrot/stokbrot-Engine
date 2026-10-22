#pragma once

#include "stok/core/export.hpp"
#include "stok/gpu/gpu_device.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

// Real-GPU checks of the GPU layer's compute, image and depth-bias features (Task 5.4a). Each probe builds its own small workload from
// shaders/probe.slang (the SPIR-V is passed in, normally engine://shaders/probe.spv), runs it with a one-shot submit, waits, and hands the
// result back for the caller to compare. The tests in tests/gpu/gpu_compute_tests.cpp use them because tests cannot reach Vulkan (decision 016).
// Every probe returns false and a message when something fails; it never leaves a resource behind.

namespace stok {

// A compute shader fills `count` uints with i * 3 + 1 (storage buffer); the buffer is read back through a Readback buffer.
STOK_API bool gpuProbeComputeBuffer(GpuDevice &device, std::span<const uint8_t> spirv, uint32_t count, std::vector<uint32_t> *out, std::string *error);

// A compute shader writes texel (x, y) = x + 100 y into a size x size R32Float storage image, read back row by row (size * size floats).
STOK_API bool gpuProbeComputeImage(GpuDevice &device, std::span<const uint8_t> spirv, uint32_t size, std::vector<float> *out, std::string *error);

// A Rgba32Float cube image of size 8 with 2 mips: faces 0 to 2 are written through single-layer 2D views, faces 3 to 5 through one 2D array
// view of layers 3 to 5, mip 1 of all faces through a mip-1 array view; then a compute shader samples the six axis directions through a cube
// view (mip 0, then mip 1). Each sample is (value, face + 1, x, y): value is 10 + face on mip 0 and 50 + face on mip 1.
struct GpuProbeCubeResult {
    float mip0[6][4] = {};
    float mip1[6][4] = {};
};
STOK_API bool gpuProbeCube(GpuDevice &device, std::span<const uint8_t> spirv, GpuProbeCubeResult *out, std::string *error);

// A depth-only draw of a fullscreen triangle at depth 0.5 into a 16 x 16 D32 image, three times: no bias, bias constant `biasConstant`, and
// the same with its clamp set to `biasClamp`. Then a comparison sampler (GREATER_OR_EQUAL: reference >= stored) reads the plain image with the
// references `referenceLow` and `referenceHigh`.
struct GpuProbeDepthResult {
    float plain = 0.0f;
    float biased = 0.0f;
    float clamped = 0.0f;
    float compareLow = 0.0f;  // 1 when referenceLow >= the stored depth
    float compareHigh = 0.0f;
};
STOK_API bool gpuProbeDepth(GpuDevice &device, std::span<const uint8_t> spirv, float biasConstant, float biasClamp, float referenceLow,
                            float referenceHigh, GpuProbeDepthResult *out, std::string *error);

} // namespace stok
