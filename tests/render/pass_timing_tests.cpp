// GPU pass timing and labels (Task 2.12a): the renderer's passes are measured with timestamp queries and reported in microseconds.
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/renderer.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <memory>
#include <string>

namespace {

using namespace stok;
namespace fs = std::filesystem;

struct CleanRun {
    GpuValidationCounts validation = gpuValidationCounts();
    int64_t leaks = gpuLeakedResources();
    ~CleanRun() {
        const GpuValidationCounts now = gpuValidationCounts();
        CHECK_MESSAGE(now.errors == validation.errors, "validation errors during the test");
        CHECK_MESSAGE(now.warnings == validation.warnings, "validation warnings during the test");
        CHECK(gpuLeakedResources() == leaks);
    }
};

const GpuPassTime *find(const std::vector<GpuPassTime> &times, const std::string &name) {
    const auto found = std::find_if(times.begin(), times.end(), [&](const GpuPassTime &time) { return time.name == name; });
    return found == times.end() ? nullptr : &*found;
}

} // namespace

TEST_CASE("PassTiming: the scene and blit passes get GPU times once their frames are finished") {
    CleanRun clean;
    std::string error;
    auto device = GpuDevice::create({}, &error);
    REQUIRE_MESSAGE(device != nullptr, error);
    auto renderer = Renderer::create(*device, {.width = 64, .height = 48}, &error);
    REQUIRE_MESSAGE(renderer != nullptr, error);

    CHECK(device->passTimes().empty()); // nothing finished yet
    for (int i = 0; i < 6; ++i) {
        renderer->renderFrame({.clearColor = {0.1f, 0.2f, 0.3f, 1.0f}}, i == 5);
    }
    device->waitIdle();
    const std::vector<GpuPassTime> times = device->passTimes();
    if (!device->timestampsSupported()) {
        CHECK(times.empty());
        return;
    }
    const GpuPassTime *scene = find(times, "scene");
    const GpuPassTime *blit = find(times, "blit");
    REQUIRE(scene != nullptr);
    REQUIRE(blit != nullptr);
    CHECK(find(times, "present") == nullptr); // no window, no present pass
    CHECK(scene->samples == 6);
    CHECK(blit->samples == 6);
    for (const GpuPassTime *pass : {scene, blit}) {
        CAPTURE(pass->name);
        CHECK(pass->lastMs >= 0.0);
        CHECK(pass->lastMs < 1000.0); // a 64x48 clear is far below a second; this catches a wrong tick conversion
        CHECK(pass->averageMs >= 0.0);
        CHECK(pass->averageMs < 1000.0);
    }
}
