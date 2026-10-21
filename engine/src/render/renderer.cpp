// The renderer facade (Task 2.4): one offscreen sRGB colour target, cleared every frame, optionally copied to a readback
// buffer. Records Vulkan 1.3 commands (synchronization2, dynamic rendering) into the open frame of the GpuDevice.
#include "stok/render/renderer.hpp"

#include "gpu/gpu_device_impl.hpp"
#include "stok/core/assert.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/handle.hpp"
#include "stok/core/memory.hpp"
#include "stok/core/vfs.hpp"
#include "stok/render/test_scene.hpp"
#include "stok/render/ui_theme.hpp"

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <sstream>

STOK_DEFINE_LOG_CATEGORY(Render, "render")

namespace stok {

// A mesh in video memory: vertices are pulled by address, indices come from a real index buffer.
struct MeshEntry {
    GpuBufferHandle vertices;
    GpuBufferHandle indices;
    uint64_t vertexAddress = 0;
    uint32_t indexCount = 0;
    std::string name;
};

// A texture in video memory and its slot in the bindless texture array (set 0, binding 0 of the quad pipeline).
struct TextureEntry {
    GpuImageHandle image;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t slot = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipLevels = 0;
    std::string name;
};

constexpr uint32_t MAX_TEXTURES = 256;
constexpr int SAMPLER_KIND_COUNT = static_cast<int>(SamplerKind::Count_);

// What shaders/ui.slang reads from the push constants (32 bytes).
struct UiPushConstants {
    float scale[2];
    float translate[2];
    uint64_t vertices;
    uint32_t textureIndex;
    uint32_t padding;
};
static_assert(sizeof(UiPushConstants) == 32);
static_assert(sizeof(ImDrawIdx) == 2, "the UI index buffer is bound as 16-bit");
static_assert(sizeof(ImDrawVert) == 20, "shaders/ui.slang reads 5 words per vertex");

struct Renderer::Impl {
    GpuDevice *device = nullptr;
    Renderer *owner = nullptr; // the Renderer this is the Impl of
    uint32_t width = 0;
    uint32_t height = 0;
    GpuImageHandle target;
    GpuBufferHandle readback;
    VkImage image = VK_NULL_HANDLE;
    // Scene target (Task 2.11): everything is drawn in linear light into this RGBA16F image (values above 1.0 survive), then a blit
    // clamps and sRGB-encodes it into `target`. Same size as the target.
    GpuImageHandle hdr;
    GpuBufferHandle hdrReadback;
    VkImage hdrImage = VK_NULL_HANDLE;
    VkImageView hdrView = VK_NULL_HANDLE;
    VkBuffer hdrReadbackBuffer = VK_NULL_HANDLE;
    GpuImageHandle depth; // reversed-Z depth buffer, always the size of the target (Task 2.8)
    VkImage depthImage = VK_NULL_HANDLE;
    VkImageView depthView = VK_NULL_HANDLE;
    VkBuffer readbackBuffer = VK_NULL_HANDLE;
    int64_t frames = 0;
    int64_t captures = 0;
    int64_t resizes = 0;
    bool captureRecorded = false; // some frame copied the target to the readback buffer
    int64_t drawCalls = 0;
    Vfs *vfs = nullptr;
    VkPipelineLayout emptyLayout = VK_NULL_HANDLE; // no descriptors or push constants yet
    VkPipeline trianglePipeline = VK_NULL_HANDLE;
    VkPipeline meshPipeline = VK_NULL_HANDLE;
    VkPipeline meshPipelineDoubleSided = VK_NULL_HANDLE; // same shader, no face culling
    size_t loadedCacheBytes = 0;
    HandlePool<MeshEntry, MeshTag> meshes{MemoryTag::Render};
    int64_t trianglesDrawn = 0;
    uint32_t maxAnisotropy = 16;
    // Textured quads (Task 2.9): set 0 = one sampled image per texture, set 1 = one sampler per SamplerKind
    HandlePool<TextureEntry, TextureTag> textures{MemoryTag::Render};
    VkDescriptorSetLayout textureSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout samplerSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkSampler samplers[SAMPLER_KIND_COUNT] = {};
    VkDescriptorSet samplerSets[SAMPLER_KIND_COUNT] = {};
    // Bindless (Task 2.10): one set holds every texture, shaders pick one by the index in the push constants. A destroyed
    // texture's slot is reused only after the frames in flight that may still read it are done.
    VkDescriptorSet textureSet = VK_NULL_HANDLE;
    std::vector<uint32_t> freeSlots;
    std::vector<std::pair<uint32_t, int64_t>> retiredSlots; // slot, value of `frames` when it was retired
    uint32_t nextSlot = 0;
    uint32_t takeSlot();
    VkPipelineLayout quadLayout = VK_NULL_HANDLE;
    VkPipeline quadPipeline = VK_NULL_HANDLE;
    int64_t quadsDrawn = 0;
    int64_t lightsSubmitted = 0; // lights in the render lists so far (stored, not shaded before Phase 5)

    // Dear ImGui overlay (Task 2.12b): drawn into the 8-bit target after the blit, through a UNORM view because ImGui colours are
    // already gamma-encoded. Vertex and index data live in one pair of upload buffers per frame slot.
    bool uiEnabled = false;
    ImGuiContext *imgui = nullptr;
    VkImageView uiView = VK_NULL_HANDLE;
    VkPipeline uiPipeline = VK_NULL_HANDLE;
    struct UiBuffers {
        GpuBufferHandle vertices;
        GpuBufferHandle indices;
        uint64_t vertexCapacity = 0;
        uint64_t indexCapacity = 0;
    };
    UiBuffers uiBuffers[GpuDevice::FRAMES_IN_FLIGHT];
    int64_t uiDraws = 0;
    int64_t uiVertices = 0;
    bool createUiPipeline(std::string *error);
    void updateUiTextures(ImDrawData *data);
    bool drawUi(const RenderView &view, VkCommandBuffer commands); // true when it recorded a pass into the 8-bit target
    void destroyUi();

    bool createTarget(uint32_t newWidth, uint32_t newHeight, std::string *error);
    void retireTarget(); // the GPU may still use it: freed once the frames in flight are done
    void destroyTarget(); // the GPU is idle or never used it: freed now
    bool createPipelines(std::string *error);
    bool createQuadPipeline(std::string *error);
    void destroyTextureObjects(TextureEntry &texture); // the GPU is idle
    void savePipelineCache();
    void destroyPipelines();
};

namespace {

// The size of the push constant range shared by the mesh, quad and UI pipelines: the 128 bytes every Vulkan 1.3 device guarantees.
constexpr uint32_t PUSH_CONSTANT_BYTES = 128;

// What shaders/mesh.slang reads from the push constants.
constexpr uint32_t MESH_FLAG_AXIS_COLORS = 1u << 16;
constexpr uint32_t MESH_FLAG_NORMALS_VIEW = 1u << 17;
constexpr uint32_t MESH_FLAG_ALPHA_MASK = 1u << 18; // bits 24..31 then hold the cutoff in 1/255 steps
constexpr uint32_t MESH_ALPHA_CUTOFF_SHIFT = 24;
struct MeshPushConstants {
    float mvp[16];
    float baseColor[4];
    uint64_t vertexAddress;
    uint32_t flags; // bits 0..15: texture slot + 1 (0 = none), then MESH_FLAG_*
    float normalMatrix[9];
};
static_assert(sizeof(MeshPushConstants) == PUSH_CONSTANT_BYTES);

// out = a * b, all column-major 4x4
void multiply(const float *a, const float *b, float *out) {
    float result[16];
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a[k * 4 + row] * b[column * 4 + k];
            }
            result[column * 4 + row] = sum;
        }
    }
    std::memcpy(out, result, sizeof(result));
}

// What shaders/textured.slang reads from the push constants: 80 bytes (the block is padded to a multiple of 16).
struct QuadPushConstants {
    float mvp[16];
    float uvScale[2];
    uint32_t textureIndex; // slot in the bindless texture array
    uint32_t padding;
};
static_assert(sizeof(QuadPushConstants) == 80);

constexpr GpuFormat TARGET_FORMAT = GpuFormat::Rgba8Srgb;
constexpr VkFormat HDR_VK_FORMAT = VK_FORMAT_R16G16B16A16_SFLOAT; // GpuFormat::Rgba16Float: what the scene pipelines draw into

// IEEE half to float (the readback of the scene target)
float halfToFloat(uint16_t h) {
    const uint32_t sign = (h >> 15) & 1u;
    const uint32_t exponent = (h >> 10) & 0x1Fu;
    const uint32_t mantissa = h & 0x3FFu;
    float value;
    if (exponent == 0) {
        value = std::ldexp(static_cast<float>(mantissa), -24); // zero and subnormals
    } else if (exponent == 31) {
        value = mantissa == 0 ? std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
    } else {
        value = std::ldexp(static_cast<float>(mantissa | 0x400u), static_cast<int>(exponent) - 25);
    }
    return sign != 0 ? -value : value;
}
constexpr VkFormat DEPTH_VK_FORMAT = VK_FORMAT_D32_SFLOAT; // GpuFormat::Depth32Float
constexpr float DEPTH_CLEAR = 0.0f;                         // reversed-Z: the far plane
constexpr const char *PIPELINE_CACHE_PATH = "cache://pipeline_cache.bin";

VkImageMemoryBarrier2 imageBarrier(VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
                                   VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess,
                                   VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT) {
    VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = srcStage;
    barrier.srcAccessMask = srcAccess;
    barrier.dstStageMask = dstStage;
    barrier.dstAccessMask = dstAccess;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspect, 0, 1, 0, 1};
    return barrier;
}

VkBufferMemoryBarrier2 bufferBarrier(VkBuffer buffer, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                                     VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    barrier.srcStageMask = srcStage;
    barrier.srcAccessMask = srcAccess;
    barrier.dstStageMask = dstStage;
    barrier.dstAccessMask = dstAccess;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = buffer;
    barrier.offset = 0;
    barrier.size = VK_WHOLE_SIZE;
    return barrier;
}

void pipelineBarrier(VkCommandBuffer commands, const VkImageMemoryBarrier2 *images, uint32_t imageCount,
                     const VkBufferMemoryBarrier2 *buffers, uint32_t bufferCount) {
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = imageCount;
    dependency.pImageMemoryBarriers = images;
    dependency.bufferMemoryBarrierCount = bufferCount;
    dependency.pBufferMemoryBarriers = buffers;
    vkCmdPipelineBarrier2(commands, &dependency);
}

bool fail(std::string *error, std::string message) {
    STOK_LOG_ERROR(Render, "{}", message);
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

} // namespace

Renderer::Renderer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Renderer::~Renderer() {
    if (!impl_) {
        return;
    }
    STOK_PROFILE_ZONE("Renderer destroy");
    impl_->device->waitIdle(); // frames in flight may still draw into the target
    impl_->meshes.forEach([&](MeshHandle, MeshEntry &mesh) {
        impl_->device->destroyBuffer(mesh.vertices);
        impl_->device->destroyBuffer(mesh.indices);
    });
    impl_->meshes.clear();
    impl_->destroyUi(); // its textures and buffers first: ImGui still points at the textures
    impl_->textures.forEach([&](TextureHandle, TextureEntry &texture) { impl_->destroyTextureObjects(texture); });
    impl_->textures.clear();
    impl_->savePipelineCache();
    impl_->destroyPipelines();
    impl_->destroyTarget();
}

bool Renderer::Impl::createTarget(uint32_t newWidth, uint32_t newHeight, std::string *error) {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    GpuImageDesc imageDesc;
    imageDesc.width = newWidth;
    imageDesc.height = newHeight;
    imageDesc.format = TARGET_FORMAT;
    imageDesc.usage = GpuImageUsage::TransferDst | GpuImageUsage::TransferSrc; // the blit from the scene target writes it
    if (uiEnabled) {
        imageDesc.usage = imageDesc.usage | GpuImageUsage::ColorTarget; // the UI is drawn on top
        imageDesc.mutableFormat = true;                                   // through a UNORM view of the sRGB image
    }
    imageDesc.tag = GpuMemoryTag::RenderTarget;
    imageDesc.name = "renderer.target";
    GpuImageHandle newTarget = device->createImage(imageDesc, error);
    if (newTarget.isNull()) {
        return false;
    }

    GpuBufferDesc bufferDesc;
    bufferDesc.size = static_cast<uint64_t>(newWidth) * newHeight * gpuFormatBytesPerPixel(TARGET_FORMAT);
    bufferDesc.usage = GpuBufferUsage::TransferDst;
    bufferDesc.location = GpuMemoryLocation::Readback;
    bufferDesc.tag = GpuMemoryTag::Readback;
    bufferDesc.name = "renderer.readback";
    GpuBufferHandle newReadback = device->createBuffer(bufferDesc, error);
    if (newReadback.isNull()) {
        device->destroyImage(newTarget);
        return false;
    }

    GpuImageDesc depthDesc;
    depthDesc.width = newWidth;
    depthDesc.height = newHeight;
    depthDesc.format = GpuFormat::Depth32Float;
    depthDesc.usage = GpuImageUsage::DepthTarget;
    depthDesc.tag = GpuMemoryTag::RenderTarget;
    depthDesc.name = "renderer.depth";
    GpuImageHandle newDepth = device->createImage(depthDesc, error);
    if (newDepth.isNull()) {
        device->destroyImage(newTarget);
        device->destroyBuffer(newReadback);
        return false;
    }

    GpuImageDesc hdrDesc;
    hdrDesc.width = newWidth;
    hdrDesc.height = newHeight;
    hdrDesc.format = GpuFormat::Rgba16Float;
    hdrDesc.usage = GpuImageUsage::ColorTarget | GpuImageUsage::TransferSrc;
    hdrDesc.tag = GpuMemoryTag::RenderTarget;
    hdrDesc.name = "renderer.hdr";
    GpuImageHandle newHdr = device->createImage(hdrDesc, error);
    GpuBufferHandle newHdrReadback;
    if (!newHdr.isNull()) {
        GpuBufferDesc hdrBufferDesc;
        hdrBufferDesc.size = static_cast<uint64_t>(newWidth) * newHeight * gpuFormatBytesPerPixel(GpuFormat::Rgba16Float);
        hdrBufferDesc.usage = GpuBufferUsage::TransferDst;
        hdrBufferDesc.location = GpuMemoryLocation::Readback;
        hdrBufferDesc.tag = GpuMemoryTag::Readback;
        hdrBufferDesc.name = "renderer.hdr.readback";
        newHdrReadback = device->createBuffer(hdrBufferDesc, error);
    }
    if (newHdr.isNull() || newHdrReadback.isNull()) {
        device->destroyImage(newHdr);
        device->destroyImage(newTarget);
        device->destroyImage(newDepth);
        device->destroyBuffer(newReadback);
        return false;
    }

    VkImage newImage = VK_NULL_HANDLE;
    VkImage newDepthImage = VK_NULL_HANDLE;
    VkImage newHdrImage = VK_NULL_HANDLE;
    VkBuffer newBuffer = VK_NULL_HANDLE;
    VkBuffer newHdrBuffer = VK_NULL_HANDLE;
    {
        std::lock_guard lock(gpu.resourceMutex);
        newImage = gpu.images.get(newTarget)->image;
        newDepthImage = gpu.images.get(newDepth)->image;
        newHdrImage = gpu.images.get(newHdr)->image;
        newBuffer = gpu.buffers.get(newReadback)->buffer;
        newHdrBuffer = gpu.buffers.get(newHdrReadback)->buffer;
    }
    auto makeView = [&](VkImage source, VkFormat format, VkImageAspectFlags aspect, const char *name, VkImageView *out) {
        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = source;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = format;
        viewInfo.subresourceRange = {aspect, 0, 1, 0, 1};
        if (const VkResult result = vkCreateImageView(gpu.device.device, &viewInfo, nullptr, out); result != VK_SUCCESS) {
            fail(error, std::format("cannot create the {} (VkResult {})", name, static_cast<int>(result)));
            return false;
        }
        gpu.setObjectName(VK_OBJECT_TYPE_IMAGE_VIEW, reinterpret_cast<uint64_t>(*out), name);
        return true;
    };
    VkImageView newDepthView = VK_NULL_HANDLE;
    VkImageView newHdrView = VK_NULL_HANDLE;
    VkImageView newUiView = VK_NULL_HANDLE;
    if (!makeView(newDepthImage, DEPTH_VK_FORMAT, VK_IMAGE_ASPECT_DEPTH_BIT, "renderer.depth.view", &newDepthView) ||
        !makeView(newHdrImage, HDR_VK_FORMAT, VK_IMAGE_ASPECT_COLOR_BIT, "renderer.hdr.view", &newHdrView) ||
        (uiEnabled && !makeView(newImage, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, "renderer.target.ui_view", &newUiView))) {
        for (const VkImageView created : {newDepthView, newHdrView}) {
            if (created != VK_NULL_HANDLE) {
                vkDestroyImageView(gpu.device.device, created, nullptr);
            }
        }
        device->destroyImage(newHdr);
        device->destroyBuffer(newHdrReadback);
        device->destroyImage(newTarget);
        device->destroyImage(newDepth);
        device->destroyBuffer(newReadback);
        return false;
    }

    target = newTarget;
    readback = newReadback;
    depth = newDepth;
    hdr = newHdr;
    hdrReadback = newHdrReadback;
    image = newImage;
    depthImage = newDepthImage;
    hdrImage = newHdrImage;
    readbackBuffer = newBuffer;
    hdrReadbackBuffer = newHdrBuffer;
    hdrView = newHdrView;
    depthView = newDepthView;
    uiView = newUiView;
    width = newWidth;
    height = newHeight;
    captureRecorded = false; // the new readback buffer is empty
    return true;
}

// Loads the pipeline cache and the shaders and builds every pipeline the renderer draws with.
bool Renderer::Impl::createPipelines(std::string *error) {
    STOK_PROFILE_ZONE("Renderer createPipelines");
    GpuDevice::Impl &gpu = gpuInternal(*device);
    std::string message;
    if (const std::optional<std::vector<uint8_t>> cached = vfs->readFile(PIPELINE_CACHE_PATH, nullptr)) {
        loadedCacheBytes = cached->size();
        if (!device->loadPipelineCache(cached->data(), cached->size(), &message)) {
            return fail(error, message);
        }
    }

    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    if (const VkResult result = vkCreatePipelineLayout(gpu.device.device, &layoutInfo, nullptr, &emptyLayout); result != VK_SUCCESS) {
        return fail(error, std::format("cannot create the pipeline layout (VkResult {})", static_cast<int>(result)));
    }

    const std::string shaderPath = "engine://shaders/triangle.spv";
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs->readFile(shaderPath, &readError);
    if (!spirv) {
        return fail(error, std::format("cannot load shader {}: {}", shaderPath, readError));
    }
    VkShaderModule module = gpu.createShaderModule(spirv->data(), spirv->size(), "triangle.spv", message);
    if (module == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    GpuGraphicsPipelineDesc desc;
    desc.name = "pipeline.triangle";
    desc.layout = emptyLayout;
    desc.vertex = module; // one module holds both entry points
    desc.fragment = module;
    desc.colorFormats = {HDR_VK_FORMAT};
    desc.depthFormat = DEPTH_VK_FORMAT; // the pass has a depth attachment; the triangle neither tests nor writes it
    desc.cullMode = VK_CULL_MODE_NONE;
    trianglePipeline = gpu.createGraphicsPipeline(desc, message);
    vkDestroyShaderModule(gpu.device.device, module, nullptr); // a pipeline keeps its own copy
    if (trianglePipeline == VK_NULL_HANDLE) {
        return fail(error, message);
    }

    // The mesh pipeline: vertex pulling, so no vertex input; the matrix and the vertex buffer address are push constants. It shares
    // the quad pipeline's layout (bindless textures, samplers, 128 bytes of push constants), so that is created first.
    if (!createQuadPipeline(error)) {
        return false;
    }
    const std::string meshPath = "engine://shaders/mesh.spv";
    const std::optional<std::vector<uint8_t>> meshSpirv = vfs->readFile(meshPath, &readError);
    if (!meshSpirv) {
        return fail(error, std::format("cannot load shader {}: {}", meshPath, readError));
    }
    module = gpu.createShaderModule(meshSpirv->data(), meshSpirv->size(), "mesh.spv", message);
    if (module == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    GpuGraphicsPipelineDesc meshDesc;
    meshDesc.name = "pipeline.mesh";
    meshDesc.layout = quadLayout;
    meshDesc.vertex = module;
    meshDesc.fragment = module;
    meshDesc.colorFormats = {HDR_VK_FORMAT};
    meshDesc.depthFormat = DEPTH_VK_FORMAT;
    meshDesc.depthTest = true; // reversed-Z: nearer fragments have the larger value, so GREATER passes (the default)
    meshDesc.depthWrite = true;
    meshDesc.cullMode = VK_CULL_MODE_BACK_BIT;
    // The view-projection flips y for Vulkan's clip space, so a triangle that is counter-clockwise seen from outside (Y up) is
    // counter-clockwise on screen too, which is what frontFace is measured in.
    meshDesc.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    meshPipeline = gpu.createGraphicsPipeline(meshDesc, message);
    if (meshPipeline != VK_NULL_HANDLE) {
        meshDesc.name = "pipeline.mesh_double_sided";
        meshDesc.cullMode = VK_CULL_MODE_NONE;
        meshPipelineDoubleSided = gpu.createGraphicsPipeline(meshDesc, message);
    }
    vkDestroyShaderModule(gpu.device.device, module, nullptr);
    if (meshPipeline == VK_NULL_HANDLE || meshPipelineDoubleSided == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    return !uiEnabled || createUiPipeline(error);
}

bool Renderer::Impl::createUiPipeline(std::string *error) {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    const std::string path = "engine://shaders/ui.spv";
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs->readFile(path, &readError);
    if (!spirv) {
        return fail(error, std::format("cannot load shader {}: {}", path, readError));
    }
    std::string message;
    VkShaderModule module = gpu.createShaderModule(spirv->data(), spirv->size(), "ui.spv", message);
    if (module == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    GpuGraphicsPipelineDesc desc;
    desc.name = "pipeline.ui";
    desc.layout = quadLayout; // the same two sets and a push constant range that is big enough
    desc.vertex = module;
    desc.fragment = module;
    desc.colorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
    desc.cullMode = VK_CULL_MODE_NONE;
    desc.blend = true;
    uiPipeline = gpu.createGraphicsPipeline(desc, message);
    vkDestroyShaderModule(gpu.device.device, module, nullptr);
    if (uiPipeline == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    return true;
}

// Samplers, descriptor layouts and pool, and the pipeline of shaders/textured.slang.
bool Renderer::Impl::createQuadPipeline(std::string *error) {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    VkDevice vkDevice = gpu.device.device;
    auto layoutFor = [&](VkDescriptorType type, uint32_t count, VkDescriptorSetLayout *out) {
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = type;
        binding.descriptorCount = count;
        binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        // the array may have unused slots, and slots are written while earlier frames are still in flight
        const VkDescriptorBindingFlags bindingFlags =
            count > 1 ? (VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT) : 0;
        VkDescriptorSetLayoutBindingFlagsCreateInfo flags{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        flags.bindingCount = 1;
        flags.pBindingFlags = &bindingFlags;
        VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        info.pNext = &flags;
        info.flags = count > 1 ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT : 0;
        info.bindingCount = 1;
        info.pBindings = &binding;
        return vkCreateDescriptorSetLayout(vkDevice, &info, nullptr, out) == VK_SUCCESS;
    };
    if (!layoutFor(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_TEXTURES, &textureSetLayout) ||
        !layoutFor(VK_DESCRIPTOR_TYPE_SAMPLER, 1, &samplerSetLayout)) {
        return fail(error, "cannot create the descriptor set layouts for textures");
    }

    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_TEXTURES}, {VK_DESCRIPTOR_TYPE_SAMPLER, SAMPLER_KIND_COUNT}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    poolInfo.maxSets = 1 + SAMPLER_KIND_COUNT;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    if (vkCreateDescriptorPool(vkDevice, &poolInfo, nullptr, &descriptorPool) != VK_SUCCESS) {
        return fail(error, "cannot create the descriptor pool for textures");
    }
    gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_POOL, reinterpret_cast<uint64_t>(descriptorPool), "renderer.descriptorPool");

    VkDescriptorSetAllocateInfo textureAllocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    textureAllocate.descriptorPool = descriptorPool;
    textureAllocate.descriptorSetCount = 1;
    textureAllocate.pSetLayouts = &textureSetLayout;
    if (vkAllocateDescriptorSets(vkDevice, &textureAllocate, &textureSet) != VK_SUCCESS) {
        return fail(error, "cannot allocate the bindless texture descriptor set");
    }
    gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(textureSet), "renderer.textureTable");

    const float deviceMaxAnisotropy = gpu.device.physical_device.properties.limits.maxSamplerAnisotropy;
    const float anisotropy = std::min(static_cast<float>(maxAnisotropy), deviceMaxAnisotropy);
    static constexpr const char *SAMPLER_NAMES[SAMPLER_KIND_COUNT] = {"nearest", "linear_no_mips", "trilinear", "anisotropic", "linear_mip_nearest"};
    for (int kind = 0; kind < SAMPLER_KIND_COUNT; ++kind) {
        VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        info.magFilter = VK_FILTER_LINEAR;
        info.minFilter = VK_FILTER_LINEAR;
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        info.minLod = 0.0f;
        info.maxLod = VK_LOD_CLAMP_NONE;
        switch (static_cast<SamplerKind>(kind)) {
        case SamplerKind::Nearest:
            info.magFilter = info.minFilter = VK_FILTER_NEAREST;
            info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            break;
        case SamplerKind::LinearNoMips:
            info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            info.maxLod = 0.0f;
            break;
        case SamplerKind::Trilinear: break;
        case SamplerKind::Anisotropic:
            info.anisotropyEnable = anisotropy > 1.0f ? VK_TRUE : VK_FALSE;
            info.maxAnisotropy = std::max(anisotropy, 1.0f);
            break;
        case SamplerKind::LinearMipNearest: info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST; break;
        case SamplerKind::Count_: break;
        }
        if (vkCreateSampler(vkDevice, &info, nullptr, &samplers[kind]) != VK_SUCCESS) {
            return fail(error, std::format("cannot create the {} sampler", SAMPLER_NAMES[kind]));
        }
        gpu.setObjectName(VK_OBJECT_TYPE_SAMPLER, reinterpret_cast<uint64_t>(samplers[kind]), std::string("sampler.") + SAMPLER_NAMES[kind]);

        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = descriptorPool;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &samplerSetLayout;
        if (vkAllocateDescriptorSets(vkDevice, &allocate, &samplerSets[kind]) != VK_SUCCESS) {
            return fail(error, "cannot allocate a sampler descriptor set");
        }
        gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(samplerSets[kind]),
                          std::string("renderer.samplerSet.") + SAMPLER_NAMES[kind]);
        VkDescriptorImageInfo imageInfo{};
        imageInfo.sampler = samplers[kind];
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = samplerSets[kind];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        write.pImageInfo = &imageInfo;
        vkUpdateDescriptorSets(vkDevice, 1, &write, 0, nullptr);
    }

    const VkDescriptorSetLayout setLayouts[] = {textureSetLayout, samplerSetLayout};
    const VkPushConstantRange pushRange{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, PUSH_CONSTANT_BYTES};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 2;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(vkDevice, &layoutInfo, nullptr, &quadLayout) != VK_SUCCESS) {
        return fail(error, "cannot create the textured quad pipeline layout");
    }

    const std::string path = "engine://shaders/textured.spv";
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs->readFile(path, &readError);
    if (!spirv) {
        return fail(error, std::format("cannot load shader {}: {}", path, readError));
    }
    std::string message;
    VkShaderModule module = gpu.createShaderModule(spirv->data(), spirv->size(), "textured.spv", message);
    if (module == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    GpuGraphicsPipelineDesc desc;
    desc.name = "pipeline.textured";
    desc.layout = quadLayout;
    desc.vertex = module;
    desc.fragment = module;
    desc.colorFormats = {HDR_VK_FORMAT};
    desc.depthFormat = DEPTH_VK_FORMAT;
    desc.depthTest = true;
    desc.depthWrite = true;
    desc.cullMode = VK_CULL_MODE_NONE; // quads are two-sided
    quadPipeline = gpu.createGraphicsPipeline(desc, message);
    vkDestroyShaderModule(vkDevice, module, nullptr);
    if (quadPipeline == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    return true;
}

void Renderer::Impl::destroyPipelines() {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    if (uiPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, uiPipeline, nullptr);
        uiPipeline = VK_NULL_HANDLE;
    }
    if (quadPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, quadPipeline, nullptr);
        quadPipeline = VK_NULL_HANDLE;
    }
    if (quadLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(gpu.device.device, quadLayout, nullptr);
        quadLayout = VK_NULL_HANDLE;
    }
    for (VkSampler &sampler : samplers) {
        if (sampler != VK_NULL_HANDLE) {
            vkDestroySampler(gpu.device.device, sampler, nullptr);
            sampler = VK_NULL_HANDLE;
        }
    }
    if (descriptorPool != VK_NULL_HANDLE) { // frees the sets in it
        vkDestroyDescriptorPool(gpu.device.device, descriptorPool, nullptr);
        descriptorPool = VK_NULL_HANDLE;
    }
    if (textureSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(gpu.device.device, textureSetLayout, nullptr);
        textureSetLayout = VK_NULL_HANDLE;
    }
    if (samplerSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(gpu.device.device, samplerSetLayout, nullptr);
        samplerSetLayout = VK_NULL_HANDLE;
    }
    if (trianglePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, trianglePipeline, nullptr);
        trianglePipeline = VK_NULL_HANDLE;
    }
    if (meshPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, meshPipeline, nullptr);
        meshPipeline = VK_NULL_HANDLE;
    }
    if (meshPipelineDoubleSided != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, meshPipelineDoubleSided, nullptr);
        meshPipelineDoubleSided = VK_NULL_HANDLE;
    }
    if (emptyLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(gpu.device.device, emptyLayout, nullptr);
        emptyLayout = VK_NULL_HANDLE;
    }
}

// Writes the cache back when this run taught it something (a pipeline that was not a cache hit), so a normal start-up
// that only hits the cache does not rewrite the file.
void Renderer::Impl::savePipelineCache() {
    if (vfs == nullptr) {
        return;
    }
    const GpuPipelineStats stats = device->pipelineStats();
    if (stats.created == 0 || (stats.cacheHits == stats.created && loadedCacheBytes != 0)) {
        return;
    }
    const std::vector<uint8_t> data = device->pipelineCacheData();
    std::string error;
    if (data.empty() ||
        !vfs->writeFile(PIPELINE_CACHE_PATH, std::string_view(reinterpret_cast<const char *>(data.data()), data.size()), &error)) {
        STOK_LOG_WARN(Render, "pipeline cache not saved: {}", error.empty() ? "the driver returned no data" : error);
        return;
    }
    STOK_LOG_INFO(Render, "pipeline cache saved: {} bytes", data.size());
}

void Renderer::Impl::retireTarget() {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    const VkImageView oldHdrView = hdrView;
    const VkImageView oldDepthView = depthView;
    const VkImageView oldUiView = uiView;
    VkDevice vkDevice = gpu.device.device;
    gpu.defer([vkDevice, oldHdrView, oldDepthView, oldUiView] {
        vkDestroyImageView(vkDevice, oldHdrView, nullptr);
        vkDestroyImageView(vkDevice, oldDepthView, nullptr);
        if (oldUiView != VK_NULL_HANDLE) {
            vkDestroyImageView(vkDevice, oldUiView, nullptr);
        }
    });
    uiView = VK_NULL_HANDLE;
    device->retireImage(target);
    device->retireImage(depth);
    device->retireImage(hdr);
    device->retireBuffer(readback);
    device->retireBuffer(hdrReadback);
    hdrView = VK_NULL_HANDLE;
    depthView = VK_NULL_HANDLE;
}

void Renderer::Impl::destroyTarget() {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    if (hdrView != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, hdrView, nullptr);
        hdrView = VK_NULL_HANDLE;
    }
    if (depthView != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, depthView, nullptr);
        depthView = VK_NULL_HANDLE;
    }
    if (uiView != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, uiView, nullptr);
        uiView = VK_NULL_HANDLE;
    }
    device->destroyImage(target);
    device->destroyImage(depth);
    device->destroyImage(hdr);
    device->destroyBuffer(readback);
    device->destroyBuffer(hdrReadback);
}

std::unique_ptr<Renderer> Renderer::create(GpuDevice &device, const RendererConfig &config, std::string *error) {
    STOK_PROFILE_ZONE("Renderer create");
    GpuDevice::Impl &gpu = gpuInternal(device);
    const uint32_t maxDimension = gpu.device.physical_device.properties.limits.maxImageDimension2D;
    if (config.width == 0 || config.height == 0 || config.width > maxDimension || config.height > maxDimension) {
        fail(error, std::format("cannot create a {}x{} render target: the size must be between 1 and {} on this GPU",
                                config.width, config.height, maxDimension));
        return nullptr;
    }

    auto impl = std::make_unique<Impl>();
    impl->device = &device;
    impl->vfs = config.vfs;
    impl->maxAnisotropy = config.maxAnisotropy;
    impl->uiEnabled = config.ui;
    if (config.ui && config.vfs == nullptr) {
        fail(error, "RendererConfig::ui needs RendererConfig::vfs (the UI shader is loaded from engine://)");
        return nullptr;
    }
    if (!impl->createTarget(config.width, config.height, error)) {
        return nullptr;
    }
    if (impl->vfs != nullptr && !impl->createPipelines(error)) {
        impl->destroyPipelines();
        impl->destroyTarget();
        return nullptr;
    }

    if (config.ui) {
        IMGUI_CHECKVERSION();
        impl->imgui = ImGui::CreateContext();
        ImGui::SetCurrentContext(impl->imgui);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr; // no imgui.ini next to the executable: window layouts are saved by the editor itself
        io.LogFilename = nullptr;
        io.BackendRendererName = "stok_renderer";
        io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures;
        applyUiTheme();
    }

    STOK_LOG_INFO(Render, "offscreen target {}x{} {}{}", config.width, config.height, gpuFormatName(TARGET_FORMAT),
                  config.ui ? ", UI overlay on" : "");
    std::unique_ptr<Renderer> renderer(new Renderer(std::move(impl)));
    renderer->impl_->owner = renderer.get();
    return renderer;
}

// Creates, updates and destroys the GPU textures ImGui asks for (the font atlas, in this build). An update rebuilds the whole
// texture: the atlas is small and changes rarely.
void Renderer::Impl::updateUiTextures(ImDrawData *data) {
    if (data->Textures == nullptr) {
        return;
    }
    for (ImTextureData *texture : *data->Textures) {
        auto handleOf = [](const ImTextureData *t) { return TextureHandle::fromRaw(reinterpret_cast<uint64_t>(t->BackendUserData)); };
        if (texture->Status == ImTextureStatus_WantCreate || texture->Status == ImTextureStatus_WantUpdates) {
            TextureData upload;
            upload.width = static_cast<uint32_t>(texture->Width);
            upload.height = static_cast<uint32_t>(texture->Height);
            upload.format = GpuFormat::Rgba8Unorm; // glyph coverage and colours are not sRGB-encoded
            upload.generateMips = false;
            const size_t count = static_cast<size_t>(texture->Width) * static_cast<size_t>(texture->Height);
            upload.pixels.resize(count * 4);
            if (texture->Format == ImTextureFormat_RGBA32) {
                std::memcpy(upload.pixels.data(), texture->GetPixels(), upload.pixels.size());
            } else { // Alpha8: white with the coverage in alpha
                const unsigned char *alpha = static_cast<const unsigned char *>(texture->GetPixels());
                for (size_t i = 0; i < count; ++i) {
                    upload.pixels[i * 4 + 0] = upload.pixels[i * 4 + 1] = upload.pixels[i * 4 + 2] = 255;
                    upload.pixels[i * 4 + 3] = alpha[i];
                }
            }
            std::string error;
            const TextureHandle created = owner->createTexture(upload, std::format("ui.atlas{}", texture->UniqueID), &error);
            STOK_VERIFY(!created.isNull(), "cannot create the UI texture: {}", error);
            if (const TextureHandle old = handleOf(texture); !old.isNull()) {
                owner->destroyTexture(old);
            }
            texture->BackendUserData = reinterpret_cast<void *>(created.raw());
            texture->SetTexID(static_cast<ImTextureID>(textures.get(created)->slot) + 1); // 0 is ImTextureID_Invalid
            texture->SetStatus(ImTextureStatus_OK);
        } else if (texture->Status == ImTextureStatus_WantDestroy && texture->UnusedFrames >= static_cast<int>(GpuDevice::FRAMES_IN_FLIGHT)) {
            if (const TextureHandle old = handleOf(texture); !old.isNull()) {
                owner->destroyTexture(old);
            }
            texture->BackendUserData = nullptr;
            texture->SetTexID(ImTextureID_Invalid);
            texture->SetStatus(ImTextureStatus_Destroyed);
        }
    }
}

bool Renderer::Impl::drawUi(const RenderView &view, VkCommandBuffer commands) {
    STOK_PROFILE_ZONE("ui");
    GpuDevice::Impl &gpu = gpuInternal(*device);
    ImGui::SetCurrentContext(imgui);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    io.DeltaTime = view.deltaSeconds > 0.0f ? view.deltaSeconds : 1.0f / 60.0f;
    {
        STOK_PROFILE_ZONE("ui build");
        ImGui::NewFrame();
        if (view.ui) {
            view.ui();
        }
        ImGui::Render();
    }
    ImDrawData *data = ImGui::GetDrawData();
    updateUiTextures(data);
    uiVertices = data->TotalVtxCount;
    if (data->TotalVtxCount == 0 || data->TotalIdxCount == 0) {
        return false;
    }

    UiBuffers &buffers = uiBuffers[gpu.currentSlot];
    auto ensure = [&](GpuBufferHandle &buffer, uint64_t &capacity, uint64_t needed, GpuBufferUsage usage, const char *what) {
        if (needed <= capacity) {
            return;
        }
        if (!buffer.isNull()) {
            device->retireBuffer(buffer); // an earlier frame in flight may still read the old one
        }
        GpuBufferDesc desc;
        desc.size = std::max<uint64_t>(needed * 2, 64 * 1024);
        desc.usage = usage;
        desc.location = GpuMemoryLocation::Upload;
        desc.tag = GpuMemoryTag::Geometry;
        desc.name = std::format("ui.{}.{}", what, gpu.currentSlot);
        std::string error;
        buffer = device->createBuffer(desc, &error);
        STOK_VERIFY(!buffer.isNull(), "cannot create the UI {} buffer: {}", what, error);
        capacity = desc.size;
    };
    ensure(buffers.vertices, buffers.vertexCapacity, static_cast<uint64_t>(data->TotalVtxCount) * sizeof(ImDrawVert),
           GpuBufferUsage::DeviceAddress, "vertices");
    ensure(buffers.indices, buffers.indexCapacity, static_cast<uint64_t>(data->TotalIdxCount) * sizeof(ImDrawIdx), GpuBufferUsage::Index,
           "indices");
    {
        STOK_PROFILE_ZONE("ui upload");
        auto *vertexDst = static_cast<unsigned char *>(device->mappedData(buffers.vertices));
        auto *indexDst = static_cast<unsigned char *>(device->mappedData(buffers.indices));
        for (int n = 0; n < data->CmdListsCount; ++n) {
            const ImDrawList *list = data->CmdLists[n];
            std::memcpy(vertexDst, list->VtxBuffer.Data, static_cast<size_t>(list->VtxBuffer.Size) * sizeof(ImDrawVert));
            std::memcpy(indexDst, list->IdxBuffer.Data, static_cast<size_t>(list->IdxBuffer.Size) * sizeof(ImDrawIdx));
            vertexDst += static_cast<size_t>(list->VtxBuffer.Size) * sizeof(ImDrawVert);
            indexDst += static_cast<size_t>(list->IdxBuffer.Size) * sizeof(ImDrawIdx);
        }
    }
    VkBuffer indexBuffer = VK_NULL_HANDLE;
    {
        std::lock_guard lock(gpu.resourceMutex);
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffers.vertices)->allocation, 0, VK_WHOLE_SIZE);
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffers.indices)->allocation, 0, VK_WHOLE_SIZE);
        indexBuffer = gpu.buffers.get(buffers.indices)->buffer;
    }
    const uint64_t vertexAddress = device->bufferAddress(buffers.vertices);

    device->beginPass("ui");
    // the blit wrote the target: now it is a colour attachment (and stays one until the copy-out or present barrier)
    const VkImageMemoryBarrier2 toColor =
        imageBarrier(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT,
                     VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    pipelineBarrier(commands, &toColor, 1, nullptr, 0);

    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = uiView;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {width, height}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    vkCmdBeginRendering(commands, &rendering);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, uiPipeline);
    const VkDescriptorSet sets[] = {textureSet, samplerSets[static_cast<int>(SamplerKind::LinearNoMips)]};
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, quadLayout, 0, 2, sets, 0, nullptr);
    vkCmdBindIndexBuffer(commands, indexBuffer, 0, VK_INDEX_TYPE_UINT16);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    vkCmdSetViewport(commands, 0, 1, &viewport);

    UiPushConstants constants{};
    constants.scale[0] = 2.0f / data->DisplaySize.x;
    constants.scale[1] = 2.0f / data->DisplaySize.y;
    constants.translate[0] = -1.0f - data->DisplayPos.x * constants.scale[0];
    constants.translate[1] = -1.0f - data->DisplayPos.y * constants.scale[1];
    uint32_t vertexOffset = 0;
    uint32_t indexOffset = 0;
    for (int n = 0; n < data->CmdListsCount; ++n) {
        const ImDrawList *list = data->CmdLists[n];
        for (const ImDrawCmd &cmd : list->CmdBuffer) {
            STOK_VERIFY(cmd.UserCallback == nullptr, "UI draw callbacks are not supported");
            const float minX = std::max(cmd.ClipRect.x - data->DisplayPos.x, 0.0f);
            const float minY = std::max(cmd.ClipRect.y - data->DisplayPos.y, 0.0f);
            const float maxX = std::min(cmd.ClipRect.z - data->DisplayPos.x, static_cast<float>(width));
            const float maxY = std::min(cmd.ClipRect.w - data->DisplayPos.y, static_cast<float>(height));
            if (maxX <= minX || maxY <= minY) {
                continue;
            }
            const VkRect2D scissor{{static_cast<int32_t>(minX), static_cast<int32_t>(minY)},
                                   {static_cast<uint32_t>(maxX - minX + 0.999f), static_cast<uint32_t>(maxY - minY + 0.999f)}};
            vkCmdSetScissor(commands, 0, 1, &scissor);
            constants.vertices = vertexAddress + static_cast<uint64_t>(vertexOffset + cmd.VtxOffset) * sizeof(ImDrawVert);
            constants.textureIndex = static_cast<uint32_t>(cmd.GetTexID() - 1);
            vkCmdPushConstants(commands, quadLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
            vkCmdDrawIndexed(commands, cmd.ElemCount, 1, indexOffset + cmd.IdxOffset, 0, 0);
            ++drawCalls;
            ++uiDraws;
        }
        vertexOffset += static_cast<uint32_t>(list->VtxBuffer.Size);
        indexOffset += static_cast<uint32_t>(list->IdxBuffer.Size);
    }
    vkCmdEndRendering(commands);
    device->endPass();
    return true;
}

void Renderer::Impl::destroyUi() {
    if (imgui == nullptr) {
        return;
    }
    ImGui::SetCurrentContext(imgui);
    for (UiBuffers &buffers : uiBuffers) {
        device->destroyBuffer(buffers.vertices);
        device->destroyBuffer(buffers.indices);
        buffers = {};
    }
    ImGui::DestroyContext(imgui);
    imgui = nullptr;
}

void Renderer::renderFrame(const RenderView &view, bool captureForReadback) {
    impl_->lightsSubmitted += static_cast<int64_t>(view.list.lights.size());
    STOK_PROFILE_ZONE("Renderer renderFrame");
    GpuDevice &device = *impl_->device;
    device.beginFrame();
    GpuDevice::Impl &gpu = gpuInternal(device);
    const VkCommandBuffer commands = gpu.frames[gpu.currentSlot].commands;

    // With a window: take the swapchain image first (this also rebuilds the swapchain after a resize), and make the target
    // the size of the window. No image (minimized) means the frame is still drawn, but not shown.
    bool presenting = false;
    if (device.hasSwapchain() && device.acquireSwapchainImage()) {
        presenting = true;
        const GpuSwapchainInfo swapchain = device.swapchainInfo();
        if (swapchain.width != impl_->width || swapchain.height != impl_->height) {
            STOK_PROFILE_ZONE("resize target");
            STOK_LOG_INFO(Render, "target {}x{} -> {}x{}", impl_->width, impl_->height, swapchain.width, swapchain.height);
            impl_->retireTarget();
            std::string error;
            STOK_VERIFY(impl_->createTarget(swapchain.width, swapchain.height, &error), "cannot resize the render target: {}", error);
            ++impl_->resizes;
        }
    }

    device.beginPass("scene");
    // The previous frame (the other slot) may still be copying or blitting out of the scene target: wait for it before drawing
    // again. The contents are cleared anyway, so the old layout and data are discarded.
    {
        const VkImageMemoryBarrier2 toHdr =
            imageBarrier(impl_->hdrImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT, 0,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        pipelineBarrier(commands, &toHdr, 1, nullptr, 0);
    }

    {
        // the previous frame's depth writes must be finished before this frame's tests; the old contents are discarded
        const VkImageMemoryBarrier2 toDepth = imageBarrier(
            impl_->depthImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        pipelineBarrier(commands, &toDepth, 1, nullptr, 0);
    }

    {
        STOK_PROFILE_ZONE("clear pass");
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = impl_->hdrView;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        std::memcpy(color.clearValue.color.float32, view.clearColor, sizeof(color.clearValue.color.float32));
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = {{0, 0}, {impl_->width, impl_->height}};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &color;
        VkRenderingAttachmentInfo depthAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depthAttachment.imageView = impl_->depthView;
        depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; // nothing reads it after the pass yet
        depthAttachment.clearValue.depthStencil = {DEPTH_CLEAR, 0};
        rendering.pDepthAttachment = &depthAttachment;
        vkCmdBeginRendering(commands, &rendering);
        if (view.drawTestTriangle) {
            STOK_PROFILE_ZONE("test triangle");
            STOK_ASSERT(impl_->trianglePipeline != VK_NULL_HANDLE, "drawTestTriangle needs RendererConfig::vfs");
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->trianglePipeline);
            const VkViewport viewport{0.0f, 0.0f, static_cast<float>(impl_->width), static_cast<float>(impl_->height), 0.0f, 1.0f};
            const VkRect2D scissor{{0, 0}, {impl_->width, impl_->height}};
            vkCmdSetViewport(commands, 0, 1, &viewport);
            vkCmdSetScissor(commands, 0, 1, &scissor);
            vkCmdDraw(commands, 3, 1, 0, 0);
            ++impl_->drawCalls;
        }
        if (!view.list.draws.empty()) {
            STOK_PROFILE_ZONE("draw meshes");
            STOK_ASSERT(impl_->meshPipeline != VK_NULL_HANDLE, "drawing meshes needs RendererConfig::vfs");
            const VkViewport viewport{0.0f, 0.0f, static_cast<float>(impl_->width), static_cast<float>(impl_->height), 0.0f, 1.0f};
            const VkRect2D scissor{{0, 0}, {impl_->width, impl_->height}};
            VkPipeline bound = VK_NULL_HANDLE;
            for (const MeshDraw &draw : view.list.draws) {
                if (draw.flags & DRAW_SHADOW_ONLY) {
                    continue;
                }
                const VkPipeline wanted = draw.doubleSided ? impl_->meshPipelineDoubleSided : impl_->meshPipeline;
                if (wanted != bound) {
                    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, wanted);
                    vkCmdSetViewport(commands, 0, 1, &viewport);
                    vkCmdSetScissor(commands, 0, 1, &scissor);
                    bound = wanted;
                }
                const MeshEntry *mesh = impl_->meshes.get(draw.mesh);
                STOK_VERIFY(mesh != nullptr, "RenderView::meshes holds a null or destroyed mesh handle");
                VkBuffer indexBuffer = VK_NULL_HANDLE;
                {
                    std::lock_guard lock(gpu.resourceMutex);
                    indexBuffer = gpu.buffers.get(mesh->indices)->buffer;
                }
                const uint32_t drawCount = draw.indexCount != 0 ? draw.indexCount : mesh->indexCount - draw.firstIndex;
                STOK_VERIFY(draw.firstIndex <= mesh->indexCount && drawCount <= mesh->indexCount - draw.firstIndex && drawCount % 3 == 0,
                            "MeshDraw index range {}+{} is outside the mesh '{}' ({} indices) or not whole triangles", draw.firstIndex,
                            drawCount, mesh->name, mesh->indexCount);
                uint32_t textureFlags = 0;
                if (!draw.texture.isNull()) {
                    const TextureEntry *texture = impl_->textures.get(draw.texture);
                    STOK_VERIFY(texture != nullptr, "MeshDraw holds a destroyed texture handle");
                    textureFlags = texture->slot + 1;
                }
                MeshPushConstants constants{};
                multiply(view.list.camera.viewProjection, draw.model, constants.mvp);
                std::copy(draw.baseColor, draw.baseColor + 4, constants.baseColor);
                constants.vertexAddress = mesh->vertexAddress;
                constants.flags = textureFlags | (draw.axisColors ? MESH_FLAG_AXIS_COLORS : 0u) |
                                  (view.debugView == DebugView::Normals ? MESH_FLAG_NORMALS_VIEW : 0u);
                if (draw.alphaCutoff > 0.0f) {
                    const uint32_t cutoff = static_cast<uint32_t>(std::lround(std::clamp(draw.alphaCutoff, 0.0f, 1.0f) * 255.0f));
                    constants.flags |= MESH_FLAG_ALPHA_MASK | (cutoff << MESH_ALPHA_CUTOFF_SHIFT);
                }
                const glm::mat3 normalMatrix = glm::inverseTranspose(glm::mat3(glm::make_mat4(draw.model)));
                std::memcpy(constants.normalMatrix, &normalMatrix[0][0], sizeof(constants.normalMatrix));
                const VkDescriptorSet sets[] = {impl_->textureSet, impl_->samplerSets[static_cast<int>(SamplerKind::Trilinear)]};
                vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->quadLayout, 0, 2, sets, 0, nullptr);
                vkCmdPushConstants(commands, impl_->quadLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
                vkCmdBindIndexBuffer(commands, indexBuffer, 0, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexed(commands, drawCount, 1, draw.firstIndex, draw.vertexOffset, 0);
                ++impl_->drawCalls;
                impl_->trianglesDrawn += drawCount / 3;
            }
        }
        if (!view.quads.empty()) {
            STOK_PROFILE_ZONE("draw quads");
            STOK_ASSERT(impl_->quadPipeline != VK_NULL_HANDLE, "drawing quads needs RendererConfig::vfs");
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->quadPipeline);
            const VkViewport viewport{0.0f, 0.0f, static_cast<float>(impl_->width), static_cast<float>(impl_->height), 0.0f, 1.0f};
            const VkRect2D scissor{{0, 0}, {impl_->width, impl_->height}};
            vkCmdSetViewport(commands, 0, 1, &viewport);
            vkCmdSetScissor(commands, 0, 1, &scissor);
            for (const QuadDraw &draw : view.quads) {
                const TextureEntry *texture = impl_->textures.get(draw.texture);
                STOK_VERIFY(texture != nullptr, "RenderView::quads holds a null or destroyed texture handle");
                STOK_VERIFY(draw.sampler < SamplerKind::Count_, "RenderView::quads holds an invalid sampler kind");
                const VkDescriptorSet sets[] = {impl_->textureSet, impl_->samplerSets[static_cast<int>(draw.sampler)]};
                vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->quadLayout, 0, 2, sets, 0, nullptr);
                QuadPushConstants constants{};
                multiply(view.list.camera.viewProjection, draw.model, constants.mvp);
                constants.uvScale[0] = draw.uvScale[0];
                constants.uvScale[1] = draw.uvScale[1];
                constants.textureIndex = texture->slot;
                vkCmdPushConstants(commands, impl_->quadLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
                vkCmdDraw(commands, 6, 1, 0, 0);
                ++impl_->drawCalls;
                ++impl_->quadsDrawn;
                impl_->trianglesDrawn += 2;
            }
        }
        vkCmdEndRendering(commands);
    }
    device.endPass();

    device.beginPass("blit");
    {
        // The scene target is finished: read it for the optional HDR capture and for the blit into the 8-bit target (clamped to 0..1
        // and sRGB-encoded by the blit). The previous frame's copy/blit out of the 8-bit target must be done before it is written.
        STOK_PROFILE_ZONE("blit to target");
        const VkImageMemoryBarrier2 toBlit[] = {
            imageBarrier(impl_->hdrImage, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT),
            imageBarrier(impl_->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT, 0, VK_PIPELINE_STAGE_2_BLIT_BIT,
                         VK_ACCESS_2_TRANSFER_WRITE_BIT)};
        const VkBufferMemoryBarrier2 hdrBeforeCopy =
            bufferBarrier(impl_->hdrReadbackBuffer, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        pipelineBarrier(commands, toBlit, 2, captureForReadback ? &hdrBeforeCopy : nullptr, captureForReadback ? 1 : 0);

        if (captureForReadback) {
            VkBufferImageCopy hdrRegion{};
            hdrRegion.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            hdrRegion.imageExtent = {impl_->width, impl_->height, 1};
            vkCmdCopyImageToBuffer(commands, impl_->hdrImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, impl_->hdrReadbackBuffer, 1, &hdrRegion);
            const VkBufferMemoryBarrier2 hdrToHost =
                bufferBarrier(impl_->hdrReadbackBuffer, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                              VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
            pipelineBarrier(commands, nullptr, 0, &hdrToHost, 1);
        }

        VkImageBlit2 blitRegion{VK_STRUCTURE_TYPE_IMAGE_BLIT_2};
        blitRegion.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blitRegion.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blitRegion.srcOffsets[1] = {static_cast<int32_t>(impl_->width), static_cast<int32_t>(impl_->height), 1};
        blitRegion.dstOffsets[1] = blitRegion.srcOffsets[1];
        VkBlitImageInfo2 blitInfo{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2};
        blitInfo.srcImage = impl_->hdrImage;
        blitInfo.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        blitInfo.dstImage = impl_->image;
        blitInfo.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        blitInfo.regionCount = 1;
        blitInfo.pRegions = &blitRegion;
        blitInfo.filter = VK_FILTER_NEAREST; // same size
        vkCmdBlitImage2(commands, &blitInfo);
    }
    device.endPass();

    const bool uiDrew = impl_->imgui != nullptr && impl_->drawUi(view, commands);

    if (captureForReadback || presenting) {
        // target: blit (or UI) writes -> transfer reads; buffer: the previous capture's copy -> this copy (write after write)
        const VkImageMemoryBarrier2 toTransfer =
            imageBarrier(impl_->image, uiDrew ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         uiDrew ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_2_BLIT_BIT,
                         uiDrew ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_2_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        const VkBufferMemoryBarrier2 beforeCopy =
            bufferBarrier(impl_->readbackBuffer, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        pipelineBarrier(commands, &toTransfer, 1, captureForReadback ? &beforeCopy : nullptr, captureForReadback ? 1 : 0);
    }

    if (captureForReadback) {
        STOK_PROFILE_ZONE("copy to readback");
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {impl_->width, impl_->height, 1};
        vkCmdCopyImageToBuffer(commands, impl_->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, impl_->readbackBuffer, 1, &region);

        const VkBufferMemoryBarrier2 toHost =
            bufferBarrier(impl_->readbackBuffer, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        pipelineBarrier(commands, nullptr, 0, &toHost, 1);
        impl_->captureRecorded = true;
    }

    if (presenting) {
        STOK_PROFILE_ZONE("blit to swapchain");
        device.beginPass("present");
        GpuSwapchain &swapchain = *gpu.swapchain;
        const VkImage destination = swapchain.images[swapchain.imageIndex];
        // The submit waits for the acquired image at ALL_COMMANDS, so this barrier's source stage covers that wait.
        const VkImageMemoryBarrier2 toBlit =
            imageBarrier(destination, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        pipelineBarrier(commands, &toBlit, 1, nullptr, 0);

        VkImageBlit2 region{VK_STRUCTURE_TYPE_IMAGE_BLIT_2};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.srcOffsets[1] = {static_cast<int32_t>(impl_->width), static_cast<int32_t>(impl_->height), 1};
        region.dstOffsets[1] = {static_cast<int32_t>(swapchain.extent.width), static_cast<int32_t>(swapchain.extent.height), 1};
        VkBlitImageInfo2 blit{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2};
        blit.srcImage = impl_->image;
        blit.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        blit.dstImage = destination;
        blit.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        blit.regionCount = 1;
        blit.pRegions = &region;
        blit.filter = VK_FILTER_NEAREST; // same size: a copy that converts RGBA to the swapchain's BGRA
        vkCmdBlitImage2(commands, &blit);

        const VkImageMemoryBarrier2 toPresent =
            imageBarrier(destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                         VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_NONE, 0);
        pipelineBarrier(commands, &toPresent, 1, nullptr, 0);
        device.endPass();
    }

    device.endFrame();
    ++impl_->frames;
}

MeshHandle Renderer::createMesh(const MeshData &data, const std::string &name, std::string *error) {
    STOK_PROFILE_ZONE("Renderer createMesh");
    if (impl_->meshPipeline == VK_NULL_HANDLE) {
        fail(error, std::format("cannot create mesh '{}': the renderer has no mesh pipeline (RendererConfig::vfs is not set)", name));
        return {};
    }
    if (data.vertices.empty() || data.indices.empty() || data.indices.size() % 3 != 0) {
        fail(error, std::format("cannot create mesh '{}': it needs vertices and a multiple of 3 indices (got {} and {})", name,
                                data.vertices.size(), data.indices.size()));
        return {};
    }
    for (const uint32_t index : data.indices) {
        if (index >= data.vertices.size()) {
            fail(error, std::format("cannot create mesh '{}': index {} is past the last of {} vertices", name, index, data.vertices.size()));
            return {};
        }
    }

    GpuDevice &device = *impl_->device;
    const uint64_t vertexBytes = data.vertices.size() * sizeof(MeshVertex);
    const uint64_t indexBytes = data.indices.size() * sizeof(uint32_t);
    GpuBufferDesc vertexDesc;
    vertexDesc.size = vertexBytes;
    vertexDesc.usage = GpuBufferUsage::DeviceAddress | GpuBufferUsage::TransferDst;
    vertexDesc.tag = GpuMemoryTag::Geometry;
    vertexDesc.name = "mesh." + name + ".vertices";
    GpuBufferDesc indexDesc;
    indexDesc.size = indexBytes;
    indexDesc.usage = GpuBufferUsage::Index | GpuBufferUsage::TransferDst;
    indexDesc.tag = GpuMemoryTag::Geometry;
    indexDesc.name = "mesh." + name + ".indices";

    MeshEntry entry;
    entry.name = name;
    entry.indexCount = static_cast<uint32_t>(data.indices.size());
    std::string message;
    entry.vertices = device.createBuffer(vertexDesc, &message);
    if (!entry.vertices.isNull()) {
        entry.indices = device.createBuffer(indexDesc, &message);
    }
    if (entry.indices.isNull() || !device.uploadToBuffer(entry.vertices, 0, data.vertices.data(), vertexBytes, &message) ||
        !device.uploadToBuffer(entry.indices, 0, data.indices.data(), indexBytes, &message)) {
        device.destroyBuffer(entry.vertices); // nothing has been drawn with them
        device.destroyBuffer(entry.indices);
        fail(error, std::format("cannot create mesh '{}': {}", name, message));
        return {};
    }
    entry.vertexAddress = device.bufferAddress(entry.vertices);
    STOK_LOG_INFO(Render, "mesh '{}': {} vertices, {} triangles, {} bytes", name, data.vertices.size(), data.indices.size() / 3,
                  vertexBytes + indexBytes);
    return impl_->meshes.create(std::move(entry));
}

bool Renderer::destroyMesh(MeshHandle mesh) {
    STOK_PROFILE_ZONE("Renderer destroyMesh");
    const MeshEntry *entry = impl_->meshes.get(mesh);
    if (entry == nullptr) {
        return false;
    }
    impl_->device->retireBuffer(entry->vertices); // frames in flight may still draw it
    impl_->device->retireBuffer(entry->indices);
    return impl_->meshes.destroy(mesh);
}

int64_t Renderer::meshCount() const { return static_cast<int64_t>(impl_->meshes.size()); }

uint32_t Renderer::Impl::takeSlot() {
    for (size_t i = 0; i < retiredSlots.size();) { // the frames that could read a retired slot are done
        if (frames >= retiredSlots[i].second + 2) {
            freeSlots.push_back(retiredSlots[i].first);
            retiredSlots.erase(retiredSlots.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
    if (!freeSlots.empty()) {
        const uint32_t slot = freeSlots.back();
        freeSlots.pop_back();
        return slot;
    }
    return nextSlot < MAX_TEXTURES ? nextSlot++ : UINT32_MAX; // UINT32_MAX: the table is full of live and not yet reusable slots
}

void Renderer::Impl::destroyTextureObjects(TextureEntry &texture) {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    if (texture.view != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, texture.view, nullptr);
    }
    device->destroyImage(texture.image);
}

TextureHandle Renderer::createTexture(const TextureData &data, const std::string &name, std::string *error) {
    STOK_PROFILE_ZONE("Renderer createTexture");
    if (impl_->quadPipeline == VK_NULL_HANDLE) {
        fail(error, std::format("cannot create texture '{}': the renderer has no texture pipeline (RendererConfig::vfs is not set)", name));
        return {};
    }
    if (data.width == 0 || data.height == 0) {
        fail(error, std::format("cannot create texture '{}': the size is {}x{}", name, data.width, data.height));
        return {};
    }
    const bool compressed = gpuFormatIsCompressed(data.format);
    if (data.format != GpuFormat::Rgba8Srgb && data.format != GpuFormat::Rgba8Unorm && !compressed) {
        fail(error, std::format("cannot create texture '{}': format {} is not supported (use rgba8_srgb, rgba8_unorm or a BC format)", name,
                                gpuFormatName(data.format)));
        return {};
    }
    if (compressed && data.mipLevels == 0) {
        fail(error, std::format("cannot create texture '{}': {} data needs a precomputed mip chain (TextureData::mipLevels >= 1)", name,
                                gpuFormatName(data.format)));
        return {};
    }
    if (compressed && (data.width % 4 != 0 || data.height % 4 != 0)) {
        fail(error, std::format("cannot create texture '{}': {} needs a width and height that are multiples of 4 (got {}x{})", name,
                                gpuFormatName(data.format), data.width, data.height));
        return {};
    }
    if (data.mipLevels > GpuDevice::mipLevelCount(data.width, data.height)) {
        fail(error, std::format("cannot create texture '{}': {} mip levels do not fit {}x{} (at most {})", name, data.mipLevels, data.width,
                                data.height, GpuDevice::mipLevelCount(data.width, data.height)));
        return {};
    }
    const uint32_t levels = data.mipLevels != 0 ? data.mipLevels : (data.generateMips ? GpuDevice::mipLevelCount(data.width, data.height) : 1);
    const uint64_t expected = data.mipLevels != 0 ? gpuImageChainBytes(data.format, data.width, data.height, data.mipLevels)
                                                  : static_cast<uint64_t>(data.width) * data.height * 4;
    if (data.pixels.size() != expected) {
        fail(error, std::format("cannot create texture '{}': {}x{} {} with {} mip level(s) needs {} bytes of pixels, got {}", name, data.width,
                                data.height, gpuFormatName(data.format), levels, expected, data.pixels.size()));
        return {};
    }
    if (impl_->textures.size() >= MAX_TEXTURES) {
        fail(error, std::format("cannot create texture '{}': the limit of {} textures is reached", name, MAX_TEXTURES));
        return {};
    }

    GpuDevice &device = *impl_->device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    GpuImageDesc imageDesc;
    imageDesc.width = data.width;
    imageDesc.height = data.height;
    imageDesc.mipLevels = levels;
    imageDesc.format = data.format;
    imageDesc.usage = GpuImageUsage::Sampled | GpuImageUsage::TransferDst | GpuImageUsage::TransferSrc;
    imageDesc.tag = GpuMemoryTag::Texture;
    imageDesc.name = "texture." + name;
    std::string message;
    TextureEntry entry;
    entry.name = name;
    entry.width = data.width;
    entry.height = data.height;
    entry.mipLevels = imageDesc.mipLevels;
    entry.image = device.createImage(imageDesc, &message);
    const bool uploaded = !entry.image.isNull() && (data.mipLevels != 0
                                                         ? device.uploadMipChain(entry.image, data.pixels.data(), data.pixels.size(), &message)
                                                         : device.uploadToImage(entry.image, data.pixels.data(), data.pixels.size(), data.generateMips, &message));
    if (!uploaded) {
        device.destroyImage(entry.image);
        fail(error, std::format("cannot create texture '{}': {}", name, message));
        return {};
    }

    VkImage image = VK_NULL_HANDLE;
    {
        std::lock_guard lock(gpu.resourceMutex);
        image = gpu.images.get(entry.image)->image;
    }
    VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    viewInfo.image = image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = gpuFormatToVk(data.format);
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, imageDesc.mipLevels, 0, 1};
    if (vkCreateImageView(gpu.device.device, &viewInfo, nullptr, &entry.view) != VK_SUCCESS) {
        impl_->destroyTextureObjects(entry); // nothing has been drawn with it
        fail(error, std::format("cannot create texture '{}': no image view", name));
        return {};
    }
    entry.slot = impl_->takeSlot();
    if (entry.slot == UINT32_MAX) {
        impl_->destroyTextureObjects(entry); // nothing has been drawn with it
        fail(error, std::format("cannot create texture '{}': every slot of the texture table is used or waits for the GPU (retry after a frame)", name));
        return {};
    }
    gpu.setObjectName(VK_OBJECT_TYPE_IMAGE_VIEW, reinterpret_cast<uint64_t>(entry.view), "texture." + name + ".view");
    VkDescriptorImageInfo imageInfo{};
    imageInfo.imageView = entry.view;
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = impl_->textureSet;
    write.dstArrayElement = entry.slot;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &imageInfo;
    vkUpdateDescriptorSets(gpu.device.device, 1, &write, 0, nullptr);

    STOK_LOG_INFO(Render, "texture '{}': {}x{} {}, {} mip level(s)", name, data.width, data.height, gpuFormatName(data.format),
                  imageDesc.mipLevels);
    return impl_->textures.create(std::move(entry));
}

bool Renderer::destroyTexture(TextureHandle texture) {
    STOK_PROFILE_ZONE("Renderer destroyTexture");
    const TextureEntry *entry = impl_->textures.get(texture);
    if (entry == nullptr) {
        return false;
    }
    GpuDevice::Impl &gpu = gpuInternal(*impl_->device);
    VkDevice vkDevice = gpu.device.device;
    const VkImageView view = entry->view;
    impl_->retiredSlots.emplace_back(entry->slot, impl_->frames);
    gpu.defer([vkDevice, view]() { vkDestroyImageView(vkDevice, view, nullptr); }); // frames in flight may still read it
    impl_->device->retireImage(entry->image);
    return impl_->textures.destroy(texture);
}

int64_t Renderer::textureCount() const { return static_cast<int64_t>(impl_->textures.size()); }

bool Renderer::readLastCapture(ImageRgba8 *out, std::string *error) {
    STOK_PROFILE_ZONE("Renderer readLastCapture");
    STOK_ASSERT(out != nullptr, "readLastCapture needs an output image");
    if (!impl_->captureRecorded) {
        return fail(error, "no frame was rendered with captureForReadback, there is nothing to read back");
    }
    GpuDevice &device = *impl_->device;
    device.waitIdle();
    const void *mapped = device.mappedData(impl_->readback);
    STOK_ASSERT(mapped != nullptr, "the readback buffer must be mapped");
    {
        GpuDevice::Impl &gpu = gpuInternal(device);
        std::lock_guard lock(gpu.resourceMutex);
        vmaInvalidateAllocation(gpu.allocator, gpu.buffers.get(impl_->readback)->allocation, 0, VK_WHOLE_SIZE);
    }
    out->width = impl_->width;
    out->height = impl_->height;
    out->pixels.resize(static_cast<size_t>(impl_->width) * impl_->height * 4);
    std::memcpy(out->pixels.data(), mapped, out->pixels.size());
    ++impl_->captures;
    return true;
}

bool Renderer::readLastHdrCapture(std::vector<float> *rgba, std::string *error) {
    STOK_PROFILE_ZONE("Renderer readLastHdrCapture");
    STOK_ASSERT(rgba != nullptr, "readLastHdrCapture needs an output vector");
    if (!impl_->captureRecorded) {
        return fail(error, "no frame was rendered with captureForReadback, there is nothing to read back");
    }
    GpuDevice &device = *impl_->device;
    device.waitIdle();
    const void *mapped = device.mappedData(impl_->hdrReadback);
    STOK_ASSERT(mapped != nullptr, "the HDR readback buffer must be mapped");
    {
        GpuDevice::Impl &gpu = gpuInternal(device);
        std::lock_guard lock(gpu.resourceMutex);
        vmaInvalidateAllocation(gpu.allocator, gpu.buffers.get(impl_->hdrReadback)->allocation, 0, VK_WHOLE_SIZE);
    }
    const size_t count = static_cast<size_t>(impl_->width) * impl_->height * 4;
    rgba->resize(count);
    const uint16_t *halves = static_cast<const uint16_t *>(mapped);
    for (size_t i = 0; i < count; ++i) {
        (*rgba)[i] = halfToFloat(halves[i]);
    }
    return true;
}

uint32_t Renderer::width() const { return impl_->width; }
uint32_t Renderer::height() const { return impl_->height; }
int64_t Renderer::framesRendered() const { return impl_->frames; }
int64_t Renderer::capturesTaken() const { return impl_->captures; }

void Renderer::reportStats(FrameStats &stats) const {
    stats.setCounter("render.frames", impl_->frames);
    stats.setCounter("render.width", impl_->width);
    stats.setCounter("render.height", impl_->height);
    stats.setCounter("render.captures", impl_->captures);
    stats.setCounter("render.resizes", impl_->resizes);
    stats.setCounter("render.drawCalls", impl_->drawCalls);
    stats.setCounter("render.meshes", static_cast<int64_t>(impl_->meshes.size()));
    stats.setCounter("render.triangles", impl_->trianglesDrawn);
    stats.setCounter("render.textures", static_cast<int64_t>(impl_->textures.size()));
    stats.setCounter("render.quads", impl_->quadsDrawn);
    stats.setCounter("render.lights", impl_->lightsSubmitted);
    stats.setCounter("render.targetBytes", static_cast<int64_t>(impl_->device->imageBytes(impl_->target)));
    stats.setCounter("render.depthBytes", static_cast<int64_t>(impl_->device->imageBytes(impl_->depth)));
    stats.setCounter("render.hdrBytes", static_cast<int64_t>(impl_->device->imageBytes(impl_->hdr)));
    stats.setCounter("render.ui", impl_->imgui != nullptr ? 1 : 0);
    stats.setCounter("render.uiDraws", impl_->uiDraws);
    stats.setCounter("render.uiVertices", impl_->uiVertices);
}

bool parseDebugView(const std::string &text, DebugView *out, std::string *error) {
    if (text == "none" || text == "normals") {
        *out = text == "none" ? DebugView::None : DebugView::Normals;
        return true;
    }
    if (error != nullptr) {
        *error = "unknown debug view '" + text + "' (none or normals)";
    }
    return false;
}

bool parseVec3(const std::string &text, float out[3], std::string *error) {
    std::istringstream stream(text);
    float values[3];
    std::string token;
    int count = 0;
    while (stream >> token) {
        char *end = nullptr;
        const float value = std::strtof(token.c_str(), &end);
        if (count == 3 || end == token.c_str() || *end != '\0' || !std::isfinite(value)) {
            if (error != nullptr) {
                *error = count == 3 ? "has more than 3 numbers" : "'" + token + "' is not a finite number";
            }
            return false;
        }
        values[count++] = value;
    }
    if (count != 3) {
        if (error != nullptr) {
            *error = "needs 3 numbers: x y z";
        }
        return false;
    }
    std::copy(values, values + 3, out);
    return true;
}

bool parseClearColor(const std::string &text, float out[4], std::string *error) {
    std::istringstream stream(text);
    float values[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    int count = 0;
    std::string token;
    while (stream >> token) {
        if (count == 4) {
            if (error != nullptr) {
                *error = "has more than 4 numbers";
            }
            return false;
        }
        char *end = nullptr;
        const float value = std::strtof(token.c_str(), &end);
        if (end == token.c_str() || *end != '\0' || !(value >= 0.0f && value <= 1.0f)) {
            if (error != nullptr) {
                *error = "'" + token + "' is not a number between 0 and 1";
            }
            return false;
        }
        values[count++] = value;
    }
    if (count < 3) {
        if (error != nullptr) {
            *error = "needs 3 or 4 numbers: r g b [a]";
        }
        return false;
    }
    std::copy(values, values + 4, out);
    return true;
}

void registerRenderCVars(CVarRegistry &registry) {
    if (registry.exists("render.width")) {
        return;
    }
    auto size = [&](const char *name, int64_t defaultValue, const char *description) {
        registry.add<int64_t>(name, defaultValue, description, CVAR_NONE, [](const CVarValue &value) -> std::string {
            const int64_t v = std::get<int64_t>(value);
            return (v >= 1 && v <= 16384) ? std::string() : "must be between 1 and 16384, got " + std::to_string(v);
        });
    };
    size("render.width", 1280, "Width of the offscreen render target in pixels (read when the renderer is created)");
    size("render.height", 720, "Height of the offscreen render target in pixels (read when the renderer is created)");
    registry.add<bool>("render.test_triangle", false, "Draw the hard-coded test triangle (Task 2.6; read when the player starts)");
    registry.add<int64_t>("render.max_anisotropy", 16, "Upper limit of the anisotropic sampler (1 = off; read when the renderer is created)",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 1 && v <= 16) ? std::string() : "must be between 1 and 16, got " + std::to_string(v);
                          });
    registry.add<bool>("render.ui", false, "Draw the Dear ImGui overlay on top of every frame (Task 2.12b; read when the player starts)");
    registry.add<bool>("render.ui_test_window", false, "Show the fixed ImGui test window in the overlay (Task 2.12b; needs render.ui)");
    registry.add<bool>("render.test_cube", false, "Draw the test cube (Task 2.7; read when the player starts)");
    registry.add<std::string>("render.test_scene", "", "Draw a named test scene instead: overlap_a, overlap_b or convention (Task 2.8; read when the player starts)",
                              CVAR_NONE, [](const CVarValue &value) -> std::string {
                                  const std::string &name = std::get<std::string>(value);
                                  const auto &names = testSceneNames();
                                  return (name.empty() || std::find(names.begin(), names.end(), name) != names.end())
                                             ? std::string()
                                             : "unknown test scene '" + name + "'";
                              });
    auto vec3 = [&](const char *name, const char *defaultValue, const char *description) {
        registry.add<std::string>(name, defaultValue, description, CVAR_NONE, [](const CVarValue &value) -> std::string {
            float ignored[3];
            std::string reason;
            return parseVec3(std::get<std::string>(value), ignored, &reason) ? std::string() : reason;
        });
    };
    vec3("render.camera_position", "0 1 4", "Camera position \"x y z\" in metres for the debug model view (Task 3.3b; read when the player starts)");
    vec3("render.camera_target", "0 0 0", "Point the camera looks at \"x y z\" for the debug model view (Task 3.3b; read when the player starts)");
    registry.add<std::string>("render.debug_view", "none", "What meshes show: none (base colour) or normals (Task 3.3b; read when the player starts)",
                              CVAR_NONE, [](const CVarValue &value) -> std::string {
                                  DebugView ignored;
                                  std::string reason;
                                  return parseDebugView(std::get<std::string>(value), &ignored, &reason) ? std::string() : reason;
                              });
    registry.add<bool>("render.model_materials", true,
                       "Draw the debug model with its cooked materials (colour, texture, alpha mask, double-sided) instead of the debug palette (Task 3.5)");
    registry.add<std::string>("render.debug_model", "", "GUID of a cooked model to load synchronously and draw (Task 3.3b; read when the player starts)",
                              CVAR_NONE, [](const CVarValue &value) -> std::string {
                                  const std::string &text = std::get<std::string>(value);
                                  return (text.empty() || text.size() == 32) ? std::string() : "a GUID is 32 hex digits";
                              });
    registry.add<std::string>("render.debug_texture", "", "GUID of a cooked texture to load and draw over the whole target (Task 3.7; read when the player starts)",
                              CVAR_NONE, [](const CVarValue &value) -> std::string {
                                  const std::string &text = std::get<std::string>(value);
                                  return (text.empty() || text.size() == 32) ? std::string() : "a GUID is 32 hex digits";
                              });
    registry.add<std::string>(
        "render.clear_color", "0.02 0.02 0.04 1", "Colour the target is cleared to: linear \"r g b\" or \"r g b a\", each 0..1 (read when the player creates the renderer)",
        CVAR_NONE, [](const CVarValue &value) -> std::string {
            float ignored[4];
            std::string reason;
            return parseClearColor(std::get<std::string>(value), ignored, &reason) ? std::string() : reason;
        });
}

} // namespace stok
