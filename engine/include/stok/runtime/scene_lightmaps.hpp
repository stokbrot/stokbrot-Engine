#pragma once

#include "stok/asset/asset_manager.hpp"
#include "stok/core/export.hpp"
#include "stok/core/vfs.hpp"
#include "stok/render/renderer.hpp"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

// Task 11.9c (decision 105): the lightmap atlases of a scene at runtime. Reads `<scene>.lightmaps.json` (written by the baker, Task 11.9b), asks the
// asset manager for each atlas (cooked BC6H textures, so they stream and hot reload like any texture) and hands the renderer the atlas textures in
// the order of MeshRenderer::lightmap (RenderView::lightmapTextures).

namespace stok {

class STOK_API SceneLightmaps {
  public:
    explicit SceneLightmaps(AssetManager &assets);

    // The sidecar next to a scene file: <scene>.lightmaps.json.
    static std::filesystem::path sidecarPath(const std::filesystem::path &scenePath);

    // Reads the sidecar and starts loading the atlases. False (and a log line) when the file is malformed; a missing file is the caller's check.
    bool load(const std::filesystem::path &sidecar, std::string *error);
    // The same through the virtual file system (Task 12.1b), so the sidecar can live inside a .stokpak.
    bool load(const Vfs &vfs, std::string_view sidecar, std::string *error);

    // Per frame, after AssetManager::update(): the atlas textures by index; an atlas that is not Ready (yet, or failed) is a null handle, so its
    // draws fall back to the environment light until it arrives. Valid until the next call.
    std::span<const TextureHandle> textures();

    size_t atlasCount() const { return atlases_.size(); }

  private:
    bool loadText(const std::string &text, const std::string &source, std::string *error);
    AssetManager &assets_;
    std::vector<TextureRef> atlases_;
    std::vector<TextureHandle> handles_;
};

} // namespace stok
