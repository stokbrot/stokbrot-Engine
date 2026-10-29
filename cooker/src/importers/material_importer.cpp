#include "importers/material_importer.hpp"

#include "cooker_log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <format>
#include <utility>

namespace stok {

namespace {
bool fail(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}
} // namespace

bool importMaterial(const Vfs &vfs, std::string_view sourcePath, MaterialData *out, std::string *error) {
    STOK_PROFILE_ZONE("import material");
    std::string readError;
    const std::optional<std::vector<uint8_t>> bytes = vfs.readFile(sourcePath, &readError);
    if (!bytes) {
        return fail(error, readError);
    }
    std::string parseError;
    if (!parseMaterialJson(std::string_view(reinterpret_cast<const char *>(bytes->data()), bytes->size()), out, &parseError)) {
        return fail(error, std::format("{}: {}", sourcePath, parseError));
    }
    STOK_LOG_INFO(Cooker, "imported {}: shader {}, alpha mode {}, {}", sourcePath, out->shader, static_cast<uint32_t>(out->alphaMode),
                  out->doubleSided ? "double sided" : "single sided");
    return true;
}

} // namespace stok
