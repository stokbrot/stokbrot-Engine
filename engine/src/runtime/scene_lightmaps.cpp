#include "stok/runtime/scene_lightmaps.hpp"

#include "stok/core/guid.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <format>
#include <fstream>

namespace fs = std::filesystem;

STOK_DECLARE_LOG_CATEGORY(LightmapRuntimeLog) // defined in lightmap_bake.cpp

namespace stok {

SceneLightmaps::SceneLightmaps(AssetManager &assets) : assets_(assets) {}

fs::path SceneLightmaps::sidecarPath(const fs::path &scenePath) {
    fs::path result = scenePath;
    result.replace_extension(".lightmaps.json");
    return result;
}

bool SceneLightmaps::load(const fs::path &sidecar, std::string *error) {
    STOK_PROFILE_ZONE("lightmaps load");
    auto fail = [&](const std::string &message) {
        if (error != nullptr) {
            *error = message;
        }
        STOK_LOG_ERROR(LightmapRuntimeLog, "{}", message);
        return false;
    };
    std::ifstream file(sidecar, std::ios::binary);
    if (!file) {
        return fail(std::format("cannot open '{}'", sidecar.string()));
    }
    nlohmann::json json = nlohmann::json::parse(file, nullptr, false);
    if (json.is_discarded() || !json.is_object() || json.value("format", "") != "stok.lightmaps" || !json.contains("atlases") ||
        !json["atlases"].is_array()) {
        return fail(std::format("'{}' is not a lightmap list", sidecar.string()));
    }
    std::vector<TextureRef> atlases;
    for (const nlohmann::json &entry : json["atlases"]) {
        const size_t index = entry.value("index", atlases.size());
        const std::optional<Guid> guid = Guid::parse(entry.value("guid", ""));
        if (!guid || index != atlases.size()) {
            return fail(std::format("'{}': atlas {} has no valid guid or index", sidecar.string(), atlases.size()));
        }
        atlases.push_back(assets_.loadTexture(*guid));
    }
    atlases_ = std::move(atlases);
    handles_.assign(atlases_.size(), TextureHandle{});
    STOK_LOG_INFO(LightmapRuntimeLog, "{}: {} lightmap atlases", sidecar.filename().string(), atlases_.size());
    return true;
}

std::span<const TextureHandle> SceneLightmaps::textures() {
    for (size_t i = 0; i < atlases_.size(); ++i) {
        handles_[i] = atlases_[i].ready() ? atlases_[i].gpu() : TextureHandle{};
    }
    return handles_;
}

} // namespace stok
