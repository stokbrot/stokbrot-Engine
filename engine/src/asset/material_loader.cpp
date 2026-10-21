#include "stok/asset/material_loader.hpp"

#include "stok/asset/asset_database.hpp"
#include "stok/asset/cooked_asset.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <format>

namespace stok {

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

} // namespace stok
