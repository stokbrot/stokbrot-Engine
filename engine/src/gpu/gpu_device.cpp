#include "stok/gpu/gpu_device.hpp"
#include "gpu/gpu_device_impl.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/platform/window.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <format>
#include <mutex>
#include <string_view>

STOK_DEFINE_LOG_CATEGORY(Gpu, "gpu")

namespace stok {

namespace {

constexpr const char *VALIDATION_LAYER = "VK_LAYER_KHRONOS_validation";

std::atomic<int64_t> g_validationErrors{0};
std::atomic<int64_t> g_validationWarnings{0};
std::atomic<bool> g_deviceExists{false};

// Every feature struct the engine checks, linked for vkGetPhysicalDeviceFeatures2 by link().
struct FeatureChain {
    VkPhysicalDeviceFeatures2 core{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceVulkan11Features v11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};

    void link() {
        core.pNext = &v11;
        v11.pNext = &v12;
        v12.pNext = &v13;
        v13.pNext = nullptr;
    }
};

struct FeatureEntry {
    GpuRequiredFeature info;
    VkBool32 &(*field)(FeatureChain &chain);
};

#define STOK_GPU_FEATURE(part, member, version)                                                                        \
    FeatureEntry {                                                                                                     \
        {#member, version}, [](FeatureChain &chain) -> VkBool32 & { return chain.part.member; }                        \
    }

// What Phase 2 needs, and the task that needs it. Keep docs/ARCHITECTURE.md in sync.
const FeatureEntry REQUIRED_FEATURES[] = {
    STOK_GPU_FEATURE(core.features, samplerAnisotropy, "1.0"),              // 2.9 samplers
    STOK_GPU_FEATURE(core.features, shaderInt64, "1.0"),                    // 2.7 buffer addresses in shaders
    STOK_GPU_FEATURE(core.features, textureCompressionBC, "1.0"),           // 3.4a BC1..BC7 textures
    STOK_GPU_FEATURE(core.features, fillModeNonSolid, "1.0"),               // 5.10 the wireframe debug view
    STOK_GPU_FEATURE(core.features, depthBiasClamp, "1.0"),                 // 5.4a shadow depth bias with a clamp
    STOK_GPU_FEATURE(core.features, imageCubeArray, "1.0"),                 // 5.4a cube array views (point shadows, IBL probes)
    STOK_GPU_FEATURE(core.features, shaderStorageImageExtendedFormats, "1.0"), // 5.4a storage images in rg16f, r16f, ... (post, IBL)
    STOK_GPU_FEATURE(core.features, multiDrawIndirect, "1.0"),              // 10.3b one indirect call draws a whole list
    STOK_GPU_FEATURE(v11, shaderDrawParameters, "1.1"),                     // 2.7 base vertex/instance in shaders
    STOK_GPU_FEATURE(v12, bufferDeviceAddress, "1.2"),                      // 2.7 vertex pulling
    STOK_GPU_FEATURE(v12, drawIndirectCount, "1.2"),                        // 10.3b the GPU decides how many draws of the list run
    STOK_GPU_FEATURE(v12, scalarBlockLayout, "1.2"),                        // 2.7 C++-like buffer layout
    STOK_GPU_FEATURE(v12, timelineSemaphore, "1.2"),                        // 2.3 frame sync
    STOK_GPU_FEATURE(v12, descriptorIndexing, "1.2"),                       // 2.10 bindless
    STOK_GPU_FEATURE(v12, runtimeDescriptorArray, "1.2"),                   // 2.10
    STOK_GPU_FEATURE(v12, descriptorBindingPartiallyBound, "1.2"),          // 2.10
    STOK_GPU_FEATURE(v12, descriptorBindingVariableDescriptorCount, "1.2"), // 2.10
    STOK_GPU_FEATURE(v12, descriptorBindingSampledImageUpdateAfterBind, "1.2"), // 2.10
    STOK_GPU_FEATURE(v12, shaderSampledImageArrayNonUniformIndexing, "1.2"),    // 2.10
    STOK_GPU_FEATURE(v13, dynamicRendering, "1.3"),                         // 2.4 no render passes
    STOK_GPU_FEATURE(v13, synchronization2, "1.3"),                         // 2.3 barriers and submits
    STOK_GPU_FEATURE(v13, shaderDemoteToHelperInvocation, "1.3"),            // 3.5 discard in the alpha-mask fragment shader
};

#undef STOK_GPU_FEATURE

std::string versionString(uint32_t version) {
    return std::format("{}.{}.{}", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version),
                       VK_API_VERSION_PATCH(version));
}

const char *deviceTypeName(VkPhysicalDeviceType type) {
    switch (type) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return "cpu";
    default: return "other";
    }
}

int deviceTypeRank(VkPhysicalDeviceType type) { // lower is preferred
    switch (type) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 0;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 1;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 2;
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return 3;
    default: return 4;
    }
}

VKAPI_ATTR VkBool32 VKAPI_CALL debugMessengerCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                      VkDebugUtilsMessageTypeFlagsEXT types,
                                                      const VkDebugUtilsMessengerCallbackDataEXT *data, void *) {
    const char *message = (data != nullptr && data->pMessage != nullptr) ? data->pMessage : "(no message)";
    // general = the loader or a layer talking about itself, not about the application's use of the API
    const char *kind = (types & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT)    ? "validation"
                       : (types & VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT) ? "performance"
                                                                                   : "general";
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        g_validationErrors.fetch_add(1, std::memory_order_relaxed);
        STOK_LOG_ERROR(Gpu, "{}: {}", kind, message);
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        g_validationWarnings.fetch_add(1, std::memory_order_relaxed);
        STOK_LOG_WARN(Gpu, "{}: {}", kind, message);
    } else {
        STOK_LOG_DEBUG(Gpu, "{}: {}", kind, message);
    }
    return VK_FALSE; // never skip the call: the driver must see exactly what the application did
}

bool validationLayerInstalled() {
    uint32_t count = 0;
    if (vkEnumerateInstanceLayerProperties(&count, nullptr) != VK_SUCCESS) {
        return false;
    }
    std::vector<VkLayerProperties> layers(count);
    if (vkEnumerateInstanceLayerProperties(&count, layers.data()) != VK_SUCCESS) {
        return false;
    }
    return std::any_of(layers.begin(), layers.end(),
                       [](const VkLayerProperties &layer) { return std::string_view(layer.layerName) == VALIDATION_LAYER; });
}

// One physical device and why it cannot be used (empty = usable).
struct Candidate {
    VkPhysicalDevice handle = VK_NULL_HANDLE;
    std::string name;
    VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    uint32_t apiVersion = 0;
    std::string driver;
    std::vector<std::string> problems;
};

Candidate inspect(VkPhysicalDevice handle, const GpuDeviceConfig &config) {
    Candidate candidate;
    candidate.handle = handle;

    VkPhysicalDeviceVulkan12Properties properties12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    const bool atLeast12 = [&] {
        VkPhysicalDeviceProperties basic{};
        vkGetPhysicalDeviceProperties(handle, &basic);
        return basic.apiVersion >= VK_API_VERSION_1_2;
    }();
    properties.pNext = atLeast12 ? &properties12 : nullptr; // the 1.2 struct is invalid on older devices
    vkGetPhysicalDeviceProperties2(handle, &properties);
    candidate.name = properties.properties.deviceName;
    candidate.type = properties.properties.deviceType;
    candidate.apiVersion = properties.properties.apiVersion;
    candidate.driver = atLeast12 ? std::format("{} {}", properties12.driverName, properties12.driverInfo)
                                 : std::format("version {:#x}", properties.properties.driverVersion);

    if (candidate.apiVersion < VK_API_VERSION_1_3) {
        candidate.problems.push_back("supports Vulkan " + versionString(candidate.apiVersion) + ", needs 1.3");
        return candidate; // the 1.3 feature struct cannot be queried
    }

    FeatureChain supported;
    supported.link();
    vkGetPhysicalDeviceFeatures2(handle, &supported.core);
    for (const FeatureEntry &entry : REQUIRED_FEATURES) {
        if (!entry.field(supported) || config.simulateMissingFeature == entry.info.name) {
            candidate.problems.push_back(std::format("feature {} (Vulkan {})", entry.info.name, entry.info.version));
        }
    }

    uint32_t extensionCount = 0;
    vkEnumerateDeviceExtensionProperties(handle, nullptr, &extensionCount, nullptr);
    std::vector<VkExtensionProperties> extensions(extensionCount);
    vkEnumerateDeviceExtensionProperties(handle, nullptr, &extensionCount, extensions.data());
    for (const std::string &wanted : config.requiredExtensions) {
        const bool present = std::any_of(extensions.begin(), extensions.end(), [&](const VkExtensionProperties &e) {
            return wanted == e.extensionName;
        });
        if (!present) {
            candidate.problems.push_back("extension " + wanted);
        }
    }
    return candidate;
}

std::string vkbError(std::string_view what, std::error_code code, const std::vector<std::string> &reasons) {
    std::string text = std::format("{}: {}", what, code.message());
    for (const std::string &reason : reasons) {
        text += "\n  " + reason;
    }
    return text;
}

// The Vulkan loader is loaded once and never unloaded: vk-bootstrap caches loader function pointers in a
// process-wide table on first use, so unloading vulkan-1.dll (volkFinalize) left them dangling for the next device
// (found by ASan: the DLL came back at a different address).
bool loadVulkanOnce() {
    static std::once_flag once;
    static bool loaded = false;
    std::call_once(once, [] { loaded = volkInitialize() == VK_SUCCESS; });
    return loaded;
}

} // namespace

GpuDevice::Impl::~Impl() {
    STOK_PROFILE_ZONE("GpuDevice destroy");
    if (device.device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device.device);
        runAllDeletions(); // retired resources are not leaks
        releaseLeakedResources();
        destroySwapchain();
        destroyFrames();
        destroyUpload();
        destroyPipelineCache();
        if (allocator != nullptr) {
            vmaDestroyAllocator(allocator);
        }
        vkb::destroy_device(device);
    } else if (swapchain && swapchain->surface != VK_NULL_HANDLE && instance.instance != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(instance.instance, swapchain->surface, nullptr); // creation failed after the surface existed
    }
    if (instance.instance != VK_NULL_HANDLE) {
        vkb::destroy_instance(instance); // also the debug messenger: leak reports above still reach it
    }
    g_deviceExists.store(false);
}

std::unique_ptr<GpuDevice> GpuDevice::create(const GpuDeviceConfig &config, std::string *error) {
    STOK_PROFILE_ZONE("GpuDevice create");
    auto fail = [&](std::string message) -> std::unique_ptr<GpuDevice> {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return nullptr;
    };
    if (!config.simulateMissingFeature.empty() &&
        std::none_of(std::begin(REQUIRED_FEATURES), std::end(REQUIRED_FEATURES),
                     [&](const FeatureEntry &entry) { return config.simulateMissingFeature == entry.info.name; })) {
        return fail("cannot simulate a missing '" + config.simulateMissingFeature + "': not a required feature");
    }
    if (g_deviceExists.exchange(true)) {
        return fail("a GpuDevice already exists; only one may exist at a time");
    }
    auto impl = std::make_unique<Impl>(); // from here on, its destructor cleans up whatever was created

    if (!loadVulkanOnce()) {
        return fail("Vulkan is not available: the Vulkan loader (vulkan-1.dll) was not found; install a GPU driver");
    }
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3) {
        return fail("the Vulkan loader supports " + versionString(volkGetInstanceVersion()) + ", the engine needs 1.3");
    }

    bool validation = config.validation;
    char syncEnvironment[8] = {};
    size_t syncEnvironmentLength = 0;
    getenv_s(&syncEnvironmentLength, syncEnvironment, sizeof(syncEnvironment), "STOK_SYNC_VALIDATION");
    const bool syncValidation = config.syncValidation || std::string_view(syncEnvironment) == "1";
    if (validation && !validationLayerInstalled()) {
        STOK_LOG_WARN(Gpu, "{} is not installed (Vulkan SDK); running without validation", VALIDATION_LAYER);
        validation = false;
    }

    if (config.window != nullptr && (SDL_GetWindowFlags(config.window->sdlWindow()) & SDL_WINDOW_VULKAN) == 0) {
        return fail("the window was not created with vulkan = true, so it cannot present");
    }

    {
        vkb::InstanceBuilder builder(vkGetInstanceProcAddr);
        builder.set_app_name(config.appName)
            .set_engine_name("Stokbrot Engine")
            .require_api_version(1, 3, 0)
            .set_headless(config.window == nullptr);
        // vk-bootstrap caches its instance function pointers from the first instance of the process. A headless first
        // instance without VK_KHR_surface would leave the surface functions null for every later windowed device.
        builder.enable_extension("VK_KHR_surface");
        if (config.window != nullptr) { // the surface extensions SDL needs for this window's video driver
            uint32_t extensionCount = 0;
            const char *const *extensions = SDL_Vulkan_GetInstanceExtensions(&extensionCount);
            if (extensions == nullptr) {
                return fail(std::string("SDL cannot tell which Vulkan surface extensions it needs: ") + SDL_GetError());
            }
            for (uint32_t i = 0; i < extensionCount; ++i) {
                builder.enable_extension(extensions[i]);
            }
        }
        if (validation && syncValidation) {
            builder.add_validation_feature_enable(VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT);
        }
        if (validation) {
            builder.enable_validation_layers(true)
                .set_debug_callback(&debugMessengerCallback)
                .set_debug_messenger_severity(VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                              VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
                .set_debug_messenger_type(VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT);
        }
        vkb::Result<vkb::Instance> instance = builder.build();
        if (!instance) {
            return fail(vkbError("cannot create the Vulkan instance", instance.error(), instance.detailed_failure_reasons()));
        }
        impl->instance = instance.value();
        volkLoadInstanceOnly(impl->instance.instance);
    }
    if (config.window != nullptr) {
        impl->swapchain = std::make_unique<GpuSwapchain>();
        impl->swapchain->window = config.window->sdlWindow();
        if (!SDL_Vulkan_CreateSurface(impl->swapchain->window, impl->instance.instance, nullptr, &impl->swapchain->surface)) {
            return fail(std::string("cannot create the Vulkan surface for the window (was it created with vulkan = true?): ") +
                        SDL_GetError());
        }
    }

    // Our own check first, so a missing feature is reported by name (vk-bootstrap only says "no suitable device").
    std::vector<Candidate> candidates;
    {
        uint32_t count = 0;
        vkEnumeratePhysicalDevices(impl->instance.instance, &count, nullptr);
        std::vector<VkPhysicalDevice> handles(count);
        vkEnumeratePhysicalDevices(impl->instance.instance, &count, handles.data());
        for (VkPhysicalDevice handle : handles) {
            candidates.push_back(inspect(handle, config));
        }
    }
    const Candidate *chosen = nullptr;
    for (const Candidate &candidate : candidates) {
        if (candidate.problems.empty() && (chosen == nullptr || deviceTypeRank(candidate.type) < deviceTypeRank(chosen->type))) {
            chosen = &candidate;
        }
    }
    if (chosen == nullptr) {
        std::string message = candidates.empty() ? "no Vulkan device found" : "no GPU has what the engine needs:";
        for (const Candidate &candidate : candidates) {
            message += std::format("\n  {} ({}, Vulkan {}) lacks:", candidate.name, deviceTypeName(candidate.type),
                                   versionString(candidate.apiVersion));
            for (const std::string &problem : candidate.problems) {
                message += "\n    " + problem;
            }
        }
        return fail(message);
    }

    // Select the same device again through vk-bootstrap with every feature required, which enables them.
    FeatureChain wanted; // left unlinked: vk-bootstrap takes each struct on its own
    for (const FeatureEntry &entry : REQUIRED_FEATURES) {
        entry.field(wanted) = VK_TRUE;
    }
    vkb::PhysicalDeviceSelector selector(impl->instance);
    if (impl->swapchain) {
        selector.set_surface(impl->swapchain->surface);
    }
    selector.set_name(chosen->name)
        .require_present(impl->swapchain != nullptr)
        .set_minimum_version(1, 3)
        .set_required_features(wanted.core.features)
        .set_required_features_11(wanted.v11)
        .set_required_features_12(wanted.v12)
        .set_required_features_13(wanted.v13);
    for (const std::string &extension : config.requiredExtensions) {
        selector.add_required_extension(extension.c_str());
    }
    vkb::Result<vkb::PhysicalDevice> physical = selector.select();
    if (!physical) {
        return fail(vkbError("cannot select " + chosen->name, physical.error(), physical.detailed_failure_reasons()));
    }
    // Task 10.6: task and mesh shaders when the device has them (the renderer falls back to indexed draws without)
    VkPhysicalDeviceMeshShaderFeaturesEXT meshFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT};
    meshFeatures.meshShader = VK_TRUE;
    meshFeatures.taskShader = VK_TRUE;
    bool meshShaders = false;
    if (!config.noMeshShaders && physical->enable_extension_if_present("VK_EXT_mesh_shader")) {
        meshShaders = physical->enable_extension_features_if_present(meshFeatures);
    }
    // Task 11.9b: acceleration structures and ray queries, only when asked for (the lightmap baker) and present
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    asFeatures.accelerationStructure = VK_TRUE;
    VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    rayQueryFeatures.rayQuery = VK_TRUE;
    bool rayQuery = false;
    if (config.rayQuery && !config.forceNoRayQuery && physical->enable_extension_if_present("VK_KHR_deferred_host_operations") &&
        physical->enable_extension_if_present("VK_KHR_acceleration_structure") && physical->enable_extension_if_present("VK_KHR_ray_query")) {
        rayQuery = physical->enable_extension_features_if_present(asFeatures) && physical->enable_extension_features_if_present(rayQueryFeatures);
    }
    vkb::Result<vkb::Device> device = vkb::DeviceBuilder(physical.value()).build();
    if (!device) {
        return fail(vkbError("cannot create the Vulkan device", device.error(), device.detailed_failure_reasons()));
    }
    impl->device = device.value();
    volkLoadDevice(impl->device.device);

    vkb::Result<std::pair<VkQueue, uint32_t>> queue = impl->device.get_queue_and_index(vkb::QueueType::graphics);
    if (!queue) {
        return fail(vkbError("the device has no graphics queue", queue.error(), queue.detailed_failure_reasons()));
    }
    impl->graphicsQueue = queue->first;
    impl->graphicsQueueFamily = queue->second;
    if (impl->swapchain) { // frames are presented from the graphics queue
        VkBool32 canPresent = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(physical->physical_device, impl->graphicsQueueFamily, impl->swapchain->surface,
                                             &canPresent);
        if (!canPresent) {
            return fail(chosen->name + " cannot present to the window from its graphics queue family");
        }
        std::string swapchainError;
        if (!impl->createSwapchainObjects(swapchainError)) {
            return fail(swapchainError);
        }
        impl->swapchain->counters.format = GpuFormat::Bgra8Srgb;
    }

    {
        VmaAllocatorCreateInfo allocatorInfo{};
        allocatorInfo.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT; // bufferDeviceAddress is a required feature
        allocatorInfo.physicalDevice = physical->physical_device;
        allocatorInfo.device = impl->device.device;
        allocatorInfo.instance = impl->instance.instance;
        allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_3;
        VmaVulkanFunctions functions{}; // VMA fetches the rest itself (VMA_DYNAMIC_VULKAN_FUNCTIONS)
        functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
        functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
        allocatorInfo.pVulkanFunctions = &functions;
        const VkResult result = vmaCreateAllocator(&allocatorInfo, &impl->allocator);
        if (result != VK_SUCCESS) {
            return fail(std::format("cannot create the GPU memory allocator (VkResult {})", static_cast<int>(result)));
        }
    }
    {
        std::string cacheError;
        if (!impl->createPipelineCache(nullptr, 0, cacheError)) {
            return fail(cacheError);
        }
    }
    {
        std::string frameError;
        if (!impl->createFrames(frameError)) {
            return fail(frameError);
        }
    }
    impl->debugUtils = impl->instance.debug_messenger != VK_NULL_HANDLE; // the messenger needs VK_EXT_debug_utils
    impl->setObjectName(VK_OBJECT_TYPE_QUEUE, reinterpret_cast<uint64_t>(impl->graphicsQueue), "gpu.graphics_queue");
    impl->setObjectName(VK_OBJECT_TYPE_SEMAPHORE, reinterpret_cast<uint64_t>(impl->timeline), "gpu.frame_timeline");
    for (uint32_t i = 0; i < GpuDevice::FRAMES_IN_FLIGHT; ++i) {
        const std::string prefix = std::format("gpu.frame{}", i);
        impl->setObjectName(VK_OBJECT_TYPE_COMMAND_POOL, reinterpret_cast<uint64_t>(impl->frames[i].pool), prefix + ".pool");
        impl->setObjectName(VK_OBJECT_TYPE_COMMAND_BUFFER, reinterpret_cast<uint64_t>(impl->frames[i].commands), prefix + ".commands");
        if (impl->frames[i].queries != VK_NULL_HANDLE) {
            impl->setObjectName(VK_OBJECT_TYPE_QUERY_POOL, reinterpret_cast<uint64_t>(impl->frames[i].queries), prefix + ".timestamps");
        }
    }

    impl->info = {.name = chosen->name,
                  .type = deviceTypeName(chosen->type),
                  .apiVersion = versionString(chosen->apiVersion),
                  .driver = chosen->driver,
                  .validation = validation,
                  .syncValidation = validation && syncValidation,
                  .rayQuery = rayQuery,
                  .meshShaders = meshShaders};
    STOK_LOG_INFO(Gpu, "{} ({}, Vulkan {}, driver {}), validation {}", impl->info.name, impl->info.type,
                  impl->info.apiVersion, impl->info.driver,
                  validation ? (syncValidation ? "on (with synchronization validation)" : "on") : "off");
    return std::unique_ptr<GpuDevice>(new GpuDevice(std::move(impl)));
}

GpuDevice::GpuDevice(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

GpuDevice::~GpuDevice() = default;

const GpuDeviceInfo &GpuDevice::info() const { return impl_->info; }

bool GpuDevice::debugSubmitMessage(bool error, std::string_view text) {
    if (impl_->instance.debug_messenger == VK_NULL_HANDLE) {
        return false;
    }
    const std::string message(text);
    VkDebugUtilsMessengerCallbackDataEXT data{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT};
    data.pMessageIdName = "stok-test";
    data.pMessage = message.c_str();
    vkSubmitDebugUtilsMessageEXT(impl_->instance.instance,
                                 error ? VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT
                                       : VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
                                 VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, &data);
    return true;
}

const std::vector<GpuRequiredFeature> &gpuRequiredFeatures() {
    static const std::vector<GpuRequiredFeature> features = [] {
        std::vector<GpuRequiredFeature> list;
        for (const FeatureEntry &entry : REQUIRED_FEATURES) {
            list.push_back(entry.info);
        }
        return list;
    }();
    return features;
}

GpuValidationCounts gpuValidationCounts() {
    return {.errors = g_validationErrors.load(std::memory_order_relaxed),
            .warnings = g_validationWarnings.load(std::memory_order_relaxed)};
}

void registerGpuCVars(CVarRegistry &registry) {
    if (registry.exists("gpu.validation")) {
        return;
    }
    registry.add("gpu.validation", STOK_ASSERTS_ENABLED != 0,
                 "Enable the Vulkan validation layer (read when the GPU device is created; default on in debug and dev builds)");
    registry.add("gpu.sync_validation", false,
                 "Also enable the validation layer's synchronization validation: missing barriers become validation errors "
                 "(read when the GPU device is created; slower; STOK_SYNC_VALIDATION=1 does the same for every device)");
    registry.add<std::string>(
        "gpu.present_mode", "fifo",
        "Present mode of a window: fifo (vsync), fifo_relaxed, mailbox (vsync without waiting) or immediate (tearing); "
        "falls back to fifo if the GPU lacks it. Changes apply at the next frame",
        CVAR_SAVED, [](const CVarValue &value) -> std::string {
            return gpuPresentModeFromName(std::get<std::string>(value), nullptr)
                       ? std::string()
                       : "must be fifo, fifo_relaxed, mailbox or immediate, got '" + std::get<std::string>(value) + "'";
        });
    registry.add<std::string>(
        "gpu.simulate_missing_feature", "",
        "Tests: pretend the GPU lacks this required Vulkan feature (for example dynamicRendering), so device creation fails",
        CVAR_NONE, [](const CVarValue &value) -> std::string {
            const std::string &name = std::get<std::string>(value);
            if (name.empty() || std::any_of(std::begin(REQUIRED_FEATURES), std::end(REQUIRED_FEATURES),
                                            [&](const FeatureEntry &entry) { return name == entry.info.name; })) {
                return {};
            }
            return "'" + name + "' is not a required feature";
        });
}

} // namespace stok
