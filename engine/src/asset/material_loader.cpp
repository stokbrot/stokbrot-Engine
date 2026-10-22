#include "stok/asset/material_loader.hpp"

#include "stok/asset/asset_database.hpp"
#include "stok/asset/cooked_asset.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <format>

namespace stok {

static_assert(MATERIAL_TEXTURE_COUNT == MATERIAL_TEXTURE_SLOTS && static_cast<uint32_t>(MaterialTexture::BaseColor) == static_cast<uint32_t>(MaterialTextureSlot::BaseColor) &&
                  static_cast<uint32_t>(MaterialTexture::Normal) == static_cast<uint32_t>(MaterialTextureSlot::Normal) &&
                  static_cast<uint32_t>(MaterialTexture::MetallicRoughness) == static_cast<uint32_t>(MaterialTextureSlot::MetallicRoughness) &&
                  static_cast<uint32_t>(MaterialTexture::Occlusion) == static_cast<uint32_t>(MaterialTextureSlot::Occlusion) &&
                  static_cast<uint32_t>(MaterialTexture::Emissive) == static_cast<uint32_t>(MaterialTextureSlot::Emissive),
              "the renderer's material texture slots are the asset's");

bool loadCookedMaterial(Vfs &vfs, Guid guid, MaterialData *out, std::string *error) {
    STOK_PROFILE_ZONE("asset loadCookedMaterial");
    auto fail = [&](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    const std::string path = cookedPath(guid);
    std::string message;
    const std::optional<std::vector<uint8_t>> bytes = vfs.readFile(path, &message);
    if (!bytes) {
        return fail(std::format("cannot read material {}: {} (run stok_cooker cook)", guid.toString(), message));
    }
    const std::optional<CookedAsset> cooked = readCooked(*bytes, &message);
    if (!cooked) {
        return fail(std::format("material {}: {}", guid.toString(), message));
    }
    if (cooked->header.type != AssetType::Material || !(cooked->header.guid == guid)) {
        return fail(std::format("{} does not hold the material {}", path, guid.toString()));
    }
    std::optional<MaterialData> material = readMaterialPayload(cooked->payload, &message);
    if (!material) {
        return fail(std::format("material {}: {}", guid.toString(), message));
    }
    *out = std::move(*material);
    return true;
}

MaterialDesc makeMaterialDesc(const MaterialData &data, const TextureHandle (&textures)[MATERIAL_TEXTURE_COUNT]) {
    MaterialDesc desc;
    std::copy(data.baseColorFactor, data.baseColorFactor + 4, desc.baseColor);
    std::copy(data.emissiveFactor, data.emissiveFactor + 3, desc.emissive);
    desc.metallic = data.metallicFactor;
    desc.roughness = data.roughnessFactor;
    desc.alphaMode = data.alphaMode == AlphaMode::Mask ? MaterialAlphaMode::Mask
                     : data.alphaMode == AlphaMode::Blend ? MaterialAlphaMode::Blend
                                                          : MaterialAlphaMode::Opaque;
    desc.alphaCutoff = data.alphaMode == AlphaMode::Mask ? std::max(data.alphaCutoff, 1.0f / 255.0f) : data.alphaCutoff;
    desc.doubleSided = data.doubleSided;
    std::copy(textures, textures + MATERIAL_TEXTURE_COUNT, desc.textures);
    return desc;
}

} // namespace stok
