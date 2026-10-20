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

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <format>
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

struct Renderer::Impl {
    GpuDevice *device = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    GpuImageHandle target;
    GpuBufferHandle readback;
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkBuffer readbackBuffer = VK_NULL_HANDLE;
    int64_t frames = 0;
    int64_t captures = 0;
    int64_t resizes = 0;
    bool captureRecorded = false; // some frame copied the target to the readback buffer
    int64_t drawCalls = 0;
    Vfs *vfs = nullptr;
    VkPipelineLayout emptyLayout = VK_NULL_HANDLE; // no descriptors or push constants yet
    VkPipeline trianglePipeline = VK_NULL_HANDLE;
    VkPipelineLayout meshLayout = VK_NULL_HANDLE; // push constants: MeshPushConstants
    VkPipeline meshPipeline = VK_NULL_HANDLE;
    size_t loadedCacheBytes = 0;
    HandlePool<MeshEntry, MeshTag> meshes{MemoryTag::Render};
    int64_t trianglesDrawn = 0;

    bool createTarget(uint32_t newWidth, uint32_t newHeight, std::string *error);
    void retireTarget(); // the GPU may still use it: freed once the frames in flight are done
    bool createPipelines(std::string *error);
    void savePipelineCache();
    void destroyPipelines();
};

namespace {

// What shaders/mesh.slang reads from the push constants: 72 bytes, inside the 128 every Vulkan 1.3 device guarantees.
struct MeshPushConstants {
    float mvp[16];
    uint64_t vertexAddress;
};
static_assert(sizeof(MeshPushConstants) == 72);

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

constexpr GpuFormat TARGET_FORMAT = GpuFormat::Rgba8Srgb;
constexpr const char *PIPELINE_CACHE_PATH = "cache://pipeline_cache.bin";

VkImageMemoryBarrier2 imageBarrier(VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
                                   VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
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
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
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
    GpuDevice::Impl &gpu = gpuInternal(*impl_->device);
    impl_->device->waitIdle(); // frames in flight may still draw into the target
    impl_->meshes.forEach([&](MeshHandle, MeshEntry &mesh) {
        impl_->device->destroyBuffer(mesh.vertices);
        impl_->device->destroyBuffer(mesh.indices);
    });
    impl_->meshes.clear();
    impl_->savePipelineCache();
    impl_->destroyPipelines();
    if (impl_->view != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, impl_->view, nullptr);
    }
    impl_->device->destroyImage(impl_->target);
    impl_->device->destroyBuffer(impl_->readback);
}

bool Renderer::Impl::createTarget(uint32_t newWidth, uint32_t newHeight, std::string *error) {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    GpuImageDesc imageDesc;
    imageDesc.width = newWidth;
    imageDesc.height = newHeight;
    imageDesc.format = TARGET_FORMAT;
    imageDesc.usage = GpuImageUsage::ColorTarget | GpuImageUsage::TransferSrc;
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

    VkImage newImage = VK_NULL_HANDLE;
    VkBuffer newBuffer = VK_NULL_HANDLE;
    {
        std::lock_guard lock(gpu.resourceMutex);
        newImage = gpu.images.get(newTarget)->image;
        newBuffer = gpu.buffers.get(newReadback)->buffer;
    }
    VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    viewInfo.image = newImage;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = VK_FORMAT_R8G8B8A8_SRGB;
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView newView = VK_NULL_HANDLE;
    if (const VkResult result = vkCreateImageView(gpu.device.device, &viewInfo, nullptr, &newView); result != VK_SUCCESS) {
        device->destroyImage(newTarget);
        device->destroyBuffer(newReadback);
        fail(error, std::format("cannot create the render target view (VkResult {})", static_cast<int>(result)));
        return false;
    }
    gpu.setObjectName(VK_OBJECT_TYPE_IMAGE_VIEW, reinterpret_cast<uint64_t>(newView), "renderer.target.view");

    target = newTarget;
    readback = newReadback;
    image = newImage;
    readbackBuffer = newBuffer;
    view = newView;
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
    desc.colorFormats = {VK_FORMAT_R8G8B8A8_SRGB}; // TARGET_FORMAT
    desc.cullMode = VK_CULL_MODE_NONE;
    trianglePipeline = gpu.createGraphicsPipeline(desc, message);
    vkDestroyShaderModule(gpu.device.device, module, nullptr); // a pipeline keeps its own copy
    if (trianglePipeline == VK_NULL_HANDLE) {
        return fail(error, message);
    }

    // The mesh pipeline: vertex pulling, so no vertex input; the matrix and the vertex buffer address are push constants.
    const VkPushConstantRange pushRange{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(MeshPushConstants)};
    VkPipelineLayoutCreateInfo meshLayoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    meshLayoutInfo.pushConstantRangeCount = 1;
    meshLayoutInfo.pPushConstantRanges = &pushRange;
    if (const VkResult result = vkCreatePipelineLayout(gpu.device.device, &meshLayoutInfo, nullptr, &meshLayout); result != VK_SUCCESS) {
        return fail(error, std::format("cannot create the mesh pipeline layout (VkResult {})", static_cast<int>(result)));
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
    meshDesc.layout = meshLayout;
    meshDesc.vertex = module;
    meshDesc.fragment = module;
    meshDesc.colorFormats = {VK_FORMAT_R8G8B8A8_SRGB};
    meshDesc.cullMode = VK_CULL_MODE_BACK_BIT;
    // The view-projection flips y for Vulkan's clip space, so a triangle that is counter-clockwise seen from outside (Y up) is
    // counter-clockwise on screen too, which is what frontFace is measured in.
    meshDesc.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    meshPipeline = gpu.createGraphicsPipeline(meshDesc, message);
    vkDestroyShaderModule(gpu.device.device, module, nullptr);
    if (meshPipeline == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    return true;
}

void Renderer::Impl::destroyPipelines() {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    if (trianglePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, trianglePipeline, nullptr);
        trianglePipeline = VK_NULL_HANDLE;
    }
    if (meshPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, meshPipeline, nullptr);
        meshPipeline = VK_NULL_HANDLE;
    }
    if (meshLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(gpu.device.device, meshLayout, nullptr);
        meshLayout = VK_NULL_HANDLE;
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
    const VkImageView oldView = view;
    VkDevice vkDevice = gpu.device.device;
    gpu.defer([vkDevice, oldView] { vkDestroyImageView(vkDevice, oldView, nullptr); });
    device->retireImage(target);
    device->retireBuffer(readback);
    view = VK_NULL_HANDLE;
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
    if (!impl->createTarget(config.width, config.height, error)) {
        return nullptr;
    }
    if (impl->vfs != nullptr && !impl->createPipelines(error)) {
        impl->destroyPipelines();
        impl->device->destroyImage(impl->target);
        impl->device->destroyBuffer(impl->readback);
        if (impl->view != VK_NULL_HANDLE) {
            vkDestroyImageView(gpu.device.device, impl->view, nullptr);
        }
        return nullptr;
    }

    STOK_LOG_INFO(Render, "offscreen target {}x{} {}", config.width, config.height, gpuFormatName(TARGET_FORMAT));
    return std::unique_ptr<Renderer>(new Renderer(std::move(impl)));
}

void Renderer::renderFrame(const RenderView &view, bool captureForReadback) {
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

    // The previous frame (the other slot) may still be copying out of the target: wait for it before drawing again.
    // The contents are cleared anyway, so the old layout and data are discarded.
    {
        const VkImageMemoryBarrier2 toTarget =
            imageBarrier(impl_->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT, 0,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        pipelineBarrier(commands, &toTarget, 1, nullptr, 0);
    }

    {
        STOK_PROFILE_ZONE("clear pass");
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = impl_->view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        std::memcpy(color.clearValue.color.float32, view.clearColor, sizeof(color.clearValue.color.float32));
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = {{0, 0}, {impl_->width, impl_->height}};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &color;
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
        if (!view.meshes.empty()) {
            STOK_PROFILE_ZONE("draw meshes");
            STOK_ASSERT(impl_->meshPipeline != VK_NULL_HANDLE, "drawing meshes needs RendererConfig::vfs");
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->meshPipeline);
            const VkViewport viewport{0.0f, 0.0f, static_cast<float>(impl_->width), static_cast<float>(impl_->height), 0.0f, 1.0f};
            const VkRect2D scissor{{0, 0}, {impl_->width, impl_->height}};
            vkCmdSetViewport(commands, 0, 1, &viewport);
            vkCmdSetScissor(commands, 0, 1, &scissor);
            for (const MeshDraw &draw : view.meshes) {
                const MeshEntry *mesh = impl_->meshes.get(draw.mesh);
                STOK_VERIFY(mesh != nullptr, "RenderView::meshes holds a null or destroyed mesh handle");
                VkBuffer indexBuffer = VK_NULL_HANDLE;
                {
                    std::lock_guard lock(gpu.resourceMutex);
                    indexBuffer = gpu.buffers.get(mesh->indices)->buffer;
                }
                MeshPushConstants constants;
                multiply(view.viewProjection, draw.model, constants.mvp);
                constants.vertexAddress = mesh->vertexAddress;
                vkCmdPushConstants(commands, impl_->meshLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(constants), &constants);
                vkCmdBindIndexBuffer(commands, indexBuffer, 0, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexed(commands, mesh->indexCount, 1, 0, 0, 0);
                ++impl_->drawCalls;
                impl_->trianglesDrawn += mesh->indexCount / 3;
            }
        }
        vkCmdEndRendering(commands);
    }

    if (captureForReadback || presenting) {
        // target: attachment writes -> transfer reads; buffer: the previous capture's copy -> this copy (write after write)
        const VkImageMemoryBarrier2 toTransfer =
            imageBarrier(impl_->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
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
    stats.setCounter("render.targetBytes", static_cast<int64_t>(impl_->device->imageBytes(impl_->target)));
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
    registry.add<bool>("render.test_cube", false, "Draw the test cube (Task 2.7; read when the player starts)");
    registry.add<std::string>(
        "render.clear_color", "0.02 0.02 0.04 1", "Colour the target is cleared to: linear \"r g b\" or \"r g b a\", each 0..1 (read when the player creates the renderer)",
        CVAR_NONE, [](const CVarValue &value) -> std::string {
            float ignored[4];
            std::string reason;
            return parseClearColor(std::get<std::string>(value), ignored, &reason) ? std::string() : reason;
        });
}

} // namespace stok
