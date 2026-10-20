// GPU buffers and images on the real GPU (no software Vulkan device here, docs/ENVIRONMENT.md).
// Every test checks that the validation layer stayed quiet (gpu.validation.errors/warnings) and nothing leaked.
#include "stok/core/frame_stats.hpp"
#include "stok/gpu/gpu_device.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace stok;

std::unique_ptr<GpuDevice> makeDevice() {
    std::string error;
    auto device = GpuDevice::create({}, &error);
    REQUIRE_MESSAGE(device != nullptr, error);
    return device;
}

// Remembers the counters at construction; the check at the end of the test proves nothing was reported meanwhile.
struct CleanRun {
    GpuValidationCounts validation = gpuValidationCounts();
    int64_t leaks = gpuLeakedResources();
    ~CleanRun() {
        const GpuValidationCounts now = gpuValidationCounts();
        CHECK(now.errors == validation.errors);
        CHECK(now.warnings == validation.warnings);
        CHECK(gpuLeakedResources() == leaks);
    }
};

GpuBufferDesc bufferDesc(const char *name, uint64_t size, GpuMemoryLocation location = GpuMemoryLocation::Device,
                         GpuMemoryTag tag = GpuMemoryTag::Misc) {
    GpuBufferDesc desc;
    desc.name = name;
    desc.size = size;
    desc.usage = GpuBufferUsage::TransferSrc | GpuBufferUsage::TransferDst;
    desc.location = location;
    desc.tag = tag;
    return desc;
}

GpuImageDesc imageDesc(const char *name, uint32_t width, uint32_t height, GpuMemoryTag tag = GpuMemoryTag::Texture) {
    GpuImageDesc desc;
    desc.name = name;
    desc.width = width;
    desc.height = height;
    desc.usage = GpuImageUsage::Sampled | GpuImageUsage::TransferDst;
    desc.tag = tag;
    return desc;
}

} // namespace

TEST_CASE("GpuResources: buffers of every location can be created, used and destroyed") {
    CleanRun clean;
    auto device = makeDevice();

    const GpuBufferHandle upload = device->createBuffer(bufferDesc("test upload", 4096, GpuMemoryLocation::Upload));
    const GpuBufferHandle readback = device->createBuffer(bufferDesc("test readback", 4096, GpuMemoryLocation::Readback));
    const GpuBufferHandle video = device->createBuffer(bufferDesc("test device", 4096));
    REQUIRE_FALSE(upload.isNull());
    REQUIRE_FALSE(readback.isNull());
    REQUIRE_FALSE(video.isNull());

    void *mapped = device->mappedData(upload);
    REQUIRE(mapped != nullptr);
    std::memset(mapped, 0xAB, 4096); // persistently mapped: writable at once
    CHECK(static_cast<unsigned char *>(mapped)[4095] == 0xAB);
    CHECK(device->mappedData(readback) != nullptr);
    CHECK(device->mappedData(video) == nullptr);
    CHECK(device->bufferBytes(upload) >= 4096);

    CHECK(device->destroyBuffer(upload));
    CHECK(device->destroyBuffer(readback));
    CHECK(device->destroyBuffer(video));
}

TEST_CASE("GpuResources: a buffer with a device address is created") {
    CleanRun clean;
    auto device = makeDevice();
    GpuBufferDesc desc = bufferDesc("test address", 1024);
    desc.usage = GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress;
    const GpuBufferHandle buffer = device->createBuffer(desc);
    CHECK_FALSE(buffer.isNull());
    CHECK(device->destroyBuffer(buffer));
}

TEST_CASE("GpuResources: images can be created with mip levels and destroyed") {
    CleanRun clean;
    auto device = makeDevice();
    GpuImageDesc desc = imageDesc("test mips", 256, 128);
    desc.mipLevels = 9; // 256 -> 1
    const GpuImageHandle sampled = device->createImage(desc);
    GpuImageDesc target = imageDesc("test target", 64, 64, GpuMemoryTag::RenderTarget);
    target.format = GpuFormat::Rgba16Float;
    target.usage = GpuImageUsage::ColorTarget | GpuImageUsage::TransferSrc;
    const GpuImageHandle color = device->createImage(target);
    GpuImageDesc depth = imageDesc("test depth", 64, 64, GpuMemoryTag::RenderTarget);
    depth.format = GpuFormat::Depth32Float;
    depth.usage = GpuImageUsage::DepthTarget;
    const GpuImageHandle depthHandle = device->createImage(depth);
    REQUIRE_FALSE(sampled.isNull());
    REQUIRE_FALSE(color.isNull());
    REQUIRE_FALSE(depthHandle.isNull());
    CHECK(device->imageBytes(sampled) >= 256u * 128u * 4u);
    CHECK(device->imageBytes(color) >= 64u * 64u * 8u);
    CHECK(device->destroyImage(sampled));
    CHECK(device->destroyImage(color));
    CHECK(device->destroyImage(depthHandle));
}

TEST_CASE("GpuResources: a stale or null handle is harmless") {
    CleanRun clean;
    auto device = makeDevice();
    const GpuBufferHandle buffer = device->createBuffer(bufferDesc("test stale", 64));
    REQUIRE(device->destroyBuffer(buffer));
    CHECK_FALSE(device->destroyBuffer(buffer)); // double destroy
    CHECK_FALSE(device->destroyBuffer(GpuBufferHandle{}));
    CHECK_FALSE(device->destroyImage(GpuImageHandle{}));
    CHECK(device->mappedData(buffer) == nullptr);
    CHECK(device->bufferBytes(buffer) == 0);
    const GpuBufferHandle reused = device->createBuffer(bufferDesc("test reuse", 64)); // same slot, new generation
    CHECK(device->bufferBytes(buffer) == 0);
    CHECK(device->bufferBytes(reused) >= 64);
    CHECK(device->destroyBuffer(reused));
}

TEST_CASE("GpuResources: invalid descriptions are refused with a message") {
    CleanRun clean;
    auto device = makeDevice();
    std::string error;

    GpuBufferDesc noName = bufferDesc("", 64);
    CHECK(device->createBuffer(noName, &error).isNull());
    CHECK(error.find("debug name") != std::string::npos);

    CHECK(device->createBuffer(bufferDesc("empty", 0), &error).isNull());
    CHECK(error.find("size is 0") != std::string::npos);

    GpuBufferDesc noUsage = bufferDesc("no usage", 64);
    noUsage.usage = GpuBufferUsage::None;
    CHECK(device->createBuffer(noUsage, &error).isNull());
    CHECK(error.find("usage") != std::string::npos);

    CHECK(device->createImage(imageDesc("", 4, 4), &error).isNull());
    CHECK(error.find("debug name") != std::string::npos);

    CHECK(device->createImage(imageDesc("flat", 0, 4), &error).isNull());
    CHECK(error.find("at least 1") != std::string::npos);

    GpuImageDesc tooManyMips = imageDesc("mips", 16, 16);
    tooManyMips.mipLevels = 6; // 16x16 has 5 levels
    CHECK(device->createImage(tooManyMips, &error).isNull());
    CHECK(error.find("mip levels") != std::string::npos);

    GpuImageDesc noImageUsage = imageDesc("no usage", 4, 4);
    noImageUsage.usage = GpuImageUsage::None;
    CHECK(device->createImage(noImageUsage, &error).isNull());

    GpuBufferDesc badTag = bufferDesc("bad tag", 64);
    badTag.tag = GpuMemoryTag::Count_;
    CHECK(device->createBuffer(badTag, &error).isNull());
    CHECK(error.find("memory tag") != std::string::npos);

    CHECK(device->memoryStats().liveBuffers == 0);
    CHECK(device->memoryStats().liveImages == 0);
}

TEST_CASE("GpuResources: 1000 resources are created and destroyed and nothing is left") {
    CleanRun clean;
    auto device = makeDevice();
    std::vector<GpuBufferHandle> buffers;
    std::vector<GpuImageHandle> images;
    for (int i = 0; i < 500; ++i) {
        const GpuMemoryLocation location = (i % 3 == 0)   ? GpuMemoryLocation::Upload
                                           : (i % 3 == 1) ? GpuMemoryLocation::Readback
                                                          : GpuMemoryLocation::Device;
        const std::string name = "bulk buffer " + std::to_string(i);
        buffers.push_back(device->createBuffer(bufferDesc(name.c_str(), 256 + static_cast<uint64_t>(i) * 16, location,
                                                          static_cast<GpuMemoryTag>(i % GPU_MEMORY_TAG_COUNT))));
        REQUIRE_FALSE(buffers.back().isNull());
        const std::string imageName = "bulk image " + std::to_string(i);
        images.push_back(device->createImage(imageDesc(imageName.c_str(), 8 + static_cast<uint32_t>(i % 40), 8)));
        REQUIRE_FALSE(images.back().isNull());
    }
    GpuDevice::MemoryStats stats = device->memoryStats();
    CHECK(stats.liveBuffers == 500);
    CHECK(stats.liveImages == 500);
    CHECK(stats.vmaAllocations == 1000);

    for (const GpuBufferHandle handle : buffers) {
        CHECK(device->destroyBuffer(handle));
    }
    for (const GpuImageHandle handle : images) {
        CHECK(device->destroyImage(handle));
    }
    stats = device->memoryStats();
    CHECK(stats.liveBuffers == 0);
    CHECK(stats.liveImages == 0);
    CHECK(stats.vmaAllocations == 0);
    CHECK(stats.vmaAllocationBytes == 0);
    for (int tag = 0; tag < GPU_MEMORY_TAG_COUNT; ++tag) {
        CHECK(stats.bytes[tag] == 0);
        CHECK(stats.count[tag] == 0);
    }
}

TEST_CASE("GpuResources: memory is counted per tag and written to the stats") {
    CleanRun clean;
    auto device = makeDevice();
    const GpuBufferHandle geometry = device->createBuffer(bufferDesc("tag geometry", 65536, GpuMemoryLocation::Device, GpuMemoryTag::Geometry));
    const GpuBufferHandle staging = device->createBuffer(bufferDesc("tag staging", 4096, GpuMemoryLocation::Upload, GpuMemoryTag::Staging));
    const GpuImageHandle texture = device->createImage(imageDesc("tag texture", 128, 128));
    REQUIRE_FALSE(geometry.isNull());
    REQUIRE_FALSE(staging.isNull());
    REQUIRE_FALSE(texture.isNull());

    const GpuDevice::MemoryStats stats = device->memoryStats();
    const int geometryTag = static_cast<int>(GpuMemoryTag::Geometry);
    const int stagingTag = static_cast<int>(GpuMemoryTag::Staging);
    const int textureTag = static_cast<int>(GpuMemoryTag::Texture);
    CHECK(stats.bytes[geometryTag] == static_cast<int64_t>(device->bufferBytes(geometry)));
    CHECK(stats.bytes[geometryTag] >= 65536);
    CHECK(stats.bytes[stagingTag] >= 4096);
    CHECK(stats.bytes[textureTag] >= 128 * 128 * 4);
    CHECK(stats.count[geometryTag] == 1);
    CHECK(stats.count[stagingTag] == 1);
    CHECK(stats.count[textureTag] == 1);
    CHECK(stats.bytes[static_cast<int>(GpuMemoryTag::RenderTarget)] == 0);
    CHECK(stats.vmaAllocations == 3);
    CHECK(stats.vmaBlockBytes >= stats.vmaAllocationBytes);

    FrameStats frameStats;
    device->reportStats(frameStats);
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "stok_tests" / "gpu_memory_stats.json";
    std::string error;
    REQUIRE_MESSAGE(frameStats.writeJson(path, &error), error);
    std::ifstream in(path);
    const nlohmann::json json = nlohmann::json::parse(in);
    const nlohmann::json &counters = json.at("counters");
    CHECK(counters.at("gpu.memory.geometry.bytes").get<int64_t>() == stats.bytes[geometryTag]);
    CHECK(counters.at("gpu.memory.texture.bytes").get<int64_t>() == stats.bytes[textureTag]);
    CHECK(counters.at("gpu.memory.staging.count").get<int64_t>() == 1);
    CHECK(counters.at("gpu.memory.rendertarget.bytes").get<int64_t>() == 0);
    CHECK(counters.at("gpu.memory.total.bytes").get<int64_t>() ==
          stats.bytes[geometryTag] + stats.bytes[stagingTag] + stats.bytes[textureTag]);
    CHECK(counters.at("gpu.buffers").get<int64_t>() == 2);
    CHECK(counters.at("gpu.images").get<int64_t>() == 1);

    device->destroyBuffer(geometry);
    device->destroyBuffer(staging);
    device->destroyImage(texture);
    CHECK(device->memoryStats().bytes[geometryTag] == 0);
}

TEST_CASE("GpuResources: destroying the device reports and frees leaked resources") {
    const GpuValidationCounts validation = gpuValidationCounts();
    const int64_t leaksBefore = gpuLeakedResources();
    {
        auto device = makeDevice();
        const GpuBufferHandle leakedBuffer = device->createBuffer(bufferDesc("deliberately leaked buffer", 128));
        const GpuImageHandle leakedImage = device->createImage(imageDesc("deliberately leaked image", 16, 16));
        const GpuBufferHandle freed = device->createBuffer(bufferDesc("freed in time", 128));
        REQUIRE_FALSE(leakedBuffer.isNull());
        REQUIRE_FALSE(leakedImage.isNull());
        REQUIRE(device->destroyBuffer(freed));
    } // the device dies with two live resources: errors are logged (expected here), both are freed
    CHECK(gpuLeakedResources() == leaksBefore + 2);
    // the leaks were freed by the device, so the validation layer saw nothing wrong
    CHECK(gpuValidationCounts().errors == validation.errors);
    CHECK(gpuValidationCounts().warnings == validation.warnings);
}

TEST_CASE("GpuResources: several threads can create and destroy at the same time") {
    CleanRun clean;
    auto device = makeDevice();
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&device, t] {
            for (int i = 0; i < 100; ++i) {
                const std::string name = "thread " + std::to_string(t) + " buffer " + std::to_string(i);
                const GpuBufferHandle buffer = device->createBuffer(bufferDesc(name.c_str(), 512));
                CHECK_FALSE(buffer.isNull());
                CHECK(device->destroyBuffer(buffer));
            }
        });
    }
    for (std::thread &thread : threads) {
        thread.join();
    }
    CHECK(device->memoryStats().liveBuffers == 0);
    CHECK(device->memoryStats().vmaAllocations == 0);
}

TEST_CASE("GpuResources: tag and format names") {
    CHECK(std::string(gpuMemoryTagName(GpuMemoryTag::Staging)) == "staging");
    CHECK(std::string(gpuMemoryTagName(GpuMemoryTag::RenderTarget)) == "rendertarget");
    CHECK(std::string(gpuMemoryTagName(GpuMemoryTag::Count_)) == "invalid");
    CHECK(gpuFormatBytesPerPixel(GpuFormat::Rgba16Float) == 8);
    CHECK(gpuFormatBytesPerPixel(GpuFormat::Rgba8Srgb) == 4);
}
