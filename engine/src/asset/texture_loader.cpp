#include "stok/asset/texture_loader.hpp"

#include "stok/asset/cooked_asset.hpp"
#include "stok/asset/texture_asset.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <format>

namespace stok {

bool loadCookedTexture(Vfs &vfs, Guid guid, TextureData *out, std::string *error) {
    STOK_PROFILE_ZONE("asset loadCookedTexture");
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
        return fail(std::format("cannot read texture {}: {} (run stok_cooker cook)", guid.toString(), message));
    }
    const std::optional<CookedAsset> cooked = readCooked(*bytes, &message);
    if (!cooked) {
        return fail(std::format("texture {}: {}", guid.toString(), message));
    }
    if (cooked->header.type != AssetType::Texture || !(cooked->header.guid == guid)) {
        return fail(std::format("{} does not hold the texture {}", path, guid.toString()));
    }
    const std::optional<TexturePayload> payload = readTexturePayload(cooked->payload, &message);
    if (!payload) {
        return fail(std::format("texture {}: {}", guid.toString(), message));
    }
    TextureData data;
    data.width = payload->info.width;
    data.height = payload->info.height;
    data.format = payload->info.format;
    data.mipLevels = payload->info.mipLevels;
    data.generateMips = false;
    data.pixels.assign(payload->chain.begin(), payload->chain.end());
    *out = std::move(data);
    return true;
}

} // namespace stok
