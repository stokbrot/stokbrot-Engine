#include "importers/material_importer.hpp"

#include "cooker_log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <format>

namespace stok {

namespace {

using nlohmann::json;

bool fail(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

constexpr const char *TEXTURE_KEYS[MATERIAL_TEXTURE_COUNT] = {"baseColor", "normal", "metallicRoughness", "occlusion", "emissive"};

bool readNumber(const json &value, const char *key, float *out, std::string *error) {
    if (!value.is_number()) {
        return fail(error, std::format("material '{}' must be a number", key));
    }
    const double number = value.get<double>();
    if (!std::isfinite(number)) {
        return fail(error, std::format("material '{}' is not finite", key));
    }
    *out = static_cast<float>(number);
    return true;
}

bool readArray(const json &value, const char *key, float *out, size_t count, std::string *error) {
    if (!value.is_array() || value.size() != count) {
        return fail(error, std::format("material '{}' must be an array of {} numbers", key, count));
    }
    for (size_t i = 0; i < count; ++i) {
        if (!readNumber(value[i], key, &out[i], error)) {
            return false;
        }
    }
    return true;
}

} // namespace

bool parseMaterialJson(std::string_view text, MaterialData *out, std::string *error) {
    const json root = json::parse(text, nullptr, false);
    if (!root.is_object()) {
        return fail(error, "a .mat file must hold one JSON object");
    }
    MaterialData material;
    for (const auto &[key, value] : root.items()) {
        if (key == "shader") {
            if (!value.is_string() || value.get<std::string>().empty() || value.get<std::string>().size() >= MATERIAL_SHADER_NAME_BYTES) {
                return fail(error, std::format("material 'shader' must be a string of 1..{} characters", MATERIAL_SHADER_NAME_BYTES - 1));
            }
            material.shader = value.get<std::string>();
        } else if (key == "baseColorFactor") {
            if (!readArray(value, "baseColorFactor", material.baseColorFactor, 4, error)) {
                return false;
            }
        } else if (key == "emissiveFactor") {
            if (!readArray(value, "emissiveFactor", material.emissiveFactor, 3, error)) {
                return false;
            }
        } else if (key == "metallicFactor") {
            if (!readNumber(value, "metallicFactor", &material.metallicFactor, error)) {
                return false;
            }
        } else if (key == "roughnessFactor") {
            if (!readNumber(value, "roughnessFactor", &material.roughnessFactor, error)) {
                return false;
            }
        } else if (key == "alphaMode") {
            const std::string mode = value.is_string() ? value.get<std::string>() : std::string();
            if (mode == "opaque") {
                material.alphaMode = AlphaMode::Opaque;
            } else if (mode == "mask") {
                material.alphaMode = AlphaMode::Mask;
            } else if (mode == "blend") {
                material.alphaMode = AlphaMode::Blend;
            } else {
                return fail(error, "material 'alphaMode' must be \"opaque\", \"mask\" or \"blend\"");
            }
        } else if (key == "alphaCutoff") {
            if (!readNumber(value, "alphaCutoff", &material.alphaCutoff, error)) {
                return false;
            }
            if (material.alphaCutoff < 0.0f || material.alphaCutoff > 1.0f) {
                return fail(error, "material 'alphaCutoff' must be between 0 and 1");
            }
        } else if (key == "doubleSided") {
            if (!value.is_boolean()) {
                return fail(error, "material 'doubleSided' must be true or false");
            }
            material.doubleSided = value.get<bool>();
        } else if (key == "textures") {
            if (!value.is_object()) {
                return fail(error, "material 'textures' must be an object");
            }
            for (const auto &[slot, guidText] : value.items()) {
                size_t index = MATERIAL_TEXTURE_COUNT;
                for (size_t i = 0; i < MATERIAL_TEXTURE_COUNT; ++i) {
                    if (slot == TEXTURE_KEYS[i]) {
                        index = i;
                    }
                }
                if (index == MATERIAL_TEXTURE_COUNT) {
                    return fail(error, std::format("unknown material texture slot '{}'", slot));
                }
                const std::optional<Guid> guid = guidText.is_string() ? Guid::parse(guidText.get<std::string>()) : std::nullopt;
                if (!guid) {
                    return fail(error, std::format("material texture '{}' must be a GUID (32 hex digits)", slot));
                }
                material.textures[index] = *guid;
            }
        } else {
            return fail(error, std::format("unknown material key '{}'", key));
        }
    }
    *out = std::move(material);
    return true;
}

std::string materialToJson(const MaterialData &material) {
    json root;
    root["shader"] = material.shader;
    root["baseColorFactor"] = {material.baseColorFactor[0], material.baseColorFactor[1], material.baseColorFactor[2], material.baseColorFactor[3]};
    root["emissiveFactor"] = {material.emissiveFactor[0], material.emissiveFactor[1], material.emissiveFactor[2]};
    root["metallicFactor"] = material.metallicFactor;
    root["roughnessFactor"] = material.roughnessFactor;
    root["alphaMode"] = material.alphaMode == AlphaMode::Opaque ? "opaque" : (material.alphaMode == AlphaMode::Mask ? "mask" : "blend");
    root["alphaCutoff"] = material.alphaCutoff;
    root["doubleSided"] = material.doubleSided;
    json textures = json::object();
    for (size_t i = 0; i < MATERIAL_TEXTURE_COUNT; ++i) {
        if (!material.textures[i].isNull()) {
            textures[TEXTURE_KEYS[i]] = material.textures[i].toString();
        }
    }
    root["textures"] = std::move(textures);
    return root.dump(2) + "\n";
}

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
