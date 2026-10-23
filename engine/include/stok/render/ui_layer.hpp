#pragma once

#include "stok/render/renderer.hpp"

#include <cstdint>
#include <vector>

// The game UI layer (Task 9.5, decision 071): a flat triangle list in target pixels that the renderer draws in the graph pass `ui_rml`, after
// the tonemapper and before the Dear ImGui overlay. The renderer knows nothing about the library that produced it (RmlUi lives in `runtime`).
// Needs RendererConfig::uiLayer. Colours are straight (not premultiplied) 8-bit sRGB values, R in the low byte, written to the target as they
// are, like ImGui's; textures are sampled as they are (create them Rgba8Unorm). A batch with a null texture is drawn white.
namespace stok {

struct UiLayerVertex {
    float x = 0.0f; // target pixels, origin top left
    float y = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
    uint32_t rgba = 0xFFFFFFFFu;
};
static_assert(sizeof(UiLayerVertex) == 20);

struct UiLayerBatch {
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    TextureHandle texture;
    bool scissor = false;
    int32_t scissorX = 0; // target pixels
    int32_t scissorY = 0;
    int32_t scissorWidth = 0;
    int32_t scissorHeight = 0;
};

struct UiLayer {
    std::vector<UiLayerVertex> vertices;
    std::vector<uint32_t> indices; // into `vertices`, three per triangle
    std::vector<UiLayerBatch> batches;
    void clear() {
        vertices.clear();
        indices.clear();
        batches.clear();
    }
    bool empty() const { return batches.empty(); }
};

} // namespace stok
