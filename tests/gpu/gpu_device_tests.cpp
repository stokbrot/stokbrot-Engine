// These tests use the real GPU (there is no software Vulkan device here, docs/ENVIRONMENT.md), with the
// implicit layers that are installed (driver, Steam, EOS) left on, as in a real run (decision 013).
#include "stok/core/cvar.hpp"
#include "stok/gpu/gpu_device.hpp"

#include <doctest/doctest.h>

#include <memory>
#include <set>
#include <string>

namespace {

using stok::GpuDevice;
using stok::GpuDeviceConfig;

std::unique_ptr<GpuDevice> makeDevice(const GpuDeviceConfig &config = {}) {
    std::string error;
    auto device = GpuDevice::create(config, &error);
    REQUIRE_MESSAGE(device != nullptr, error);
    return device;
}

} // namespace

TEST_CASE("GpuDevice: creates and destroys a headless device without validation messages") {
    const stok::GpuValidationCounts before = stok::gpuValidationCounts();
    {
        auto device = makeDevice();
        const stok::GpuDeviceInfo &info = device->info();
        CHECK_FALSE(info.name.empty());
        CHECK_FALSE(info.driver.empty());
        CHECK(info.apiVersion >= std::string("1.3"));
        CHECK(info.validation); // the Vulkan SDK is installed on every machine that runs these tests
    }
    const stok::GpuValidationCounts after = stok::gpuValidationCounts();
    CHECK(after.errors == before.errors);
    CHECK(after.warnings == before.warnings);
}

TEST_CASE("GpuDevice: the debug messenger counts errors and warnings") {
    auto device = makeDevice();
    const stok::GpuValidationCounts before = stok::gpuValidationCounts();
    REQUIRE(device->debugSubmitMessage(true, "test error (expected by GpuDevice tests)"));
    REQUIRE(device->debugSubmitMessage(false, "test warning (expected by GpuDevice tests)"));
    const stok::GpuValidationCounts after = stok::gpuValidationCounts();
    CHECK(after.errors == before.errors + 1);
    CHECK(after.warnings == before.warnings + 1);
}

TEST_CASE("GpuDevice: without validation there is no messenger") {
    auto device = makeDevice({.validation = false});
    CHECK_FALSE(device->info().validation);
    CHECK_FALSE(device->debugSubmitMessage(true, "never delivered"));
}

TEST_CASE("GpuDevice: a missing required feature names the device, the feature and its Vulkan version") {
    for (const stok::GpuRequiredFeature &feature : stok::gpuRequiredFeatures()) {
        CAPTURE(feature.name);
        std::string error;
        auto device = GpuDevice::create({.simulateMissingFeature = feature.name}, &error);
        CHECK(device == nullptr);
        CHECK(error.find("lacks") != std::string::npos);
        CHECK(error.find(std::string("feature ") + feature.name + " (Vulkan " + feature.version + ")") != std::string::npos);
    }
}

TEST_CASE("GpuDevice: a missing device extension is named") {
    std::string error;
    auto device = GpuDevice::create({.requiredExtensions = {"VK_STOK_does_not_exist"}}, &error);
    CHECK(device == nullptr);
    CHECK(error.find("extension VK_STOK_does_not_exist") != std::string::npos);
}

TEST_CASE("GpuDevice: simulating an unknown feature is refused") {
    std::string error;
    CHECK(GpuDevice::create({.simulateMissingFeature = "noSuchFeature"}, &error) == nullptr);
    CHECK(error.find("noSuchFeature") != std::string::npos);
}

TEST_CASE("GpuDevice: only one device may exist at a time") {
    auto first = makeDevice();
    std::string error;
    CHECK(GpuDevice::create({}, &error) == nullptr);
    CHECK(error.find("already exists") != std::string::npos);
    first.reset();
    CHECK(makeDevice() != nullptr); // the slot is free again
}

TEST_CASE("GpuDevice: the required feature list has unique names and known versions") {
    const auto &features = stok::gpuRequiredFeatures();
    REQUIRE_FALSE(features.empty());
    std::set<std::string> names;
    for (const stok::GpuRequiredFeature &feature : features) {
        CHECK(names.insert(feature.name).second);
        CHECK(std::set<std::string>{"1.0", "1.1", "1.2", "1.3"}.count(feature.version) == 1);
    }
}

TEST_CASE("GpuDevice: cvars validate the simulated feature name") {
    stok::CVarRegistry registry;
    stok::registerGpuCVars(registry);
    stok::registerGpuCVars(registry); // a second call is harmless
    std::string error;
    CHECK(registry.setFromString("gpu.simulate_missing_feature", "dynamicRendering", stok::CVarLayer::Runtime, &error));
    CHECK_FALSE(registry.setFromString("gpu.simulate_missing_feature", "bogus", stok::CVarLayer::Runtime, &error));
    CHECK(error.find("bogus") != std::string::npos);
    CHECK(registry.setFromString("gpu.validation", "false", stok::CVarLayer::Runtime, &error));
}
