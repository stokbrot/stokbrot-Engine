// Frames in flight and the deletion queue on the real GPU. Each test checks that the validation layer stayed quiet
// (except the one that provokes an error on purpose and counts it).
#include "stok/core/frame_stats.hpp"
#include "stok/gpu/gpu_device.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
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

// A buffer big enough that filling it is real GPU work: 64 MiB.
GpuBufferHandle fillTarget(GpuDevice &device, const char *name) {
    GpuBufferDesc desc;
    desc.name = name;
    desc.size = 64ull * 1024 * 1024;
    desc.usage = GpuBufferUsage::TransferDst;
    desc.location = GpuMemoryLocation::Device;
    desc.tag = GpuMemoryTag::Misc;
    std::string error;
    const GpuBufferHandle handle = device.createBuffer(desc, &error);
    CHECK_MESSAGE(!handle.isNull(), error);
    return handle;
}

void emptyFrame(GpuDevice &device) {
    device.beginFrame();
    device.endFrame();
}

void runEmptyFrames(int count) {
    CleanRun clean;
    auto device = makeDevice();
    std::set<uint32_t> slots;
    for (int i = 0; i < count; ++i) {
        device->beginFrame();
        const uint32_t slot = device->frameSlot();
        CHECK(slot == static_cast<uint32_t>(i) % GpuDevice::FRAMES_IN_FLIGHT);
        slots.insert(slot);
        device->endFrame();
    }
    CHECK(device->framesSubmitted() == count);
    CHECK(slots.size() == GpuDevice::FRAMES_IN_FLIGHT);
}

} // namespace

TEST_CASE("GpuFrames: 300 empty frames, slots alternate, validation stays quiet") { runEmptyFrames(300); }

TEST_CASE("GpuFrames: 10000 empty frames (slow)" * doctest::test_suite("slow")) { runEmptyFrames(10000); }

TEST_CASE("GpuFrames: a retired buffer is destroyed only after the frames that could use it are finished") {
    CleanRun clean;
    auto device = makeDevice();
    const GpuBufferHandle buffer = fillTarget(*device, "retired while in use");

    device->beginFrame();
    REQUIRE(device->debugFillBuffer(buffer, 0xABABABABu));
    device->endFrame(); // the fill is submitted: the buffer is in use by the GPU now

    CHECK(device->retireBuffer(buffer));
    CHECK_FALSE(device->retireBuffer(buffer)); // the handle is stale at once
    CHECK(device->bufferBytes(buffer) == 0);
    CHECK(device->memoryStats().liveBuffers == 0);
    CHECK(device->pendingDeletions() == 1);
    CHECK(device->memoryStats().vmaAllocations == 1); // still alive inside VMA

    // The queue belongs to the slot of the frame submitted last; it runs when that slot comes round again.
    emptyFrame(*device);
    CHECK(device->pendingDeletions() == 1);
    emptyFrame(*device);
    CHECK(device->pendingDeletions() == 0);
    CHECK(device->executedDeletions() == 1);
    CHECK(device->memoryStats().vmaAllocations == 0);
}

TEST_CASE("GpuFrames: retiring inside an open frame, for buffers and images") {
    CleanRun clean;
    auto device = makeDevice();
    const GpuBufferHandle buffer = fillTarget(*device, "retired inside the frame");
    GpuImageDesc imageDesc;
    imageDesc.name = "retired image";
    imageDesc.width = 256;
    imageDesc.height = 256;
    imageDesc.usage = GpuImageUsage::Sampled | GpuImageUsage::TransferDst;
    imageDesc.tag = GpuMemoryTag::Texture;
    const GpuImageHandle image = device->createImage(imageDesc);
    REQUIRE_FALSE(image.isNull());

    device->beginFrame();
    REQUIRE(device->debugFillBuffer(buffer, 1));
    CHECK(device->retireBuffer(buffer));
    CHECK(device->retireImage(image));
    CHECK_FALSE(device->retireImage(image));
    CHECK_FALSE(device->debugFillBuffer(buffer, 2)); // stale handle
    device->endFrame();
    CHECK(device->pendingDeletions() == 2);

    emptyFrame(*device);
    emptyFrame(*device);
    CHECK(device->pendingDeletions() == 0);
    CHECK(device->memoryStats().vmaAllocations == 0);
}

TEST_CASE("GpuFrames: destroying a buffer the GPU is using is caught by validation") {
    auto device = makeDevice();
    if (!device->info().validation) {
        MESSAGE("validation layer not installed: nothing to catch");
        return;
    }
    const GpuValidationCounts before = gpuValidationCounts();
    const GpuBufferHandle buffer = fillTarget(*device, "destroyed while in use (on purpose)");
    device->beginFrame();
    REQUIRE(device->debugFillBuffer(buffer, 0xCDCDCDCDu));
    device->endFrame();
    CHECK(device->destroyBuffer(buffer)); // wrong: the immediate destroy ignores the frame in flight
    device->waitIdle();
    // the error is expected here (VUID-vkDestroyBuffer-buffer-00922), and it is counted
    CHECK(gpuValidationCounts().errors > before.errors);
}

TEST_CASE("GpuFrames: the same sequence with retireBuffer produces no validation error") {
    CleanRun clean;
    auto device = makeDevice();
    for (int i = 0; i < 20; ++i) {
        const GpuBufferHandle buffer = fillTarget(*device, "retired in a loop");
        device->beginFrame();
        CHECK(device->debugFillBuffer(buffer, static_cast<uint32_t>(i)));
        device->endFrame();
        CHECK(device->retireBuffer(buffer));
    }
    device->waitIdle();
    emptyFrame(*device);
    emptyFrame(*device);
    CHECK(device->pendingDeletions() == 0);
    CHECK(device->memoryStats().vmaAllocations == 0);
}

TEST_CASE("GpuFrames: a device destroyed with deletions pending frees them and reports no leak") {
    CleanRun clean;
    {
        auto device = makeDevice();
        const GpuBufferHandle buffer = fillTarget(*device, "pending at shutdown");
        device->beginFrame();
        REQUIRE(device->debugFillBuffer(buffer, 3));
        device->endFrame();
        CHECK(device->retireBuffer(buffer));
        CHECK(device->pendingDeletions() == 1);
    } // CleanRun: no leak, no validation message (the buffer is freed after the device is idle)
}

TEST_CASE("GpuFrames: several threads can retire while the main thread runs frames") {
    CleanRun clean;
    auto device = makeDevice();
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&device, t] {
            for (int i = 0; i < 100; ++i) {
                GpuBufferDesc desc;
                const std::string name = "retire thread " + std::to_string(t) + " buffer " + std::to_string(i);
                desc.name = name;
                desc.size = 1024;
                desc.usage = GpuBufferUsage::TransferDst;
                const GpuBufferHandle buffer = device->createBuffer(desc);
                CHECK_FALSE(buffer.isNull());
                CHECK(device->retireBuffer(buffer));
            }
        });
    }
    for (int i = 0; i < 200; ++i) {
        emptyFrame(*device);
    }
    for (std::thread &thread : threads) {
        thread.join();
    }
    emptyFrame(*device);
    emptyFrame(*device);
    CHECK(device->pendingDeletions() == 0);
    CHECK(device->executedDeletions() == 400);
    CHECK(device->memoryStats().vmaAllocations == 0);
}

TEST_CASE("GpuFrames: frame counters reach the stats") {
    CleanRun clean;
    auto device = makeDevice();
    for (int i = 0; i < 5; ++i) {
        emptyFrame(*device);
    }
    FrameStats stats;
    device->reportStats(stats);
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "stok_tests" / "gpu_frame_stats.json";
    std::string error;
    REQUIRE_MESSAGE(stats.writeJson(path, &error), error);
    std::ifstream in(path);
    const nlohmann::json counters = nlohmann::json::parse(in).at("counters");
    CHECK(counters.at("gpu.frames").get<int64_t>() == 5);
    CHECK(counters.at("gpu.deletions.pending").get<int64_t>() == 0);
    CHECK(counters.at("gpu.deletions.executed").get<int64_t>() == 0);
}
